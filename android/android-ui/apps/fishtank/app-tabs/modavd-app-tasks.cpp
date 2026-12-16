// Copyright 2026 wess09
// SPDX-License-Identifier: Apache-2.0
#include "app-tabs/modavd-app-tasks.h"

#include "android/skin/qt/lean-display-rotation.h"

#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <utility>

namespace {

// No periodic dumpsys during normal use except this recovery sweep.
constexpr int kPollMs = 30 * 1000;
constexpr int kWatchFirstRetryMs = 1000;
constexpr int kWatchMaxRetryMs = 8000;
constexpr qsizetype kMaxWatchLine = 8192;
constexpr int kDebounceMs = 150;
constexpr int kRequestTimeoutMs = 6000;
constexpr int kVerifyMs = 180;
constexpr int kVerifyAttempts = 3;
constexpr qsizetype kMaxOutputBytes = 2 * 1024 * 1024;
constexpr char kWatchHeader[] = "MODAVD_TASK_EVENTS_1";
constexpr qsizetype kMetadataBatch = 16;
constexpr qsizetype kMetadataMaxBytes = 256 * 1024;
constexpr qsizetype kLauncherBatch = 48;
constexpr qsizetype kLauncherMaxBytes = 768 * 1024;
constexpr qsizetype kMetadataCacheLimit = 96;
const QRegularExpression kPackage(QStringLiteral(
        R"(\A[A-Za-z_][A-Za-z0-9_.]{0,254}\z)"));
constexpr int kMetadataRetryMs = 15000;
constexpr int kMetadataRefreshMs = 5 * 60 * 1000;
constexpr char kHelperBase64[] =
#include "app-tabs/modavd-app-metadata.inc"
        ;

// A separate ADB stream keeps metadata work off the focus/close path.
// The helper is sent over stdin (not argv), is read-only when ART opens it,
// and requires only the emulator's existing shell. Never install a package.
const QString kReadMetadata = QStringLiteral(
        "set -e\n"
        "check_guest() { [ \"$(cat /proc/sys/kernel/random/boot_id)\" = '%1' ] && "
        "[ \"$(am get-current-user)\" = '%2' ]; }\n"
        "check_guest || exit 40\n"
        "umask 077\n"
        "dir=$(mktemp -d /data/local/tmp/modavd-tabs.XXXXXX)\n"
        "trap 'rm -f \"$dir/helper.dex\"; rmdir \"$dir\"' EXIT\n"
        "base64 -d > \"$dir/helper.dex\"\n"
        "chmod 400 \"$dir/helper.dex\"\n"
        "lang=$(settings --user %2 get system system_locales 2>/dev/null || :)\n"
        "if [ -z \"$lang\" ] || [ \"$lang\" = null ]; then lang=$(getprop persist.sys.locale); fi\n"
        "CLASSPATH=\"$dir/helper.dex\" app_process /system/bin "
        "com.modavd.tabs.ModavdAppMetadata %2 \"$lang\" %3\n"
        "check_guest || exit 41\n");

const QString kWatch = QStringLiteral(
        "printf '%s\\n' MODAVD_TASK_EVENTS_1\n"
        "exec logcat -b events -v brief -T 1 "
        "wm_task_created:I wm_task_removed:I wm_task_to_front:I wm_task_moved:I "
        "wm_resume_activity:I wm_set_resumed_activity:I wm_pause_activity:I '*:S'\n");

}  // namespace

ModavdAppTasks::ModavdAppTasks(QObject* parent) : QObject(parent) {
    mMetadataClock.start();
    mTick.setInterval(kPollMs);
    mKick.setSingleShot(true);
    connect(&mTick, &QTimer::timeout, this, &ModavdAppTasks::requestRefresh);
    mWatchRetry.setSingleShot(true);
    connect(&mWatchRetry, &QTimer::timeout, this, &ModavdAppTasks::startWatcher);
    connect(&mKick, &QTimer::timeout, this, &ModavdAppTasks::advance);
}

ModavdAppTasks::~ModavdAppTasks() {
    onSnapshot = nullptr;
    onActionNotConfirmed = nullptr;
    stop();
}

void ModavdAppTasks::start(const QString& adbPath, int adbServerPort, const QString& serial) {
    stop();
    static const QRegularExpression validSerial(QStringLiteral("^[A-Za-z0-9_.:-]{1,128}$"));
    if (!QFileInfo(adbPath).isFile() || !validSerial.match(serial).hasMatch() ||
        adbServerPort < 1 || adbServerPort > 65535 || adbServerPort == 5037) {
        return;
    }
    mAdb = adbPath;
    // Ignore global ADB_SERVER_SOCKET, ANDROID_SERIAL and any other device.
    mArguments = {QStringLiteral("-H"), QStringLiteral("127.0.0.1"),
                  QStringLiteral("-P"), QString::number(adbServerPort),
                  QStringLiteral("-s"), serial, QStringLiteral("shell"),
                  QStringLiteral("-T")};
    mTick.start();
    startWatcher();
}

void ModavdAppTasks::stop() {
    mTick.stop();
    mKick.stop();
    mWatchRetry.stop();
    mWatchRetryMs = kWatchFirstRetryMs;
    mAdb.clear();
    mArguments.clear();
    mRefresh = false;
    mWatchReady = false;
    mWatchBuffer.clear();
    mAction.reset();
    mNext = Stage::Poll;
    for (QProcess* process : {std::exchange(mRequest, nullptr),
                              std::exchange(mWatcher, nullptr)}) {
        if (process) {
            process->disconnect(this);
            process->kill();
            process->deleteLater();
        }
    }
    invalidate();
}

void ModavdAppTasks::requestRefresh() {
    mRefresh = true;
    schedule(kDebounceMs);
}

void ModavdAppTasks::focus(const QString& token) {
    beginAction(token, false);
}

void ModavdAppTasks::close(const QString& token) {
    beginAction(token, true);
}

void ModavdAppTasks::beginAction(const QString& token, bool remove) {
    if (!mSnapshot.ready || !mWatchReady || mAction || token.isEmpty()) {
        return;
    }
    const auto it = std::find_if(mSnapshot.tasks.cbegin(), mSnapshot.tasks.cend(),
                                 [&token](const auto& task) { return task.token == token; });
    if (it == mSnapshot.tasks.cend()) {
        requestRefresh();
        return;
    }
    mAction = Action{*it, mSnapshot.boot, remove};
    mNext = Stage::Preflight;
    mKick.stop();
    advance();
}

void ModavdAppTasks::finishAction(bool confirmed) {
    const bool hadAction = mAction.has_value();
    mAction.reset();
    mNext = Stage::Poll;
    if (hadAction && !confirmed && onActionNotConfirmed) {
        onActionNotConfirmed();
    }
}

QProcess* ModavdAppTasks::createProcess(const QString& script, bool input) {
    auto* process = new QProcess(this);
    process->setProgram(mAdb);
    auto arguments = mArguments;
    arguments.append(script);
    process->setArguments(arguments);
    if (!input) {
        process->setStandardInputFile(QProcess::nullDevice());
    }
    limitToStandardHandles(process);
    return process;
}

void ModavdAppTasks::startWatcher() {
    if (mAdb.isEmpty() || mWatcher) {
        return;
    }
    mWatchReady = false;
    mWatchBuffer.clear();
    auto* process = mWatcher = createProcess(kWatch);
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::readyReadStandardOutput, this,
            [this, process] { readWatcher(process); });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, [this, process] { endWatcher(process); });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            endWatcher(process);
        }
    });
    QTimer::singleShot(kRequestTimeoutMs, this, [this, weak = QPointer<QProcess>(process)] {
        if (weak && mWatcher == weak && !mWatchReady) {
            endWatcher(weak);
        }
    });
    process->start();
}

void ModavdAppTasks::readWatcher(QProcess* process) {
    if (process != mWatcher) {
        return;
    }
    mWatchBuffer += process->readAllStandardOutput();
    bool refresh = false;
    qsizetype start = 0;
    static const QRegularExpression taskEvent(QStringLiteral(
            R"(^[VDIWEF]/(?:wm_task_(?:created|removed|to_front|moved)|wm_(?:resume_activity|set_resumed_activity|pause_activity))\s*(?:\(\s*[0-9]+\s*\))?:)"));
    for (qsizetype end; (end = mWatchBuffer.indexOf('\n', start)) >= 0; start = end + 1) {
        if (end - start > kMaxWatchLine) {
            endWatcher(process);
            return;
        }
        auto line = mWatchBuffer.mid(start, end - start);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        if (!mWatchReady) {
            if (line != kWatchHeader) {
                endWatcher(process);
                return;
            }
            mWatchReady = true;
            refresh = true;  // initial snapshot, also after a reconnect
        } else if (taskEvent.match(QString::fromLatin1(line)).hasMatch()) {
            refresh = true;
        }
    }
    mWatchBuffer.remove(0, start);
    if (mWatchBuffer.size() > kMaxWatchLine) {
        endWatcher(process);
        return;
    }
    if (refresh) {
        requestRefresh();
    }
}

void ModavdAppTasks::endWatcher(QProcess* process) {
    if (process != mWatcher) {
        return;
    }
    mWatcher = nullptr;
    mWatchReady = false;
    process->disconnect(this);
    process->kill();
    process->deleteLater();
    if (auto* request = std::exchange(mRequest, nullptr)) {
        request->disconnect(this);
        request->kill();
        request->deleteLater();
    }
    invalidate();
    finishAction(false);
    // Reconnect only when the stream fails. Do not run a task query until
    // a new stream is ready; keep the slow sweep independent of reconnects.
    if (!mAdb.isEmpty()) {
        mWatchRetry.start(mWatchRetryMs);
        mWatchRetryMs = std::min(kWatchMaxRetryMs, mWatchRetryMs * 2);
    }
}

void ModavdAppTasks::schedule(int delayMs) {
    if (mWatchReady && !mRequest && !mKick.isActive()) {
        mKick.start(delayMs);
    }
}

void ModavdAppTasks::advance() {
    if (!mWatchReady || mAdb.isEmpty() || mRequest) {
        return;
    }
    if (mAction && (mNext == Stage::Preflight || mNext == Stage::Verify)) {
        mRefresh = false;
        run(mNext, modavd_app_tasks::snapshotCommand());
    } else if (mRefresh) {
        mRefresh = false;
        run(Stage::Poll, modavd_app_tasks::snapshotCommand());
    }
}

void ModavdAppTasks::run(Stage stage, const QString& script) {
    mOutput.clear();
    auto* process = mRequest = createProcess(script);
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process, stage] {
        if (mRequest == process) {
            mOutput.append(process->readAllStandardOutput());
            if (mOutput.size() > kMaxOutputBytes) {
                complete(process, stage, false);
            }
        }
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process, stage](int code, QProcess::ExitStatus status) {
        complete(process, stage, code == 0 && status == QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this,
            [this, process, stage](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            complete(process, stage, false);
        }
    });
    QTimer::singleShot(kRequestTimeoutMs, this,
                       [this, weak = QPointer<QProcess>(process), stage] {
        if (weak && mRequest == weak) {
            complete(weak, stage, false);
        }
    });
    process->start();
}

void ModavdAppTasks::complete(QProcess* process, Stage stage, bool succeeded) {
    if (process != mRequest) {
        return;
    }
    mRequest = nullptr;
    process->disconnect(this);
    mOutput.append(process->readAllStandardOutput());
    // No warnings, "offline" output, or permission denial are treated as data.
    succeeded = succeeded && process->readAllStandardError().isEmpty() &&
                mOutput.size() <= kMaxOutputBytes;
    process->kill();
    process->deleteLater();
    const auto out = std::exchange(mOutput, QByteArray());

    if (!mWatchReady) {
        invalidate();
        finishAction(false);
        return;
    }
    if (stage == Stage::Dispatch) {
        // ADB may report failure after the request reached the guest. Always
        // verify state, but never send another mutating command for this click.
        if (mAction) {
            mNext = Stage::Verify;
            schedule(kVerifyMs);
        }
        return;
    }
    auto state = succeeded ? modavd_app_tasks::parseSnapshot(out) : std::nullopt;
    if (!state) {
        invalidate();
        finishAction(false);
        if (mRefresh) {
            schedule(kDebounceMs);
        }
        return;
    }
    if (stage == Stage::Preflight && mAction) {
        const auto task = std::find_if(state->tasks.cbegin(), state->tasks.cend(),
                [this](const auto& t) { return modavd_app_tasks::sameTask(t, mAction->task); });
        const auto command = state->boot == mAction->boot && task != state->tasks.cend()
                ? modavd_app_tasks::actionCommand(*state, *task, mAction->remove)
                : QString();
        if (!command.isEmpty()) {
            mNext = Stage::Dispatch;
            run(Stage::Dispatch, command);
            return;
        }
        accept(std::move(*state));
        finishAction(false);
    } else if (stage == Stage::Verify && mAction) {
        const auto& action = *mAction;
        const bool sameGuest = state->boot == action.boot && state->user == action.task.user;
        const auto attached = state->attached.constFind(action.task.id);
        const bool sameObject = attached != state->attached.cend() && *attached == action.task.object;
        const bool confirmed = sameGuest && (action.remove ? !sameObject :
                (sameObject && state->focusedId == action.task.id));
        const bool retry = sameGuest && !confirmed && ++mAction->attempts < kVerifyAttempts;
        accept(std::move(*state));
        if (retry) {
            schedule(kVerifyMs);
            return;
        }
        finishAction(confirmed);
    } else {
        accept(std::move(*state));
    }
    if (mRefresh || mAction) {
        schedule(kDebounceMs);
    }
}

void ModavdAppTasks::accept(ModavdAppTaskSnapshot snapshot) {
    mWatchRetryMs = kWatchFirstRetryMs;
    if (mSnapshot.ready &&
        (mSnapshot.boot != snapshot.boot || mSnapshot.user != snapshot.user)) {
        invalidate();
    }
    const auto tokenFor = [this](const ModavdAppTask& task) {
        return QStringLiteral("%1:%2:%3:%4:%5")
                .arg(mEpoch).arg(task.user).arg(task.id).arg(task.object).arg(task.component);
    };
    for (auto& task : snapshot.tasks) {
        task.token = tokenFor(task);
    }
    // Android returns tasks in Z order. Reordering tabs on every click would
    // move targets under the pointer, so preserve the host's discovery order.
    QList<ModavdAppTask> ordered;
    for (const auto& old : mSnapshot.tasks) {
        const auto found = std::find_if(snapshot.tasks.begin(), snapshot.tasks.end(),
                [&old](const auto& task) { return task.token == old.token; });
        if (found != snapshot.tasks.end()) {
            ordered.append(*found);
            snapshot.tasks.erase(found);
        }
    }
    ordered.append(snapshot.tasks);
    snapshot.tasks = std::move(ordered);
    if (mSnapshot.localeKey != snapshot.localeKey) {
        resetMetadata();
    }
    mSnapshot = std::move(snapshot);
    requestMetadata();
    applyMetadata();
    if (onSnapshot) {
        onSnapshot(mSnapshot);
    }
}

void ModavdAppTasks::applyMetadata() {
    for (auto& task : mSnapshot.tasks) {
        const auto entry = mMetadata.constFind(task.packageName());
        if (entry != mMetadata.cend()) {
            task.label = entry->label;
            task.iconRgba = entry->icon;
        }
    }
}

void ModavdAppTasks::resetMetadata() {
    if (auto* pending = std::exchange(mMetadataRequest, nullptr)) {
        pending->disconnect(this);
        pending->kill();
        pending->deleteLater();
    }
    mLauncherPrimed = false;
    mMetadata.clear();
    mPendingPackages.clear();
    mMetadataResult.clear();
}

bool ModavdAppTasks::waitingForMetadata(const QString& package) const {
    const auto entry = mMetadata.constFind(package);
    return kPackage.match(package).hasMatch() &&
            (entry == mMetadata.cend() || !entry->attempted);
}

void ModavdAppTasks::requestMetadata() {
    if (mMetadataRequest || !mSnapshot.ready || !mWatchReady) {
        return;
    }
    const auto now = mMetadataClock.elapsed();
    // A closed tab need not lose its icon. Keep a small, session-only cache
    // scoped to this boot, user and locale, never an on-disk package list.
    QSet<QString> open;
    for (const auto& task : mSnapshot.tasks) {
        open.insert(task.packageName());
    }
    for (auto it = mMetadata.begin(); it != mMetadata.end();) {
        if (!open.contains(it.key()) &&
            (now >= it->refreshAt || mMetadata.size() > kMetadataCacheLimit)) {
            it = mMetadata.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& task : mSnapshot.tasks) {
        const auto name = task.packageName();
        if (!kPackage.match(name).hasMatch() || mPendingPackages.contains(name)) {
            continue;
        }
        auto& entry = mMetadata[name];
        if (now < entry.refreshAt) {
            continue;
        }
        entry.refreshAt = now + kMetadataRetryMs;
        mPendingPackages.append(name);
        if (mPendingPackages.size() == kMetadataBatch) {
            break;
        }
    }
    // Prioritize current tasks. Also prime launchable packages once after
    // boot, so launching Chrome need not wait for an app-specific lookup.
    if (mPendingPackages.isEmpty()) {
        if (mLauncherPrimed) {
            return;
        }
        mLauncherPrimed = true;
    }
    const auto names = mPendingPackages.isEmpty() ? QStringLiteral("--launcher")
                                                  : mPendingPackages.join(' ');
    const auto script = kReadMetadata.arg(mSnapshot.boot, QString::number(mSnapshot.user), names);
    mMetadataResult.clear();
    auto* process = mMetadataRequest = createProcess(script, true);
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::started, this, [this, process] {
        if (mMetadataRequest != process) {
            return;
        }
        process->write(kHelperBase64, sizeof(kHelperBase64) - 1);
        process->closeWriteChannel();
    });
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        if (mMetadataRequest == process) {
            mMetadataResult.append(process->readAllStandardOutput());
            const auto limit = mPendingPackages.isEmpty() ? kLauncherMaxBytes : kMetadataMaxBytes;
            if (mMetadataResult.size() > limit) {
                completeMetadata(process, false);
            }
        }
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process](int code, QProcess::ExitStatus status) {
        completeMetadata(process, code == 0 && status == QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            completeMetadata(process, false);
        }
    });
    QTimer::singleShot(kRequestTimeoutMs, this, [this, weak = QPointer<QProcess>(process)] {
        if (weak && mMetadataRequest == weak) {
            completeMetadata(weak, false);
        }
    });
    process->start();
}

void ModavdAppTasks::completeMetadata(QProcess* process, bool succeeded) {
    if (process != mMetadataRequest) {
        return;
    }
    mMetadataRequest = nullptr;
    process->disconnect(this);
    mMetadataResult.append(process->readAllStandardOutput());
    process->kill();
    process->deleteLater();
    auto data = std::exchange(mMetadataResult, QByteArray());
    const auto requested = std::exchange(mPendingPackages, QStringList());
    if (!mWatchReady || !mSnapshot.ready) {
        return;
    }
    // On genuine lookup failure still expose a usable tab; while retrying,
    // never make an existing tab disappear. A launcher miss is not a failure:
    // non-launchable tasks still receive their own targeted package lookup.
    const bool priming = requested.isEmpty();
    for (const auto& pkg : requested) {
        mMetadata[pkg].attempted = true;
    }
    if (succeeded && data.size() <= (priming ? kLauncherMaxBytes : kMetadataMaxBytes)) {
        readMetadata(std::move(data), requested, priming);
    }
    requestMetadata();  // pick up any launches that raced the previous query
    applyMetadata();
    if (onSnapshot) {
        onSnapshot(mSnapshot);
    }
}

void ModavdAppTasks::readMetadata(QByteArray data, const QStringList& requested,
                                  bool priming) {
    data.replace("\r\n", "\n");
    if (!data.startsWith("MODAVD_APP_METADATA_1\n") ||
        !data.endsWith("\nMODAVD_APP_METADATA_END\n") ||
        data.count('\n') > (priming ? kLauncherBatch : requested.size()) + 2) {
        return;
    }
    const auto lines = data.split('\n');
    for (qsizetype i = 1; i < lines.size() - 2; ++i) {
        const auto& line = lines[i];
        if (line.count('\t') != 2) {
            continue;
        }
        const auto fields = line.split('\t');
        const auto pkg = QString::fromLatin1(fields[0]);
        if (!kPackage.match(pkg).hasMatch() || (!priming && !requested.contains(pkg))) {
            continue;
        }
        auto* entry = &mMetadata[pkg];
        if (!fields[1].isEmpty() && fields[1].size() <= 1400) {
            const auto text = QByteArray::fromBase64(fields[1], QByteArray::AbortOnBase64DecodingErrors);
            if (text.isValidUtf8()) {
                auto name = QString::fromUtf8(text);
                // Strip controls and bidi overrides, retaining real script
                // shaping, emoji, ampersands and naturally RTL text.
                static const QRegularExpression controls(QStringLiteral(
                        R"([\x00-\x1f\x7f-\x9f\x{2028}-\x{202e}\x{2066}-\x{2069}])"));
                name.replace(controls, QStringLiteral(" "));
                name = name.simplified();
                if (!name.isEmpty() && name.size() <= 256 && name != entry->label) {
                    entry->label = std::move(name);
                }
            }
        }
        constexpr auto bytes = ModavdAppTask::kIconSize * ModavdAppTask::kIconSize * 4;
        if (fields[2].size() == 4 * ((bytes + 2) / 3)) {
            const auto rgba = QByteArray::fromBase64(fields[2], QByteArray::AbortOnBase64DecodingErrors);
            if (rgba.size() == bytes && rgba != entry->icon) {
                entry->icon = rgba;
            }
        }
        if (!entry->label.isEmpty() && !entry->icon.isEmpty()) {
            entry->attempted = true;
            entry->refreshAt = mMetadataClock.elapsed() + kMetadataRefreshMs;
        }
    }
}

void ModavdAppTasks::invalidate() {
    resetMetadata();
    ++mEpoch;
    const bool wasReady = mSnapshot.ready;
    mSnapshot = {};
    if (wasReady && onSnapshot) {
        onSnapshot(mSnapshot);
    }
}

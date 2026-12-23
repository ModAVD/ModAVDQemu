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
// While Android has not followed a click: how soon to look again, twice as long
// each time, and when to stop waiting.
constexpr int kVerifyMs = 120;
constexpr int kVerifyMaxMs = 960;
constexpr int kClickLimitMs = 4000;
// Failed queries in a row, and a break of the event stream, that the tabs
// survive.
constexpr int kMaxFailures = 3;
constexpr int kFailureRetryMs = 500;
constexpr int kGraceMs = 5000;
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

const ModavdAppTask* taskOf(const ModavdAppTaskSnapshot& snapshot, const QString& token) {
    const auto it = std::find_if(snapshot.tasks.cbegin(), snapshot.tasks.cend(),
                                 [&token](const auto& task) { return task.token == token; });
    return it == snapshot.tasks.cend() ? nullptr : &*it;
}

}  // namespace

ModavdAppTasks::ModavdAppTasks(QObject* parent) : QObject(parent) {
    mMetadataClock.start();
    mTick.setInterval(kPollMs);
    mKick.setSingleShot(true);
    connect(&mTick, &QTimer::timeout, this, &ModavdAppTasks::requestRefresh);
    mWatchRetry.setSingleShot(true);
    connect(&mWatchRetry, &QTimer::timeout, this, &ModavdAppTasks::startWatcher);
    connect(&mKick, &QTimer::timeout, this, &ModavdAppTasks::advance);
    mLimit.setSingleShot(true);
    connect(&mLimit, &QTimer::timeout, this, [this] {
        if (mRequest || !mUnsent.empty() || !mWatchReady) {
            // Only an answer that is newer than the click can tell.
            mOverdue = true;
            return;
        }
        fail(modavd_app_tasks::Clicks(mClicks));
        requestRefresh();
    });
    mGrace.setSingleShot(true);
    connect(&mGrace, &QTimer::timeout, this, &ModavdAppTasks::lose);
}

ModavdAppTasks::~ModavdAppTasks() {
    onSnapshot = nullptr;
    onFailed = nullptr;
    onHomeFailed = nullptr;
    onHomeAgain = nullptr;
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
    dropRequest();
    if (auto* watcher = std::exchange(mWatcher, nullptr)) {
        watcher->disconnect(this);
        watcher->kill();
        watcher->deleteLater();
    }
    invalidate();
}

void ModavdAppTasks::requestRefresh() {
    mRefresh = true;
    schedule(kDebounceMs);
}

ModavdAppTaskSnapshot ModavdAppTasks::shown() const {
    return modavd_app_tasks::expected(mSnapshot, mClicks);
}

void ModavdAppTasks::publish() {
    if (onSnapshot) {
        onSnapshot(shown(), mClicks.front || mClicks.home);
    }
}

void ModavdAppTasks::focus(const QString& token) {
    const auto view = shown();
    const auto* task = taskOf(view, token);
    if (!task) {
        requestRefresh();
        return;
    }
    if (task->id == view.focusedId &&
        (task->id == mSnapshot.focusedId || mUnsent.front ||
         (mRequest && mStage == Stage::Act))) {
        return;  // It is there, or on its way. Otherwise ask again.
    }
    // Only the last of several quick switches counts.
    mClicks.front = mUnsent.front = *task;
    mClicks.home = false;
    clicked();
}

void ModavdAppTasks::close(const QString& token) {
    const auto view = shown();
    const auto* task = taskOf(view, token);
    if (!task) {
        requestRefresh();
        return;
    }
    if (task->id == view.focusedId) {
        // The next app takes its place before it goes. Without one Android
        // shows the home screen by itself.
        mClicks.front = mUnsent.front = modavd_app_tasks::neighbour(view, *task);
        mClicks.home = !mClicks.front;
    }
    mClicks.closed.append(*task);
    mUnsent.closed.append(*task);
    clicked();
}

void ModavdAppTasks::homePressed() {
    if (!mSnapshot.ready || shown().homeFocused) {
        return;
    }
    mClicks.front.reset();
    mUnsent.front.reset();
    mClicks.home = true;
    mHomeAgain = mRequest && mStage == Stage::Act && mSending.front;
    clicked();
}

void ModavdAppTasks::clicked() {
    if (!mLimit.isActive()) {
        mOnTheWay = {kNothing, inFront(mSnapshot)};
    }
    if (mClicks.front || mClicks.home) {
        mOnTheWay.insert(mClicks.front ? mClicks.front->id : kHome);
    }
    mLimit.start(kClickLimitMs);
    mOverdue = false;
    mVerifyMs = kVerifyMs;
    publish();
    // A query from before the click has nothing to say about it.
    if (mRequest && mStage == Stage::Poll) {
        dropRequest();
    }
    if (!mUnsent.empty()) {
        // Its answer ends with a new query.
        mKick.stop();
        advance();
    } else {
        mRefresh = true;
        schedule(mVerifyMs);
    }
}

int ModavdAppTasks::inFront(const ModavdAppTaskSnapshot& snapshot) {
    return snapshot.homeFocused ? kHome
                                : snapshot.focusedId > 0 ? snapshot.focusedId : kNothing;
}

void ModavdAppTasks::settle() {
    mClicks.closed.removeIf([this](const ModavdAppTask& task) {
        const auto attached = mSnapshot.attached.constFind(task.id);
        return attached == mSnapshot.attached.cend() || *attached != task.object;
    });
    // Either the home screen is there, or an app has been started from it since.
    if (mClicks.home && (mSnapshot.homeFocused ||
                         (!mHomeAgain && !mOnTheWay.contains(inFront(mSnapshot))))) {
        mClicks.home = false;
    }
    if (mClicks.front) {
        const bool there = std::any_of(mSnapshot.tasks.cbegin(), mSnapshot.tasks.cend(),
                [this](const auto& task) {
                    return modavd_app_tasks::sameTask(task, *mClicks.front);
                });
        // It may also have closed by itself, or something else has come up, a
        // sign-in for example. In front but not sent yet, it is about to make
        // way for an earlier click, so it is still to be sent.
        const int front = inFront(mSnapshot);
        if (!there || (!mUnsent.front &&
                       (front == mClicks.front->id || !mOnTheWay.contains(front)))) {
            mClicks.front.reset();
            mUnsent.front.reset();
        }
    }
    if (mClicks.empty()) {
        mLimit.stop();
    }
}

// Android did not do this: go back to what it really shows.
void ModavdAppTasks::fail(const modavd_app_tasks::Clicks& failed) {
    using modavd_app_tasks::sameTask;
    QList<ModavdAppTask> stillThere;
    mClicks.closed.removeIf([&](const ModavdAppTask& task) {
        const bool is = std::any_of(failed.closed.cbegin(), failed.closed.cend(),
                                    [&task](const auto& f) { return sameTask(f, task); });
        if (is) {
            stillThere.append(task);
        }
        return is;
    });
    const bool notInFront = failed.front && mClicks.front &&
                            sameTask(*failed.front, *mClicks.front);
    if (notInFront) {
        mClicks.front.reset();
    }
    const bool notHome = failed.home && mClicks.home;
    if (notHome) {
        mClicks.home = false;
    }
    if (mClicks.empty()) {
        mLimit.stop();
    }
    publish();
    for (const auto& task : std::as_const(stillThere)) {
        if (onFailed) {
            onFailed(task, true);
        }
    }
    if (!stillThere.isEmpty() || inFront(mSnapshot) == kNothing) {
        // One message is enough, and what is just coming up has not failed.
        return;
    }
    if (notInFront && onFailed) {
        onFailed(*failed.front, false);
    } else if (notHome && onHomeFailed) {
        onHomeFailed();
    }
}

void ModavdAppTasks::lose() {
    if (!mSnapshot.ready) {
        return;
    }
    mUnsent = {};
    // A Home key does not go through adb and has most likely arrived.
    mClicks.home = false;
    fail(modavd_app_tasks::Clicks(mClicks));
    invalidate();
}

void ModavdAppTasks::dropRequest() {
    if (auto* request = std::exchange(mRequest, nullptr)) {
        request->disconnect(this);
        request->kill();
        request->deleteLater();
    }
    mOutput.clear();
    mSending = {};
    mHomeAgain = false;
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
            mGrace.stop();
            // Names and icons the break has cost are looked up again at once.
            for (auto& entry : mMetadata) {
                if (entry.label.isEmpty() || entry.icon.isEmpty()) {
                    entry.refreshAt = 0;
                }
            }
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
    dropRequest();
    if (auto* pending = std::exchange(mMetadataRequest, nullptr)) {
        pending->disconnect(this);
        pending->kill();
        pending->deleteLater();
        mLauncherPrimed = mLauncherPrimed && !mPendingPackages.isEmpty();
        mPendingPackages.clear();
        mMetadataResult.clear();
    }
    if (mSnapshot.ready && !mGrace.isActive()) {
        mGrace.start(kGraceMs);
    }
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
    if (mSnapshot.ready && !mUnsent.empty()) {
        mSending = std::exchange(mUnsent, {});
        const auto command = modavd_app_tasks::actionCommand(
                mSnapshot, mSending.front, mSending.closed);
        if (command.isEmpty()) {
            fail(std::exchange(mSending, {}));
            return;
        }
        mRefresh = false;
        run(Stage::Act, command);
    } else if (mRefresh) {
        mRefresh = false;
        run(Stage::Poll, modavd_app_tasks::snapshotCommand());
    }
}

void ModavdAppTasks::run(Stage stage, const QString& script) {
    mOutput.clear();
    mStage = stage;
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

    QList<int> sent;
    const auto state = modavd_app_tasks::parseSnapshot(
            modavd_app_tasks::actionAnswer(out, &sent));
    const auto sending = std::exchange(mSending, {});
    if (stage == Stage::Act) {
        if (!mClicks.empty()) {
            mLimit.start(kClickLimitMs);
            mOverdue = false;
        }
        if (std::exchange(mHomeAgain, false) && mClicks.home && onHomeAgain) {
            onHomeAgain();
        }
    }
    if (succeeded && state) {
        mFailures = 0;
        accept(*state);
        // The guest does not act on a task that has changed: no use waiting.
        auto refused = sending;
        refused.closed.removeIf([&sent](const auto& task) { return sent.contains(task.id); });
        if (refused.front && sent.contains(refused.front->id)) {
            refused.front.reset();
        }
        if (!refused.empty()) {
            fail(refused);
        }
        if (mOverdue && mUnsent.empty()) {
            mOverdue = false;
            fail(modavd_app_tasks::Clicks(mClicks));
        }
        // ADB may report a failure after the request reached the guest: never
        // send it again for the same click, only look what became of it.
    } else if (++mFailures >= kMaxFailures) {
        lose();
    } else {
        // One failed query says nothing about the apps.
        mRefresh = true;
    }
    if (!mUnsent.empty()) {
        advance();
    } else if (!mClicks.empty()) {
        mRefresh = true;
        schedule(mVerifyMs);
        mVerifyMs = std::min(2 * mVerifyMs, kVerifyMaxMs);
    } else if (mRefresh) {
        schedule(mFailures ? kFailureRetryMs : kDebounceMs);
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
    settle();
    requestMetadata();
    applyMetadata();
    publish();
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
    publish();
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
    mGrace.stop();
    mLimit.stop();
    mClicks = {};
    mUnsent = {};
    mHomeAgain = false;
    const bool wasReady = mSnapshot.ready;
    mSnapshot = {};
    if (wasReady) {
        publish();
    }
}

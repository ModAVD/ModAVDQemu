// Copyright 2026 jinghero
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#include "android/skin/qt/lean-display-rotation.h"

#ifdef _WIN32
#include <QBuffer>
#include <QImageReader>
#endif

#include <QProcess>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>
#include <utility>

#ifdef _WIN32
#include <QtGlobal>

#include <memory>
#include <vector>

#include <windows.h>

namespace {

// A child holding the emulator's adb socket keeps the connection alive
// across an adbd restart. Give it only the handles QProcess uses for stdio.
class StdHandlesOnly {
public:
    StdHandlesOnly() = default;
    StdHandlesOnly(const StdHandlesOnly&) = delete;
    StdHandlesOnly& operator=(const StdHandlesOnly&) = delete;
    ~StdHandlesOnly() { reset(); }

    int consecutiveFailures() const { return mFailures; }

    // Called by QProcess right before CreateProcess. Everything handed to
    // CreateProcess lives in this object until the next start or until the
    // QProcess (which owns the modifier, and so this object) goes away.
    void apply(QProcess::CreateProcessArguments* args) {
        reset();
        args->inheritHandles = false;
        const STARTUPINFOW* qtInfo = args->startupInfo;
        if (!qtInfo || !(qtInfo->dwFlags & STARTF_USESTDHANDLES)) {
            mFailures = 0;
            return;
        }
        for (HANDLE h : {qtInfo->hStdInput, qtInfo->hStdOutput,
                         qtInfo->hStdError}) {
            // The list may not hold an invalid handle or the same one twice.
            if (h && h != INVALID_HANDLE_VALUE &&
                std::find(mHandles.begin(), mHandles.end(), h) ==
                        mHandles.end()) {
                mHandles.push_back(h);
            }
        }
        if (mHandles.empty()) {
            mFailures = 0;
            return;
        }
        SIZE_T size = 0;
        if (!InitializeProcThreadAttributeList(nullptr, 1, 0, &size) &&
            GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            fail(args, "size");
            return;
        }
        mStorage.reset(new char[size]);
        auto* list =
                reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(mStorage.get());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) {
            fail(args, "init");
            return;
        }
        mList = list;
        if (!UpdateProcThreadAttribute(list, 0,
                                       PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       mHandles.data(),
                                       mHandles.size() * sizeof(HANDLE),
                                       nullptr, nullptr)) {
            fail(args, "update");
            return;
        }
        ZeroMemory(&mInfo, sizeof(mInfo));
        mInfo.StartupInfo = *qtInfo;
        mInfo.StartupInfo.cb = sizeof(mInfo);
        mInfo.lpAttributeList = list;
        args->inheritHandles = true;
        args->startupInfo = &mInfo.StartupInfo;
        args->flags |= EXTENDED_STARTUPINFO_PRESENT;
        mFailures = 0;
    }

private:
    void fail(QProcess::CreateProcessArguments* args, const char* step) {
        ++mFailures;
        args->inheritHandles = false;
        args->applicationName = L"?";  // Report FailedToStart, never inherit all.
        qWarning("Cannot restrict child handles (%s, error %lu)",
                 step, static_cast<unsigned long>(GetLastError()));
        reset();
    }

    void reset() {
        if (mList) {
            DeleteProcThreadAttributeList(mList);
            mList = nullptr;
        }
        mStorage.reset();
        mHandles.clear();
    }

    std::vector<HANDLE> mHandles;
    std::unique_ptr<char[]> mStorage;
    LPPROC_THREAD_ATTRIBUTE_LIST mList = nullptr;
    STARTUPINFOEXW mInfo = {};
    int mFailures = 0;
};

std::shared_ptr<StdHandlesOnly> installHandleFilter(QProcess* process) {
    auto handles = std::make_shared<StdHandlesOnly>();
    process->setCreateProcessArgumentsModifier(
            [handles](QProcess::CreateProcessArguments* args) {
                handles->apply(args);
            });
    return handles;
}

}  // namespace
#endif  // _WIN32

void limitToStandardHandles(QProcess* process) {
#ifdef _WIN32
    installHandleFilter(process);
#else
    (void)process;
#endif
}

void watchLeanDisplayRotation(QObject* owner, const QString& adb,
                              const QString& port, const QString& serial,
                              std::function<void(int)> onRotation) {
    // Subscribe from just before the snapshot so an app switch during the
    // query is included. A reconnect takes a new snapshot.
    auto* stream = new QProcess(owner);
#ifdef _WIN32
    const auto handles = installHandleFilter(stream);
#endif
    stream->setProgram(adb);
#ifdef _WIN32
    // A launching activity can be rotated inside the OLD display for the
    // whole transition. Check display 0 on resume. While a fixed rotation
    // is pending, retire the old layout and wait for commit or cancellation.
    // Android's mksh reads logcat as a coprocess so the shell that adbd
    // hangs up owns the reader and can stop it even on a quiet display.
    const QString command = QStringLiteral(R"sh(
since=$(date +%s.%N) || exit 1
snapshot() {
    while :; do
        state=$(dumpsys window displays | sed -n -E '
            /^[[:space:]]*Display: mDisplayId=0([[:space:]]|$)/,/^[[:space:]]*Display: /{
                /^[[:space:]]*mFixedRotationLaunchingApp=ActivityRecord/s/.*/pending/p
                /^[[:space:]]*mRotation=[0-3]([[:space:]]|$)/p
            }')
        case "$state" in
            *pending*) echo pending || exit 1; sleep 0.1 ;;
            '') dumpsys input | sed -n '/^[[:space:]]*Viewport INTERNAL: displayId=0,/p'; break ;;
            *) echo "$state"; break ;;
        esac
    done
}
snapshot
logcat -b system -b events --uid=1000 -v tag -T "$since" \
    -e '^Override config changes=.* for displayId=0$|^\[[0-9]+,' \
    WindowManager:I wm_set_resumed_activity:I '*:S' |&
watcher=$!
trap 'kill "$watcher" 2>/dev/null; exit' HUP INT TERM PIPE
while IFS= read -rp line; do
    case "$line" in
        I/wm_set_resumed_activity:*) snapshot ;;
        I/WindowManager:\ Override*) printf '%s\n' "${line#*: }" || exit 1 ;;
    esac
done
)sh");
#else
    const QString command = QStringLiteral(
            "since=$(date +%s.%N) || exit 1; "
            "dumpsys input | sed -n '/^[[:space:]]*Viewport INTERNAL: displayId=0,/p'; "
            "exec logcat -b system --uid=1000 -v raw -T \"$since\" "
            "-e '^Override config changes=.* for displayId=0$' "
            "WindowManager:I '*:S'");
#endif
    stream->setArguments({"-P", port, "-s", serial, "shell", command});
    stream->setStandardErrorFile(QProcess::nullDevice());
    auto* retry = new QTimer(stream);
    retry->setSingleShot(true);
#ifdef _WIN32
    constexpr int kFirstRetryMs = 100;
#else
    constexpr int kFirstRetryMs = 5000;
#endif
    retry->setInterval(kFirstRetryMs);
    QObject::connect(retry, &QTimer::timeout, stream, [stream, retry] {
        retry->setInterval(std::min(retry->interval() * 2, 5000));
        stream->start();
    });
    QObject::connect(stream, &QProcess::readyReadStandardOutput, owner,
                     [stream, onRotation, retry] {
        static const QRegularExpression snapshot(
                R"(^(?:mRotation=|Viewport INTERNAL: displayId=0, .* orientation=)([0-3])(?:[, ]|$))");
        static const QRegularExpression notification(
                R"(^Override config changes=.* mDisplayRotation=ROTATION_(0|90|180|270) .* for displayId=0$)");
        int rotation = -1;
        while (stream->canReadLine()) {
            const QString line = QString::fromUtf8(stream->readLine()).trimmed();
#ifdef _WIN32
            if (line == QStringLiteral("pending")) {
                onRotation(kDisplayTurning);
                continue;
            }
#endif
            auto match = snapshot.match(line);
            if (match.hasMatch()) {
                rotation = match.captured(1).toInt();
            } else if ((match = notification.match(line)).hasMatch()) {
                rotation = match.captured(1).toInt() / 90;
            }
#ifdef _WIN32
            // Even an A -> B -> A burst invalidates contacts on the first A.
            if (rotation >= 0) {
                retry->setInterval(kFirstRetryMs);
                onRotation(std::exchange(rotation, -1));
            }
#endif
        }
        if (rotation >= 0) {
            onRotation(rotation);
        }
    });

    const auto reconnect = [retry, onRotation] {
#ifdef _WIN32
        onRotation(kDisplayDisconnected);
#endif
        retry->start();
    };
    QObject::connect(stream, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                     owner, reconnect);
    QObject::connect(stream, &QProcess::errorOccurred, owner,
                     [=](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
#ifdef _WIN32
            // A persistent local setup error cannot be fixed by restarting
            // adbd. Allow two retries without ever inheriting all handles.
            if (handles->consecutiveFailures() >= 3) {
                qWarning("Stopping display rotation watcher after three "
                         "consecutive handle list failures");
                return;
            }
#endif
            reconnect();
        }
    });
    stream->start();
}

#ifdef _WIN32
static QString displayProbe() {
    // WindowManager can lead InputManager. Do not infer a half turn from
    // the dimensions. Older Android versions expose only one of the two.
    return QStringLiteral(R"sh(
exec 2>/dev/null
display() {
    w=$(dumpsys window displays | sed -n -E '
      /^[[:space:]]*Display: mDisplayId=0([[:space:]]|$)/,/^[[:space:]]*Display: /{
      s/^[[:space:]]*mRotation=([0-3])([[:space:]].*)?$/\1/p; }' | head -1)
    v=$(dumpsys input | sed -n -E 's/^[[:space:]]*Viewport INTERNAL: displayId=0, .* orientation=([0-3]),.*$/\1/p' | head -1)
    [ -z "$w" ] || [ -z "$v" ] || [ "$w" = "$v" ] || return 1
    d=${w:-$v}
    [ -n "$d" ] && printf %s "$d"
}
d=$(display) || exit 1
printf %s "$d"
)sh");
}

int attachedLeanDisplay(const QString& adb, const QString& port, const QString& serial) {
    if (adb.isEmpty() || port.isEmpty() || serial.isEmpty()) return -1;
    QProcess probe;
    limitToStandardHandles(&probe);
    probe.setStandardErrorFile(QProcess::nullDevice());
    probe.start(adb, {"-P", port, "-s", serial, "exec-out",
                      QStringLiteral("[ x$(getprop sys.boot_completed) = x1 ] || exit 1\n") +
                              displayProbe()});
    if (!probe.waitForFinished(350)) {
        probe.kill();
        return -1;
    }
    const QByteArray bytes = probe.readAllStandardOutput();
    return bytes.size() == 1 && bytes[0] >= '0' && bytes[0] <= '3' ? bytes[0] - '0' : -1;
}

void sampleLeanDisplay(QObject* owner, const QString& adb, const QString& port,
                       const QString& serial, bool capture,
                       std::function<void(int, const QImage&)> done) {
    auto command = displayProbe();
    if (capture) {
        command += QStringLiteral("screencap -p && [ \"$d\" = \"$(display)\" ] || exit 1\n");
    }
    command += QStringLiteral("printf OK");
    auto* probe = new QProcess(owner);
    limitToStandardHandles(probe);
    probe->setStandardErrorFile(QProcess::nullDevice());
    auto complete = [probe, capture, done = std::move(done)] {
        probe->deleteLater();
        QByteArray bytes = probe->readAllStandardOutput();
        if (bytes.size() < 3 || bytes[0] < '0' || bytes[0] > '3' || !bytes.endsWith("OK")) {
            done(-1, {});
            return;
        }
        const int rotation = bytes[0] - '0';
        QImage image;
        if (capture) {
            bytes.chop(2);
            bytes.remove(0, 1);
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::ReadOnly);
            QImageReader reader(&buffer, "PNG");
            const QSize size = reader.size();
            if (!size.isEmpty() && size.width() <= 8192 && size.height() <= 8192) {
                image = reader.read();
            }
        }
        done(rotation, image);
    };
    QObject::connect(probe, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                     owner, complete);
    QObject::connect(probe, &QProcess::errorOccurred, owner, [complete](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) complete();
    });
    QObject::connect(probe, &QProcess::readyReadStandardOutput, probe, [probe] {
        if (probe->bytesAvailable() > 64 * 1024 * 1024) probe->kill();
    });
    QTimer::singleShot(3000, probe, [probe] { probe->kill(); });
    probe->start(adb, {"-P", port, "-s", serial, "exec-out", command});
}
#endif

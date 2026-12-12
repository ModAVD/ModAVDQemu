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

#include <QProcess>
#include <QRegularExpression>
#include <QTimer>

#include <utility>

#ifdef _WIN32
#include <QtGlobal>

#include <algorithm>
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
    stream->setArguments({"-P", port, "-s", serial, "shell",
            "since=$(date +%s.%N) || exit 1; "
#ifdef _WIN32
            // InputManager can still have the old viewport after the last
            // WindowManager notification. Snapshot the same source we watch.
            // Keep the viewport fallback for other dumpsys formats.
            "snapshot=$(dumpsys window displays | sed -n -E '"
            "/^[[:space:]]*Display: mDisplayId=0([[:space:]]|$)/,"
            "/^[[:space:]]*Display: /{ "
            "/^[[:space:]]*mRotation=[0-3]([[:space:]]|$)/p; }'); "
            "if [ -n \"$snapshot\" ]; then echo \"$snapshot\"; else "
#endif
            "dumpsys input | sed -n '/^[[:space:]]*Viewport INTERNAL: displayId=0,/p'; "
#ifdef _WIN32
            "fi; "
#endif
            "exec logcat -b system --uid=1000 -v raw -T \"$since\" "
            "-e '^Override config changes=.* for displayId=0$' "
            "WindowManager:I '*:S'"});
    stream->setStandardErrorFile(QProcess::nullDevice());
    QObject::connect(stream, &QProcess::readyReadStandardOutput, stream,
                     [stream, onRotation = std::move(onRotation)] {
        static const QRegularExpression snapshot(
                R"(^(?:mRotation=|Viewport INTERNAL: displayId=0, .* orientation=)([0-3])(?:[, ]|$))");
        static const QRegularExpression notification(
                R"(^Override config changes=.* mDisplayRotation=ROTATION_(0|90|180|270) .* for displayId=0$)");
        int rotation = -1;
        while (stream->canReadLine()) {
            const QString line = QString::fromUtf8(stream->readLine()).trimmed();
            auto match = snapshot.match(line);
            if (match.hasMatch()) {
                rotation = match.captured(1).toInt();
            } else if ((match = notification.match(line)).hasMatch()) {
                rotation = match.captured(1).toInt() / 90;
            }
        }
        if (rotation >= 0) {
            onRotation(rotation);
        }
    });

    const auto reconnect = [stream] {
        QTimer::singleShot(5000, stream, [stream] { stream->start(); });
    };
    QObject::connect(stream, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                     stream, reconnect);
    QObject::connect(stream, &QProcess::errorOccurred, stream,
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

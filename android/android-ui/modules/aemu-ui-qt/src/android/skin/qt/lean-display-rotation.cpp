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

void watchLeanDisplayRotation(QObject* owner, const QString& adb,
                              const QString& port, const QString& serial,
                              std::function<void(int)> onRotation) {
    // Subscribe from just before the snapshot so an app switch during the
    // query is included. A reconnect takes a new snapshot.
    auto* stream = new QProcess(owner);
    stream->setProgram(adb);
    stream->setArguments({"-P", port, "-s", serial, "shell",
            "since=$(date +%s.%N) || exit 1; "
            "dumpsys input | sed -n '/^[[:space:]]*Viewport INTERNAL: displayId=0,/p'; "
            "exec logcat -b system --uid=1000 -v raw -T \"$since\" "
            "-e '^Override config changes=.* for displayId=0$' "
            "WindowManager:I '*:S'"});
    stream->setStandardErrorFile(QProcess::nullDevice());
    QObject::connect(stream, &QProcess::readyReadStandardOutput, stream,
                     [stream, onRotation = std::move(onRotation)] {
        static const QRegularExpression snapshot(
                R"(^Viewport INTERNAL: displayId=0, .* orientation=([0-3]),)");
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
                     [reconnect](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            reconnect();
        }
    });
    stream->start();
}

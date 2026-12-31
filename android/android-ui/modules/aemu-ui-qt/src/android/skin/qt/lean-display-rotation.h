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
#pragma once

#include <functional>

#include <QString>

class QObject;
class QProcess;

// Restrict handle inheritance on Windows for each start of this process.
void limitToStandardHandles(QProcess* process);

// Observe display 0 of the specified guest for the lifetime of owner.
// A transition holds the picture and waits for a snapshot before input. A
// disconnected observer keeps the picture moving at the last angle, and
// input goes on at that angle; before the first snapshot there is none.
inline constexpr int kDisplayDisconnected = -1;
inline constexpr int kDisplayTurning = -2;
void watchLeanDisplayRotation(QObject* owner, const QString& adb,
                              const QString& port, const QString& serial,
                              std::function<void(int)> onRotation);

#ifdef _WIN32
class QImage;

// Called once, before showing a standalone window. Returns -1 on cold boot
// or when an already running display cannot be established promptly.
int attachedLeanDisplay(const QString& adb, const QString& port, const QString& serial);

// Check display 0 against the input viewport. A still screen may also
// need a fresh capture, bracketed by two matching observations.
void sampleLeanDisplay(QObject* owner, const QString& adb, const QString& port,
                       const QString& serial, bool capture,
                       std::function<void(int, const QImage&)> done);
#endif

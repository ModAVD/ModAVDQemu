// Copyright 2026 ModAVD contributors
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

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <functional>

namespace modavd::keymap {

constexpr qint64 kMaxDocumentBytes = 8 * 1024 * 1024;

bool hasEditorContext();
bool canEditMacro(bool release = false);
bool canEditMacroControls();
bool canEditSwipeToCursor();
bool canEditExtendedKeys();
bool canEditWheelAim();
bool canEditGuestKey(const QString& key);
#ifdef _WIN32
QString beginNextSession();
void recordingLibrary(QObject* owner, const QJsonObject& draft,
                      std::function<void(QJsonObject, QString)> finished);
void requestSnapshot(QObject* owner, quint32 epoch, std::function<void(QJsonObject)> finished);
QJsonObject windowCapabilities(bool hasKeyboard);
void reportWindowCapabilities(quintptr window, QJsonObject capabilities,
                              const QJsonObject& runtime = {});
#endif
bool isStandaloneSnapshot();
void saveDraftCopy(QObject* owner, const QString& path, const QJsonObject& document,
                      std::function<void(QString)> finished);
QJsonObject loadDocument(QString* error);
void saveDocument(QObject* owner, const QJsonObject& document,
                  std::function<void(QJsonObject, QString)> finished, bool upgrade = false);

}  // namespace modavd::keymap

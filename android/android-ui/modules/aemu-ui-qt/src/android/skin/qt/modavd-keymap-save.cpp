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
#include "android/skin/qt/modavd-keymap-save.h"
#include "android/skin/qt/lean-title-bar.h"
#include "android/skin/qt/modavd-keymap.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QTimer>
#include <QUuid>

#ifdef _WIN32
#include <windows.h>
#endif

#include <utility>

namespace modavd::keymap {
namespace {

QString message(const char* english, const char* chinese) {
    return QString::fromUtf8(leanChinese() ? chinese
                                                                              : english);
}

// Set only for a visible, decoupled Fishtank client. The legacy variables
// keep their original meaning for Classic, standalone and older windows.
QJsonObject nextContext;
QString documentPath() {
    return nextContext.isEmpty() ? qEnvironmentVariable("MODAVD_KEYMAP_DOCUMENT")
                                 : nextContext.value("document").toString();
}
QString managerRoot() {
    return nextContext.isEmpty() ? qEnvironmentVariable("MODAVD_KEYMAP_ROOT")
                                 : nextContext.value("root").toString();
}
QString managerCli() {
    return nextContext.isEmpty() ? qEnvironmentVariable("MODAVD_KEYMAP_CLI")
                                 : nextContext.value("cli").toString();
}
int instanceIndex(bool* valid = nullptr) {
    if (nextContext.isEmpty()) return qEnvironmentVariableIntValue("MODAVD_KEYMAP_INSTANCE", valid);
    if (valid) *valid = true;
    return nextContext.value("instance").toInt();
}
bool managedProtocol() {
    return !nextContext.isEmpty() || qgetenv("MODAVD_KEYMAP_MANAGER_PROTOCOL") == "1";
}

// Owned by the single EmulatorQtWindow on its UI thread.
QSet<int> windowEditableGuestKeys;
bool windowEditableSwipeToCursor = false;
bool windowEditableExtendedKeys = false;
bool windowEditableWheelAim = false;

QString bindingEditError(const QJsonObject& document) {
    auto profiles = document.value("profiles").toArray();
    profiles.append(document.value("replacementBackup").toObject().value("profile"));
    for (const auto profile : profiles) {
        for (const auto binding : profile.toObject().value("bindings").toArray()) {
            const auto action = binding.toObject().value("action").toObject();
            const auto code = binding.toObject().value("trigger").toObject().value("code").toString();
            if (!canEditWheelAim() && (action.value("type") == "aim" || modavdWheelKey(code)))
                return message("Update the window and ModAVD Manager to use wheel and aim bindings.",
                               "请更新窗口和 ModAVD 管理器以使用滚轮映射和方向技能。");
            if (!canEditExtendedKeys()) {
                const auto trigger = binding.toObject().value("trigger").toObject();
                for (const auto* name : {"code", "up", "down", "left", "right"})
                    if (modavdExtendedKey(trigger.value(name).toString()))
                        return message("Update the window and ModAVD Manager to use extended keys.",
                                       "请更新窗口和 ModAVD 管理器以使用扩展键位。");
            }
            if (action.value("type") == "swipeToCursor" && !canEditSwipeToCursor())
                return message("This window and ModAVD Manager must both support Swipe to cursor.",
                               "此窗口和 ModAVD 管理器都需要支持“滑动到鼠标位置”。");
            if (action.value("type") == "guestKey" && !canEditGuestKey(action.value("key").toString()))
                return message("This window and ModAVD Manager must support all Android keys in this keymap.",
                               "此窗口和 ModAVD 管理器需要支持方案中的所有 Android 按键。");
        }
    }
    return {};
}

QJsonObject checkedDocument(const QJsonObject& document) {
    const bool macroDocument = nextContext.value("maxSchemaVersion") == 2 &&
            document.value("schemaVersion") == 2 && document.value("macros").isArray();
    if ((!macroDocument && document.value("schemaVersion").toInt() != 1) ||
        document.value("revision").toInteger(-1) < 0 ||
        !document.value("enabled").isBool() ||
        !document.value("activeProfileId").isString() ||
        !document.value("profiles").isArray()) {
        return {};
    }
    return document;
}

#ifdef _WIN32
// The CLI wraps a compact document in {"ok":true,"data":...} and a newline.
constexpr auto kMaxReplyBytes = kMaxDocumentBytes + sizeof("{\"ok\":true,\"data\":}\n");

class ChildProcessScope {
   public:
    ChildProcessScope() : mJob(CreateJobObjectW(nullptr, nullptr)) {
        if (mJob) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(mJob, JobObjectExtendedLimitInformation, &limits,
                                         sizeof(limits))) {
                CloseHandle(mJob);
                mJob = nullptr;
            }
        }
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        mAttributes = static_cast<PPROC_THREAD_ATTRIBUTE_LIST>(
            HeapAlloc(GetProcessHeap(), 0, size));
        if (mAttributes && !InitializeProcThreadAttributeList(mAttributes, 1, 0, &size)) {
            HeapFree(GetProcessHeap(), 0, mAttributes);
            mAttributes = nullptr;
        }
    }

    ~ChildProcessScope() {
        if (mJob) {
            CloseHandle(mJob);
        }
        if (mAttributes) {
            DeleteProcThreadAttributeList(mAttributes);
            HeapFree(GetProcessHeap(), 0, mAttributes);
        }
    }

    void restrictHandles(QProcess::CreateProcessArguments* args) {
        mStartup.StartupInfo = *args->startupInfo;
        mHandles[0] = mStartup.StartupInfo.hStdInput;
        mHandles[1] = mStartup.StartupInfo.hStdOutput;
        mHandles[2] = mStartup.StartupInfo.hStdError;
        if (!mJob || !mAttributes ||
            !UpdateProcThreadAttribute(mAttributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       mHandles, sizeof(mHandles), nullptr, nullptr)) {
            // Fail process creation without ever falling back to broad inheritance.
            args->applicationName = L"?";
            args->inheritHandles = FALSE;
            return;
        }
        mStartup.StartupInfo.cb = sizeof(mStartup);
        mStartup.lpAttributeList = mAttributes;
        args->startupInfo = &mStartup.StartupInfo;
        args->flags |= EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED;
        mProcess = args->processInformation;
    }

    bool resume() const {
        return mProcess && AssignProcessToJobObject(mJob, mProcess->hProcess) &&
               ResumeThread(mProcess->hThread) != DWORD(-1);
    }

   private:
    HANDLE mJob = nullptr;
    HANDLE mHandles[3]{};
    PPROC_THREAD_ATTRIBUTE_LIST mAttributes = nullptr;
    STARTUPINFOEXW mStartup{};
    PROCESS_INFORMATION* mProcess = nullptr;
};

class SaveProcess : public QProcess {
   public:
    SaveProcess(QObject* owner, std::function<void(QJsonObject, QString)> finished,
                bool recordings = false)
        : QProcess(owner), mFinished(std::move(finished)), mRecordings(recordings) {
        setCreateProcessArgumentsModifier([this](CreateProcessArguments* args) {
            args->applicationName = reinterpret_cast<const wchar_t*>(mExecutable.utf16());
            mChild.restrictHandles(args);
        });
        mDeadline.setSingleShot(true);
        connect(&mDeadline, &QTimer::timeout, this, [this] {
            abortSave(message("Saving timed out. Your draft is still open.",
                              "保存超时，草稿仍然保留。"));
        });
        connect(this, &QProcess::errorOccurred, this, [this](ProcessError error) {
            if (error == FailedToStart) {
                complete({}, message("Could not start the ModAVD keymap CLI.",
                                     "无法启动 ModAVD 按键映射命令行。"));
            } else if (error == WriteError) {
                abortSave(message("Could not send the draft to ModAVD.",
                                  "无法将草稿发送给 ModAVD。"));
            }
        });
        connect(this, &QProcess::readyReadStandardOutput, this, [this] {
            mOutput += readAllStandardOutput();
            if (mOutput.size() > kMaxReplyBytes) {
                abortSave(message("The response from ModAVD is too large.",
                                  "ModAVD 返回的数据过大。"));
            }
        });
        connect(this, &QProcess::readyReadStandardError, this, [this] {
            mErrors += readAllStandardError();
            if (mErrors.size() > 65536) {
                abortSave(message("ModAVD returned too much error output.",
                                  "ModAVD 返回的错误信息过多。"));
            }
        });
        connect(this, qOverload<int, ExitStatus>(&QProcess::finished), this,
                [this](int code, ExitStatus status) {
                    if (!mFailure.isEmpty()) {
                        complete({}, mFailure);
                        return;
                    }
                    mOutput += readAllStandardOutput();
                    mErrors += readAllStandardError();
                    if (mOutput.size() > kMaxReplyBytes) {
                        complete({}, message("The response from ModAVD is too large.",
                                             "ModAVD 返回的数据过大。"));
                        return;
                    }
                    const auto reply = QJsonDocument::fromJson(mOutput).object();
                    if (status != NormalExit || code != 0) {
                        const auto error = reply.value("error").toObject();
                        const auto reason = error.value("details").toObject().value("reason");
                        if (mRecordings && reason == "revision_conflict") {
                            complete({}, message("Recordings changed. Reopen the library and try again.",
                                                 "录制库已更新，请重新打开后再试。"));
                            return;
                        }
                        if (reason == "revision_conflict") {
                            complete({}, message("The saved profiles changed. Save a copy of your draft before reloading.",
                                                 "方案已被其他操作更新。请先另存草稿，再重新加载。"));
                            return;
                        }
                        if (reason == "locked") {
                            complete({}, message("The instance configuration is busy. Try saving again.",
                                                 "实例配置正被占用，请稍后重试保存。"));
                            return;
                        }
                        const QString details = error.value("message").toString(
                            QString::fromUtf8(mErrors.left(2048)).trimmed()).left(2048);
                        complete({}, details.isEmpty()
                                         ? message("ModAVD could not save the draft.",
                                                   "ModAVD 无法保存草稿。")
                                         : details);
                        return;
                    }
                    const auto data = reply.value("data").toObject();
                    QJsonObject saved;
                    if (reply.value("ok").toBool()) {
                        if (!mRecordings) saved = checkedDocument(data);
                        else if (data["format"] == "modavd-record" && data["schemaVersion"] == 1 &&
                                 data["revision"].isDouble() && data["recordings"].isArray())
                            saved = data;
                    }
                    complete(
                        saved,
                        saved.isEmpty()
                            ? message("ModAVD returned an invalid save response. Reload "
                                      "before retrying.",
                                      "ModAVD 返回了无效的保存结果。重试前请重新加载。")
                            : QString());
                });
    }

    ~SaveProcess() override {
        // QProcess waits for a running child in its destructor. Its signals
        // must not reach callbacks owned by the editor being destroyed.
        disconnect(this, nullptr, this, nullptr);
        if (state() != NotRunning) {
            kill();
        }
    }

    void begin(const QString& cli, const QStringList& args, QByteArray bytes, int timeoutMs = 10000) {
        connect(this, &QProcess::started, this, [this, bytes = std::move(bytes)] {
            if (!mChild.resume()) {
                abortSave(message("Could not isolate the ModAVD keymap CLI.",
                                  "无法隔离 ModAVD 按键映射命令行。"));
                return;
            }
            if (write(bytes) != bytes.size()) {
                abortSave(message("Could not send the draft to ModAVD.",
                                  "无法将草稿发送给 ModAVD。"));
                return;
            }
            closeWriteChannel();
        });
        mExecutable = QDir::toNativeSeparators(cli);
        mDeadline.start(timeoutMs);
        start(cli, args + QStringList{"--json"});
    }

   private:
    void abortSave(QString reason) {
        if (mFailure.isEmpty()) {
            mFailure = std::move(reason);
        }
        kill();
    }

    void complete(QJsonObject document, QString error) {
        mDeadline.stop();
        if (!mFinished) {
            return;
        }
        auto finished = std::move(mFinished);
        deleteLater();
        finished(std::move(document), std::move(error));
    }

    ChildProcessScope mChild;
    std::function<void(QJsonObject, QString)> mFinished;
    const bool mRecordings;
    QTimer mDeadline;
    QString mExecutable;
    QByteArray mOutput;
    QByteArray mErrors;
    QString mFailure;
};
#endif

}  // namespace

bool canEditMacroControls() {
    return canEditMacro() && nextContext.value("features").toArray().contains("macro.controls.v2");
}

bool canEditMacro(bool release) {
    return nextContext.value("maxSchemaVersion") == 2 &&
           (!release || nextContext.value("features").toArray().contains("macro.pressRelease.v2"));
}

bool canEditGuestKey(const QString& key) {
    return windowEditableGuestKeys.contains(modavdKeymapGuestKeyCode(key)) && !isStandaloneSnapshot() &&
           managedProtocol();
}

bool canEditExtendedKeys() {
    return windowEditableExtendedKeys;
}
bool canEditWheelAim() {
    return windowEditableWheelAim;
}

bool canEditSwipeToCursor() {
    return windowEditableSwipeToCursor;
}

#ifdef _WIN32
QString beginNextSession() {
    const auto context = QJsonDocument::fromJson(
            qEnvironmentVariable("MODAVD_KEYMAP_NEXT").toUtf8()).object();
    const int instance = context.value("instance").toInt(-1);
    const QString root = context.value("root").toString();
    const QString document = context.value("document").toString();
    const QString expected = QDir(root).filePath(
            QStringLiteral("avd/mas_%1.avd/modavd-keymap.json").arg(instance));
    if (context.value("protocol") != 1 || context.value("session").toString().isEmpty() ||
        instance < 0 || !QDir::isAbsolutePath(root) ||
        !QDir::isAbsolutePath(context.value("cli").toString()) ||
        QDir::cleanPath(document).compare(QDir::cleanPath(expected), Qt::CaseInsensitive) != 0)
        return {};
    nextContext = context;
    return document;
}

void recordingLibrary(QObject* owner, const QJsonObject& draft,
                      std::function<void(QJsonObject, QString)> finished) {
    const bool write = !draft.isEmpty();
    const auto bytes = write ? QJsonDocument(draft).toJson(QJsonDocument::Compact) : QByteArray{};
    if (nextContext.isEmpty() || !QFileInfo(managerCli()).isFile()) {
        finished({}, message("Open the window from ModAVD Manager.", "请从管理器打开窗口。"));
        return;
    }
    if (!nextContext.value("features").toArray().contains("recordings.v1")) {
        finished({}, message("Update ModAVD Manager to use recordings.",
                             "请更新 ModAVD 管理器以使用操作录制。"));
        return;
    }
    if (bytes.size() > kMaxDocumentBytes) {
        finished({}, message("The recording library exceeds 8 MiB.", "录制库超过 8 MiB。"));
        return;
    }
    QStringList args{"--root", managerRoot(), "keymap", write ? "save-recordings" : "recordings",
                     QString::number(instanceIndex())};
    if (write) args << "--expect-revision" << QString::number(draft["revision"].toInteger());
    auto* process = new SaveProcess(owner, std::move(finished), true);
    process->begin(managerCli(), args, bytes, write ? 30000 : 10000);
}

void requestSnapshot(QObject* owner, quint32 epoch, std::function<void(QJsonObject)> finished) {
    if (nextContext.isEmpty() || !epoch || !QFileInfo(managerCli()).isFile()) {
        finished({});
        return;
    }
    const QJsonObject request{{"session", nextContext.value("session")}, {"guestEpoch", qint64(epoch)}};
    auto* process = new SaveProcess(owner, [done = std::move(finished)](QJsonObject doc, QString) {
        done(std::move(doc));
    });
    process->begin(managerCli(), {"--root", managerRoot(), "keymap", "window-load",
                                  QString::number(instanceIndex())},
                   QJsonDocument(request).toJson(QJsonDocument::Compact));
}

// Manager reads this NUL-terminated JSON from the windowed QEMU PE while stopped.
#pragma section(".mdkey", read)
__declspec(allocate(".mdkey")) static const char kKeymapCapabilities[] =
        R"({"protocol":1,"execute":["keymap.v1","guestKey.v1"],"edit":["keymap.v1","guestKey.v1"],"guestKeys":["ESCAPE"]})";

QJsonObject windowCapabilities(bool hasKeyboard) {
    auto capabilities = QJsonDocument::fromJson(QByteArray::fromRawData(
            kKeymapCapabilities, sizeof(kKeymapCapabilities) - 1)).object();
    if (!hasKeyboard) {
        capabilities.insert("execute", QJsonArray{"keymap.v1"});
        capabilities.insert("guestKeys", QJsonArray{});
    }
    if (!hasKeyboard || !managedProtocol())
        capabilities.insert("edit", QJsonArray{"keymap.v1"});
    if (nextContext.value("maxSchemaVersion") == 2) {
        for (const auto* operation : {"execute", "edit"}) {
            auto features = capabilities.value(operation).toArray();
            features.append("keymap.v2");
            features.append("macro.once.v2");
            if (canEditMacroControls()) features.append("macro.controls.v2");
            if (nextContext.value("features").toArray().contains("extendedKeys.v1"))
                features.append("extendedKeys.v1");
            if (nextContext.value("features").toArray().contains("wheelAim.v1"))
                features.append("wheelAim.v1");
            if (nextContext.value("features").toArray().contains("swipeToCursor.v1"))
                features.append("swipeToCursor.v1");
            if (nextContext.value("features").toArray().contains("macro.pressRelease.v2"))
                features.append("macro.pressRelease.v2");
            capabilities.insert(operation, features);
        }
    }
    return capabilities;
}

void reportWindowCapabilities(quintptr window, QJsonObject capabilities, const QJsonObject& runtime) {
    windowEditableGuestKeys.clear();
    windowEditableSwipeToCursor = false;
    windowEditableExtendedKeys = false;
    windowEditableWheelAim = false;
    if (!window) return;
    const auto hwnd = reinterpret_cast<HWND>(window);
    constexpr auto property = L"ModAVD.Keymap.Protocol";
    const auto protocol = reinterpret_cast<HANDLE>(1);
    constexpr auto epochProperty = L"ModAVD.Keymap.GuestEpoch";
    const auto epoch = reinterpret_cast<HANDLE>(quintptr(runtime.value("guestEpoch").toInteger()));
    const auto report = nextContext.isEmpty() ? qEnvironmentVariable("MODAVD_KEYMAP_CAPABILITY_REPORT")
                                               : documentPath() + ".capabilities.json";
    FILETIME created, exited, kernel, user;
    if (capabilities.value("protocol") != 1 || report.isEmpty() || isStandaloneSnapshot() ||
        (!nextContext.isEmpty() && !epoch) ||
        QDir::cleanPath(report).compare(QDir::cleanPath(documentPath() + ".capabilities.json"),
                                        Qt::CaseInsensitive) != 0 ||
        !GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        RemovePropW(hwnd, property);
        RemovePropW(hwnd, epochProperty);
        return;
    }
    const quint64 creationTime = (quint64(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    capabilities.insert("pid", qint64(GetCurrentProcessId()));
    capabilities.insert("creationTime", QString::number(creationTime));
    capabilities.insert("instance", instanceIndex());
    capabilities.insert("document", documentPath());
    if (!nextContext.isEmpty()) {
        auto next = runtime;
        next.insert("version", 1);
        next.insert("session", nextContext.value("session"));
        capabilities.insert("windowSession", next);
    }
    const auto bytes = QJsonDocument(capabilities).toJson(QJsonDocument::Compact);
    // Keep the receipt across show/resume only while the actual report still matches.
    QFile current(report);
    if (GetPropW(hwnd, property) != protocol || GetPropW(hwnd, epochProperty) != epoch ||
        !current.open(QIODevice::ReadOnly) ||
        current.read(bytes.size() + 1) != bytes || current.error() != QFileDevice::NoError) {
        current.close();
        RemovePropW(hwnd, property);
        RemovePropW(hwnd, epochProperty);
        QSaveFile file(report);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit() ||
            (epoch && !SetPropW(hwnd, epochProperty, epoch)) ||
            !SetPropW(hwnd, property, protocol)) return;
    }
    windowEditableGuestKeys = modavdKeymapGuestKeys(capabilities, "edit");
    windowEditableExtendedKeys = !nextContext.isEmpty() &&
            capabilities.value("edit").toArray().contains("extendedKeys.v1") &&
            capabilities.value("execute").toArray().contains("extendedKeys.v1");
    windowEditableWheelAim = !nextContext.isEmpty() &&
            capabilities.value("edit").toArray().contains("wheelAim.v1") &&
            capabilities.value("execute").toArray().contains("wheelAim.v1");
    windowEditableSwipeToCursor = !nextContext.isEmpty() &&
            capabilities.value("edit").toArray().contains("swipeToCursor.v1") &&
            capabilities.value("execute").toArray().contains("swipeToCursor.v1");
}
#endif

bool hasEditorContext() {
#ifdef _WIN32
    return QDir::isAbsolutePath(documentPath());
#else
    return false;
#endif
}

bool isStandaloneSnapshot() {
    if (!nextContext.isEmpty()) return false;
    const QString root = qEnvironmentVariable("MODAVD_KEYMAP_ROOT");
    const QString document = documentPath();
    bool validInstance = false;
    const int instance = qEnvironmentVariableIntValue("MODAVD_KEYMAP_INSTANCE", &validInstance);
    const auto owner = QJsonDocument::fromJson(
        qEnvironmentVariable("MODAVD_KEYMAP_MANAGED_CONTEXT").toUtf8()).object();
    return !validInstance || instance < 0 || !QDir::isAbsolutePath(root) ||
           !QDir::isAbsolutePath(document) || owner.value("root").toString() != root ||
           owner.value("instance").toInt(-1) != instance || owner.value("document").toString() != document;
}

void saveDraftCopy(QObject* owner, const QString& path, const QJsonObject& document,
                      std::function<void(QString)> finished) {
#ifdef _WIN32
    if (const auto error = bindingEditError(document); !error.isEmpty()) {
        finished(error);
        return;
    }
    const bool standalone = isStandaloneSnapshot();
    const QString suffix = standalone ? ".snapshot.json" : ".modavd-keymap.json";
    if (!QDir::isAbsolutePath(path) ||
        !path.endsWith(suffix, Qt::CaseInsensitive) ||
        QFileInfo(path).exists() ||
        QString::compare(QDir::cleanPath(path), QDir::cleanPath(documentPath()),
                         Qt::CaseInsensitive) == 0) {
        finished(message("Choose a new %1 file.", "请选择新的 %1 文件。").arg(suffix));
        return;
    }
    if (!standalone && document.value("profiles").toArray().isEmpty()) {
        finished(message("Add a profile before exporting.", "请先添加方案再导出。"));
        return;
    }
    QString cli = managerCli();
    if (cli.isEmpty() && standalone) {
        cli = QDir(QCoreApplication::applicationDirPath())
                  .absoluteFilePath("../../../../tools/modavd.exe");
    }
    if (!QDir::isAbsolutePath(cli) || !QFileInfo(cli).isFile()) {
        finished(message("The ModAVD keymap CLI is unavailable. Your draft is still open.",
                         "ModAVD 按键映射命令行不可用，草稿仍然保留。"));
        return;
    }
    auto draft = document;
    if (draft.value("activeProfileId") == QStringLiteral("")) {
        draft.insert("enabled", false);
    }
    draft.remove("replacementBackup");
    draft.remove("v1BackupRevision");
    draft.insert("revision", 0);
    const auto bytes = QJsonDocument(draft).toJson(QJsonDocument::Compact);
    if (bytes.size() > kMaxDocumentBytes) {
        finished(message("The keymap document is too large.", "按键映射文件过大。"));
        return;
    }
    auto* process = new SaveProcess(owner, [path, standalone, finished = std::move(finished)](
                                               QJsonObject copy, QString error) {
        if (!error.isEmpty()) {
            finished(error);
            return;
        }
        if (standalone) {
            const auto active = copy.value("activeProfileId");
            auto profiles = copy.value("profiles").toArray();
            for (auto entry : profiles) {
                auto profile = entry.toObject();
                const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (profile.value("id") == active) {
                    copy.insert("activeProfileId", id);
                }
                profile.insert("id", id);
                auto bindings = profile.value("bindings").toArray();
                for (auto row : bindings) {
                    auto binding = row.toObject();
                    binding.insert("id", QUuid::createUuid().toString(QUuid::WithoutBraces));
                    row = binding;
                }
                profile.insert("bindings", bindings);
                entry = profile;
            }
            copy.insert("profiles", profiles);
        } else {
            // Import assigns new profile and binding IDs at the destination.
            const auto macros = copy.value("macros").toArray();
            QJsonObject exchange{{"format", "modavd-keymap"}, {"schemaVersion", macros.isEmpty() ? 1 : 2},
                                 {"profiles", copy.value("profiles")}};
            if (!macros.isEmpty()) exchange.insert("macros", macros);
            copy = exchange;
        }
        const auto output = QJsonDocument(copy).toJson(QJsonDocument::Compact);
        if (output.size() > kMaxDocumentBytes) {
            finished(message("The keymap document is too large.", "按键映射文件过大。"));
            return;
        }
        QString temp;
        {
            QTemporaryFile file(QFileInfo(path).absolutePath() + "/.modavd-XXXXXX.tmp");
            if (file.open() && file.write(output) == output.size() && file.flush()) {
                temp = file.fileName();
                file.setAutoRemove(false);
            }
        }
        // Destroy QTemporaryFile to release its Windows handle before renaming.
        // Without REPLACE_EXISTING a competing creator keeps its file.
        if (!temp.isEmpty()) {
            if (MoveFileExW(reinterpret_cast<LPCWSTR>(temp.utf16()),
                            reinterpret_cast<LPCWSTR>(path.utf16()), MOVEFILE_WRITE_THROUGH)) {
                finished({});
                return;
            }
            QFile::remove(temp);
        }
        finished(message("Could not create the copy. Your draft is still open.",
                         "无法创建副本，草稿仍然保留。"));
    });
    // The GUI launcher forwards keymap callbacks only with the --root prefix.
    // validate never opens an instance or resolves this root.
    const auto root = standalone ? qEnvironmentVariable("MODAVD_KEYMAP_ROOT", QFileInfo(cli).absolutePath()) : managerRoot();
    process->begin(cli, {"--root", root, "keymap", "validate"}, bytes);
#else
    Q_UNUSED(owner);
    Q_UNUSED(path);
    Q_UNUSED(document);
    finished(message("Keymap snapshots require Windows.", "按键映射快照需要 Windows。"));
#endif
}

QJsonObject loadDocument(QString* error) {
    QFile file(documentPath());
    if (!file.exists()) {
        return {{"schemaVersion", 1},      {"revision", 0},      {"enabled", false},
                {"activeProfileId", ""},   {"showHints", false}, {"hintOpacity", 0.75},
                {"profiles", QJsonArray{}}};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        *error = message("Could not read the keymap document.", "无法读取按键映射文件。");
        return {};
    }
    const auto bytes = file.read(kMaxDocumentBytes + 1);
    const auto document = bytes.size() <= kMaxDocumentBytes
        ? checkedDocument(QJsonDocument::fromJson(bytes).object()) : QJsonObject();
    *error = bindingEditError(document);
    if (!error->isEmpty()) return {};
    if (document.isEmpty()) {
        *error = message("The keymap document has an invalid or unsupported format.",
                         "按键映射文件的格式无效或不受支持。");
    }
    return document;
}

void saveDocument(QObject* owner, const QJsonObject& document,
                  std::function<void(QJsonObject, QString)> finished, bool upgrade) {
#ifdef _WIN32
    if (const auto error = bindingEditError(document); !error.isEmpty()) {
        finished({}, error);
        return;
    }
    const QString cli = managerCli();
    const QString root = managerRoot();
    bool validInstance = false;
    const int instance = instanceIndex(&validInstance);
    if (!isStandaloneSnapshot() && QDir::isAbsolutePath(cli) && QFileInfo(cli).isFile() &&
        QDir::isAbsolutePath(root) && validInstance && instance >= 0) {
        const QByteArray bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
        if (bytes.size() > kMaxDocumentBytes) {
            finished({},
                     message("The keymap document is too large.", "按键映射文件过大。"));
            return;
        }
        auto* process = new SaveProcess(owner, std::move(finished));
        QStringList args{"--root", root, "keymap", "save", QString::number(instance),
                         "--expect-revision", QString::number(document.value("revision").toInteger())};
        if (upgrade) args.append("--upgrade-v2");
        process->begin(cli, args,
                       bytes, 15000);  // The CLI waits up to ten seconds for the instance config lock.
        return;
    }
#else
    Q_UNUSED(owner);
    Q_UNUSED(document);
#endif
    finished({},
             message("The ModAVD keymap CLI is unavailable. Your draft is still open.",
                     "ModAVD 按键映射命令行不可用，草稿仍然保留。"));
}

}  // namespace modavd::keymap

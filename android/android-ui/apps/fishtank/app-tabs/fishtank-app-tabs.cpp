// Copyright 2026 wess09
// SPDX-License-Identifier: Apache-2.0
#include "app-tabs/fishtank-app-tabs.h"

#include "app-tabs/modavd-app-tasks.h"
#include "android/skin/qt/emulator-qt-window.h"
#include "android/skin/qt/lean-title-bar.h"
#include "android/skin/qt/tool-window.h"

#include "absl/log/log.h"

#include <QCoreApplication>
#include <QHash>
#include <QImage>
#include <QPixmap>
#include <QPushButton>

namespace android::fishtank {

void installAppTabs(EmulatorQtWindow& window,
                    const std::string& adbPath,
                    const std::string& requestedConsole,
                    const std::string& discoveredConsole,
                    const char* commandLineAdbPort) {
    auto* tools = window.toolWindow();
    auto* bar = tools ? tools->leanTitleBar() : nullptr;
    if (!bar) {
        return;
    }
    bar->enableAppTabs();

    const auto endpoint = modavd_app_tasks::managedEndpoint(
            QByteArray::fromStdString(requestedConsole),
            QByteArray::fromStdString(discoveredConsole),
            qgetenv("ANDROID_ADB_SERVER_PORT"),
            commandLineAdbPort ? QByteArray(commandLineAdbPort) : QByteArray());
    auto* tasks = endpoint && !adbPath.empty() ? new ModavdAppTasks(bar) : nullptr;

    auto* home = bar->homeButton();
    QObject::connect(bar, &LeanTitleBar::appTabActivated, bar,
                     [&window, home, tasks](const QString& token) {
        if (window.safeShutdownInProgress()) {
            return;
        }
        if (token.isEmpty()) {
            home->click();  // The existing Fishtank Home / All Apps mapping.
        } else if (tasks) {
            tasks->focus(token);
        }
    });
    if (!tasks) {
        return;
    }
    QObject::connect(home, &QPushButton::clicked, tasks, &ModavdAppTasks::homePressed);
    QObject::connect(bar, &LeanTitleBar::appTabClosed, tasks,
                     [&window, tasks](const QString& token) {
        if (!window.safeShutdownInProgress()) {
            tasks->close(token);
        }
    });
    QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
                     tasks, &ModavdAppTasks::stop);

    struct TabIcon {
        QByteArray rgba;
        QIcon icon;
    };
    tasks->onSnapshot = [bar, tasks, icons = QHash<QString, TabIcon>()]
            (const ModavdAppTaskSnapshot& snapshot, bool waiting) mutable {
        QList<LeanTitleBar::AppTab> tabs;
        QHash<QString, TabIcon> current;
        auto active = snapshot.homeFocused ? QString() : QStringLiteral("unavailable");
        for (const auto& task : snapshot.tasks) {
            const auto pkg = task.packageName();
            if (tasks->waitingForMetadata(pkg)) {
                continue;
            }
            const auto title = task.label.isEmpty() ? leanText("App", "应用") : task.label;
            QIcon icon;
            constexpr int side = ModavdAppTask::kIconSize;
            if (task.iconRgba.size() == side * side * 4) {
                auto& cached = icons[pkg];
                if (cached.rgba != task.iconRgba) {
                    cached.rgba = task.iconRgba;
                    const QImage image(reinterpret_cast<const uchar*>(cached.rgba.constData()),
                                       side, side, side * 4, QImage::Format_RGBA8888);
                    cached.icon = QIcon(QPixmap::fromImage(image.copy()));
                }
                current.insert(pkg, cached);
                icon = cached.icon;
            }
            tabs.append({task.token, title, icon, true});
            if (task.id == snapshot.focusedId) {
                active = task.token;
            }
        }
        icons = std::move(current);
        bar->setAppTabs(tabs, active, waiting);
        bar->setAppTabsEnabled(snapshot.ready);
    };
    tasks->onFailed = [&window](const ModavdAppTask& task, bool closing) {
        LOG(WARNING) << "ModAVD: Fishtank app tab action could not be confirmed";
        const auto name = task.label.isEmpty() ? task.packageName() : task.label;
        window.showLeanNotice((closing ? leanText("%1 did not close", "%1 没有关掉")
                                       : leanText("Could not switch to %1", "没有切换到 %1"))
                                      .arg(name));
    };
    tasks->onHomeFailed = [&window] {
        window.showLeanNotice(leanText("Could not go to the home screen", "没有回到桌面"));
    };
    tasks->onHomeAgain = [home] { home->click(); };
    // Tabs are on their way: until then the title bar says that Android starts.
    bar->setAppTabsEnabled(false);
    tasks->start(QString::fromStdString(adbPath), endpoint->serverPort, endpoint->serial);
}

}  // namespace android::fishtank

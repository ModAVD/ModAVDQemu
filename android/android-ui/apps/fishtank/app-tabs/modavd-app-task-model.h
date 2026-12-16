// Copyright 2026 wess09
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>

#include <optional>

struct ModavdAppTask {
    int id = -1;
    int user = -1;
    QString object;  // ActivityTaskManager's Task identity within this boot.
    QString component;
    QString token;   // Opaque id passed back by the title bar.
    QString label = {};
    QByteArray iconRgba = {};
    static constexpr int kIconSize = 48;

    QString packageName() const { return component.section('/', 0, 0); }
};

struct ModavdAppTaskSnapshot {
    QList<ModavdAppTask> tasks;
    // Includes non-selectable tasks, so a change of display or windowing mode
    // does not get misreported as a successful removal.
    QHash<int, QString> attached;
    QString boot;
    QString localeKey;  // Cache invalidation only; never interpolated into a shell script.
    int user = -1;
    int focusedId = -1;
    bool homeFocused = false;
    bool ready = false;
};

namespace modavd_app_tasks {

struct ManagedEndpoint {
    int serverPort;
    QString serial;
};
// A management launch supplies two copies of the port and a numeric instance
// identity. Standalone launches and mismatched discovery stay desktop-only.
std::optional<ManagedEndpoint> managedEndpoint(const QByteArray& requestedConsole,
                                               const QByteArray& discoveredConsole,
                                               const QByteArray& managedPort,
                                               const QByteArray& commandLinePort);

// A single ADB shell request. The boot and active user must agree both before
// and after the two ActivityTaskManager queries.
QString snapshotCommand();
std::optional<ModavdAppTaskSnapshot> parseSnapshot(const QByteArray& out);
bool sameTask(const ModavdAppTask& a, const ModavdAppTask& b);

// Used only after an independent host preflight. Recheck identity in the
// target shell immediately before mutating to narrow the task-id reuse race.
QString actionCommand(const ModavdAppTaskSnapshot& snapshot,
                      const ModavdAppTask& task,
                      bool remove);

}  // namespace modavd_app_tasks

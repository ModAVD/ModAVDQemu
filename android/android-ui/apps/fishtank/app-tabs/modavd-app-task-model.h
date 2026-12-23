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

// What was clicked and Android has not shown yet. A later click replaces
// |front|; closed apps add up.
struct Clicks {
    // The app to bring to the front, or the home screen.
    std::optional<ModavdAppTask> front;
    bool home = false;
    QList<ModavdAppTask> closed;

    bool empty() const { return !front && !home && closed.isEmpty(); }
};

// |snapshot| as it will be once Android has done what |clicks| ask for.
ModavdAppTaskSnapshot expected(ModavdAppTaskSnapshot snapshot, const Clicks& clicks);

// The app to show when |closing| goes: the one right of it in |shown|, else
// the one left of it, else none, which is the home screen.
std::optional<ModavdAppTask> neighbour(const ModavdAppTaskSnapshot& shown,
                                       const ModavdAppTask& closing);

// One ADB shell request that brings |front| to the front, removes |closed| and
// ends with a snapshot. The guest checks the identity of each task right
// before acting on it, so a reused task id is left alone; the snapshot may be
// as old as the last answer. Empty when a task is not one of |snapshot|'s kind.
QString actionCommand(const ModavdAppTaskSnapshot& snapshot,
                      const std::optional<ModavdAppTask>& front,
                      const QList<ModavdAppTask>& closed);

// Splits the answer to actionCommand(): |sent| gets the ids of the tasks the
// guest acted on, and the snapshot after them is returned.
QByteArray actionAnswer(const QByteArray& out, QList<int>* sent);

}  // namespace modavd_app_tasks

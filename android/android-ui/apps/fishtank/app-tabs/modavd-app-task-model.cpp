// Copyright 2026 wess09
// SPDX-License-Identifier: Apache-2.0
#include "app-tabs/modavd-app-task-model.h"

#include <QRegularExpression>

#include <algorithm>

namespace modavd_app_tasks {
namespace {

constexpr qsizetype kMaxSnapshotBytes = 2 * 1024 * 1024;
constexpr auto kVersion = "MODAVD_APP_TASKS_1";
constexpr auto kStacks = "MODAVD_STACKS";
constexpr auto kActivities = "MODAVD_ACTIVITIES";
constexpr auto kEnd = "MODAVD_SNAPSHOT_END";

const QRegularExpression kBoot(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\\z"));
const QRegularExpression kNumber(QStringLiteral("^(0|[1-9][0-9]{0,9})$"));
const QRegularExpression kObject(QStringLiteral("^[0-9a-f]{1,8}\\z"));
const QRegularExpression kComponent(QStringLiteral(
        "^[A-Za-z_][A-Za-z0-9_.]*/[A-Za-z_.$][A-Za-z0-9_.$]*\\z"));

struct Leaf {
    int user;
    int display;
    QString component;
};

struct ActivityTask {
    int user;
    int display;
    QString object;
    QString type;
    QString mode;
};

bool loadStackLeaves(const QStringList& lines,
                     qsizetype begin,
                     qsizetype end,
                     QHash<int, Leaf>& leaves,
                     QList<int>& order) {
    static const QRegularExpression root(QStringLiteral(
            R"(^RootTask id=[0-9]+ bounds=.* displayId=([0-9]+) userId=[0-9]+$)"));
    static const QRegularExpression leaf(QStringLiteral(
            R"(^  taskId=([0-9]+): (\S+) bounds=.* userId=([0-9]+) visible=(?:true|false)(?: topActivity=.*)?$)"));
    int display = -1;
    bool sawPrimary = false;
    for (qsizetype i = begin; i < end; ++i) {
        const auto& line = lines[i];
        if (line.trimmed().isEmpty()) {
            continue;
        }
        if (auto match = root.match(line); match.hasMatch()) {
            bool ok = false;
            display = match.captured(1).toInt(&ok);
            if (!ok) {
                return false;
            }
            sawPrimary |= display == 0;
            continue;
        }
        if (display >= 0 && line.startsWith(QStringLiteral(" configuration="))) {
            continue;
        }
        const auto match = leaf.match(line);
        if (display < 0 || !match.hasMatch()) {
            return false;
        }
        bool idOk = false;
        bool userOk = false;
        const int id = match.captured(1).toInt(&idOk);
        const int user = match.captured(3).toInt(&userOk);
        if (!idOk || !userOk || leaves.contains(id) || leaves.size() >= 4096) {
            return false;
        }
        leaves.insert(id, {user, display, match.captured(2)});
        order.append(id);
    }
    return sawPrimary && !leaves.isEmpty();
}

bool loadActivityTasks(const QStringList& lines,
                       qsizetype begin,
                       qsizetype end,
                       QHash<int, ActivityTask>& tasks,
                       int& resumed,
                       int& resumedUser) {
    static const QRegularExpression displayHeader(QStringLiteral(
            R"(^Display #([0-9]+) \(activities from top to bottom\):$)"));
    static const QRegularExpression taskRecord(QStringLiteral(
            R"(^\s+\* Task\{([0-9a-f]{1,8}) #([0-9]+)(?: name=[A-Za-z0-9_.:-]+)? type=([A-Za-z]+)(?: .+)? U=([0-9]+).* mode=([A-Za-z0-9_-]+)(?: .+)?\}$)"));
    static const QRegularExpression resumedRecord(QStringLiteral(
            R"(^  ResumedActivity: ActivityRecord\{[0-9a-f]+ u([0-9]+) \S+ t([0-9]+)\}$)"));

    if (begin == end ||
        lines[begin] != QStringLiteral("ACTIVITY MANAGER ACTIVITIES (dumpsys activity activities)")) {
        return false;
    }
    int display = -1;
    bool sawPrimary = false;
    for (qsizetype i = begin + 1; i < end; ++i) {
        const auto& line = lines[i];
        // The supervisor repeats the task tree as a diagnostic summary.
        // It has no display boundary and must not count as a second task.
        if (line == QStringLiteral("ActivityTaskSupervisor state:")) {
            break;
        }
        if (line.startsWith(QStringLiteral("Display #"))) {
            const auto match = displayHeader.match(line);
            bool ok = false;
            display = match.captured(1).toInt(&ok);
            if (!ok) {
                return false;
            }
            sawPrimary |= display == 0;
            continue;
        }
        if (line.trimmed().startsWith(QStringLiteral("* Task{"))) {
            const auto match = taskRecord.match(line);
            bool idOk = false;
            bool userOk = false;
            const int id = match.captured(2).toInt(&idOk);
            const int user = match.captured(4).toInt(&userOk);
            if (display < 0 || !idOk || !userOk || tasks.contains(id)) {
                return false;
            }
            tasks.insert(id, {user, display, match.captured(1), match.captured(3),
                              match.captured(5)});
            continue;
        }
        if (line.startsWith(QStringLiteral("  ResumedActivity:"))) {
            const auto match = resumedRecord.match(line);
            if (match.hasMatch()) {
                bool idOk = false;
                bool userOk = false;
                const int id = match.captured(2).toInt(&idOk);
                const int user = match.captured(1).toInt(&userOk);
                if (!idOk || !userOk || resumed != -1) {
                    return false;
                }
                resumed = id;
                resumedUser = user;
            }
        }
    }
    return sawPrimary && !tasks.isEmpty();
}

}  // namespace

std::optional<ManagedEndpoint> managedEndpoint(const QByteArray& requestedConsole,
                                               const QByteArray& discoveredConsole,
                                               const QByteArray& managedPort,
                                               const QByteArray& commandLinePort) {
    const auto parse = [](const QByteArray& text) {
        bool ok = false;
        const int num = text.toInt(&ok);
        return ok && num > 0 && num <= 65535 && text == QByteArray::number(num)
                ? num : 0;
    };
    const int console = parse(requestedConsole);
    const int port = parse(managedPort);
    if (!console || requestedConsole != discoveredConsole || !port || port == 5037 ||
        managedPort != commandLinePort) {
        return std::nullopt;
    }
    return ManagedEndpoint{port, QStringLiteral("emulator-%1").arg(console)};
}

QString snapshotCommand() {
    return QStringLiteral(
            "set -e\n"
            "printf '%s\\n' MODAVD_APP_TASKS_1\n"
            "getprop sys.boot_completed\n"
            "cat /proc/sys/kernel/random/boot_id\n"
            "am get-current-user\n"
            "printf '%s\\n' MODAVD_STACKS\n"
            "am stack list\n"
            "printf '%s\\n' MODAVD_ACTIVITIES\n"
            "dumpsys -t 2 activity activities\n"
            "printf '%s\\n' MODAVD_SNAPSHOT_END\n"
            "getprop sys.boot_completed\n"
            "cat /proc/sys/kernel/random/boot_id\n"
            "am get-current-user\n");
}

std::optional<ModavdAppTaskSnapshot> parseSnapshot(const QByteArray& out) {
    if (out.size() > kMaxSnapshotBytes || out.contains('\0')) {
        return std::nullopt;
    }
    QString s = QString::fromUtf8(out);
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (!s.endsWith('\n')) {
        return std::nullopt;
    }
    const auto lines = s.chopped(1).split('\n');
    if (lines.size() < 12 || lines[0] != QLatin1String(kVersion) ||
        lines[1] != QStringLiteral("1") || !kBoot.match(lines[2]).hasMatch() ||
        !kNumber.match(lines[3]).hasMatch() || lines[4] != QLatin1String(kStacks)) {
        return std::nullopt;
    }
    const auto acts = lines.indexOf(QLatin1String(kActivities), 5);
    const auto end = lines.size() - 4;
    if (acts < 0 || acts >= end || lines[end] != QLatin1String(kEnd) ||
        lines[1] != lines[end + 1] || lines[2] != lines[end + 2] ||
        lines[3] != lines[end + 3]) {
        return std::nullopt;
    }
    bool userOk = false;
    const int currentUser = lines[3].toInt(&userOk);
    if (!userOk) {
        return std::nullopt;
    }

    QHash<int, Leaf> leaves;
    QList<int> order;
    QHash<int, ActivityTask> tasks;
    int focused = -1;
    int focusedUser = -1;
    if (!loadStackLeaves(lines, 5, acts, leaves, order) ||
        !loadActivityTasks(lines, acts + 1, end, tasks, focused, focusedUser)) {
        return std::nullopt;
    }

    ModavdAppTaskSnapshot snapshot;
    snapshot.boot = lines[2];
    snapshot.user = currentUser;
    // Android 14's `am stack list` already includes the system locale list.
    // Its textual representation need not be a BCP-47 tag: compare it only.
    static const QRegularExpression locales(QStringLiteral(
            R"(^ configuration=\{[^\[\]\n]{0,140}\[([^\]\n]{1,160})\])"));
    for (qsizetype i = 5; i < acts; ++i) {
        const auto match = locales.match(lines[i]);
        if (match.hasMatch()) {
            snapshot.localeKey = match.captured(1);
            break;
        }
    }
    for (auto it = tasks.cbegin(); it != tasks.cend(); ++it) {
        snapshot.attached.insert(it.key(), it->object);
    }
    for (int id : order) {
        const auto leaf = leaves.constFind(id);
        const auto task = tasks.constFind(id);
        if (task == tasks.cend() || task->user != leaf->user ||
            task->display != leaf->display) {
            continue;  // It changed between the two queries; not actionable.
        }
        if (leaf->display != 0 || leaf->user != currentUser) {
            continue;
        }
        const bool hasFocus = focused == id && focusedUser == currentUser;
        if (task->type == QStringLiteral("home")) {
            snapshot.homeFocused |= hasFocus;
        } else if (id > 0 && task->type == QStringLiteral("standard") &&
                   task->mode == QStringLiteral("fullscreen") &&
                   kComponent.match(leaf->component).hasMatch()) {
            snapshot.tasks.append({id, currentUser, task->object, leaf->component, {}});
            if (hasFocus) {
                snapshot.focusedId = id;
            }
        }
    }
    snapshot.ready = true;
    return snapshot;
}

bool sameTask(const ModavdAppTask& a, const ModavdAppTask& b) {
    return a.id == b.id && a.user == b.user && a.object == b.object &&
           a.component == b.component;
}

ModavdAppTaskSnapshot expected(ModavdAppTaskSnapshot snapshot, const Clicks& clicks) {
    snapshot.tasks.removeIf([&clicks](const ModavdAppTask& task) {
        return std::any_of(clicks.closed.cbegin(), clicks.closed.cend(),
                           [&task](const auto& closed) { return sameTask(task, closed); });
    });
    if (clicks.home) {
        snapshot.homeFocused = true;
        snapshot.focusedId = -1;
    } else if (clicks.front) {
        snapshot.homeFocused = false;
        snapshot.focusedId = clicks.front->id;
    }
    return snapshot;
}

std::optional<ModavdAppTask> neighbour(const ModavdAppTaskSnapshot& shown,
                                       const ModavdAppTask& closing) {
    for (qsizetype i = 0; i < shown.tasks.size(); ++i) {
        if (!sameTask(shown.tasks[i], closing)) {
            continue;
        }
        if (i + 1 < shown.tasks.size()) {
            return shown.tasks[i + 1];
        }
        return i > 0 ? std::optional(shown.tasks[i - 1]) : std::nullopt;
    }
    return std::nullopt;
}

QString actionCommand(const ModavdAppTaskSnapshot& snapshot,
                      const std::optional<ModavdAppTask>& front,
                      const QList<ModavdAppTask>& closed) {
    const auto valid = [&snapshot](const ModavdAppTask& task) {
        return snapshot.user == task.user && task.id > 0 && task.user >= 0 &&
               kObject.match(task.object).hasMatch() &&
               kComponent.match(task.component).hasMatch();
    };
    if (!snapshot.ready || !kBoot.match(snapshot.boot).hasMatch() ||
        (front && !valid(*front)) ||
        !std::all_of(closed.cbegin(), closed.cend(), valid)) {
        return {};
    }
    // Only digits, hex and validated Android components can enter this
    // script. Single quotes protect '$' in Android nested class names.
    QString script = QStringLiteral(
            "guest() { [ \"$(getprop sys.boot_completed)\" = '1' ] && "
            "[ \"$(cat /proc/sys/kernel/random/boot_id)\" = '%1' ] && "
            "[ \"$(am get-current-user)\" = '%2' ]; }\n"
            "guest || exit 40\n"
            "stacks=\"$(am stack list)\"\n"
            "activities=\"$(dumpsys -t 2 activity activities)\"\n"
            "same() {\n"
            "printf '%s\\n' \"$stacks\" | awk -v leaf=\"  taskId=$1: $2 bounds=\" -v uid='%2' '"
            "/^RootTask id=/ { primary = ($0 ~ / displayId=0 /) } "
            "primary && index($0, leaf) == 1 && index($0, \" userId=\" uid \" visible=\") { ++n } "
            "END { exit(n != 1) }' || return 1\n"
            "printf '%s\\n' \"$activities\" | awk -v wanted=\"* Task{$3 #$1 \" -v uid='%2' '"
            "/^ActivityTaskSupervisor state:$/ { exit } "
            "/^Display #/ { primary = ($0 ~ /^Display #0 /) } "
            "{ sub(/^ +/, \"\") } "
            "primary && index($0, wanted) == 1 && substr($0, length(wanted) + 1) ~ /^(name=[A-Za-z0-9_.:-]+ )?type=standard / "
            "&& index($0, \" U=\" uid \" \") "
            "&& index($0, \" mode=fullscreen \") { ++n } "
            "END { exit(n != 1) }'\n"
            "}\n")
            .arg(snapshot.boot, QString::number(snapshot.user));
    const auto act = [&script](const ModavdAppTask& task, const char* command) {
        script += QStringLiteral(
                "same %1 '%2' '%3' && am %4 %1 >/dev/null 2>&1 && echo MODAVD_SENT %1\n")
                .arg(QString::number(task.id), task.component, task.object,
                     QLatin1String(command));
    };
    // First what comes to the front: closing the app before it would show the
    // home screen in between.
    if (front) {
        act(*front, "task focus");
    }
    for (const auto& task : closed) {
        act(task, "stack remove");
    }
    return script + snapshotCommand();
}

QByteArray actionAnswer(const QByteArray& out, QList<int>* sent) {
    static constexpr char kSent[] = "MODAVD_SENT ";
    qsizetype at = 0;
    while (out.mid(at, sizeof(kSent) - 1) == kSent) {
        const auto end = out.indexOf('\n', at);
        if (end < 0) {
            break;
        }
        sent->append(out.mid(at + sizeof(kSent) - 1, end - at - sizeof(kSent) + 1)
                             .trimmed().toInt());
        at = end + 1;
    }
    return out.mid(at);
}

}  // namespace modavd_app_tasks

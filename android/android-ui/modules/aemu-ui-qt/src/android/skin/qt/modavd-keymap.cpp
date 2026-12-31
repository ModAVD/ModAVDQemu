// Copyright 2026 ModAVD contributors. SPDX-License-Identifier: Apache-2.0
#include "android/skin/qt/modavd-keymap.h"

#include "android/skin/linux_keycodes.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <chrono>

namespace {
qint64 monotonicMilliseconds() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

qint64 nextWheelSample(qint64 now) {
    return now + 8 - now % 8;
}

int modifier(const QString& code) {
    if (code == "Control") return ModavdKeymap::Control;
    if (code == "Alt") return ModavdKeymap::Alt;
    if (code == "Shift") return ModavdKeymap::Shift;
    return 0;
}

int modifierKey(int scan) {
    switch (scan) {
        case 0x2a: return LINUX_KEY_LEFTSHIFT;
        case 0x36: return LINUX_KEY_RIGHTSHIFT;
        case 0x1d: return LINUX_KEY_LEFTCTRL;
        case 0x11d: return LINUX_KEY_RIGHTCTRL;
        case 0x38: return LINUX_KEY_LEFTALT;
        case 0x138: return LINUX_KEY_RIGHTALT;
    }
    return 0;
}

// Bit 8 is the Windows extended scan flag. Keep the keypad separate
// from both the number row and navigation cluster, even with Num Lock off.
constexpr struct {
    int scan;
    const char* code;
    const char* label;
} extendedKeyboard[] = {
    {0x0c, "Minus", "-"},
    {0x0d, "Equal", "="},
    {0x1a, "BracketLeft", "["},
    {0x1b, "BracketRight", "]"},
    {0x27, "Semicolon", ";"},
    {0x28, "Quote", "'"},
    {0x29, "Backquote", "`"},
    {0x2b, "Backslash", "\\"},
    {0x33, "Comma", ","},
    {0x34, "Period", "."},
    {0x35, "Slash", "/"},
    {0x37, "NumpadMultiply", "Num *"},
    {0x3b, "F1", "F1"},
    {0x3c, "F2", "F2"},
    {0x3d, "F3", "F3"},
    {0x3e, "F4", "F4"},
    {0x3f, "F5", "F5"},
    {0x40, "F6", "F6"},
    {0x41, "F7", "F7"},
    {0x42, "F8", "F8"},
    {0x43, "F9", "F9"},
    {0x44, "F10", "F10"},
    {0x47, "Numpad7", "Num 7"},
    {0x48, "Numpad8", "Num 8"},
    {0x49, "Numpad9", "Num 9"},
    {0x4a, "NumpadSubtract", "Num -"},
    {0x4b, "Numpad4", "Num 4"},
    {0x4c, "Numpad5", "Num 5"},
    {0x4d, "Numpad6", "Num 6"},
    {0x4e, "NumpadAdd", "Num +"},
    {0x4f, "Numpad1", "Num 1"},
    {0x50, "Numpad2", "Num 2"},
    {0x51, "Numpad3", "Num 3"},
    {0x52, "Numpad0", "Num 0"},
    {0x53, "NumpadDecimal", "Num ."},
    {0x56, "IntlBackslash", "ISO \\"},
    {0x57, "F11", "F11"},
    {0x58, "F12", "F12"},
    {0x64, "F13", "F13"},
    {0x65, "F14", "F14"},
    {0x66, "F15", "F15"},
    {0x67, "F16", "F16"},
    {0x68, "F17", "F17"},
    {0x69, "F18", "F18"},
    {0x6a, "F19", "F19"},
    {0x6b, "F20", "F20"},
    {0x6c, "F21", "F21"},
    {0x6d, "F22", "F22"},
    {0x6e, "F23", "F23"},
    {0x76, "F24", "F24"},
    {0x11c, "NumpadEnter", "Num Enter"},
    {0x135, "NumpadDivide", "Num /"},
    {0x147, "Home", "Home"},
    {0x149, "PageUp", "PageUp"},
    {0x14f, "End", "End"},
    {0x151, "PageDown", "PageDown"},
    {0x152, "Insert", "Insert"},
    {0x153, "Delete", "Delete"},
};

bool ordinaryKey(const QString& code) {
    if (code.size() == 4 && code.startsWith("Key"))
        return code.back() >= 'A' && code.back() <= 'Z';
    if (code.size() == 6 && code.startsWith("Digit"))
        return code.back() >= '0' && code.back() <= '9';
    static const QSet<QString> keys = {"Space", "Enter", "Tab", "Escape",
        "Backspace", "ArrowUp", "ArrowDown", "ArrowLeft", "ArrowRight"};
    return keys.contains(code) || !modavdExtendedKeyLabel(code).isEmpty();
}

bool mouseKey(const QString& code) {
    return modavdWheelKey(code) || code == "MouseMiddle" || code == "MouseBack" || code == "MouseForward" || code == "MouseRight";
}

bool point(const QJsonValue& value, QPointF* out) {
    const auto a = value.toArray();
    if (a.size() != 2) return false;
    const double x = a[0].toDouble(-1), y = a[1].toDouble(-1);
    if (x < 0 || x > 1 || y < 0 || y > 1) return false;
    *out = QPointF(x, y);
    return true;
}

bool validRotation(int rotation) {
    return rotation == 0 || rotation == 90 || rotation == 180 || rotation == 270;
}
}  // namespace

std::optional<QPointF> modavdKeymapCursorTarget(QRect display, QPoint cursor, QPointF from) {
    // Invert the touch output's inclusive pixel range, including the last row and column.
    const int dx = display.width() - 1, dy = display.height() - 1;
    if (dx <= 0 || dy <= 0 || !display.contains(cursor)) return {};
    const QPoint offset = cursor - display.topLeft();
    if (offset == QPoint(qRound(from.x() * dx), qRound(from.y() * dy))) return {};
    return QPointF(double(offset.x()) / dx, double(offset.y()) / dy);
}

std::optional<int> modavdKeymapSequenceRemainingMs(const QJsonObject& action) {
    const auto steps = action["steps"].toArray();
    if (action["type"] != "sequence" || action.size() != 2 || steps.isEmpty() || steps.size() > 64)
        return std::nullopt;
    int remaining = 60000;
    bool hasTap = false;
    for (const auto entry : steps) {
        const auto step = entry.toObject();
        const int duration = step["durationMs"].toInt();
        if (duration < 1 || duration > 10000 || duration > remaining) return std::nullopt;
        remaining -= duration;
        if (step["type"] == "tap") {
            QPointF position;
            if (step.size() != 3 || !point(step["point"], &position)) return std::nullopt;
            hasTap = true;
        } else if (step["type"] != "wait" || step.size() != 2) return std::nullopt;
    }
    if (!hasTap) return std::nullopt;
    return remaining;
}

QString modavdExtendedKeyLabel(const QString& code) {
    for (const auto& key : extendedKeyboard)
        if (code == key.code) return QString::fromLatin1(key.label);
    return {};
}

bool modavdWheelKey(const QString& code) {
    return code == "MouseWheelUp" || code == "MouseWheelDown";
}

bool modavdExtendedKey(const QString& code) {
    return code == "MouseMiddle" || !modavdExtendedKeyLabel(code).isEmpty();
}

bool modavdReservedKey(const QString& code, bool control, bool alt, bool shift) {
    return (code == "F11" && !control && !alt && !shift) ||
           (code == "Delete" && control && alt) ||
           (code == "Escape" && (control || alt)) ||
           (alt && (code == "Tab" || code == "Space" || code == "F4"));
}

QString modavdKeymapCodeForScan(int scan) {
    const char* row = nullptr;
    if (scan >= 0x10 && scan <= 0x19) row = "QWERTYUIOP" + (scan - 0x10);
    if (scan >= 0x1e && scan <= 0x26) row = "ASDFGHJKL" + (scan - 0x1e);
    if (scan >= 0x2c && scan <= 0x32) row = "ZXCVBNM" + (scan - 0x2c);
    if (row) return QStringLiteral("Key") + QLatin1Char(*row);
    if (scan >= 2 && scan <= 11)
        return QStringLiteral("Digit") + QString::number((scan - 1) % 10);
    switch (scan) {
        case 0x1: return "Escape";
        case 0xe: return "Backspace";
        case 0xf: return "Tab";
        case 0x1c: return "Enter";
        case 0x39: return "Space";
        case 0x148: return "ArrowUp";
        case 0x150: return "ArrowDown";
        case 0x14b: return "ArrowLeft";
        case 0x14d: return "ArrowRight";
        case 0x2a: case 0x36: return "Shift";
        case 0x1d: case 0x11d: return "Control";
        case 0x38: case 0x138: return "Alt";
        default:
            for (const auto& key : extendedKeyboard)
                if (key.scan == scan) return QString::fromLatin1(key.code);
            return {};
    }
}

int modavdKeymapGuestKeyCode(const QString& key) {
    return key == "ESCAPE" ? LINUX_KEY_ESC : 0;
}

QSet<int> modavdKeymapGuestKeys(const QJsonObject& capabilities, const QString& operation) {
    QSet<int> keys;
    if (capabilities["protocol"] != 1 ||
        !capabilities[operation].toArray().contains("guestKey.v1")) return keys;
    for (const auto name : capabilities["guestKeys"].toArray()) {
        if (const int code = modavdKeymapGuestKeyCode(name.toString())) keys.insert(code);
    }
    return keys;
}

bool modavdKeymapGuestKeyTrigger(const QJsonObject& trigger) {
    const auto code = trigger["code"].toString();
    const auto mods = trigger["modifiers"];
    return trigger["type"] == "button" && trigger["device"] == "keyboard" &&
           (mods.isUndefined() || (mods.isArray() && mods.toArray().isEmpty())) &&
           ordinaryKey(code) && (code.startsWith("Key") || code.startsWith("Digit") || code == "Space");
}

bool modavdKeymapViewportMatches(const QJsonObject& v, QSize size, int rotation) {
    const int w = v["width"].toInt(), h = v["height"].toInt();
    if (w < 1 || h < 1 || size.isEmpty() || !validRotation(rotation) ||
        v["displayId"].toInt(-1) != 0 || v["rotation"].toInt(-1) != rotation)
        return false;
    // At most one pixel of rounding on the scaled short edge.
    return std::abs(qint64(w) * size.height() - qint64(h) * size.width()) <=
           std::max(w, h);
}

ModavdKeymap::ModavdKeymap(QString path, Output output, Clock clock)
    : mPath(std::move(path)), mOutput(std::move(output)), mNow(clock ? clock : monotonicMilliseconds),
      mRecording(mNow, [this](const QString& op, int slot, QPointF point) {
          if (op == "BACK" || op == "HOME") {
              const int key = op == "BACK" ? LINUX_KEY_BACK : LINUX_KEY_HOME;
              mOutput.key(key, true);
              mOutput.key(key, false);
              return true;
          }
          // Keep replay owners outside the v2 macro owner range.
          const int owner = -4096 - slot;
          if (op == "touchDown") {
              if (!roomFor(1) || !beginContact(owner, point, mNow())) return false;
              mOutput.touch(Touch::Down, mContacts[owner].id, point);
          } else if (op == "touchMove") {
              move(owner, point);
          } else {
              if (mContacts.contains(owner)) mContacts[owner].position = point;
              end(owner);
          }
          return true;
      }, [this] { mOutput.changed(); }) {
    mTimer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&mTimer, &QTimer::timeout, &mTimer, [this] { tick(); });
    if (!mPath.isEmpty()) {
        mReadRetry.setSingleShot(true);
        QObject::connect(&mReadRetry, &QTimer::timeout, &mReadRetry,
                         [this] { readDocument(false); });
        mWatcher.addPath(QFileInfo(mPath).absolutePath());
        QObject::connect(&mWatcher, &QFileSystemWatcher::fileChanged, &mWatcher,
                         [this] { reload(); });
        QObject::connect(&mWatcher, &QFileSystemWatcher::directoryChanged, &mWatcher,
                         [this] {
            if (!mWatcher.files().contains(mPath) && QFileInfo::exists(mPath)) reload();
        });
    }
}

bool ModavdKeymap::validMacro(const QJsonObject& macro) {
    MacroPlan plan;
    return compileMacro(macro, &plan);
}

// Each binding runs at most one instance of an immutable plan. All edges in one frame
// share a deadline. Logical slots belong to the run, never to the guest.
bool ModavdKeymap::compileMacro(const QJsonObject& macro, MacroPlan* plan) {
    const bool paired = macro["mode"] == "pressRelease";
    const auto press = macro["onPress"].toArray();
    const auto release = macro["onRelease"].toArray();
    plan->holdLoop = macro["mode"] == "holdLoop";
    plan->toggleLoop = macro["mode"] == "toggleLoop";
    plan->restart = macro["reentry"] == "restart" && macro["mode"] == "once";
    int fields = paired ? 7 : 6;
    if (plan->holdLoop || plan->toggleLoop) {
        plan->interval = macro["loopIntervalMs"].toInt();
        if (plan->interval < 20 || plan->interval > 10000) return false;
        ++fields;
        if (macro.contains("loopCount")) {
            plan->count = macro["loopCount"].toInt();
            if (plan->count < 1 || plan->count > 10000) return false;
            ++fields;
        } else if (macro.contains("loopDurationMs")) {
            plan->duration = macro["loopDurationMs"].toInt();
            if (plan->duration < 1 || plan->duration > 86400000) return false;
            ++fields;
        }
    } else if (!paired && macro["mode"] != "once") return false;
    if (macro.size() != fields || macro.contains("onRelease") != paired ||
        macro["id"].toString().isEmpty() || !macro["viewport"].isObject() ||
        (!plan->restart && macro["reentry"] != "ignore") || macro["name"].toString().trimmed().isEmpty() ||
        press.isEmpty() || (paired && release.isEmpty()) || press.size() + release.size() > 256 ||
        !compilePhase(press, paired, &plan->press))
        return false;
    if (paired && (!compilePhase(release, false, &plan->release) ||
                   plan->press.last().at + plan->release.last().at > 60000)) return false;
    const auto nav = [](const MacroFrame& frame) { return frame.navigation != 0; };
    plan->navigation = std::any_of(plan->press.cbegin(), plan->press.cend(), nav) ||
                       std::any_of(plan->release.cbegin(), plan->release.cend(), nav);
    return true;
}

bool ModavdKeymap::compilePhase(const QJsonArray& steps, bool allowHeld, MacroPhase* plan) {
    std::array<int, 8> held;
    held.fill(-1);
    int at = 0;
    bool hasAction = false;
    plan->append(MacroFrame{});
    auto wait = [&](int ms) {
        at += ms;
        plan->append(MacroFrame{});
        plan->last().at = at;
    };
    auto up = [&](int slot) {
        if (held[slot] < 0 || held[slot] >= at) return false;
        plan->last().ups.append(slot);
        held[slot] = -1;
        return true;
    };
    for (const auto value : steps) {
        const auto step = value.toObject();
        const QString op = step["op"].toString();
        const int ms = step["durationMs"].toInt(-1);
        const bool timed = op == "wait" || op == "tap" || op == "hold" || op == "swipe";
        if (timed && (ms < 1 || ms > 10000 || at + ms > 60000)) return false;
        if (op == "wait") {
            if (step.size() != 2) return false;
            wait(ms);
            continue;
        }
        if (op == "systemKey") {
            if (step.size() != 2 || (step["key"] != "BACK" && step["key"] != "HOME") ||
                std::any_of(held.begin(), held.end(), [](int start) { return start >= 0; })) return false;
            plan->last().navigation = step["key"] == "HOME" ? LINUX_KEY_HOME : LINUX_KEY_BACK;
            hasAction = true;
            // Separate subsequent commands from the navigation event, even without a wait.
            wait(0);
            continue;
        }
        if (op == "releaseMacroTouches") {
            if (step.size() != 1) return false;
            bool released = false;
            for (int slot = 0; slot < 8; ++slot) {
                if (held[slot] < 0) continue;
                if (!up(slot)) return false;
                released = true;
            }
            if (!released) return false;
            continue;
        }
        const int slot = step["slot"].toInt(-1);
        if (slot < 0 || slot >= 8) return false;
        if (op == "touchUp") {
            if (step.size() != 2 || !up(slot)) return false;
            continue;
        }
        QPointF from, to;
        if (op == "swipe") {
            if (step.size() != 5 || !point(step["from"], &from) ||
                !point(step["to"], &to) || from == to) return false;
        } else if (step.size() != (timed ? 4 : 3) || !point(step["point"], &from)) {
            return false;
        }
        if (op == "touchMove") {
            if (held[slot] < 0 || held[slot] >= at) return false;
            plan->last().moves.append(std::make_pair(slot, from));
            continue;
        }
        if ((!timed && op != "touchDown") || held[slot] >= 0) return false;
        held[slot] = at;
        hasAction = true;
        plan->last().downs.append(std::make_pair(slot, from));
        if (!timed) continue;
        if (op == "swipe") {
            for (int elapsed = 0; elapsed < ms;) {
                const int interval = std::min(16, ms - elapsed);
                elapsed += interval;
                wait(interval);
                plan->last().moves.append(std::make_pair(slot, from + (to - from) * (double(elapsed) / ms)));
            }
        } else wait(ms);
        if (!up(slot)) return false;
    }
    return hasAction && (allowHeld ||
            std::all_of(held.begin(), held.end(), [](int start) { return start < 0; }));
}

bool ModavdKeymap::parseRules(const QJsonObject& p, const QJsonArray& macros, QVector<Rule>* rules) const {
    const auto viewport = p["viewport"].toObject();
    const QSize size(viewport["width"].toInt(), viewport["height"].toInt());
    if (!modavdKeymapViewportMatches(viewport, size, viewport["rotation"].toInt(-1)))
        return false;
    if (!p["bindings"].isArray() || p["bindings"].toArray().size() > 256) return false;
    QSet<QString> triggers, ids;
    QHash<QString, QJsonObject> library;
    QHash<QString, MacroPlan> compiled;
    for (const auto value : macros) {
        const auto macro = value.toObject();
        const auto id = macro["id"].toString();
        if (id.isEmpty() || library.contains(id)) return false;
        library.insert(id, macro);
    }
    int immediateMods = 0, chordMods = 0;
    for (const auto entry : p["bindings"].toArray()) {
        const auto binding = entry.toObject();
        const QString id = binding["id"].toString();
        if (id.isEmpty() || ids.contains(id)) return false;
        ids.insert(id);
        const auto a = binding["action"].toObject(), t = binding["trigger"].toObject();
        const QString type = a["type"].toString(), trigger = t["type"].toString();
        Rule r;
        if (type == "tap" || type == "hold") {
            r.action = type == "tap" ? Action::Tap : Action::Hold;
            if (!point(a["point"], &r.from)) return false;
        } else if (type == "macroRef") {
            const QString macroId = a["macroId"].toString();
            const auto macro = library.value(macroId);
            if ((trigger != "button" && trigger != "modifier") || a.size() != 2 || macro.isEmpty() ||
                macro["viewport"].toObject() != viewport) return false;
            if (!compiled.contains(macroId) && !compileMacro(macro, &compiled[macroId])) return false;
            r.action = Action::Macro;
            r.macro = compiled.value(macroId);
        } else if (type == "sequence") {
            if (trigger != "button" || !modavdKeymapSequenceRemainingMs(a)) return false;
            r.action = Action::Sequence;
            for (const auto entry : a["steps"].toArray()) {
                const auto step = entry.toObject();
                std::optional<QPointF> position;
                if (step["type"] == "tap") {
                    const auto coords = step["point"].toArray();
                    position = QPointF(coords[0].toDouble(), coords[1].toDouble());
                }
                r.steps.append(Step{position, step["durationMs"].toInt()});
            }
        } else if (type == "swipe" || type == "swipeToCursor") {
            r.action = Action::Swipe;
            r.toCursor = type == "swipeToCursor";
            if (!point(a["from"], &r.from)) return false;
            if (r.toCursor) {
                if (trigger != "button" || a.size() != 3) return false;
            } else if (!point(a["to"], &r.to)) return false;
        } else if (type == "joystick" || type == "ldPlayerJoystick" || type == "aim") {
            if (type == "aim" && (a.size() != 3 || trigger != "button")) return false;
            r.action = type == "aim" ? Action::Aim :
                       type == "joystick" ? Action::Joystick : Action::LdPlayerJoystick;
            r.radius = a["radius"].toDouble();
            if (!point(a["center"], &r.from) || r.radius <= 0 || r.radius > .5)
                return false;
            const double pixels = r.radius * std::min(size.width(), size.height());
            if (pixels / size.width() > std::min(r.from.x(), 1-r.from.x()) + 1e-12 ||
                pixels / size.height() > std::min(r.from.y(), 1-r.from.y()) + 1e-12)
                return false;
        } else if (type == "guestKey") {
            r.guestKey = modavdKeymapGuestKeyCode(a["key"].toString());
            if (a.size() != 3 || !r.guestKey || !modavdKeymapGuestKeyTrigger(t)) return false;
            if (a["mode"] == "hold") r.action = Action::GuestKeyHold;
            else if (a["mode"] == "pulse") r.action = Action::GuestKeyPulse;
            else return false;
        } else if (type == "systemKey") {
            if (a["key"] == "BACK") r.action = Action::Back;
            else if (a["key"] == "HOME") r.action = Action::Home;
            else return false;
        } else return false;
        if (r.action == Action::Tap || r.action == Action::Swipe) {
            r.duration = a["durationMs"].toInt();
            if (r.duration < 1 || r.duration > 10000) return false;
        }

        if ((r.action == Action::Joystick || r.action == Action::LdPlayerJoystick) != (trigger == "directional")) return false;
        QStringList codes;
        if (trigger == "button") {
            r.code = t["code"].toString();
            if (t["device"] == "mouse" ? !mouseKey(r.code) :
                t["device"] != "keyboard" || !ordinaryKey(r.code)) return false;
            if (modavdWheelKey(r.code) && (r.action == Action::Hold || r.action == Action::Aim ||
                r.macro.holdLoop || !r.macro.release.isEmpty())) return false;
            if (t.contains("modifiers") && !t["modifiers"].isArray()) return false;
            for (const auto v : t["modifiers"].toArray()) {
                const int bit = modifier(v.toString());
                if (!bit || (r.mods & bit)) return false;
                r.mods |= bit;
            }
            chordMods |= r.mods;
            codes.append(r.code);
        } else if (trigger == "directional") {
            for (const auto* name : {"up", "down", "left", "right"}) {
                const auto code = t[name].toString();
                if (!ordinaryKey(code)) return false;
                r.directions.append(code);
            }
            codes = r.directions;
        } else if (trigger == "modifier") {
            r.code = t["key"].toString();
            r.modifier = modifier(r.code);
            if (!r.modifier) return false;
            r.immediate = t["mode"] == "immediateHold";
            if (!r.immediate && t["mode"] != "isolatedTap") return false;
            if (!r.macro.release.isEmpty() ||
                r.immediate != (r.action == Action::Hold || r.macro.holdLoop)) return false;
            if (r.immediate) immediateMods |= r.modifier;
            codes.append(r.code);
        } else return false;
        for (const auto& code : codes) {
            if (modavdReservedKey(code, r.mods & Control, r.mods & Alt, r.mods & Shift)) return false;
            const QString key = QString::number(r.mods) + code;
            if (triggers.contains(key)) return false;
            triggers.insert(key);
        }
        rules->append(r);
    }
    return !(immediateMods & chordMods);
}

void ModavdKeymap::setError(const QString& error) {
    if (mError != error) {
        mError = error;
        mOutput.changed();
    }
}

bool ModavdKeymap::reload() {
    if (!mOutput.snapshot) return readDocument(true);
    if (!mWatcher.files().contains(mPath) && QFileInfo::exists(mPath)) mWatcher.addPath(mPath);
    ++mRequested;
    mLoading = true;
    cancel();
    mOutput.changed();
    if (mGuestRunning && !mInFlight) requestSnapshot();
    return false;
}

void ModavdKeymap::requestSnapshot(bool retryHandshake) {
    // One callback at a time. A new file event or VM transition invalidates
    // the result even when the selected profile and revision are unchanged.
    mInFlight = true;
    mOutput.snapshot(&mWatcher, mGuestEpoch, [this, serial = mRequested, retryHandshake](QJsonObject doc) {
        mInFlight = false;
        if (serial != mRequested) {
            if (mGuestRunning && mLoading) requestSnapshot();
            return;
        }
        // A cold launch may briefly fail to publish the receipt or start
        // the helper. Retry only this read, once, with no routing in between.
        if (retryHandshake && !mVerified && doc.isEmpty() && mGuestRunning) {
            QTimer::singleShot(250, &mWatcher, [this, serial] {
                if (serial != mRequested || !mGuestRunning || !mLoading || mInFlight) return;
                mOutput.changed();
                if (serial == mRequested && mGuestRunning && mLoading && !mInFlight)
                    requestSnapshot(false);
            });
            return;
        }
        mLoading = false;
        mVerified = !doc.isEmpty();
        applyDocument(doc);
    });
}

bool ModavdKeymap::reloadSaved(const QJsonObject& saved) {
    if (!mOutput.snapshot) return reload();
    // A successful editor save already supplied a validated document. It
    // cannot stand in for a handshake or overwrite a later external change.
    if (!mVerified || !mGuestRunning) return false;
    return readDocument(false, &saved);
}

bool ModavdKeymap::readDocument(bool retryOnReadError, const QJsonObject* saved) {
    QFile file(mPath);
    QJsonObject doc;
    if (mPath.isEmpty() || !file.exists()) {
        doc = {{"schemaVersion", 1}, {"revision", 0}, {"enabled", false},
               {"activeProfileId", ""}, {"profiles", QJsonArray()}};
    } else {
        if (!mWatcher.files().contains(mPath)) mWatcher.addPath(mPath);
        if (file.open(QIODevice::ReadOnly) && file.size() <= 8 * 1024 * 1024) {
            const auto bytes = file.read(8 * 1024 * 1024 + 1);
            if (file.error() == QFileDevice::NoError) doc = QJsonDocument::fromJson(bytes).object();
        }
        if (retryOnReadError && file.error() != QFileDevice::NoError) {
            if (!mReadRetry.isActive()) mReadRetry.start(200);
            return false;
        }
    }
    mReadRetry.stop();
    if (saved) {
        if (doc.isEmpty() || *saved != doc) return reload();
        ++mRequested;
        mLoading = false;
    }
    return applyDocument(doc);
}

bool ModavdKeymap::applyDocument(const QJsonObject& doc) {
    if (!doc.isEmpty() && mDocument == doc) {
        if (mOutput.snapshot) mOutput.changed();
        return true;
    }
    cancel();
    QJsonObject active;
    const auto activeId = doc["activeProfileId"].toString();
    for (const auto p : doc["profiles"].toArray()) {
        if (!activeId.isEmpty() && p.toObject()["id"] == activeId) active = p.toObject();
    }
    QVector<Rule> rules;
    const auto rev = doc["revision"].toInteger(-1);
    const bool v2 = doc["schemaVersion"] == 2 && mOutput.snapshot && mSupportsMacros &&
                    doc["macros"].isArray() && doc["macros"].toArray().size() <= 128;
    const bool valid = (v2 || (doc["schemaVersion"] == 1 && !doc.contains("macros"))) && rev >= 0 &&
        rev <= 9007199254740991LL && doc["profiles"].isArray() &&
        doc["profiles"].toArray().size() <= 128 && doc["enabled"].isBool() &&
        doc["activeProfileId"].isString() &&
        (active.isEmpty() ? (activeId.isEmpty() && !doc["enabled"].toBool())
                          : parseRules(active, doc["macros"].toArray(), &rules));
    if (!valid) {
        // A mixed or unreadable document cannot identify the desired profile.
        mRules.clear();
        mProfile = {};
        mDocument = {};
        mError = "file";
        mOutput.changed();
        return false;
    }
    mDocument = doc;
    mProfile = active;
    mRules = std::move(rules);
    mNeedsRelease = std::any_of(mRules.cbegin(), mRules.cend(), [](const Rule& r) {
        return !r.macro.release.isEmpty();
    });
    mError.clear();
    mDeferredModifiers = 0;
    mRequiredGuestKeys.clear();
    mNeedsCursor = false;
    mNeedsWheelAim = false;
    mNeedsExtendedKeys = false;
    mNeedsControls = false;
    for (const auto& r : mRules) {
        mNeedsCursor |= r.toCursor;
        mNeedsWheelAim |= r.action == Action::Aim || modavdWheelKey(r.code);
        mNeedsControls |= r.macro.needsControls() || (r.modifier && r.action == Action::Macro);
        mNeedsExtendedKeys |= modavdExtendedKey(r.code) ||
                std::any_of(r.directions.cbegin(), r.directions.cend(), modavdExtendedKey);
        mDeferredModifiers |= r.modifier | r.mods;
        if (r.guestKey) mRequiredGuestKeys.insert(r.guestKey);
    }
    mOutput.changed();
    return true;
}

bool ModavdKeymap::compatible() const {
    return !mDocument["enabled"].toBool() ||
        modavdKeymapViewportMatches(mProfile["viewport"].toObject(), mSize, mRotation);
}

bool ModavdKeymap::supportsCurrentActions() const {
    if (mNeedsControls && !mSupportsControls) return false;
    if (mNeedsExtendedKeys && !mSupportsExtendedKeys) return false;
    if (mNeedsWheelAim && !mSupportsWheelAim) return false;
    if (mNeedsCursor && !mSupportsCursor) return false;
    return mDocument["schemaVersion"] != 2 ||
           (mSupportsMacros && (!mNeedsRelease || mSupportsRelease));
}

bool ModavdKeymap::ready() const {
    return !mLoading && mDocument["enabled"].toBool() && mGuestRunning && !mPaused && !mEmergencyStopped && !mEditing &&
           supportsCurrentActions() &&
           mAvailableGuestKeys.contains(mRequiredGuestKeys) && compatible();
}

QJsonObject ModavdKeymap::runtime() const {
    if (!mOutput.snapshot) return {};
    const char* state = !mGuestRunning ? "guest_stopped" :
            mLoading ? "loading" :
            mDocument.isEmpty() ? "unavailable" :
            mEmergencyStopped ? "paused" :
            mEditing ? "editing" :
            mPaused ? "paused" :
            !mDocument["enabled"].toBool() ? "disabled" :
            (!mAvailableGuestKeys.contains(mRequiredGuestKeys) || !supportsCurrentActions()) ? "unsupported" :
            !compatible() ? "incompatible" :
            mTextMode ? "text" : "active";
    QJsonObject result{{"guestEpoch", qint64(mGuestEpoch)}, {"state", QString::fromLatin1(state)}};
    if (ready() && !mTextMode) {
        result.insert("appliedRevision", mDocument["revision"]);
        result.insert("activeProfileId", mDocument["activeProfileId"]);
    }
    return result;
}

QString ModavdKeymap::status(bool zh) const {
    if (mEmergencyStopped)
        return zh ? QStringLiteral("已急停，请在按键映射中解除") : "Stopped for this session. Resume in Key mapping.";
    if (mLoading && mGuestRunning)
        return zh ? QStringLiteral("正在核验按键方案") : "Checking key mapping";
    if (mError == "file") return zh ? QStringLiteral("已暂停，无法读取或应用方案") : "Paused: invalid or unreadable profile";
    if (mEditing) return zh ? QStringLiteral("编辑中") : "Editing";
    if (mPaused || !mDocument["enabled"].toBool())
        return zh ? QStringLiteral("已暂停") : "Paused";
    if (!mGuestRunning) return zh ? QStringLiteral("模拟器已暂停") : "Guest paused";
    if (mNeedsExtendedKeys && !mSupportsExtendedKeys)
        return zh ? QStringLiteral("已暂停，当前窗口不支持扩展键位") : "Paused: extended keys unavailable";
    if (mNeedsWheelAim && !mSupportsWheelAim)
        return zh ? QStringLiteral("已暂停，当前窗口不支持滚轮映射和方向技能") : "Paused: wheel and aim unavailable";
    if (mNeedsCursor && !mSupportsCursor)
        return zh ? QStringLiteral("已暂停，当前窗口不支持滑动到鼠标位置") : "Paused: Swipe to cursor unavailable";
    if (!supportsCurrentActions())
        return zh ? QStringLiteral("已暂停，当前窗口不支持宏") : "Paused: macros unavailable";
    if (!mAvailableGuestKeys.contains(mRequiredGuestKeys))
        return zh ? QStringLiteral("已暂停，当前设备不支持所需的 Android 按键") : "Paused: Android key unavailable";
    if (!ready()) return zh ? QStringLiteral("已暂停，请适配当前画面") : "Paused: adapt to the current display";
    if (mTextMode) return zh ? QStringLiteral("文字输入") : "Text input";
    if (mError == "late") return zh ? QStringLiteral("宏因延迟过大而停止") : "Macro stopped after a delay";
    if (mError == "slots") return zh ? QStringLiteral("触点已满") : "No free touch point";
    if (mLooping) return zh ? QStringLiteral("宏循环中，点击急停可停止全部映射") : "Macro looping. Stop to cancel all mappings.";
    return zh ? QStringLiteral("已生效 · %1（版本 %2）").arg(mProfile["name"].toString()).arg(mDocument["revision"].toInteger())
              : QStringLiteral("Active · %1 (revision %2)").arg(mProfile["name"].toString()).arg(mDocument["revision"].toInteger());
}

void ModavdKeymap::viewportChanged(QSize size, int rotation) {
    if (size == mSize && rotation == mRotation) return;
    // A window that changes its size drops its surface and gets a new one of
    // the same viewport. Only another viewport ends a capture.
    const QSize next = size.isEmpty() ? mSize : size;
    if (mRecording.captures(next.width(), next.height(), rotation)) inputLost(true);
    else cancel();
    mSize = size;
    mRotation = rotation;
    mOutput.changed();
}

void ModavdKeymap::setCapabilities(const QJsonObject& capabilities) {
    const auto available = modavdKeymapGuestKeys(capabilities, "execute");
    const auto execute = capabilities["execute"].toArray();
    const bool macros = mOutput.snapshot && capabilities["protocol"] == 1 &&
                        execute.contains("keymap.v2") && execute.contains("macro.once.v2");
    const bool controls = macros && execute.contains("macro.controls.v2");
    const bool release = macros && execute.contains("macro.pressRelease.v2");
    const bool wheelAim = mOutput.snapshot && mOutput.cursorTarget && capabilities["protocol"] == 1 &&
                          execute.contains("keymap.v1") && execute.contains("wheelAim.v1");
    const bool cursor = mOutput.snapshot && mOutput.cursorTarget && capabilities["protocol"] == 1 &&
                        execute.contains("keymap.v1") && execute.contains("swipeToCursor.v1");
    const bool extended = mOutput.snapshot && capabilities["protocol"] == 1 &&
                          execute.contains("keymap.v1") && execute.contains("extendedKeys.v1");
    if (mSupportsControls == controls && mSupportsExtendedKeys == extended && mAvailableGuestKeys == available && macros == mSupportsMacros &&
        release == mSupportsRelease && cursor == mSupportsCursor && wheelAim == mSupportsWheelAim) return;
    mSupportsWheelAim = wheelAim;
    mSupportsControls = controls;
    mSupportsExtendedKeys = extended;
    mSupportsCursor = cursor;
    mSupportsMacros = macros;
    mSupportsRelease = release;
    mAvailableGuestKeys = available;
    if (!available.contains(mRequiredGuestKeys) || !supportsCurrentActions()) cancel();
    mOutput.changed();
}

void ModavdKeymap::setEditing(bool value) {
    if (mEditing == value) return;
    cancel();
    mEditing = value;
    mOutput.changed();
}

void ModavdKeymap::setPaused(bool value) {
    if (mPaused == value) return;
    cancel();
    mPaused = value;
    mOutput.changed();
}

// A successful save can clear a transient pause. A user stop is latched
// until explicitly cleared from the editor, even across a VM reconnect.
void ModavdKeymap::setEmergencyStopped(bool stopped) {
    if (!mOutput.snapshot || mEmergencyStopped == stopped) return;
    mEmergencyStopped = stopped;
    cancel();
    mOutput.changed();
}

void ModavdKeymap::setTextMode(bool value) {
    if (mTextMode == value) return;
    cancel();
    mTextMode = value;
    mOutput.changed();
}

void ModavdKeymap::guestState(bool running, bool reset) {
    if (!reset && running == mGuestRunning) return;
    if (mOutput.snapshot) {
        ++mGuestEpoch;
        mVerified = false;
        mLoading = true;
    }
    mGuestRunning = running;
    if (!running && mGuestKeyReplayMs > 0) {
        const qint64 now = mNow();
        for (auto it = mRecentGuestKeyUps.cbegin(); it != mRecentGuestKeyUps.cend(); ++it) {
            if (now - it.value() <= mGuestKeyReplayMs && !mPendingGuestKeyUps.contains(it.key()))
                mPendingGuestKeyUps.append(it.key());
        }
        mRecentGuestKeyUps.clear();
    }
    inputLost();
    if (running) {
        // QEMU drops keyboard input while the VM is stopped. Release the old
        // guest contacts and modifiers before accepting any new press.
        for (const auto& c : std::as_const(mPendingTouchUps))
            mOutput.touch(Touch::Up, c.id, c.position);
        for (int key : std::as_const(mPendingKeyUps)) mOutput.key(key, false);
        for (const auto& raw : std::as_const(mPendingNativeUps))
            mOutput.nativeUp(raw.first, raw.second);
        mPendingNativeUps.clear();
        if (mPendingPenUp) {
            mPendingPenUp = false;
            mOutput.nativePenUp();
        }
        mPendingTouchUps.clear();
        mPendingKeyUps.clear();
        for (int key : std::as_const(mPendingGuestKeyUps)) mOutput.guestKey(key, false);
        mPendingGuestKeyUps.clear();
    }
    if (mOutput.snapshot) reload();
    else mOutput.changed();
}

bool ModavdKeymap::startRecording(const QJsonObject& playback) {
    if (!mOutput.snapshot || !mGuestRunning || mLoading || mTextMode || mEditing ||
        mEmergencyStopped || mRecording.active() || mSize.isEmpty() || mNative.count()) return false;
    if (!playback.isEmpty() &&
        !modavdKeymapViewportMatches(playback["viewport"].toObject(), mSize, mRotation)) return false;
    if (playback.isEmpty() && !mRecording.draft().isEmpty()) return false;
    cancel();
    if (!playback.isEmpty()) return mRecording.play(playback);
    return mRecording.start({{"displayId", 0}, {"width", mSize.width()},
                             {"height", mSize.height()}, {"rotation", mRotation}});
}

Qt::MouseButtons ModavdKeymap::nativeButtons(Qt::MouseButtons buttons) const {
    // A mapped button never reaches native touch translation. Ignore its
    // physical mask until release, even after cancellation (Owner::Wait).
    for (auto button : {Qt::MiddleButton, Qt::RightButton, Qt::BackButton, Qt::ForwardButton}) {
        if (buttons.testFlag(button) && mPresses.value(-int(button)).owner != Owner::Native)
            buttons.setFlag(button, false);
    }
    return buttons;
}

void ModavdKeymap::inputLost(bool keepRecording) {
    if (mRecording.playing()) mRecording.stop(ModavdRecording::StopReason::InputLost);
    cancelNativeTouches();
    if (mNative.pen(Touch::Up, false)) {
        if (mGuestRunning) mOutput.nativePenUp();
        else mPendingPenUp = true;
    }
    // Keyboard navigation to Pause/Finish, a menu of the window and a new
    // window size must release owned inputs without ending capture. Window
    // deactivation still cancels the recording.
    if (!keepRecording) mRecording.stop(ModavdRecording::StopReason::Interrupted);
    cancelExcept(-1);
    if (keepRecording) mRecording.lift();
    updateLoopState();
}

void ModavdKeymap::cancel() {
    mRecording.stop(mRecording.playing() ? ModavdRecording::StopReason::Normal
                                         : ModavdRecording::StopReason::Interrupted);
    cancelExcept(-1);
    updateLoopState();
}

// The title bar takes Android to another screen, which moves no focus. Like a
// mapped Back or Home, nothing may go on pressing there. A capture goes on and
// gets the navigation step.
void ModavdKeymap::screenLeft() {
    if (mRecording.playing()) mRecording.stop();
    cancelExcept(-1);
    updateLoopState();
}

// A navigation step releases other mapped inputs just like a standalone
// Back/Home binding, but the initiating press still owns its release.
void ModavdKeymap::cancelExcept(int keep) {
    for (int key : mGuestKeyHolds.keys()) releaseGuestKey(key);
    mSequences.clear();
    for (int rule : mMacros.keys())
        if (rule != keep) mMacros.remove(rule);
    mEarliestWheelDown.clear();
    // Navigation may belong to the wheel gesture being dispatched. A real
    // cancellation keeps no rule, including when it arrives inside a callback.
    if (keep < 0 || keep != mScrollRule) {
        mScrollRule = -1;
        mScrollRemainder = 0;
    }
    mScrollTaps.clear();
    const auto ids = mContacts.keys();
    for (int i : ids) end(i);
    for (auto it = mPresses.begin(); it != mPresses.end();) {
        if (keep >= 0 && (it->rule == keep ||
            (it->owner == Owner::Modifier && (mRules[keep].mods & it->modifier)))) {
            ++it;
            continue;
        }
        if (it->owner == Owner::Native) {
            it = mPresses.erase(it);
            continue;
        }
        if (it->guestDown) {
            if (mGuestRunning) mOutput.key(modifierKey(it.key()), false);
            else mPendingKeyUps.append(modifierKey(it.key()));
        }
        it->owner = Owner::Wait;
        it->isolated = it->guestDown = false;
        ++it;
    }
    mTimer.stop();
}

int ModavdKeymap::match(const QString& code, int mods, int* direction) const {
    int plain = -1;
    for (int i = 0; i < mRules.size(); ++i) {
        const auto& r = mRules[i];
        if (r.code == code && !r.modifier && !code.isEmpty()) {
            if (r.mods == mods) { *direction = -1; return i; }
            if (!r.mods) { plain = i; *direction = -1; }
        }
        const int d = r.directions.indexOf(code);
        if (d >= 0) { plain = i; *direction = d; }
    }
    return plain;
}

std::optional<int> ModavdKeymap::nativeTouch(quintptr device, int id, Touch phase, QPointF position) {
    if (mEditing && phase != Touch::Up) return {};
    if (phase == Touch::Down && (!mGuestRunning || (!mMacros.isEmpty() && !roomFor(1)))) return {};
    const auto owned = mNative.touch(device, id, phase, position);
    if (owned) prepareNativeInput();
    return owned;
}

bool ModavdKeymap::nativePen(Touch phase, bool inContact) {
    if (!mGuestRunning || (mEditing && phase != Touch::Up)) return false;
    if (phase == Touch::Down && !mMacros.isEmpty() && !roomFor(1)) return false;
    if (!mNative.pen(phase, inContact)) return false;
    if (phase != Touch::Move || mNative.penDown()) prepareNativeInput();
    return true;
}

void ModavdKeymap::cancelNativeTouches(std::optional<quintptr> device) {
    mNative.cancelTouches(device, [this](int id, QPointF pos) {
        if (mGuestRunning) mOutput.nativeUp(id, pos);
        else mPendingNativeUps.append({id, pos});
    });
}

void ModavdKeymap::prepareNativeInput() {
    if (mRecording.playing()) mRecording.stop();
    for (auto it = mPresses.begin(); it != mPresses.end(); ++it) {
        if (it->owner == Owner::Modifier && !it->guestDown &&
            !(it->rule >= 0 && mRules[it->rule].immediate)) {
            it->isolated = false;
            it->guestDown = true;
            mOutput.key(modifierKey(it.key()), true);
        }
    }
}

bool ModavdKeymap::wheelInput(int delta, int mods, QPoint position) {
    if (!delta || !ready() || mTextMode || !mSupportsWheelAim) return false;
    const QString code = delta > 0 ? "MouseWheelUp" : "MouseWheelDown";
    int direction = -1;
    const int rule = match(code, mods, &direction);
    if (rule != mScrollRule) {
        mScrollRule = rule;
        mScrollRemainder = 0;
    }
    if (rule < 0) return false;
    if (mRecording.playing()) mRecording.stop();
    // Even a partial notch breaks the isolation of a held modifier.
    for (auto& press : mPresses) press.isolated = false;
    // Qt reports eighths of a degree. Accumulate smooth wheels per binding.
    const qint64 total = mScrollRemainder + std::abs(qint64(delta));
    mScrollRemainder = int(total % 120);
    const int notches = int(std::min<qint64>(32, total / 120));
    for (int i = 0; i < notches && mScrollRule == rule && ready(); ++i) {
        if (mRules[rule].action == Action::Tap && mContacts.contains(rule)) {
            mScrollTaps[rule] = std::min(32, mScrollTaps.value(rule) + 1);
            continue;
        }
        constexpr int wheelId = -0x10000;
        input(wheelId, code, mods, true, false, true, false, false, position);
        input(wheelId, code, mods, false, false, true, false);
    }
    return true;
}

bool ModavdKeymap::input(int id, const QString& code, int mods, bool down,
                         bool repeat, bool inContent, bool reserved, bool otherHeld,
                         std::optional<QPoint> mousePosition) {
    if (down && mRecording.playing()) mRecording.stop();
    // A physical re-press can arrive before the timer event for an expired UP.
    const int bit = modifier(code);
    if (bit && !repeat && mScrollRemainder) {
        mScrollRule = -1;
        mScrollRemainder = 0;
    }
    // Paired keys share Windows' repeat flag. Recognize a new physical
    // press before deciding whether a toggle should stop a due iteration.
    if (down && repeat && !bit && !mPresses.contains(id)) {
        const int otherScan = modavdKeymapPairedScan(id);
        const auto other = mPresses.constFind(otherScan);
        if (otherScan && other != mPresses.cend() && other->owner != Owner::Wait) repeat = false;
    }
    // A release, toggle or restart can cancel a frame whose timer is
    // already queued. Let the physical input take effect first.
    if (mTimer.isActive() && mNow() >= mNextTick) {
        bool stopping = false;
        const auto press = mPresses.value(id);
        for (auto it = mMacros.cbegin(); it != mMacros.cend(); ++it) {
            const auto& r = mRules[it.key()];
            if (!down && !it->releasing && !r.macro.release.isEmpty() &&
                press.owner == Owner::Action && press.rule == it.key() && press.order == it->order) {
                stopping = true;
                break;
            }
            if (!down && r.macro.holdLoop &&
                (press.rule == it.key() || (r.mods & bit && !(mods & bit)))) {
                stopping = true;
                break;
            }
            if ((!r.macro.toggleLoop && !r.macro.restart) || r.code != code) continue;
            int direction = -1;
            if ((down && !repeat && !bit && inContent && !reserved &&
                 match(code, mods, &direction) == it.key()) ||
                (!down && bit && mPresses.value(id).rule == it.key())) {
                stopping = true;
                break;
            }
        }
        if (!stopping) tick();
    }
    if (!down) {
        const bool consumed = release(id, !(mods & bit));
        // The modifier can have gone down before this window received focus.
        // Windows clears the aggregate bit only on release of the last side.
        if (bit && !(mods & bit)) {
            for (auto& held : mPresses) {
                if (held.owner == Owner::Action && (mRules[held.rule].mods & bit) &&
                    (mRules[held.rule].action == Action::Hold || mRules[held.rule].action == Action::Aim ||
                     mRules[held.rule].macro.holdLoop)) {
                    if (mRules[held.rule].macro.holdLoop) stopMacro(held.rule);
                    else {
                        if (mRules[held.rule].action == Action::Aim) aim(held.rule);
                        end(held.rule);
                    }
                    held.owner = Owner::Wait;
                }
            }
        }
        updateLoopState();
        return consumed;
    }
    if (repeat) {
        auto it = mPresses.constFind(id);
        if (it != mPresses.cend()) return it->owner != Owner::Native;
        // Windows sets bit 30 on the second side's first WM_KEYDOWN because
        // VK_SHIFT, VK_CONTROL and VK_MENU describe both physical switches.
        if (!bit || !std::any_of(mPresses.cbegin(), mPresses.cend(), [bit](const Press& p) {
                return p.modifier == bit && p.owner == Owner::Modifier;
            })) return false;
    }
    if (mPresses.contains(id)) release(id, false);  // Key up went to another app.
    if (!inContent || !ready()) return false;
    if (mTextMode && !(mouseKey(code) && !mods && !reserved)) return false;
    int waitingMods = 0;
    bool nativeHeld = mNative.count() != 0;
    bool alone = !otherHeld && !nativeHeld;
    bool sameModifierDown = false;
    bool siblingIsolated = false;
    for (auto& held : mPresses) {
        if (held.owner == Owner::Wait) {
            waitingMods |= held.modifier;
            continue;
        }
        nativeHeld |= held.owner == Owner::Native || held.guestDown;
        if (bit && held.modifier == bit && held.owner == Owner::Modifier) {
            sameModifierDown = true;
            siblingIsolated |= held.isolated;
        } else {
            alone = false;
            held.isolated = false;
        }
    }
    Press p;
    p.modifier = bit;
    p.order = ++mOrder;
    if (!reserved && bit && (bit & mDeferredModifiers)) {
        p.owner = Owner::Modifier;
        for (int i = 0; i < mRules.size(); ++i)
            if (mRules[i].modifier == bit) { p.rule = i; break; }
        p.isolated = sameModifierDown ? siblingIsolated : alone;
        mPresses[id] = p;
        if (p.rule >= 0 && mRules[p.rule].immediate) {
            if (!sameModifierDown) start(p.rule, p.order);
        } else if (nativeHeld) {
            prepareNativeInput();
        }
        return true;
    }
    p.rule = reserved ? -1 : match(code, mods, &p.direction);
    if (p.rule >= 0 && mTextMode &&
        mRules[p.rule].action != Action::Back && mRules[p.rule].action != Action::Home)
        p.rule = -1;
    if (p.rule < 0) {
        prepareNativeInput();
        mPresses[id] = p;
        return false;
    }
    if (mRules[p.rule].mods & waitingMods) {
        p.owner = Owner::Wait;
        mPresses[id] = p;
        return true;
    }
    p.owner = Owner::Action;
    mPresses[id] = p;
    start(p.rule, p.order, mousePosition);
    return true;
}

bool ModavdKeymap::release(int id, bool complete) {
    const auto it = mPresses.find(id);
    if (it == mPresses.end()) return false;
    const auto p = it.value();
    mPresses.erase(it);
    if (p.guestDown) mOutput.key(modifierKey(id), false);
    if (p.owner == Owner::Native || p.owner == Owner::Wait)
        return p.owner == Owner::Wait;
    if (p.owner == Owner::Modifier) {
        bool last = true;
        for (const auto& other : mPresses)
            if (other.owner == Owner::Modifier && other.modifier == p.modifier)
                last = false;
        if (last && p.rule >= 0) {
            if (mRules[p.rule].macro.holdLoop) stopMacro(p.rule);
            else if (mRules[p.rule].immediate) end(p.rule);
            else if (p.isolated && complete) start(p.rule, p.order);
        } else if (last && p.rule < 0 && !p.guestDown && p.isolated && complete) {
            mOutput.key(modifierKey(id), true);
            mOutput.key(modifierKey(id), false);
        }
        if (!last) return true;
    } else if (mRules[p.rule].macro.holdLoop) {
        stopMacro(p.rule);
    } else if (!mRules[p.rule].macro.release.isEmpty()) {
        // Only the physical press that started the run may trigger its
        // release phase. Stale, ignored and canceled presses have no tail.
        const auto it = mMacros.constFind(p.rule);
        if (it != mMacros.cend() && it->order == p.order && !it->releasing) {
            stopMacro(p.rule);
            if (complete && ready() && !mTextMode) {
                const auto now = mNow();
                mMacros.insert(p.rule, MacroRun{0, now, now, p.order, true});
                tick();
            }
        }
    } else if (mRules[p.rule].action == Action::Aim) {
        if (complete) aim(p.rule);
        end(p.rule);
    } else if (mRules[p.rule].action == Action::Hold || mRules[p.rule].action == Action::GuestKeyHold) end(p.rule);
    else if (p.direction >= 0) updateJoystick(p.rule);
    return true;
}

void ModavdKeymap::start(int rule, quint64 order, std::optional<QPoint> mousePosition) {
    const auto& r = mRules[rule];
    if (r.guestKey) {
        auto& owners = mGuestKeyHolds[r.guestKey];
        if (owners.isEmpty()) mOutput.guestKey(r.guestKey, true);
        // A pulse releases the shared key immediately, including any earlier holds.
        if (r.action == Action::GuestKeyPulse) releaseGuestKey(r.guestKey);
        else owners.insert(rule);
        return;
    }
    if (r.action == Action::Back || r.action == Action::Home) {
        const int key = r.action == Action::Home ? LINUX_KEY_HOME : LINUX_KEY_BACK;
        cancelExcept(modavdWheelKey(r.code) ? rule : -1);
        updateLoopState();
        mOutput.key(key, true);
        mOutput.key(key, false);
        return;
    }
    if (r.action == Action::Macro) {
        if (mMacros.contains(rule)) {
            if (!r.macro.toggleLoop && !r.macro.restart) return;
            stopMacro(rule);
            if (r.macro.toggleLoop) {
                updateLoopState();
                return;
            }
        }
        if (mError == "late" || mError == "slots") setError({});
        if (!ready()) return;  // Reporting the change can revoke capabilities.
        const auto now = mNow();
        MacroRun run{0, now, now, order};
        if (r.macro.duration) run.deadline = now + r.macro.duration;
        mMacros.insert(rule, run);
        tick();
        return;
    }
    if (r.action == Action::Sequence) {
        if (!mSequences.contains(rule)) {
            mSequences.insert(rule, SequenceRun{});
            tick();
        }
        return;
    }
    if (mContacts.contains(rule)) {
        if (!r.directions.isEmpty()) updateJoystick(rule);
        return;
    }
    // Sample only after the non-reentrant check. A later move or repeated press
    // must not steer a swipe already in progress.
    QPointF target = r.to;
    if (r.toCursor) {
        const auto cursor = mOutput.cursorTarget(r.from, mousePosition);
        if (!cursor) return;
        target = *cursor;
    }
    if (!beginContact(rule, r.from, mNow())) return;
    if (r.action == Action::Swipe) mContacts[rule].swipeEnd = target;
    if (r.action == Action::LdPlayerJoystick) {
        auto& c = mContacts[rule];
        c.start = std::max(nextWheelSample(c.start), mEarliestWheelDown.value(rule));
        c.wheel.emplace();
        c.wheel->due = c.start;
    } else mOutput.touch(Touch::Down, mContacts[rule].id, r.from);
    if (!r.directions.isEmpty()) updateJoystick(rule);
    if (r.duration || r.action == Action::LdPlayerJoystick || r.action == Action::Aim) tick();
}

void ModavdKeymap::advanceSequence(int rule, qint64 now) {
    auto run = mSequences.find(rule);
    // A Back or Home macro step can cancel sequences already due this tick.
    if (run == mSequences.end()) return;
    const auto& steps = mRules[rule].steps;
    if (run->nextStep == steps.size()) {
        mSequences.erase(run);
        return;
    }
    const auto& step = steps[run->nextStep++];
    run->due = now + step.duration;
    if (step.point) {
        if (!beginContact(rule, *step.point, now)) {
            // Reporting a slot error can synchronously cancel the sequence.
            mSequences.remove(rule);
            return;
        }
        mOutput.touch(Touch::Down, mContacts[rule].id, *step.point);
    }
}

bool ModavdKeymap::beginContact(int rule, QPointF position, qint64 now) {
    if (!mMacros.isEmpty() && !roomFor(1)) { setError("slots"); return false; }
    // The guest has ten slots. Keep its primary and secondary mouse fingers
    // available; negative source ids are distinct from Qt touch-screen ids.
    int id = -16;
    for (; id > -24; --id) {
        bool taken = false;
        for (const auto& contact : mContacts) taken |= contact.id == id;
        if (!taken) break;
    }
    if (id == -24) { setError("slots"); return false; }
    mContacts[rule] = {id, position, now};
    return true;
}

void ModavdKeymap::releaseGuestKey(int key) {
    mGuestKeyHolds.remove(key);
    if (mGuestRunning) {
        if (mGuestKeyReplayMs > 0) mRecentGuestKeyUps.insert(key, mNow());
        mOutput.guestKey(key, false);
    } else if (!mPendingGuestKeyUps.contains(key)) {
        mPendingGuestKeyUps.append(key);
    }
}

void ModavdKeymap::end(int rule) {
    if (const int key = rule >= 0 ? mRules[rule].guestKey : 0) {
        auto owners = mGuestKeyHolds.find(key);
        if (owners != mGuestKeyHolds.end() && owners->remove(rule) && owners->isEmpty())
            releaseGuestKey(key);
        return;
    }
    auto it = mContacts.find(rule);
    if (it == mContacts.end()) return;
    const Contact c = it.value();
    mContacts.erase(it);
    if (!c.wheel || !c.wheel->pendingDown) {
        if (mGuestRunning) mOutput.touch(Touch::Up, c.id, c.position);
        else mPendingTouchUps.append(c);
    }
    if (mError == "slots") setError({});
}

void ModavdKeymap::move(int rule, QPointF position) {
    auto it = mContacts.find(rule);
    if (it == mContacts.end() || it->position == position) return;
    it->position = position;
    mOutput.touch(Touch::Move, it->id, position);
}

void ModavdKeymap::updateJoystick(int rule) {
    if (!mContacts.contains(rule)) return;
    std::array<quint64, 4> order{};  // up, down, left, right
    for (const auto& p : std::as_const(mPresses)) {
        if (p.owner == Owner::Action && p.rule == rule)
            order[p.direction] = std::max(order[p.direction], p.order);
    }
    const auto& r = mRules[rule];
    int x = (order[3] > order[2]) - (order[3] < order[2]);
    int y = (order[1] > order[0]) - (order[1] < order[0]);
    if (r.action == Action::LdPlayerJoystick) {
        // With both horizontal keys and one vertical key, the vertical key
        // wins. Otherwise only the two most recent held keys contribute.
        if (order[2] && order[3] && bool(order[0]) != bool(order[1])) x = 0;
        else if (std::min(order[2], order[3]) > std::max(order[0], order[1])) y = 0;
        else if (std::min(order[0], order[1]) > std::max(order[2], order[3])) x = 0;
    }
    const double radius = r.radius * std::min(mSize.width(), mSize.height()) /
                          (x && y ? std::sqrt(2.) : 1.);
    const QPointF offset(x * radius / mSize.width(), y * radius / mSize.height());
    auto& c = mContacts[rule];
    if (!c.wheel) {
        if (offset.isNull()) end(rule);
        else move(rule, r.from + offset);
        return;
    }
    auto& wheel = *c.wheel;
    if (wheel.requested == offset) return;
    if (wheel.pendingDown && offset.isNull()) {
        end(rule);  // Both edges fell between two samples.
        tick();
        return;
    }
    wheel.requested = offset;
    wheel.settleDue = 0;
    if (!wheel.due) {
        wheel.due = nextWheelSample(mNow());
        tick();
    }
}

void ModavdKeymap::advanceWheel(int rule, qint64 now) {
    auto& contact = mContacts[rule];
    auto& w = *contact.wheel;
    const QPointF center = mRules[rule].from;
    if (w.pendingDown) {
        w.pendingDown = false;
        mEarliestWheelDown.remove(rule);
        w.heading = w.requested;
        mOutput.touch(Touch::Down, contact.id, center);
        w.due += 8;
        if (now < w.due) return;
    }
    const qint64 elapsedFrames = 1 + (now - w.due) / 8;
    int steps = int(std::min<qint64>(16, elapsedFrames));
    const qint64 sampleTime = w.due + (elapsedFrames - 1) * 8;
    w.due = sampleTime + 8;
    QPointF from = contact.position - center;
    // The first five 8 ms samples move slowly in the starting direction,
    // even if the physical key has already been released or replaced.
    if (w.phase == WheelMotion::Phase::Opening && w.frame < 5) {
        const int leading = std::min(5 - w.frame, steps);
        w.frame += leading;
        steps -= leading;
        from = w.heading * (w.frame * .022);
        w.turnFrom = from;
        if (!steps) { move(rule, center + from); return; }
    }
    const bool released = w.requested.isNull();
    if (!released && w.requested != w.heading) {
        // Compare compass directions before scaling either axis to the viewport.
        const auto sign = [](double v) { return (v > 0) - (v < 0); };
        const bool reverse = sign(w.heading.x() * w.requested.x()) +
                             sign(w.heading.y() * w.requested.y()) < 0;
        // A rapid opposite re-press starts from the last held sample.
        // The release curve moves the finger independently of that origin.
        if (w.phase != WheelMotion::Phase::Opening) w.turnFrom = from;
        w.heading = w.requested;
        w.phase = reverse ? WheelMotion::Phase::Turning : WheelMotion::Phase::Settled;
        w.frame = 0;
    }
    if (released && (w.phase != WheelMotion::Phase::Opening || w.frame + steps >= 14)) {
        // A new contact can start six samples after a natural lift, if the
        // next key is still down. No timer runs during an unoccupied gap.
        mEarliestWheelDown.insert(rule, sampleTime + 48);
        end(rule);
        return;
    }
    if (w.phase == WheelMotion::Phase::Opening) {
        // A short press still reaches the edge. A held key stops at frame
        // ten and resumes on the release curve when the physical key lifts.
        if (released) {
            w.frame += steps;
            move(rule, center + w.heading * ((w.frame - 4) / 9.));
        } else {
            w.frame = std::max(w.frame, std::min(10, w.frame + steps));
            w.turnFrom = w.heading * std::min(1., (w.frame - 3) / 7.);
            if (w.frame >= 10) w.due = 0;
            else move(rule, center + w.turnFrom);
        }
    } else if (w.phase == WheelMotion::Phase::Turning) {
        w.frame = std::min(5, w.frame + steps);
        if (w.frame == 5) { w.phase = WheelMotion::Phase::Settled; w.due = 0; }
        else move(rule, center + w.turnFrom + (w.heading - w.turnFrom) * (w.frame / 5.));
    } else {
        w.due = 0;
    }
    if (!w.due) {
        // Android extrapolates the last two touch samples. Approach the last
        // two guest pixels separately so a game cannot retain a point beyond
        // the edge while the physical key is held.
        const QPointF endpoint = center + w.heading;
        const QPointF remaining = endpoint - contact.position;
        const double pixels = std::hypot(remaining.x() * mSize.width(),
                                         remaining.y() * mSize.height());
        if (pixels > 2) move(rule, endpoint - remaining * (2 / pixels));
        w.settleFrame = 0;
        w.settleDue = now + 2;
    }
}

// Non-negative contact owners are v1 binding indices. Negative owners
// identify a particular binding's logical slot, independently of touch IDs.
static int macroOwner(int rule, int slot) { return -1 - 8 * rule - slot; }

bool ModavdKeymap::roomFor(int count) const {
    return mContacts.size() + mNative.count() + count <= 8;
}

void ModavdKeymap::updateLoopState() {
    bool looping = false;
    for (auto it = mMacros.cbegin(); it != mMacros.cend(); ++it)
        if (mRules[it.key()].macro.interval) { looping = true; break; }
    if (mLooping == looping) return;
    mLooping = looping;
    mOutput.changed();
}

void ModavdKeymap::stopMacro(int rule) {
    mMacros.remove(rule);
    for (int slot = 0; slot < 8; ++slot) end(macroOwner(rule, slot));
}

void ModavdKeymap::advanceMacros(qint64 now, int* next) {
    // Emitting a status change can synchronously cancel every run. Keep
    // ordering data in the batch and never insert a missing run on lookup.
    QVector<std::pair<quint64, int>> due;
    for (int rule : mMacros.keys()) {
        const auto it = mMacros.constFind(rule);
        if (it == mMacros.cend()) continue;
        const auto run = it.value();
        if (run.deadline && now >= run.deadline) {
            stopMacro(rule);
            continue;
        }
        const auto& phase = run.phase(mRules.at(rule).macro);
        // A completed press phase waits for a genuine release without
        // arming a timer, even if its last frame left contacts held.
        if (run.frame == phase.size()) continue;
        if (run.due > now) {
            *next = std::min(*next, int(run.due - now));
            continue;
        }
        // Avoid replaying a backlog after a stall, even before the VM
        // disconnect observer gets its next response.
        if (now - run.due > 250) {
            stopMacro(rule);
            setError("late");
            continue;
        }
        const auto& frame = phase.at(run.frame);
        for (const auto& change : frame.moves)
            move(macroOwner(rule, change.first), change.second);
        for (int slot : frame.ups) end(macroOwner(rule, slot));
        due.emplaceBack(run.order, rule);
    }
    // Release every expired contact first. Admit an entire simultaneous
    // group or reject that run, leaving other bindings alone.
    std::sort(due.begin(), due.end());
    for (const auto& [order, rule] : due) {
        auto run = mMacros.find(rule);
        if (run == mMacros.end() || run->order != order) continue;
        const auto& macro = mRules[rule].macro;
        const auto& plan = run->phase(macro);
        if (const int key = plan[run->frame].navigation) {
            cancelExcept(rule);
            // Releasing a contact can clear a slot error and synchronously
            // revoke capabilities, including this navigation run.
            run = mMacros.find(rule);
            if (run == mMacros.end() || run->order != order) continue;
            mOutput.key(key, true);
            mOutput.key(key, false);
            run = mMacros.find(rule);
            if (run == mMacros.end() || run->order != order) continue;
        }
        const auto& downs = plan[run->frame].downs;
        if (!roomFor(int(downs.size()))) {
            stopMacro(rule);
            setError("slots");
            continue;
        }
        for (const auto& change : downs) {
            const int owner = macroOwner(rule, change.first);
            if (!beginContact(owner, change.second, now)) {
                stopMacro(rule);
                break;
            }
            mOutput.touch(Touch::Down, mContacts[owner].id, change.second);
            if (!mMacros.contains(rule)) break;
        }
        run = mMacros.find(rule);
        if (run == mMacros.end() || run->order != order) continue;
        if (++run->frame == plan.size()) {
            if (!macro.interval || (macro.count && ++run->completed >= macro.count)) {
                if (run->releasing || macro.release.isEmpty()) mMacros.erase(run);
                continue;
            }
            // No catch-up bursts. The interval starts at the actual last release.
            run->frame = 0;
            run->start = run->due = now + macro.interval;
        } else {
            run->due = std::max(now + 1, run->start + plan[run->frame].at);
        }
        if (run->deadline) run->due = std::min(run->due, run->deadline);
        *next = std::min(*next, int(run->due - now));
    }
}

void ModavdKeymap::aim(int rule) {
    if (!mContacts.contains(rule)) return;
    const auto& r = mRules[rule];
    // Unlike a timed swipe, moving back onto the origin is a valid aim.
    const auto target = mOutput.cursorTarget({-1, -1}, {});
    if (!target) return;
    const QPointF delta = *target - r.from;
    const double distance = std::hypot(delta.x() * mSize.width(), delta.y() * mSize.height());
    const double radius = r.radius * std::min(mSize.width(), mSize.height());
    move(rule, distance > radius ? r.from + delta * (radius / distance) : *target);
}

void ModavdKeymap::tick() {
    const qint64 now = mNow();
    int next = 10001;
    QVector<int> dueScroll;
    for (int rule : mContacts.keys()) {
        // Ending a previous contact can synchronously revoke capabilities.
        if (rule < 0 || !mContacts.contains(rule)) continue;
        const auto& r = mRules[rule];
        auto& c = mContacts[rule];
        if (c.wheel) {
            if (c.wheel->settleDue && now >= c.wheel->settleDue) {
                auto& w = *c.wheel;
                const double pixels = r.radius * std::min(mSize.width(), mSize.height());
                const double inset = std::min(.2, 1.5 / pixels);
                // Finish with two nearby samples separated by a quiet period,
                // as the source does. Android then reports the actual endpoint.
                const double scale = w.settleFrame == 1 ? 1. - inset : 1.;
                move(rule, r.from + w.heading * scale);
                ++w.settleFrame;
                w.settleDue = w.settleFrame == 1 ? now + 8 :
                              w.settleFrame == 2 ? now + 32 : 0;
            }
            if (c.wheel->due && now >= c.wheel->due) advanceWheel(rule, now);
            const auto it = mContacts.constFind(rule);
            if (it != mContacts.cend()) {
                for (auto due : {it->wheel->due, it->wheel->settleDue})
                    if (due) next = std::min(next, int(due - now));
            }
        }
        if (r.action == Action::Aim) {
            aim(rule);
            next = std::min(next, 16);
            continue;
        }
        if (!r.duration) continue;
        const qint64 age = now - mContacts[rule].start;
        if (r.action == Action::Swipe) {
            const double t = std::min(1., double(age) / r.duration);
            move(rule, r.from + (mContacts[rule].swipeEnd - r.from) * t);
        }
        if (age >= r.duration) {
            end(rule);
            if (mScrollTaps.contains(rule)) dueScroll.append(rule);
        }
        else next = std::min(next, std::min(r.action == Action::Swipe ? 16 : 10000,
                                             int(r.duration - age)));
    }
    // Release every expired tap before allocating fingers for the next steps.
    QVector<int> dueRules;
    for (auto run = mSequences.cbegin(); run != mSequences.cend(); ++run) {
        if (run->due > now) {
            next = std::min(next, int(run->due - now));
            continue;
        }
        dueRules.append(run.key());
        end(run.key());
    }
    if (!mMacros.isEmpty()) advanceMacros(now, &next);
    // A navigation frame can cancel queued wheel taps as well as sequences.
    for (int rule : dueScroll) {
        if (!mScrollTaps.contains(rule)) continue;
        if (--mScrollTaps[rule] == 0) mScrollTaps.remove(rule);
        const auto& r = mRules[rule];
        if (beginContact(rule, r.from, now)) {
            mOutput.touch(Touch::Down, mContacts[rule].id, r.from);
            next = std::min(next, r.duration);
        } else mScrollTaps.remove(rule);
    }
    for (int rule : dueRules) {
        advanceSequence(rule, now);
        const auto run = mSequences.constFind(rule);
        if (run != mSequences.cend()) next = std::min(next, int(run->due - now));
    }
    if (next <= 10000) {
        mNextTick = now + next;
        mTimer.start(next);
    } else mTimer.stop();
    updateLoopState();
}

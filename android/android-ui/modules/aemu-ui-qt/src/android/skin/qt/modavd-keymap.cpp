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

namespace {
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

bool ordinaryKey(const QString& code) {
    if (code.size() == 4 && code.startsWith("Key"))
        return code.back() >= 'A' && code.back() <= 'Z';
    if (code.size() == 6 && code.startsWith("Digit"))
        return code.back() >= '0' && code.back() <= '9';
    static const QSet<QString> keys = {"Space", "Enter", "Tab", "Escape",
        "Backspace", "ArrowUp", "ArrowDown", "ArrowLeft", "ArrowRight"};
    return keys.contains(code);
}

bool mouseKey(const QString& code) {
    return code == "MouseBack" || code == "MouseForward" || code == "MouseRight";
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
        default: return {};
    }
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

ModavdKeymap::ModavdKeymap(QString path, Output output)
    : mPath(std::move(path)), mOutput(std::move(output)) {
    mClock.start();
    mTimer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&mTimer, &QTimer::timeout, &mTimer, [this] { tick(); });
    if (!mPath.isEmpty()) {
        mWatcher.addPath(QFileInfo(mPath).absolutePath());
        QObject::connect(&mWatcher, &QFileSystemWatcher::fileChanged, &mWatcher,
                         [this] { reload(); });
        QObject::connect(&mWatcher, &QFileSystemWatcher::directoryChanged, &mWatcher,
                         [this] {
            if (!mWatcher.files().contains(mPath) && QFileInfo::exists(mPath)) reload();
        });
    }
}

bool ModavdKeymap::parseRules(const QJsonObject& p, QVector<Rule>* rules) const {
    const auto viewport = p["viewport"].toObject();
    const QSize size(viewport["width"].toInt(), viewport["height"].toInt());
    if (!modavdKeymapViewportMatches(viewport, size, viewport["rotation"].toInt(-1)))
        return false;
    if (!p["bindings"].isArray() || p["bindings"].toArray().size() > 256) return false;
    QSet<QString> triggers, ids;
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
        } else if (type == "swipe") {
            r.action = Action::Swipe;
            if (!point(a["from"], &r.from) || !point(a["to"], &r.to)) return false;
        } else if (type == "joystick") {
            r.action = Action::Joystick;
            r.radius = a["radius"].toDouble();
            if (!point(a["center"], &r.from) || r.radius <= 0 || r.radius > .5)
                return false;
            const double pixels = r.radius * std::min(size.width(), size.height());
            if (pixels / size.width() > std::min(r.from.x(), 1-r.from.x()) + 1e-12 ||
                pixels / size.height() > std::min(r.from.y(), 1-r.from.y()) + 1e-12)
                return false;
        } else if (type == "systemKey") {
            if (a["key"] == "BACK") r.action = Action::Back;
            else if (a["key"] == "HOME") r.action = Action::Home;
            else return false;
        } else return false;
        if (r.action == Action::Tap || r.action == Action::Swipe) {
            r.duration = a["durationMs"].toInt();
            if (r.duration < 1 || r.duration > 10000) return false;
        }

        if ((r.action == Action::Joystick) != (trigger == "directional")) return false;
        QStringList codes;
        if (trigger == "button") {
            r.code = t["code"].toString();
            if (t["device"] == "mouse" ? !mouseKey(r.code) :
                t["device"] != "keyboard" || !ordinaryKey(r.code)) return false;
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
            if (r.immediate != (r.action == Action::Hold)) return false;
            if (r.immediate) immediateMods |= r.modifier;
            codes.append(r.code);
        } else return false;
        for (const auto& code : codes) {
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
    QFile file(mPath);
    QJsonObject doc;
    if (mPath.isEmpty() || !file.exists()) {
        doc = {{"schemaVersion", 1}, {"revision", 0}, {"enabled", false},
               {"activeProfileId", ""}, {"profiles", QJsonArray()}};
    } else {
        if (!mWatcher.files().contains(mPath)) mWatcher.addPath(mPath);
        if (file.open(QIODevice::ReadOnly) && file.size() <= 8 * 1024 * 1024)
            doc = QJsonDocument::fromJson(file.read(8 * 1024 * 1024 + 1)).object();
    }
    if (!doc.isEmpty() && mDocument == doc && mError.isEmpty()) return true;
    cancel();
    QJsonObject active;
    const auto activeId = doc["activeProfileId"].toString();
    for (const auto p : doc["profiles"].toArray()) {
        if (!activeId.isEmpty() && p.toObject()["id"] == activeId) active = p.toObject();
    }
    QVector<Rule> rules;
    const auto rev = doc["revision"].toInteger(-1);
    const bool valid = doc["schemaVersion"].toInt() == 1 && rev >= 0 &&
        rev <= 9007199254740991LL && doc["profiles"].isArray() &&
        doc["profiles"].toArray().size() <= 128 && doc["enabled"].isBool() &&
        doc["activeProfileId"].isString() &&
        (active.isEmpty() ? (activeId.isEmpty() && !doc["enabled"].toBool())
                          : parseRules(active, &rules));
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
    mError.clear();
    mDeferredModifiers = 0;
    for (const auto& r : mRules) mDeferredModifiers |= r.modifier | r.mods;
    mOutput.changed();
    return true;
}

bool ModavdKeymap::compatible() const {
    return !mDocument["enabled"].toBool() ||
        modavdKeymapViewportMatches(mProfile["viewport"].toObject(), mSize, mRotation);
}

bool ModavdKeymap::ready() const {
    return mDocument["enabled"].toBool() && mGuestRunning && !mPaused && !mEditing && compatible();
}

QString ModavdKeymap::status(bool zh) const {
    if (mError == "file") return zh ? QStringLiteral("已暂停，无法读取或应用方案") : "Paused: invalid or unreadable profile";
    if (mEditing) return zh ? QStringLiteral("编辑中") : "Editing";
    if (mPaused || !mDocument["enabled"].toBool())
        return zh ? QStringLiteral("已暂停") : "Paused";
    if (!mGuestRunning) return zh ? QStringLiteral("模拟器已暂停") : "Guest paused";
    if (!ready()) return zh ? QStringLiteral("已暂停，请适配当前画面") : "Paused: adapt to the current display";
    if (mTextMode) return zh ? QStringLiteral("文字输入") : "Text input";
    if (mError == "slots") return zh ? QStringLiteral("触点已满") : "No free touch point";
    return zh ? QStringLiteral("已生效 · %1（版本 %2）").arg(mProfile["name"].toString()).arg(mDocument["revision"].toInteger())
              : QStringLiteral("Active · %1 (revision %2)").arg(mProfile["name"].toString()).arg(mDocument["revision"].toInteger());
}

void ModavdKeymap::viewportChanged(QSize size, int rotation) {
    if (size == mSize && rotation == mRotation) return;
    cancel();
    mSize = size;
    mRotation = rotation;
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

void ModavdKeymap::setTextMode(bool value) {
    if (mTextMode == value) return;
    cancel();
    mTextMode = value;
    mOutput.changed();
}

void ModavdKeymap::guestState(bool running, bool reset) {
    if (!reset && running == mGuestRunning) return;
    mGuestRunning = running;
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
    }
    mOutput.changed();
}

void ModavdKeymap::inputLost() {
    cancelNativeTouches();
    if (mNativePenDown) {
        mNativePenDown = false;
        if (mGuestRunning) mOutput.nativePenUp();
        else mPendingPenUp = true;
    }
    cancel();
}

void ModavdKeymap::cancel() {
    const auto ids = mContacts.keys();
    for (int i : ids) end(i);
    for (auto it = mPresses.begin(); it != mPresses.end();) {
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
    auto point = std::find_if(mNativeTouches.begin(), mNativeTouches.end(),
        [=](const NativeContact& p) { return p.device == device && p.point == id; });
    if (phase == Touch::Down) {
        if (mEditing || !mGuestRunning || point != mNativeTouches.end()) return {};
        point = std::find_if(mNativeTouches.begin(), mNativeTouches.end(),
                             [](const NativeContact& p) { return !p.device; });
        if (point == mNativeTouches.end()) return {};
        *point = {device, id, position};
    } else {
        if (point == mNativeTouches.end()) return {};
        if (phase == Touch::Up) {
            *point = {};
        } else {
            if (mEditing) return {};
            point->pos = position;
        }
    }
    prepareNativeInput();
    // Mouse uses source ids 0 and 1. Host device point ids can overlap across devices.
    return 16 + int(point - mNativeTouches.begin());
}

bool ModavdKeymap::nativePen(Touch phase, bool inContact) {
    if (!mGuestRunning) return false;
    if (phase == Touch::Down) {
        if (mEditing || mNativePenDown) return false;
        mNativePenDown = true;
    } else if (phase == Touch::Up) {
        if (!mNativePenDown) return false;
        mNativePenDown = false;
    } else {
        if (mEditing) return false;
        if (!mNativePenDown) return !inContact;  // Ordinary pen hover.
    }
    prepareNativeInput();
    return true;
}

void ModavdKeymap::cancelNativeTouches(std::optional<quintptr> device) {
    for (unsigned i = 0; i < mNativeTouches.size(); ++i) {
        auto& point = mNativeTouches[i];
        if (!point.device || (device && point.device != *device)) continue;
        const int id = 16 + i;
        if (mGuestRunning) mOutput.nativeUp(id, point.pos);
        else mPendingNativeUps.append({id, point.pos});
        point = {};
    }
}

void ModavdKeymap::prepareNativeInput() {
    for (auto it = mPresses.begin(); it != mPresses.end(); ++it) {
        if (it->owner == Owner::Modifier && !it->guestDown &&
            !(it->rule >= 0 && mRules[it->rule].immediate)) {
            it->isolated = false;
            it->guestDown = true;
            mOutput.key(modifierKey(it.key()), true);
        }
    }
}

bool ModavdKeymap::input(int id, const QString& code, int mods, bool down,
                         bool repeat, bool inContent, bool reserved, bool otherHeld) {
    const int bit = modifier(code);
    if (!down) {
        const bool consumed = release(id, !(mods & bit));
        // The modifier can have gone down before this window received focus.
        // Windows clears the aggregate bit only on release of the last side.
        if (bit && !(mods & bit)) {
            for (auto& held : mPresses) {
                if (held.owner == Owner::Action && (mRules[held.rule].mods & bit) &&
                    mRules[held.rule].action == Action::Hold) {
                    end(held.rule);
                    held.owner = Owner::Wait;
                }
            }
        }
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
    bool nativeHeld = mNativePenDown || std::any_of(mNativeTouches.begin(), mNativeTouches.end(),
                                  [](const NativeContact& p) { return p.device != 0; });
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
            if (!sameModifierDown) start(p.rule);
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
    start(p.rule);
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
            if (mRules[p.rule].immediate) end(p.rule);
            else if (p.isolated && complete) start(p.rule);
        } else if (last && p.rule < 0 && !p.guestDown && p.isolated && complete) {
            mOutput.key(modifierKey(id), true);
            mOutput.key(modifierKey(id), false);
        }
        if (!last) return true;
    } else if (mRules[p.rule].action == Action::Hold) end(p.rule);
    else if (mRules[p.rule].action == Action::Joystick) updateJoystick(p.rule);
    return true;
}

void ModavdKeymap::start(int rule) {
    const auto& r = mRules[rule];
    if (r.action == Action::Back || r.action == Action::Home) {
        cancel();
        const int key = r.action == Action::Home ? LINUX_KEY_HOME : LINUX_KEY_BACK;
        mOutput.key(key, true);
        mOutput.key(key, false);
        return;
    }
    if (mContacts.contains(rule)) {
        if (r.action == Action::Joystick) updateJoystick(rule);
        return;
    }
    // The guest has ten slots. Keep its primary and secondary mouse fingers
    // available; negative source ids are distinct from Qt touch-screen ids.
    int id = -16;
    for (; id > -24; --id) {
        bool taken = false;
        for (const auto& contact : mContacts) taken |= contact.id == id;
        if (!taken) break;
    }
    if (id == -24) { setError("slots"); return; }
    mContacts[rule] = {id, r.from, mClock.elapsed()};
    mOutput.touch(Touch::Down, id, r.from);
    if (r.action == Action::Joystick) updateJoystick(rule);
    if (r.duration) tick();
}

void ModavdKeymap::end(int rule) {
    auto it = mContacts.find(rule);
    if (it == mContacts.end()) return;
    const Contact c = it.value();
    mContacts.erase(it);
    if (mGuestRunning) mOutput.touch(Touch::Up, c.id, c.position);
    else mPendingTouchUps.append(c);
    if (mError == "slots") setError({});
}

void ModavdKeymap::move(int rule, QPointF position) {
    auto it = mContacts.find(rule);
    if (it == mContacts.end() || it->position == position) return;
    it->position = position;
    mOutput.touch(Touch::Move, it->id, position);
}

void ModavdKeymap::updateJoystick(int rule) {
    const Press *horizontal = nullptr, *vertical = nullptr;
    for (const auto& p : std::as_const(mPresses)) {
        if (p.owner != Owner::Action || p.rule != rule) continue;
        auto& newest = p.direction < 2 ? vertical : horizontal;
        if (!newest || newest->order < p.order) newest = &p;
    }
    if (!horizontal && !vertical) { end(rule); return; }
    const auto& r = mRules[rule];
    const double radius = r.radius * std::min(mSize.width(), mSize.height()) /
                          (horizontal && vertical ? std::sqrt(2.) : 1.);
    const int x = !horizontal ? 0 : (horizontal->direction == 2 ? -1 : 1);
    const int y = !vertical ? 0 : (vertical->direction == 0 ? -1 : 1);
    move(rule, r.from + QPointF(x * radius / mSize.width(), y * radius / mSize.height()));
}

void ModavdKeymap::tick() {
    const qint64 now = mClock.elapsed();
    int next = 10001;
    for (int rule : mContacts.keys()) {
        const auto& r = mRules[rule];
        if (!r.duration) continue;
        const qint64 age = now - mContacts[rule].start;
        if (r.action == Action::Swipe) {
            const double t = std::min(1., double(age) / r.duration);
            move(rule, r.from + (r.to - r.from) * t);
        }
        if (age >= r.duration) end(rule);
        else next = std::min(next, std::min(r.action == Action::Swipe ? 16 : 10000,
                                             int(r.duration - age)));
    }
    if (next <= 10000) mTimer.start(next);
    else mTimer.stop();
}

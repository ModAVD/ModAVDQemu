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
#include "android/skin/qt/lean-title-bar.h"
#include "android/skin/qt/modavd-keymap-capture.h"

#include <QDialog>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QPushButton>
#include <QSet>
#include <QVBoxLayout>

#include <utility>

#include "android/skin/qt/modavd-keymap.h"
#include "android/skin/qt/modavd-keymap-style.h"
#include "android/skin/qt/modavd-keymap-save.h"

namespace {

QString ui(const char* english, const char* chinese) {
    return QString::fromUtf8(leanChinese() ? chinese : english);
}

QJsonArray modifierNames(Qt::KeyboardModifiers state) {
    QJsonArray result;
    if (state.testFlag(Qt::ControlModifier)) {
        result.append("Control");
    }
    if (state.testFlag(Qt::ShiftModifier)) {
        result.append("Shift");
    }
    if (state.testFlag(Qt::AltModifier)) {
        result.append("Alt");
    }
    return result;
}

class KeyCaptureDialog : public QDialog {
   public:
    KeyCaptureDialog(QWidget* parent, QString direction, bool hold)
        : QDialog(parent), mDirection(std::move(direction)), mHold(hold) {
        setWindowTitle(ui("Record binding", "录入按键"));
        auto* layout = new QVBoxLayout(this);
        mPrompt = new QLabel(
            mDirection.isEmpty()
                ? ui("Press and release a key or mouse button here.",
                     "在这里按下并松开键盘按键或鼠标按钮。")
                : ui("Press and release a key for %1.", "按下并松开“%1”的按键。")
                      .arg(mDirection),
            this);
        mPrompt->setWordWrap(true);
        layout->addWidget(mPrompt);
        auto* cancel = new QPushButton(ui("Cancel", "取消"), this);
        cancel->setAutoDefault(false);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        layout->addWidget(cancel, 0, Qt::AlignRight);
        setFocusPolicy(Qt::StrongFocus);
        setFocus();
        setMinimumWidth(290);
        layout->setContentsMargins(16, 14, 16, 14);
        layout->setSpacing(14);
        modavd::keymap::dress(this);
    }

    QJsonObject trigger() const { return mTrigger; }

   protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::WindowDeactivate && result() != QDialog::Accepted) {
            mDown.clear();
            mBare.clear();
            mMouseDown = Qt::NoButton;
            mTrigger = {};
        }
        if (event->type() == QEvent::KeyPress) {
            keyPressEvent(static_cast<QKeyEvent*>(event));
            return true;
        }
        if (event->type() == QEvent::KeyRelease) {
            keyReleaseEvent(static_cast<QKeyEvent*>(event));
            return true;
        }
        if (event->type() == QEvent::ShortcutOverride ||
            event->type() == QEvent::ContextMenu) {
            event->accept();
            return true;
        }
        return QDialog::event(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        event->accept();
        const int scan = event->nativeScanCode();
        if (!scan || mDown.contains(scan) ||
            (event->isAutoRepeat() && !mDown.contains(modavdKeymapPairedScan(scan)))) {
            return;
        }
        mDown.insert(scan);
        const QString code = modavdKeymapCodeForScan(scan);
        auto state = event->modifiers();
        const bool bare = code == "Shift" || code == "Control" || code == "Alt";
        if (bare) {
            state.setFlag(code == "Shift"     ? Qt::ShiftModifier
                          : code == "Control" ? Qt::ControlModifier
                                              : Qt::AltModifier,
                          false);
        }
        const auto names = modifierNames(state);
        if (event->modifiers().testFlag(Qt::MetaModifier) ||
            event->modifiers().testFlag(Qt::GroupSwitchModifier)) {
            mBare.clear();
            unsupported();
            return;
        }
        if (!mTrigger.isEmpty()) {
            return;
        }
        if (bare) {
            if (mDirection.isEmpty() && names.isEmpty() &&
                (mDown.size() == 1 || mBare == code)) {
                mBare = code;
            } else {
                mBare.clear();
            }
            return;
        }
        mBare.clear();
#ifdef _WIN32
        if (event->key() == Qt::Key_F11 && names.isEmpty()) {
            mPrompt->setText(
                    ui("F11 toggles full screen. Hold Ctrl, Shift or Alt to bind it.",
                       "单按 F11 切换全屏。请搭配 Ctrl、Shift 或 Alt 录入。"));
            return;
        }
#endif
        const bool alt = names.contains("Alt");
        const bool control = names.contains("Control");
        const bool reserved = modavdReservedKey(code, control, alt, names.contains("Shift"));
        if (modavdExtendedKey(code) && !extendedKeysAvailable()) return;
        if (code.isEmpty() || reserved || (!mDirection.isEmpty() && !names.isEmpty())) {
            unsupported();
            return;
        }
        mTrigger = {{"type", "button"},
                    {"device", "keyboard"},
                    {"code", code},
                    {"modifiers", names}};
    }

    void keyReleaseEvent(QKeyEvent* event) override {
        event->accept();
        if (event->isAutoRepeat() || !mDown.remove(event->nativeScanCode())) {
            return;
        }
        if (mDown.isEmpty() && !mBare.isEmpty() && mTrigger.isEmpty()) {
            mTrigger = {{"type", "modifier"},
                        {"key", mBare},
                        {"mode", mHold ? "immediateHold" : "isolatedTap"}};
        }
        finishWhenReleased();
    }

    void wheelEvent(QWheelEvent* event) override {
        event->accept();
        const auto mods = event->modifiers();
        const int delta = modavdWheelDelta(event->angleDelta(), mods);
        if (!mTrigger.isEmpty() || !delta) return;
        mBare.clear();
        if (!mDirection.isEmpty() || mHold || !modavd::keymap::canEditWheelAim() ||
            mods.testFlag(Qt::MetaModifier) || mods.testFlag(Qt::GroupSwitchModifier)) {
            unsupported();
            return;
        }
        mTrigger = {{"type", "button"}, {"device", "mouse"},
                    {"code", delta > 0 ? "MouseWheelUp" : "MouseWheelDown"},
                    {"modifiers", modifierNames(mods)}};
        finishWhenReleased();
    }

    void mousePressEvent(QMouseEvent* event) override {
        event->accept();
        mBare.clear();
        if (!mTrigger.isEmpty()) {
            return;
        }
        QString code;
        switch (event->button()) {
            case Qt::MiddleButton:
                if (!extendedKeysAvailable()) return;
                code = QStringLiteral("MouseMiddle");
                break;
            case Qt::RightButton:
                code = QStringLiteral("MouseRight");
                break;
            case Qt::BackButton:
                code = QStringLiteral("MouseBack");
                break;
            case Qt::ForwardButton:
                code = QStringLiteral("MouseForward");
                break;
            default:
                break;
        }
        if (!mDirection.isEmpty() || code.isEmpty() ||
            event->modifiers().testFlag(Qt::MetaModifier) ||
            event->modifiers().testFlag(Qt::GroupSwitchModifier)) {
            unsupported();
            return;
        }
        mMouseDown = event->button();
        mTrigger = {{"type", "button"},
                    {"device", "mouse"},
                    {"code", code},
                    {"modifiers", modifierNames(event->modifiers())}};
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override { mousePressEvent(event); }

    void mouseReleaseEvent(QMouseEvent* event) override {
        event->accept();
        if (event->button() == mMouseDown) {
            mMouseDown = Qt::NoButton;
            finishWhenReleased();
        }
    }

   private:
    bool extendedKeysAvailable() {
        if (modavd::keymap::canEditExtendedKeys()) return true;
        mPrompt->setText(ui("Update the window and ModAVD Manager to use extended keys.",
                            "请更新窗口和 ModAVD 管理器以使用扩展键位。"));
        return false;
    }

    void unsupported() {
        mPrompt->setText(ui("This input cannot be bound here. Try another key.",
                            "无法在这里绑定此输入，请换一个按键。"));
    }

    void finishWhenReleased() {
        if (mDown.isEmpty() && mMouseDown == Qt::NoButton && !mTrigger.isEmpty()) {
            accept();
        }
    }

    const QString mDirection;
    const bool mHold;
    QLabel* mPrompt = nullptr;
    QSet<int> mDown;
    QString mBare;
    Qt::MouseButton mMouseDown = Qt::NoButton;
    QJsonObject mTrigger;
};

}  // namespace

QJsonObject captureModavdKeymapTrigger(QWidget* parent, QString direction, bool hold) {
    KeyCaptureDialog capture(parent, std::move(direction), hold);
    return capture.exec() == QDialog::Accepted ? capture.trigger() : QJsonObject();
}

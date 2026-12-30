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
#include "android/skin/qt/modavd-keymap-editor.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QKeySequence>
#include <QLabel>
#include <QLineF>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSet>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QUndoStack>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <optional>
#include <utility>

#include "android/skin/qt/emulator-container.h"
#include "android/skin/qt/emulator-qt-window.h"
#include "android/skin/qt/modavd-keymap-capture.h"
#include "android/skin/qt/modavd-keymap-guest-label.h"
#include "android/skin/qt/modavd-keymap-macro-edit.h"
#include "android/skin/qt/modavd-keymap-macro-panel.h"
#include "android/skin/qt/modavd-keymap-save.h"
#include "android/skin/qt/modavd-keymap-style.h"
#include "android/skin/qt/modavd-keymap.h"
#include "android/skin/qt/tool-window.h"

#ifdef _WIN32
#include <qt_windows.h>
#endif

namespace {

QString ui(const char* english, const char* chinese) {
    return QString::fromUtf8(leanChinese() ? chinese : english);
}

struct Direction {
    const char* field;
    const char* defaultCode;
    const char* name;
    const char* chinese;
};

constexpr Direction kDirections[] = {{"up", "KeyW", "Up", "上"},
                                     {"down", "KeyS", "Down", "下"},
                                     {"left", "KeyA", "Left", "左"},
                                     {"right", "KeyD", "Right", "右"}};

QJsonObject selectedProfile(const QJsonObject& document) {
    const auto id = document.value("activeProfileId");
    for (const auto& profile : document.value("profiles").toArray()) {
        if (profile.toObject().value("id") == id) {
            return profile.toObject();
        }
    }
    return {};
}

void replaceProfile(QJsonObject* document, const QJsonObject& profile) {
    auto profiles = document->value("profiles").toArray();
    for (qsizetype i = 0; i < profiles.size(); ++i) {
        if (profiles.at(i).toObject().value("id") == profile.value("id")) {
            profiles.replace(i, profile);
            document->insert("profiles", profiles);
            return;
        }
    }
}

bool joystickAction(const QJsonObject& action) {
    const auto type = action.value("type");
    return type == "joystick" || type == "ldPlayerJoystick";
}

bool radialAction(const QJsonObject& action) {
    return joystickAction(action) || action.value("type") == "aim";
}

QString localizedActionLabel(const QJsonObject& action, bool guestKeyIsBack) {
    const QString type = action.value("type").toString();
    if (type == "sequence") return ui("Tap sequence", "连续点按");
    if (type == "tap") {
        return ui("Tap", "点按");
    }
    if (type == "hold") {
        return ui("Hold", "按住");
    }
    if (type == "swipe") {
        return ui("Swipe", "滑动");
    }
    if (type == "swipeToCursor") {
        return ui("Swipe to cursor", "滑动到鼠标位置");
    }
    if (type == "aim") return ui("Directional skill", "方向技能");
    if (type == "joystick") {
        return ui("Joystick", "摇杆");
    }
    if (type == "ldPlayerJoystick") {
        return ui("LDPlayer joystick", "雷电摇杆");
    }
    if (type == "guestKey" && action.value("key") == "ESCAPE") {
        const auto mode = action.value("mode");
        if (mode == "hold" || mode == "pulse") {
            const auto label = modavd::keymap::guestKeyLabel(guestKeyIsBack, mode == "hold");
            return ui(label.en, label.zh);
        }
    }
    if (type == "systemKey") {
        const auto label = modavd::keymap::systemBackLabel(guestKeyIsBack);
        return action.value("key") == "HOME" ? ui("Android Home", "Android 主页")
                                             : ui(label.en, label.zh);
    }
    return ui("Unsupported action", "不支持的动作");
}

QJsonObject sequenceTap(QPointF point, int duration) {
    return {{"type", "tap"}, {"point", QJsonArray{point.x(), point.y()}}, {"durationMs", duration}};
}

QString keyLabel(QString code) {
    if (code.startsWith("Key")) {
        return code.mid(3);
    }
    if (code.startsWith("Digit")) {
        return code.mid(5);
    }
    if (code == "Control") {
        return QStringLiteral("Ctrl");
    }
    if (code == "MouseWheelUp") return ui("Wheel up", "滚轮向上");
    if (code == "MouseWheelDown") return ui("Wheel down", "滚轮向下");
    if (code == "MouseMiddle") {
        return ui("Middle mouse", "鼠标中键");
    }
    const auto extended = modavdExtendedKeyLabel(code);
    if (!extended.isEmpty()) return extended;
    if (code == "MouseRight") {
        return ui("Right mouse", "鼠标右键");
    }
    if (code == "MouseBack") {
        return ui("Mouse Back", "鼠标后退侧键");
    }
    if (code == "MouseForward") {
        return ui("Mouse Forward", "鼠标前进侧键");
    }
    if (code.startsWith("Arrow")) {
        return code.mid(5);
    }
    return code;
}

QString triggerLabel(const QJsonObject& trigger) {
    if (trigger.value("type") == "directional") {
        QStringList keys;
        for (const auto& direction : kDirections) {
            keys << keyLabel(trigger.value(direction.field).toString());
        }
        return keys.join(QLatin1Char('/'));
    }
    if (trigger.value("type") == "modifier") {
        return keyLabel(trigger.value("key").toString());
    }
    QStringList keys;
    for (const auto& modifier : trigger.value("modifiers").toArray()) {
        keys << keyLabel(modifier.toString());
    }
    if (trigger.value("code").isString()) {
        keys << keyLabel(trigger.value("code").toString());
    }
    return keys.isEmpty() ? ui("Unbound", "未绑定") : keys.join(QLatin1Char('+'));
}

QSet<QString> modifiers(const QJsonObject& trigger) {
    QSet<QString> result;
    for (const auto& modifier : trigger.value("modifiers").toArray()) {
        result.insert(modifier.toString());
    }
    return result;
}

QSet<QString> unmodifiedCodes(const QJsonObject& trigger) {
    QSet<QString> result;
    if (trigger.value("type") == "directional") {
        for (const auto& direction : kDirections) {
            result.insert(trigger.value(direction.field).toString());
        }
    } else if (trigger.value("type") == "button" &&
               trigger.value("modifiers").toArray().isEmpty()) {
        result.insert(trigger.value("code").toString());
    }
    return result;
}

bool conflicts(const QJsonObject& a, const QJsonObject& b) {
    const auto aType = a.value("type");
    const auto bType = b.value("type");
    if (aType == "modifier") {
        const auto key = a.value("key").toString();
        return (bType == "modifier" && b.value("key") == key) ||
               (a.value("mode") == "immediateHold" && modifiers(b).contains(key));
    }
    if (bType == "modifier") {
        return conflicts(b, a);
    }
    if (aType == "directional" || bType == "directional") {
        return unmodifiedCodes(a).intersects(unmodifiedCodes(b));
    }
    return aType == "button" && bType == "button" && a.value("code") == b.value("code") &&
           a.value("device") == b.value("device") && modifiers(a) == modifiers(b);
}

QJsonArray pointJson(QPointF point) { return {point.x(), point.y()}; }

QPointF pixelPoint(const QRect& rect, const QJsonValue& value) {
    const QJsonArray point = value.toArray();
    if (point.size() != 2) {
        return {};
    }
    return {rect.x() + std::max(0, rect.width() - 1) * point.at(0).toDouble(),
            rect.y() + std::max(0, rect.height() - 1) * point.at(1).toDouble()};
}

QPointF joystickPoint(QPointF point, qreal radius, QSize size) {
    const qreal shortEdge = std::min(size.width(), size.height());
    const qreal xInset = radius * shortEdge / size.width();
    const qreal yInset = radius * shortEdge / size.height();
    return {std::clamp(point.x(), xInset, 1.0 - xInset),
            std::clamp(point.y(), yInset, 1.0 - yInset)};
}

QPointF normalizedPoint(const QRect& rect, QPointF point) {
    return {
        std::clamp((point.x() - rect.x()) / std::max(1, rect.width() - 1), 0.0, 1.0),
        std::clamp((point.y() - rect.y()) / std::max(1, rect.height() - 1), 0.0, 1.0)};
}

constexpr const char* kHandleFields[] = {"point", "from", "to", "center"};
constexpr qreal kHandleRadius = 16;

QString freshId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

QJsonObject viewportFor(const EmulatorQtWindow* window) {
    const QSize size = window->keymapGuestSize();
    return {{"displayId", 0},
            {"width", size.width()},
            {"height", size.height()},
            {"rotation", window->keymapGuestRotation()}};
}

bool viewportMatches(const EmulatorQtWindow* window, const QJsonObject& profile) {
    return modavdKeymapViewportMatches(profile.value("viewport").toObject(),
                                       window->keymapGuestSize(),
                                       window->keymapGuestRotation());
}

using modavd::keymap::PointEvent;

class Canvas : public QWidget {
   public:
    explicit Canvas(EmulatorQtWindow* window)
        : QWidget(window, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
                          Qt::WindowTransparentForInput | Qt::NoDropShadowWindowHint) {
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_TranslucentBackground);
        setMouseTracking(true);
        // This non-activating tool window may never receive WindowDeactivate.
        connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            if (state != Qt::ApplicationActive) cancelPress();
        });
        hide();
    }

    void display(QRect content, QJsonArray bindings, QString selected, bool editing,
                 qreal opacity, int selectedStep) {
        auto* guest = parentWidget();
        if (mEditing != editing) setWindowFlag(Qt::WindowTransparentForInput, !editing);
        setGeometry(QRect(guest->mapToGlobal(content.topLeft()), content.size()));
        const QRegion visible = guest->visibleRegion().intersected(content).translated(-content.topLeft());
        if (visible == rect()) clearMask();
        else setMask(visible);
        mBindings = std::move(bindings);
        mSelected = std::move(selected);
        mEditing = editing;
        mOpacity = opacity;
        mSelectedStep = selectedStep;
        setVisible(guest->isVisible() && !guest->window()->isMinimized() &&
                   !visible.isEmpty() && (mEditing || !mBindings.isEmpty()));
        update();
    }

    std::function<void(QPointF, PointEvent)> movePoint;
    QPointer<modavd::keymap::MacroPanel> macro;

   protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        // A fully transparent pixel in a layered Windows window passes clicks through.
        if (mEditing) painter.fillRect(rect(), QColor(0, 0, 0, 1));
        painter.setRenderHint(QPainter::Antialiasing);
        if (mEditing && macro) return macro->draw(painter, rect());
        painter.setOpacity(mEditing ? 1 : mOpacity);
        const auto drawLabel = [this, &painter](QPointF at, const QString& label) {
            const qreal labelWidth = std::max(
                qreal(32), qreal(fontMetrics().horizontalAdvance(label) + 12));
            const QRectF tag(at.x() - labelWidth / 2, at.y() - kHandleRadius,
                             labelWidth, kHandleRadius * 2);
            painter.setBrush(QColor(20, 24, 31, 235));
            painter.drawRoundedRect(tag, kHandleRadius, kHandleRadius);
            painter.drawText(tag, Qt::AlignCenter, label);
        };
        for (const auto& entry : mBindings) {
            const auto binding = entry.toObject();
            const auto action = binding.value("action").toObject();
            const auto trigger = binding.value("trigger").toObject();
            const QString label = trigger.isEmpty() ? QStringLiteral("+") : triggerLabel(trigger);
            const bool selected = binding.value("id") == mSelected;
            const QColor outline = selected ? QColor(118, 215, 255) : Qt::white;
            painter.setPen(QPen(outline, selected ? 2.5 : 1.5));
            painter.setBrush(Qt::NoBrush);
            if (action.value("type") == "sequence") {
                if (!modavdKeymapSequenceRemainingMs(action)) continue;
                const auto steps = action.value("steps").toArray();
                for (qsizetype i = 0; i < steps.size(); ++i) {
                    const auto point = steps.at(i).toObject().value("point");
                    if (!point.isArray()) continue;
                    const auto at = pixelPoint(rect(), point);
                    // Show the key at the first tap. Show numbered taps when editing this sequence.
                    if (!mEditing || !selected) {
                        drawLabel(at, label);
                        break;
                    }
                    const QRectF tag(at.x() - 13, at.y() - 13, 26, 26);
                    painter.setBrush(i == mSelectedStep ? QColor(13, 82, 117) : QColor(20, 24, 31));
                    painter.drawEllipse(tag);
                    painter.drawText(tag, Qt::AlignCenter, QString::number(i + 1));
                }
                continue;
            }
            if (mEditing && action.value("type") == "swipe") {
                painter.drawLine(pixelPoint(rect(), action.value("from")),
                                 pixelPoint(rect(), action.value("to")));
            }
            if (mEditing && radialAction(action)) {
                const qreal radius =
                    action.value("radius").toDouble() * std::min(width(), height());
                painter.drawEllipse(pixelPoint(rect(), action.value("center")), radius,
                                    radius);
            }
            for (const char* field : kHandleFields) {
                const auto point = action.value(field);
                const bool isSwipeEnd = field == QByteArray("to");
                if (!point.isArray() || (!mEditing && isSwipeEnd)) {
                    continue;
                }
                drawLabel(pixelPoint(rect(), point),
                          isSwipeEnd && !trigger.isEmpty() ? QStringLiteral("→") : label);
            }
        }
    }

    bool event(QEvent* event) override {
        if (event->type() == QEvent::UngrabMouse || event->type() == QEvent::WindowDeactivate ||
            event->type() == QEvent::Hide || event->type() == QEvent::Resize) {
            cancelPress();
        }
        if (mEditing &&
            (event->type() == QEvent::ContextMenu || event->type() == QEvent::Wheel ||
             event->type() == QEvent::MouseButtonDblClick)) {
            event->accept();
            return true;
        }
        return QWidget::event(event);
    }

    void mousePressEvent(QMouseEvent* event) override {
        event->accept();
        if (mEditing && event->button() == Qt::LeftButton && movePoint) {
            cancelPress();
            mPressed = true;
            movePoint(event->position(), PointEvent::Press);
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        event->accept();
        if (!(event->buttons() & Qt::LeftButton)) {
            cancelPress();
            if (macro) setCursor(macro->cursorFor(event->position(), rect()));
        } else if (mPressed && movePoint) {
            movePoint(event->position(), PointEvent::Move);
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        event->accept();
        if (mPressed && event->button() == Qt::LeftButton) {
            mPressed = false;
            if (movePoint) {
                movePoint(event->position(), PointEvent::Release);
            }
        }
    }

   private:
    void cancelPress() {
        if (std::exchange(mPressed, false) && movePoint) {
            movePoint({}, PointEvent::Cancel);
        }
    }

    QJsonArray mBindings;
    QString mSelected;
    bool mEditing = false;
    bool mPressed = false;
    qreal mOpacity = 0.75;
    int mSelectedStep = 0;
};

class DraftEdit : public QUndoCommand {
   public:
    DraftEdit(QJsonObject before, QJsonObject after,
              std::function<void(QJsonObject)> apply)
        : mBefore(std::move(before)),
          mAfter(std::move(after)),
          mApply(std::move(apply)) {}

    void undo() override { mApply(mBefore); }
    void redo() override { mApply(mAfter); }

   private:
    QJsonObject mBefore;
    QJsonObject mAfter;
    std::function<void(QJsonObject)> mApply;
};

// Qt has no translations here.
void nameButtons(QInputDialog& prompt) {
    prompt.setOkButtonText(ui("OK", "确定"));
    prompt.setCancelButtonText(ui("Cancel", "取消"));
}

// Takes no room while there is nothing to say.
class NoticeLabel final : public QLabel {
   public:
    using QLabel::QLabel;
    QSize sizeHint() const override { return text().isEmpty() ? QSize() : QLabel::sizeHint(); }
    QSize minimumSizeHint() const override {
        return text().isEmpty() ? QSize(0, 0) : QLabel::minimumSizeHint();
    }
    int heightForWidth(int width) const override {
        return text().isEmpty() ? 0 : QLabel::heightForWidth(width);
    }
};

class KeymapEditor : public QDialog {
   public:
    explicit KeymapEditor(EmulatorQtWindow* window);
    ~KeymapEditor() override { delete mCanvas.data(); }
    void openEditor();

   protected:
    void reject() override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* source, QEvent* event) override;

   private:
    struct Drag {
        QJsonArray preview;
        qsizetype binding;
        const char* field;
        int step;
        QPointF start;
        bool started = false;
        QPointF macroOffset = {};
    };

    QPushButton* button(QHBoxLayout* row, const QString& caption,
                        const std::function<void()>& click);
    QJsonObject referencedMacro(const QJsonObject& action) const {
        for (const auto value : mDraft.value("macros").toArray()) {
            const auto macro = value.toObject();
            if (macro.value("id") == action.value("macroId")) return macro;
        }
        return {};
    }
    QString actionLabel(const QJsonObject& action) const {
        if (action.value("type") == "macroRef") {
            const auto macro = referencedMacro(action);
            if (macro.isEmpty()) return ui("Missing macro", "找不到引用的宏");
            return ui("Macro · %1", "宏 · %1").arg(macro.value("name").toString());
        }
        return localizedActionLabel(action, mWindow && mWindow->keymapGuestKeyIsBack());
    }
    void closeToGuest(DialogCode result, bool switchToGameControls = false);
#ifdef _WIN32
    bool nativeEvent(const QByteArray& type, void* message, qintptr* result) override;
#endif
    void positionBesideWindow();
    void reloadDraft();
    void refresh();
    void refreshBinding();
    void refreshCanvas();
    void updateRuntimeStatus();
    void applyDraft(QJsonObject document);
    void edit(QJsonObject after);
    void editProfile(QJsonObject profile);
    void chooseProfile(int index);
    QString requestProfileName(const QString& initial, const QString& currentId = {});
    void addProfile(bool duplicate);
    void renameProfile();
    void deleteProfile();
    void adaptProfile();
    bool editMacroPositions(QJsonObject viewport, qsizetype dragged = -1, QPointF offset = {});
    void openMacro(bool create);
    void closeMacro();
    void addControl(QString type);
    void addBinding(QJsonObject action, QJsonObject trigger = {});
    void movePoint(QPointF at, PointEvent event);
    void recordBinding();
    void deleteBinding();
    enum class StepChange { AddTap, AddWait, Pick, Up, Down, Remove };
    void changeStep(StepChange change);
    void updateSteps(QJsonArray steps, int selected);
    void changeParameter(int value);
    void proceed(const std::function<void()>& next);
    void save(bool enable, const std::function<void(bool)>& next = {});
    void saveCopy(const std::function<void()>& next = {});
    void pause();

    QJsonArray bindings() const;
    qsizetype bindingIndex() const;
    void updateBinding(QJsonArray updated);

    const QPointer<EmulatorQtWindow> mWindow;
    const QPointer<Canvas> mCanvas;
    QUndoStack mUndo;
    QJsonObject mSaved;
    QJsonObject mDraft;
    QString mSelection;
    QString mPlacing;
    QString mLoadError;
    std::optional<Drag> mDrag;
    bool mBusy = false;
    bool mCollapsed = false;
    bool mSnapshotPaused = false;

    QLabel* mRuntime = nullptr;
    QLabel* mNotice = nullptr;
    QWidget* mMain = nullptr;
    QPushButton* mEditMacro = nullptr;
    QPushButton* mNewMacro = nullptr;
    QPointer<modavd::keymap::MacroPanel> mMacro;
    QWidget* mBody = nullptr;
    QComboBox* mProfiles = nullptr;
    QPushButton* mClone = nullptr;
    QPushButton* mNew = nullptr;
    QPushButton* mRename = nullptr;
    QPushButton* mReload = nullptr;
    QPushButton* mDeleteProfile = nullptr;
    QPushButton* mAdapt = nullptr;
    QPushButton* mAdd = nullptr;
    QListWidget* mBindings = nullptr;
    QPushButton* mRecord = nullptr;
    QPushButton* mDeleteBinding = nullptr;
    QLabel* mParameterLabel = nullptr;
    QSpinBox* mParameter = nullptr;
    QLabel* mSequenceError = nullptr;
    QComboBox* mSteps = nullptr;
    QPushButton* mStepMenu = nullptr;
    QAction* mAddTap = nullptr;
    QAction* mAddWait = nullptr;
    QAction* mPick = nullptr;
    QAction* mUp = nullptr;
    QAction* mDown = nullptr;
    QAction* mRemoveStep = nullptr;
    int mStep = 0;
    QCheckBox* mHints = nullptr;
    QCheckBox* mCopyEnabled = nullptr;
    QSlider* mOpacity = nullptr;
    QPushButton* mSave = nullptr;
    QPushButton* mEnable = nullptr;
    QPushButton* mCopy = nullptr;
    QPushButton* mPause = nullptr;
    QPushButton* mCancel = nullptr;
};

KeymapEditor::KeymapEditor(EmulatorQtWindow* window)
    : QDialog(window->containerWindow(), Qt::Dialog | Qt::CustomizeWindowHint |
                                             Qt::WindowTitleHint | Qt::WindowCloseButtonHint),
      mWindow(window),
      mCanvas(new Canvas(window)) {
    setWindowTitle(modavdKeymapEditorTitle());
    using modavd::keymap::setRole;
    auto* pages = new QVBoxLayout(this);
    pages->setContentsMargins(0, 0, 0, 0);
    mMain = new QWidget(this);
    pages->addWidget(mMain);
    auto* layout = new QVBoxLayout(mMain);
    layout->setContentsMargins(14, 10, 14, 14);
    layout->setSpacing(10);
    const auto heading = [this](const QString& text) {
        auto* label = new QLabel(text, mBody);
        setRole(label, "heading");
        return label;
    };
    const auto separator = [this](QVBoxLayout* to) {
        auto* line = new QFrame(this);
        line->setObjectName(QStringLiteral("separator"));
        to->addWidget(line);
    };

    // The state, and what gets the panel out of the way.
    auto* quick = new QHBoxLayout;
    quick->setSpacing(4);
    mRuntime = new QLabel(this);
    mRuntime->setWordWrap(true);
    mRuntime->setTextFormat(Qt::PlainText);
    setRole(mRuntime, "note");
    quick->addWidget(mRuntime, 1);
    auto* collapse = new QPushButton(ui("Collapse", "收起"), this);
    collapse->setAutoDefault(false);
    setRole(collapse, "plain");
    connect(collapse, &QPushButton::clicked, this, [this, collapse] {
        mCollapsed = !mCollapsed;
        mBody->setVisible(!mCollapsed);
        collapse->setText(mCollapsed ? ui("Expand", "展开") : ui("Collapse", "收起"));
        adjustSize();
    });
    auto* back = button(quick, ui("Return to game controls", "返回游戏控制"), [this] {
        proceed([this] { closeToGuest(Rejected, true); });
    });
    setRole(back, "plain");
    quick->addWidget(collapse);
    setTabOrder(back, collapse);
    layout->addLayout(quick);

    mBody = new QWidget(this);
    auto* body = new QVBoxLayout(mBody);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(8);
    layout->addWidget(mBody);

    // A heading shares its row with what is done to the whole of it.
    auto* profileActions = new QHBoxLayout;
    profileActions->setSpacing(0);
    profileActions->addWidget(heading(ui("Profile", "方案")));
    profileActions->addStretch();
    body->addLayout(profileActions);
    mProfiles = new QComboBox(mBody);
    mProfiles->setAccessibleName(ui("Profile", "方案"));
    connect(mProfiles, &QComboBox::activated, this, &KeymapEditor::chooseProfile);
    body->addWidget(mProfiles);

    mNew = button(profileActions, ui("New", "新建"), [this] { addProfile(false); });
    mClone =
        button(profileActions, ui("Duplicate", "复制"), [this] { addProfile(true); });
    mRename = button(profileActions, ui("Rename", "重命名"), [this] { renameProfile(); });
    mDeleteProfile =
        button(profileActions, ui("Delete", "删除"), [this] { deleteProfile(); });
    for (auto* plain : {mNew, mClone, mRename}) {
        setRole(plain, "plain");
    }
    setRole(mDeleteProfile, "danger");

    auto* adjust = new QHBoxLayout;
    mAdapt = button(adjust, ui("Adapt to current view", "适配当前画面"),
                    [this] { adaptProfile(); });
    setRole(mAdapt, "tonal");
    body->addLayout(adjust);

    separator(body);
    auto* history = new QHBoxLayout;
    history->setSpacing(0);
    history->addWidget(heading(ui("Controls", "控件")));
    history->addStretch();
    mNewMacro = button(history, ui("New macro", "新建宏"), [this] { openMacro(true); });
    setRole(mNewMacro, "tonal");
    body->addLayout(history);
    mBindings = new QListWidget(mBody);
    mBindings->setAccessibleName(ui("Bindings", "按键绑定"));
    mBindings->setSelectionMode(QAbstractItemView::SingleSelection);
    mBindings->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mBindings->setMinimumHeight(96);
    body->addWidget(mBindings);
    connect(mBindings, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        if (mEditMacro->isVisible()) openMacro(false);
    });
    connect(mBindings, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current) {
                mDrag.reset();
                mStep = 0;
                if (!mPlacing.isEmpty()) mNotice->clear();
                mPlacing.clear();
                mSelection = current ? current->data(Qt::UserRole).toString() : QString();
                refreshBinding();
                refreshCanvas();
            });

    auto* controls = new QHBoxLayout;
    controls->setSpacing(6);
    mAdd = new QPushButton(ui("Add control", "添加控件"), mBody);
    mAdd->setProperty("menu", true);
    setRole(mAdd, "tonal");
    auto* addMenu = new QMenu(mAdd);
    modavd::keymap::dress(addMenu);
    for (const char* type : {"tap", "hold", "swipe", "swipeToCursor", "aim", "joystick", "sequence"}) {
        auto* item = addMenu->addAction(actionLabel({{"type", type}}), this,
                                        [this, type] { addControl(type); });
        if (type == QByteArray("swipeToCursor") || type == QByteArray("aim")) {
            item->setVisible(false);
            connect(addMenu, &QMenu::aboutToShow, item, [item, type] {
                item->setVisible(type == QByteArray("aim") ? modavd::keymap::canEditWheelAim()
                                                          : modavd::keymap::canEditSwipeToCursor());
            });
        }
    }
    auto* macroMenu = addMenu->addMenu(ui("Macro", "宏"));
    modavd::keymap::dress(macroMenu);
    connect(addMenu, &QMenu::aboutToShow, macroMenu, [this, macroMenu] {
        macroMenu->clear();
        if (modavd::keymap::canEditMacro()) {
            macroMenu->addAction(ui("New macro…", "新建宏…"), this, [this] { openMacro(true); });
            macroMenu->addSeparator();
        }
        const auto viewport = selectedProfile(mDraft).value("viewport");
        for (const auto entry : mDraft.value("macros").toArray()) {
            const auto macro = entry.toObject();
            if (macro.value("viewport") != viewport) continue;
            const QJsonObject action{{"type", "macroRef"}, {"macroId", macro.value("id")}};
            macroMenu->addAction(macro.value("name").toString().replace("&", "&&"),
                                 this, [this, action] { addBinding(action); });
        }
        macroMenu->menuAction()->setVisible(!macroMenu->isEmpty());
    });
    addMenu->addSeparator();
    for (const char* key : {"BACK", "HOME"}) {
        const QJsonObject action{{"type", "systemKey"}, {"key", key}};
        addMenu->addAction(actionLabel(action), this,
                           [this, action] { addBinding(action); });
    }
    for (const char* mode : {"pulse", "hold"}) {
        const QJsonObject action{{"type", "guestKey"}, {"key", "ESCAPE"}, {"mode", mode}};
        auto* item = addMenu->addAction(actionLabel(action), this, [this, action] {
            if (modavd::keymap::canEditGuestKey(action.value("key").toString())) addBinding(action);
        });
        item->setVisible(false);
        connect(addMenu, &QMenu::aboutToShow, item, [item, action] {
            item->setVisible(modavd::keymap::canEditGuestKey(action.value("key").toString()));
        });
    }
    mAdd->setMenu(addMenu);
    controls->addWidget(mAdd);
    mRecord =
        button(controls, ui("Record binding", "录入按键"), [this] { recordBinding(); });
    mDeleteBinding =
        button(controls, ui("Remove control", "移除控件"), [this] { deleteBinding(); });
    setRole(mDeleteBinding, "danger");
    controls->addStretch();
    body->addLayout(controls);

    mEditMacro = new QPushButton(ui("Edit macro…", "编辑宏…"), mBody);
    mEditMacro->setAutoDefault(false);
    connect(mEditMacro, &QPushButton::clicked, this, [this] { openMacro(false); });
    body->addWidget(mEditMacro);
    auto* stepRow = new QHBoxLayout;
    mSteps = new QComboBox(mBody);
    mSteps->setAccessibleName(ui("Sequence steps", "连续点按步骤"));
    stepRow->addWidget(mSteps, 1);
    connect(mSteps, &QComboBox::activated, this, [this](int index) {
        mDrag.reset();
        mStep = index;
        mPlacing.clear();
        mNotice->clear();
        refreshBinding();
        refreshCanvas();
    });
    mStepMenu = new QPushButton(ui("Edit step", "编辑步骤"), mBody);
    mStepMenu->setAutoDefault(false);
    mStepMenu->setProperty("menu", true);
    auto* stepMenu = new QMenu(mStepMenu);
    modavd::keymap::dress(stepMenu);
    auto stepAction = [this, stepMenu](QString label, StepChange change) {
        return stepMenu->addAction(label, this, [this, change] { changeStep(change); });
    };
    mAddTap = stepAction(ui("Insert tap", "插入点按"), StepChange::AddTap);
    mAddWait = stepAction(ui("Insert wait", "插入等待"), StepChange::AddWait);
    mPick = stepAction(ui("Pick point again", "重新取点"), StepChange::Pick);
    stepMenu->addSeparator();
    mUp = stepAction(ui("Move up", "上移"), StepChange::Up);
    mDown = stepAction(ui("Move down", "下移"), StepChange::Down);
    mRemoveStep = stepAction(ui("Remove step", "移除步骤"), StepChange::Remove);
    mStepMenu->setMenu(stepMenu);
    stepRow->addWidget(mStepMenu);
    body->addLayout(stepRow);
    mSequenceError = new QLabel(ui("Invalid tap sequence. Remove this control or correct the profile.",
                                   "连续点按无效。请移除此控件或修正方案文件。"), mBody);
    mSequenceError->setWordWrap(true);
    setRole(mSequenceError, "warning");
    body->addWidget(mSequenceError);

    const auto form = [body] {
        auto* rows = new QFormLayout;
        rows->setHorizontalSpacing(12);
        rows->setVerticalSpacing(8);
        rows->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        body->addLayout(rows);
        return rows;
    };
    mParameterLabel = new QLabel(mBody);
    mParameter = new QSpinBox(mBody);
    mParameterLabel->setBuddy(mParameter);
    form()->addRow(mParameterLabel, mParameter);
    connect(mParameter, &QSpinBox::valueChanged, this, &KeymapEditor::changeParameter);
    separator(body);
    auto* preferences = form();
    mHints = new QCheckBox(ui("Show key hints", "显示按键提示"), mBody);
    preferences->addRow(mHints);
    connect(mHints, &QCheckBox::toggled, this, [this](bool enabled) {
        QJsonObject document = mDraft;
        document.insert("showHints", enabled);
        edit(document);
    });
    mCopyEnabled = new QCheckBox(ui("Enable mapping in copy", "在副本中启用映射"), mBody);
    preferences->addRow(mCopyEnabled);
    connect(mCopyEnabled, &QCheckBox::toggled, this, [this](bool enabled) {
        auto document = mDraft;
        document.insert("enabled", enabled);
        edit(document);
    });
    mOpacity = new QSlider(Qt::Horizontal, mBody);
    mOpacity->setRange(0, 100);
    mOpacity->setSingleStep(5);
    mOpacity->setFixedHeight(24);
    preferences->addRow(ui("Hint &opacity", "提示透明度"), mOpacity);
    connect(mOpacity, &QSlider::valueChanged, this, [this](int percent) {
        QJsonObject document = mDraft;
        document.insert("hintOpacity", percent / 100.0);
        edit(document);
    });
    auto* undo = button(history, ui("Undo", "撤销"), [this] { mUndo.undo(); });
    undo->setShortcut(QKeySequence::Undo);
    undo->setEnabled(false);
    connect(&mUndo, &QUndoStack::canUndoChanged, undo, &QPushButton::setEnabled);
    auto* redo = button(history, ui("Redo", "重做"), [this] { mUndo.redo(); });
    redo->setShortcut(QKeySequence::Redo);
    redo->setEnabled(false);
    connect(&mUndo, &QUndoStack::canRedoChanged, redo, &QPushButton::setEnabled);
    mReload = button(history, ui("Reload", "重新加载"),
                     [this] { proceed([this] { reloadDraft(); }); });
    for (auto* plain : {undo, redo, mReload}) {
        setRole(plain, "plain");
    }

    mNotice = new NoticeLabel(this);
    mNotice->setTextFormat(Qt::PlainText);
    mNotice->setWordWrap(true);
    setRole(mNotice, "warning");
    layout->addWidget(mNotice);

    separator(layout);
    auto* finishing = new QHBoxLayout;
    finishing->setSpacing(6);
    mPause = button(finishing, ui("Pause", "暂停"), [this] { pause(); });
    finishing->addStretch();
    mCancel = button(finishing, ui("Cancel", "取消"), [this] { reject(); });
    mSave = button(finishing, ui("Save", "保存"),
                   [this] { save(mSaved.value("enabled").toBool()); });
    mCopy = button(finishing, ui("Save a copy…", "另存副本…"), [this] { saveCopy(); });
    mEnable = button(finishing, ui("Save and enable", "保存并启用"), [this] {
        save(true, [this](bool applied) {
            if (applied) {
                closeToGuest(Accepted);
            }
        });
    });
    const bool standalone = modavd::keymap::isStandaloneSnapshot();
    mCopyEnabled->setVisible(standalone);
    mSave->setVisible(!standalone);
    mEnable->setVisible(!standalone);
    mCopy->setVisible(standalone);
    setRole(mPause, "plain");
    setRole(mCopy, "primary");
    setRole(mEnable, "primary");
    layout->addLayout(finishing);
    setMinimumWidth(340);
    setTabOrder(mProfiles, mClone);

    mCanvas->movePoint = [this](QPointF at, PointEvent event) { movePoint(at, event); };
    mWindow->installEventFilter(this);
    mWindow->containerWindow()->installEventFilter(this);
    connect(mWindow, &EmulatorQtWindow::keymapStatusChanged, this, [this] {
        updateRuntimeStatus();
        refreshCanvas();
        if (isVisible() && !mDraft.isEmpty()) {
            const auto profile = selectedProfile(mDraft);
            const bool matches = viewportMatches(mWindow, profile);
            mAdapt->setVisible(!profile.isEmpty() && !matches);
            mAdapt->setEnabled(!mWindow->keymapGuestSize().isEmpty());
            mEnable->setEnabled(!mBusy && matches && !mWindow->keymapEmergencyStopped());
        }
    });
    updateRuntimeStatus();
    refreshCanvas();
}

QPushButton* KeymapEditor::button(QHBoxLayout* row, const QString& caption,
                                  const std::function<void()>& click) {
    auto* result = new QPushButton(caption, this);
    result->setAutoDefault(false);
    row->addWidget(result);
    connect(result, &QPushButton::clicked, this, click);
    return result;
}

void KeymapEditor::openEditor() {
    if (!isVisible()) {
        // As the title bar is now; it follows Windows' theme.
        modavd::keymap::dress(this);
        reloadDraft();
        adjustSize();
        positionBesideWindow();
        show();
        // Its frame has a size only now.
        positionBesideWindow();
    }
    raise();
    activateWindow();
}

#ifdef _WIN32
bool KeymapEditor::nativeEvent(const QByteArray& type, void* message, qintptr* result) {
    // When the owner moves, the emulator's Qt also moves its dialogs. It
    // passes the current client size as the new outer size, losing one
    // caption and border per move. Keep the size for that move only.
    const auto* event = static_cast<MSG*>(message);
    if (event->message == WM_WINDOWPOSCHANGING && isVisible()) {
        auto* pos = reinterpret_cast<WINDOWPOS*>(event->lParam);
        RECT client{};
        if (pos->flags == (SWP_NOZORDER | SWP_NOACTIVATE) &&
            GetClientRect(event->hwnd, &client) &&
            pos->cx == client.right && pos->cy == client.bottom)
            pos->flags |= SWP_NOSIZE;
    }
    return QDialog::nativeEvent(type, message, result);
}
#endif

void KeymapEditor::positionBesideWindow() {
    const QWidget* anchor = mWindow->containerWindow();
    if (anchor->isMinimized() || !anchor->screen()) return;
    const QRect area = anchor->screen()->availableGeometry();
    const QRect frame = anchor->frameGeometry();
    const QSize panel = frameSize();
    const int right = frame.right() + 8;
    const int left = frame.left() - panel.width() - 8;
    const bool fitsRight = right + panel.width() <= area.right() + 1;
    const bool fitsLeft = left >= area.left();
    const int x = fitsRight ? right : fitsLeft ? left : frame.right() - panel.width() - 8;
    // Over the window it goes below the title bar, whose buttons stay free.
    const int y = fitsRight || fitsLeft
            ? frame.top() : frame.top() + ToolWindow::windowChrome().height() + 8;
    move(std::clamp(x, area.left(), std::max(area.left(), area.right() + 1 - panel.width())),
         std::clamp(y, area.top(), std::max(area.top(), area.bottom() + 1 - panel.height())));
}

void KeymapEditor::reloadDraft() {
    mCopy->setVisible(modavd::keymap::isStandaloneSnapshot());
    mLoadError.clear();
    mSaved = modavd::keymap::loadDocument(&mLoadError);
    mNotice->clear();
    mUndo.clear();
    mSelection.clear();
    applyDraft(mSaved);
}

void KeymapEditor::reject() {
    if (mMacro) {
        if (mMacro->escape()) return;
        if (mMacro->changed()) {
            QMessageBox box(QMessageBox::Question, windowTitle(),
                    ui("Discard changes to this macro?", "放弃对这个宏的修改吗？"),
                    QMessageBox::NoButton, this);
            auto* discard = box.addButton(ui("Discard", "放弃修改"), QMessageBox::DestructiveRole);
            box.setDefaultButton(box.addButton(ui("Keep editing", "继续编辑"), QMessageBox::RejectRole));
            modavd::keymap::dress(&box);
            box.exec();
            if (box.clickedButton() != discard) return;
        }
        closeMacro();
        return;
    }
    if (mDrag) {
        mDrag.reset();
        refreshCanvas();
        return;
    }
    proceed([this] { closeToGuest(Rejected); });
}

void KeymapEditor::closeToGuest(DialogCode result, bool switchToGameControls) {
    const QPointer<EmulatorContainer> guest = mWindow ? mWindow->containerWindow() : nullptr;
    const auto* active = QApplication::activeWindow();
    const bool editorWasVisible = isVisible();
    const bool editorOwnedFocus = active == this ||
        (active && active->parentWidget() == this && !active->isVisible());
    QDialog::done(result);
    if (!editorWasVisible || !mWindow || !guest || !guest->isVisible() || guest->isMinimized() ||
        QCoreApplication::closingDown() || mWindow->safeShutdownInProgress()) {
        return;
    }
    if (switchToGameControls) {
        mWindow->returnToGameControls();
    }
    if (QApplication::activeModalWidget()) {
        return;
    }
    if (editorOwnedFocus && QApplication::applicationState() == Qt::ApplicationActive) {
        guest->activateWindow();
        guest->setFocus(Qt::OtherFocusReason);
    }
}

void KeymapEditor::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    mWindow->setKeymapEditing(true);
    refreshCanvas();
}

void KeymapEditor::resizeEvent(QResizeEvent* event) {
    QDialog::resizeEvent(event);
    // A control with more to set makes the panel taller: its last row must not
    // end up behind the taskbar.
    if (isVisible() && screen()) {
        const QRect area = screen()->availableGeometry();
        const int over = frameGeometry().bottom() - area.bottom();
        if (over > 0) {
            move(x(), std::max(area.top(), y() - over));
        }
    }
}

void KeymapEditor::hideEvent(QHideEvent* event) {
    QDialog::hideEvent(event);
    if (mWindow) {
        mWindow->setKeymapEditing(false);
        refreshCanvas();
    }
}

bool KeymapEditor::eventFilter(QObject* source, QEvent* event) {
    if (mWindow && (source == mWindow || source == mWindow->containerWindow()) &&
        (event->type() == QEvent::Resize || event->type() == QEvent::Show ||
         event->type() == QEvent::Hide || event->type() == QEvent::WindowStateChange ||
         event->type() == QEvent::Move)) {
        if (source == mWindow->containerWindow() && isVisible() && event->type() != QEvent::Hide)
            positionBesideWindow();
        refreshCanvas();
    }
    return QDialog::eventFilter(source, event);
}

void KeymapEditor::updateRuntimeStatus() {
    const bool stopped = mWindow->keymapEmergencyStopped();
    mPause->setEnabled(stopped || (!mBusy && !mDraft.isEmpty() && !mSaved.isEmpty()));
    if (!modavd::keymap::isStandaloneSnapshot()) {
        mPause->setText(stopped ? ui("Resume mapping", "解除急停") : ui("Pause", "暂停"));
    }
    const QString status = mWindow->keymapStatus();
    if (mRuntime->text() != status) {
        mRuntime->setText(status);
    }
}

void KeymapEditor::refresh() {
    const QSignalBlocker profileSignals(mProfiles);
    const QSignalBlocker bindingSignals(mBindings);
    const QSignalBlocker hintSignals(mHints);
    const QSignalBlocker copySignals(mCopyEnabled);
    const QSignalBlocker opacitySignals(mOpacity);
    const QJsonObject profile = selectedProfile(mDraft);
    const bool valid = !mDraft.isEmpty();
    const bool hasProfile = !profile.isEmpty();
    const bool compatible = hasProfile && viewportMatches(mWindow, profile);
    mBody->setEnabled(!mBusy);
    mProfiles->clear();
    for (const auto& entry : mDraft.value("profiles").toArray()) {
        const auto item = entry.toObject();
        mProfiles->addItem(item.value("name").toString(), item.value("id").toString());
    }
    mProfiles->setCurrentIndex(
        mProfiles->findData(mDraft.value("activeProfileId").toString()));
    mNew->setEnabled(valid);
    mReload->setEnabled(!mBusy);
    mProfiles->setEnabled(mProfiles->count() > 0);
    mClone->setEnabled(hasProfile);
    mRename->setEnabled(hasProfile);
    mDeleteProfile->setEnabled(hasProfile);
    mAdapt->setVisible(hasProfile && !compatible);
    mAdd->setEnabled(hasProfile);
    mNewMacro->setVisible(modavd::keymap::canEditMacro());
    mNewMacro->setEnabled(hasProfile);
    mAdapt->setEnabled(!mWindow->keymapGuestSize().isEmpty());
    mBindings->clear();
    for (const auto& entry : bindings()) {
        const auto binding = entry.toObject();
        const auto id = binding.value("id").toString();
        const auto action = actionLabel(binding.value("action").toObject());
        const auto trigger = triggerLabel(binding.value("trigger").toObject());
        auto* item = new QListWidgetItem(QStringLiteral("%1 · %2").arg(action, trigger),
                                         mBindings);
        item->setData(Qt::UserRole, id);
        if (id == mSelection) {
            mBindings->setCurrentItem(item);
        }
    }
    mCopyEnabled->setEnabled(hasProfile);
    mCopyEnabled->setChecked(hasProfile && mDraft.value("enabled").toBool());
    mHints->setEnabled(valid);
    mHints->setChecked(mDraft.value("showHints").toBool());
    mOpacity->setValue(qRound(mDraft.value("hintOpacity").toDouble(0.75) * 100));
    mOpacity->setEnabled(mHints->isChecked());
    mSave->setEnabled(!mBusy && valid && mDraft != mSaved);
    mEnable->setEnabled(!mBusy && hasProfile && compatible && !mWindow->keymapEmergencyStopped());
    mCopy->setEnabled(!mBusy && valid);
    updateRuntimeStatus();
    mCancel->setEnabled(!mBusy);
    if (!valid) {
        mNotice->setText(mLoadError);
    }
    refreshBinding();
    refreshCanvas();
}

QJsonArray KeymapEditor::bindings() const {
    return selectedProfile(mDraft).value("bindings").toArray();
}

qsizetype KeymapEditor::bindingIndex() const {
    const auto items = bindings();
    for (qsizetype i = 0; i < items.size(); ++i) {
        if (items.at(i).toObject().value("id") == mSelection) {
            return i;
        }
    }
    return -1;
}

void KeymapEditor::refreshBinding() {
    const QSignalBlocker block(mParameter);
    const auto selected = bindingIndex();
    const auto action =
        selected < 0 ? QJsonObject()
                     : bindings().at(selected).toObject().value("action").toObject();
    const auto type = action.value("type");
    const auto remaining = modavdKeymapSequenceRemainingMs(action);
    const bool invalidSequence = type == "sequence" && !remaining;
    mEditMacro->setVisible(type == "macroRef" && modavd::keymap::canEditMacro());
    mSequenceError->setVisible(invalidSequence);
    mRecord->setEnabled(selected >= 0 && !invalidSequence);
    mDeleteBinding->setEnabled(selected >= 0);
    const bool joystick = radialAction(action);
    const auto steps = action.value("steps").toArray();
    const bool sequence = remaining.has_value();
    mSteps->setVisible(sequence);
    mStepMenu->setVisible(sequence);
    int duration = action.value("durationMs").toInt();
    int maxDuration = 10000;
    mSteps->clear();
    if (sequence) {
        mStep = std::clamp(mStep, 0, int(steps.size()) - 1);
        int taps = 0;
        for (const auto entry : steps) {
            const auto step = entry.toObject();
            const bool tap = step["type"] == "tap";
            if (tap) ++taps;
            mSteps->addItem(QStringLiteral("%1. %2  ·  %3 ms")
                                .arg(mSteps->count() + 1)
                                .arg(tap ? ui("Tap", "点按") : ui("Wait", "等待"))
                                .arg(step["durationMs"].toInt()));
        }
        mSteps->setCurrentIndex(mStep);
        const auto current = steps.at(mStep).toObject();
        duration = current["durationMs"].toInt();
        maxDuration = std::min(maxDuration, duration + *remaining);
        mAddWait->setEnabled(steps.size() < 64 && *remaining > 0);
        mAddTap->setEnabled(mAddWait->isEnabled());
        const bool tap = current["type"] == "tap";
        mPick->setEnabled(tap);
        mUp->setEnabled(mStep > 0);
        mDown->setEnabled(mStep + 1 < steps.size());
        mRemoveStep->setEnabled(!tap || taps > 1);
    }
    const bool timed = type == "tap" || type == "swipe" || type == "swipeToCursor" || sequence;
    mParameterLabel->setVisible(joystick || timed);
    mParameter->setVisible(joystick || timed);
    if (joystick) {
        mParameterLabel->setText(type == "aim" ? ui("Skill &radius", "技能半径") : ui("Joystick &radius", "摇杆半径"));
        mParameter->setRange(1, 50);
        mParameter->setSuffix(QStringLiteral(" %"));
        mParameter->setValue(qRound(action.value("radius").toDouble() * 100));
    } else if (timed) {
        mParameterLabel->setText(ui("&Duration", "时长"));
        mParameter->setRange(1, maxDuration);
        mParameter->setSuffix(QStringLiteral(" ms"));
        mParameter->setValue(duration);
    }
}

void KeymapEditor::refreshCanvas() {
    if (!mCanvas) {
        return;
    }
    const bool editing = isVisible();
    const auto& document = editing ? mDraft : mWindow->keymapDocument();
    const auto profile = selectedProfile(document);
    const bool show = (editing || mWindow->keymapHintsVisible()) &&
                      viewportMatches(mWindow, profile);
    const QRect content = mWindow->keymapContentRect();
    // Even a proportional resize changes the coordinate system of the press.
    if (!editing || !show || mBusy || mCanvas->size() != content.size()) mDrag.reset();
    if (mMacro) {
        if (mCanvas->size() != content.size()) mMacro->pointer({}, {}, PointEvent::Cancel);
        mCanvas->display(content, {}, {}, editing, 1, 0);
        mMacro->alignCanvas(mCanvas->geometry(), show && editing && mCanvas->isVisible());
        return;
    }
    auto items = mDrag ? mDrag->preview : profile.value("bindings").toArray();
    // Only the display copy gets an anchor, never the stored reference.
    if (show && document.value("schemaVersion") == 2) {
        QHash<QString, QJsonValue> anchors;
        for (const auto value : document.value("macros").toArray()) {
            const auto macro = value.toObject();
            anchors.insert(macro.value("id").toString(), modavd::keymap::macroAnchor(macro));
        }
        for (qsizetype i = 0; i < items.size(); ++i) {
            auto binding = items.at(i).toObject();
            auto action = binding.value("action").toObject();
            if (action.value("type") != "macroRef") continue;
            auto point = anchors.value(action.value("macroId").toString()).toArray();
            if (point.size() != 2) continue;
            if (mDrag && mDrag->binding == i) {
                point = pointJson(QPointF(point[0].toDouble(), point[1].toDouble()) +
                                  mDrag->macroOffset);
            }
            action.insert("point", point);
            binding.insert("action", action);
            items.replace(i, binding);
        }
    }
    mCanvas->display(content, show ? items : QJsonArray(),
                     editing ? mSelection : QString(), editing,
                     std::clamp(document.value("hintOpacity").toDouble(0.75), 0.0, 1.0), mStep);
}

void KeymapEditor::applyDraft(QJsonObject document) {
    mDraft = std::move(document);
    if (!mDraft.isEmpty()) {
        mDraft.insert("revision", mSaved.value("revision"));
        if (!modavd::keymap::isStandaloneSnapshot()) {
            mDraft.insert("enabled", mSaved.value("enabled"));
        } else if (mDraft.value("profiles").toArray().isEmpty()) {
            mDraft.insert("enabled", false);
        }
    }
    mPlacing.clear();
    mDrag.reset();
    refresh();
}

void KeymapEditor::edit(QJsonObject after) {
    if (after != mDraft) {
        mNotice->clear();
        mUndo.push(new DraftEdit(mDraft, std::move(after), [this](QJsonObject value) {
            applyDraft(std::move(value));
        }));
    }
}

void KeymapEditor::editProfile(QJsonObject profile) {
    auto document = mDraft;
    replaceProfile(&document, profile);
    edit(document);
}

void KeymapEditor::chooseProfile(int index) {
    const QString id = mProfiles->itemData(index).toString();
    if (id.isEmpty() || mDraft.value("activeProfileId") == id) {
        return;
    }
    refresh();
    proceed([this, id] {
        if (mProfiles->findData(id) >= 0) {
            auto document = mDraft;
            document.insert("activeProfileId", id);
            mSelection.clear();
            edit(document);
        }
    });
}

QString KeymapEditor::requestProfileName(const QString& initial, const QString& currentId) {
    QStringList names;
    for (const auto entry : mDraft.value("profiles").toArray()) {
        const auto profile = entry.toObject();
        if (profile.value("id").toString() != currentId) {
            names.append(profile.value("name").toString());
        }
    }
    QString proposed = initial;
    for (int n = 2; names.contains(proposed, Qt::CaseInsensitive); ++n) {
        proposed = QStringLiteral("%1 %2").arg(initial).arg(n);
    }
    QInputDialog prompt(this);
    prompt.setWindowTitle(windowTitle());
    prompt.setLabelText(ui("Profile name", "方案名称"));
    prompt.setTextValue(proposed);
    nameButtons(prompt);
    modavd::keymap::dress(&prompt);
    while (prompt.exec() == QDialog::Accepted) {
        const QString name = prompt.textValue();
        if (name.isEmpty() || name.toUcs4().size() > 128) {
            prompt.setLabelText(ui("Enter a profile name of 1 to 128 characters.",
                                   "请输入 1 到 128 个字符的方案名称。"));
        } else if (name != name.trimmed() ||
                   std::any_of(name.cbegin(), name.cend(), [](QChar c) {
                       return c.category() == QChar::Other_Control;
                   })) {
            prompt.setLabelText(ui("Remove leading or trailing whitespace and control characters.",
                                   "请移除名称首尾的空白和名称中的控制字符。"));
        } else if (names.contains(name, Qt::CaseInsensitive)) {
            prompt.setLabelText(ui("This profile name is already in use. Choose another.",
                                   "已有同名方案，请换一个名称。"));
        } else {
            return name;
        }
    }
    return {};
}

void KeymapEditor::addProfile(bool duplicate) {
    auto profile = duplicate ? selectedProfile(mDraft) : QJsonObject();
    if (!duplicate && mWindow->keymapGuestSize().isEmpty()) {
        mNotice->setText(
            ui("Wait for the Android display to appear.", "请等待 Android 画面出现。"));
        return;
    }
    const QString base =
        duplicate ? ui("%1 copy", "%1 副本").arg(profile.value("name").toString())
                  : ui("New profile", "新方案");
    const QString name = requestProfileName(base);
    if (name.isEmpty()) {
        return;
    }
    if (!duplicate) {
        profile.insert("viewport", viewportFor(mWindow));
        profile.insert("bindings", QJsonArray{});
    }
    const QString id = freshId();
    profile.insert("id", id);
    profile.insert("name", name);
    auto document = mDraft;
    auto profiles = document.value("profiles").toArray();
    profiles.append(profile);
    document.insert("profiles", profiles);
    document.insert("activeProfileId", id);
    mSelection.clear();
    edit(document);
}

void KeymapEditor::renameProfile() {
    auto profile = selectedProfile(mDraft);
    const QString name = requestProfileName(profile.value("name").toString(),
                                            profile.value("id").toString());
    if (!name.isEmpty()) {
        profile.insert("name", name);
        editProfile(profile);
    }
}

void KeymapEditor::deleteProfile() {
    const auto id = mDraft.value("activeProfileId");
    auto document = mDraft;
    QJsonArray profiles;
    for (const auto& entry : document.value("profiles").toArray()) {
        if (entry.toObject().value("id") != id) {
            profiles.append(entry);
        }
    }
    document.insert("profiles", profiles);
    document.insert("activeProfileId",
                    profiles.isEmpty()
                        ? QString()
                        : profiles.first().toObject().value("id").toString());
    mSelection.clear();
    edit(document);
}

bool KeymapEditor::editMacroPositions(QJsonObject viewport, qsizetype dragged, QPointF offset) {
    auto doc = mDraft;
    auto profile = selectedProfile(doc);
    using modavd::keymap::MacroEdit;
    switch (modavd::keymap::editMacros(doc, profile, viewport, dragged, offset)) {
        case MacroEdit::Missing:
            mNotice->setText(ui("Referenced macro not found. Reload the profile.",
                                "找不到方案引用的宏，请重新加载方案。"));
            return false;
        case MacroEdit::Full:
            mNotice->setText(ui("Make room in the library for a copy of the shared macro.",
                                "需要复制共用的宏，请先在宏库中腾出空间。"));
            return false;
        case MacroEdit::Ok:
            replaceProfile(&doc, profile);
            edit(doc);
            return true;
    }
    return false;
}

void KeymapEditor::adaptProfile() {
    if (!mWindow->keymapGuestSize().isEmpty() && editMacroPositions(viewportFor(mWindow))) {
        mNotice->setText(ui("Check the control positions before saving.",
                            "保存前请检查各控件的位置。"));
    }
}

void KeymapEditor::openMacro(bool create) {
    if (mMacro || mBusy || !modavd::keymap::canEditMacro()) return;
    auto document = mDraft;
    auto profile = selectedProfile(document);
    if (profile.isEmpty() || !viewportMatches(mWindow, profile)) {
        mNotice->setText(ui("Adapt this profile to the current Android view first.",
                            "请先把此方案适配到当前 Android 画面。"));
        return;
    }
    auto library = document.value("macros").toArray();
    auto items = bindings();
    auto index = create ? items.size() : bindingIndex();
    const auto viewport = profile.value("viewport").toObject();
    QJsonObject macro;
    bool shared = false;
    if (create) {
        if (items.size() >= 256 || library.size() >= 128) {
            mNotice->setText(ui("No room for a new macro or binding.", "宏库或方案的按键数量已达上限。"));
            return;
        }
        auto name = ui("New macro", "新建宏");
        for (const auto entry : library) {
            if (!name.compare(entry.toObject()["name"].toString(), Qt::CaseInsensitive)) {
                name = modavd::keymap::macroCopyName(name, library);
                break;
            }
        }
        macro = {{"id", freshId()}, {"name", name}, {"viewport", viewport},
                 {"mode", "once"}, {"reentry", "ignore"}, {"onPress", QJsonArray{}}};
        document.insert("schemaVersion", 2);
        library.append(macro);
        document.insert("macros", library);
        QJsonObject action{{"type", "macroRef"}, {"macroId", macro.value("id")}};
        items.append(QJsonObject{{"id", freshId()}, {"action", action}});
    } else {
        if (index < 0) return;
        const auto original = referencedMacro(items.at(index).toObject()["action"].toObject());
        if (original.isEmpty() || !modavd::keymap::canEditMacro(original.contains("onRelease"))) {
            mNotice->setText(ui("This window cannot edit the referenced macro.", "当前窗口无法编辑此宏。"));
            return;
        }
        if (modavd::keymap::editMacros(document, profile, viewport, index) !=
            modavd::keymap::MacroEdit::Ok) {
            mNotice->setText(ui("Make room in the library for a copy of the shared macro.",
                                "请先为共享宏的副本腾出宏库空间。"));
            return;
        }
        items = profile.value("bindings").toArray();
        const auto id = items.at(index).toObject().value("action").toObject().value("macroId");
        for (const auto entry : document.value("macros").toArray())
            if (entry.toObject()["id"] == id) macro = entry.toObject();
        if (macro.isEmpty()) return;
        shared = original["id"] != macro["id"];
    }
    mPlacing.clear();
    mDrag.reset();
    mNotice->clear();
    auto binding = items.at(index).toObject();
    auto trigger = binding.value("trigger").toObject();
    auto* panel = new modavd::keymap::MacroPanel(this, macro, modavd::keymap::canEditMacro(true),
            trigger.isEmpty() ? ui("Record binding", "录入按键") : triggerLabel(trigger), shared,
            modavd::keymap::canEditMacroControls());
    mMacro = panel;
    mCanvas->macro = panel;
    panel->repaintCanvas = [this] {
        if (mCanvas) mCanvas->update();
    };
    panel->cancel = [this] { closeMacro(); };
    panel->record = [this, panel, index] {
        const auto next = captureModavdKeymapTrigger(this, {}, panel->holdLoop());
        if (next.isEmpty() || mMacro != panel) return;
        if (next["type"] != "button" && !modavd::keymap::canEditMacroControls())
            return panel->warn(ui("Choose a regular button.", "请选择普通按键。"));
        auto existing = bindings();
        for (qsizetype i = 0; i < existing.size(); ++i) {
            if (i != index && conflicts(next, existing.at(i).toObject()["trigger"].toObject()))
                return panel->warn(ui("This binding is in use.", "按键已被占用。"));
        }
        panel->setTrigger(next, triggerLabel(next));
        panel->warn({});
    };
    panel->apply = [this, panel, document, profile, items, index, binding, macro, shared]
                   (QJsonObject result) mutable {
        auto recorded = panel->recordedTrigger();
        auto candidate = recorded.isEmpty() ? binding["trigger"].toObject() : recorded;
        if (modavdWheelKey(candidate.value("code").toString()) &&
            (result["mode"] == "pressRelease" || result["mode"] == "holdLoop"))
            return panel->warn(ui("Choose a key you can hold.", "请换成能按住的按键。"));
        if (candidate.value("type") == "modifier") {
            if (result["mode"] == "pressRelease")
                return panel->warn(ui("Use a regular button for a two-phase macro.", "两段宏请用普通按键。"));
            candidate["mode"] = result["mode"] == "holdLoop" ? "immediateHold" : "isolatedTap";
            for (qsizetype i = 0; i < items.size(); ++i)
                if (i != index && conflicts(candidate, items.at(i).toObject()["trigger"].toObject()))
                    return panel->warn(ui("This modifier conflicts with another binding.", "此修饰键与其他绑定冲突。"));
            recorded = candidate;
        }
        if (shared && macro == result) {
            // Changing just the key must not fork an otherwise untouched shared definition.
            auto existing = bindings();
            auto item = existing.at(index).toObject();
            if (!recorded.isEmpty()) item.insert("trigger", recorded);
            existing.replace(index, item);
            closeMacro();
            updateBinding(existing);
            return;
        }
        auto macros = document.value("macros").toArray();
        for (qsizetype i = 0; i < macros.size(); ++i) {
            const auto other = macros.at(i).toObject();
            if (other["id"] == result["id"]) macros.replace(i, result);
            else if (!other["name"].toString().compare(result["name"].toString(), Qt::CaseInsensitive))
                return panel->warn(ui("Choose a unique macro name.", "请使用不同的宏名称。"));
        }
        if (!recorded.isEmpty()) binding.insert("trigger", recorded);
        if (binding.value("trigger").toObject().isEmpty())
            return panel->warn(ui("Record a binding first.", "请先录入按键。"));
        items.replace(index, binding);
        profile.insert("bindings", items);
        replaceProfile(&document, profile);
        document.insert("macros", macros);
        mSelection = binding.value("id").toString();
        closeMacro();
        edit(document);
    };
    mMain->hide();
    layout()->addWidget(panel);
    setWindowTitle(ui("Macro editor", "宏编辑器"));
    panel->show();
    adjustSize();
    positionBesideWindow();
    refreshCanvas();
}

void KeymapEditor::closeMacro() {
    auto* old = mMacro.data();
    mMacro = nullptr;
    mCanvas->macro = nullptr;
    mCanvas->unsetCursor();
    old->alignCanvas({}, false);
    old->hide();
    layout()->removeWidget(old);
    old->deleteLater();
    mMain->show();
    setWindowTitle(modavdKeymapEditorTitle());
    adjustSize();
    positionBesideWindow();
    refreshCanvas();
}

void KeymapEditor::addControl(QString type) {
    const auto profile = selectedProfile(mDraft);
    if (!viewportMatches(mWindow, profile)) {
        mNotice->setText(ui("Adapt this profile to the current Android view first.",
                            "请先把此方案适配到当前 Android 画面。"));
        return;
    }
    mPlacing = std::move(type);
    if (mPlacing == "aim") {
        mNotice->setText(ui("Place the skill center. Hold to aim with the mouse, release to cast.",
                            "点击放置技能中心。按住按键移动鼠标瞄准，松开施放。"));
    } else if (mPlacing == "swipeToCursor") {
        mNotice->setText(ui("Click to set the start. The swipe ends where the cursor is when you press the key.",
                            "点击 Android 画面设置起点。按键时的鼠标位置就是终点。"));
    } else {
        mNotice->setText(ui("Click the Android view to place the control.",
                            "点击 Android 画面放置控件。"));
    }
}

void KeymapEditor::addBinding(QJsonObject action, QJsonObject trigger) {
    QJsonArray updated = bindings();
    mStep = 0;
    mSelection = freshId();
    updated.append(
        QJsonObject{{"id", mSelection}, {"action", action}, {"trigger", trigger}});
    updateBinding(updated);
}

void KeymapEditor::movePoint(QPointF at, PointEvent event) {
    if (mMacro) {
        mMacro->pointer(at, mCanvas->rect(), event);
        return;
    }
    if (event == PointEvent::Cancel || mBusy || !viewportMatches(mWindow, selectedProfile(mDraft))) {
        if (mDrag) {
            mDrag.reset();
            refreshCanvas();
        }
        return;
    }
    const bool released = event == PointEvent::Release;
    const QRect content = mCanvas->rect();
    const QPointF point = normalizedPoint(content, at);
    if (!mPlacing.isEmpty()) {
        if (!released) {
            return;
        }
        if (mPlacing == "stepTap" || mPlacing == "stepPoint") {
            const auto index = bindingIndex();
            if (index < 0) return;
            const auto action = bindings().at(index).toObject().value("action").toObject();
            const auto remaining = modavdKeymapSequenceRemainingMs(action);
            if (!remaining) return;
            auto steps = action.value("steps").toArray();
            const bool insert = mPlacing == "stepTap";
            mPlacing.clear();
            mNotice->clear();
            if (mStep < 0 || mStep >= steps.size()) return;
            if (insert) {
                const int duration = std::min(50, *remaining);
                if (steps.size() >= 64 || duration <= 0) return;
                steps.insert(mStep + 1, sequenceTap(point, duration));
            } else {
                auto step = steps.at(mStep).toObject();
                if (step["type"] != "tap") return;
                step["point"] = pointJson(point);
                steps.replace(mStep, step);
            }
            updateSteps(steps, mStep + (insert ? 1 : 0));
            return;
        }
        QJsonObject action{{"type", mPlacing}};
        QJsonObject trigger;
        if (mPlacing == "sequence") {
            action.insert("steps", QJsonArray{sequenceTap(point, 50)});
        } else if (mPlacing == "joystick" || mPlacing == "aim") {
            constexpr qreal radius = 0.12;
            action.insert("center", pointJson(joystickPoint(point, radius,
                                                            mWindow->keymapGuestSize())));
            action.insert("radius", radius);
            if (mPlacing == "joystick") {
                trigger.insert("type", "directional");
                for (const auto& direction : kDirections)
                    trigger.insert(direction.field, direction.defaultCode);
            }
        } else if (mPlacing == "swipe" || mPlacing == "swipeToCursor") {
            action.insert("from", pointJson(point));
            if (mPlacing == "swipe") {
                action.insert(
                    "to", pointJson({point.x() + (point.x() > 0.7 ? -0.2 : 0.2), point.y()}));
            } else if (!modavd::keymap::canEditSwipeToCursor()) {
                mPlacing.clear();
                mNotice->setText(ui("Swipe to cursor is unavailable.", "暂时无法使用“滑动到鼠标位置”。"));
                return;
            }
            action.insert("durationMs", 250);
        } else {
            action.insert("point", pointJson(point));
            if (mPlacing == "tap") {
                action.insert("durationMs", 50);
            }
        }
        addBinding(action, trigger);
        return;
    }

    QJsonArray items = bindings();
    if (event == PointEvent::Press) {
        qreal distance = 25;
        for (qsizetype i = 0; i < items.size(); ++i) {
            const auto binding = items.at(i).toObject();
            const auto action = binding.value("action").toObject();
            const auto consider = [&](QJsonValue value, const char* field, int step = -1) {
                if (!value.isArray()) return;
                const qreal candidate = QLineF(pixelPoint(content, value), at).length();
                // Overlapping references can share an anchor. Prefer the
                // selected key, and ordinary controls over sequence steps.
                if (candidate < distance ||
                    (candidate == distance && mDrag && step < 0 &&
                     (mDrag->step >= 0 || binding.value("id") == mSelection))) {
                    distance = candidate;
                    mDrag = Drag{items, i, field, step, at};
                }
            };
            if (action.value("type") == "macroRef") {
                consider(modavd::keymap::macroAnchor(referencedMacro(action)), "point");
            } else if (action.value("type") == "sequence") {
                // Selected sequences use numbered steps and explicit point picking.
                if (binding.value("id") == mSelection || !modavdKeymapSequenceRemainingMs(action))
                    continue;
                const auto steps = action.value("steps").toArray();
                for (int j = 0; j < steps.size(); ++j) {
                    const auto step = steps.at(j).toObject();
                    if (step.value("type") != "tap") continue;
                    consider(step.value("point"), "point", j);
                    break;
                }
            } else {
                for (const char* field : kHandleFields) consider(action.value(field), field);
            }
        }
        if (!mDrag) return;
        mSelection = items.at(mDrag->binding).toObject().value("id").toString();
        if (mDrag->step >= 0) mStep = mDrag->step;
        refresh();
        return;
    }
    if (!mDrag) return;
    auto binding = items.at(mDrag->binding).toObject();
    auto action = binding.value("action").toObject();
    if (mDrag->step >= 0 || action.value("type") == "macroRef") {
        // Only use the distance threshold to start a drag, even if the pointer returns.
        if (!mDrag->started &&
            (at - mDrag->start).manhattanLength() >= QApplication::startDragDistance()) {
            mDrag->started = true;
        }
        if (action.value("type") == "macroRef") {
            if (mDrag->started) {
                mDrag->macroOffset = modavd::keymap::boundedMacroOffset(
                        referencedMacro(action), point - normalizedPoint(content, mDrag->start));
            }
            if (released) {
                const auto drag = *mDrag;
                mDrag.reset();
                if (!drag.macroOffset.isNull())
                    editMacroPositions(selectedProfile(mDraft).value("viewport").toObject(),
                                       drag.binding, drag.macroOffset);
            }
            refreshCanvas();
            return;
        }
        if (mDrag->started) {
            auto steps = action.value("steps").toArray();
            auto step = steps.at(mDrag->step).toObject();
            step.insert("point", pointJson(point));
            steps.replace(mDrag->step, step);
            action.insert("steps", steps);
        }
    } else {
        const QPointF adjusted = radialAction(action)
                                     ? joystickPoint(point, action.value("radius").toDouble(),
                                                     mWindow->keymapGuestSize())
                                     : point;
        action.insert(mDrag->field, pointJson(adjusted));
    }
    binding.insert("action", action);
    items.replace(mDrag->binding, binding);
    if (released) {
        mDrag.reset();
        updateBinding(items);
    } else {
        mDrag->preview = items;
    }
    refreshCanvas();
}

void KeymapEditor::recordBinding() {
    auto items = bindings();
    const auto index = bindingIndex();
    if (index < 0) {
        return;
    }
    auto binding = items.at(index).toObject();
    const auto action = binding.value("action").toObject();
    auto trigger = binding.value("trigger").toObject();
    if (joystickAction(action)) {
        QStringList names;
        for (const auto& direction : kDirections) {
            names << ui(direction.name, direction.chinese);
        }
        QInputDialog prompt(this);
        prompt.setWindowTitle(windowTitle());
        prompt.setLabelText(ui("Joystick direction", "摇杆方向"));
        prompt.setComboBoxItems(names);
        prompt.setComboBoxEditable(false);
        nameButtons(prompt);
        modavd::keymap::dress(&prompt);
        if (prompt.exec() != QDialog::Accepted) {
            return;
        }
        const QString name = prompt.textValue();
        const Direction& direction = kDirections[names.indexOf(name)];
        const auto recorded = captureModavdKeymapTrigger(this, name, false);
        if (recorded.isEmpty()) {
            return;
        }
        const auto code = recorded.value("code");
        for (const auto& other : kDirections) {
            if (&other != &direction && trigger.value(other.field) == code) {
                mNotice->setText(ui("Two joystick directions cannot share a key.",
                                    "两个摇杆方向不能使用同一个按键。"));
                return;
            }
        }
        trigger.insert(direction.field, code);
    } else {
        const bool isMacro = action.value("type") == "macroRef";
        const auto mode = isMacro ? referencedMacro(action).value("mode").toString() : QString();
        trigger = captureModavdKeymapTrigger(this, {}, action.value("type") == "hold" ||
                                               action.value("type") == "aim" || mode == "holdLoop");
        if (mode == "pressRelease" && modavdWheelKey(trigger.value("code").toString())) {
            mNotice->setText(ui("Choose a key you can hold.", "请换成能按住的按键。"));
            return;
        }
        if (action.value("type") == "guestKey" && !trigger.isEmpty() && !modavdKeymapGuestKeyTrigger(trigger)) {
            mNotice->setText(ui("Choose a letter, digit, or Space without modifiers.",
                                "请选择单独的字母键、数字键或空格键。"));
            return;
        }
        if ((action.value("type") == "sequence" ||
             (isMacro && (!modavd::keymap::canEditMacroControls() || mode == "pressRelease")) ||
             action.value("type") == "aim" || action.value("type") == "swipeToCursor") && trigger.value("type") == "modifier") {
            mNotice->setText(ui("Choose a regular button for this action.", "请为此动作选择普通按键。"));
            return;
        }
        if (trigger.isEmpty()) {
            return;
        }
    }

    QStringList duplicateLabels;
    QJsonArray updated;
    for (qsizetype i = 0; i < items.size(); ++i) {
        auto item = items.at(i).toObject();
        const auto current = item.value("trigger").toObject();
        if (i == index) {
            item.insert("trigger", trigger);
        } else if (conflicts(trigger, current)) {
            duplicateLabels << actionLabel(item.value("action").toObject()) +
                                   QStringLiteral(" · ") + triggerLabel(current);
            continue;
        }
        updated.append(item);
    }
    if (!duplicateLabels.isEmpty()) {
        QMessageBox box(QMessageBox::NoIcon, ui("Binding conflict", "绑定冲突"),
                        ui("Remove these conflicting controls to use the new binding?\n%1",
                           "要移除以下冲突控件并使用新绑定吗？\n%1")
                            .arg(duplicateLabels.join(QLatin1Char('\n'))),
                        QMessageBox::NoButton, this);
        auto* replace = box.addButton(ui("Remove them", "移除并使用"), QMessageBox::AcceptRole);
        box.setDefaultButton(box.addButton(ui("Cancel", "取消"), QMessageBox::RejectRole));
        modavd::keymap::dress(&box);
        box.exec();
        if (box.clickedButton() != replace) {
            return;
        }
    }
    updateBinding(updated);
}

void KeymapEditor::deleteBinding() {
    const auto index = bindingIndex();
    if (index >= 0) {
        auto items = bindings();
        items.removeAt(index);
        mSelection.clear();
        updateBinding(items);
    }
}

void KeymapEditor::changeStep(StepChange change) {
    const auto index = bindingIndex();
    if (index < 0) return;
    const auto action = bindings().at(index).toObject().value("action").toObject();
    const auto remaining = modavdKeymapSequenceRemainingMs(action);
    if (!remaining) return;
    auto steps = action.value("steps").toArray();
    if (mStep < 0 || mStep >= steps.size()) return;
    switch (change) {
    case StepChange::AddTap:
    case StepChange::Pick:
        addControl(change == StepChange::AddTap ? "stepTap" : "stepPoint");
        return;
    case StepChange::AddWait: {
        const int duration = std::min(50, *remaining);
        if (duration <= 0 || steps.size() >= 64) return;
        steps.insert(mStep + 1, QJsonObject{{"type", "wait"}, {"durationMs", duration}});
        updateSteps(steps, mStep + 1);
        return;
    }
    case StepChange::Up:
    case StepChange::Down: {
        const int dest = mStep + (change == StepChange::Up ? -1 : 1);
        if (dest < 0 || dest >= steps.size()) return;
        const auto step = steps.takeAt(mStep);
        steps.insert(dest, step);
        updateSteps(steps, dest);
        return;
    }
    case StepChange::Remove:
        steps.removeAt(mStep);
        updateSteps(steps, std::min(mStep, int(steps.size()) - 1));
        return;
    }
}

void KeymapEditor::updateSteps(QJsonArray steps, int selected) {
    auto items = bindings();
    const auto index = bindingIndex();
    if (index < 0) return;
    auto binding = items.at(index).toObject();
    auto action = binding["action"].toObject();
    mStep = selected;
    if (action.value("steps") == QJsonValue(steps)) {
        refreshBinding();
        refreshCanvas();
        return;
    }
    action["steps"] = steps;
    binding["action"] = action;
    items.replace(index, binding);
    updateBinding(items);
}

void KeymapEditor::changeParameter(int value) {
    const auto index = bindingIndex();
    if (index < 0) {
        return;
    }
    auto items = bindings();
    auto binding = items.at(index).toObject();
    auto action = binding.value("action").toObject();
    if (action["type"] == "sequence") {
        if (!modavdKeymapSequenceRemainingMs(action)) return;
        auto steps = action["steps"].toArray();
        if (mStep < 0 || mStep >= steps.size()) return;
        auto step = steps.at(mStep).toObject();
        step["durationMs"] = value;
        steps.replace(mStep, step);
        updateSteps(steps, mStep);
        return;
    }
    if (radialAction(action)) {
        const qreal radius = value / 100.0;
        const auto viewport = selectedProfile(mDraft).value("viewport").toObject();
        const QSize size(viewport.value("width").toInt(),
                         viewport.value("height").toInt());
        const auto center = action.value("center").toArray();
        action.insert("radius", radius);
        if (!size.isEmpty() && center.size() == 2) {
            const QPointF point(center.at(0).toDouble(), center.at(1).toDouble());
            action.insert("center", pointJson(joystickPoint(point, radius, size)));
        }
    } else {
        action.insert("durationMs", value);
    }
    binding.insert("action", action);
    items.replace(index, binding);
    updateBinding(items);
}

void KeymapEditor::updateBinding(QJsonArray updated) {
    auto profile = selectedProfile(mDraft);
    profile.insert("bindings", updated);
    editProfile(profile);
}

void KeymapEditor::proceed(const std::function<void()>& next) {
    if (mBusy) {
        return;
    }
    if (mDraft == mSaved) {
        next();
        return;
    }
    QMessageBox box(QMessageBox::Question, windowTitle(),
                    ui("This draft has unsaved changes.", "草稿中有未保存的修改。"),
                    QMessageBox::NoButton, this);
    auto* saveButton =
        box.addButton(modavd::keymap::isStandaloneSnapshot()
                          ? ui("Save a copy and continue", "另存副本并继续")
                          : ui("Save and continue", "保存并继续"), QMessageBox::AcceptRole);
    auto* discard =
        box.addButton(ui("Discard changes", "放弃修改"), QMessageBox::DestructiveRole);
    auto* cancel = box.addButton(ui("Keep editing", "继续编辑"), QMessageBox::RejectRole);
    box.setDefaultButton(cancel);
    box.setIcon(QMessageBox::NoIcon);
    modavd::keymap::dress(&box);
    box.exec();
    if (box.clickedButton() == saveButton) {
        if (modavd::keymap::isStandaloneSnapshot()) {
            saveCopy(next);
        } else {
            save(mSaved.value("enabled").toBool(), [next](bool) { next(); });
        }
    } else if (box.clickedButton() == discard) {
        mUndo.clear();
        applyDraft(mSaved);
        next();
    }
}

void KeymapEditor::save(bool enable, const std::function<void(bool)>& next) {
    if (mBusy || mDraft.isEmpty()) {
        return;
    }
    const auto profile = selectedProfile(mDraft);
    const auto controls = profile.value("bindings").toArray();
    for (qsizetype i = 0; i < controls.size(); ++i) {
        const auto control = controls.at(i).toObject();
        if (control.value("trigger").toObject().isEmpty()) {
            mSelection = control.value("id").toString();
            refresh();
            mNotice->setText(ui("Record a binding for %1.", "请为“%1”录入按键。")
                                 .arg(actionLabel(control.value("action").toObject())));
            return;
        }
        for (qsizetype j = 0; j < i; ++j) {
            const auto other = controls.at(j).toObject();
            const auto trigger = control.value("trigger").toObject();
            if (!conflicts(trigger, other.value("trigger").toObject())) {
                continue;
            }
            mSelection = control.value("id").toString();
            refresh();
            mNotice->setText(ui("The %1 control has a conflicting binding (%2).",
                                "“%1”控件的按键绑定与其他控件冲突（%2）。")
                                 .arg(actionLabel(control.value("action").toObject()),
                                      triggerLabel(trigger)));
            return;
        }
    }
    auto document = mDraft;
    const bool upgrade = mSaved.value("schemaVersion") == 1 && document.value("schemaVersion") == 2;
    if (upgrade) {
        QMessageBox confirm(QMessageBox::Question, windowTitle(),
                ui("The first macro needs format v2. Manager will back up v1. Older versions cannot read v2.",
                   "首次保存宏需要升级到 v2。管理器会备份原方案，旧版无法读取升级后的文件。"),
                QMessageBox::NoButton, this);
        auto* yes = confirm.addButton(ui("Upgrade and save", "升级并保存"), QMessageBox::AcceptRole);
        confirm.setDefaultButton(confirm.addButton(ui("Cancel", "取消"), QMessageBox::RejectRole));
        modavd::keymap::dress(&confirm);
        confirm.exec();
        if (confirm.clickedButton() != yes) return;
    }
    const bool enablesMapping = enable && !profile.isEmpty();
    document.insert("enabled", enablesMapping);
    mBusy = true;
    mNotice->setText(ui("Saving…", "正在保存…"));
    refresh();
    modavd::keymap::saveDocument(
        this, document, [this, next, enablesMapping](QJsonObject saved, QString error) {
            mBusy = false;
            if (!error.isEmpty()) {
                refresh();
                mCopy->show();
                mNotice->setText(error);
                return;
            }
            const bool reloaded =
                mWindow->reloadKeymap(saved) &&
                mWindow->keymapDocument().value("revision") == saved.value("revision");
            if (enablesMapping && reloaded) {
                mWindow->setKeymapPaused(false);
            }
            const bool applied =
                reloaded &&
                (!enablesMapping || viewportMatches(mWindow, selectedProfile(saved)));
            mCopy->hide();
            mSaved = std::move(saved);
            mUndo.clear();
            applyDraft(mSaved);
            mNotice->setText(applied ? ui("Saved.", "已保存。")
                                     : ui("Saved. The mapping has not been applied.",
                                          "已保存，映射尚未生效。"));
            if (next) {
                next(applied);
            }
        }, upgrade);
}

void KeymapEditor::saveCopy(const std::function<void()>& next) {
    if (mBusy || mDraft.isEmpty()) {
        return;
    }
    const bool standalone = modavd::keymap::isStandaloneSnapshot();
    QFileDialog picker(this, standalone ? ui("Save a keymap snapshot", "另存按键映射快照")
                                        : ui("Export draft profiles", "导出草稿方案"));
    picker.setAcceptMode(QFileDialog::AcceptSave);
    picker.setNameFilter(standalone
        ? ui("Keymap snapshots (*.snapshot.json)", "按键映射快照 (*.snapshot.json)")
        : ui("ModAVD keymaps (*.modavd-keymap.json)", "ModAVD 按键方案 (*.modavd-keymap.json)"));
    picker.setDefaultSuffix(standalone ? "snapshot.json" : "modavd-keymap.json");
    picker.setOption(QFileDialog::DontConfirmOverwrite);
    if (!picker.exec()) {
        return;
    }
    const QString path = picker.selectedFiles().first();
    mBusy = true;
    refresh();
    modavd::keymap::saveDraftCopy(this, path, mDraft, [this, next, path](QString error) {
        mBusy = false;
        if (error.isEmpty() && modavd::keymap::isStandaloneSnapshot()) {
            mSaved = mDraft;
        }
        refresh();
        mNotice->setText(error.isEmpty() ? ui("Saved a copy to %1", "副本已保存到 %1").arg(path)
                                         : error);
        if (error.isEmpty() && next) {
            next();
        }
    });
}

void KeymapEditor::pause() {
    if (mWindow->keymapEmergencyStopped()) {
        mWindow->setKeymapEmergencyStopped(false);
        if (!mBusy && !mDraft.isEmpty())
            mNotice->setText(ui("Emergency stop cleared. Close the editor to resume.",
                                "已解除急停，关闭编辑器后可使用按键映射。"));
        return;
    }
    if (mBusy || mSaved.isEmpty() || mDraft.isEmpty()) {
        return;
    }
    if (modavd::keymap::isStandaloneSnapshot()) {
        mSnapshotPaused = !mSnapshotPaused;
        mWindow->setKeymapPaused(mSnapshotPaused);
        mPause->setText(mSnapshotPaused ? ui("Resume", "恢复") : ui("Pause", "暂停"));
        mNotice->setText(mSnapshotPaused ? ui("Paused for this session.", "本次会话已暂停。")
                                         : ui("Session pause cleared.", "已取消本次会话暂停。"));
        return;
    }
    mWindow->setKeymapPaused(true);
    if (!mSaved.value("enabled").toBool()) {
        const auto& runtime = mWindow->keymapDocument();
        if (runtime.value("revision") == mSaved.value("revision") &&
            runtime.value("enabled").isBool() && !runtime.value("enabled").toBool()) {
            mWindow->setKeymapPaused(false);
        }
        mNotice->setText(ui("Mapping paused.", "映射已暂停。"));
        return;
    }
    auto paused = mSaved;
    paused.insert("enabled", false);
    mBusy = true;
    refresh();
    mNotice->setText(ui("Saving paused state…", "正在保存暂停状态…"));
    modavd::keymap::saveDocument(this, paused, [this](QJsonObject saved, QString error) {
        mBusy = false;
        if (!error.isEmpty()) {
            refresh();
            if (mDraft != mSaved) {
                mCopy->show();
            }
            mNotice->setText(
                ui("Paused for this session. %1", "本次会话已暂停。%1").arg(error));
            return;
        }
        mSaved = std::move(saved);
        if (mWindow->reloadKeymap(mSaved) &&
            mWindow->keymapDocument().value("revision") == mSaved.value("revision")) {
            mWindow->setKeymapPaused(false);
        }
        applyDraft(mDraft);
        mNotice->setText(ui("Mapping paused.", "映射已暂停。"));
    });
}

}  // namespace

QString modavdKeymapEditorTitle() { return ui("Key mapping", "按键映射"); }

QString modavdKeymapStopTitle(bool stopped) {
    return stopped ? ui("Stopped. Resume in Key mapping.", "已急停，请在按键映射中解除")
                   : ui("Stop all mapped input for this session", "急停本次会话的全部按键映射");
}

void attachModavdKeymapEditor(QPushButton* button, EmulatorQtWindow* window) {
    if (!button || !modavd::keymap::hasEditorContext()) {
        return;
    }
    auto* editor = new KeymapEditor(window);
    QObject::connect(button, &QPushButton::clicked, editor, &KeymapEditor::openEditor);
    const auto updateDescription = [button, window] {
        button->setAccessibleDescription(window->keymapStatus());
        button->setToolTip(window->keymapEmergencyStopped() ? window->keymapStatus() : QString());
    };
    QObject::connect(window, &EmulatorQtWindow::keymapStatusChanged, button,
                     updateDescription);
    updateDescription();
}

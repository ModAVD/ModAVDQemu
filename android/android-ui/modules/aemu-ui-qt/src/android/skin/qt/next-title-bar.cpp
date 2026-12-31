// Copyright 2026 qiyinxi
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
#include "android/skin/qt/next-title-bar.h"

#include <QApplication>
#include <QCursor>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
#include <QShortcut>
#include <QTimer>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <utility>

#include "android/skin/qt/modavd-keymap-editor.h"
#include "android/skin/qt/next-volume.h"

namespace nb = android::next_title_bar;
using next_ui::sized;

namespace {

// A tab takes clicks from the resize band down to the picture and is drawn
// from a little lower on. What it holds is level with the buttons.
constexpr int kTabRow = 4;
constexpr int kTabTop = 6;
constexpr int kTabRadius = 9;
constexpr int kTabIcon = 18;
constexpr int kTabMiddle = nb::kHeight / 2 - kTabRow;
constexpr int kCross = 22;
constexpr int kCrossInset = 6;
constexpr int kSingleMin = 100;
constexpr int kPatch = 32;
constexpr int kStopPatch = 28;
constexpr int kStopMargin = 6;
// Leave room for a short instance name as well as the menu arrow.
constexpr int kSingleTabRoom = nb::kMargin + nb::kDragRoomBesideStop + 3 * kTabIcon;
// Three window buttons, menu and pause, then stop and finish.
constexpr int kRecordingFullWidth = kSingleTabRoom + 3 * 40 + 2 * 36 + 2 * 40;
// Android that was already running answers sooner than this.
constexpr int kSlowStartMs = 1500;
constexpr int kStartLimitMs = 120000;
constexpr char kTabsShortcut[] = "Ctrl+Alt+T";

void drawFocus(QPainter& painter, const QRectF& rect, const QColor& color) {
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(color, 1.5));
    painter.drawRoundedRect(rect, 7, 7);
}

}  // namespace

// A button as tall as the title bar. The window buttons light up as a whole,
// the others as a rounded patch.
class NextTitleBar::BarButton final : public next_ui::BusyButton {
public:
    enum Kind { Tool, Arrow, Stop, Finish, Window, Close };

    BarButton(NextTitleBar* bar, int kind, const char* icon, const QString& name)
        : BusyButton(bar), mBar(bar), mKind(kind) {
        setProperty(kIconProperty, QString::fromLatin1(icon));
        // No tool tip: the icons say it. Screen readers get the name.
        setAccessibleName(name);
    }

    // The panel under it is open.
    void setOpen(bool open) {
        mOpen = open;
        update();
    }

    // The stop button's, with its name or only the icon.
    int widthFor(bool named) const {
        return kStopMargin + (named ? 40 + nameWidth() : 34);
    }
    void setNamed(bool named) {
        mNamed = named;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const auto& colors = next_ui::look(mBar->mDark);
        const QString icon = property(kIconProperty).toString();
        const bool down = isDown() || mOpen;
        const bool lit = isEnabled() && (down || underMouse() ||
                                         property("leanHot").toBool());
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        if (!isEnabled()) {
            painter.setOpacity(0.4);
        }
        const auto centered = [this](qreal width, qreal height) {
            return QRectF((this->width() - width) / 2,
                          (this->height() - height) / 2, width, height);
        };
        if (mKind == Window || mKind == Close) {
            const bool red = mKind == Close && lit;
            if (lit) {
                painter.fillRect(next_ui::snapped(this, rect()),
                                 red ? QColor(down ? 0xa92518 : 0xc42b1c)
                                     : down ? colors.line : colors.hover);
            }
            next_ui::drawIcon(painter, icon, centered(12, 12),
                              red ? QColor(Qt::white) : colors.text, 2.3);
            return;
        }
        if (mKind == Stop || mKind == Finish) {
            const QRectF patch(0, (height() - kStopPatch) / 2.0,
                               width() - kStopMargin, kStopPatch);
            const auto ink = mKind == Finish ? colors.text : colors.accentText;
            painter.setBrush(mKind == Finish ? colors.hover : colors.accentTint);
            painter.drawRoundedRect(patch, 8, 8);
            if (lit) {
                painter.drawRoundedRect(patch, 8, 8);
            }
            if (property("macroLooping").toBool()) {
                painter.setBrush(colors.accentText);
                painter.drawEllipse(QPointF(patch.right() - 5, patch.top() + 5), 3, 3);
            }
            const qreal left = mNamed ? 7 : (patch.width() - 18) / 2;
            next_ui::drawIcon(painter, icon,
                              QRectF(left, (height() - 18) / 2.0, 18, 18),
                              ink, 1.6);
            if (mNamed) {
                painter.setFont(nameFont());
                painter.setPen(ink);
                next_ui::drawText(painter,
                                  QRectF(left + 22, 0, nameWidth() + 2, height()),
                                  Qt::AlignLeft | Qt::AlignVCenter, name());
            }
            if (hasFocus()) {
                drawFocus(painter, patch.adjusted(1, 1, -1, -1), colors.slider);
            }
            return;
        }
        const QRectF patch = centered(std::min(kPatch, width() - 2), kPatch);
        if (lit) {
            painter.setBrush(down ? colors.line : colors.hover);
            painter.drawRoundedRect(patch, 8, 8);
        }
        if (showsRing()) {
            painter.setOpacity(1);
            drawRing(painter, centered(20, 20), colors.accent);
        } else {
            const int size = mKind == Arrow ? 18 : 24;
            next_ui::drawIcon(painter, icon, centered(size, size),
                              lit ? colors.text : colors.quiet, 1.6);
        }
        if (hasFocus()) {
            drawFocus(painter, patch.adjusted(1, 1, -1, -1), colors.slider);
        }
    }

private:
    QString name() const {
        return mKind == Finish ? text() : leanText("Stop", "急停");
    }
    QFont nameFont() const { return sized(font(), 13, name(), true); }
    int nameWidth() const {
        return QFontMetrics(nameFont()).horizontalAdvance(name());
    }

    NextTitleBar* const mBar;
    const int mKind;
    bool mOpen = false;
    bool mNamed = true;
};

// A tab: an icon and a name, with a cross for an app, or the arrow of the one
// tab that lists the apps. Dragging it moves the window.
class NextTitleBar::Tab final : public next_ui::BusyButton {
public:
    explicit Tab(NextTitleBar* bar) : BusyButton(bar), mBar(bar) {
        setCheckable(true);
    }

    QString name;
    QIcon picture;
    // The instance's own: a larger name that keeps the number at its end.
    bool instance = false;
    bool selected = false;
    bool arrow = false;
    bool open = false;

    next_ui::Cross* cross() const { return mCross; }
    void addCross() {
        mCross = new next_ui::Cross(this, QString());
        mCross->setObjectName(QStringLiteral("leanAppTabClose"));
        mCross->setDark(mBar->mDark);
        mCross->hide();
    }

    // The width that shows the whole name.
    int wantedWidth() const { return nameLeft(true) + nameWidth() + nameRight(0); }

    // Whether the mouse is over it, as far as events tell. None comes when a
    // tab is moved: closing one brings the next under the mouse, whose cross
    // has to be there for the next click.
    bool hovered() const { return mHovered; }
    void moveTo(const QRect& place) {
        const QPoint at = QCursor::pos();
        if (geometry() != place) {
            setGeometry(place);
            mHovered = rect().contains(mapFromGlobal(at)) &&
                       QApplication::topLevelAt(at) == window();
        }
        arrange();
    }

    // After any change of the above.
    void arrange() {
        setChecked(selected);
        if (mCross) {
            mCross->setGeometry(width() - kCrossInset - kCross,
                                kTabMiddle - kCross / 2, kCross, kCross);
            mCross->setVisible(
                    isEnabled() &&
                    (hovered() || hasFocus() || mCross->hasFocus() ||
                     (selected && width() >= nb::kTabCross)));
        }
        // Only the one tab that has to share a portrait window's title bar
        // gives up its icon for the name.
        mPictured = !arrow || wantedWidth() <= width();
        const int room = std::max(0, nameRight(width()) - nameLeft(mPictured));
        const QFontMetrics metrics(nameFont());
        mShown = instance ? leanInstanceName(metrics, name, room)
                          : metrics.elidedText(name, Qt::ElideRight, room);
        // Names come from the guest: never as HTML.
        setToolTip(mShown == name ? QString()
                                  : QStringLiteral("<qt>%1</qt>")
                                            .arg(name.toHtmlEscaped()));
        update();
    }

protected:
    bool event(QEvent* event) override {
        const bool result = BusyButton::event(event);
        switch (event->type()) {
            case QEvent::Enter:
            case QEvent::Leave:
            case QEvent::Hide:
                mHovered = event->type() == QEvent::Enter;
                arrange();
                break;
            case QEvent::Resize:
            case QEvent::EnabledChange:
            case QEvent::FocusIn:
            case QEvent::FocusOut:
                arrange();
                break;
            default:
                break;
        }
        return result;
    }

    void mousePressEvent(QMouseEvent* event) override {
        mPressedAt = event->position().toPoint();
        mDragged = false;
        BusyButton::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (!mDragged && isDown() &&
            (event->position().toPoint() - mPressedAt).manhattanLength() >=
                    QApplication::startDragDistance()) {
            // Not a click any more: the system moves the window, as it does
            // on the empty part of the title bar.
            mDragged = true;
            setDown(false);
            if (QWindow* handle = window()->windowHandle()) {
                handle->startSystemMove();
            }
        }
        if (!mDragged) {
            BusyButton::mouseMoveEvent(event);
        }
    }

    void paintEvent(QPaintEvent*) override {
        const auto& colors = next_ui::look(mBar->mDark);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const bool lit = isEnabled() && (hovered() || isDown() || open);
        if (selected || lit) {
            const QRectF area = next_ui::snapped(
                    this, QRectF(rect()).adjusted(0, kTabTop - kTabRow, 0, 0));
            painter.fillPath(outline(area), selected ? colors.tab : colors.tabHover);
            if (selected) {
                // Whole pixels wide, inside the tab.
                const qreal ratio = devicePixelRatioF();
                const qreal line = std::max(1.0, std::floor(ratio)) / ratio;
                painter.strokePath(outline(area.adjusted(line / 2, line / 2,
                                                         -line / 2, 0)),
                                   QPen(colors.tabEdge, line));
            }
        }
        if (mPictured) {
            const QRect icon(iconLeft(), kTabMiddle - kTabIcon / 2, kTabIcon,
                             kTabIcon);
            if (showsRing()) {
                drawRing(painter, icon, colors.accent);
            } else if (!picture.isNull()) {
                picture.paint(&painter, icon);
            } else {
                next_ui::drawIcon(painter, QStringLiteral("app"), icon,
                                  colors.quiet);
            }
        }
        const int left = nameLeft(mPictured);
        painter.setFont(nameFont());
        painter.setPen(selected || instance ? colors.text : colors.quiet);
        next_ui::drawText(painter,
                          QRect(left, 0, nameRight(width()) - left + 2, 2 * kTabMiddle),
                          Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                          mShown);
        const QRectF arrowBox(width() - 4 - 14, kTabMiddle - 7, 14, 14);
        if (arrow && !mPictured && showsRing()) {
            drawRing(painter, arrowBox, colors.accent);
        } else if (arrow) {
            next_ui::drawIcon(painter,
                              open ? QStringLiteral("arrow_up")
                                   : QStringLiteral("arrow_down"),
                              arrowBox,
                              colors.note, 2.2);
        }
        if (hasFocus()) {
            drawFocus(painter, QRectF(rect()).adjusted(4, 5, -4, -4),
                      colors.slider);
        }
    }

private:
    // Round at the top, straight down to the picture.
    static QPainterPath outline(const QRectF& area) {
        QPainterPath path(area.bottomLeft());
        path.lineTo(area.left(), area.top() + kTabRadius);
        path.quadTo(area.topLeft(), {area.left() + kTabRadius, area.top()});
        path.lineTo(area.right() - kTabRadius, area.top());
        path.quadTo(area.topRight(), {area.right(), area.top() + kTabRadius});
        path.lineTo(area.bottomRight());
        return path;
    }

    QFont nameFont() const {
        return sized(font(), instance ? 14 : 13, name, instance);
    }
    int nameWidth() const {
        return QFontMetrics(nameFont()).horizontalAdvance(name);
    }
    int iconLeft() const { return arrow ? 7 : 10; }
    int nameLeft(bool pictured) const {
        return iconLeft() + (pictured ? kTabIcon + (arrow ? 5 : 8) : 0);
    }
    // Where the name has to end in a tab |width| wide.
    int nameRight(int width) const {
        if (width == 0) {
            return arrow ? 23 : 12;
        }
        if (arrow) {
            return width - 23;
        }
        // From kTabCross up the cross keeps its room, so that the name does
        // not move under the mouse.
        const bool crossed = mCross && (width >= nb::kTabCross ||
                                        mCross->isVisibleTo(this));
        return width - (crossed ? kCrossInset + kCross + 4 : 8);
    }

    NextTitleBar* const mBar;
    next_ui::Cross* mCross = nullptr;
    QString mShown;
    bool mPictured = true;
    bool mHovered = false;
    QPoint mPressedAt;
    bool mDragged = false;
};

NextTitleBar::NextTitleBar(QWidget* window, bool volumeShown, bool keymapShown)
    : LeanTitleBar(window, OwnButtons()) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFixedHeight(kHeight);

    // Rows of the menu click these two; they are never shown themselves.
    const auto hidden = [this](const char* name) {
        auto* button = new QPushButton(this);
        button->setObjectName(QLatin1String(name));
        button->hide();
        return button;
    };
    if (keymapShown) {
        mKeymap = hidden("modavdKeymapButton");
        mRecordingPause = addButton(BarButton::Tool, "record_pause", leanText("Pause", "暂停"));
        mRecordingPause->setFocusPolicy(Qt::NoFocus);
        mRecordingPause->installEventFilter(this);
        mRecordingPause->hide();
        mRecordingFinish = addButton(BarButton::Finish, "record_finish", leanText("Finish", "结束"));
        mRecordingFinish->setFocusPolicy(Qt::NoFocus);
        mRecordingFinish->installEventFilter(this);
        mRecordingFinish->hide();
        connect(mRecordingFinish, &QPushButton::clicked, this, &NextTitleBar::recordingFinishRequested);
        connect(mRecordingPause, &QPushButton::clicked, this, &NextTitleBar::recordingPauseRequested);
        mKeymapStop = addButton(BarButton::Stop, "stop", modavdKeymapStopTitle(false));
        mKeymapStop->setObjectName(QStringLiteral("modavdKeymapStopButton"));
    }
    mRotate = hidden("leanRotate");
    if (volumeShown) {
        mVolume = addButton(BarButton::Tool, "volume_up", leanText("Volume", "音量"));
    }
    mBack = addButton(BarButton::Tool, "back", leanText("Back", "返回"));
    mHome = addButton(BarButton::Tool, "home", leanText("Home screen", "桌面"));
    mMore = addButton(BarButton::Tool, "more", leanText("More", "更多"));
    mMore->setObjectName(QStringLiteral("leanMore"));
    connect(mMore, &QPushButton::clicked, this,
            [this] { openPanel(Shown::Menu, mMore); });
    mMinimize = addButton(BarButton::Window, "minimize", leanText("Minimize", "最小化"));
    mMaximize = addButton(BarButton::Window, "window_maximize",
                          leanText("Maximize", "最大化"));
    mClose = addButton(BarButton::Close, "close", leanText("Shut down", "关机"));
    mClose->setObjectName(QStringLiteral("leanClose"));

    mInstance = new Tab(this);
    mInstance->instance = true;
    mInstance->setObjectName(QStringLiteral("leanDesktopTab"));
    connect(mInstance, &QPushButton::clicked, this, [this] {
        if (mSingle) {
            openPanel(Shown::Apps, mInstance);
        } else {
            activate({});
        }
    });
    mOverflow = addButton(BarButton::Arrow, "arrow_down", leanText("More apps", "更多应用"));
    mOverflow->setObjectName(QStringLiteral("leanAppTabsOverflow"));
    connect(mOverflow, &QPushButton::clicked, this,
            [this] { openPanel(Shown::Apps, mOverflow); });
    for (QPushButton* button : {static_cast<QPushButton*>(mInstance),
                                static_cast<QPushButton*>(mOverflow),
                                static_cast<QPushButton*>(mMore)}) {
        button->installEventFilter(this);
    }

    connect(&mHold, &QTimer::timeout, this, [this] {
        if (!appTabClientRect().contains(mapFromGlobal(QCursor::pos()))) {
            mHold.stop();
            mHeldWidth = 0;
            relayout();
        }
    });
    mSlowStart.setSingleShot(true);
    connect(&mSlowStart, &QTimer::timeout, this, [this] {
        // First it is said, then given up: without adb there is no telling.
        mStarting = !mStarting;
        if (mStarting) {
            mSlowStart.start(kStartLimitMs);
        }
        update();
    });
    watchWindow();
}

NextTitleBar::~NextTitleBar() = default;

NextTitleBar::BarButton* NextTitleBar::stopButton() const {
    return static_cast<BarButton*>(mKeymapStop);
}

NextTitleBar::BarButton* NextTitleBar::addButton(int kind, const char* icon,
                                                 const QString& name) {
    return new BarButton(this, kind, icon, name);
}

void NextTitleBar::setNavigationShown(bool back, bool home) {
    mHasBack = back;
    mHasHome = home;
    updateGuestButtons();
}

void NextTitleBar::setKeymapStopState(bool visible, bool stopped) {
    if (!mKeymapStop) return;
    LeanTitleBar::setKeymapStopState(visible, stopped);
    if (mStopShown != visible) {
        mStopShown = visible;
        relayout();
    }
    refreshPanel();
}

void NextTitleBar::setRecordingState(bool active, bool playing, bool paused, int seconds, int count) {
    if (!mRecordingFinish || (!active && !mRecordingActive)) return;
    mRecordingActive = active;
    if (active) {
        mPendingRecordingNotice.clear();
        mRecordingPause->setProperty(kIconProperty, paused ? "record_resume" : "record_pause");
        mRecordingPause->setAccessibleName(paused ? leanText("Resume", "继续") : leanText("Pause", "暂停"));
        mRecordingPause->update();
        const auto finish = playing ? leanText("End playback", "结束回放") : leanText("Finish recording", "结束录制");
        const auto state = paused ? leanText("Paused", "已暂停") :
                           playing ? leanText("Playing", "回放中") : leanText("Recording", "录制中");
        const auto time = QStringLiteral("%1:%2").arg(seconds / 60, 2, 10, QLatin1Char('0'))
                                                 .arg(seconds % 60, 2, 10, QLatin1Char('0'));
        mRecordingFinish->setText(state + " " + time);
        mRecordingFinish->setAccessibleName(finish);
        mRecordingFinish->setToolTip(finish + " · " + state + " " + time +
                                     leanText(" · Events: %1", " · %1 个事件").arg(count));
    }
    relayout();
}

void NextTitleBar::setRotating(bool rotating) {
    mRotating = rotating;
    mMore->setBusy(rotating);
    refreshPanel();
}

void NextTitleBar::showRecordingNotice(const QString& text) {
    // Input is released before showMinimized() changes the window state, and
    // when another program comes to the front. Start the notice's four seconds
    // when the user is back.
    mPendingRecordingNotice = text;
    QTimer::singleShot(0, this, &NextTitleBar::flushRecordingNotice);
}

void NextTitleBar::flushRecordingNotice() {
    if (mPendingRecordingNotice.isEmpty() || !mWindow->isVisible() || mWindow->isMinimized() ||
        !mWindow->isActiveWindow()) return;
    showNotice(std::exchange(mPendingRecordingNotice, QString{}));
}

bool NextTitleBar::showNotice(const QString& text) {
    delete mNotice;
    mNotice = new next_ui::Notice(mWindow, text, mDark);
    placeNotice();
    mNotice->show();
    return true;
}

void NextTitleBar::setQuickSettingsAvailable(bool available,
                                             const QString& reason) {
    mQuickSettingsAvailable = available;
    mQuickSettingsReason = available ? QString() : reason;
    refreshPanel();
}

void NextTitleBar::showHintNotice(const QString& text, const QString& icon) {
    delete mNotice;
    mNotice = new next_ui::Notice(mWindow, text, mDark, icon);
    placeNotice();
    mNotice->show();
}

void NextTitleBar::placeNotice() {
    if (mNotice) {
        mNotice->place(isVisible() ? geometry().bottom() + 1 + 8 : 12);
    }
}

void NextTitleBar::setMediaVolume(MediaVolume* volume) {
    mMedia = volume;
    connect(mVolume, &QPushButton::clicked, this,
            [this] { openPanel(Shown::Volume, mVolume); });
    connect(volume, &MediaVolume::changed, this, [this] {
        setMediaMuted(mMedia->highest() > 0 &&
                      (mMedia->muted() || mMedia->level() == 0));
    });
    updateGuestButtons();
}

// ---- layout ----

int NextTitleBar::tabCount() const {
    return mTabsReady && !mBootCovered ? static_cast<int>(mApps.size()) + 1 : 1;
}

nb::Buttons NextTitleBar::pickButtons() const {
    // Reserve the two recording controls before folding Android buttons.
    auto all = nb::buttonsFor(width() - (mRecordingActive ? 80 : 0));
    if (mRecordingActive && width() < kRecordingFullWidth) {
        // Keep seven targets on screen at 200 px. Preserve the single tab
        // as soon as its name and arrow fit beside the controls.
        all.tool = all.window = std::clamp((width() - kSingleTabRoom) / 7, 24, 36);
    }
    if (portrait() || !all.divider) {
        return all;
    }
    // The tabs of the instance and the app in front come before the name of
    // the stop button and before the volume button, which the menu has too.
    const auto single = [this](const nb::Buttons& b) {
        const int tools = 1 + mRecordingActive + (mHasHome && b.home) + (mHasBack && b.back) +
                          (mVolume && b.volume);
        const int stop = mStopShown ? stopButton()->widthFor(b.stopName) : 0;
        const int finish = mRecordingActive ? mRecordingFinish->widthFor(b.stopName) : 0;
        const int left = width() - 3 * b.window - b.divider - tools * b.tool - stop - finish;
        return nb::tabsFor(left - nb::kDragRoom - nb::kMargin, tabCount(), false)
                .single;
    };
    nb::Buttons fewer = all;
    if (single(fewer)) {
        fewer.stopName = false;
    }
    if (single(fewer)) {
        fewer.volume = false;
    }
    return single(fewer) ? all : fewer;
}

void NextTitleBar::relayout() {
    mSizes = pickButtons();
    int x = width();
    const auto place = [&x](QWidget* button, int size, bool shown) {
        if (button) {
            if (shown) {
                x -= size;
                button->setGeometry(x, 0, size, kHeight);
            }
            button->setVisible(shown);
        }
    };
    place(mClose, mSizes.window, true);
    place(mMaximize, mSizes.window, true);
    place(mMinimize, mSizes.window, true);
    mLineLeft = mSizes.divider ? x - (mSizes.divider + 1) / 2 : -1;
    x -= mSizes.divider;
    place(mMore, mSizes.tool, true);
    place(mHome, mSizes.tool, mHasHome && mSizes.home);
    place(mBack, mSizes.tool, mHasBack && mSizes.back);
    place(mVolume, mSizes.tool, mSizes.volume);
    if (mKeymapStop) {
        stopButton()->setNamed(mSizes.stopName);
        const auto size = [this](BarButton* button) {
            return mRecordingActive && width() < kRecordingFullWidth ? mSizes.tool : button->widthFor(mSizes.stopName);
        };
        place(mKeymapStop, size(stopButton()), mStopShown);
        mRecordingFinish->setNamed(mSizes.stopName);
        place(mRecordingFinish, size(mRecordingFinish), mRecordingActive);
        place(mRecordingPause, mSizes.tool, mRecordingActive);
    }
    mButtonsLeft = x;
    const int drag = mStopShown && !mSizes.divider ? nb::kDragRoomBesideStop
                                                   : nb::kDragRoom;
    layoutTabs(std::max(0, x - drag - nb::kMargin));
    update();
}

void NextTitleBar::layoutTabs(int room) {
    const bool ready = mTabsReady && !mBootCovered;
    const int count = tabCount() - 1;
    nb::Tabs tabs = nb::tabsFor(room, count + 1, portrait());
    if (mHeldWidth && !tabs.single) {
        // As many as fit at that width; the others stay behind the arrow.
        const auto fitting = [this](int space) {
            return (space + nb::kTabGap) / (mHeldWidth + nb::kTabGap);
        };
        int shown = std::min(count + 1, fitting(room));
        if (shown <= count) {
            shown = fitting(room - nb::kTabGap - nb::kOverflow);
        }
        if (shown > 1 || count == 0) {
            tabs.shown = std::max(1, shown);
            tabs.width = mHeldWidth;
        }
    }
    // Without an app there is nothing to list.
    mSingle = tabs.single && count > 0;

    const AppTab* active = activeApp();
    mInstance->arrow = mSingle;
    mInstance->selected = ready && (mSingle || mActive.isEmpty());
    mInstance->picture = mSingle && active ? active->icon : instancePicture();
    mInstance->setBusy(ready && mWaiting && (mSingle || mActive.isEmpty()));
    mInstance->setEnabled(guestReady() && (mSingle || mHasHome));
    mInstance->setAccessibleName(mInstance->name);
    mInstance->setAccessibleDescription(
            !mSingle ? QString()
                     : active ? appName(*active) : leanText("Home screen", "桌面"));
    placeTab(mInstance, nb::kMargin,
             count > 0 && !mSingle
                     ? tabs.width
                     : std::min(room, std::max(kSingleMin, mInstance->wantedWidth())));

    // The app in front keeps its tab whatever its place in the row.
    int others = mSingle ? 0 : tabs.shown - 1 - (active ? 1 : 0);
    mHidden.clear();
    for (const AppTab& app : std::as_const(mApps)) {
        Tab* tab = mTabs.value(app.id);
        const bool front = &app == active;
        if (!ready || mSingle || (!front && others-- <= 0)) {
            tab->hide();
            if (ready) {
                mHidden.append(app.id);
            }
            continue;
        }
        tab->selected = front;
        tab->setBusy(front && mWaiting);
        tab->setEnabled(guestReady());
        placeTab(tab, mTabsRight + nb::kTabGap, tabs.width);
    }
    const bool overflow = !mSingle && !mHidden.isEmpty();
    if (overflow) {
        mOverflow->setGeometry(mTabsRight + nb::kTabGap, 0, nb::kOverflow, kHeight);
        mTabsRight += nb::kTabGap + nb::kOverflow;
        mOverflow->setEnabled(guestReady());
    }
    mOverflow->setVisible(overflow);
    if (mShortcut) {
        mShortcut->setEnabled(guestReady() && ready);
    }
}

void NextTitleBar::placeTab(Tab* tab, int x, int width) {
    // The narrowest windows have no room for one.
    const bool fits = width >= 2 * kTabIcon;
    tab->moveTo(QRect(x, kTabRow, width, kHeight - kTabRow));
    tab->setVisible(fits);
    mTabsRight = fits ? x + width : nb::kMargin;
}

QRect NextTitleBar::appTabClientRect() const {
    // Until there is something to click, the name is a caption to drag.
    return guestReady() && mTabsReady && !mInstance->isHidden()
                   ? QRect(nb::kMargin, kTabRow, mTabsRight - nb::kMargin,
                           kHeight - kTabRow)
                   : QRect();
}

void NextTitleBar::paintEvent(QPaintEvent*) {
    const auto& colors = next_ui::look(mDark);
    QPainter painter(this);
    painter.fillRect(rect(), colors.background);
    if (mLineLeft >= 0) {
        painter.fillRect(next_ui::snapped(this, QRectF(mLineLeft, 13, 1, 18)),
                         colors.line);
    }
    if (mShortcut && (mBootCovered || mStarting)) {
        const QString starting = leanText("Android is starting", "安卓正在启动");
        painter.setFont(sized(font(), 13, starting));
        const int left = mTabsRight + nb::kTabGap;
        if (left + painter.fontMetrics().horizontalAdvance(starting) <=
            mButtonsLeft - nb::kMargin) {
            painter.setPen(colors.note);
            painter.drawText(QRect(left, 0, mButtonsLeft - left, kHeight),
                             Qt::AlignLeft | Qt::AlignVCenter, starting);
        }
    }
}

void NextTitleBar::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    mHold.stop();
    mHeldWidth = 0;
    relayout();
}

// ---- what LeanTitleBar tells ----

void NextTitleBar::applyTheme() {
    const bool dark = darkTheme();
    if (dark == mDark) {
        return;
    }
    mDark = dark;
    closePanel();
    for (Tab* tab : std::as_const(mTabs)) {
        if (tab->cross()) {
            tab->cross()->setDark(mDark);
        }
    }
    update();
    for (QWidget* child : findChildren<QWidget*>()) {
        child->update();
    }
}

void NextTitleBar::updateButtonIcon(QPushButton* button) {
    // It is drawn from the button's icon name.
    button->update();
}

void NextTitleBar::updateGuestButtons() {
    LeanTitleBar::updateGuestButtons();
    if (rotateAvailable() && mStarting) {
        // That waits for the end of the boot.
        mStarting = false;
        mSlowStart.stop();
    }
    // The menu stays: it says what has to wait for Android.
    mMore->setEnabled(mButtonsEnabled);
    if (mMedia && mVolume->isEnabled() && mMedia->highest() == 0) {
        mMedia->refresh();
    }
    relayout();
    refreshPanel();
}

void NextTitleBar::updateTitle() {
    mInstance->name = mWindow->windowTitle();
    if (mInstance->name.isEmpty()) {
        mInstance->name = leanText("Emulator", "模拟器");
    }
    relayout();
}

void NextTitleBar::updateIcon() { relayout(); }

QIcon NextTitleBar::instancePicture() const {
    const QIcon icon = mWindow->windowIcon();
    return icon.isNull() ? QApplication::windowIcon() : icon;
}

// ---- tabs ----

void NextTitleBar::enableAppTabs() {
    if (mShortcut) {
        return;
    }
    mShortcut = new QShortcut(QKeySequence(QLatin1String(kTabsShortcut)), this);
    connect(mShortcut, &QShortcut::activated, this, &NextTitleBar::focusTabs);
    relayout();
}

void NextTitleBar::setAppTabs(const QList<AppTab>& tabs, const QString& activeId,
                              bool waiting) {
    QSet<QString> seen;
    mApps.clear();
    for (const AppTab& app : tabs) {
        if (app.id.isEmpty() || seen.contains(app.id)) {
            continue;
        }
        seen.insert(app.id);
        mApps.append(app);
        Tab*& tab = mTabs[app.id];
        if (!tab) {
            tab = new Tab(this);
            tab->setObjectName(QStringLiteral("leanAppTab"));
            tab->installEventFilter(this);
            connect(tab, &QPushButton::clicked, this,
                    [this, id = app.id] { activate(id); });
            if (app.closeable) {
                tab->addCross();
                tab->cross()->installEventFilter(this);
                connect(tab->cross(), &QPushButton::clicked, this,
                        [this, id = app.id] { closeTab(id); });
            }
        }
        tab->name = appName(app);
        tab->picture = app.icon;
        tab->setAccessibleName(tab->name);
        if (tab->cross()) {
            tab->cross()->setAccessibleName(
                    leanText("Close %1", "关闭 %1").arg(tab->name));
        }
    }
    bool focusGone = false;
    for (auto it = mTabs.begin(); it != mTabs.end();) {
        if (seen.contains(it.key())) {
            ++it;
            continue;
        }
        Tab* tab = it.value();
        const QWidget* focus = QApplication::focusWidget();
        focusGone |= focus && (focus == tab || tab->isAncestorOf(focus));
        // Its own click may be what closed it.
        tab->hide();
        tab->deleteLater();
        it = mTabs.erase(it);
    }
    mActive = activeId;
    mWaiting = waiting;
    relayout();
    if (mShown == Shown::Apps) {
        refreshPanel();
    }
    if (focusGone) {
        focusTabs();
    }
}

void NextTitleBar::setAppTabsEnabled(bool enabled) {
    if (enabled) {
        mSlowStart.stop();
        mStarting = false;
    } else if (!mTabsReady && !mStarting) {
        // The first list of apps is on its way.
        mSlowStart.start(kSlowStartMs);
    }
    mTabsReady = enabled;
    relayout();
    if (mShown == Shown::Apps) {
        refreshPanel();
    }
}

const LeanTitleBar::AppTab* NextTitleBar::activeApp() const {
    for (const AppTab& app : mApps) {
        if (app.id == mActive) {
            return &app;
        }
    }
    return nullptr;
}

QString NextTitleBar::appName(const AppTab& tab) const {
    return tab.title.isEmpty() ? leanText("App", "应用") : tab.title;
}

void NextTitleBar::closeTab(const QString& id) {
    const Tab* tab = mTabs.value(id);
    if (tab && tab->hovered()) {
        mHeldWidth = tab->width();
        mHold.start(200);
    }
    leaveScreen(id == mActive);
    emit appTabClosed(id);
}

void NextTitleBar::leaveScreen(bool leaving) {
    if (leaving) emit guestScreenLeft();
}

void NextTitleBar::activate(const QString& id) {
    if (guestReady() && (id.isEmpty() ? mHasHome : mTabsReady)) {
        // Which app is in front may not be known while adb is away.
        leaveScreen(id.isEmpty() || id != mActive);
        emit appTabActivated(id);
    }
}

// ---- panels ----

void NextTitleBar::openPanel(Shown what, QPushButton* anchor) {
    closePanel();
    auto* panel = new next_ui::Panel(this, mDark);
    mPanel = panel;
    mAnchor = anchor;
    mShown = what;
    showAnchorOpen(true);
    panel->pressedElsewhere = [this](const QPoint& at) { pressAt(at); };
    connect(panel, &QObject::destroyed, this, [this, panel] {
        // Unless another one has taken its place.
        if (!mPanel || mPanel == panel) {
            showAnchorOpen(false);
            mShown = Shown::Nothing;
        }
    });
    fillPanel();
    switch (what) {
        case Shown::Menu:
            panel->openUnder(anchor, 264, Qt::RightEdge);
            break;
        case Shown::Volume:
            panel->openUnder(anchor, 236, Qt::RightEdge, 12);
            break;
        default:
            panel->openUnder(anchor, 208, Qt::LeftEdge);
            break;
    }
}

void NextTitleBar::closePanel() {
    if (mPanel) {
        mPanel->close();
        showAnchorOpen(false);
        mPanel = nullptr;
        mShown = Shown::Nothing;
    }
}

void NextTitleBar::showAnchorOpen(bool open) {
    if (!mAnchor) {
        return;
    }
    if (mAnchor == mInstance) {
        mInstance->open = open;
        mInstance->update();
    } else {
        static_cast<BarButton*>(mAnchor.data())->setOpen(open);
    }
}

void NextTitleBar::pressAt(const QPoint& global) {
    // On another button the press is that button's click too. On the one the
    // panel belongs to it only closes the panel, and on the picture it must
    // not reach the game.
    auto* button = qobject_cast<QPushButton*>(childAt(mapFromGlobal(global)));
    if (button && button != mAnchor && button->isEnabled()) {
        QTimer::singleShot(0, button, &QPushButton::click);
    }
}

void NextTitleBar::refreshPanel() {
    // Never take a slider away while it is dragged.
    if (mPanel && QGuiApplication::mouseButtons() == Qt::NoButton) {
        fillPanel();
    }
}

void NextTitleBar::fillPanel() {
    // The keyboard stays on its row, or on the one that took its place.
    const qsizetype at = mPanel->rows().indexOf(mPanel->current());
    mPanel->clear();
    switch (mShown) {
        case Shown::Menu:
            fillMenu(mPanel);
            break;
        case Shown::Apps:
            fillApps(mPanel);
            break;
        case Shown::Volume:
            mPanel->addWidget(new VolumeRow(mMedia, mDark, mPanel));
            break;
        case Shown::Nothing:
            break;
    }
    if (mPanel) {
        mPanel->refit();
        // After that: a row shown under the mouse makes itself the current one.
        const auto rows = mPanel->rows();
        if (at >= 0 && !rows.isEmpty()) {
            mPanel->setCurrent(rows[std::min(at, rows.size() - 1)]);
        }
    }
}

void NextTitleBar::fillMenu(next_ui::Panel* menu) {
    const QString starting = leanText("Android is starting", "等安卓开机完成");
    // A row that stands in for |button|.
    const auto add = [&](const char* icon, const QString& name,
                         QPushButton* button, const QString& reason = {}) {
        next_ui::Row* row = menu->addRow(name, [button] { button->click(); });
        row->setIconName(QLatin1String(icon));
        row->setEnabled(button->isEnabled());
        if (!button->isEnabled()) {
            row->setNote(guestReady() ? reason : starting);
        }
        return row;
    };

    // First what has no room on the title bar.
    const bool folded = (mVolume && !mSizes.volume) || (mHasBack && !mSizes.back) ||
                        (mHasHome && !mSizes.home);
    if (mVolume && !mSizes.volume) {
        if (mMedia && mVolume->isEnabled()) {
            menu->addWidget(new VolumeRow(mMedia, mDark, menu));
        } else {
            add("volume_up", leanText("Volume", "音量"), mVolume, mVolumeReason);
        }
    }
    if (mHasBack && !mSizes.back) {
        add("back", leanText("Back", "返回"), mBack);
    }
    if (mHasHome && !mSizes.home) {
        add("home", leanText("Home screen", "桌面"), mHome);
    }
    if (folded) {
        menu->addLine();
    }

    if (mKeymap) {
        next_ui::Row* row = add("keyboard", leanText("Key mapping", "按键映射"), mKeymap);
        if (mKeymap->isEnabled() && mStopShown && !mKeymapStop->isEnabled()) {
            row->setNote(leanText("Stopped", "已急停"));
        }
    }
    if (mKeymapStop) {
        auto* row = menu->addRow(leanText("Operation recordings", "操作录制"),
                                 [this] { emit recordingsRequested(); });
        row->setIconName(QStringLiteral("record"));
        row->setEnabled(mKeymap->isEnabled());
    }
    next_ui::Row* rotate = add("screen_rotation",
                               mRotating ? leanText("Rotating…", "正在旋转…")
                                         : leanText("Rotate screen", "旋转屏幕"),
                               mRotate, mRotateReason);
    if (mRotating) {
        rotate->setBusy(true);
        rotate->setEnabled(false);
    } else if (mRotate->isEnabled() && mRotateNote) {
        rotate->setNote(mRotateNote());
    }
    next_ui::Row* shot = menu->addRow(leanText("Screenshot", "截图"),
                                      [this] { emit screenshotRequested(); });
    shot->setIconName(QStringLiteral("screenshot"));
    shot->setEnabled(guestReady());
    shot->setNote(guestReady() ? QStringLiteral("Ctrl+S") : starting);
    next_ui::Row* qs = menu->addRow(leanText("Quick settings", "快捷设置"),
                                    [this] { emit quickSettingsRequested(); });
    qs->setIconName(QStringLiteral("quick_settings"));
    const bool qsEnabled = guestReady() && mQuickSettingsAvailable;
    qs->setEnabled(qsEnabled);
    if (!qsEnabled) {
        qs->setNote(guestReady() ? mQuickSettingsReason : starting);
    }
    next_ui::Row* fs = menu->addRow(leanText("Full screen", "全屏"),
                                    [this] { emit fullScreenToggled(); });
    fs->setIconName(QStringLiteral("full_screen"));
    fs->setEnabled(mButtonsEnabled && !mBootCovered);
    fs->setNote(QStringLiteral("F11"));
    fs->setTicked(mFullScreen && mFullScreen());
    menu->addLine();
    next_ui::Row* rate = menu->addRow(leanText("Show Android FPS", "显示安卓帧率"),
                                      [this] { emit frameRateToggled(); });
    rate->setIconName(QStringLiteral("frame_rate"));
    rate->setNote(QStringLiteral("Ctrl+Shift+F12"));
    rate->setTicked(mFrameRateShown && mFrameRateShown());
}

void NextTitleBar::fillApps(next_ui::Panel* list) {
    // Under the one tab all apps and the home screen, under the arrow those
    // without a tab.
    if (mSingle && mHasHome) {
        next_ui::Row* row = list->addRow(leanText("Home screen", "桌面"),
                                         [this] { activate({}); });
        row->setPicture(instancePicture());
        row->setChosen(mActive.isEmpty());
    }
    for (const AppTab& app : std::as_const(mApps)) {
        if (!mHidden.contains(app.id)) {
            continue;
        }
        const QString name = appName(app);
        next_ui::Row* row =
                list->addRow(name, [this, id = app.id] { activate(id); });
        row->setPicture(app.icon);
        row->setIconName(QStringLiteral("app"));
        row->setChosen(app.id == mActive);
        if (app.closeable) {
            row->setCross(leanText("Close %1", "关闭 %1").arg(name),
                          [this, id = app.id] {
                        leaveScreen(id == mActive);
                        emit appTabClosed(id);
                    });
        }
    }
    if (mHidden.isEmpty() && !mSingle) {
        // The last one behind the arrow has got a tab or was closed.
        closePanel();
    }
}

// ---- keyboard ----

QList<QPushButton*> NextTitleBar::tabOrder() const {
    QList<QPushButton*> order = {mInstance};
    for (const AppTab& app : mApps) {
        Tab* tab = mTabs.value(app.id);
        order.append(tab);
        if (tab->cross()) {
            order.append(tab->cross());
        }
    }
    order.append(mOverflow);
    if (mRecordingActive) {
        order.append(mRecordingPause);
        order.append(mRecordingFinish);
    }
    order.append(mMore);
    order.removeIf([this](QPushButton* button) {
        return !button->isVisibleTo(this) || !button->isEnabled();
    });
    return order;
}

void NextTitleBar::focusTabs() {
    const auto order = tabOrder();
    QPushButton* active = mTabs.value(mActive);
    if (!order.contains(active)) {
        active = order.isEmpty() ? nullptr : order.front();
    }
    (active ? static_cast<QWidget*>(active) : mWindow)
            ->setFocus(Qt::ShortcutFocusReason);
}

bool NextTitleBar::moveFocus(QPushButton* from, const QKeyEvent* key) {
    const auto order = tabOrder();
    const qsizetype at = order.indexOf(from);
    if (at < 0) {
        return false;
    }
    const bool shortcut = key->key() == Qt::Key_T &&
                          key->modifiers() == (Qt::ControlModifier | Qt::AltModifier);
    if (key->key() == Qt::Key_Escape || shortcut) {
        mWindow->setFocus(Qt::ShortcutFocusReason);
        return true;
    }
    switch (key->key()) {
        case Qt::Key_Tab:
        case Qt::Key_Backtab:
        case Qt::Key_Left:
        case Qt::Key_Right: {
            const bool back = key->key() == Qt::Key_Left ||
                              key->key() == Qt::Key_Backtab ||
                              key->modifiers().testFlag(Qt::ShiftModifier);
            order[(at + order.size() + (back ? -1 : 1)) % order.size()]->setFocus(
                    back ? Qt::BacktabFocusReason : Qt::TabFocusReason);
            return true;
        }
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space:
            if (!key->isAutoRepeat()) {
                if (!dynamic_cast<next_ui::Cross*>(from)) {
                    // What comes next is for the app, or for the panel.
                    mWindow->setFocus(Qt::OtherFocusReason);
                }
                from->click();
            }
            return true;
        default:
            return false;
    }
}

bool NextTitleBar::eventFilter(QObject* watched, QEvent* event) {
    if (watched == mWindow) {
        switch (event->type()) {
            case QEvent::Show:
            case QEvent::WindowStateChange:
            case QEvent::WindowActivate:
                flushRecordingNotice();
                break;
            case QEvent::Resize:
                closePanel();
                // A portrait window is laid out in another way.
                relayout();
                placeNotice();
                break;
            case QEvent::Move:
            case QEvent::Hide:
            case QEvent::WindowDeactivate:
                closePanel();
                break;
            default:
                break;
        }
    } else if (event->type() == QEvent::FocusOut &&
               dynamic_cast<next_ui::Cross*>(watched)) {
        // Its tab may hide it again.
        static_cast<Tab*>(watched->parent())->arrange();
    } else if (event->type() == QEvent::KeyPress &&
               moveFocus(static_cast<QPushButton*>(watched),
                         static_cast<QKeyEvent*>(event))) {
        return true;
    }
    return LeanTitleBar::eventFilter(watched, event);
}

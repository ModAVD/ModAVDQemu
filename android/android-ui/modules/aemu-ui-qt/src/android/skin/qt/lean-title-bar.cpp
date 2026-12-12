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
#include "android/skin/qt/lean-title-bar.h"

#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QIconEngine>
#include <QLabel>
#include <QPaintDevice>
#include <QPainter>
#include <QPixmap>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QResizeEvent>
#include <QSettings>
#include <QSize>
#include <QStyle>
#include <QStyleHints>
#include <QToolTip>

#include <algorithm>
#include <utility>

#include "android/lean-title-bar-logic.h"
#include "android/skin/qt/modavd-keymap-editor.h"
#include "android/lean-window-frame.h"

namespace {

namespace tb = android::lean_title_bar;

// The button's icon name in the icon sets, without the set.
constexpr char kIconProperty[] = "leanIcon";

// The title bar's style sheet in the light or dark palette (ModAVD#386; the
// colours are in lean_title_bar::palette(), kept the same as the manager's).
// leanHot is the maximize / restore button's highlight while the window, not
// Qt, sees the mouse over it. The close button turns red under the mouse.
QString themeStyleSheet(const tb::Palette& p) {
    return QStringLiteral(
                   "#leanTitleBar { background: %1; }"
                   "#leanTitleBar QLabel { color: %2; background: transparent; }"
                   "#leanTitleBar QPushButton { background: %1; border: 0; }"
                   "#leanTitleBar QPushButton:hover { background: %3; }"
                   "#leanTitleBar QPushButton[leanHot=\"true\"] { background: %3; }"
                   "#leanTitleBar QPushButton:pressed { background: %4; }"
                   "#leanTitleBar QPushButton:disabled { background: %1; }"
                   "#leanTitleBar #leanClose:hover { background: %6; }"
                   "#leanTitleBar #leanClose:pressed { background: %7; }"
                   "#leanTitleBar #leanClose:disabled { background: %1; }"
                   "#leanTitleBarDivider { background: %5; border: 0; }")
            .arg(QLatin1String(p.background), QLatin1String(p.text),
                 QLatin1String(p.hover), QLatin1String(p.pressed),
                 QLatin1String(p.divider), QLatin1String(tb::kCloseHover),
                 QLatin1String(tb::kClosePressed));
}

// An icon whose disabled look is its own picture at |opacity| over the title
// bar, in either theme (ModAVD#386), instead of what the style makes of it
// from the application's palette, which follows neither theme. The
// screenshot, rotate, back and home buttons are disabled while the guest
// boots (ModAVD#387) and must still be seen to be there.
class DimmedWhenDisabled final : public QIconEngine {
public:
    DimmedWhenDisabled(const QString& file, qreal opacity)
        : mFile(file), mIcon(file), mOpacity(opacity) {}

    QPixmap pixmap(const QSize& size,
                   QIcon::Mode mode,
                   QIcon::State state) override {
        // |size| is in device pixels already.
        QPixmap normal = mIcon.pixmap(size, 1.0, QIcon::Normal, state);
        if (mode != QIcon::Disabled || normal.isNull()) {
            return normal;
        }
        QPixmap dimmed(normal.size());
        dimmed.fill(Qt::transparent);
        QPainter painter(&dimmed);
        painter.setOpacity(mOpacity);
        painter.drawPixmap(0, 0, normal);
        painter.end();
        return dimmed;
    }

    void paint(QPainter* painter,
               const QRect& rect,
               QIcon::Mode mode,
               QIcon::State state) override {
        const qreal ratio =
                painter->device() ? painter->device()->devicePixelRatio() : 1.0;
        QPixmap shown = pixmap(rect.size() * ratio, mode, state);
        shown.setDevicePixelRatio(ratio);
        painter->drawPixmap(rect, shown);
    }

    QIconEngine* clone() const override {
        return new DimmedWhenDisabled(mFile, mOpacity);
    }

private:
    const QString mFile;
    const QIcon mIcon;
    const qreal mOpacity;
};

// Whether Windows has apps light (Settings > Personalization > Colors).
bool systemAppsLight() {
#ifdef _WIN32
    const QSettings personalize(
            QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\"
                           "CurrentVersion\\Themes\\Personalize"),
            QSettings::NativeFormat);
    // Not there before Windows 10 1809, nor until the user has chosen: light.
    return personalize.value(QStringLiteral("AppsUseLightTheme"), 1).toInt() !=
           0;
#else
    return QGuiApplication::styleHints()->colorScheme() != Qt::ColorScheme::Dark;
#endif
}

constexpr int kButtonWidth = 40;
constexpr int kNavIconSize = 20;
constexpr int kWindowIconSize = 16;

// Prefer the usual 40 pixels, but let the layout share the available
// width on narrow portrait windows instead of overlapping the buttons.
class TitleButton final : public QPushButton {
public:
    using QPushButton::QPushButton;
    QSize sizeHint() const override {
        return QSize(kButtonWidth, LeanTitleBar::kHeight);
    }
};

}  // namespace

// static
bool LeanTitleBar::darkTheme() {
    // The manager passes its theme to the emulator it starts (ModAVD#386).
    const QByteArray value = qgetenv("MODAVD_THEME");
    const tb::Theme theme =
            tb::themeFromEnv(value.isNull() ? nullptr : value.constData());
    return tb::themeIsDark(theme,
                           theme == tb::Theme::System ? systemAppsLight() : true);
}

LeanTitleBar::LeanTitleBar(QWidget* window, bool volumeShown, bool keymapShown)
    : QWidget(window), mWindow(window) {
    setObjectName(QStringLiteral("leanTitleBar"));
    setAttribute(Qt::WA_StyledBackground);
    // Before the buttons, which take their icons from the theme.
    mDark = darkTheme();
    setStyleSheet(themeStyleSheet(tb::palette(mDark)));
    setFocusPolicy(Qt::NoFocus);
    setFixedHeight(kHeight);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(10, 0, 0, 0);
    layout->setSpacing(0);

    mIcon = new QLabel(this);
    mIcon->setFixedSize(kWindowIconSize, kWindowIconSize);
    layout->addWidget(mIcon, 0, Qt::AlignVCenter);
    layout->addSpacing(8);

    mTitle = new QLabel(this);
    mTitle->setMinimumWidth(0);
    mTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mTitle->setTextFormat(Qt::PlainText);
    layout->addWidget(mTitle, 1, Qt::AlignVCenter);

    if (keymapShown) {
        mKeymap = addButton("keyboard", modavdKeymapEditorTitle(), kWindowIconSize);
        mKeymap->setObjectName(QStringLiteral("modavdKeymapButton"));
        layout->addWidget(mKeymap);
    }

    // The screenshot and volume icons are drawn at the window buttons' size,
    // as on the side toolbar.
    mScreenshot = addButton("screen_shot", QString::fromUtf8("截图"),
                            kWindowIconSize);
    if (volumeShown) {
        mVolume = addButton("volume_up", QString::fromUtf8("音量"),
                            kWindowIconSize);
    }
    mRotate = addButton("screen_rotation_right", QString::fromUtf8("旋转屏幕"),
                        kWindowIconSize);
    mBack = addButton("back", QString::fromUtf8("返回"), kNavIconSize);
    mHome = addButton("home", QString::fromUtf8("桌面"), kNavIconSize);
    mDivider = new QFrame(this);
    mDivider->setObjectName(QStringLiteral("leanTitleBarDivider"));
    mDivider->setFixedSize(1, 16);
    mMinimize = addButton("minimize", QString::fromUtf8("最小化"), kWindowIconSize);
    mMaximize = addButton("window_maximize", QString::fromUtf8("最大化"),
                          kWindowIconSize);
    mClose = addButton("close", QString::fromUtf8("关机"), kWindowIconSize);
    mClose->setObjectName(QStringLiteral("leanClose"));
    mClose->installEventFilter(this);

    using android::lean_title_bar::Item;
    for (Item item : android::lean_title_bar::items(volumeShown)) {
        switch (item) {
            case Item::Screenshot:
                layout->addWidget(mScreenshot);
                break;
            case Item::Volume:
                layout->addWidget(mVolume);
                break;
            case Item::Rotate:
                layout->addWidget(mRotate);
                break;
            case Item::Back:
                layout->addWidget(mBack);
                break;
            case Item::Home:
                layout->addWidget(mHome);
                break;
            case Item::Divider:
                layout->addSpacing(4);
                layout->addWidget(mDivider, 0, Qt::AlignVCenter);
                layout->addSpacing(4);
                break;
            case Item::Minimize:
                layout->addWidget(mMinimize);
                break;
            case Item::Maximize:
                layout->addWidget(mMaximize);
                break;
            case Item::Close:
                layout->addWidget(mClose);
                break;
        }
    }

    mWindow->installEventFilter(this);
    updateTitle();
    updateIcon();
    updateMaximizeButton();

    // With MODAVD_THEME=system the title bar follows Windows' app mode when
    // the user changes it; Qt reads AppsUseLightTheme again then. The window's
    // border follows it on its own (EmulatorContainer).
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged,
            this, [this] { applyTheme(); });
}

void LeanTitleBar::applyTheme() {
    const bool dark = darkTheme();
    if (dark == mDark) {
        return;
    }
    mDark = dark;
    setStyleSheet(themeStyleSheet(tb::palette(mDark)));
    for (QPushButton* button : {mKeymap, mScreenshot, mVolume, mRotate, mBack, mHome,
                                mMinimize, mMaximize, mClose}) {
        if (button) {
            updateButtonIcon(button);
        }
    }
}

void LeanTitleBar::updateButtonIcon(QPushButton* button) {
    const tb::Palette& palette = tb::palette(mDark);
    // The light set's cross is dark: the red behind it wants the white one.
    const char* set = (button == mClose && mCloseHot && mClose->isEnabled())
                              ? ":/dark/"
                              : palette.iconSet;
    button->setIcon(QIcon(new DimmedWhenDisabled(
            QLatin1String(set) + button->property(kIconProperty).toString(),
            palette.disabledOpacity)));
}

QPushButton* LeanTitleBar::addButton(const char* icon,
                                     const QString& tip,
                                     int iconSize) {
    auto* button = new TitleButton(this);
    button->setFocusPolicy(Qt::NoFocus);
    button->setFlat(true);
    button->setFixedHeight(kHeight);
    button->setMinimumWidth(iconSize);
    button->setMaximumWidth(kButtonWidth);
    // The light theme's icons are drawn dark, the dark theme's light.
    button->setProperty(kIconProperty, QString::fromLatin1(icon));
    updateButtonIcon(button);
    button->setIconSize(QSize(iconSize, iconSize));
    // No hover tool tip on the title bar buttons (the icons say it); the
    // name is still there for screen readers and UI Automation.
    button->setAccessibleName(tip);
    return button;
}

int LeanTitleBar::buttonsLeft() const {
    // The first button shown; back or home may be hidden for some AVDs.
    for (QWidget* widget : {static_cast<QWidget*>(mKeymap),
                            static_cast<QWidget*>(mScreenshot),
                            static_cast<QWidget*>(mVolume),
                            static_cast<QWidget*>(mRotate),
                            static_cast<QWidget*>(mBack),
                            static_cast<QWidget*>(mHome),
                            static_cast<QWidget*>(mDivider)}) {
        if (widget && !widget->isHidden()) {
            return widget->x();
        }
    }
    return mMinimize->x();
}

void LeanTitleBar::setButtonsEnabled(bool enabled) {
    mButtonsEnabled = enabled;
    for (QPushButton* button : {mMinimize, mMaximize, mClose}) {
        button->setEnabled(enabled);
    }
    updateGuestButtons();
    if (!enabled) {
        setMaximizeButtonMouse(false, false);
    }
}

void LeanTitleBar::setBootCovered(bool covered) {
    if (mBootCovered == covered) {
        return;
    }
    mBootCovered = covered;
    // Disabled, they are greyed out by their icons (DimmedWhenDisabled) in
    // either theme (ModAVD#386).
    updateGuestButtons();
}

void LeanTitleBar::updateGuestButtons() {
    const bool enabled = mButtonsEnabled && !mBootCovered;
    if (mKeymap) mKeymap->setEnabled(enabled);
    for (QPushButton* button : {mScreenshot, mBack, mHome}) {
        button->setEnabled(enabled);
    }
    if (mVolume) {
        mVolume->setEnabled(enabled && mVolumeAvailable);
    }
    mRotate->setEnabled(enabled && mRotateAvailable);
}

void LeanTitleBar::setVolumeAvailable(bool available, const QString& reason) {
    mVolumeAvailable = available;
    if (!mVolume) {
        return;
    }
    updateGuestButtons();
    // Only a greyed-out button says why on hover.
    mVolume->setToolTip(available ? QString() : reason);
    mVolume->setAccessibleName(available ? QString::fromUtf8("音量") : reason);
}

void LeanTitleBar::setRotateAvailable(bool available, const QString& reason) {
    mRotateAvailable = available;
    updateGuestButtons();
    // As the volume button: only a greyed-out button says why on hover.
    mRotate->setToolTip(available ? QString() : reason);
    mRotate->setAccessibleName(available ? QString::fromUtf8("旋转屏幕")
                                         : reason);
}

void LeanTitleBar::showScreenshotNotice(const QString& text) {
    constexpr int kNoticeMs = 4000;
    QToolTip::showText(
            mScreenshot->mapToGlobal(QPoint(0, mScreenshot->height())), text,
            mScreenshot, QRect(), kNoticeMs);
}

void LeanTitleBar::setMaximizedQuery(std::function<bool()> query) {
    mMaximizedQuery = std::move(query);
    updateMaximizeButton();
}

void LeanTitleBar::updateMaximizeButton() {
    const bool maximized =
            mMaximizedQuery ? mMaximizedQuery() : mWindow->isMaximized();
    const bool restore = android::lean_window::maxButtonFace(maximized) ==
                         android::lean_window::MaxButtonFace::Restore;
    if (restore == mShowsRestore) {
        // addButton() gave it the maximize face.
        return;
    }
    mShowsRestore = restore;
    const QString tip = restore ? QString::fromUtf8("还原")
                                : QString::fromUtf8("最大化");
    mMaximize->setProperty(kIconProperty,
                           restore ? QStringLiteral("window_restore")
                                   : QStringLiteral("window_maximize"));
    updateButtonIcon(mMaximize);
    // Screen readers and UI Automation hear of the new name.
    mMaximize->setAccessibleName(tip);
}

void LeanTitleBar::setMaximizeButtonMouse(bool hot, bool down) {
    if (!mMaximize->isEnabled()) {
        hot = false;
        down = false;
    }
    if (hot != mMaximizeHot) {
        mMaximizeHot = hot;
        mMaximize->setProperty("leanHot", hot);
        // A style sheet reads a dynamic property only when polished again.
        mMaximize->style()->unpolish(mMaximize);
        mMaximize->style()->polish(mMaximize);
    }
    if (down != mMaximize->isDown()) {
        mMaximize->setDown(down);
    }
    mMaximize->update();
}

bool LeanTitleBar::eventFilter(QObject* watched, QEvent* event) {
    if (watched == mClose) {
        const QEvent::Type type = event->type();
        if (type == QEvent::Enter || type == QEvent::Leave ||
            type == QEvent::EnabledChange) {
            if (type != QEvent::EnabledChange) {
                mCloseHot = type == QEvent::Enter;
            }
            // White on the red hover, in the light theme too.
            updateButtonIcon(mClose);
        }
    }
    if (watched == mWindow) {
        if (event->type() == QEvent::WindowStateChange ||
            event->type() == QEvent::Resize || event->type() == QEvent::Show) {
            // Maximized or restored by the button, a double click on the
            // title bar, Win+Up / Win+Down, a drag to the top of the screen
            // or the system menu (ModAVD#185).
            updateMaximizeButton();
        }
        if (event->type() == QEvent::WindowTitleChange) {
            updateTitle();
        } else if (event->type() == QEvent::WindowIconChange ||
                   event->type() == QEvent::ApplicationWindowIconChange ||
                   event->type() == QEvent::ScreenChangeInternal) {
            // On another screen the icon is drawn for its pixel ratio.
            updateIcon();
        }
    }
    return QWidget::eventFilter(watched, event);
}

void LeanTitleBar::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateTitle();
}

void LeanTitleBar::updateTitle() {
    const QString title = mWindow->windowTitle();
    const QString shown = mTitle->fontMetrics().elidedText(
            title, Qt::ElideRight, std::max(0, mTitle->width()));
    if (mTitle->text() != shown) {
        mTitle->setText(shown);
    }
    mTitle->setToolTip(shown == title ? QString() : title);
}

void LeanTitleBar::updateIcon() {
    QIcon icon = mWindow->windowIcon();
    if (icon.isNull()) {
        icon = QApplication::windowIcon();
    }
    mIcon->setPixmap(icon.pixmap(QSize(kWindowIconSize, kWindowIconSize),
                                 devicePixelRatioF()));
}

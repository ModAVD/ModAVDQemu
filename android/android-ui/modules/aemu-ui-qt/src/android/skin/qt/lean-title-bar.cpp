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

#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QIconEngine>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPaintDevice>
#include <QPainter>
#include <QPixmap>
#include <QPoint>
#include <QPolygon>
#include <QPushButton>
#include <QRect>
#include <QResizeEvent>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QShortcut>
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
                   "#leanTitleBar QPushButton { background: %1; border: 0; }"
                   "#leanTitleBar QPushButton:hover { background: %3; }"
                   "#leanTitleBar QPushButton[leanHot=\"true\"] { background: %3; }"
                   "#leanTitleBar QPushButton:pressed { background: %4; }"
                   "#leanTitleBar QPushButton:disabled { background: %1; }"
                   "#leanTitleBar #leanClose:hover { background: %6; }"
                   "#leanTitleBar #leanClose:pressed { background: %7; }"
                   "#leanTitleBar #leanClose:disabled { background: %1; }"
                   "#leanTitleBarDivider { background: %5; border: 0; }"
                   "#leanTitleBar QWidget[leanAppChip=\"true\"] {"
                   "  border-top-left-radius: 6px; border-top-right-radius: 6px;"
                   "}"
                   "#leanTitleBar QWidget[leanAppChip=\"true\"]:hover { background: %3; }"
                   "#leanTitleBar QWidget[leanAppSelected=\"true\"],"
                   "#leanTitleBar QWidget[leanAppSelected=\"true\"]:hover { background: %4; }"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"] {"
                   "  background: transparent; color: %2; text-align: left;"
                   "  padding: 0 3px; border: 1px solid transparent; border-radius: 5px;"
                   "}"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"]:hover { background: %3; }"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"]:pressed { background: %4; }"
                   "#leanTitleBar QPushButton[leanAppBody=\"true\"]:hover,"
                   "#leanTitleBar QPushButton[leanAppBody=\"true\"]:pressed { background: transparent; }"
                   "#leanTitleBar QPushButton#leanAppTabClose:hover { background: rgba(128,128,128,45); }"
                   "#leanTitleBar QPushButton#leanAppTabClose:pressed { background: rgba(128,128,128,75); }"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"]:disabled { color: %5; }"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"]:focus { border-color: %2; }"
                   "#leanTitleBar QPushButton[leanAppIconOnly=\"true\"] { padding: 0; text-align: center; }")
            .arg(QLatin1String(p.background), QLatin1String(p.text),
                 QLatin1String(p.hover), QLatin1String(p.pressed),
                 QLatin1String(p.divider), QLatin1String(tb::kCloseHover),
                 QLatin1String(tb::kClosePressed));
}

// An icon whose disabled look is its own picture at |opacity| over the title
// bar, in either theme (ModAVD#386), instead of what the style makes of it
// from the application's palette, which follows neither theme. The rotate,
// back and home buttons are disabled while the guest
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
constexpr int kTitleLeftMargin = 10;
constexpr int kTabbedLeftMargin = 4;
constexpr int kTabTop = 4;
constexpr int kTabGap = 2;  // minimum; trade spacing for text before eliding
constexpr int kPreferredTabGap = 6;
constexpr int kDesktopTabMin = 24;
constexpr int kDesktopTabMax = 144;
constexpr int kAppTabBodyMin = 46;
constexpr int kAppTabCloseWidth = 22;
constexpr int kTabButtonInsets = 8;  // 3px padding plus 1px border on both sides
constexpr int kTabIconTextGap = 4;  // QPushButton icon-to-text spacing
constexpr int kOverflowWidth = 21;
constexpr int kCaptionGrip = 18;
constexpr int kInstanceSidePadding = 6;
constexpr int kInstanceMin = 54;

QString numericTail(const QString& name) {
    static const QRegularExpression digitsAtEnd(QStringLiteral(R"([0-9]+\z)"));
    return digitsAtEnd.match(name).captured();
}

QString shownInstanceName(const QFontMetrics& metrics, const QString& name, int width) {
    const auto elided = metrics.elidedText(name, Qt::ElideMiddle, width);
    const auto tail = numericTail(name);
    if (tail.isEmpty() || elided.endsWith(tail)) {
        return elided;
    }
    const QString ellipsis = QStringLiteral("…");
    const int room = width - metrics.horizontalAdvance(tail);
    if (room < metrics.horizontalAdvance(ellipsis)) {
        return room >= 0 ? tail : metrics.elidedText(name, Qt::ElideLeft, width);
    }
    // Qt balances middle elision by pixel width; reserve the entire tail
    // before eliding the prefix so similarly named instances remain distinct.
    const auto prefix = metrics.elidedText(name.chopped(tail.size()), Qt::ElideRight, room);
    const auto shown = (prefix.isEmpty() ? ellipsis : prefix) + tail;
    return metrics.horizontalAdvance(shown) <= width ? shown : ellipsis + tail;
}
constexpr char kAppTabsShortcut[] = "Ctrl+Alt+T";

QWidget* makeAppTabChip(QWidget* parent) {
    auto* chip = new QWidget(parent);
    chip->setAttribute(Qt::WA_StyledBackground);
    chip->setAttribute(Qt::WA_Hover);
    chip->setProperty("leanAppChip", true);
    return chip;
}

class AppTabButton final : public QPushButton {
public:
    using QPushButton::QPushButton;

protected:
    // Only a fresh Android task snapshot may change the checked/active state.
    void nextCheckState() override {}
};

QString literalMenuText(QString title) {
    return title.replace(QLatin1Char('&'), QStringLiteral("&&"));
}

QString appTabToolTip(const QString& title) {
    // Titles come from the guest; don't interpret them as HTML.
    return QStringLiteral("<qt>%1</qt>").arg(title.toHtmlEscaped());
}

int tabLabelChrome(const QPushButton* button) {
    return kTabButtonInsets + (button->icon().isNull()
            ? 0 : button->iconSize().width() + kTabIconTextGap);
}

int tabLabelWidth(const QPushButton* button, const QString& title) {
    return tabLabelChrome(button) + button->fontMetrics().horizontalAdvance(title);
}

void setTabLabel(QPushButton* button, const QString& title, int width) {
    const int space = std::max(0, width - tabLabelChrome(button));
    const auto label = space >= button->fontMetrics().horizontalAdvance(title)
            ? title : button->fontMetrics().elidedText(title, Qt::ElideRight, space);
    button->setText(literalMenuText(label));
}

void setTabSelected(QWidget* chip, QPushButton* button, bool selected) {
    if (chip->property("leanAppSelected").toBool() == selected) {
        return;
    }
    chip->setProperty("leanAppSelected", selected);
    chip->style()->unpolish(chip);
    chip->style()->polish(chip);
    chip->update();
    button->setChecked(selected);
}

QIcon appTabGlyph(bool dark, bool overflow) {
    // Vector strokes into a high-DPI pixmap, in the current window palette.
    QPixmap pixmap(32, 32);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor color(QLatin1String(tb::palette(dark).text));
    if (overflow) {
        painter.setPen(QPen(color, 3, Qt::SolidLine, Qt::RoundCap,
                            Qt::RoundJoin));
        painter.drawPolyline(QPolygon({QPoint(9, 13), QPoint(16, 20),
                                       QPoint(23, 13)}));
    } else {
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        for (int y : {6, 18}) {
            for (int x : {6, 18}) {
                painter.drawRoundedRect(x, y, 8, 8, 2, 2);
            }
        }
    }
    painter.end();
    pixmap.setDevicePixelRatio(2.0);
    return QIcon(pixmap);
}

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
    layout->setContentsMargins(kTitleLeftMargin, 0, 0, 0);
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

    // The volume icon is drawn at the window buttons' size, as on the side
    // toolbar.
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

void LeanTitleBar::enableAppTabs() {
    if (mTitleArea) {
        return;
    }
    auto* layout = qobject_cast<QHBoxLayout*>(this->layout());
    delete layout->takeAt(1);  // the space between the original icon and title
    layout->removeWidget(mIcon);
    mIcon->hide();

    mTitleArea = new QWidget(this);
    mTitleArea->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mTitleArea->installEventFilter(this);
    layout->insertWidget(0, mTitleArea, 1);
    layout->removeWidget(mTitle);
    mTitle->setParent(mTitleArea);
    mTitle->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    mTitle->setObjectName(QStringLiteral("leanInstanceName"));
    mTitle->show();

    mAppTabControls = new QWidget(mTitleArea);
    mAppTabControls->setAccessibleName(tr("应用标签"));
    auto* desktopChip = makeAppTabChip(mAppTabControls);
    mDesktopTab = addAppTabButton(desktopChip, true);
    mDesktopTab->setObjectName(QStringLiteral("leanDesktopTab"));
    connect(mDesktopTab, &QPushButton::clicked, this,
            [this] { activateAppTab({}); });

    mAppTabFallback = appTabGlyph(mDark, false);
    mAppTabsOverflow = addAppTabButton(mAppTabControls, false);
    mAppTabsOverflow->setObjectName(QStringLiteral("leanAppTabsOverflow"));
    mAppTabsOverflow->setProperty("leanAppIconOnly", true);
    mAppTabsOverflow->setIcon(appTabGlyph(mDark, true));
    mAppTabsOverflow->setAccessibleName(tr("更多应用"));
    mAppTabsOverflow->setToolTip(tr("更多应用"));
    mAppTabsOverflow->hide();
    mAppTabsMenu = new QMenu(mAppTabsOverflow);
    mCloseAppTabsMenu = new QMenu(tr("关闭应用"), mAppTabsMenu);
    connect(mAppTabsOverflow, &QPushButton::clicked, this,
            &LeanTitleBar::showAppTabOverflow);
    mAppTabShortcut = new QShortcut(QKeySequence(
            QLatin1String(kAppTabsShortcut)), this);
    connect(mAppTabShortcut, &QShortcut::activated, this,
            &LeanTitleBar::focusAppTabs);

    for (auto* button : {mKeymap, mVolume, mRotate, mBack, mHome}) {
        if (button) {
            button->installEventFilter(this);
        }
    }
    // The fixed desktop control uses the existing Home mapping.
    // Desktop already replaces the Home control, and the visible instance
    // name separates the strip from window controls without a divider.
    mDesktopAvailable = !mHome->isHidden();
    mHome->hide();
    const int divider = layout->indexOf(mDivider);
    if (divider > 0) {
        if (auto* after = layout->itemAt(divider + 1); after && after->spacerItem()) {
            delete layout->takeAt(divider + 1);
        }
        if (auto* before = layout->itemAt(divider - 1); before && before->spacerItem()) {
            delete layout->takeAt(divider - 1);
        }
    }
    mDivider->hide();
    layout->setContentsMargins(kTabbedLeftMargin, 0, 0, 0);
    mTitleArea->show();
    updateTitle();
    updateIcon();
    setAppTabs({}, {});
}

void LeanTitleBar::applyTheme() {
    const bool dark = darkTheme();
    if (dark == mDark) {
        return;
    }
    mDark = dark;
    setStyleSheet(themeStyleSheet(tb::palette(mDark)));
    if (mTitleArea) {
        mAppTabFallback = appTabGlyph(mDark, false);
        mAppTabsOverflow->setIcon(appTabGlyph(mDark, true));
        updateIcon();
        for (const auto& tab : mAppTabs) {
            auto& item = mAppTabWidgets[tab.id];
            if (tab.icon.isNull()) {
                item.activate->setIcon(mAppTabFallback);
            }
            updateButtonIcon(item.close);
        }
    }
    for (QPushButton* button : {mKeymap, mVolume, mRotate, mBack, mHome,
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

QPushButton* LeanTitleBar::addAppTabButton(QWidget* parent, bool checkable) {
    auto* button = new AppTabButton(parent);
    button->setProperty("leanAppControl", true);
    button->setProperty("leanAppBody", checkable);
    // Mouse clicks should not take the guest's keyboard focus. The independent
    // host shortcut enters the tab strip without intercepting the guest's Tab.
    button->setFocusPolicy(Qt::NoFocus);
    button->setCheckable(checkable);
    button->setFlat(true);
    button->setAutoDefault(false);
    button->setIconSize(QSize(kWindowIconSize, kWindowIconSize));
    button->installEventFilter(this);
    return button;
}

void LeanTitleBar::setAppTabs(const QList<AppTab>& tabs,
                             const QString& activeId) {
    if (!mTitleArea) {
        return;
    }
    QSet<QString> seen;
    mAppTabs.clear();
    for (const AppTab& tab : tabs) {
        if (tab.id.isEmpty() || seen.contains(tab.id)) {
            continue;
        }
        seen.insert(tab.id);
        mAppTabs.push_back(tab);
    }

    bool restoreFocus = false;
    for (auto it = mAppTabWidgets.begin(); it != mAppTabWidgets.end();) {
        if (!seen.contains(it.key())) {
            const auto* focused = QApplication::focusWidget();
            restoreFocus |= focused && it->chip->isAncestorOf(focused);
            it->chip->hide();
            it->chip->deleteLater();
            it = mAppTabWidgets.erase(it);
        } else {
            ++it;
        }
    }

    mActiveAppTabId = activeId;
    for (const AppTab& tab : mAppTabs) {
        auto found = mAppTabWidgets.find(tab.id);
        if (found == mAppTabWidgets.end()) {
            AppTabWidgets item;
            item.chip = makeAppTabChip(mAppTabControls);
            item.activate = addAppTabButton(item.chip, true);
            item.activate->setObjectName(QStringLiteral("leanAppTab"));
            item.close = addAppTabButton(item.chip, false);
            item.close->setObjectName(QStringLiteral("leanAppTabClose"));
            item.close->setProperty("leanAppIconOnly", true);
            item.close->setProperty(kIconProperty, QStringLiteral("close"));
            item.close->setIconSize(QSize(12, 12));
            updateButtonIcon(item.close);
            connect(item.activate, &QPushButton::clicked, this,
                    [this, id = tab.id] { activateAppTab(id); });
            connect(item.close, &QPushButton::clicked, this,
                    [this, id = tab.id] { closeAppTab(id); });
            found = mAppTabWidgets.insert(tab.id, item);
        }
        auto& item = found.value();
        const QIcon icon = tab.icon.isNull() ? mAppTabFallback : tab.icon;
        if (item.activate->icon().cacheKey() != icon.cacheKey()) {
            item.activate->setIcon(icon);
        }
        const QString title = tab.title.isEmpty() ? tr("应用") : tab.title;
        item.activate->setAccessibleName(title);
        item.activate->setToolTip(appTabToolTip(title));
        const QString close = tr("关闭 %1").arg(title);
        item.close->setAccessibleName(close);
        item.close->setToolTip(appTabToolTip(close));
        item.close->setVisible(tab.closeable);
        setTabSelected(item.chip, item.activate, tab.id == activeId);
    }
    setTabSelected(mDesktopTab->parentWidget(), mDesktopTab, activeId.isEmpty());
    updateAppTabRoom();
    layoutAppTabs();
    if (restoreFocus) {
        focusAppTabs();
    }
}

void LeanTitleBar::setAppTabsEnabled(bool enabled) {
    if (mAppTabsEnabled == enabled) {
        return;
    }
    mAppTabsEnabled = enabled;
    updateAppTabAvailability();
}

void LeanTitleBar::updateAppTabAvailability() {
    if (!mTitleArea) {
        return;
    }
    const bool guestReady = mButtonsEnabled && !mBootCovered;
    mDesktopTab->setEnabled(guestReady && mDesktopAvailable && mHome->isEnabled());
    mAppTabShortcut->setEnabled(guestReady);
    mAppTabsOverflow->setEnabled(guestReady && mAppTabsEnabled);
    for (auto& item : mAppTabWidgets) {
        item.chip->setEnabled(guestReady && mAppTabsEnabled);
    }
    if (!guestReady || !mAppTabsEnabled) {
        mAppTabsMenu->hide();
    }
}

void LeanTitleBar::updateAppTabRoom() {
    if (!mTitleArea || !mMinimize) {
        return;
    }
    // The right side already supports shrinking each control to its icon.
    // Reserve room for the tabs on portrait windows, but never increase the
    // emulator's minimum size or consume any of those buttons' minimum widths.
    int rightMinimum = 0;
    for (const auto* button : {mKeymap, mVolume, mRotate, mBack, mHome,
                               mMinimize, mMaximize, mClose}) {
        if (button && !button->isHidden()) {
            rightMinimum += button->minimumWidth();
        }
    }
    const int room = std::max(0, width() - kTabbedLeftMargin - rightMinimum);
    mTitleArea->setMinimumWidth(std::min(room, mAppTabs.isEmpty() ? 96 : 170));
}

void LeanTitleBar::layoutAppTabs() {
    if (!mTitleArea || !mAppTabControls || !mAppTabsOverflow) {
        return;
    }
    const int area = mTitleArea->width();
    QWidget* focused = QApplication::focusWidget();
    const bool ownedFocus = focused && mAppTabControls->isAncestorOf(focused);
    const int stripHeight = kHeight - kTabTop;
    const int minInteractive = kDesktopTabMin +
                               (mAppTabs.isEmpty() ? 0 : kTabGap + kOverflowWidth);
    const auto nameMetrics = mTitle->fontMetrics();
    const int nameWidth = nameMetrics.horizontalAdvance(mInstanceTitle);
    const auto tail = numericTail(mInstanceTitle);
    const int tailWidth = nameMetrics.horizontalAdvance(QStringLiteral("…") + tail);
    const int namePadding = area < 130 ? 2 : kInstanceSidePadding;
    const int preferredName = std::min(nameWidth, std::max(kInstanceMin, tailWidth)) +
                              2 * namePadding;
    const int nameReserve = nameWidth > 0
            ? std::min(std::max(0, area - minInteractive), preferredName)
            : std::clamp(area - minInteractive, 0, kCaptionGrip);
    // The name is itself a native caption. Keep a visible part of it before
    // offering the remaining space to the current task and then other tasks.
    const int available = area - nameReserve;
    const auto minimum = [](const AppTab& tab) {
        return kAppTabBodyMin + (tab.closeable ? kAppTabCloseWidth : 0);
    };
    const auto ideal = [&](const AppTab& tab) {
        const auto* button = mAppTabWidgets.value(tab.id).activate;
        const auto title = tab.title.isEmpty() ? tr("应用") : tab.title;
        return std::max(minimum(tab), tabLabelWidth(button, title) +
                (tab.closeable ? kAppTabCloseWidth : 0));
    };
    int allMinimum = 0;
    for (const auto& tab : mAppTabs) {
        allMinimum += kTabGap + minimum(tab);
    }
    const bool needsOverflow = kDesktopTabMin + allMinimum > available &&
                               !mAppTabs.isEmpty();
    const int tabBudget = std::max(0, available -
                (needsOverflow ? kTabGap + kOverflowWidth : 0));
    const int homeIdeal = std::clamp(tabLabelWidth(mDesktopTab, tr("桌面")),
                                     kDesktopTabMin, kDesktopTabMax);
    const AppTab* active = nullptr;
    for (const auto& tab : mAppTabs) {
        if (tab.id == mActiveAppTabId) {
            active = &tab;
            break;
        }
    }
    // Keep the fixed desktop label when there is room for it and at
    // least one app; otherwise preserve the overflow and desktop icons.
    const int appReserve = mAppTabs.isEmpty() ? 0 : needsOverflow
            ? kTabGap + minimum(active ? *active : mAppTabs.front()) : allMinimum;
    int homeWidth = std::min(tabBudget, std::clamp(tabBudget - appReserve,
                                                  kDesktopTabMin, homeIdeal));
    int remaining = tabBudget - homeWidth;
    QSet<QString> visible;
    const auto tryShow = [&](const AppTab& tab) {
        if (!visible.contains(tab.id) && remaining >= kTabGap + minimum(tab)) {
            remaining -= kTabGap + minimum(tab);
            visible.insert(tab.id);
        }
    };
    if (active) {
        tryShow(*active);
    }
    for (const auto& tab : mAppTabs) {
        tryShow(tab);
    }

    // Give every visible app its full natural width whenever it fits. When
    // space is tight, share the extra pixels, redistributing anything that
    // short titles do not need to the other tabs regardless of tab order.
    QList<std::pair<int, QString>> extraWidths;
    int allExtra = 0;
    for (const auto& tab : mAppTabs) {
        if (visible.contains(tab.id)) {
            const int extra = ideal(tab) - minimum(tab);
            extraWidths.push_back({extra, tab.id});
            allExtra += extra;
        }
    }
    const int homeExtra = std::min(homeIdeal - homeWidth,
                                   std::max(0, remaining - allExtra));
    homeWidth += homeExtra;
    remaining -= homeExtra;
    // Home, app and overflow boundaries get the same breathing room. Only
    // spend pixels left over after visible labels and close buttons fit.
    const int boundaries = static_cast<int>(visible.size()) + (needsOverflow ? 1 : 0);
    const int extraGap = boundaries == 0 ? 0 : std::min(kPreferredTabGap - kTabGap,
            std::max(0, remaining - allExtra) / boundaries);
    const int gap = kTabGap + extraGap;
    remaining -= extraGap * boundaries;
    std::stable_sort(extraWidths.begin(), extraWidths.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    QHash<QString, int> appExtra;
    int visibleRemaining = static_cast<int>(extraWidths.size());
    for (const auto& [desired, id] : extraWidths) {
        const int given = std::min(desired, remaining / visibleRemaining);
        appExtra.insert(id, given);
        remaining -= given;
        --visibleRemaining;
    }

    QWidget* desktopChip = mDesktopTab->parentWidget();
    desktopChip->setGeometry(0, 0, homeWidth, stripHeight);
    mDesktopTab->setGeometry(0, 0, homeWidth, stripHeight);
    setTabLabel(mDesktopTab, tr("桌面"), homeWidth);
    desktopChip->setVisible(homeWidth > 0);
    int x = homeWidth;
    mOverflowAppTabs.clear();
    for (const auto& tab : mAppTabs) {
        auto& item = mAppTabWidgets[tab.id];
        if (!visible.contains(tab.id)) {
            item.chip->hide();
            mOverflowAppTabs.push_back(tab.id);
            continue;
        }
        const int tabWidth = minimum(tab) + appExtra.value(tab.id);
        const int closeWidth = tab.closeable ? kAppTabCloseWidth : 0;
        const int bodyWidth = tabWidth - closeWidth;
        x += gap;
        item.chip->setGeometry(x, 0, tabWidth, stripHeight);
        item.activate->setGeometry(0, 0, bodyWidth, stripHeight);
        item.close->setGeometry(bodyWidth, 0, closeWidth, stripHeight);
        setTabLabel(item.activate, tab.title.isEmpty() ? tr("应用") : tab.title,
                    bodyWidth);
        item.chip->show();
        x += tabWidth;
    }
    const bool showOverflow = !mOverflowAppTabs.isEmpty() &&
                              available >= kOverflowWidth;
    if (showOverflow) {
        if (x > 0) {
            x += gap;
        }
        mAppTabsOverflow->setGeometry(x, 0, kOverflowWidth, stripHeight);
        x += kOverflowWidth;
    }
    mAppTabsOverflow->setVisible(showOverflow);
    if (!showOverflow) {
        mAppTabsMenu->hide();
    }
    mAppTabControls->setGeometry(0, kTabTop, x, stripHeight);
    const int titleLeft = std::min(area, x + namePadding);
    const int titleWidth = std::max(0, area - titleLeft - namePadding);
    mTitle->setGeometry(titleLeft, 0, titleWidth, kHeight);
    const auto shown = shownInstanceName(nameMetrics, mInstanceTitle, titleWidth);
    mTitle->setText(shown);
    mTitle->setToolTip(shown == mInstanceTitle ? QString()
                                             : appTabToolTip(mInstanceTitle));
    updateAppTabAvailability();
    if (ownedFocus && (!focused->isVisibleTo(this) || !focused->isEnabled())) {
        focusAppTabs();
    }
}

QRect LeanTitleBar::appTabClientRect() const {
    if (!mAppTabControls || !mAppTabControls->isVisibleTo(this)) {
        return {};
    }
    return mAppTabControls->geometry().translated(mTitleArea->pos());
}

void LeanTitleBar::activateAppTab(const QString& id) {
    if (mButtonsEnabled && !mBootCovered &&
        (id.isEmpty() ? mDesktopTab->isEnabled()
                      : mAppTabsEnabled && mAppTabWidgets.contains(id))) {
        emit appTabActivated(id);
    }
}

void LeanTitleBar::closeAppTab(const QString& id) {
    const auto found = mAppTabWidgets.constFind(id);
    if (mButtonsEnabled && !mBootCovered && mAppTabsEnabled &&
        found != mAppTabWidgets.cend() && !found->close->isHidden()) {
        emit appTabClosed(id);
    }
}

void LeanTitleBar::showAppTabOverflow() {
    if (!mAppTabsOverflow->isEnabled() || mOverflowAppTabs.isEmpty()) {
        return;
    }
    mAppTabsMenu->clear();
    mCloseAppTabsMenu->clear();
    for (const auto& tab : mAppTabs) {
        if (!mOverflowAppTabs.contains(tab.id)) {
            continue;
        }
        const QString text = literalMenuText(tab.title.isEmpty() ? tr("应用") : tab.title);
        const QIcon icon = tab.icon.isNull() ? mAppTabFallback : tab.icon;
        auto* action = mAppTabsMenu->addAction(icon, text, this,
                        [this, id = tab.id] { activateAppTab(id); });
        if (tab.id == mActiveAppTabId) {
            action->setCheckable(true);
            action->setChecked(true);
        }
    }
    for (const auto& tab : mAppTabs) {
        if (!tab.closeable || !mOverflowAppTabs.contains(tab.id)) {
            continue;
        }
        mCloseAppTabsMenu->addAction(
                literalMenuText(tab.title.isEmpty() ? tr("应用") : tab.title),
                this, [this, id = tab.id] { closeAppTab(id); });
    }
    if (!mCloseAppTabsMenu->isEmpty()) {
        mAppTabsMenu->addSeparator();
        mAppTabsMenu->addMenu(mCloseAppTabsMenu);
    }
    mAppTabsMenu->popup(mAppTabsOverflow->mapToGlobal(
            QPoint(0, mAppTabsOverflow->height())));
}

QList<QPushButton*> LeanTitleBar::appTabFocusOrder() const {
    QList<QPushButton*> order;
    order.push_back(mDesktopTab);
    for (const auto& tab : mAppTabs) {
        const auto item = mAppTabWidgets.value(tab.id);
        order.push_back(item.activate);
        order.push_back(item.close);
    }
    order.push_back(mAppTabsOverflow);
    order.removeIf([this](QPushButton* button) {
        return !button || !button->isVisibleTo(this) || !button->isEnabled();
    });
    return order;
}

void LeanTitleBar::focusAppTabs() {
    const auto order = appTabFocusOrder();
    const auto active = mAppTabWidgets.value(mActiveAppTabId).activate;
    if (active && order.contains(active)) {
        active->setFocus(Qt::ShortcutFocusReason);
    } else if (!order.isEmpty()) {
        order.front()->setFocus(Qt::ShortcutFocusReason);
    } else {
        mWindow->setFocus(Qt::ShortcutFocusReason);
    }
}

int LeanTitleBar::buttonsLeft() const {
    // The first button shown; back or home may be hidden for some AVDs.
    for (QWidget* widget : {static_cast<QWidget*>(mKeymap),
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
    for (QPushButton* button : {mBack, mHome}) {
        button->setEnabled(enabled);
    }
    if (mVolume) {
        mVolume->setEnabled(enabled && mVolumeAvailable);
    }
    mRotate->setEnabled(enabled && mRotateAvailable);
    updateAppTabAvailability();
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
    if (watched == mTitleArea && event->type() == QEvent::Resize && mClose) {
        layoutAppTabs();
    }
    if ((watched == mKeymap || watched == mVolume || watched == mRotate ||
         watched == mBack || watched == mHome) &&
        (event->type() == QEvent::Hide || event->type() == QEvent::Show)) {
        updateAppTabRoom();
        updateAppTabAvailability();
    }
    if (mTitleArea && event->type() == QEvent::KeyPress &&
        watched->property("leanAppControl").toBool()) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Escape ||
            (key->key() == Qt::Key_T && key->modifiers() ==
                     (Qt::ControlModifier | Qt::AltModifier))) {
            mWindow->setFocus(Qt::ShortcutFocusReason);
            return true;
        }
        const auto order = appTabFocusOrder();
        const auto current = order.indexOf(static_cast<QPushButton*>(watched));
        if (current >= 0) {
            switch (key->key()) {
                case Qt::Key_Tab:
                case Qt::Key_Backtab:
                case Qt::Key_Left:
                case Qt::Key_Right: {
                    const bool backwards = key->key() == Qt::Key_Left ||
                                           key->key() == Qt::Key_Backtab ||
                                           key->modifiers().testFlag(Qt::ShiftModifier);
                    const auto next = (current + order.size() + (backwards ? -1 : 1)) %
                                      order.size();
                    order[next]->setFocus(backwards ? Qt::BacktabFocusReason
                                                    : Qt::TabFocusReason);
                    return true;
                }
                case Qt::Key_Return:
                case Qt::Key_Enter:
                    if (!key->isAutoRepeat()) {
                        order[current]->click();
                    }
                    return true;
                default:
                    break;
            }
        }
    }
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
    if (mTitleArea) {
        updateAppTabRoom();
        layoutAppTabs();
    } else {
        updateTitle();
    }
}

void LeanTitleBar::updateTitle() {
    if (!mTitleArea) {
        const QString title = mWindow->windowTitle();
        const QString shown = mTitle->fontMetrics().elidedText(
                title, Qt::ElideRight, std::max(0, mTitle->width()));
        if (mTitle->text() != shown) {
            mTitle->setText(shown);
        }
        mTitle->setToolTip(shown == title ? QString() : title);
        return;
    }
    mInstanceTitle = mWindow->windowTitle();
    mTitle->setAccessibleName(mInstanceTitle);
    const auto& deviceTitle = mInstanceTitle;
    const auto name = deviceTitle.isEmpty()
            ? tr("桌面") : tr("桌面：%1").arg(deviceTitle);
    mDesktopTab->setAccessibleName(name);
    mDesktopTab->setToolTip(appTabToolTip(
            QStringLiteral("%1 (%2)").arg(name, QLatin1String(kAppTabsShortcut))));
    layoutAppTabs();
}

void LeanTitleBar::updateIcon() {
    QIcon icon = mWindow->windowIcon();
    if (icon.isNull()) {
        icon = QApplication::windowIcon();
    }
    if (!mTitleArea) {
        mIcon->setPixmap(icon.pixmap(QSize(kWindowIconSize, kWindowIconSize),
                                     devicePixelRatioF()));
        return;
    }
    if (icon.isNull()) {
        icon = QIcon(QLatin1String(tb::palette(mDark).iconSet) + QStringLiteral("home"));
    }
    mDesktopTab->setIcon(icon);
    layoutAppTabs();
}

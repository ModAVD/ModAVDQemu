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
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QIconEngine>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPaintDevice>
#include <QPainter>
#include <QPainterPath>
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
#include <QStyleOption>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <utility>

#include "android/lean-title-bar-logic.h"
#include "android/skin/qt/modavd-keymap-editor.h"
#include "android/lean-window-frame.h"

namespace {

namespace tb = android::lean_title_bar;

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
                   "#leanTitleBar #leanTabSeparator { background: %5; border: 0; }"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"] {"
                   "  background: transparent; color: %2; text-align: left;"
                   "  padding: 0 7px; border: 1px solid transparent; border-radius: 5px;"
                   "}"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"]:hover { background: %3; }"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"]:pressed { background: %4; }"
                   "#leanTitleBar QPushButton[leanAppBody=\"true\"]:hover,"
                   "#leanTitleBar QPushButton[leanAppBody=\"true\"]:pressed { background: transparent; }"
                   "#leanTitleBar QPushButton#leanAppTabClose:hover { background: rgba(128,128,128,45); }"
                   "#leanTitleBar QPushButton#leanAppTabClose:pressed { background: rgba(128,128,128,75); }"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"]:disabled { color: %5; }"
                   "#leanTitleBar QPushButton[leanAppControl=\"true\"]:focus { border-color: %2; }"
                   "#leanTitleBar QPushButton[leanAppCompact=\"true\"] { padding: 0 3px; }"
                   "#leanTitleBar QPushButton[leanAppIconOnly=\"true\"] { padding: 0; text-align: center; }")
            .arg(QLatin1String(p.background), QLatin1String(p.text),
                 QLatin1String(p.hover), QLatin1String(p.pressed),
                 QLatin1String(p.divider), QLatin1String(tb::kCloseHover),
                 QLatin1String(tb::kClosePressed));
}

QFont enlargedInstanceFont(QFont font) {
    if (font.pointSizeF() > 0) {
        font.setPointSizeF(font.pointSizeF() + 2.0);
    } else if (font.pixelSize() > 0) {
        font.setPixelSize(font.pixelSize() + 3);
    }
    return font;
}

qreal captionLuminance(const QColor& color) {
    const auto linear = [](qreal channel) {
        return channel <= 0.04045 ? channel / 12.92
                                  : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) +
           0.0722 * linear(color.blueF());
}

// A caption is not a guest action. The enclosing toolbar is temporarily
// disabled by the boot path, but the instance identity must remain readable.
class InstanceCaption final : public QLabel {
public:
    using QLabel::QLabel;

    void setCaptionTheme(QWidget* surface, const tb::Palette& palette) {
        mSurface = surface;
        mBackdrop = QColor(QLatin1String(palette.background));
        mPreferredText = QColor(QLatin1String(palette.text));
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        if (!mSurface) {
            QLabel::paintEvent(event);  // Classic never opts in.
            return;
        }

        // Resolve the same effective widget background that Qt paints for
        // the caption, rather than guessing from the Windows app theme.
        QImage sample(3, 3, QImage::Format_RGB32);
        sample.fill(mBackdrop);
        {
            QPainter sampler(&sample);
            QStyleOption option;
            option.initFrom(mSurface);
            option.rect = sample.rect();
            mSurface->style()->drawPrimitive(QStyle::PE_Widget, &option,
                                             &sampler, mSurface);
        }
        const qreal background = captionLuminance(sample.pixelColor(1, 1));
        const qreal preferred = captionLuminance(mPreferredText);
        const qreal contrast = (std::max(background, preferred) + 0.05) /
                               (std::min(background, preferred) + 0.05);
        const qreal whiteContrast = 1.05 / (background + 0.05);
        const qreal blackContrast = (background + 0.05) / 0.05;
        const QColor textColor = contrast >= 4.5 ? mPreferredText :
                (whiteContrast >= blackContrast ? Qt::white : Qt::black);
        QPainter painter(this);
        painter.setFont(font());
        painter.setPen(textColor);
        painter.drawText(contentsRect(), int(alignment()) | Qt::TextSingleLine,
                         text());
    }

private:
    QWidget* mSurface = nullptr;
    QColor mBackdrop;
    QColor mPreferredText;
};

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
constexpr int kTabGap = 4;
constexpr int kTabTopRadius = 9;
constexpr int kTabFootWidth = 14;
constexpr int kTabFootHeight = 10;
constexpr int kTabMinWidth = 72;
constexpr int kTabTightWidth = 52;
constexpr int kTabPreferredWidth = 210;
constexpr int kAppTabCloseWidth = 22;
constexpr int kAppTabCloseInset = 5;
constexpr int kTabButtonInsets = 16;  // 7px padding plus 1px border on both sides
constexpr int kTabIconTextGap = 4;    // QPushButton icon-to-text spacing
constexpr int kOverflowWidth = 21;
constexpr int kCaptionGrip = 18;

QString numericTail(const QString& name) {
    static const QRegularExpression digitsAtEnd(QStringLiteral(R"([0-9]+\z)"));
    return digitsAtEnd.match(name).captured();
}

constexpr char kAppTabsShortcut[] = "Ctrl+Alt+T";

// Paint the entire strip in one place so the active tab's curved feet can
// extend beyond its square hit rectangle, without changing button geometry.
class AppTabStrip final : public QWidget {
public:
    explicit AppTabStrip(QWidget* parent, bool dark) : QWidget(parent), mDark(dark) {}

    void setDark(bool dark) {
        mDark = dark;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto& colors = tb::palette(mDark);
        QWidget* active = nullptr;
        for (auto* child : children()) {
            auto* chip = qobject_cast<QWidget*>(child);
            if (!chip || chip->isHidden() || !chip->property("leanAppChip").toBool()) {
                continue;
            }
            if (chip->property("leanAppSelected").toBool()) {
                active = chip;
            } else if (chip->underMouse() && chip->isEnabled()) {
                const QRectF r(chip->geometry());
                QPainterPath hover;
                hover.addRoundedRect(r.adjusted(0, 0, 0, kTabTopRadius),
                                     kTabTopRadius, kTabTopRadius);
                painter.fillPath(hover, QColor(QLatin1String(colors.hover)));
            }
        }
        if (!active) {
            return;
        }
        const QRectF r(active->geometry());
        const qreal l = r.left(), t = r.top(), right = r.right(), bottom = r.bottom();
        const qreal topRadius = std::min<qreal>(kTabTopRadius, r.width() / 2);
        const qreal footWidth = std::min<qreal>(kTabFootWidth, r.width() / 2);
        const qreal footHeight = std::min<qreal>(kTabFootHeight, r.height() - topRadius);
        QPainterPath path;
        path.moveTo(l - footWidth, bottom);
        path.cubicTo(l - footWidth * 0.42, bottom,
                     l, bottom - footHeight * 0.35, l, bottom - footHeight);
        path.lineTo(l, t + topRadius);
        path.quadTo(l, t, l + topRadius, t);
        path.lineTo(right - topRadius, t);
        path.quadTo(right, t, right, t + topRadius);
        path.lineTo(right, bottom - footHeight);
        path.cubicTo(right, bottom - footHeight * 0.35,
                     right + footWidth * 0.42, bottom, right + footWidth, bottom);
        path.closeSubpath();
        const QColor pressed(QLatin1String(colors.pressed));
        const QColor divider(QLatin1String(colors.divider));
        const auto tint = [](int a, int b) { return (2 * a + 3 * b) / 5; };
        painter.fillPath(path, QColor(tint(pressed.red(), divider.red()),
                tint(pressed.green(), divider.green()),
                tint(pressed.blue(), divider.blue())));
    }

private:
    bool mDark;
};

class AppTabChip final : public QWidget {
public:
    explicit AppTabChip(QWidget* parent) : QWidget(parent) {
        setAttribute(Qt::WA_Hover);
    }

protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::Enter || event->type() == QEvent::Leave) {
            parentWidget()->update();
        }
        return QWidget::event(event);
    }
};

QWidget* makeAppTabChip(QWidget* parent) {
    auto* chip = new AppTabChip(parent);
    chip->setProperty("leanAppChip", true);
    auto* separator = new QFrame(chip);
    separator->setObjectName(QStringLiteral("leanTabSeparator"));
    separator->setAttribute(Qt::WA_TransparentForMouseEvents);
    separator->hide();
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
    const int insets = button->property("leanAppCompact").toBool() ? 8 : kTabButtonInsets;
    return insets + (button->icon().isNull()
            ? 0 : button->iconSize().width() + kTabIconTextGap);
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
    chip->parentWidget()->update();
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

// The tool tip and accessible name of a button that may be unusable.
void describeAvailability(QPushButton* button, const QString& name,
                          const QString& reason) {
    const QString tip = reason.isEmpty()
                                ? QString()
                                : name + leanText(": ", "：") + reason;
    button->setToolTip(tip);
    button->setAccessibleName(tip.isEmpty() ? name : tip);
}

}  // namespace

bool leanChinese() {
    static const bool isChinese = [] {
        const QString named = qEnvironmentVariable("MODAVD_LANG").trimmed();
        if (named.isEmpty() || named == QLatin1String("auto")) {
            return QLocale::system().language() == QLocale::Chinese;
        }
        return named.startsWith(QLatin1String("zh"), Qt::CaseInsensitive);
    }();
    return isChinese;
}

QString leanText(const char* english, const char* chinese) {
    return QString::fromUtf8(leanChinese() ? chinese : english);
}

QString leanInstanceName(const QFontMetrics& metrics, const QString& name, int width) {
    if (width >= metrics.horizontalAdvance(name)) {
        return name;
    }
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

// static
bool LeanTitleBar::darkTheme() {
    // The manager passes its theme to the emulator it starts (ModAVD#386).
    const QByteArray value = qgetenv("MODAVD_THEME");
    const tb::Theme theme =
            tb::themeFromEnv(value.isNull() ? nullptr : value.constData());
    return tb::themeIsDark(theme,
                           theme == tb::Theme::System ? systemAppsLight() : true);
}

LeanTitleBar::LeanTitleBar(QWidget* window, OwnButtons)
    : QWidget(window), mWindow(window), mDark(darkTheme()) {
    setObjectName(QStringLiteral("leanTitleBar"));
    setFocusPolicy(Qt::NoFocus);
}

LeanTitleBar::LeanTitleBar(QWidget* window, bool volumeShown, bool keymapShown)
    : LeanTitleBar(window, OwnButtons()) {
    setAttribute(Qt::WA_StyledBackground);
    setStyleSheet(themeStyleSheet(tb::palette(mDark)));
    setFixedHeight(kHeight);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(kTitleLeftMargin, 0, 0, 0);
    layout->setSpacing(0);

    mIcon = new QLabel(this);
    mIcon->setFixedSize(kWindowIconSize, kWindowIconSize);
    layout->addWidget(mIcon, 0, Qt::AlignVCenter);
    layout->addSpacing(8);

    mTitle = new InstanceCaption(this);
    mTitle->setMinimumWidth(0);
    mTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mTitle->setTextFormat(Qt::PlainText);
    layout->addWidget(mTitle, 1, Qt::AlignVCenter);

    if (keymapShown) {
        mKeymap = addButton("keyboard", modavdKeymapEditorTitle(), kWindowIconSize);
        mKeymap->setObjectName(QStringLiteral("modavdKeymapButton"));
        layout->addWidget(mKeymap);
        mKeymapStop = addButton("stop", modavdKeymapStopTitle(false), kWindowIconSize);
        mKeymapStop->setObjectName(QStringLiteral("modavdKeymapStopButton"));
        mKeymapStop->hide();
        layout->addWidget(mKeymapStop);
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

    watchWindow();
}

void LeanTitleBar::watchWindow() {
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
    // The ordinary caption takes over while booting and while there are no apps.
    mIcon->setParent(mTitleArea);
    mTitle->setParent(mTitleArea);
    mIcon->setAttribute(Qt::WA_TransparentForMouseEvents);
    mTitle->setAttribute(Qt::WA_TransparentForMouseEvents);
    mTitle->setObjectName(QStringLiteral("leanInstanceCaption"));
    mTitle->setFont(enlargedInstanceFont(mTitle->font()));
    static_cast<InstanceCaption*>(mTitle)->setCaptionTheme(this, tb::palette(mDark));

    mAppTabControls = new AppTabStrip(mTitleArea, mDark);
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

    for (auto* button : {mKeymap, mKeymapStop, mVolume, mRotate, mBack, mHome}) {
        if (button) {
            button->installEventFilter(this);
        }
    }
    // Keep the separate toolbar Home button. The instance tab still goes
    // Home through that same action without changing the guest key mapping.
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
        static_cast<InstanceCaption*>(mTitle)->setCaptionTheme(this, tb::palette(mDark));
        static_cast<AppTabStrip*>(mAppTabControls)->setDark(mDark);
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
    for (QPushButton* button : {mKeymap, mKeymapStop, mVolume, mRotate, mBack, mHome,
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
                             const QString& activeId,
                             bool) {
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
    updateAppTabRoom();
    layoutAppTabs();
}

void LeanTitleBar::updateAppTabAvailability() {
    if (!mTitleArea) {
        return;
    }
    const bool guestReady = mButtonsEnabled && !mBootCovered;
    mDesktopTab->setEnabled(guestReady && !mHome->isHidden() && mHome->isEnabled());
    mAppTabShortcut->setEnabled(guestReady && showAppTabStrip());
    mAppTabsOverflow->setEnabled(guestReady && mAppTabsEnabled);
    for (auto& item : mAppTabWidgets) {
        item.chip->setEnabled(guestReady && mAppTabsEnabled);
    }
    if (!guestReady || !mAppTabsEnabled) {
        mAppTabsMenu->hide();
    }
}

bool LeanTitleBar::showAppTabStrip() const {
    return mAppTabsEnabled && !mBootCovered && !mAppTabs.isEmpty();
}

void LeanTitleBar::updateAppTabRoom() {
    if (!mTitleArea || !mMinimize) {
        return;
    }
    // The right side already supports shrinking each control to its icon.
    // Reserve room for the tabs on portrait windows, but never increase the
    // emulator's minimum size or consume any of those buttons' minimum widths.
    int rightMinimum = 0;
    for (const auto* button : {mKeymap, mKeymapStop, mVolume, mRotate, mBack, mHome,
                               mMinimize, mMaximize, mClose}) {
        if (button && !button->isHidden()) {
            rightMinimum += button->minimumWidth();
        }
    }
    const int room = std::max(0, width() - kTabbedLeftMargin - rightMinimum);
    mTitleArea->setMinimumWidth(std::min(room, showAppTabStrip() ? 170 : 96));
}

void LeanTitleBar::layoutAppTabs() {
    if (!mTitleArea || !mAppTabControls || !mAppTabsOverflow) {
        return;
    }
    const int area = mTitleArea->width();
    QWidget* focused = QApplication::focusWidget();
    const bool ownedFocus = focused && mAppTabControls->isAncestorOf(focused);
    if (!showAppTabStrip()) {
        mAppTabsMenu->hide();
        mAppTabControls->hide();
        mOverflowAppTabs.clear();
        const int left = std::max(0, kTitleLeftMargin - kTabbedLeftMargin);
        const int available = std::max(0, area - left);
        const bool showIcon = !mInstanceIcon.isNull() && available >= 48;
        const int textLeft = left + (showIcon ? kWindowIconSize + 8 : 0);
        const int textRoom = std::max(0, area - textLeft - 4);
        mIcon->setVisible(showIcon);
        if (showIcon) {
            mIcon->move(left, (kHeight - kWindowIconSize) / 2);
            mIcon->setPixmap(mInstanceIcon.pixmap(QSize(kWindowIconSize, kWindowIconSize),
                                                  devicePixelRatioF(), QIcon::Normal));
        }
        const auto metrics = mTitle->fontMetrics();
        const QString name = leanInstanceName(metrics, mInstanceTitle, textRoom);
        mTitle->setAccessibleName(mInstanceTitle);
        mTitle->setText(name);
        mTitle->setGeometry(textLeft, 0,
                std::min(textRoom, metrics.horizontalAdvance(name) + 1), kHeight);
        mTitle->setVisible(textRoom > 0);
        updateAppTabAvailability();
        if (ownedFocus) {
            mWindow->setFocus(Qt::ShortcutFocusReason);
        }
        return;
    }
    mTitle->hide();
    mIcon->hide();
    mAppTabControls->show();
    const int stripHeight = kHeight - kTabTop;
    // Size the tabs like a browser strip: titles never participate in geometry.
    // Keep a caption drag grip when possible, and keep the active app visible
    // first when the portrait window cannot fit every tab.
    const int appCount = static_cast<int>(mAppTabs.size());
    const int overflowSpace = kTabGap + kOverflowWidth;
    const int minInteractive = kTabMinWidth + (appCount ? overflowSpace : 0);
    const int captionBudget = area - std::clamp(area - minInteractive, 0, kCaptionGrip);
    const auto fitCount = [](int budget) {
        return std::max(1, (budget + kTabGap) / (kTabMinWidth + kTabGap));
    };
    const bool needsOverflow = appCount + 1 > fitCount(captionBudget);
    const int tabBudget = std::max(0, captionBudget - (needsOverflow ? overflowSpace : 0));
    int visibleAppCount = std::min(appCount, fitCount(tabBudget) - 1);
    int minimumWidth = kTabMinWidth;
    if (needsOverflow && visibleAppCount == 0 &&
        tabBudget >= 2 * kTabTightWidth + kTabGap) {
        // A compact pair is better in a portrait window than hiding the active app.
        visibleAppCount = 1;
        minimumWidth = kTabTightWidth;
    }
    const int tabGaps = visibleAppCount * kTabGap;
    const int count = visibleAppCount + 1;
    const int gutter = std::clamp((tabBudget - tabGaps - count * minimumWidth) / 2,
                                  0, kTabFootWidth);
    QSet<QString> visible;
    if (visibleAppCount > 0) {
        for (const auto& tab : mAppTabs) {
            if (tab.id == mActiveAppTabId) {
                visible.insert(tab.id);
                break;
            }
        }
        for (const auto& tab : mAppTabs) {
            if (visible.size() >= visibleAppCount) {
                break;
            }
            visible.insert(tab.id);
        }
    }
    // All visible tabs share an identical width (including the instance).
    // At maximum width, leave the remaining strip empty for window dragging.
    const int tabWidth = std::min(kTabPreferredWidth,
            (tabBudget - tabGaps - 2 * gutter) / count);
    QWidget* desktopChip = mDesktopTab->parentWidget();
    desktopChip->setGeometry(gutter, 0, tabWidth, stripHeight);
    mDesktopTab->setGeometry(0, 0, tabWidth, stripHeight);
    // On a narrow caption, retain room for the name's identifying suffix.
    const bool compact = tabWidth < kTabMinWidth;
    if (mDesktopTab->property("leanAppCompact").toBool() != compact) {
        mDesktopTab->setProperty("leanAppCompact", compact);
        mDesktopTab->style()->unpolish(mDesktopTab);
        mDesktopTab->style()->polish(mDesktopTab);
    }
    const QFont baseFont = mAppTabsOverflow->font();
    QFont nameFont = enlargedInstanceFont(baseFont);
    QIcon icon = !compact ? mInstanceIcon : QIcon();
    const QString suffix = numericTail(mInstanceTitle);
    if (!suffix.isEmpty()) {
        const int enlargedSuffixWidth = QFontMetrics(nameFont, mDesktopTab)
                .horizontalAdvance(suffix);
        // Drop the icon before shrinking the name at extreme widths.
        if (!icon.isNull() && enlargedSuffixWidth > tabWidth - kTabButtonInsets
                - mDesktopTab->iconSize().width() - kTabIconTextGap) {
            icon = QIcon();
        }
        if (enlargedSuffixWidth > tabWidth - (compact ? 8 : kTabButtonInsets)) {
            nameFont = baseFont;
        }
    }
    if (mDesktopTab->font() != nameFont) {
        mDesktopTab->setFont(nameFont);
    }
    if (mDesktopTab->icon().cacheKey() != icon.cacheKey()) {
        mDesktopTab->setIcon(icon);
    }
    const auto name = leanInstanceName(mDesktopTab->fontMetrics(), mInstanceTitle,
            std::max(0, tabWidth - tabLabelChrome(mDesktopTab)));
    mDesktopTab->setText(literalMenuText(name));
    desktopChip->setVisible(tabWidth > 0);
    int x = gutter + tabWidth;
    bool previousSelected = mActiveAppTabId.isEmpty();
    mOverflowAppTabs.clear();
    for (const auto& tab : mAppTabs) {
        auto& item = mAppTabWidgets[tab.id];
        if (!visible.contains(tab.id)) {
            item.chip->hide();
            mOverflowAppTabs.push_back(tab.id);
            continue;
        }
        const bool selected = tab.id == mActiveAppTabId;
        const int closeX = tabWidth - kAppTabCloseWidth - kAppTabCloseInset;
        x += kTabGap;
        item.chip->setGeometry(x, 0, tabWidth, stripHeight);
        if (item.activate->property("leanAppCompact").toBool() != compact) {
            item.activate->setProperty("leanAppCompact", compact);
            item.activate->style()->unpolish(item.activate);
            item.activate->style()->polish(item.activate);
        }
        item.activate->setGeometry(0, 0, closeX, stripHeight);
        item.close->setGeometry(closeX, 3, kAppTabCloseWidth, stripHeight - 6);
        setTabLabel(item.activate, tab.title.isEmpty() ? tr("应用") : tab.title, closeX);
        auto* separator = item.chip->findChild<QFrame*>(QStringLiteral("leanTabSeparator"));
        separator->setGeometry(0, (stripHeight - 14) / 2, 1, 14);
        separator->setVisible(!selected && !previousSelected);
        separator->raise();
        item.chip->show();
        previousSelected = selected;
        x += tabWidth;
    }
    const bool showOverflow = !mOverflowAppTabs.isEmpty() &&
                              captionBudget >= kOverflowWidth;
    if (showOverflow) {
        if (x > 0) {
            x += kTabGap;
        }
        mAppTabsOverflow->setGeometry(x, 0, kOverflowWidth, stripHeight);
        x += kOverflowWidth;
    }
    mAppTabsOverflow->setVisible(showOverflow);
    if (!showOverflow) {
        mAppTabsMenu->hide();
    }
    mAppTabControls->setGeometry(0, kTabTop, x + gutter, stripHeight);
    mAppTabControls->update();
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
                            static_cast<QWidget*>(mKeymapStop),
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
    // Only guest actions are unavailable; the plain title stays legible.
    updateGuestButtons();
    updateAppTabRoom();
    layoutAppTabs();
}

void LeanTitleBar::updateGuestButtons() {
    const bool enabled = mButtonsEnabled && !mBootCovered;
    if (mKeymap) mKeymap->setEnabled(enabled);
    if (mKeymapStop) mKeymapStop->setEnabled(enabled && !mKeymapStopped);
    for (QPushButton* button : {mBack, mHome}) {
        button->setEnabled(enabled);
    }
    if (mVolume) {
        mVolume->setEnabled(enabled && mVolumeAvailable);
    }
    mRotate->setEnabled(enabled && mRotateAvailable);
    updateAppTabAvailability();
}

void LeanTitleBar::setKeymapStopState(bool visible, bool stopped) {
    if (!mKeymapStop) return;
    mKeymapStopped = stopped;
    const auto title = modavdKeymapStopTitle(stopped);
    mKeymapStop->setAccessibleName(title);
    mKeymapStop->setToolTip(title);
    mKeymapStop->setEnabled(mButtonsEnabled && !mBootCovered && !stopped);
    mKeymapStop->setVisible(visible);
}

void LeanTitleBar::setNavigationShown(bool back, bool home) {
    mBack->setVisible(back);
    mHome->setVisible(home);
}

void LeanTitleBar::setMediaMuted(bool muted) {
    const auto icon = muted ? QStringLiteral("key_volume_mute")
                            : QStringLiteral("volume_up");
    if (mVolume && mVolume->property(kIconProperty).toString() != icon) {
        mVolume->setProperty(kIconProperty, icon);
        updateButtonIcon(mVolume);
        mVolume->setAccessibleDescription(muted ? leanText("Media is muted", "媒体已静音") : QString());
    }
}

void LeanTitleBar::setVolumeAvailable(bool available, const QString& reason) {
    mVolumeAvailable = available;
    mVolumeReason = available ? QString() : reason;
    if (!mVolume) {
        return;
    }
    // Only a greyed-out button says why on hover.
    describeAvailability(mVolume, leanText("Volume", "音量"), mVolumeReason);
    updateGuestButtons();
}

void LeanTitleBar::setRotateAvailable(bool available, const QString& reason) {
    mRotateAvailable = available;
    mRotateReason = available ? QString() : reason;
    describeAvailability(mRotate, leanText("Rotate screen", "旋转屏幕"),
                         mRotateReason);
    updateGuestButtons();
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
    const QString tip = restore ? leanText("Restore", "还原")
                                : leanText("Maximize", "最大化");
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
    if ((watched == mKeymap || watched == mKeymapStop || watched == mVolume || watched == mRotate ||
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
    if (mInstanceTitle.isEmpty()) {
        mInstanceTitle = tr("模拟器");
    }
    mDesktopTab->setAccessibleName(mInstanceTitle);
    mDesktopTab->setToolTip(appTabToolTip(
            QStringLiteral("%1 (%2)").arg(mInstanceTitle, QLatin1String(kAppTabsShortcut))));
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
    mInstanceIcon = icon;
    layoutAppTabs();
}

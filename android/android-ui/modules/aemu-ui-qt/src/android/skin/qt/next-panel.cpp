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
#include "android/skin/qt/next-panel.h"

#include <QCoreApplication>
#include <QEnterEvent>
#include <QHash>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QSvgRenderer>
#include <QTimer>
#include <QTimerEvent>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <utility>

#include "android/lean-title-bar-logic.h"
#include "android/next-title-bar-logic.h"

namespace next_ui {

namespace {

constexpr int kRowHeight = 36;
constexpr int kRowPadding = 10;
constexpr int kIconSize = 18;
constexpr int kTickSize = 16;
constexpr int kCrossSize = 24;
constexpr int kCrossInset = 6;
constexpr int kPanelRadius = 12;
constexpr int kPanelPadding = 6;
constexpr int kScrollBar = 8;
// Room around the panel for its shadow, and between it and the title bar.
constexpr int kShadow = 20;
constexpr int kGap = 4;
constexpr int kNoticeHeight = 32;
constexpr int kNoticeMs = 4000;
// A turn of the ring, and how long a click may take before it shows.
constexpr int kTurnMs = 900;
constexpr int kRingAfterMs = 150;

// Line icons on a 24 x 24 grid with round ends, drawn for the title bar; the
// names are those of LeanTitleBar's icon files where there is one. %1 is the
// colour, for the parts that are filled.
const char* iconShapes(const QString& name) {
    static const QHash<QString, const char*> icons = {
            {"back", R"(<path d="M17 5v14L5.75 12z"/>)"},
            {"home", R"(<circle cx="12" cy="12" r="7"/>)"},
            {"volume_up",
             R"(<path d="M4 9.25h3.4L12.25 5v14L7.4 14.75H4z"/><path d="M15.75 9a4.3 4.3 0 0 1 0 6"/><path d="M18.4 6.25a8.1 8.1 0 0 1 0 11.5"/>)"},
            {"key_volume_mute",
             R"(<path d="M4 9.25h3.4L12.25 5v14L7.4 14.75H4z"/><path d="M16 9.75l4.5 4.5M20.5 9.75L16 14.25"/>)"},
            {"more",
             R"(<g fill="%1" stroke="none"><circle cx="12" cy="5" r="1.8"/><circle cx="12" cy="12" r="1.8"/><circle cx="12" cy="19" r="1.8"/></g>)"},
            {"keyboard",
             R"(<rect x="2.75" y="6" width="18.5" height="12" rx="2.5"/><path d="M6.75 10h.01M10.25 10h.01M13.75 10h.01M17.25 10h.01M8.5 14h7"/>)"},
            {"screen_rotation",
             R"(<rect x="3.75" y="8.25" width="8.5" height="12" rx="2"/><path d="M12.25 4h2.5A4.75 4.75 0 0 1 19.5 8.75v3.5"/><path d="M16.75 9.75l2.75 2.75 2.75-2.75"/>)"},
            {"screenshot",
             R"(<path d="M4 8.25V6.5A2.5 2.5 0 0 1 6.5 4h1.75M15.75 4h1.75A2.5 2.5 0 0 1 20 6.5v1.75M20 15.75v1.75a2.5 2.5 0 0 1-2.5 2.5h-1.75M8.25 20H6.5A2.5 2.5 0 0 1 4 17.5v-1.75"/><circle cx="12" cy="12" r="3.25"/>)"},
            {"quick_settings",
             R"(<path d="M4 8h5M13 8h7M4 16h10M18 16h2"/><circle cx="11" cy="8" r="2"/><circle cx="16" cy="16" r="2"/>)"},
            {"full_screen",
             R"(<path d="M4 9V4h5M15 4h5v5M20 15v5h-5M9 20H4v-5"/>)"},
            {"frame_rate",
             R"(<path d="M5.3 17.75a8.5 8.5 0 1 1 13.4 0"/><path d="M12 13l3.6-4.1"/>)"},
            {"record_finish", R"(<circle cx="12" cy="12" r="9"/><path d="M7.5 12l3 3 6-6"/>)"},
            {"record_pause", R"(<path d="M8 5v14M16 5v14" stroke-width="3.5"/>)"},
            {"record_resume", R"(<path d="M7 5l12 7-12 7z" fill="%1"/>)"},
            {"record",
             R"(<circle cx="12" cy="12" r="8.5"/><circle cx="12" cy="12" r="3.5" fill="%1"/>)"},
            {"stop",
             R"(<rect x="6.5" y="6.5" width="11" height="11" rx="2.5" fill="%1"/>)"},
            {"app",
             R"(<g fill="%1" stroke="none"><rect x="4.5" y="4.5" width="6.5" height="6.5" rx="1.6"/><rect x="13" y="4.5" width="6.5" height="6.5" rx="1.6"/><rect x="4.5" y="13" width="6.5" height="6.5" rx="1.6"/><rect x="13" y="13" width="6.5" height="6.5" rx="1.6"/></g>)"},
            {"arrow_down", R"(<path d="M7.5 9.75l4.5 4.5 4.5-4.5"/>)"},
            {"arrow_up", R"(<path d="M7.5 14.25l4.5-4.5 4.5 4.5"/>)"},
            {"tick", R"(<path d="M5.5 12.5l4.25 4.25L18.5 8"/>)"},
            {"alert",
             R"(<circle cx="12" cy="12" r="8.25"/><path d="M12 7.75v5M12 16h.01"/>)"},
            // The window buttons fill the box; a 12 pixel one has thin lines.
            {"minimize", R"(<path d="M2 12h20"/>)"},
            {"window_maximize",
             R"(<rect x="2.2" y="2.2" width="19.6" height="19.6" rx="2.8"/>)"},
            {"window_restore",
             R"(<rect x="2.2" y="6.6" width="15.2" height="15.2" rx="2.4"/><path d="M7.2 6.2V4.6a2.4 2.4 0 0 1 2.4-2.4h9.8a2.4 2.4 0 0 1 2.4 2.4v9.8a2.4 2.4 0 0 1-2.4 2.4h-1.6"/>)"},
            {"close", R"(<path d="M2.8 2.8l18.4 18.4M21.2 2.8L2.8 21.2"/>)"},
    };
    return icons.value(name, "");
}

}  // namespace

const Look& look(bool dark) {
    const auto make = [](bool dark) {
        const auto& p = android::lean_title_bar::palette(dark);
        const auto& c = android::next_title_bar::colors(dark);
        const auto color = [](const char* name) {
            return QColor(QLatin1String(name));
        };
        return Look{color(p.background), color(p.text),       color(c.quiet),
                    color(c.note),       color(p.hover),      color(p.pressed),
                    color(p.divider),    color(p.divider),    color(c.tab),
                    color(c.tabEdge),    color(c.panel),      color(c.panelHover),
                    color(c.panelLine),  color(c.accent),     color(c.accentText),
                    color(c.accentTint), color(c.slider)};
    };
    static const Look kLight = make(false);
    static const Look kDark = make(true);
    return dark ? kDark : kLight;
}

QFont sized(QFont font, int pixels, const QString& text, bool bold) {
    const auto lettering = android::next_title_bar::letteringFor(
            font.family().toStdString(),
            {QStringView(text).utf16(), static_cast<size_t>(text.size())}, bold);
    if (lettering.family) {
        font.setFamilies({QLatin1String(lettering.family)});
    } else {
        font.setFamilies({font.family(), QStringLiteral("Microsoft YaHei UI")});
    }
    font.setPixelSize(pixels);
    font.setWeight(static_cast<QFont::Weight>(lettering.weight));
    if (lettering.twice) {
        // As wide as Windows makes such letters, and what tells drawText().
        font.setLetterSpacing(QFont::AbsoluteSpacing, 0.25);
    }
    return font;
}

void drawText(QPainter& painter, const QRectF& rect, int flags,
              const QString& text) {
    painter.drawText(rect, flags, text);
    if (painter.font().letterSpacing() > 0) {
        const qreal pixel = 1 / painter.device()->devicePixelRatioF();
        painter.drawText(rect.translated(pixel, 0), flags, text);
    }
}

QRectF snapped(const QWidget* widget, const QRectF& rect) {
    const qreal ratio = widget->devicePixelRatioF();
    const QPointF origin = widget->mapTo(widget->window(), QPoint());
    const auto line = [ratio](qreal at, qreal from) {
        return std::round((at + from) * ratio) / ratio - from;
    };
    return QRectF(QPointF(line(rect.left(), origin.x()),
                          line(rect.top(), origin.y())),
                  QPointF(line(rect.right(), origin.x()),
                          line(rect.bottom(), origin.y())));
}

void drawIcon(QPainter& painter, const QString& name, const QRectF& box,
              const QColor& color, qreal weight) {
    const QString ink = color.name();
    const QString svg =
            QStringLiteral(
                    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="%1" stroke-width="%2" stroke-linecap="round" stroke-linejoin="round">%3</svg>)")
                    .arg(ink)
                    .arg(weight)
                    .arg(QString::fromLatin1(iconShapes(name))
                                 .replace(QLatin1String("%1"), ink));
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setOpacity(painter.opacity() * color.alphaF());
    QSvgRenderer(svg.toUtf8()).render(&painter, box);
    painter.restore();
}

BusyButton::BusyButton(QWidget* parent) : QPushButton(parent) {
    // A click must not take the guest's keyboard focus.
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_Hover);
}

void BusyButton::setBusy(bool busy) {
    if (busy == this->busy()) {
        return;
    }
    if (busy) {
        mSince.start();
        mSpin.start(30, this);
    } else {
        mSpin.stop();
    }
    update();
}

bool BusyButton::showsRing() const {
    return busy() && mSince.elapsed() >= kRingAfterMs;
}

void BusyButton::drawRing(QPainter& painter, const QRectF& box,
                          const QColor& color) {
    const qreal width = box.width() / 9;
    const QRectF circle = box.adjusted(width / 2, width / 2, -width / 2, -width / 2);
    QColor track = color;
    track.setAlphaF(0.22f);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(track, width));
    painter.drawEllipse(circle);
    // A quarter of the circle, going round clockwise from the top.
    painter.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap));
    const int turned = static_cast<int>(mSince.elapsed() % kTurnMs) * 360 / kTurnMs;
    painter.drawArc(circle, (90 - turned) * 16, -90 * 16);
    painter.restore();
}

void BusyButton::timerEvent(QTimerEvent* event) {
    if (event->timerId() == mSpin.timerId()) {
        update();
        return;
    }
    QPushButton::timerEvent(event);
}

Cross::Cross(QWidget* parent, const QString& name) : QPushButton(parent) {
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_Hover);
    setAccessibleName(name);
}

void Cross::paintEvent(QPaintEvent*) {
    const Look& colors = look(mDark);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const bool lit = isEnabled() && underMouse();
    if (lit) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(isDown() ? colors.line : colors.hover);
        painter.drawRoundedRect(QRectF(rect()), 6, 6);
    }
    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(colors.slider, 1.5));
        painter.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 5, 5);
    }
    constexpr qreal size = 9;
    drawIcon(painter, QStringLiteral("close"),
             QRectF((width() - size) / 2, (height() - size) / 2, size, size),
             lit ? colors.text : colors.note, 3.4);
}

Row::Row(Panel* panel, const QString& name)
    : BusyButton(panel), mPanel(panel), mName(name) {
    setFixedHeight(kRowHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(name);
}

void Row::setNote(const QString& note) {
    mNote = note;
    setAccessibleDescription(note);
}

void Row::setTicked(bool ticked) {
    mTicked = ticked;
    setCheckable(true);
    setChecked(ticked);
}

void Row::setChosen(bool chosen) {
    mChosen = chosen;
    setCheckable(true);
    setChecked(chosen);
}

void Row::clickCross() {
    if (mCross) {
        mCross->click();
    }
}

void Row::setCross(const QString& name, std::function<void()> clicked) {
    auto* cross = new Cross(this, name);
    cross->setDark(mPanel->dark());
    connect(cross, &QPushButton::clicked, this, std::move(clicked));
    mCross = cross;
}

QSize Row::sizeHint() const {
    int width = 2 * kRowPadding + kIconSize + kRowPadding +
                QFontMetrics(sized(font(), 13, mName)).horizontalAdvance(mName);
    if (!mNote.isEmpty()) {
        width += 14 + QFontMetrics(sized(font(), 12, mNote)).horizontalAdvance(mNote);
    }
    if (mTicked) {
        width += kRowPadding + kTickSize;
    }
    if (mCross) {
        width += kCrossSize;
    }
    return QSize(width, kRowHeight);
}

void Row::enterEvent(QEnterEvent* event) {
    mPanel->setCurrent(this);
    BusyButton::enterEvent(event);
}

void Row::leaveEvent(QEvent* event) {
    if (mPanel->current() == this) {
        mPanel->setCurrent(nullptr);
    }
    BusyButton::leaveEvent(event);
}

void Row::keyPressEvent(QKeyEvent* event) {
    // Not QPushButton's own arrow keys: the panel moves between its rows.
    event->ignore();
}

void Row::resizeEvent(QResizeEvent* event) {
    BusyButton::resizeEvent(event);
    if (mCross) {
        mCross->setGeometry(width() - kCrossInset - kCrossSize,
                            (height() - kCrossSize) / 2, kCrossSize, kCrossSize);
    }
}

void Row::paintEvent(QPaintEvent*) {
    const Look& colors = look(mPanel->dark());
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (mChosen || (isEnabled() && mPanel->current() == this)) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(mChosen || isDown() ? colors.hover : colors.panelHover);
        painter.drawRoundedRect(QRectF(rect()), 8, 8);
    }
    if (!isEnabled()) {
        painter.setOpacity(0.55);
    }
    const QRectF icon(kRowPadding, (height() - kIconSize) / 2.0, kIconSize,
                      kIconSize);
    if (busy()) {
        painter.setOpacity(1);
        drawRing(painter, icon, colors.accent);
        painter.setOpacity(isEnabled() ? 1 : 0.55);
    } else if (!mPicture.isNull()) {
        mPicture.paint(&painter, icon.toRect());
    } else {
        drawIcon(painter, mIconName, icon, colors.quiet);
    }
    int right = width() - kRowPadding;
    if (mCross) {
        right = width() - kCrossInset - kCrossSize;
    }
    if (mTicked) {
        right -= kTickSize;
        drawIcon(painter, QStringLiteral("tick"),
                 QRectF(right, (height() - kTickSize) / 2.0, kTickSize, kTickSize),
                 colors.accentText, 2.2);
        right -= kRowPadding;
    }
    const int left = 2 * kRowPadding + kIconSize;
    if (!mNote.isEmpty()) {
        painter.setFont(sized(font(), 12, mNote));
        painter.setPen(colors.note);
        painter.drawText(QRect(left, 0, right - left, height()),
                         Qt::AlignRight | Qt::AlignVCenter | Qt::TextSingleLine,
                         mNote);
        right -= painter.fontMetrics().horizontalAdvance(mNote) + 8;
    }
    painter.setFont(sized(font(), 13, mName));
    painter.setPen(colors.text);
    painter.drawText(QRect(left, 0, right - left, height()),
                     Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                     painter.fontMetrics().elidedText(mName, Qt::ElideRight,
                                                      right - left));
}

namespace {

// What a panel holds. The arrow keys go on to the panel, which moves between
// the rows with them.
class Rows final : public QScrollArea {
public:
    using QScrollArea::QScrollArea;

protected:
    void keyPressEvent(QKeyEvent* event) override { event->ignore(); }

    void wheelEvent(QWheelEvent* event) override {
        QScrollArea::wheelEvent(event);
        // Qt tells the rows about the mouse only when it moves, not when they
        // move under it.
        auto* panel = static_cast<next_ui::Panel*>(window());
        QWidget* at = panel->childAt(
                panel->mapFromGlobal(event->globalPosition().toPoint()));
        while (at && !dynamic_cast<Row*>(at)) {
            at = at->parentWidget();
        }
        panel->setCurrent(static_cast<Row*>(at));
    }
};

}  // namespace

Panel::Panel(QWidget* titleBar, bool dark)
    : QFrame(titleBar, Qt::Popup | Qt::FramelessWindowHint |
                               Qt::NoDropShadowWindowHint),
      mTitleBar(titleBar),
      mDark(dark) {
    setAttribute(Qt::WA_DeleteOnClose);
    setAttribute(Qt::WA_TranslucentBackground);
    // The press that closes it is passed on by pressedElsewhere, not by Qt.
    setAttribute(Qt::WA_NoMouseReplay);
    auto* outer = new QVBoxLayout(this);
    constexpr int around = kShadow + kPanelPadding;
    outer->setContentsMargins(around, around, around, around);
    mScroll = new Rows(this);
    mScroll->setFrameShape(QFrame::NoFrame);
    mScroll->setWidgetResizable(true);
    mScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mScroll->setFocusPolicy(Qt::NoFocus);
    mScroll->verticalScrollBar()->setContextMenuPolicy(Qt::NoContextMenu);
    // One row is lower than Qt's smallest scroll area.
    mScroll->setMinimumSize(1, 1);
    mScroll->setStyleSheet(
            QStringLiteral(
                    "QScrollArea { background: transparent; }"
                    "QScrollBar:vertical { background: transparent; width: %2px; margin: 0; }"
                    "QScrollBar::handle:vertical { background: %1; border-radius: 2px;"
                    " min-height: 24px; margin: 0 1px 0 3px; }"
                    "QScrollBar::add-line, QScrollBar::sub-line { height: 0; }"
                    "QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }")
                    .arg(look(dark).line.name())
                    .arg(kScrollBar));
    auto* body = new QWidget;
    mContent = new QVBoxLayout(body);
    mContent->setContentsMargins(0, 0, 0, 0);
    mContent->setSpacing(0);
    mScroll->setWidget(body);
    body->setAutoFillBackground(false);
    outer->addWidget(mScroll);
}

void Panel::clear() {
    while (QLayoutItem* item = mContent->takeAt(0)) {
        if (QWidget* widget = item->widget()) {
            // A click on one of them may be what changes the content.
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    mCurrent = nullptr;
    mArrowKeys = nullptr;
}

Row* Panel::addRow(const QString& name, std::function<void()> clicked) {
    auto* row = new Row(this, name);
    connect(row, &QPushButton::clicked, this,
            [this, clicked = std::move(clicked)] {
                const auto run = clicked;
                close();
                if (run) {
                    run();
                }
            });
    mContent->addWidget(row);
    return row;
}

void Panel::addLine() {
    auto* line = new QFrame(this);
    line->setFixedHeight(1);
    line->setStyleSheet(QStringLiteral("background: %1;")
                                .arg(look(mDark).panelLine.name()));
    mContent->addSpacing(5);
    mContent->addWidget(line);
    mContent->addSpacing(5);
}

void Panel::addWidget(QWidget* widget) {
    mContent->addWidget(widget);
    mArrowKeys = widget;
}

QRect Panel::sheet() const {
    return rect().adjusted(kShadow, kShadow, -kShadow, -kShadow);
}

void Panel::openUnder(QWidget* anchor, int width, Qt::Edge edge, int shift) {
    mAnchor = anchor;
    mWidth = width;
    mEdge = edge;
    mShift = shift;
    refit();
    show();
    for (Row* row : rows()) {
        if (row->chosen()) {
            reveal(row);
        }
    }
}

void Panel::reveal(Row* row) {
    mScroll->ensureWidgetVisible(row, 0, 0);
}

void Panel::refit() {
    if (!mAnchor) {
        return;
    }
    if (isVisible()) {
        // Qt shows new content in the next round of events, too late to be
        // measured here.
        for (int i = 0; i < mContent->count(); ++i) {
            if (QWidget* widget = mContent->itemAt(i)->widget()) {
                widget->show();
            }
        }
    }
    mContent->invalidate();
    mContent->activate();
    constexpr int around = 2 * (kShadow + kPanelPadding);
    const QSize wanted = mContent->sizeHint() + QSize(around, around);
    const QRect bar(mTitleBar->mapToGlobal(QPoint()), mTitleBar->size());
    const QScreen* screen = mTitleBar->screen();
    int width = std::max(wanted.width() - 2 * kShadow, mWidth);
    int height = wanted.height() - 2 * kShadow;
    int top = bar.bottom() + 1 + kGap;
    if (screen) {
        const QRect area = screen->availableGeometry();
        if (top + height > area.bottom() + 1) {
            const int above = bar.top() - kGap - height;
            // Neither below nor above: over the title bar, as high as the
            // screen at most.
            if (height > area.height()) {
                height = area.height();
                width += kScrollBar;
            }
            top = above >= area.top() ? above : area.bottom() + 1 - height;
        }
    }

    const QPoint at = mAnchor->mapToGlobal(QPoint());
    int left = mEdge == Qt::LeftEdge ? at.x() + mShift
                                     : at.x() + mAnchor->width() + mShift - width;
    // Inside the window, and on the screen when that hangs over its edge.
    const auto keep = [&left, width](int from, int to) {
        left = std::max(from, std::min(left, to - width));
    };
    if (left < bar.left() + android::next_title_bar::kMargin) {
        // No room to the left of the anchor.
        left = bar.right() + 1 - android::next_title_bar::kMargin - width;
    }
    keep(bar.left() + android::next_title_bar::kMargin,
         bar.right() + 1 - android::next_title_bar::kMargin);
    if (screen) {
        keep(screen->availableGeometry().left(),
             screen->availableGeometry().right() + 1);
    }
    setGeometry(left - kShadow, top - kShadow, width + 2 * kShadow,
                height + 2 * kShadow);
}

void Panel::setCurrent(Row* row) {
    if (mCurrent == row) {
        return;
    }
    if (mCurrent) {
        mCurrent->update();
    }
    mCurrent = row;
    if (row) {
        row->update();
    }
}

QList<Row*> Panel::rows() const {
    QList<Row*> rows;
    for (int i = 0; i < mContent->count(); ++i) {
        if (auto* row = dynamic_cast<Row*>(mContent->itemAt(i)->widget())) {
            rows.append(row);
        }
    }
    return rows;
}

void Panel::step(int by) {
    QList<Row*> rows = this->rows();
    rows.removeIf([](Row* row) { return !row->isEnabled(); });
    if (rows.isEmpty()) {
        return;
    }
    const qsizetype at = mCurrent ? rows.indexOf(mCurrent.data()) : -1;
    const qsizetype next = at < 0 ? (by > 0 ? 0 : rows.size() - 1)
                                  : (at + by + rows.size()) % rows.size();
    setCurrent(rows[next]);
    reveal(rows[next]);
    // Screen readers follow the focus.
    rows[next]->setFocus(Qt::TabFocusReason);
}

void Panel::keyPressEvent(QKeyEvent* event) {
    switch (event->key()) {
        case Qt::Key_Down:
        case Qt::Key_Tab:
            step(1);
            break;
        case Qt::Key_Up:
        case Qt::Key_Backtab:
            step(-1);
            break;
        case Qt::Key_Left:
        case Qt::Key_Right:
            if (mArrowKeys) {
                QCoreApplication::sendEvent(mArrowKeys, event);
            }
            break;
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space:
            if (mCurrent && !event->isAutoRepeat()) {
                mCurrent->click();
            }
            break;
        case Qt::Key_Delete:
            if (mCurrent && !event->isAutoRepeat()) {
                mCurrent->clickCross();
            }
            break;
        case Qt::Key_Escape:
            close();
            break;
        default:
            break;
    }
    event->accept();
}

void Panel::mousePressEvent(QMouseEvent* event) {
    event->accept();
    if (sheet().contains(event->position().toPoint())) {
        return;
    }
    const auto passOn = pressedElsewhere;
    const QPoint at = event->globalPosition().toPoint();
    close();
    if (passOn && event->button() == Qt::LeftButton) {
        passOn(at);
    }
}

void Panel::paintEvent(QPaintEvent*) {
    const Look& colors = look(mDark);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    const QRectF area(sheet());
    // The shadow: layers that add up, faster and faster, towards the panel.
    QColor shadow = mDark ? QColor(0, 0, 0) : QColor(60, 32, 24);
    const qreal strength = mDark ? 0.45 : 0.2;
    for (int i = kShadow; i > 0; --i) {
        shadow.setAlphaF(2 * strength / kShadow * (1 - qreal(i - 1) / kShadow));
        painter.setBrush(shadow);
        painter.drawRoundedRect(area.adjusted(-i, 4 - i, i, std::min(i + 4, kShadow)),
                                kPanelRadius + i, kPanelRadius + i);
    }
    painter.setBrush(colors.panel);
    painter.setPen(QPen(colors.line, 1));
    painter.drawRoundedRect(area.adjusted(0.5, 0.5, -0.5, -0.5), kPanelRadius,
                            kPanelRadius);
}

Notice::Notice(QWidget* window, const QString& text, bool dark,
               const QString& icon)
    : QWidget(window), mText(text), mIcon(icon), mDark(dark) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAccessibleName(text);
    QTimer::singleShot(kNoticeMs, this, &QObject::deleteLater);
}

void Notice::place(int top) {
    const int wanted = 14 + 16 + 8 + 14 +
                       QFontMetrics(sized(font(), 13, mText)).horizontalAdvance(mText);
    const int width = std::min(wanted, parentWidget()->width() - 16);
    setGeometry((parentWidget()->width() - width) / 2, top, width, kNoticeHeight);
    raise();
}

void Notice::paintEvent(QPaintEvent*) {
    const Look& colors = look(mDark);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(colors.panel);
    painter.setPen(QPen(colors.line, 1));
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    const QColor iconColor =
            mIcon == QLatin1String("alert") ? colors.accentText : colors.quiet;
    drawIcon(painter, mIcon, QRectF(14, (height() - 16) / 2.0, 16, 16),
             iconColor, 2);
    painter.setFont(sized(font(), 13, mText));
    painter.setPen(colors.text);
    const QRect room = rect().adjusted(38, 0, -14, 0);
    painter.drawText(room, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                     painter.fontMetrics().elidedText(mText, Qt::ElideRight, room.width() + 1));
}

}  // namespace next_ui

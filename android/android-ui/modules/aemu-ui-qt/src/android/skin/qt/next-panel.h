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
#pragma once

#include <QBasicTimer>
#include <QColor>
#include <QElapsedTimer>
#include <QFont>
#include <QFrame>
#include <QIcon>
#include <QList>
#include <QPointer>
#include <QPushButton>
#include <QRectF>
#include <QScrollArea>
#include <QString>

#include <functional>

class QPainter;
class QVBoxLayout;

// What the Next window's title bar (NextTitleBar) and the panels under it are
// drawn with. Lengths are logical pixels.
namespace next_ui {

// lean_title_bar::palette() and next_title_bar::colors() together.
struct Look {
    QColor background, text, quiet, note;
    QColor tabHover, hover, pressed, line;
    QColor tab, tabEdge;
    QColor panel, panelHover, panelLine;
    QColor accent, accentText, accentTint, slider;
};

const Look& look(bool dark);

// |font| at |pixels| for |text|. Chinese names look the same on a Windows in
// another language. See next_title_bar::letteringFor() for why it takes the
// text. Bold text is drawn with drawText().
QFont sized(QFont font, int pixels, const QString& text, bool bold = false);
void drawText(QPainter& painter, const QRectF& rect, int flags,
              const QString& text);

// |rect| of |widget| moved to whole device pixels, so that edges stay sharp at
// 125 % and the like.
QRectF snapped(const QWidget* widget, const QRectF& rect);

// Draws the icon |name| of the table in next-panel.cpp into the square |box|,
// its lines |weight| wide on a 24 pixel icon.
void drawIcon(QPainter& painter, const QString& name, const QRectF& box,
              const QColor& color, qreal weight = 1.75);

// A button that can show that its click is still being carried out.
class BusyButton : public QPushButton {
public:
    explicit BusyButton(QWidget* parent);
    void setBusy(bool busy);
    bool busy() const { return mSpin.isActive(); }

protected:
    // Checked says what is in front or switched on, for screen readers too. A
    // click does not change it.
    void nextCheckState() override {}
    // Whether to draw the ring: not for what is over in the blink of an eye.
    bool showsRing() const;
    void drawRing(QPainter& painter, const QRectF& box, const QColor& color);
    void timerEvent(QTimerEvent* event) override;

private:
    QBasicTimer mSpin;
    QElapsedTimer mSince;
};

class Panel;

// A row of a panel: an icon, a name, a note at the right and a tick or cross.
class Row final : public BusyButton {
public:
    Row(Panel* panel, const QString& name);

    void setIconName(const QString& icon) { mIconName = icon; }
    void setPicture(const QIcon& picture) { mPicture = picture; }
    void setNote(const QString& note);
    void setTicked(bool ticked);
    // The row of the app that is in front.
    void setChosen(bool chosen);
    bool chosen() const { return mChosen; }
    // Gives the row a cross with the accessible name |name|, which the Delete
    // key clicks as well.
    void setCross(const QString& name, std::function<void()> clicked);
    void clickCross();

    QSize sizeHint() const override;

protected:
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    // The list may open right under the mouse: the second press of a double
    // click on the tab is not meant for a row.
    void mouseDoubleClickEvent(QMouseEvent*) override {}
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    Panel* mPanel;
    QString mName;
    QString mNote;
    QString mIconName;
    QIcon mPicture;
    bool mTicked = false;
    bool mChosen = false;
    QPushButton* mCross = nullptr;
};

// A small cross that closes what it is on.
class Cross final : public QPushButton {
public:
    Cross(QWidget* parent, const QString& name);
    void setDark(bool dark) { mDark = dark; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    bool mDark = false;
};

// A panel that opens under a button of the title bar: the menu, the list of
// apps, the volume. A press anywhere else, Esc or a row that was picked closes
// and deletes it.
class Panel final : public QFrame {
public:
    Panel(QWidget* titleBar, bool dark);

    // The content, from top to bottom. |clicked| runs once the panel is gone.
    void clear();
    Row* addRow(const QString& name, std::function<void()> clicked);
    void addLine();
    // |widget| gets the left and right arrow keys.
    void addWidget(QWidget* widget);

    // Opens under |anchor|, at least |width| wide, with its left or right edge
    // at the anchor's plus |shift|, but inside the title bar's window. It opens
    // above the title bar, or over it, where there is no room below, and
    // scrolls if the whole screen is not high enough.
    void openUnder(QWidget* anchor, int width, Qt::Edge edge, int shift = 0);
    // Takes on the size of a changed content.
    void refit();

    // Called with the screen position of the press that closed the panel.
    std::function<void(const QPoint&)> pressedElsewhere;

    bool dark() const { return mDark; }
    Row* current() const { return mCurrent; }
    void setCurrent(Row* row);
    QList<Row*> rows() const;

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    QRect sheet() const;
    void step(int by);
    // Scrolls to |row|.
    void reveal(Row* row);

    QWidget* mTitleBar;
    const bool mDark;
    QScrollArea* mScroll;
    QVBoxLayout* mContent;
    QPointer<QWidget> mAnchor;
    QPointer<QWidget> mArrowKeys;
    QPointer<Row> mCurrent;
    int mWidth = 0;
    Qt::Edge mEdge = Qt::LeftEdge;
    int mShift = 0;
};

// A line of text under the title bar that goes away by itself. Clicks go
// through it to the game.
class Notice final : public QWidget {
public:
    // |window| is the title bar's; the notice sits at |top| in its middle.
    Notice(QWidget* window, const QString& text, bool dark,
           const QString& icon = QStringLiteral("alert"));
    void place(int top);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    const QString mText;
    const QString mIcon;
    const bool mDark;
};

}  // namespace next_ui

// Copyright 2026 jinghero
// SPDX-License-Identifier: Apache-2.0
#include "modavd-keymap-macro-panel.h"

#include "lean-title-bar.h"
#include "modavd-keymap.h"
#include "modavd-keymap-style.h"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyledItemDelegate>
#include <QVBoxLayout>
#include <algorithm>
#include <array>

namespace modavd::keymap {
namespace {

QString trText(const char* en, const char* zh) {
    return QString::fromUtf8(leanChinese() ? zh : en);
}

struct Operation { const char *op, *en, *zh; int ms; };
constexpr Operation operations[] = {
    {"tap", "Tap", "点按", 80}, {"swipe", "Swipe", "滑动", 600},
    {"hold", "Hold", "按住", 800}, {"wait", "Wait", "等待", 300},
    {"touchDown", "Down", "按下", 0}, {"touchMove", "Move", "移动", 0},
    {"touchUp", "Up", "抬起", 0}, {"releaseMacroTouches", "Release all", "全部抬起", 0}
};

QPointF point(const QJsonValue& value) {
    const auto p = value.toArray();
    return {p.at(0).toDouble(), p.at(1).toDouble()};
}

QJsonArray pair(QPointF p) { return {p.x(), p.y()}; }

const QColor accent(248, 130, 112);

QString operationName(const QJsonObject& step) {
    if (step["op"] == "systemKey")
        return step["key"] == "HOME" ? trText("Home", "主页") : trText("Back", "返回");
    for (const auto& op : operations)
        if (step["op"] == op.op) return trText(op.en, op.zh);
    return {};
}

constexpr int kStepHeight = 38;

// One editor follows the active item. Keep it outside the model so a move,
// undo or rebuild never destroys a spin box while it is handling input.
class StepList final : public QListWidget {
public:
    QSize sizeHint() const override { return {360, 340}; }
    StepList() {
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }

    void expand(QWidget* details, int row) {
        mDetails = details;
        const int height = row < 0 ? 0 : details->sizeHint().height();
        auto next = indexFromItem(item(row));
        if (next != mExpanded || height != mHeight) {
            if (mExpanded.isValid())
                itemFromIndex(mExpanded)->setSizeHint(QSize(1, kStepHeight));
            mExpanded = next;
            mHeight = height;
            if (next.isValid()) item(row)->setSizeHint(QSize(1, kStepHeight + height));
            doItemsLayout();
            if (next.isValid()) scrollTo(next);
        }
        positionDetails();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QListWidget::resizeEvent(event);
        positionDetails();
    }
    void scrollContentsBy(int dx, int dy) override {
        QListWidget::scrollContentsBy(dx, dy);
        positionDetails();
    }

private:
    void positionDetails() {
        if (!mDetails) return;
        const auto r = visualRect(mExpanded);
        if (mExpanded.isValid())
            mDetails->setGeometry(r.left(), r.top() + kStepHeight, r.width(), mHeight);
        mDetails->setVisible(mExpanded.isValid() && !r.isEmpty());
    }
    QPersistentModelIndex mExpanded;
    QWidget* mDetails = nullptr;
    int mHeight = 0;
};

class StepDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        auto style = option;
        initStyleOption(&style, index);
        style.text.clear();
        auto* theme = style.widget ? style.widget->style() : QApplication::style();
        theme->drawControl(QStyle::CE_ItemViewItem, &style, painter, style.widget);
        painter->save();
        auto r = option.rect.adjusted(12, 0, -14, 0);
        r.setHeight(kStepHeight);
        const bool active = option.state & QStyle::State_Selected;
        if (active) painter->fillRect(option.rect.adjusted(0, 4, 3 - option.rect.width(), -4), accent);
        const auto center = r.center().y();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(option.palette.color(QPalette::PlaceholderText));
        for (int dy : {-5, 0, 5})
            for (int dx : {0, 5}) painter->drawEllipse(QPoint(r.x() + dx, center + dy), 1, 1);
        painter->setPen(option.palette.color(QPalette::Text));
        painter->drawText(r.adjusted(20, 0, 0, 0), Qt::AlignVCenter, QString::number(index.row() + 1));
        auto font = painter->font();
        font.setBold(active);
        painter->setFont(font);
        painter->drawText(r.adjusted(59, 0, 0, 0), Qt::AlignVCenter, index.data(Qt::UserRole).toString());
        painter->drawText(r, Qt::AlignRight | Qt::AlignVCenter, index.data(Qt::UserRole + 1).toString());
        painter->restore();
    }
};

class Track final : public QWidget {
public:
    using QWidget::QWidget;
    std::function<void(double, bool)> scrub;
    QJsonArray steps;
    int current = -1, time = 0, total = 0;

protected:
    void mousePressEvent(QMouseEvent* e) override { mouseMoveEvent(e); }
    double fraction(QMouseEvent* e) const {
        return std::clamp(e->position().x() / std::max(1, width() - 1), 0., 1.);
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (e->buttons() & Qt::LeftButton) scrub(fraction(e), true);
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton) scrub(fraction(e), false);
    }
    bool event(QEvent* event) override {
        if (event->type() == QEvent::UngrabMouse && total && scrub)
            scrub(double(time) / total, false);
        return QWidget::event(event);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const auto x = [this](int t) { return qRound(t * (width() - 1.) / std::max(1, total)); };
        int at = 0;
        p.setRenderHint(QPainter::Antialiasing);
        if (!total) p.fillRect(rect().adjusted(0, 5, 0, -4), QColor(125, 125, 125, 38));
        for (int i = 0; i < steps.size(); ++i) {
            const auto step = steps.at(i).toObject();
            int next = at + step["durationMs"].toInt();
            const QColor color = i == current ? accent :
                    QColor(135, 135, 140, step["op"] == "wait" ? 65 : 180);
            const QRect block(x(at), 5, std::max(1, x(next) - x(at) - 2), height() - 9);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawRoundedRect(block, 3, 3);
            const auto label = QStringLiteral("%1 · %2").arg(i + 1).arg(operationName(step));
            const int space = p.fontMetrics().horizontalAdvance(label) + 15;
            auto area = block;
            if (block.contains(x(time), 6)) {
                if (x(time) - block.left() >= space) area.setRight(x(time) - 2);
                else area.setLeft(x(time) + 2);
            }
            if (area.width() >= space) {
                p.setPen(i == current ? QColor(49, 24, 20) : palette().windowText().color());
                p.drawText(area.adjusted(7, 0, 0, 0), Qt::AlignVCenter, label);
            }
            at = next;
        }
        if (!total) return;
        p.setPen(QPen(palette().windowText().color(), 2));
        p.drawLine(x(time), 1, x(time), height() - 1);
        p.drawLine(x(time) - 3, 2, x(time) + 3, 2);
    }
};

}  // namespace

MacroPanel::MacroPanel(QWidget* parent, QJsonObject macro, bool release, QString trigger, bool shared, bool controls)
    : QWidget(parent), mOriginal(macro), mState{std::move(macro)}, mCanRelease(release) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(8);
    const auto row = [layout] {
        auto* line = new QHBoxLayout;
        line->setSpacing(5);
        layout->addLayout(line);
        return line;
    };
    const auto button = [this](QHBoxLayout* line, QString text, auto action) {
        auto* b = new QPushButton(text);
        b->setAutoDefault(false);
        line->addWidget(b);
        connect(b, &QPushButton::clicked, this, action);
        return b;
    };
    auto* title = row();
    mName = new QLineEdit(mState.macro["name"].toString());
    mName->setMaxLength(256);
    mName->setAccessibleName(trText("Macro name", "宏名称"));
    title->addWidget(mName, 1);
    mKey = button(title, trigger, [this] { stop(); record(); });
    mKey->setToolTip(trText("Record binding", "录入按键"));
    if (shared) {
        auto* label = new QLabel(trText("Editing a copy for this binding", "正在编辑此按键专用的宏副本"));
        setRole(label, "note");
        layout->addWidget(label);
    }
    auto* phases = row();
    auto switchTo = [this](QString phase) {
        if (mDrag) pointer({}, {}, PointEvent::Cancel);
        mState.phase = phase;
        mState.row = 0;
        refresh();
    };
    mPress = button(phases, trText("On press", "按下时"), [switchTo] { switchTo("onPress"); });
    mRelease = button(phases, trText("On release", "松开时"), [switchTo] { switchTo("onRelease"); });
    for (auto* b : {mPress, mRelease}) b->setCheckable(true);
    if (controls) mRunMode = button(phases, {}, [this] { configureRun(); });
    phases->addStretch();
    mUndo = button(phases, trText("Undo", "撤销"), [this] { restore(mPast, mFuture); });
    mRedo = button(phases, trText("Redo", "重做"), [this] { restore(mFuture, mPast); });
    mUndo->setShortcut(QKeySequence::Undo);
    mRedo->setShortcut(QKeySequence::Redo);
    auto* tools = row();
    auto* more = new QMenu(this);
    dress(more);
    for (const auto& op : operations) {
        auto text = trText(op.en, op.zh);
        const auto run = [this, key = QString::fromLatin1(op.op)] {
            if (key == "wait" || key == "touchUp" || key == "releaseMacroTouches")
                insert(key);
            else
                place(mTool == key ? QString() : key);
        };
        if (op.ms) {
            auto* b = button(tools, text, run);
            b->setCheckable(true);
            b->setProperty("op", op.op);
            mTools.append(b);
        } else {
            more->addAction(text, this, run);
        }
    }
    if (controls) {
        more->addSeparator();
        more->addAction(trText("Android Back", "安卓返回"), this, [this] { insert("BACK"); });
        more->addAction(trText("Android Home", "安卓主页"), this, [this] { insert("HOME"); });
    }
    auto* extra = button(tools, trText("More", "更多"), [] {});
    extra->setMenu(more);
    extra->setProperty("menu", true);

    mList = new StepList;
    mList->setMinimumWidth(344);
    mList->setItemDelegate(new StepDelegate(mList));
    mList->setMinimumHeight(200);

    mList->setDragDropMode(QAbstractItemView::InternalMove);
    mList->setDefaultDropAction(Qt::MoveAction);
    mList->setAccessibleName(trText("Macro steps", "宏步骤"));
    mList->setToolTip(trText("Space to play or pause, arrows to seek 10 ms, Ctrl+D to duplicate",
                             "空格播放或暂停，左右键微调 10 毫秒，Ctrl+D 复制"));
    layout->addWidget(mList, 1);
    connect(mList, &QListWidget::currentRowChanged, this, [this](int i) {
        if (i >= 0 && i < mState.steps().size()) select(i);
    });
    connect(mList->model(), &QAbstractItemModel::rowsMoved, this,
            [this](const QModelIndex&, int first, int, const QModelIndex&, int target) {
        auto steps = mState.steps();
        if (target > first) --target;
        steps.insert(target, steps.takeAt(first));
        remember(mState);
        mState.macro.insert(mState.phase, steps);
        // Let QListWidget finish its internal move before rebuilding the rows.
        mState.row = target;
        QTimer::singleShot(0, this, [this] { refresh(); });
    });
    mDetails = new QWidget(mList->viewport());
    mDetails->setObjectName("macroDetails");
    auto* parameters = new QVBoxLayout(mDetails);
    parameters->setContentsMargins(14, 0, 12, 10);
    parameters->setSpacing(5);
    auto* fields = new QHBoxLayout;
    fields->setSpacing(5);
    parameters->addLayout(fields);
    const auto spin = [this](QHBoxLayout* line, QString label, int min, int max) {
        auto* box = new QSpinBox;
        box->setRange(min, max);
        box->setAccessibleName(label);
        box->setKeyboardTracking(false);
        line->addWidget(box, 1);
        return box;
    };
    mMs = spin(fields, trText("Duration", "时长"), 1, 10000);
    mMs->setSuffix(" ms");
    mSlot = spin(fields, trText("Finger", "指位"), 1, 8);
    mSlot->setPrefix(trText("Finger ", "指位 "));
    auto update = [this](QString field, int value) {
        auto steps = mState.steps();
        auto step = steps.at(mState.row).toObject();
        step.insert(field, value);
        steps.replace(mState.row, step);
        replace(steps, mState.row);
    };
    connect(mMs, &QSpinBox::valueChanged, this, [update](int v) { update("durationMs", v); });
    connect(mSlot, &QSpinBox::valueChanged, this, [update](int v) { update("slot", v - 1); });
    auto* copy = button(fields, trText("Copy", "复制"), [this] {
        auto steps = mState.steps();
        if (mState.row < 0) return;
        const QJsonValue step = steps.at(mState.row);
        steps.insert(mState.row + 1, step);
        replace(steps, mState.row + 1);
    });
    auto* remove = button(fields, trText("Delete", "删除"), [this] {
        auto steps = mState.steps();
        if (mState.row < 0) return;
        steps.removeAt(mState.row);
        replace(steps, mState.row);
    });
    setRole(copy, "plain");
    setRole(remove, "danger");
    auto listShortcut = [this](QKeySequence key, auto action) {
        auto* shortcut = new QShortcut(key, mList);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, this, action);
    };
    listShortcut(QKeySequence::Delete, [remove] { remove->click(); });
    listShortcut(QKeySequence(Qt::CTRL | Qt::Key_D), [copy] { copy->click(); });
    listShortcut(QKeySequence(Qt::Key_Space), [this] { togglePlayback(); });
    listShortcut(QKeySequence(Qt::Key_Left), [this] { place(); seek(mTime - 10); });
    listShortcut(QKeySequence(Qt::Key_Right), [this] { place(); seek(mTime + 10); });
    const auto viewport = mState.macro["viewport"].toObject();
    for (int n = 0; n < 2; ++n) {
        mCoords[n] = new QWidget;
        auto* line = new QHBoxLayout(mCoords[n]);
        line->setContentsMargins(0, 0, 0, 0);
        parameters->addWidget(mCoords[n]);
        auto label = n ? trText("End", "终点") : trText("Start", "起点");
        auto* field = new QLabel(label);
        if (!n) mPositionLabel = field;
        line->addWidget(field);
        mX[n] = spin(line, label + " X", 0, viewport["width"].toInt() - 1);
        mY[n] = spin(line, label + " Y", 0, viewport["height"].toInt() - 1);
        mX[n]->setPrefix("X  ");
        mY[n]->setPrefix("Y  ");
        for (auto* box : {mX[n], mY[n]}) {
            connect(box, &QSpinBox::valueChanged, this, [this, box, n](int v) {
                auto steps = mState.steps();
                auto step = steps.at(mState.row).toObject();
                const auto field = n ? "to" : step.contains("point") ? "point" : "from";
                auto p = step[field].toArray();
                p.replace(box == mX[n] ? 0 : 1, double(v) / std::max(1, box->maximum()));
                step.insert(field, p);
                steps.replace(mState.row, step);
                replace(steps, mState.row);
            });
        }
    }
    mHint = new QLabel;
    mHint->setWordWrap(true);
    mHint->setTextFormat(Qt::PlainText);
    setRole(mHint, "warning");
    layout->addWidget(mHint);

    mTransport = new QWidget(this);
    mTransport->setObjectName("macroTransport");
    layout->addWidget(mTransport);
    auto* transport = new QVBoxLayout(mTransport);
    transport->setContentsMargins(6, 5, 6, 5);
    auto* playback = new QHBoxLayout;
    playback->setSpacing(4);
    transport->addLayout(playback);
    button(playback, trText("Start", "回到开头"), [this] { commitFields(); place(); seek(0); });
    mPlay = button(playback, {}, [this] { togglePlayback(); });
    mPlay->setToolTip(trText("Preview only. No input goes to Android.", "只预演触点，不操作安卓。"));
    setRole(mPlay, "tonal");
    button(playback, trText("Next", "下一步"), [this] {
        commitFields();
        select(std::min(mState.row + 1, int(mState.steps().size()) - 1));
        mResume = true;
    });
    mTimeLabel = new QLabel;
    playback->addSpacing(6);
    playback->addWidget(mTimeLabel);
    playback->addStretch();
    mRate = new QComboBox;
    for (double speed : {0.25, 0.5, 1., 2.}) mRate->addItem(QString::number(speed) + "×", speed);
    mRate->setCurrentIndex(2);
    playback->addWidget(mRate);
    connect(mRate, &QComboBox::currentIndexChanged, this, [this] {
        mStart = mTime;
        mClock.restart();
    });
    auto* track = new Track;
    mTrack = track;
    track->setFixedHeight(35);
    track->setAccessibleName(trText("Preview timeline", "预演时间轴"));
    track->setCursor(Qt::SizeHorCursor);
    track->scrub = [this](double fraction, bool active) {
        if (!active && !mScrubbing) return;
        if (!mScrubbing) {
            commitFields();
            place();
        }
        mScrubbing = active;
        seek(qRound(fraction * duration()));
        expandSelection();
    };
    transport->addWidget(track);
    connect(&mTimer, &QTimer::timeout, this, [this] {
        seek(mStart + qRound(mClock.elapsed() * mRate->currentData().toDouble()));
        if (mTime >= duration()) stop();
    });
    auto* finish = row();
    button(finish, trText("Cancel", "取消"), [this] { cancel(); });
    setRole(button(finish, trText("Apply to draft", "应用到草稿"), [this] { commit(); }), "primary");
    refresh();
}

void MacroPanel::setTrigger(QJsonObject trigger, const QString& text) {
    mRecorded = std::move(trigger);
    mKey->setText(text);
}

bool MacroPanel::changed() const {
    return !mRecorded.isEmpty() || mName->text().trimmed() != mOriginal["name"].toString() ||
           mState.macro != mOriginal;
}

void MacroPanel::warn(const QString& message) {
    mHint->setText(message);
    mHint->setVisible(!message.isEmpty());
}

void MacroPanel::commitFields() {
    // Neither the canvas nor the timeline takes focus. Apply a number that is
    // still being typed before they select a step and refill the fields.
    for (auto* box : {mMs, mSlot, mX[0], mY[0], mX[1], mY[1]})
        if (box->isVisibleTo(this)) box->interpretText();
}

void MacroPanel::togglePlayback() {
    if (mTimer.isActive()) return stop();
    commitFields();
    if (!duration() || !mUsable || mDrag) return;
    place();
    // Selecting a row shows its midpoint for editing. Only a pause or
    // explicit seek should skip the start of a new preview.
    if (!mResume || mTime >= duration()) seek(0);
    mStart = mTime;
    mPlay->setText(trText("Pause", "暂停"));
    mClock.start();
    mTimer.start(16);
    expandSelection();
}

void MacroPanel::stop() {
    const bool playing = mTimer.isActive();
    mTimer.stop();
    mPlay->setText(trText("Preview", "预演"));
    if (playing) expandSelection();
}

void MacroPanel::place(QString op) {
    stop();
    mTool = op;
    for (auto* b : mTools) b->setChecked(!op.isEmpty() && b->property("op") == op);
    if (!mUsable) {
        warn(trText("Return to the profile orientation to edit points.", "请恢复方案对应的画面方向后再取点。"));
    } else if (op.isEmpty()) {
        warn({});
    } else {
        warn(op == "swipe" ? trText("Drag on Android to draw the swipe.", "在画面上拖出滑动路径。")
                            : trText("Click on Android to place the point.", "点击画面取点。"));
    }
}

void MacroPanel::insert(QString op, QPointF p) {
    QJsonObject step{{"op", op}};
    const bool navigation = op == "BACK" || op == "HOME";
    if (navigation) step = {{"op", "systemKey"}, {"key", op}};
    else if (op != "wait" && op != "releaseMacroTouches") step.insert("slot", 0);
    for (const auto& item : operations)
        if (op == item.op && item.ms) step.insert("durationMs", item.ms);
    if (op == "swipe") {
        step.insert("from", pair(p));
        step.insert("to", pair(p));
    } else if (op == "tap" || op == "hold" || op == "touchDown" || op == "touchMove") {
        step.insert("point", pair(p));
    }
    auto steps = mState.steps();
    steps.insert(mState.row + 1, step);
    if (navigation || op == "wait" || op == "touchUp" || op == "releaseMacroTouches") {
        replace(steps, mState.row + 1);
    } else {
        mDrag = Drag{mState, p, op == "swipe" ? "to" : "point", true};
        mState.macro.insert(mState.phase, steps);
        ++mState.row;
        refresh();
    }
}

void MacroPanel::remember(State before) {
    if (mPast.size() == 80) mPast.removeFirst();
    mPast.append(std::move(before));
    mFuture.clear();
}

void MacroPanel::restore(QVector<State>& from, QVector<State>& to) {
    if (from.isEmpty() || mDrag) return;
    to.append(mState);
    mState = from.takeLast();
    refresh();
}

void MacroPanel::replace(QJsonArray steps, int row) {
    // A shortcut or spin box can still receive keys during a canvas drag.
    // Keep its provisional step out of the undo stack until release.
    if (mDrag) {
        syncFields();
        return;
    }
    const auto other = mState.phase == "onPress" ? "onRelease" : "onPress";
    if (steps.size() + mState.macro.value(other).toArray().size() > 256) {
        warn(trText("At most 256 steps in both phases.", "两段合计最多 256 步。"));
        return;
    }
    if (mState.steps() == steps) return;
    remember(mState);
    mState.macro.insert(mState.phase, steps);
    mState.row = row;
    refresh();
}

void MacroPanel::refresh() {
    const QSignalBlocker block(mList);
    mPress->setChecked(mState.phase == "onPress");
    mRelease->setChecked(!mPress->isChecked());
    const bool looping = mState.macro.contains("loopIntervalMs");
    mRelease->setEnabled(mCanRelease && !looping && mState.macro["reentry"] != "restart");
    if (mRunMode) {
        const bool paired = !mState.macro.value("onRelease").toArray().isEmpty();
        mRunMode->setEnabled(!paired && mPress->isChecked());
        mRunMode->setText(paired ? trText("Two phases", "两段宏") :
                holdLoop() ? trText("Hold loop", "按住循环") :
                looping ? trText("Toggle loop", "切换循环") :
                mState.macro["reentry"] == "restart" ? trText("Restart", "重按重启") :
                trText("Once", "单次"));
    }
    mUndo->setEnabled(!mPast.isEmpty());
    mRedo->setEnabled(!mFuture.isEmpty());
    mList->clear();
    for (const auto value : mState.steps()) {
        const auto step = value.toObject();
        auto text = operationName(step);
        if (step.value("slot").toInt() || (!step.contains("durationMs") && step.contains("slot")))
            text += trText("    Finger %1", "    指位 %1").arg(step["slot"].toInt() + 1);
        QString duration;
        if (step.contains("durationMs"))
            duration = QStringLiteral("%1 ms").arg(step["durationMs"].toInt());
        auto* item = new QListWidgetItem(QStringLiteral("%1    %2    %3")
                                             .arg(mList->count() + 1).arg(text, duration), mList);
        item->setSizeHint(QSize(1, kStepHeight));
        item->setData(Qt::UserRole, text);
        item->setData(Qt::UserRole + 1, duration);
    }
    select(std::min(mState.row < 0 ? 0 : mState.row, mList->count() - 1));
}

void MacroPanel::select(int row) {
    // The canvas does not take focus. Keep both the list and the drag
    // on the original row even if the list has already handled an arrow.
    if (mDrag && row != mState.row) {
        const QSignalBlocker block(mList);
        mList->setCurrentRow(mState.row);
        return;
    }
    place();
    mState.row = row;
    mResume = false;
    mTime = row < 0 ? 0 : duration(row) + mState.steps().at(row).toObject()["durationMs"].toInt() / 2;
    syncFields();
    showTime();
    if (row < 0 && mUsable)
        warn(mState.phase == "onPress" ? trText("Choose an action to start.", "选择上方动作开始编辑。")
                                     : trText("Empty: run on press only.", "留空时仅在按下时执行。"));
}

void MacroPanel::syncFields() {
    const QSignalBlocker list(mList), ms(mMs), slot(mSlot);
    mList->setCurrentRow(mState.row);
    const auto step = mState.row < 0 ? QJsonObject{} : mState.steps().at(mState.row).toObject();
    mPositionLabel->setText(step.contains("point") ? trText("Point", "位置") : trText("Start", "起点"));
    mMs->setVisible(step.contains("durationMs"));
    mMs->setValue(step["durationMs"].toInt());
    mSlot->setVisible(step.contains("slot"));
    mSlot->setValue(step["slot"].toInt() + 1);
    for (int n = 0; n < 2; ++n) {
        const auto p = step[n ? "to" : step.contains("point") ? "point" : "from"];
        mCoords[n]->setVisible(p.isArray());
        if (!p.isArray()) continue;
        const QSignalBlocker x(mX[n]), y(mY[n]);
        mX[n]->setValue(qRound(point(p).x() * mX[n]->maximum()));
        mY[n]->setValue(qRound(point(p).y() * mY[n]->maximum()));
    }
    expandSelection();
}

void MacroPanel::expandSelection() {
    const int expanded = mScrubbing || mTimer.isActive() ? -1 : mState.row;
    static_cast<StepList*>(mList)->expand(mDetails, expanded);
}

int MacroPanel::duration(int count) const {
    auto steps = mState.steps();
    int ms = 0;
    for (int i = 0; i < steps.size() && i != count; ++i)
        ms += steps.at(i).toObject()["durationMs"].toInt();
    return ms;
}

void MacroPanel::seek(int ms) {
    if (mDrag) return;
    mResume = true;
    mTime = std::clamp(ms, 0, duration());
    const auto steps = mState.steps();
    int at = 0, i = 0;
    while (i + 1 < steps.size()) {
        at += steps.at(i).toObject()["durationMs"].toInt();
        if (at > mTime) break;
        ++i;
    }
    if (!steps.isEmpty() && mState.row != i) {
        mState.row = i;
        syncFields();
    }
    showTime();
}

void MacroPanel::showTime() {
    auto* track = static_cast<Track*>(mTrack);
    track->steps = mState.steps();
    track->current = mState.row;
    track->time = mTime;
    track->total = duration();
    track->update();
    mTimeLabel->setText(QStringLiteral("%1 / %2 s").arg(mTime / 1000., 0, 'f', 3)
                                .arg(track->total / 1000., 0, 'f', 3));
    mPlay->setEnabled(mUsable && track->total != 0);
    if (repaintCanvas) repaintCanvas();
}

void MacroPanel::configureRun() {
    stop();
    if (mDrag) return;
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(trText("Run macro", "宏运行方式"));
    auto* form = new QFormLayout(dialog);
    auto* mode = new QComboBox;
    mode->addItem(trText("Once", "单次"), "once");
    mode->addItem(trText("Hold to repeat", "按住循环"), "holdLoop");
    mode->addItem(trText("Press again to stop", "切换循环"), "toggleLoop");
    const auto initial = mState.macro;
    mode->setCurrentIndex(std::max(0, mode->findData(initial["mode"].toString())));
    form->addRow(trText("Mode", "运行方式"), mode);
    auto* repeat = new QComboBox;
    repeat->addItems({trText("Ignore", "忽略"), trText("Restart", "重新开始")});
    repeat->setCurrentIndex(initial["reentry"] == "restart");
    form->addRow(trText("On re-press", "运行中重按"), repeat);
    auto* interval = new QSpinBox;
    interval->setRange(20, 10000);
    interval->setSuffix(" ms");
    interval->setValue(initial["loopIntervalMs"].toInt(100));
    form->addRow(trText("Between runs", "每轮间隔"), interval);
    auto* limit = new QComboBox;
    limit->addItems({trText("No limit", "不限制"), trText("Count", "按次数"), trText("Duration", "按时长")});
    limit->setCurrentIndex(initial.contains("loopCount") ? 1 : initial.contains("loopDurationMs") ? 2 : 0);
    form->addRow(trText("Stop after", "停止条件"), limit);
    auto* count = new QSpinBox;
    count->setRange(1, 10000);
    count->setValue(initial["loopCount"].toInt(3));
    form->addRow(trText("Runs", "循环次数"), count);
    auto* length = new QSpinBox;
    length->setRange(1, 86400000);
    length->setSuffix(" ms");
    length->setValue(initial["loopDurationMs"].toInt(10000));
    form->addRow(trText("Total time", "总时长"), length);
    const auto showFields = [=] {
        const bool loop = mode->currentIndex() != 0;
        form->setRowVisible(repeat, !loop);
        form->setRowVisible(interval, loop);
        form->setRowVisible(limit, loop);
        form->setRowVisible(count, loop && limit->currentIndex() == 1);
        form->setRowVisible(length, loop && limit->currentIndex() == 2);
    };
    connect(mode, &QComboBox::currentIndexChanged, dialog, showFields);
    connect(limit, &QComboBox::currentIndexChanged, dialog, showFields);
    showFields();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(trText("OK", "确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(trText("Cancel", "取消"));
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    form->addRow(buttons);
    connect(dialog, &QDialog::accepted, this, [=] {
        if (mDrag || initial != mState.macro) return;
        auto updated = initial;
        updated["mode"] = mode->currentData().toString();
        updated["reentry"] = !mode->currentIndex() && repeat->currentIndex() ? "restart" : "ignore";
        for (const auto* field : {"loopCount", "loopDurationMs", "loopIntervalMs"}) updated.remove(field);
        if (mode->currentIndex()) {
            updated["loopIntervalMs"] = interval->value();
            if (limit->currentIndex() == 1) updated["loopCount"] = count->value();
            if (limit->currentIndex() == 2) updated["loopDurationMs"] = length->value();
        }
        if (updated == initial) return;
        remember(mState);
        mState.macro = updated;
        refresh();
    });
    dress(dialog);
    dialog->open();
}

void MacroPanel::commit() {
    stop();
    if (mDrag) return;
    auto macro = mState.macro;
    auto name = mName->text().trimmed();
    if (name.isEmpty()) return warn(trText("Enter a macro name.", "请输入宏名称。"));
    if (name.toUcs4().size() > 128)
        return warn(trText("Use up to 128 characters.", "名称不能超过 128 个字符。"));
    macro.insert("name", name);
    const bool paired = !macro.value("onRelease").toArray().isEmpty();
    if (!paired) macro.remove("onRelease");
    if (!macro.contains("loopIntervalMs"))
        macro.insert("mode", paired ? "pressRelease" : "once");
    if (!ModavdKeymap::validMacro(macro))
        return warn(trText("Check the steps and the 60 s limit. Release all fingers before Back or Home.",
                           "请检查步骤和 60 秒时长限制。返回或主页前须松开全部指位。"));
    apply(macro);
}

bool MacroPanel::escape() {
    if (mDrag) {
        pointer({}, {}, PointEvent::Cancel);
        return true;
    }
    if (mTimer.isActive() || !mTool.isEmpty()) {
        place();
        return true;
    }
    return false;
}

void MacroPanel::alignCanvas(const QRect& image, bool usable) {
    if (!usable && mDrag) pointer({}, {}, PointEvent::Cancel);
    if (usable != mUsable) {
        mUsable = usable;
        select(mState.row);
    }
    const auto area = window()->screen()->availableGeometry();
    const int h = mTransport->sizeHint().height();
    const QRect below(image.left(), image.bottom() + 1, image.width(), h);
    const bool detach = usable && area.contains(below) &&
                        below.width() >= mTransport->minimumSizeHint().width() &&
                        !below.intersects(window()->frameGeometry());
    if (detach != mDetached) {
        mDetached = detach;
        if (detach) {
            layout()->removeWidget(mTransport);
            mTransport->setParent(this, Qt::Tool | Qt::FramelessWindowHint |
                                         Qt::WindowDoesNotAcceptFocus);
            mTransport->setAttribute(Qt::WA_ShowWithoutActivating);
        } else {
            mTransport->setParent(this, Qt::Widget);
            static_cast<QVBoxLayout*>(layout())->insertWidget(layout()->count() - 1, mTransport);
        }
        mTransport->show();
    }
    if (detach) mTransport->setGeometry(below);
}

static QRectF stepBadge(QPointF center, const QRect& rect) {
    QRectF badge(0, 0, 30, 23);
    badge.moveCenter({std::clamp(center.x(), 15., std::max(15., rect.width() - 15.)),
                      center.y() < 44 ? center.y() + 31 : center.y() - 31});
    return badge;
}

void MacroPanel::draw(QPainter& painter, const QRect& rect) const {
    if (!mUsable) return;
    const auto pixel = [rect](QPointF p) {
        return QPointF(p.x() * (rect.width() - 1), p.y() * (rect.height() - 1));
    };
    auto steps = mState.steps();
    // Draw the selected handle last, even where several actions share a point.
    for (int n = 0; n <= steps.size(); ++n) {
        if (n == mState.row) continue;
        int i = n == steps.size() ? mState.row : n;
        if (i < 0) continue;
        const auto step = steps.at(i).toObject();
        bool swipe = step.contains("from");
        if (!swipe && !step.contains("point")) continue;
        bool selected = i == mState.row;
        QColor ink = selected ? accent : Qt::white;
        painter.setOpacity(selected ? 1. : .8);
        QPointF start = pixel(point(step[swipe ? "from" : "point"]));
        painter.setPen(QPen(ink, selected ? 4 : 2));
        painter.setBrush(QColor(18, 20, 25, 100));
        if (swipe) {
            QPointF end = pixel(point(step["to"]));
            QLineF line(start, end);
            painter.drawLine(line);
            if (line.length() > 32) {
                auto d = (end - start) / line.length();
                QPointF side(-d.y(), d.x());
                painter.drawLine(end - d * 9, end - d * 21 + side * 6);
                painter.drawLine(end - d * 9, end - d * 21 - side * 6);
            }
            painter.setBrush(Qt::white);
            painter.drawEllipse(end, 9, 9);
        }
        const int radius = swipe ? 9 : 15;
        painter.drawEllipse(start, radius, radius);
        const auto badge = stepBadge(start, rect);
        painter.setPen(Qt::NoPen);
        painter.setBrush(ink);
        painter.drawRoundedRect(badge, 11, 11);
        painter.setPen(Qt::black);
        painter.drawText(badge, Qt::AlignCenter, QString::number(i + 1));
    }
    // Interpret only visual contacts. Never schedule events on the input runtime.
    std::array<std::optional<QPointF>, 8> contacts{};
    int at = 0;
    for (const auto entry : steps) {
        if (at > mTime) break;
        const auto step = entry.toObject();
        const auto op = step["op"];
        const int slot = step["slot"].toInt();
        const int ms = step["durationMs"].toInt();
        if (op == "releaseMacroTouches") contacts = {};
        else if (slot >= 0 && slot < 8 && op != "wait") {
            if (op == "touchUp") contacts[slot].reset();
            else if (op == "touchDown" || op == "touchMove") contacts[slot] = point(step["point"]);
            else if (mTime < at + ms) {
                if (op == "swipe") {
                    auto a = point(step["from"]);
                    contacts[slot] = a + (point(step["to"]) - a) * (double(mTime - at) / ms);
                } else contacts[slot] = point(step["point"]);
            }
        }
        at += ms;
    }
    painter.setOpacity(1.);
    for (const auto& contact : contacts) {
        if (!contact) continue;
        painter.setPen(QPen(accent, 1));
        painter.setBrush(QColor(248, 130, 112, 60));
        painter.drawEllipse(pixel(*contact), 28, 28);
        painter.setBrush(accent);
        painter.drawEllipse(pixel(*contact), 8, 8);
    }
}

std::optional<MacroPanel::Target> MacroPanel::targetAt(QPointF pos, const QRect& rect) const {
    const auto pixels = [&rect](QPointF p) {
        return QPointF((rect.width() - 1) * p.x(), (rect.height() - 1) * p.y());
    };
    const auto steps = mState.steps();
    // Hit-test in reverse paint order. A numbered badge is another handle,
    // useful for grabbing a point right at the edge of the Android view.
    for (int n = int(steps.size()); n >= 0; --n) {
        if (n == mState.row) continue;
        const int i = n == steps.size() ? mState.row : n;
        if (i < 0) continue;
        const auto step = steps.at(i).toObject();
        for (const char* key : {"point", "to", "from"}) {
            if (!step.contains(key)) continue;
            const auto handle = pixels(point(step[key]));
            if (QLineF(pos, handle).length() <= 18 ||
                (QLatin1String(key) != "to" && stepBadge(handle, rect).contains(pos)))
                return Target{i, QString::fromLatin1(key)};
        }
        if (!step.contains("from")) continue;
        const auto start = pixels(point(step["from"]));
        const auto delta = pixels(point(step["to"])) - start;
        const auto length2 = QPointF::dotProduct(delta, delta);
        if (length2 < 1) continue;
        const double t = QPointF::dotProduct(pos - start, delta) / length2;
        if (t > 0 && t < 1 && QLineF(pos, start + t * delta).length() <= 9)
            return Target{i, {}};
    }
    return {};
}

Qt::CursorShape MacroPanel::cursorFor(QPointF pos, const QRect& rect) const {
    if (!mUsable) return Qt::ForbiddenCursor;
    if (!mTool.isEmpty()) return Qt::CrossCursor;
    return targetAt(pos, rect) ? Qt::OpenHandCursor : Qt::ArrowCursor;
}

void MacroPanel::pointer(QPointF pos, const QRect& rect, PointEvent event) {
    if (event == PointEvent::Cancel) {
        if (mDrag) {
            mState = mDrag->before;
            mDrag.reset();
            refresh();
        }
        return;
    }
    if (!mUsable || rect.isEmpty()) return;
    const int w = std::max(1, rect.width() - 1), h = std::max(1, rect.height() - 1);
    const QPointF p(std::clamp(pos.x() / w, 0., 1.), std::clamp(pos.y() / h, 0., 1.));
    if (event == PointEvent::Press) {
        // Applying a typed value rebuilds the steps, which puts the tool away
        // and can move the handle under the pointer.
        const auto tool = mTool;
        const auto target = targetAt(pos, rect);
        commitFields();
        stop();
        if (!tool.isEmpty()) {
            if (mState.macro.value("onPress").toArray().size() +
                mState.macro.value("onRelease").toArray().size() >= 256)
                return warn(trText("At most 256 steps.", "最多 256 步。"));
            insert(tool, p);
            return;
        }
        if (target) {
            select(target->row);
            mDrag = Drag{mState, p, target->field, false};
        }
        return;
    }
    if (!mDrag) return;
    auto steps = mState.steps();
    auto step = steps.at(mState.row).toObject();
    if (mDrag->adding) {
        step.insert(mDrag->field, pair(p));
    } else {
        const auto original = mDrag->before.steps().at(mState.row).toObject();
        auto delta = p - mDrag->start;
        if (mDrag->field.isEmpty()) {
            const auto a = point(original["from"]), b = point(original["to"]);
            delta.setX(std::clamp(delta.x(), -std::min(a.x(), b.x()), 1. - std::max(a.x(), b.x())));
            delta.setY(std::clamp(delta.y(), -std::min(a.y(), b.y()), 1. - std::max(a.y(), b.y())));
            step.insert("from", pair(a + delta));
            step.insert("to", pair(b + delta));
        } else {
            const auto target = point(original[mDrag->field]) + delta;
            step.insert(mDrag->field, pair({std::clamp(target.x(), 0., 1.),
                                           std::clamp(target.y(), 0., 1.)}));
        }
    }
    steps.replace(mState.row, step);
    mState.macro.insert(mState.phase, steps);
    if (event == PointEvent::Release) {
        const auto before = mDrag->before;
        mDrag.reset();
        if (step.contains("from") && step["from"] == step["to"]) {
            mState = before;
            refresh();
            return warn(trText("Drag to a different endpoint.", "请拖到不同的终点。"));
        }
        if (before.macro != mState.macro) remember(before);
        refresh();
    } else {
        syncFields();
        if (repaintCanvas) repaintCanvas();
    }
}

}  // namespace modavd::keymap

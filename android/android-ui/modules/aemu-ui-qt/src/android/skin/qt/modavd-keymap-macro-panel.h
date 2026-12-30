// Copyright 2026 jinghero
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <optional>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;

namespace modavd::keymap {

enum class PointEvent { Press, Move, Release, Cancel };

class MacroPanel final : public QWidget {
public:
    MacroPanel(QWidget* parent, QJsonObject macro, bool release, QString trigger, bool shared, bool controls = false);
    std::function<void()> repaintCanvas;
    std::function<void()> cancel;
    std::function<void()> record;
    std::function<void(QJsonObject)> apply;

    bool holdLoop() const { return mState.macro["mode"] == "holdLoop"; }
    void setTrigger(QJsonObject trigger, const QString& text);
    const QJsonObject& recordedTrigger() const { return mRecorded; }
    bool changed() const;
    void warn(const QString& message);
    void draw(QPainter& painter, const QRect& rect) const;
    void pointer(QPointF pos, const QRect& rect, PointEvent event);
    Qt::CursorShape cursorFor(QPointF pos, const QRect& rect) const;
    void alignCanvas(const QRect& image, bool usable);
    bool escape();

private:
    struct State {
        QJsonObject macro;
        QString phase = "onPress";
        int row = 0;
        QJsonArray steps() const { return macro.value(phase).toArray(); }
    };
    struct Drag {
        State before;
        QPointF start;
        QString field;
        bool adding;
    };
    struct Target {
        int row;
        QString field;
    };
    std::optional<Target> targetAt(QPointF pos, const QRect& rect) const;
    void stop();
    void place(QString op = {});
    void insert(QString op, QPointF point = {});
    void replace(QJsonArray steps, int row);
    void remember(State before);
    void restore(QVector<State>& from, QVector<State>& to);
    void refresh();
    void select(int row);
    void syncFields();
    void expandSelection();
    void togglePlayback();
    void seek(int ms);
    void showTime();
    void commit();
    void configureRun();
    void commitFields();
    int duration(int count = -1) const;
    const QJsonObject mOriginal;
    QJsonObject mRecorded;
    State mState;
    QVector<State> mPast, mFuture;
    std::optional<Drag> mDrag;
    QString mTool;
    bool mUsable = false;
    bool mDetached = false;
    bool mScrubbing = false;
    bool mResume = false;
    int mTime = 0;
    int mStart = 0;
    QTimer mTimer;
    QElapsedTimer mClock;
    QLineEdit* mName;
    QPushButton* mRunMode = nullptr;
    const bool mCanRelease;
    QPushButton *mKey, *mUndo, *mRedo, *mPress, *mRelease, *mPlay;
    QListWidget* mList;
    QLabel *mHint, *mTimeLabel, *mPositionLabel;
    QSpinBox *mMs, *mSlot, *mX[2], *mY[2];
    QWidget *mCoords[2], *mTransport, *mTrack, *mDetails;
    QComboBox* mRate;
    QVector<QPushButton*> mTools;
};

}  // namespace modavd::keymap

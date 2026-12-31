// Copyright 2026 ModAVD contributors. SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QTimer>
#include <array>
#include <functional>
#include <utility>
#include <algorithm>
#include <cmath>

// The manager validates the recording library. Only touch and navigation
// events have a representation here. No physical keyboard events are stored.
class ModavdRecording {
public:
    using Clock = qint64 (*)();
    using Dispatch = std::function<bool(const QString&, int, QPointF)>;
    ModavdRecording(Clock now, Dispatch dispatch, std::function<void()> changed)
        : mNow(now), mDispatch(std::move(dispatch)), mChanged(std::move(changed)) {
        mTimer.setSingleShot(true);
        mTimer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&mTimer, &QTimer::timeout, &mTimer, [this] { advance(); });
    }
    bool active() const { return mMode != Idle; }
    bool playing() const { return mMode == Play; }
    // Whether a capture, paused or not, belongs to this viewport.
    bool captures(int width, int height, int rotation) const {
        return mMode == Record && mView["width"] == width && mView["height"] == height &&
               mView["rotation"] == rotation;
    }
    bool recording() const { return mMode == Record && !mPaused; }
    bool paused() const { return mPaused; }
    bool limited() const { return mLimited; }
    enum class StopReason { Normal, Limit, Late, InputLost, NoContact, Interrupted };
    StopReason takeStopReason() { return std::exchange(mReason, StopReason::Normal); }
    int stoppedStep() const { return mIndex + 1; }
    int count() const { return playing() ? mIndex : int(mEvents.size()); }
    int elapsed() const { return int((mPaused ? mPauseAt : mNow()) - mStart); }
    const QJsonObject& draft() const { return mDraft; }
    void discard() { mDraft = {}; }
    void rememberOptions(const QJsonObject& item) {
        if (!mDraft.isEmpty()) {
            mDraft["name"] = item["name"];
            mDraft["playback"] = item["playback"];
        }
    }

    bool start(const QJsonObject& viewport) {
        if (active() || !mDraft.isEmpty()) return false;
        mMode = Record;
        mLimited = false;
        mView = viewport;
        mEvents = {};
        mStart = mNow();
        mTimer.start(maxTime);
        mChanged();
        return true;
    }

    void touch(const QString& op, qint64 source, QPointF point) {
        if (!recording()) return;
        int slot = 0;
        if (op == "touchDown") {
            for (const auto& finger : mFingers)
                if (finger.down && finger.source == source) return;
            while (slot < 8 && mFingers[slot].down) ++slot;
            if (slot == 8) { limit(); return; }
        } else {
            while (slot < 8 && (!mFingers[slot].down || mFingers[slot].source != source)) ++slot;
            if (slot == 8 || (op == "touchMove" && mFingers[slot].point == point)) return;
        }
        if (!room()) return;
        mFingers[slot] = {op != "touchUp", source, point};
        append(op, slot, point);
    }

    void navigation(const QString& key) {
        if (recording() && room())
            mEvents.append(QJsonObject{{"atMs", elapsed()}, {"op", "systemKey"}, {"key", key}});
    }

    bool play(const QJsonObject& recording) {
        if (active()) return false;
        const auto options = recording["playback"].toObject();
        const auto events = recording["events"].toArray();
        const auto mode = options["loopMode"].toString();
        mSpeed = options["speed"].toDouble();
        mInterval = options["loopIntervalMs"].toInt();
        mDuration = options["loopDurationMs"].toInt();
        mCount = options["loopCount"].toInt();
        if (events.isEmpty() || events.size() > 60000 || mSpeed < .5 || mSpeed > 4 ||
            mInterval < 20 || mInterval > 60000 ||
            !((mode == "count" && mCount > 0 && mCount <= 10000 && !mDuration) ||
              (mode == "duration" && mDuration > 0 && mDuration <= 86400000 && !mCount) ||
              (mode == "manual" && !mDuration && !mCount))) return false;
        mEvents = events;
        mStart = mRound = mNow();
        mMode = Play;
        mIndex = mCompleted = 0;
        mChanged();
        advance();
        return true;
    }

    void pause() {
        if (!active()) return;
        if (!mPaused) {
            mTimer.stop();
            mPauseAt = mNow();
            // A queued timer may not have observed the deadline yet. Finish
            // now so a later resume cannot re-press expired contacts.
            if (playing() && expired(mPauseAt)) {
                stop();
                return;
            }
            mPaused = true;
            release(playing());
        } else {
            const auto gap = mNow() - mPauseAt;
            if (playing()) {
                // Pause already lifted all fingers. Do not press a finger
                // again if its queued release was due when we paused.
                for (int j = mIndex; j < mEvents.size(); ++j) {
                    const auto event = mEvents.at(j).toObject();
                    const auto due = mRound + qRound(event["atMs"].toInt() / mSpeed);
                    if (due > mPauseAt) break;
                    if (mPauseAt - due > 500) { stop(StopReason::Late); return; }
                    const int slot = event["slot"].toInt(-1);
                    if (event["op"] == "touchUp" && slot >= 0 && slot < 8 && mFingers[slot].down)
                        mFingers[slot].lifted = true;
                }
            }
            mStart += gap;
            mPaused = false;
            if (playing()) {
                mRound += gap;
                for (int i = 0; i < 8; ++i) {
                    auto& f = mFingers[i];
                    if (f.down && !f.lifted && !mDispatch("touchDown", i, f.point)) {
                        stop(StopReason::NoContact);
                        return;
                    }
                    if (!playing() || mPaused) return;
                    f.pressed = mNow();
                }
                advance();
            } else mTimer.start(std::max(1, maxTime - elapsed()));
        }
        mChanged();
    }

    // The window took its input away for a moment. The capture goes on, but no
    // finger may stay down in it: the release may never be seen.
    void lift() {
        if (recording()) release(false);
    }

    void stop(StopReason reason = StopReason::Normal) {
        if (!active() || mStopping) return;
        mStopping = true;
        mReason = reason;
        mTimer.stop();
        if (!mPaused) release(false);
        mFingers = {};
        if (mMode == Record && !mEvents.isEmpty()) {
            mDraft = {{"viewport", mView}, {"events", mEvents},
                      {"playback", QJsonObject{{"speed", 1}, {"loopMode", "count"},
                                                {"loopCount", 1}, {"loopIntervalMs", 500}}}};
        }
        mMode = Idle;
        mStopping = false;
        mPaused = false;
        mEvents = {};
        mChanged();
    }

    // One timer per active timeline, never poll an idle instance. Schedule
    // against absolute time and yield before dispatching a second batch.
    void advance() {
        if (!active() || mPaused) return;
        if (recording()) { limit(); return; }
        for (int batch = 0; batch < 128; ++batch) {
            const qint64 now = mNow();
            if (expired(now)) { stop(); return; }
            const auto event = mEvents.at(mIndex).toObject();
            const int at = event["atMs"].toInt(-1);
            const auto op = event["op"].toString();
            const int slot = event["slot"].toInt(-1);
            if (at < 0 || at > maxTime || (op != "systemKey" && (slot < 0 || slot >= 8))) {
                stop();
                return;
            }
            qint64 due = mRound + qRound(at / mSpeed);
            if (op == "touchUp" && !mFingers[slot].lifted) due = std::max(due, mFingers[slot].pressed + 1);
            if (due > now) {
                if (mDuration) due = std::min(due, mStart + mDuration);
                mTimer.start(int(due - now));
                return;
            }
            if (now - due > 500) { stop(StopReason::Late); return; }
            if (op == "systemKey") {
                const auto key = event["key"].toString();
                if ((key != "BACK" && key != "HOME") || !mDispatch(key, -1, {})) { stop(); return; }
            } else {
                auto& f = mFingers[slot];
                const auto p = event["point"].toArray();
                const QPointF point(p.at(0).toDouble(-1), p.at(1).toDouble(-1));
                if (p.size() != 2 || point.x() < 0 || point.x() > 1 || point.y() < 0 || point.y() > 1 ||
                    (op != "touchDown" && op != "touchMove" && op != "touchUp") ||
                    (op == "touchDown") == f.down) { stop(); return; }
                // Output can synchronously cancel this recording. Publish the
                // new state first so cancellation sees every active contact.
                f.point = point;
                f.down = op != "touchUp";
                if (op == "touchDown") f.pressed = now;
                if (f.lifted) {
                    if (!f.down) f.lifted = false;
                } else if (!mDispatch(op, slot, point)) {
                    stop(StopReason::NoContact);
                    return;
                }
            }
            if (!playing() || mPaused) return;
            if (++mIndex == mEvents.size()) {
                if (++mCompleted == mCount) { stop(); return; }
                release(false);
                mRound = now + mInterval;
                mIndex = 0;
            }
        }
        mTimer.start(1);
    }

private:
    struct Finger { bool down = false; qint64 source = 0; QPointF point; qint64 pressed = 0; bool lifted = false; };
    enum { Idle, Record, Play } mMode = Idle;
    static constexpr int maxTime = 3600000;
    Clock mNow;
    Dispatch mDispatch;
    std::function<void()> mChanged;
    QTimer mTimer;
    std::array<Finger, 8> mFingers{};
    QJsonArray mEvents;
    QJsonObject mDraft, mView;
    bool mPaused = false, mLimited = false, mStopping = false;
    qint64 mStart = 0, mRound = 0, mPauseAt = 0;
    int mIndex = 0, mCompleted = 0, mCount = 0, mDuration = 0, mInterval = 0;
    double mSpeed = 1;

    StopReason mReason = StopReason::Normal;
    bool expired(qint64 now) const { return mDuration && now >= mStart + mDuration; }
    void limit() { mLimited = true; stop(StopReason::Limit); }
    bool room() {
        // Reserve room to close every live finger, including on interruption.
        if (mEvents.size() < 60000 - 8 && elapsed() < maxTime) return true;
        limit();
        return false;
    }
    void append(const QString& op, int slot, QPointF p) {
        mEvents.append(QJsonObject{{"atMs", std::min(maxTime, elapsed())}, {"op", op},
                                  {"slot", slot}, {"point", QJsonArray{p.x(), p.y()}}});
    }
    void release(bool keep) {
        for (int i = 0; i < 8; ++i) {
            auto& f = mFingers[i];
            if (!f.down || f.lifted) continue;
            if (!keep) f.down = false;
            if (playing()) mDispatch("touchUp", i, f.point);
            else append("touchUp", i, f.point);
        }
    }
};

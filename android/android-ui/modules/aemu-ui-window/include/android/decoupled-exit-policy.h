// Copyright 2026 ClozyA
// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace android {

// Arbitrates decoupled-client (fishtank) window exit between two paths:
//   1. Active shutdown (SafeShutdown): polls the gRPC channel and quits once
//      the channel has stayed down for |downPollsToQuit| consecutive polls.
//   2. Involuntary engine exit: quits only when the OS process watcher confirms
//      the engine process has exited. Stream disconnects or transient gRPC
//      outages never start polling or trigger an involuntary exit, even when no
//      process handle is available (the manager's timeout remains the fallback).
class DecoupledExitPolicy {
public:
    static constexpr int kDefaultDownPollsToQuit = 10;

    enum class Action {
        None,
        QuitActiveShutdown,
        QuitEngineExited,
    };

    explicit DecoupledExitPolicy(int downPollsToQuit = kDefaultDownPollsToQuit)
        : mDownPollsToQuit(downPollsToQuit > 0 ? downPollsToQuit : 1) {}

    // User initiated SafeShutdown in decoupled client mode.
    // Returns true if the caller should start the gRPC poll timer.
    bool onSafeShutdownStarted() {
        if (mQuitTriggered) {
            return false;
        }
        mSafeShutdownActive = true;
        mDownPolls = 0;
        mPollTimerRunning = true;
        return true;
    }

    // Stream disconnect in decoupled client mode. Never starts gRPC exit
    // polling or quits on its own: a live engine can drop a stream or stall
    // RPCs without exiting.
    Action onStreamDisconnected() { return Action::None; }

    // Periodic gRPC channel poll tick. Only active during SafeShutdown;
    // outside SafeShutdown, stops any running timer and never quits.
    Action onChannelPoll(bool channelUp, bool* shouldStopTimer = nullptr) {
        if (shouldStopTimer) {
            *shouldStopTimer = false;
        }
        if (mQuitTriggered || !mSafeShutdownActive) {
            if (mPollTimerRunning) {
                mPollTimerRunning = false;
                if (shouldStopTimer) {
                    *shouldStopTimer = true;
                }
            }
            mDownPolls = 0;
            return Action::None;
        }
        if (channelUp) {
            mDownPolls = 0;
            return Action::None;
        }
        if (++mDownPolls < mDownPollsToQuit) {
            return Action::None;
        }
        mPollTimerRunning = false;
        mQuitTriggered = true;
        if (shouldStopTimer) {
            *shouldStopTimer = true;
        }
        return Action::QuitActiveShutdown;
    }

    // OS process watcher confirmed the engine process has exited.
    Action onProcessExited(bool* shouldStopTimer = nullptr) {
        if (shouldStopTimer) {
            *shouldStopTimer = false;
        }
        if (mQuitTriggered) {
            return Action::None;
        }
        mQuitTriggered = true;
        mEngineExited = true;
        if (mPollTimerRunning) {
            mPollTimerRunning = false;
            if (shouldStopTimer) {
                *shouldStopTimer = true;
            }
        }
        return mSafeShutdownActive ? Action::QuitActiveShutdown
                                   : Action::QuitEngineExited;
    }

    void markClosed() {
        mQuitTriggered = true;
        mPollTimerRunning = false;
    }

    bool pollTimerRunning() const { return mPollTimerRunning; }
    bool engineExited() const { return mEngineExited; }
    bool quitTriggered() const { return mQuitTriggered; }

private:
    int mDownPollsToQuit;
    int mDownPolls = 0;
    bool mSafeShutdownActive = false;
    bool mPollTimerRunning = false;
    bool mEngineExited = false;
    bool mQuitTriggered = false;
};

}  // namespace android

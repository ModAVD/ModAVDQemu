// Copyright 2026 ClozyA
// SPDX-License-Identifier: Apache-2.0

#include "android/decoupled-exit-policy.h"

#include <gtest/gtest.h>

namespace android {
namespace {

using Action = DecoupledExitPolicy::Action;

TEST(DecoupledExitPolicyTest,
     StreamDisconnectAndLongChannelOutageDoNotQuitLiveEngine) {
    DecoupledExitPolicy policy(/*downPollsToQuit=*/10);

    // Stream disconnects while the engine process is still alive.
    EXPECT_EQ(Action::None, policy.onStreamDisconnected());
    EXPECT_FALSE(policy.pollTimerRunning());
    EXPECT_FALSE(policy.quitTriggered());

    // Even if gRPC is unreachable for well over 5 seconds (20 polls),
    // the involuntary path must not quit a live engine.
    for (int i = 0; i < 20; ++i) {
        bool stopTimer = false;
        EXPECT_EQ(Action::None, policy.onChannelPoll(false, &stopTimer));
        EXPECT_FALSE(policy.pollTimerRunning());
        EXPECT_FALSE(policy.quitTriggered());
    }

    // Once the engine process actually exits, quit exactly once.
    bool stopTimer = false;
    EXPECT_EQ(Action::QuitEngineExited, policy.onProcessExited(&stopTimer));
    EXPECT_FALSE(stopTimer);
    EXPECT_TRUE(policy.engineExited());
    EXPECT_TRUE(policy.quitTriggered());

    // Duplicate process-exit notifications are ignored.
    EXPECT_EQ(Action::None, policy.onProcessExited(&stopTimer));
}

TEST(DecoupledExitPolicyTest,
     StreamDisconnectRecoveryAndSubsequentOutageDoNotQuitLiveEngine) {
    DecoupledExitPolicy policy(/*downPollsToQuit=*/10);

    // First disconnect while engine is alive.
    EXPECT_EQ(Action::None, policy.onStreamDisconnected());
    EXPECT_FALSE(policy.pollTimerRunning());

    // Transient channel outage followed by recovery to READY/IDLE.
    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(Action::None, policy.onChannelPoll(false));
    }
    EXPECT_EQ(Action::None, policy.onChannelPoll(true));
    EXPECT_FALSE(policy.pollTimerRunning());

    // Later unrelated channel outage without any new disconnect callback
    // still must not quit the window while the engine process is alive.
    for (int i = 0; i < 20; ++i) {
        EXPECT_EQ(Action::None, policy.onChannelPoll(false));
    }
    EXPECT_FALSE(policy.quitTriggered());

    // Real process exit triggers a single quit.
    EXPECT_EQ(Action::QuitEngineExited, policy.onProcessExited());
    EXPECT_EQ(Action::None, policy.onProcessExited());
}

TEST(DecoupledExitPolicyTest, ActiveSafeShutdownPollsAndQuitsOnceAfterThreshold) {
    DecoupledExitPolicy policy(/*downPollsToQuit=*/10);

    ASSERT_TRUE(policy.onSafeShutdownStarted());
    EXPECT_TRUE(policy.pollTimerRunning());

    // Transient outage then recovery resets the consecutive down counter.
    for (int i = 0; i < 9; ++i) {
        bool stopTimer = false;
        EXPECT_EQ(Action::None, policy.onChannelPoll(false, &stopTimer));
        EXPECT_FALSE(stopTimer);
    }
    {
        bool stopTimer = false;
        EXPECT_EQ(Action::None, policy.onChannelPoll(true, &stopTimer));
        EXPECT_FALSE(stopTimer);
        EXPECT_TRUE(policy.pollTimerRunning());
    }

    // 10 consecutive failed polls after SafeShutdown trigger active quit.
    for (int i = 0; i < 9; ++i) {
        bool stopTimer = false;
        EXPECT_EQ(Action::None, policy.onChannelPoll(false, &stopTimer));
        EXPECT_FALSE(stopTimer);
    }
    bool stopTimer = false;
    EXPECT_EQ(Action::QuitActiveShutdown, policy.onChannelPoll(false, &stopTimer));
    EXPECT_TRUE(stopTimer);
    EXPECT_FALSE(policy.pollTimerRunning());
    EXPECT_TRUE(policy.quitTriggered());

    // Later process-exit signal must not trigger a second quit.
    EXPECT_EQ(Action::None, policy.onProcessExited(&stopTimer));
}

TEST(DecoupledExitPolicyTest,
     ActiveSafeShutdownQuitsOnceWhenProcessExitsBeforePollThreshold) {
    DecoupledExitPolicy policy(/*downPollsToQuit=*/10);

    ASSERT_TRUE(policy.onSafeShutdownStarted());
    EXPECT_TRUE(policy.pollTimerRunning());
    EXPECT_EQ(Action::None, policy.onChannelPoll(false));

    bool stopTimer = false;
    EXPECT_EQ(Action::QuitActiveShutdown, policy.onProcessExited(&stopTimer));
    EXPECT_TRUE(stopTimer);
    EXPECT_FALSE(policy.pollTimerRunning());
    EXPECT_TRUE(policy.engineExited());
    EXPECT_TRUE(policy.quitTriggered());

    // Subsequent polls and duplicate process-exit signals are no-ops.
    EXPECT_EQ(Action::None, policy.onChannelPoll(false, &stopTimer));
    EXPECT_EQ(Action::None, policy.onProcessExited(&stopTimer));
}

TEST(DecoupledExitPolicyTest, MarkClosedSuppressesLaterQuitActions) {
    DecoupledExitPolicy policy(/*downPollsToQuit=*/10);

    policy.markClosed();
    EXPECT_FALSE(policy.onSafeShutdownStarted());
    EXPECT_EQ(Action::None, policy.onProcessExited());
    EXPECT_EQ(Action::None, policy.onChannelPoll(false));
}

}  // namespace
}  // namespace android

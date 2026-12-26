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
#include "android/window-seen.h"

#include <gtest/gtest.h>

using android::WindowSeen;
using Answer = WindowSeen::Answer;

namespace {

constexpr unsigned long kConsoleConnect = 1;
constexpr unsigned long kConsoleDisconnect = 2;
constexpr unsigned long kRemoteConnect = 3;
constexpr unsigned long kRemoteDisconnect = 4;
constexpr unsigned long kLogon = 5;
constexpr unsigned long kLock = 7;
constexpr unsigned long kUnlock = 8;

constexpr unsigned long kOff = 0;
constexpr unsigned long kOn = 1;
constexpr unsigned long kDimmed = 2;

const WindowSeen::Session kUnknown;
const WindowSeen::Session kInUse = {Answer::No, Answer::No};
const WindowSeen::Session kLocked = {Answer::Yes, Answer::No};

WindowSeen shownWindow() {
    WindowSeen w;
    w.newWindow(kInUse);
    w.windowIs(true, false);
    return w;
}

}  // namespace

TEST(WindowSeen, CountsAsSeenUntilItIsShown) {
    WindowSeen w;
    EXPECT_TRUE(w.seen());
    w.newWindow(kUnknown);
    EXPECT_TRUE(w.seen());
    w.windowIs(false, false);
    EXPECT_TRUE(w.seen());
    w.windowIs(false, true);
    EXPECT_TRUE(w.seen());
    w.windowIs(true, false);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, HiddenFromOutside) {
    WindowSeen w = shownWindow();
    w.windowIs(false, false);
    EXPECT_FALSE(w.seen());
    // Input can only come from other windows of the program.
    w.used();
    EXPECT_FALSE(w.seen());
    w.windowIs(true, false);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, OnAnotherVirtualDesktop) {
    WindowSeen w = shownWindow();
    w.windowIs(true, true);
    EXPECT_FALSE(w.seen());
    w.windowIs(true, false);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, LockedSession) {
    WindowSeen w = shownWindow();
    w.sessionChanged(kLock);
    EXPECT_FALSE(w.seen());
    EXPECT_TRUE(w.sessionAway());
    w.sessionChanged(kLogon);
    EXPECT_FALSE(w.seen());
    w.sessionChanged(kUnlock);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, DisconnectedSession) {
    WindowSeen w = shownWindow();
    w.sessionChanged(kRemoteDisconnect);
    EXPECT_FALSE(w.seen());
    w.sessionChanged(kConsoleConnect);
    EXPECT_TRUE(w.seen());

    // Taken over by remote desktop, whichever message comes first.
    w.sessionChanged(kConsoleDisconnect);
    w.sessionChanged(kLock);
    w.sessionChanged(kRemoteConnect);
    EXPECT_FALSE(w.seen());
    w.sessionChanged(kUnlock);
    EXPECT_TRUE(w.seen());
    w.sessionChanged(kLock);
    w.sessionChanged(kRemoteConnect);
    w.sessionChanged(kConsoleDisconnect);
    w.sessionChanged(kUnlock);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, OnlyADisplayThatIsOffCounts) {
    WindowSeen w = shownWindow();
    w.displayChanged(kDimmed);
    EXPECT_TRUE(w.seen());
    w.displayChanged(kOff);
    EXPECT_FALSE(w.seen());
    EXPECT_TRUE(w.displayOff());
    w.displayChanged(kDimmed);
    EXPECT_TRUE(w.seen());
    w.displayChanged(kOff);
    w.displayChanged(kOn);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, SomebodyMayLookAtAVirtualDisplayWhileTheMonitorsAreOff) {
    WindowSeen w = shownWindow();
    w.virtualDisplay(true);
    w.displayChanged(kOff);
    EXPECT_TRUE(w.seen());
    EXPECT_FALSE(w.nobodyThere());
    // It goes away, and comes back.
    w.virtualDisplay(false);
    EXPECT_FALSE(w.seen());
    w.virtualDisplay(true);
    EXPECT_TRUE(w.seen());

    // Everything else still counts.
    w.sessionChanged(kLock);
    EXPECT_FALSE(w.seen());
    w.sessionChanged(kUnlock);
    w.windowIs(false, false);
    EXPECT_FALSE(w.seen());
}

TEST(WindowSeen, VirtualAdapters) {
    // Remote control programs, remote desktop, a virtual machine.
    EXPECT_TRUE(WindowSeen::isVirtualAdapter(L"\\\\?\\ROOT#DISPLAY#0002#{5b}"));
    EXPECT_TRUE(WindowSeen::isVirtualAdapter(L"\\\\?\\SWD#RemoteDisplayEnum#"));
    EXPECT_TRUE(WindowSeen::isVirtualAdapter(L"\\\\?\\VMBUS#{da0a7802}"));
    EXPECT_TRUE(WindowSeen::isVirtualAdapter(L"\\\\?\\PC"));
    EXPECT_TRUE(WindowSeen::isVirtualAdapter(L""));
    // Graphics cards, those of ARM PCs, and USB docks.
    EXPECT_FALSE(WindowSeen::isVirtualAdapter(L"\\\\?\\PCI#VEN_10DE&DEV_2783"));
    EXPECT_FALSE(WindowSeen::isVirtualAdapter(L"\\\\?\\pci#ven_1002&dev_164e"));
    EXPECT_FALSE(WindowSeen::isVirtualAdapter(L"\\\\?\\ACPI#QCOM0C36#0"));
    EXPECT_FALSE(WindowSeen::isVirtualAdapter(L"\\\\?\\USB#VID_17E9&PID_6000"));
}

TEST(WindowSeen, FirstStateOfTheSession) {
    WindowSeen w;
    w.newWindow(kLocked);
    EXPECT_FALSE(w.seen());
    w.windowIs(true, false);
    EXPECT_FALSE(w.seen());
    w.sessionChanged(kUnlock);
    EXPECT_TRUE(w.seen());

    w.newWindow({Answer::Unknown, Answer::Yes});
    EXPECT_FALSE(w.seen());
    w.newWindow(kUnknown);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, UseEndsWhatWindowsSaidUntilItSaysMore) {
    WindowSeen w = shownWindow();
    w.sessionChanged(kLock);
    w.sessionChanged(kRemoteDisconnect);
    w.displayChanged(kOff);
    w.used();
    EXPECT_TRUE(w.seen());
    // Asking again must not take the picture away from who uses the window.
    w.askedAgain({Answer::Yes, Answer::Yes}, false);
    EXPECT_TRUE(w.seen());
    w.displayChanged(kOff);
    EXPECT_FALSE(w.seen());
    w.used();
    w.sessionChanged(kLock);
    EXPECT_FALSE(w.seen());
}

TEST(WindowSeen, WindowsActivatesItOnALockedPc) {
    // Started on a locked PC: the first show activates the window, but not in
    // the foreground. Input may have gone to the lock screen.
    WindowSeen w;
    w.newWindow(kLocked);
    w.windowIs(true, false);
    w.activated(false, false);
    EXPECT_FALSE(w.seen());
    w.activated(false, true);
    EXPECT_FALSE(w.seen());
    w.askedAgain(kLocked, true);
    EXPECT_FALSE(w.seen());
    w.sessionChanged(kUnlock);
    EXPECT_TRUE(w.seen());

    // The same after a disconnected remote desktop.
    w.newWindow({Answer::Unknown, Answer::Yes});
    w.windowIs(true, false);
    w.activated(false, false);
    EXPECT_FALSE(w.seen());

    // The unlock message got lost: only the unlocked PC has the window in the
    // foreground.
    w.activated(true, true);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, NothingButInputIsUseWhileTheDisplayIsOff) {
    // Started or activated by a script at night, under a mouse that lies still.
    WindowSeen w = shownWindow();
    w.displayChanged(kOff);
    w.activated(true, false);
    EXPECT_FALSE(w.seen());
    w.mouseMoved(false);
    EXPECT_FALSE(w.seen());
    w.mouseMoved(true);
    EXPECT_TRUE(w.seen());

    w.displayChanged(kOff);
    w.activated(true, true);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, AskingAgainEndsWhatIsOver) {
    WindowSeen w = shownWindow();
    w.sessionChanged(kLock);
    w.askedAgain(kLocked, true);
    EXPECT_FALSE(w.seen());
    w.askedAgain(kUnknown, true);
    EXPECT_FALSE(w.seen());
    w.askedAgain(kInUse, false);
    EXPECT_TRUE(w.seen());

    w.sessionChanged(kConsoleDisconnect);
    w.askedAgain({Answer::Unknown, Answer::No}, false);
    EXPECT_TRUE(w.seen());

    w.displayChanged(kOff);
    w.askedAgain(kInUse, false);
    EXPECT_FALSE(w.seen());
    w.askedAgain(kUnknown, true);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, EveryReasonCountsOnItsOwn) {
    WindowSeen w = shownWindow();
    w.sessionChanged(kLock);
    w.displayChanged(kOff);
    w.windowIs(false, true);
    w.sessionChanged(kUnlock);
    EXPECT_FALSE(w.seen());
    w.displayChanged(kOn);
    EXPECT_FALSE(w.seen());
    w.windowIs(true, true);
    EXPECT_FALSE(w.seen());
    w.windowIs(true, false);
    EXPECT_TRUE(w.seen());
}

TEST(WindowSeen, ANewNativeWindowStartsOver) {
    WindowSeen w = shownWindow();
    w.windowIs(false, true);
    w.displayChanged(kOff);
    EXPECT_FALSE(w.seen());
    w.newWindow(kInUse);
    EXPECT_TRUE(w.seen());
    w.windowIs(false, false);
    EXPECT_TRUE(w.seen());
}

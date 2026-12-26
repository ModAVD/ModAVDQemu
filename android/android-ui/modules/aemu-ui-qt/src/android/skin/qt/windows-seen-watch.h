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

#include <windows.h>

#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QTimer>

#include <functional>

#include "android/window-seen.h"

class QWidget;

// Notices when nobody can see a top-level window although Qt takes it for a
// visible one: another program hid it (the manager does, for its boss key and
// for silent automation), it is on another virtual desktop, the session is
// locked or disconnected, or the display is off and no virtual display is in
// use. WindowSeen has the rule.
//
// Windows reports all of it, so nothing runs while the window can be seen.
// One per program, on the UI thread.
class WindowsSeenWatch final : public QObject, public QAbstractNativeEventFilter {
public:
    // |changed| is called whenever seen() has changed.
    WindowsSeenWatch(QWidget* window, std::function<void()> changed);
    ~WindowsSeenWatch() override;

    void start();
    bool seen() const { return mSeen.seen(); }

    bool nativeEventFilter(const QByteArray& type, void* message,
                           qintptr* result) override;

protected:
    bool eventFilter(QObject* target, QEvent* event) override;

private:
    static void CALLBACK cloakChanged(HWINEVENTHOOK, DWORD, HWND hwnd,
                                      LONG object, LONG, DWORD, DWORD);

    // Registers the present native window, if there is one.
    void attach();
    void detach();
    void readWindow();
    void askAgain();
    void report();
    // Looks whether |msg| comes from somebody who uses the program.
    void lookForUse(const MSG& msg);

    QWidget* const mWindow;
    const std::function<void()> mChanged;
    android::WindowSeen mSeen;
    bool mReported = true;
    HWND mHwnd = nullptr;
    HPOWERNOTIFY mDisplayNotify = nullptr;
    HWINEVENTHOOK mCloakHook = nullptr;
    // When Windows last said that nobody is there.
    DWORD mNobodyTick = 0;
    QTimer mAskAgain;
};

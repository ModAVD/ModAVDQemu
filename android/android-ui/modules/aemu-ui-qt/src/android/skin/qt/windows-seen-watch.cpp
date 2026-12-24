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
#include "android/skin/qt/windows-seen-watch.h"

#include <QApplication>
#include <QEvent>
#include <QWidget>

#include <utility>

namespace {

// How often Windows is asked again while the window cannot be seen, in case a
// notification got lost.
constexpr int kAskAgainMs = 2000;

}  // namespace

WindowsSeenWatch::WindowsSeenWatch(QWidget* window,
                                   std::function<void()> changed)
    : mWindow(window), mChanged(std::move(changed)) {
    mAskAgain.setInterval(kAskAgainMs);
    connect(&mAskAgain, &QTimer::timeout, this, [this] { askAgain(); });
}

WindowsSeenWatch::~WindowsSeenWatch() = default;

void WindowsSeenWatch::start() {
    qApp->installNativeEventFilter(this);
    mWindow->installEventFilter(this);
    attach();
}

bool WindowsSeenWatch::eventFilter(QObject*, QEvent* event) {
    if (event->type() == QEvent::WinIdChange) {
        attach();
    }
    return false;
}

void WindowsSeenWatch::attach() {
    mHwnd = reinterpret_cast<HWND>(mWindow->internalWinId());
    mSeen.newWindow();
    if (mHwnd) {
        readWindow();
    }
    report();
}

void WindowsSeenWatch::readWindow() {
    mSeen.windowIs(IsWindowVisible(mHwnd));
}

void WindowsSeenWatch::askAgain() {
    if (mHwnd) {
        readWindow();
    }
    report();
}

void WindowsSeenWatch::report() {
    const bool seen = mSeen.seen();
    if (seen == mReported) {
        return;
    }
    mReported = seen;
    if (seen) {
        mAskAgain.stop();
    } else {
        mAskAgain.start();
    }
    mChanged();
}

bool WindowsSeenWatch::nativeEventFilter(const QByteArray& type, void* message,
                                         qintptr*) {
    if (type != "windows_generic_MSG") {
        return false;
    }
    const auto& msg = *static_cast<const MSG*>(message);
    if (!mHwnd || msg.hwnd != mHwnd) {
        return false;
    }
    if (msg.message == WM_WINDOWPOSCHANGED) {
        // Comes after every way to show or hide a window, and unlike
        // WM_SHOWWINDOW when it is done.
        readWindow();
        report();
    } else if (msg.message == WM_DESTROY) {
        mHwnd = nullptr;
    }
    return false;
}

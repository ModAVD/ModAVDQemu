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

#include <cstddef>

namespace android {

// Whether anybody can see the window, from what Windows says about the window,
// the session and the display. Without any windowing system, so that it can be
// tested on its own; WindowsSeenWatch feeds it.
//
// A wrong "seen" only costs some work, a wrong "not seen" freezes a picture
// that somebody looks at. So whatever is not known counts as seen.
class WindowSeen {
public:
    enum class Answer { Unknown, No, Yes };

    // What Windows answers when it is asked about the session.
    struct Session {
        Answer locked = Answer::Unknown;
        Answer disconnected = Answer::Unknown;
    };

    // The native window is a new one, in |session|. It has yet to be shown.
    void newWindow(const Session& session) {
        *this = WindowSeen();
        mLocked = session.locked == Answer::Yes;
        mDisconnected = session.disconnected == Answer::Yes;
    }

    // The present state of the window. It counts from when the window was
    // visible for the first time: until then nobody has hidden it.
    void windowIs(bool visible, bool cloaked) {
        mShown = mShown || visible;
        mHidden = mShown && !visible;
        mCloaked = mShown && cloaked;
    }

    // WM_WTSSESSION_CHANGE, with its WTS_* code.
    void sessionChanged(unsigned long code) {
        switch (code) {
            case 1:  // WTS_CONSOLE_CONNECT
            case 3:  // WTS_REMOTE_CONNECT
                mDisconnected = false;
                break;
            case 2:  // WTS_CONSOLE_DISCONNECT
            case 4:  // WTS_REMOTE_DISCONNECT
                mDisconnected = true;
                break;
            case 7:  // WTS_SESSION_LOCK
                mLocked = true;
                break;
            case 8:  // WTS_SESSION_UNLOCK, by somebody who is connected
                mLocked = false;
                mDisconnected = false;
                break;
            default:
                break;
        }
    }

    // GUID_SESSION_DISPLAY_STATUS: 0 off, 1 on, 2 dimmed.
    void displayChanged(unsigned long status) { mDisplayOff = status == 0; }

    // Windows shows the desktop on a virtual display, such as one that a
    // remote control program added. It says "off" for all displays together,
    // so somebody may look at that one while the monitors are off.
    void virtualDisplay(bool active) { mVirtualDisplay = active; }

    // Whether the display adapter with this device path is something else than
    // hardware that monitors are plugged into.
    static bool isVirtualAdapter(const wchar_t* devicePath) {
        const wchar_t* const hardware[] = {L"\\\\?\\PCI#", L"\\\\?\\ACPI#",
                                           L"\\\\?\\USB#"};
        for (const wchar_t* bus : hardware) {
            size_t i = 0;
            while (bus[i] && upper(devicePath[i]) == bus[i]) {
                ++i;
            }
            if (!bus[i]) {
                return false;
            }
        }
        return true;
    }

    // Somebody uses the window, whatever Windows said about the session and
    // the display. That holds until Windows reports the next change.
    void used() { mLocked = mDisconnected = mDisplayOff = false; }

    // The window was activated, or got a mouse move. Windows also does both by
    // itself when it shows, hides or closes a window: with the display off, and
    // on a locked PC, where an active window is not in the foreground. So it
    // only counts as use if the computer got input since Windows last said
    // that nobody is there.
    void activated(bool inForeground, bool inputSince) {
        if (inForeground && inputSince) {
            used();
        }
    }
    void mouseMoved(bool inputSince) {
        if (inputSince) {
            used();
        }
    }

    // Asked again, in case a notification got lost. This only ends a state,
    // as used() may have ended it for a good reason. Input turns the display
    // on.
    void askedAgain(const Session& session, bool inputSince) {
        mLocked = mLocked && session.locked != Answer::No;
        mDisconnected = mDisconnected && session.disconnected != Answer::No;
        mDisplayOff = mDisplayOff && !inputSince;
    }

    bool sessionAway() const { return mLocked || mDisconnected; }
    bool displayOff() const { return mDisplayOff; }
    // Nobody is there, so that used() would change something.
    bool nobodyThere() const {
        return sessionAway() || (mDisplayOff && !mVirtualDisplay);
    }
    bool seen() const {
        return !mHidden && !mCloaked && !nobodyThere();
    }

private:
    static wchar_t upper(wchar_t c) {
        return c >= L'a' && c <= L'z' ? c - L'a' + L'A' : c;
    }

    bool mShown = false;
    bool mHidden = false;
    bool mCloaked = false;
    bool mLocked = false;
    bool mDisconnected = false;
    bool mDisplayOff = false;
    bool mVirtualDisplay = false;
};

}  // namespace android

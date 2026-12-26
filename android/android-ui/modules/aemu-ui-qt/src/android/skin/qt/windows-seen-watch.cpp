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

#include <wtsapi32.h>

#include <QApplication>
#include <QEvent>
#include <QWidget>

#include <cstring>
#include <utility>
#include <vector>

using android::WindowSeen;

namespace {

// How often Windows is asked again while the window cannot be seen, in case a
// notification got lost.
constexpr int kAskAgainMs = 2000;

// GUID_SESSION_DISPLAY_STATUS, which is only declared in winnt.h.
constexpr GUID kDisplayStatus = {
        0x2b84c20e, 0xad23, 0x4ddf,
        {0x93, 0xdb, 0x05, 0xff, 0xbd, 0x7e, 0xfc, 0xa5}};

WindowsSeenWatch* sWatch = nullptr;

template <typename Fn>
Fn systemFunction(const wchar_t* dll, const char* name) {
    const HMODULE module =
            LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return module ? reinterpret_cast<Fn>(GetProcAddress(module, name))
                  : nullptr;
}

bool isCloaked(HWND hwnd) {
    using Fn = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
    static const auto getAttribute =
            systemFunction<Fn>(L"dwmapi.dll", "DwmGetWindowAttribute");
    constexpr DWORD kCloaked = 14;  // DWMWA_CLOAKED
    DWORD cloaked = 0;
    return getAttribute &&
           SUCCEEDED(getAttribute(hwnd, kCloaked, &cloaked, sizeof(cloaked))) &&
           cloaked != 0;
}

void notifySession(HWND hwnd, bool on) {
    static const auto add = systemFunction<BOOL(WINAPI*)(HWND, DWORD)>(
            L"wtsapi32.dll", "WTSRegisterSessionNotification");
    static const auto remove = systemFunction<BOOL(WINAPI*)(HWND)>(
            L"wtsapi32.dll", "WTSUnRegisterSessionNotification");
    if (on && add) {
        add(hwnd, NOTIFY_FOR_THIS_SESSION);
    } else if (!on && remove) {
        remove(hwnd);
    }
}

WindowSeen::Session askSession() {
    static const auto query = systemFunction<decltype(&WTSQuerySessionInformationW)>(
            L"wtsapi32.dll", "WTSQuerySessionInformationW");
    static const auto release = systemFunction<decltype(&WTSFreeMemory)>(
            L"wtsapi32.dll", "WTSFreeMemory");
    WindowSeen::Session session;
    LPWSTR buffer = nullptr;
    DWORD bytes = 0;
    if (!query || !release ||
        !query(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx,
               &buffer, &bytes)) {
        return session;
    }
    const auto* info = reinterpret_cast<const WTSINFOEXW*>(buffer);
    if (bytes >= sizeof(*info) && info->Level == 1) {
        using Answer = WindowSeen::Answer;
        const auto& level = info->Data.WTSInfoExLevel1;
        session.disconnected = level.SessionState == WTSDisconnected
                                       ? Answer::Yes
                                       : Answer::No;
        // A third value says that Windows does not know.
        if (level.SessionFlags == WTS_SESSIONSTATE_LOCK) {
            session.locked = Answer::Yes;
        } else if (level.SessionFlags == WTS_SESSIONSTATE_UNLOCK) {
            session.locked = Answer::No;
        }
    }
    release(buffer);
    return session;
}

// Whether the desktop is on a virtual display. Not known counts as yes.
bool onVirtualDisplay() {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG result = ERROR_INSUFFICIENT_BUFFER;
    // The displays can change between the two calls.
    for (int i = 0; i < 3 && result == ERROR_INSUFFICIENT_BUFFER; ++i) {
        UINT32 pathCount = 0;
        UINT32 modeCount = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount,
                                        &modeCount) != ERROR_SUCCESS) {
            return true;
        }
        paths.resize(pathCount);
        modes.resize(modeCount);
        result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount,
                                    paths.data(), &modeCount, modes.data(),
                                    nullptr);
        paths.resize(result == ERROR_SUCCESS ? pathCount : 0);
    }
    if (result != ERROR_SUCCESS) {
        return true;
    }
    for (const auto& path : paths) {
        const auto technology = path.targetInfo.outputTechnology;
        if (technology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_MIRACAST ||
            technology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED ||
            technology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL) {
            return true;
        }
        // The driver of a virtual display chooses the technology and may well
        // say HDMI. The bus of its adapter tells.
        DISPLAYCONFIG_ADAPTER_NAME adapter = {};
        adapter.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME;
        adapter.header.size = sizeof(adapter);
        adapter.header.adapterId = path.targetInfo.adapterId;
        if (DisplayConfigGetDeviceInfo(&adapter.header) != ERROR_SUCCESS ||
            WindowSeen::isVirtualAdapter(adapter.adapterDevicePath)) {
            return true;
        }
    }
    return false;
}

bool inputSince(DWORD tick) {
    LASTINPUTINFO info = {sizeof(info)};
    // Not known counts as somebody being there.
    return !GetLastInputInfo(&info) ||
           static_cast<LONG>(info.dwTime - tick) > 0;
}

}  // namespace

WindowsSeenWatch::WindowsSeenWatch(QWidget* window,
                                   std::function<void()> changed)
    : mWindow(window), mChanged(std::move(changed)) {
    mAskAgain.setInterval(kAskAgainMs);
    connect(&mAskAgain, &QTimer::timeout, this, [this] { askAgain(); });
}

WindowsSeenWatch::~WindowsSeenWatch() {
    if (mCloakHook) {
        UnhookWinEvent(mCloakHook);
    }
    sWatch = nullptr;
    detach();
}

void WindowsSeenWatch::start() {
    sWatch = this;
    qApp->installNativeEventFilter(this);
    // The last one installed comes first. The main loop installs its own filter
    // when it starts, and that keeps the mapped keys: go in front of it.
    QTimer::singleShot(0, this,
                       [this] { qApp->installNativeEventFilter(this); });
    mWindow->installEventFilter(this);
    // The shell cloaks the window when the virtual desktop changes. The hook
    // is for all processes, as the event may count as the shell's own; it is
    // a rare one.
    mCloakHook = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED,
                                 nullptr, &WindowsSeenWatch::cloakChanged, 0, 0,
                                 WINEVENT_OUTOFCONTEXT);
    attach();
}

// static
void CALLBACK WindowsSeenWatch::cloakChanged(HWINEVENTHOOK, DWORD, HWND hwnd,
                                             LONG object, LONG, DWORD, DWORD) {
    if (sWatch && hwnd && hwnd == sWatch->mHwnd && object == OBJID_WINDOW) {
        sWatch->readWindow();
        sWatch->report();
    }
}

bool WindowsSeenWatch::eventFilter(QObject*, QEvent* event) {
    if (event->type() == QEvent::WinIdChange) {
        attach();
    }
    return false;
}

void WindowsSeenWatch::attach() {
    detach();
    mHwnd = reinterpret_cast<HWND>(mWindow->internalWinId());
    mSeen.newWindow({});
    if (mHwnd) {
        // Registered first, so that no change gets lost in between.
        notifySession(mHwnd, true);
        mSeen.newWindow(askSession());
        mSeen.virtualDisplay(onVirtualDisplay());
        mNobodyTick = GetTickCount();
        // Windows answers with the present status at once.
        mDisplayNotify = RegisterPowerSettingNotification(
                mHwnd, &kDisplayStatus, DEVICE_NOTIFY_WINDOW_HANDLE);
        readWindow();
    }
    report();
}

void WindowsSeenWatch::detach() {
    if (mDisplayNotify) {
        UnregisterPowerSettingNotification(mDisplayNotify);
        mDisplayNotify = nullptr;
    }
    if (mHwnd) {
        notifySession(mHwnd, false);
        mHwnd = nullptr;
    }
}

void WindowsSeenWatch::readWindow() {
    mSeen.windowIs(IsWindowVisible(mHwnd), isCloaked(mHwnd));
}

void WindowsSeenWatch::askAgain() {
    if (mHwnd) {
        readWindow();
    }
    mSeen.virtualDisplay(onVirtualDisplay());
    mSeen.askedAgain(
            mSeen.sessionAway() ? askSession() : WindowSeen::Session(),
            mSeen.displayOff() && inputSince(mNobodyTick));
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

void WindowsSeenWatch::lookForUse(const MSG& msg) {
    switch (msg.message) {
        case WM_ACTIVATE:
            if (LOWORD(msg.wParam) != WA_INACTIVE) {
                mSeen.activated(GetForegroundWindow() == msg.hwnd,
                                inputSince(mNobodyTick));
            }
            break;
        case WM_MOUSEMOVE:
        case WM_NCMOUSEMOVE:
            mSeen.mouseMoved(inputSince(mNobodyTick));
            break;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_POINTERDOWN:
        case WM_NCPOINTERDOWN:
            mSeen.used();
            break;
        default:
            // The mouse buttons and wheels.
            if ((msg.message > WM_MOUSEMOVE && msg.message <= WM_MOUSELAST) ||
                (msg.message > WM_NCMOUSEMOVE &&
                 msg.message <= WM_NCXBUTTONDBLCLK)) {
                mSeen.used();
            }
            break;
    }
}

// Before Qt and the window's own handlers, which keep some messages (mapped
// keys, the title bar's mouse).
bool WindowsSeenWatch::nativeEventFilter(const QByteArray& type, void* message,
                                         qintptr*) {
    if (type != "windows_generic_MSG") {
        return false;
    }
    const auto& msg = *static_cast<const MSG*>(message);
    if (mSeen.nobodyThere()) {
        lookForUse(msg);
        report();
    }
    if (!mHwnd || msg.hwnd != mHwnd) {
        return false;
    }
    switch (msg.message) {
        case WM_WINDOWPOSCHANGED:
            // Comes after every way to show or hide a window, and unlike
            // WM_SHOWWINDOW when it is done.
            readWindow();
            break;
        case WM_WTSSESSION_CHANGE:
            mSeen.sessionChanged(static_cast<unsigned long>(msg.wParam));
            if (mSeen.sessionAway()) {
                mNobodyTick = GetTickCount();
            }
            break;
        case WM_POWERBROADCAST: {
            const auto* setting =
                    reinterpret_cast<const POWERBROADCAST_SETTING*>(msg.lParam);
            if (msg.wParam != PBT_POWERSETTINGCHANGE || !setting ||
                !IsEqualGUID(setting->PowerSetting, kDisplayStatus) ||
                setting->DataLength < sizeof(DWORD)) {
                return false;
            }
            DWORD status;
            std::memcpy(&status, setting->Data, sizeof(status));
            mSeen.displayChanged(status);
            if (mSeen.displayOff()) {
                mSeen.virtualDisplay(onVirtualDisplay());
                mNobodyTick = GetTickCount();
            }
            break;
        }
        case WM_DISPLAYCHANGE:
            // A virtual display came or went.
            mSeen.virtualDisplay(onVirtualDisplay());
            break;
        case WM_DESTROY:
            detach();
            return false;
        default:
            return false;
    }
    report();
    return false;
}

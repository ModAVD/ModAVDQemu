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
#include "android/skin/qt/windows-lean-frame.h"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lw = android::lean_window;

namespace {

// Resize bands inside the window, in logical pixels: along the left, right
// and bottom edges (over the guest screen), along the top edge (over the
// title bar), and how far the corners reach.
constexpr int kBorder = 5;
constexpr int kTopBorder = 4;
constexpr int kCorner = 16;

int devicePixels(double scale, int logical) {
    return std::max(1, static_cast<int>(std::lround(logical * scale)));
}

// The IDC_SIZE* cursors, by number: this code is built without UNICODE.
const wchar_t* resizeCursor(lw::Hit hit) {
    switch (hit) {
        case lw::Hit::Left:
        case lw::Hit::Right:
            return MAKEINTRESOURCEW(32644);  // IDC_SIZEWE
        case lw::Hit::Top:
        case lw::Hit::Bottom:
            return MAKEINTRESOURCEW(32645);  // IDC_SIZENS
        case lw::Hit::TopLeft:
        case lw::Hit::BottomRight:
            return MAKEINTRESOURCEW(32642);  // IDC_SIZENWSE
        default:
            return MAKEINTRESOURCEW(32643);  // IDC_SIZENESW
    }
}

lw::Rect toRect(const RECT& r) {
    return {r.left, r.top, r.right, r.bottom};
}

// The part of the window that is on the screen: all of it, but for a
// maximized window, which hangs over the work area by its frame.
lw::Rect visibleRect(HWND hwnd, const RECT& window) {
    if (!IsZoomed(hwnd)) {
        return toRect(window);
    }
    MONITORINFO info = {};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST),
                         &info)) {
        return toRect(window);
    }
    return lw::visiblePart(toRect(window), toRect(info.rcWork));
}

}  // namespace

WindowsLeanFrame::WindowsLeanFrame(std::function<Geometry()> geometry,
                                   std::function<void()> sizeMoveDone,
                                   MaxButtonFn maxButton)
    : mGeometry(std::move(geometry)),
      mSizeMoveDone(std::move(sizeMoveDone)),
      mMaxButton(std::move(maxButton)) {}

// static
void WindowsLeanFrame::apply(WId wid, bool dark) {
    HWND hwnd = reinterpret_cast<HWND>(wid);
    if (!hwnd) {
        return;
    }
    // The resizable frame and the maximize box are what let the system
    // maximize and snap the window; neither is drawn.
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const LONG_PTR wanted = style | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
                            WS_THICKFRAME | WS_MAXIMIZEBOX;
    if (wanted != style) {
        SetWindowLongPtrW(hwnd, GWL_STYLE, wanted);
        // Windows asks for the client area again (WM_NCCALCSIZE).
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                             SWP_NOOWNERZORDER | SWP_NOACTIVATE);
    }

    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        struct Margins {
            int left, right, top, bottom;
        };
        using ExtendFrameFn = HRESULT(WINAPI*)(HWND, const Margins*);
        using SetAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        const auto extendFrame = reinterpret_cast<ExtendFrameFn>(
                GetProcAddress(dwm, "DwmExtendFrameIntoClientArea"));
        const auto setAttribute = reinterpret_cast<SetAttributeFn>(
                GetProcAddress(dwm, "DwmSetWindowAttribute"));
        if (extendFrame) {
            // Any frame at all in the client area keeps the shadow.
            const Margins margins = {0, 0, 1, 0};
            extendFrame(hwnd, &margins);
        }
        if (setAttribute) {
            // DWMWA_USE_IMMERSIVE_DARK_MODE (19 before Windows 10 20H1): the
            // border around the window, dark or light as the title bar.
            const BOOL immersiveDark = dark ? TRUE : FALSE;
            if (FAILED(setAttribute(hwnd, 20, &immersiveDark,
                                    sizeof(immersiveDark)))) {
                setAttribute(hwnd, 19, &immersiveDark, sizeof(immersiveDark));
            }
            // DWMWA_WINDOW_CORNER_PREFERENCE = DWMWCP_ROUND, Windows 11 only.
            const DWORD round = 2;
            setAttribute(hwnd, 33, &round, sizeof(round));
        }
        FreeLibrary(dwm);
    }
}

// static
void WindowsLeanFrame::colorCaption(WId wid, bool dark, unsigned background,
                                    unsigned text) {
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) {
        return;
    }
    using SetAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    if (const auto setAttribute = reinterpret_cast<SetAttributeFn>(
                GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
        HWND hwnd = reinterpret_cast<HWND>(wid);
        const auto color = [](unsigned rgb) {
            return RGB((rgb >> 16) & 0xff, (rgb >> 8) & 0xff, rgb & 0xff);
        };
        const BOOL immersiveDark = dark ? TRUE : FALSE;
        const COLORREF caption = color(background);
        const COLORREF ink = color(text);
        // DWMWA_USE_IMMERSIVE_DARK_MODE, _CAPTION_COLOR and _TEXT_COLOR.
        setAttribute(hwnd, 20, &immersiveDark, sizeof(immersiveDark));
        setAttribute(hwnd, 35, &caption, sizeof(caption));
        setAttribute(hwnd, 36, &ink, sizeof(ink));
    }
    FreeLibrary(dwm);
}

// static
void WindowsLeanFrame::showSystemMenu(WId wid, int x, int y) {
    HWND hwnd = reinterpret_cast<HWND>(wid);
    if (!hwnd) {
        return;
    }
    HMENU menu = GetSystemMenu(hwnd, FALSE);
    if (!menu) {
        return;
    }
    // What DefWindowProc does for the menu it shows itself.
    const bool maximized = IsZoomed(hwnd);
    const auto enable = [menu](UINT command, bool enabled) {
        EnableMenuItem(menu, command,
                       MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
    };
    enable(SC_RESTORE, maximized);
    enable(SC_MOVE, !maximized);
    enable(SC_SIZE, !maximized);
    enable(SC_MINIMIZE, true);
    enable(SC_MAXIMIZE, !maximized);
    enable(SC_CLOSE, true);
    SetMenuDefaultItem(menu, SC_CLOSE, FALSE);
    const UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN
                                                               : TPM_LEFTALIGN;
    const int command = TrackPopupMenuEx(
            menu, align | TPM_TOPALIGN | TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y,
            hwnd, nullptr);
    if (command) {
        // Close goes the usual way, WM_CLOSE, and so to the safe shutdown.
        PostMessageW(hwnd, WM_SYSCOMMAND, static_cast<WPARAM>(command),
                     MAKELPARAM(x, y));
    }
}

// static
WindowsLeanFrame::Overhang WindowsLeanFrame::maximizedOverhang(WId wid) {
    HWND hwnd = reinterpret_cast<HWND>(wid);
    RECT window;
    if (!hwnd || !IsZoomed(hwnd) || !GetWindowRect(hwnd, &window)) {
        return {};
    }
    const lw::Rect visible = visibleRect(hwnd, window);
    return {visible.left - window.left, visible.top - window.top,
            window.right - visible.right, window.bottom - visible.bottom};
}

// static
bool WindowsLeanFrame::heldBySystem(WId wid) {
    HWND hwnd = reinterpret_cast<HWND>(wid);
    if (!hwnd) {
        return false;
    }
    if (IsZoomed(hwnd)) {
        return true;
    }
    // Windows 10 1903 and later.
    using IsWindowArrangedFn = BOOL(WINAPI*)(HWND);
    static const auto isWindowArranged = reinterpret_cast<IsWindowArrangedFn>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "IsWindowArranged"));
    return isWindowArranged && isWindowArranged(hwnd);
}

// static
bool WindowsLeanFrame::isMaximized(WId wid) {
    HWND hwnd = reinterpret_cast<HWND>(wid);
    return hwnd && IsZoomed(hwnd);
}

// static
void WindowsLeanFrame::toggleMaximized(WId wid) {
    HWND hwnd = reinterpret_cast<HWND>(wid);
    if (!hwnd || IsIconic(hwnd)) {
        return;
    }
    // Posted, like the system menu's commands: the button's click is still
    // on the stack.
    PostMessageW(hwnd, WM_SYSCOMMAND,
                 static_cast<WPARAM>(lw::maxButtonCommand(IsZoomed(hwnd))), 0);
}

// The scale of the screen that |rect| is on, 0 if Windows does not say.
static unsigned monitorDpi(const RECT& rect) {
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static const auto getDpi = [] {
        const HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr,
                                              LOAD_LIBRARY_SEARCH_SYSTEM32);
        return shcore ? reinterpret_cast<GetDpiForMonitorFn>(
                                GetProcAddress(shcore, "GetDpiForMonitor"))
                      : nullptr;
    }();
    UINT x = 0;
    UINT y = 0;
    const HMONITOR monitor = MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
    // 0: MDT_EFFECTIVE_DPI.
    return getDpi && SUCCEEDED(getDpi(monitor, 0, &x, &y)) ? x : 0;
}

void WindowsLeanFrame::fitFullScreenMonitor(WId wid) {
    HWND hwnd = reinterpret_cast<HWND>(wid);
    if (!hwnd || IsIconic(hwnd)) {
        return;
    }
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST),
                         &mi)) {
        return;
    }
    SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                 mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top,
                 SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

bool WindowsLeanFrame::savedNormalScreenPos(WId wid, int* x, int* y) const {
    if (!mFullScreenState.valid || !x || !y) {
        return false;
    }
    RECT normalRect = {mFullScreenState.left, mFullScreenState.top,
                       mFullScreenState.right, mFullScreenState.bottom};
    HMONITOR mon = MonitorFromRect(&normalRect, MONITOR_DEFAULTTONEAREST);
    if (!mon && wid) {
        mon = MonitorFromWindow(reinterpret_cast<HWND>(wid),
                                MONITOR_DEFAULTTONEAREST);
    }
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        const lw::Point p = lw::normalPositionFromWorkspace(
                {mFullScreenState.left, mFullScreenState.top},
                toRect(mi.rcMonitor), toRect(mi.rcWork));
        *x = p.x;
        *y = p.y;
        return true;
    }
    *x = mFullScreenState.left;
    *y = mFullScreenState.top;
    return true;
}

void WindowsLeanFrame::setFullScreen(WId wid, bool fullScreen, bool dark) {
    FullScreenState* state = &mFullScreenState;
    HWND hwnd = reinterpret_cast<HWND>(wid);
    if (!hwnd) {
        return;
    }
    if (fullScreen) {
        WINDOWPLACEMENT wp = {};
        wp.length = sizeof(wp);
        if (GetWindowPlacement(hwnd, &wp)) {
            state->valid = true;
            state->flags = wp.flags;
            state->showCmd = wp.showCmd;
            state->minX = wp.ptMinPosition.x;
            state->minY = wp.ptMinPosition.y;
            state->maxX = wp.ptMaxPosition.x;
            state->maxY = wp.ptMaxPosition.y;
            state->left = wp.rcNormalPosition.left;
            state->top = wp.rcNormalPosition.top;
            state->right = wp.rcNormalPosition.right;
            state->bottom = wp.rcNormalPosition.bottom;
            state->dpi = monitorDpi(wp.rcNormalPosition);
        }
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        const bool haveMonitor =
                GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST),
                                &mi) != FALSE;

        const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        const LONG_PTR fsStyle =
                // Without a caption the minimize box is not drawn. It lets the
                // taskbar button minimize the window.
                (style & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX |
                           WS_MAXIMIZE)) |
                WS_POPUP;
        SetWindowLongPtrW(hwnd, GWL_STYLE, fsStyle);

        if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
            struct Margins {
                int left, right, top, bottom;
            };
            using ExtendFrameFn = HRESULT(WINAPI*)(HWND, const Margins*);
            using SetAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
            const auto extendFrame = reinterpret_cast<ExtendFrameFn>(
                    GetProcAddress(dwm, "DwmExtendFrameIntoClientArea"));
            const auto setAttribute = reinterpret_cast<SetAttributeFn>(
                    GetProcAddress(dwm, "DwmSetWindowAttribute"));
            if (extendFrame) {
                const Margins margins = {0, 0, 0, 0};
                extendFrame(hwnd, &margins);
            }
            if (setAttribute) {
                // DWMWCP_DONOTROUND (1): sharp corners filling the monitor.
                const DWORD square = 1;
                setAttribute(hwnd, 33, &square, sizeof(square));
            }
            FreeLibrary(dwm);
        }

        if (haveMonitor) {
            SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        } else {
            SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER |
                                 SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        }
        return;
    }

    // Restore the lean frame styles, shadow, and rounded corners first.
    apply(wid, dark);
    if (state->valid) {
        WINDOWPLACEMENT wp = {};
        wp.length = sizeof(wp);
        wp.flags = state->flags;
        wp.showCmd = state->showCmd;
        wp.ptMinPosition = {state->minX, state->minY};
        wp.ptMaxPosition = {state->maxX, state->maxY};
        wp.rcNormalPosition = {state->left, state->top, state->right,
                               state->bottom};
        const unsigned dpi = monitorDpi(wp.rcNormalPosition);
        if (dpi && state->dpi && dpi != state->dpi) {
            // The scale of that screen was changed meanwhile.
            RECT& normal = wp.rcNormalPosition;
            normal.right = normal.left + MulDiv(state->right - state->left,
                                                dpi, state->dpi);
            normal.bottom = normal.top + MulDiv(state->bottom - state->top,
                                                dpi, state->dpi);
        }
        SetWindowPlacement(hwnd, &wp);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                             SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        state->valid = false;
    } else {
        ShowWindow(hwnd, SW_SHOWNORMAL);
    }
}

void WindowsLeanFrame::reportMaxButton(const lw::MaxButtonTracker& before,
                                       bool clicked) {
    if (mMaxButton && (clicked || before.hot != mMaxButtonTracker.hot ||
                       before.down != mMaxButtonTracker.down)) {
        mMaxButton(mMaxButtonTracker.hot, mMaxButtonTracker.down, clicked);
    }
}

void WindowsLeanFrame::watchForLeave(WId wid) {
    if (!lw::needsLeaveNotice(mMaxButtonTracker)) {
        return;
    }
    // WM_NCMOUSELEAVE once the mouse leaves the non-client part, onto the
    // other buttons, the guest screen or another window. Asked for whenever
    // the button lights up, not only on WM_NCMOUSEMOVE: a press or a release
    // over it can come first (ModAVD#214), and the highlight would stay.
    TRACKMOUSEEVENT track = {};
    track.cbSize = sizeof(track);
    track.dwFlags = TME_LEAVE | TME_NONCLIENT;
    track.hwndTrack = reinterpret_cast<HWND>(wid);
    TrackMouseEvent(&track);
}

bool WindowsLeanFrame::handleMessage(void* message, qintptr* result) {
    MSG* msg = static_cast<MSG*>(message);
    HWND hwnd = msg->hwnd;
    switch (msg->message) {
        case WM_NCCALCSIZE:
            // The client area is the whole window, for wParam TRUE (the first
            // rectangle stays as proposed) and FALSE alike, maximized too:
            // Qt takes the window's rectangle for the client area of a
            // frameless window, so the two have to stay the same. The part
            // of a maximized window that hangs over the screen is left empty
            // instead, see maximizedOverhang().
            *result = 0;
            return true;

        case WM_NCHITTEST: {
            if (IsIconic(hwnd)) {
                return false;
            }
            RECT window;
            if (!GetWindowRect(hwnd, &window)) {
                return false;
            }
            const Geometry g = mGeometry();
            if (g.fullScreen) {
                *result = HTCLIENT;
                return true;
            }
            // A maximized window has no resize bands, and its title bar
            // starts where the screen does.
            const bool maximized = IsZoomed(hwnd);
            const lw::Rect visible = visibleRect(hwnd, window);
            const lw::Layout layout = {
                    visible.width(),
                    visible.height(),
                    g.titleHeight,
                    g.buttonsLeft,
                    maximized ? 0 : devicePixels(g.scale, kBorder),
                    maximized ? 0 : devicePixels(g.scale, kTopBorder),
                    maximized ? 0 : devicePixels(g.scale, kCorner),
                    g.maxButtonLeft,
                    g.maxButtonRight,
                    g.appTabs};
            const lw::Hit hit =
                    lw::hitTest(layout, GET_X_LPARAM(msg->lParam) - visible.left,
                                GET_Y_LPARAM(msg->lParam) - visible.top);
            *result = static_cast<qintptr>(hit);
            return true;
        }

        case WM_SETCURSOR: {
            const lw::Hit hit =
                    static_cast<lw::Hit>(static_cast<short>(LOWORD(msg->lParam)));
            if (reinterpret_cast<HWND>(msg->wParam) != hwnd || !lw::isResize(hit)) {
                return false;
            }
            SetCursor(LoadCursorW(nullptr, resizeCursor(hit)));
            *result = TRUE;
            return true;
        }

        // The maximize / restore button is HTMAXBUTTON, so the mouse over it
        // is non-client and the widget gets none of its events: its
        // highlight and its click are worked out here. None of these go on
        // to DefWindowProc, which would track the press itself and draw the
        // system's own caption button over the title bar.
        case WM_NCMOUSEMOVE: {
            const lw::MaxButtonTracker before = mMaxButtonTracker;
            const lw::Hit hit = static_cast<lw::Hit>(msg->wParam);
            mMaxButtonTracker.move(hit);
            watchForLeave(reinterpret_cast<WId>(hwnd));
            reportMaxButton(before, false);
            if (hit != lw::Hit::MaxButton) {
                return false;
            }
            *result = 0;
            return true;
        }

        case WM_NCMOUSELEAVE: {
            const lw::MaxButtonTracker before = mMaxButtonTracker;
            mMaxButtonTracker.leave();
            reportMaxButton(before, false);
            return false;
        }

        // Otherwise WM_NCLBUTTONDOWN and WM_NCLBUTTONDBLCLK go on to
        // DefWindowProc: on the title bar it activates the window, moves it
        // in the system's move loop (which snaps it at the edges of the
        // screen and maximizes it at the top) and maximizes or restores it on
        // a double click; on a resize band it starts the system's size loop.
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK: {
            const lw::MaxButtonTracker before = mMaxButtonTracker;
            const lw::Hit hit = static_cast<lw::Hit>(msg->wParam);
            mMaxButtonTracker.press(hit);
            watchForLeave(reinterpret_cast<WId>(hwnd));
            reportMaxButton(before, false);
            if (hit != lw::Hit::MaxButton) {
                return false;
            }
            *result = 0;
            return true;
        }

        case WM_NCLBUTTONUP: {
            const lw::MaxButtonTracker before = mMaxButtonTracker;
            const lw::Hit hit = static_cast<lw::Hit>(msg->wParam);
            const bool clicked = mMaxButtonTracker.release(hit);
            watchForLeave(reinterpret_cast<WId>(hwnd));
            reportMaxButton(before, clicked);
            if (hit != lw::Hit::MaxButton) {
                return false;
            }
            *result = 0;
            return true;
        }

        case WM_NCRBUTTONDOWN:
            if (msg->wParam != HTCAPTION && msg->wParam != HTMAXBUTTON) {
                return false;
            }
            *result = 0;
            return true;

        case WM_NCRBUTTONUP:
            if (msg->wParam == HTMAXBUTTON) {
                // No menu on the button, as on the system's.
                *result = 0;
                return true;
            }
            if (msg->wParam != HTCAPTION) {
                return false;
            }
            showSystemMenu(reinterpret_cast<WId>(hwnd), GET_X_LPARAM(msg->lParam),
                           GET_Y_LPARAM(msg->lParam));
            *result = 0;
            return true;

        case WM_SIZING: {
            // An edge or a corner is dragged: the guest screen keeps its
            // shape.
            const lw::Hit edge =
                    lw::sizingEdge(static_cast<unsigned>(msg->wParam));
            const Geometry g = mGeometry();
            RECT* proposed = reinterpret_cast<RECT*>(msg->lParam);
            if (!proposed || !lw::isResize(edge) || g.guestAspect <= 0) {
                return false;
            }
            const lw::Rect r = lw::sizingRect(toRect(*proposed), edge,
                                              g.titleHeight, g.guestAspect,
                                              g.minGuestWidth, g.minGuestHeight);
            proposed->left = r.left;
            proposed->top = r.top;
            proposed->right = r.right;
            proposed->bottom = r.bottom;
            *result = TRUE;
            return true;
        }

        case WM_SYSCOMMAND: {
            const UINT cmd = static_cast<UINT>(msg->wParam & 0xFFF0u);
            if (mGeometry().fullScreen &&
                (cmd == SC_MAXIMIZE || cmd == SC_MOVE || cmd == SC_SIZE)) {
                *result = 0;
                return true;
            }
            return false;
        }

        case WM_DISPLAYCHANGE:
            if (mGeometry().fullScreen) {
                fitFullScreenMonitor(reinterpret_cast<WId>(hwnd));
                if (mSizeMoveDone) {
                    mSizeMoveDone();
                }
            }
            return false;

        case WM_ENTERSIZEMOVE:
            mInSizeMove = true;
            return false;

        case WM_EXITSIZEMOVE:
            mInSizeMove = false;
            if (mSizeMoveDone) {
                mSizeMoveDone();
            }
            return false;

        default:
            return false;
    }
}

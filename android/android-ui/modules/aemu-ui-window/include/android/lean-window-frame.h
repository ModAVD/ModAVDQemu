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

// The window frame of the lean window (ModAVD#58): the window has no system
// title bar, the emulator draws the title bar and says which part of the
// window is what; the system moves, resizes, maximizes and snaps it
// (ModAVD#161). This is the arithmetic of it, without any windowing system, so
// that it can be tested on its own. All lengths are in device pixels, all
// points in screen coordinates unless said otherwise.
namespace android {
namespace lean_window {

// Where a point of the window is, with the values of the Win32 HT* codes.
enum class Hit : int {
    Nowhere = 0,
    Client = 1,
    Caption = 2,
    // The title bar's maximize / restore button (ModAVD#185): Windows 11
    // shows its snap layouts over it.
    MaxButton = 9,
    Left = 10,
    Right = 11,
    Top = 12,
    TopLeft = 13,
    TopRight = 14,
    Bottom = 15,
    BottomLeft = 16,
    BottomRight = 17,
};

struct Point {
    int x;
    int y;
};

struct Rect {
    int left;
    int top;
    int right;
    int bottom;
    int width() const { return right - left; }
    int height() const { return bottom - top; }
};

// The parts of the window, relative to its top-left corner.
struct Layout {
    int width;
    int height;
    // The title bar is the band [0, titleHeight) at the top.
    int titleHeight;
    // The title bar buttons take [buttonsLeft, width) of the title bar.
    int buttonsLeft;
    // Resize bands inside the window along the left, right and bottom edges,
    // and along the top edge.
    int border;
    int topBorder;
    // How far from a corner, along either edge, the corner's diagonal resize
    // reaches.
    int corner;
    // The maximize / restore button takes [maxButtonLeft, maxButtonRight) of
    // the title bar, inside the buttons; none while the two are equal.
    int maxButtonLeft = 0;
    int maxButtonRight = 0;
    // Interactive app tabs on the left of the caption. A half-open rectangle
    // in device pixels, empty when the title bar has no tabs.
    Rect appTabs = {};
};

// What is under the point (x, y) of the window: a resize band, the part of the
// title bar that moves the window, the maximize / restore button, or the
// client (the other buttons, the app tabs, the guest screen). The app tabs
// never override native resize bands; the window buttons keep their hit zones.
Hit hitTest(const Layout& layout, int x, int y);

// The maximize / restore button (ModAVD#185) shows what a click does: maximize
// the window, or restore a maximized one. A snapped window is not maximized.
enum class MaxButtonFace { Maximize, Restore };
MaxButtonFace maxButtonFace(bool maximized);

// The system command a click on the button gives the window, the one a double
// click on the title bar gives too: SC_RESTORE for a maximized window,
// SC_MAXIMIZE for any other.
unsigned maxButtonCommand(bool maximized);

// The button as the window's non-client mouse messages leave it. While the
// window answers WM_NCHITTEST with HTMAXBUTTON for the button, the mouse over
// it is non-client to Windows: the widget gets no mouse events, so its
// highlight and its click come from WM_NCMOUSEMOVE, WM_NCLBUTTONDOWN,
// WM_NCLBUTTONUP and WM_NCMOUSELEAVE here, each with the hit-test code of
// the point. Without the mouse captured, a press that leaves the button is
// given up: a release elsewhere never comes here.
struct MaxButtonTracker {
    // The mouse is over the button.
    bool hot = false;
    // The left button went down on it and has not been released.
    bool down = false;

    // WM_NCMOUSEMOVE.
    void move(Hit hit);
    // WM_NCLBUTTONDOWN or WM_NCLBUTTONDBLCLK.
    void press(Hit hit);
    // WM_NCLBUTTONUP; true when that completes a click on the button.
    bool release(Hit hit);
    // WM_NCMOUSELEAVE: the mouse left the non-client part of the window.
    void leave();
};

// Whether the window has to ask for WM_NCMOUSELEAVE (TrackMouseEvent with
// TME_LEAVE | TME_NONCLIENT) after a message: whenever the button is lit,
// whichever message lit it. A press or a release over the button can come
// without a WM_NCMOUSEMOVE before it, and without the request no leave
// message comes to put the highlight out (ModAVD#214).
bool needsLeaveNotice(const MaxButtonTracker& tracker);

// Whether |hit| resizes the window.
bool isResize(Hit hit);

// The edge or corner the system's size loop drags, from the wParam of
// WM_SIZING (WMSZ_LEFT ... WMSZ_BOTTOMRIGHT); Hit::Nowhere for anything else.
Hit sizingEdge(unsigned wparam);

// The window the system's size loop gets instead of |proposed| while |edge| is
// dragged (WM_SIZING). The guest screen, the window below the title bar of
// |titleHeight|, keeps the ratio |aspect| (width / height) and is at least
// |minGuestWidth| x |minGuestHeight|. The edges opposite the dragged ones stay
// where they are; a side edge grows the window downwards, the top and bottom
// edges grow it to the right, a corner follows the edge that asks for more.
Rect sizingRect(const Rect& proposed,
                Hit edge,
                int titleHeight,
                double aspect,
                int minGuestWidth,
                int minGuestHeight);

// The part of the maximized window |window| that is on the screen: Windows
// lets a maximized window with a resizable frame hang over the work area
// |work| of its screen by the width of that frame on every side.
Rect visiblePart(const Rect& window, const Rect& work);

// Converts a Win32 WINDOWPLACEMENT::rcNormalPosition origin (which is in
// workspace coordinates, offset by any top/left taskbar) back to virtual
// screen coordinates on the monitor whose full rectangle is |monitor| and
// whose work area is |work|.
Point normalPositionFromWorkspace(Point workspacePos,
                                  const Rect& monitor,
                                  const Rect& work);

struct Size {
    int width;
    int height;
};

// After the guest screen turned (ModAVD#225): the largest guest screen of the
// ratio of |guest|, at most |guest| itself, that leaves the window, |chrome|
// (the title bar) added, inside the work area |work|. At least 1 x 1.
Size fitInto(const Size& guest, const Size& chrome, const Rect& work);

// Where a window of |width| x |height| goes when it takes the place of
// |before|: with the same centre, moved as little as it takes to stay inside
// the work area |work|; a window larger than |work| keeps to its top-left.
Rect placeKeepingCenter(const Rect& before, int width, int height,
                        const Rect& work);

// The scale that makes skin_window_resize's ceil(original * scale)
// fit inside |target| without intermediate integer truncation (ModAVD#249).
// With |dpr| > 1.0 (when -no-hidpi-scaling divides ceil(original * scale) by
// |dpr| and ceils again), returns the un-divided scale.
// Keep the normal 0.2 minimum unless fitting a letterboxed boot surface.
double scaleToFit(const Size& original, const Size& target, double dpr = 1.0,
                  bool allowBelowMinimum = false);

// The frame and guest size remembered across turns of the lean window's
// rotate button (ModAVD#249): turning back restores what was there before
// instead of keeping a clamped position or a size shrunk to fit the other
// orientation.
struct RotationMemory {
    // What the last completed turn left the window at; used on the next turn
    // to tell whether the user moved or resized the window in between.
    bool hasPlaced = false;
    bool placedWide = false;
    Rect placedFrame = {0, 0, 0, 0};

    // The frame and guest size of the other orientation before we turned away
    // from it.
    bool hasSaved = false;
    bool savedWide = false;
    Rect savedFrame = {0, 0, 0, 0};
    Size savedGuest = {0, 0};

    // State for the turn currently in flight (between beginTurn and
    // finishTurn).
    bool restoreSize = false;
    Size restoreGuest = {0, 0};
    bool restorePosition = false;
    Rect restoreFrame = {0, 0, 0, 0};
    bool pendingWide = false;
    Rect pendingFrame = {0, 0, 0, 0};
    Size pendingGuest = {0, 0};

    void beginTurn(const Rect& currentFrame,
                   const Size& currentGuest,
                   bool wide);
    Size targetGuest(bool targetWide,
                     const Size& guest,
                     const Size& around,
                     const Rect& work) const;
    Rect targetFrame(bool targetWide,
                     const Rect& before,
                     int frameWidth,
                     int frameHeight,
                     const Rect& work) const;
    void finishTurn(const Rect& finalFrame, bool wide);
    void clear();
};

}  // namespace lean_window
}  // namespace android

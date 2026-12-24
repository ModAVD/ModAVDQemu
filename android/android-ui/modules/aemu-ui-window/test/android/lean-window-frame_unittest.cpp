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
#include "android/lean-window-frame.h"

#include <cmath>
#include <gtest/gtest.h>

namespace lw = android::lean_window;
using lw::Hit;

namespace {

// A 720x1312 guest screen under a 32 px title bar at 100%; the buttons take
// the last 4 x 40 + 9 px.
const lw::Layout kLayout = {/*width=*/720, /*height=*/1312,
                            /*titleHeight=*/32, /*buttonsLeft=*/551,
                            /*border=*/5, /*topBorder=*/4, /*corner=*/16};

Hit at(int x, int y) {
    return lw::hitTest(kLayout, x, y);
}

}  // namespace

TEST(LeanWindowFrame, HitTestTitleBar) {
    EXPECT_EQ(at(100, 16), Hit::Caption);
    EXPECT_EQ(at(5, 4), Hit::Caption);          // just inside both bands
    EXPECT_EQ(at(550, 31), Hit::Caption);       // last pixel before buttons
    EXPECT_EQ(at(551, 16), Hit::Client);        // first button
    EXPECT_EQ(at(714, 16), Hit::Client);        // close, left of the border
    EXPECT_EQ(at(100, 32), Hit::Client);        // guest screen below
}

TEST(LeanWindowFrame, AppTabsAreClientButBlankCaptionAndResizeStayNative) {
    auto l = kLayout;
    l.appTabs = {10, 4, 290, 32};
    l.maxButtonLeft = 630;
    l.maxButtonRight = 670;
    EXPECT_EQ(lw::hitTest(l, 9, 16), Hit::Caption);
    EXPECT_EQ(lw::hitTest(l, 10, 16), Hit::Client);  // fixed Home
    EXPECT_EQ(lw::hitTest(l, 289, 16), Hit::Client);  // close/overflow
    EXPECT_EQ(lw::hitTest(l, 290, 16), Hit::Caption);  // drag and double-click
    EXPECT_EQ(lw::hitTest(l, 21, 3), Hit::Top);
    EXPECT_EQ(lw::hitTest(l, 11, 3), Hit::TopLeft);
    EXPECT_EQ(lw::hitTest(l, 4, 16), Hit::Left);
    EXPECT_EQ(lw::hitTest(l, 635, 16), Hit::MaxButton);
    EXPECT_EQ(lw::hitTest(l, 719, 16), Hit::Right);
}

TEST(LeanWindowFrame, AppTabsAtFractionalDpiAndMaximized) {
    lw::Layout l = {1080, 1968, 48, 827, 8, 6, 24,
                    946, 1005, {15, 6, 435, 48}};
    EXPECT_EQ(lw::hitTest(l, 15, 6), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 434, 47), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 435, 47), Hit::Caption);
    EXPECT_EQ(lw::hitTest(l, 250, 5), Hit::Top);
    EXPECT_EQ(lw::hitTest(l, 950, 6), Hit::MaxButton);
    l.border = l.topBorder = l.corner = 0;
    EXPECT_EQ(lw::hitTest(l, 250, 5), Hit::Caption);
    EXPECT_EQ(lw::hitTest(l, 250, 6), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 950, 0), Hit::MaxButton);
}

TEST(LeanWindowFrame, HitTestGuestScreen) {
    EXPECT_EQ(at(360, 600), Hit::Client);
    EXPECT_EQ(at(5, 600), Hit::Client);
    EXPECT_EQ(at(714, 600), Hit::Client);
    EXPECT_EQ(at(360, 1306), Hit::Client);
}

TEST(LeanWindowFrame, HitTestEdges) {
    EXPECT_EQ(at(0, 600), Hit::Left);
    EXPECT_EQ(at(4, 600), Hit::Left);
    EXPECT_EQ(at(719, 600), Hit::Right);
    EXPECT_EQ(at(715, 600), Hit::Right);
    EXPECT_EQ(at(360, 1311), Hit::Bottom);
    EXPECT_EQ(at(360, 1307), Hit::Bottom);
    EXPECT_EQ(at(100, 0), Hit::Top);
    EXPECT_EQ(at(100, 3), Hit::Top);
    // Along the top edge the buttons stay buttons, up to the very top.
    EXPECT_EQ(at(600, 0), Hit::Client);
    // The right edge runs past the close button.
    EXPECT_EQ(at(717, 20), Hit::Right);
}

TEST(LeanWindowFrame, HitTestCorners) {
    EXPECT_EQ(at(0, 0), Hit::TopLeft);
    EXPECT_EQ(at(15, 2), Hit::TopLeft);    // along the top edge
    EXPECT_EQ(at(2, 15), Hit::TopLeft);    // along the left edge
    EXPECT_EQ(at(16, 2), Hit::Top);
    EXPECT_EQ(at(2, 16), Hit::Left);
    EXPECT_EQ(at(719, 0), Hit::TopRight);  // over the close button
    EXPECT_EQ(at(704, 3), Hit::TopRight);
    EXPECT_EQ(at(703, 3), Hit::Client);    // close button, top edge
    EXPECT_EQ(at(718, 15), Hit::TopRight);
    EXPECT_EQ(at(0, 1311), Hit::BottomLeft);
    EXPECT_EQ(at(15, 1308), Hit::BottomLeft);
    EXPECT_EQ(at(2, 1296), Hit::BottomLeft);
    EXPECT_EQ(at(2, 1295), Hit::Left);
    EXPECT_EQ(at(719, 1311), Hit::BottomRight);
    EXPECT_EQ(at(704, 1309), Hit::BottomRight);
    EXPECT_EQ(at(703, 1309), Hit::Bottom);
}

TEST(LeanWindowFrame, HitTestOutside) {
    EXPECT_EQ(at(-1, 10), Hit::Nowhere);
    EXPECT_EQ(at(10, -1), Hit::Nowhere);
    EXPECT_EQ(at(720, 10), Hit::Nowhere);
    EXPECT_EQ(at(10, 1312), Hit::Nowhere);
}

TEST(LeanWindowFrame, HitTestScaled) {
    // At 150% everything is half as big again.
    const lw::Layout l = {1080, 1968, 48, 827, 8, 6, 24};
    EXPECT_EQ(lw::hitTest(l, 300, 40), Hit::Caption);
    EXPECT_EQ(lw::hitTest(l, 300, 48), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 826, 20), Hit::Caption);
    EXPECT_EQ(lw::hitTest(l, 827, 20), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 7, 900), Hit::Left);
    EXPECT_EQ(lw::hitTest(l, 8, 900), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 300, 5), Hit::Top);
    EXPECT_EQ(lw::hitTest(l, 300, 6), Hit::Caption);
}

TEST(LeanWindowFrame, IsResize) {
    for (Hit hit : {Hit::Left, Hit::Right, Hit::Top, Hit::TopLeft,
                    Hit::TopRight, Hit::Bottom, Hit::BottomLeft,
                    Hit::BottomRight}) {
        EXPECT_TRUE(lw::isResize(hit)) << static_cast<int>(hit);
    }
    for (Hit hit : {Hit::Nowhere, Hit::Client, Hit::Caption}) {
        EXPECT_FALSE(lw::isResize(hit)) << static_cast<int>(hit);
    }
}

TEST(LeanWindowFrame, HitTestMaximized) {
    // Maximized there are no resize bands: the title bar reaches the top edge
    // and the corners.
    const lw::Layout l = {1920, 1032, 32, 1751, 0, 0, 0};
    EXPECT_EQ(lw::hitTest(l, 0, 0), Hit::Caption);
    EXPECT_EQ(lw::hitTest(l, 900, 0), Hit::Caption);
    EXPECT_EQ(lw::hitTest(l, 1919, 0), Hit::Client);  // close button
    EXPECT_EQ(lw::hitTest(l, 0, 500), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 1919, 1031), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 1920, 500), Hit::Nowhere);
}

TEST(LeanWindowFrame, SizingEdge) {
    EXPECT_EQ(lw::sizingEdge(1), Hit::Left);         // WMSZ_LEFT
    EXPECT_EQ(lw::sizingEdge(2), Hit::Right);
    EXPECT_EQ(lw::sizingEdge(3), Hit::Top);
    EXPECT_EQ(lw::sizingEdge(4), Hit::TopLeft);
    EXPECT_EQ(lw::sizingEdge(5), Hit::TopRight);
    EXPECT_EQ(lw::sizingEdge(6), Hit::Bottom);
    EXPECT_EQ(lw::sizingEdge(7), Hit::BottomLeft);
    EXPECT_EQ(lw::sizingEdge(8), Hit::BottomRight);  // WMSZ_BOTTOMRIGHT
    EXPECT_EQ(lw::sizingEdge(0), Hit::Nowhere);
    EXPECT_EQ(lw::sizingEdge(9), Hit::Nowhere);
}

namespace {

// A 9:16 guest screen 360x640 under a 32 px title bar, at (100, 100).
const lw::Rect kStart = {100, 100, 460, 772};
constexpr double kAspect = 360.0 / 640.0;

// What the size loop proposes after |edge| was dragged by (dx, dy): only the
// dragged edges have moved.
lw::Rect sizing(Hit edge, int dx, int dy, int minW = 1, int minH = 1) {
    lw::Rect proposed = kStart;
    if (edge == Hit::Left || edge == Hit::TopLeft || edge == Hit::BottomLeft) {
        proposed.left += dx;
    }
    if (edge == Hit::Right || edge == Hit::TopRight ||
        edge == Hit::BottomRight) {
        proposed.right += dx;
    }
    if (edge == Hit::Top || edge == Hit::TopLeft || edge == Hit::TopRight) {
        proposed.top += dy;
    }
    if (edge == Hit::Bottom || edge == Hit::BottomLeft ||
        edge == Hit::BottomRight) {
        proposed.bottom += dy;
    }
    return lw::sizingRect(proposed, edge, 32, kAspect, minW, minH);
}

void expectGuest(const lw::Rect& r, int width, int height) {
    EXPECT_EQ(r.width(), width);
    EXPECT_EQ(r.height() - 32, height);
}

}  // namespace

TEST(LeanWindowFrame, SizingRightKeepsAspectAndTopLeft) {
    const lw::Rect r = sizing(Hit::Right, 90, 0);
    expectGuest(r, 450, 800);
    EXPECT_EQ(r.left, 100);
    EXPECT_EQ(r.top, 100);
}

TEST(LeanWindowFrame, SizingLeftKeepsRightEdge) {
    const lw::Rect r = sizing(Hit::Left, -90, 0);
    expectGuest(r, 450, 800);
    EXPECT_EQ(r.right, 460);
    EXPECT_EQ(r.top, 100);
}

TEST(LeanWindowFrame, SizingBottomGrowsToTheRight) {
    const lw::Rect r = sizing(Hit::Bottom, 0, 160);
    expectGuest(r, 450, 800);
    EXPECT_EQ(r.left, 100);
    EXPECT_EQ(r.top, 100);
}

TEST(LeanWindowFrame, SizingTopKeepsBottomEdge) {
    const lw::Rect r = sizing(Hit::Top, 0, -160);
    expectGuest(r, 450, 800);
    EXPECT_EQ(r.bottom, 772);
    EXPECT_EQ(r.left, 100);
}

TEST(LeanWindowFrame, SizingCornerFollowsTheLongerPull) {
    // Pulled further down than right: the height leads.
    expectGuest(sizing(Hit::BottomRight, 10, 160), 450, 800);
    // Pulled further right: the width leads.
    expectGuest(sizing(Hit::BottomRight, 90, 10), 450, 800);
    const lw::Rect r = sizing(Hit::TopLeft, -90, -10);
    expectGuest(r, 450, 800);
    EXPECT_EQ(r.right, 460);
    EXPECT_EQ(r.bottom, 772);
    const lw::Rect s = sizing(Hit::TopRight, 90, 0);
    EXPECT_EQ(s.left, 100);
    EXPECT_EQ(s.bottom, 772);
    const lw::Rect t = sizing(Hit::BottomLeft, -90, 0);
    EXPECT_EQ(t.right, 460);
    EXPECT_EQ(t.top, 100);
}

TEST(LeanWindowFrame, SizingShrinks) {
    expectGuest(sizing(Hit::Right, -180, 0), 180, 320);
    expectGuest(sizing(Hit::Bottom, 0, -320), 180, 320);
}

TEST(LeanWindowFrame, SizingFromAnotherShape) {
    // A snapped window, half a 1920x1032 work area, with the guest screen
    // letterboxed in it: dragging an edge brings it back to the guest's shape.
    const lw::Rect snapped = {0, 0, 960, 1032};
    lw::Rect proposed = snapped;
    proposed.right -= 60;  // the right edge, 60 px to the left
    const lw::Rect r =
            lw::sizingRect(proposed, Hit::Right, 32, 1280.0 / 720.0, 1, 1);
    EXPECT_EQ(r.left, 0);
    EXPECT_EQ(r.top, 0);
    EXPECT_EQ(r.width(), 900);
    EXPECT_EQ(r.height() - 32, 506);
}

TEST(LeanWindowFrame, SizingStopsAtTheMinimum) {
    // At least 200 wide and 168 high: 200 wide wins for a 9:16 screen.
    const lw::Rect r = sizing(Hit::Right, -1000, 0, 200, 168);
    expectGuest(r, 200, 356);
    const lw::Rect s = sizing(Hit::Left, 1000, 0, 200, 168);
    expectGuest(s, 200, 356);
    EXPECT_EQ(s.right, 460);
    // A landscape screen is held by its height.
    const lw::Rect wide = lw::sizingRect({0, 0, 640, 40}, Hit::Bottom, 32,
                                         640.0 / 360.0, 200, 168);
    EXPECT_EQ(wide.height() - 32, 168);
    EXPECT_EQ(wide.width(), 299);
}

TEST(LeanWindowFrame, SizingIgnoresNonResizeEdges) {
    for (Hit edge : {Hit::Caption, Hit::Client, Hit::Nowhere}) {
        const lw::Rect r = sizing(edge, 50, 50);
        EXPECT_EQ(r.left, kStart.left);
        EXPECT_EQ(r.top, kStart.top);
        EXPECT_EQ(r.right, kStart.right);
        EXPECT_EQ(r.bottom, kStart.bottom);
    }
    const lw::Rect proposed = {100, 100, 510, 772};
    const lw::Rect r = lw::sizingRect(proposed, Hit::Right, 32, 0.0, 1, 1);
    EXPECT_EQ(r.right, proposed.right);
    EXPECT_EQ(r.bottom, proposed.bottom);
}

TEST(LeanWindowFrame, VisiblePartOfAMaximizedWindow) {
    // A 1920x1080 screen with a 48 px task bar at the bottom; the maximized
    // window hangs over the work area by its 8 px frame.
    const lw::Rect work = {0, 0, 1920, 1032};
    const lw::Rect r = lw::visiblePart({-8, -8, 1928, 1040}, work);
    EXPECT_EQ(r.left, 0);
    EXPECT_EQ(r.top, 0);
    EXPECT_EQ(r.right, 1920);
    EXPECT_EQ(r.bottom, 1032);
    // On a screen to the left, at 150%: a 12 px frame.
    const lw::Rect s = lw::visiblePart({-2572, -12, 12, 1452},
                                       {-2560, 0, 0, 1440});
    EXPECT_EQ(s.left, -2560);
    EXPECT_EQ(s.top, 0);
    EXPECT_EQ(s.right, 0);
    EXPECT_EQ(s.bottom, 1440);
    // A window inside the work area is all there.
    const lw::Rect t = lw::visiblePart({100, 100, 500, 400}, work);
    EXPECT_EQ(t.left, 100);
    EXPECT_EQ(t.bottom, 400);
    // A window that is not on that screen at all stays as it is.
    const lw::Rect u = lw::visiblePart({3000, 100, 3400, 400}, work);
    EXPECT_EQ(u.left, 3000);
    EXPECT_EQ(u.right, 3400);
}

namespace {

// The title bar with the maximize / restore button (ModAVD#185): back, home,
// a divider, minimize, maximize and close, 5 x 40 + 9 px; the maximize button
// takes [640, 680), close [680, 720).
const lw::Layout kMaxLayout = {/*width=*/720,     /*height=*/1312,
                               /*titleHeight=*/32, /*buttonsLeft=*/511,
                               /*border=*/5,       /*topBorder=*/4,
                               /*corner=*/16,      /*maxButtonLeft=*/640,
                               /*maxButtonRight=*/680};

Hit maxAt(int x, int y) {
    return lw::hitTest(kMaxLayout, x, y);
}

}  // namespace

TEST(LeanWindowFrame, HitTestMaxButton) {
    EXPECT_EQ(maxAt(640, 16), Hit::MaxButton);  // first pixel
    EXPECT_EQ(maxAt(679, 16), Hit::MaxButton);  // last pixel
    EXPECT_EQ(maxAt(639, 16), Hit::Client);     // minimize
    EXPECT_EQ(maxAt(680, 16), Hit::Client);     // close
    EXPECT_EQ(maxAt(660, 31), Hit::MaxButton);  // bottom row of the title bar
    EXPECT_EQ(maxAt(660, 32), Hit::Client);     // guest screen below
    EXPECT_EQ(maxAt(510, 16), Hit::Caption);
    EXPECT_EQ(maxAt(511, 16), Hit::Client);     // back
}

TEST(LeanWindowFrame, HitTestMaxButtonUpToTheTopEdge) {
    // Like the other buttons it reaches the top edge, over the top band.
    EXPECT_EQ(maxAt(660, 0), Hit::MaxButton);
    EXPECT_EQ(maxAt(660, 3), Hit::MaxButton);
    EXPECT_EQ(maxAt(600, 0), Hit::Client);
    EXPECT_EQ(maxAt(100, 0), Hit::Top);
}

TEST(LeanWindowFrame, HitTestMaxButtonKeepsTheBands) {
    // A narrow window whose button runs into the right corner: the corner
    // and the right edge still resize.
    lw::Layout l = kMaxLayout;
    l.maxButtonLeft = 690;
    l.maxButtonRight = 720;
    EXPECT_EQ(lw::hitTest(l, 719, 16), Hit::Right);
    EXPECT_EQ(lw::hitTest(l, 710, 2), Hit::TopRight);
    EXPECT_EQ(lw::hitTest(l, 700, 2), Hit::MaxButton);
    EXPECT_EQ(lw::hitTest(l, 700, 20), Hit::MaxButton);
}

TEST(LeanWindowFrame, HitTestWithoutMaxButton) {
    // An empty range (the button disabled or hidden): all of the buttons are
    // client, as before.
    lw::Layout l = kMaxLayout;
    l.maxButtonLeft = 0;
    l.maxButtonRight = 0;
    for (int x : {511, 600, 640, 660, 679, 700}) {
        EXPECT_EQ(lw::hitTest(l, x, 16), Hit::Client) << x;
    }
    EXPECT_EQ(lw::hitTest(l, 0, 16), Hit::Left);
    EXPECT_EQ(lw::hitTest(l, 100, 16), Hit::Caption);
    // A layout without the two fields has no button either.
    EXPECT_EQ(at(660, 16), Hit::Client);
}

TEST(LeanWindowFrame, HitTestMaxButtonMaximized) {
    // Maximized at 150%: no bands, the button reaches the top edge and the
    // range is in device pixels like the rest.
    const lw::Layout l = {1920, 1032, 48, 1607, 0, 0, 0, 1800, 1860};
    EXPECT_EQ(lw::hitTest(l, 1800, 0), Hit::MaxButton);
    EXPECT_EQ(lw::hitTest(l, 1859, 47), Hit::MaxButton);
    EXPECT_EQ(lw::hitTest(l, 1860, 0), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 1799, 0), Hit::Client);
    EXPECT_EQ(lw::hitTest(l, 1830, 48), Hit::Client);
}

TEST(LeanWindowFrame, MaxButtonIsNotAResize) {
    EXPECT_FALSE(lw::isResize(Hit::MaxButton));
    EXPECT_EQ(static_cast<int>(Hit::MaxButton), 9);  // HTMAXBUTTON
}

TEST(LeanWindowFrame, MaxButtonFace) {
    EXPECT_EQ(lw::maxButtonFace(false), lw::MaxButtonFace::Maximize);
    EXPECT_EQ(lw::maxButtonFace(true), lw::MaxButtonFace::Restore);
}

TEST(LeanWindowFrame, MaxButtonCommand) {
    EXPECT_EQ(lw::maxButtonCommand(false), 0xF030u);  // SC_MAXIMIZE
    EXPECT_EQ(lw::maxButtonCommand(true), 0xF120u);   // SC_RESTORE
}

TEST(LeanWindowFrame, MaxButtonTrackerClick) {
    lw::MaxButtonTracker t;
    EXPECT_FALSE(t.hot);
    EXPECT_FALSE(t.down);
    t.move(Hit::MaxButton);
    EXPECT_TRUE(t.hot);
    EXPECT_FALSE(t.down);
    t.press(Hit::MaxButton);
    EXPECT_TRUE(t.hot);
    EXPECT_TRUE(t.down);
    EXPECT_TRUE(t.release(Hit::MaxButton));
    EXPECT_TRUE(t.hot);  // still over it
    EXPECT_FALSE(t.down);
    // A second release is no second click.
    EXPECT_FALSE(t.release(Hit::MaxButton));
}

TEST(LeanWindowFrame, MaxButtonTrackerReleaseWithoutPress) {
    lw::MaxButtonTracker t;
    t.move(Hit::MaxButton);
    EXPECT_FALSE(t.release(Hit::MaxButton));
    // Pressed on the title bar, released over the button.
    t.press(Hit::Caption);
    EXPECT_FALSE(t.hot);
    EXPECT_FALSE(t.down);
    EXPECT_FALSE(t.release(Hit::MaxButton));
}

TEST(LeanWindowFrame, MaxButtonTrackerPressLeavesTheButton) {
    // Moved off the button while pressed: the press is given up, also when
    // the mouse comes back before the release.
    lw::MaxButtonTracker t;
    t.press(Hit::MaxButton);
    t.move(Hit::Caption);
    EXPECT_FALSE(t.hot);
    EXPECT_FALSE(t.down);
    t.move(Hit::MaxButton);
    EXPECT_TRUE(t.hot);
    EXPECT_FALSE(t.down);
    EXPECT_FALSE(t.release(Hit::MaxButton));

    t.press(Hit::MaxButton);
    t.leave();  // onto another button, which is client area
    EXPECT_FALSE(t.hot);
    EXPECT_FALSE(t.down);
    EXPECT_FALSE(t.release(Hit::MaxButton));

    t.press(Hit::MaxButton);
    EXPECT_FALSE(t.release(Hit::Caption));
    EXPECT_FALSE(t.hot);
    EXPECT_FALSE(t.down);
}

TEST(LeanWindowFrame, MaxButtonTrackerLitWithoutMoveWantsLeave) {
    // ModAVD#214: a press or a release over the button with no
    // WM_NCMOUSEMOVE before it lights the button too, and the window has to
    // ask for WM_NCMOUSELEAVE then as well, or the highlight stays.
    lw::MaxButtonTracker t;
    EXPECT_FALSE(lw::needsLeaveNotice(t));
    EXPECT_FALSE(t.release(Hit::MaxButton));
    EXPECT_TRUE(t.hot);
    EXPECT_TRUE(lw::needsLeaveNotice(t));
    t.leave();
    EXPECT_FALSE(t.hot);
    EXPECT_FALSE(lw::needsLeaveNotice(t));

    t.press(Hit::MaxButton);
    EXPECT_TRUE(lw::needsLeaveNotice(t));
    t.leave();
    EXPECT_FALSE(lw::needsLeaveNotice(t));

    t.move(Hit::MaxButton);
    EXPECT_TRUE(lw::needsLeaveNotice(t));
    // Off the button onto the title bar: nothing lit, nothing to watch.
    t.move(Hit::Caption);
    EXPECT_FALSE(lw::needsLeaveNotice(t));
    t.press(Hit::Caption);
    EXPECT_FALSE(lw::needsLeaveNotice(t));
    EXPECT_FALSE(t.release(Hit::Caption));
    EXPECT_FALSE(lw::needsLeaveNotice(t));
}

TEST(LeanWindowFrame, MaxButtonTrackerDoubleClick) {
    // The second press of a double click comes as WM_NCLBUTTONDBLCLK, also a
    // press: two clicks, maximized and restored again, as with the system's
    // button.
    lw::MaxButtonTracker t;
    t.press(Hit::MaxButton);
    EXPECT_TRUE(t.release(Hit::MaxButton));
    t.press(Hit::MaxButton);
    EXPECT_TRUE(t.release(Hit::MaxButton));
}

TEST(LeanWindowFrame, FitIntoLeavesAFittingGuestAlone) {
    // 1280x720 turned at scale 0.5: 360x640 under a 32 px title bar fits a
    // 1920x1040 work area.
    const lw::Rect work = {0, 0, 1920, 1040};
    const lw::Size s = lw::fitInto({360, 640}, {0, 32}, work);
    EXPECT_EQ(s.width, 360);
    EXPECT_EQ(s.height, 640);
    // Exactly the room is still a fit.
    const lw::Size e = lw::fitInto({360, 1008}, {0, 32}, work);
    EXPECT_EQ(e.width, 360);
    EXPECT_EQ(e.height, 1008);
}

TEST(LeanWindowFrame, FitIntoShrinksATallGuest) {
    // 1280x720 at scale 1 turned: 720x1280 with the title bar is taller than
    // the screen; the height sets the scale, the ratio stays.
    const lw::Rect work = {0, 0, 1920, 1040};
    const lw::Size s = lw::fitInto({720, 1280}, {0, 32}, work);
    EXPECT_EQ(s.height, 1008);
    EXPECT_EQ(s.width, 567);  // 720 * 1008 / 1280, rounded down
    EXPECT_LE(s.height + 32, work.height());
}

TEST(LeanWindowFrame, FitIntoShrinksAWideGuest) {
    // Back to landscape on a portrait screen: the width sets the scale.
    const lw::Rect work = {100, 0, 1180, 1880};
    const lw::Size s = lw::fitInto({1920, 1080}, {16, 32}, work);
    EXPECT_EQ(s.width, 1064);
    EXPECT_EQ(s.height, 598);  // 1080 * 1064 / 1920, rounded down
}

TEST(LeanWindowFrame, FitIntoNeverBelowOnePixel) {
    const lw::Size s = lw::fitInto({1000, 10}, {0, 32}, {0, 0, 5, 40});
    EXPECT_EQ(s.width, 5);
    EXPECT_EQ(s.height, 1);
    const lw::Size z = lw::fitInto({0, 0}, {0, 0}, {0, 0, 0, 0});
    EXPECT_EQ(z.width, 1);
    EXPECT_EQ(z.height, 1);
}

TEST(LeanWindowFrame, PlaceKeepingCenter) {
    const lw::Rect work = {0, 0, 1920, 1040};
    // A 640x392 landscape window centred at (960, 500) turned to 360x672.
    const lw::Rect before = {640, 304, 1280, 696};
    const lw::Rect r = lw::placeKeepingCenter(before, 360, 672, work);
    EXPECT_EQ(r.left, 780);
    EXPECT_EQ(r.top, 164);
    EXPECT_EQ(r.right, 1140);
    EXPECT_EQ(r.bottom, 836);
    EXPECT_EQ((r.left + r.right) / 2, (before.left + before.right) / 2);
    EXPECT_EQ((r.top + r.bottom) / 2, (before.top + before.bottom) / 2);
}

TEST(LeanWindowFrame, PlaceKeepingCenterStaysOnTheScreen) {
    const lw::Rect work = {0, 0, 1920, 1040};
    // Near the bottom-right corner: pulled back in.
    const lw::Rect r = lw::placeKeepingCenter({1500, 800, 1900, 1020}, 300,
                                              600, work);
    // Across, the centre (1700) is kept: it fits.
    EXPECT_EQ(r.left, 1550);
    EXPECT_EQ(r.right, 1850);
    // Down it would end at 1210: moved up to the bottom of the work area.
    EXPECT_EQ(r.bottom, 1040);
    EXPECT_EQ(r.top, 440);
    // Near the top-left corner of a second screen to the left.
    const lw::Rect left = {-1920, 0, 0, 1040};
    const lw::Rect l = lw::placeKeepingCenter({-1900, 10, -1500, 230}, 300,
                                              600, left);
    EXPECT_EQ(l.left, -1900 + 50);
    EXPECT_EQ(l.top, 0);
    // Larger than the work area: its top-left is on the screen.
    const lw::Rect big = lw::placeKeepingCenter({100, 100, 500, 400}, 2000,
                                                1200, work);
    EXPECT_EQ(big.left, 0);
    EXPECT_EQ(big.top, 0);
    EXPECT_EQ(big.right, 2000);
    EXPECT_EQ(big.bottom, 1200);
}

TEST(LeanWindowFrame, PlaceKeepingCenterOddDifference) {
    // An odd difference rounds the same way growing and shrinking.
    const lw::Rect work = {0, 0, 1920, 1040};
    const lw::Rect grow = lw::placeKeepingCenter({100, 100, 200, 200}, 101,
                                                 101, work);
    EXPECT_EQ(grow.left, 99);
    EXPECT_EQ(grow.top, 99);
    const lw::Rect shrink = lw::placeKeepingCenter({100, 100, 201, 201}, 100,
                                                   100, work);
    EXPECT_EQ(shrink.left, 100);
    EXPECT_EQ(shrink.top, 100);
}

TEST(LeanWindowFrame, ScaleToFitDoesNotShrinkAcrossRoundTrips) {
    // 1080p guest starting at 1098x618 (1098x650 with a 32 px title bar,
    // ModAVD#249): alternating portrait and landscape keeps the exact size.
    int w = 1098;
    int h = 618;
    for (int i = 0; i < 6; ++i) {
        const lw::Size orig = (i % 2 == 0) ? lw::Size{1080, 1920}
                                           : lw::Size{1920, 1080};
        const lw::Size target = {h, w};
        const double scale = lw::scaleToFit(orig, target);
        w = static_cast<int>(std::ceil(orig.width * scale));
        h = static_cast<int>(std::ceil(orig.height * scale));
        EXPECT_EQ(w, target.width);
        EXPECT_EQ(h, target.height);
    }
    EXPECT_EQ(w, 1098);
    EXPECT_EQ(h, 618);
}

TEST(LeanWindowFrame, ScaleToFitAllowsSmallPortraitWindow) {
    const lw::Size original{1080, 1920};
    const lw::Size target{200, 240};
    EXPECT_DOUBLE_EQ(0.2, lw::scaleToFit(original, target));
    EXPECT_DOUBLE_EQ(0.125, lw::scaleToFit(original, target, 1.0, true));
}

TEST(LeanWindowFrame, ScaleToFitBelowMinimumHonorsFractionalDpr) {
    const lw::Size original{1080, 1920};
    const lw::Size target{99, 200};
    const double dpr = 1.25;
    const double scale = lw::scaleToFit(original, target, dpr, true);
    EXPECT_GT(scale, 0.0);
    EXPECT_LT(scale, 0.2);
    EXPECT_DOUBLE_EQ(123.0, std::ceil(original.width * scale));
    EXPECT_LE(std::ceil(std::ceil(original.width * scale) / dpr), target.width);
    EXPECT_LE(std::ceil(std::ceil(original.height * scale) / dpr), target.height);
    EXPECT_DOUBLE_EQ(0.2, lw::scaleToFit(original, target, 0.0, true));
}

TEST(LeanWindowFrame, ScaleToFitNeverOvershootsUnderCeil) {
    // Cases where target / original can round up by 1 ULP under IEEE-754 and
    // would overshoot by 1 px under skin_window_resize's ceil().
    for (const lw::Size target : {lw::Size{481, 271}, lw::Size{496, 279},
                                  lw::Size{511, 288}, lw::Size{1098, 618}}) {
        const double scale = lw::scaleToFit({1920, 1080}, target);
        EXPECT_LE(static_cast<int>(std::ceil(1920 * scale)), target.width);
        EXPECT_LE(static_cast<int>(std::ceil(1080 * scale)), target.height);
    }
    // With -no-hidpi-scaling (dpr > 1), ceil(ceil(original * scale) / dpr)
    // stays within target too.
    for (const double dpr : {1.25, 1.5, 1.75, 2.0}) {
        const double scale = lw::scaleToFit({1920, 1080}, {1098, 618}, dpr);
        const int w = static_cast<int>(
                std::ceil(std::ceil(1920 * scale) / dpr));
        const int h = static_cast<int>(
                std::ceil(std::ceil(1080 * scale) / dpr));
        EXPECT_LE(w, 1098);
        EXPECT_LE(h, 618);
    }
    // Floor at 0.2 and guard invalid inputs.
    EXPECT_DOUBLE_EQ(lw::scaleToFit({1920, 1080}, {100, 100}), 0.2);
    EXPECT_DOUBLE_EQ(lw::scaleToFit({0, 1080}, {1098, 618}), 0.2);
}

TEST(LeanWindowFrame, RotationMemoryRestoresClampedPosition) {
    // Landscape 1098x650 at (100, 100) turned to portrait 618x1130 gets pushed
    // to top=0; turning back restores (100, 100) instead of drifting down
    // (ModAVD#249).
    const lw::Rect work = {0, 0, 2560, 1400};
    const lw::Size around = {0, 32};
    const lw::Rect landStart = {100, 100, 1198, 750};
    const lw::Size landGuest = {1098, 618};

    lw::RotationMemory mem;
    mem.beginTurn(landStart, landGuest, true);
    const lw::Size portGuest =
            mem.targetGuest(false, {618, 1098}, around, work);
    EXPECT_EQ(portGuest.width, 618);
    EXPECT_EQ(portGuest.height, 1098);
    const lw::Rect portFrame =
            mem.targetFrame(false, landStart, 618, 1130, work);
    EXPECT_EQ(portFrame.top, 0);
    mem.finishTurn(portFrame, false);

    // Turn back without moving or resizing portrait.
    mem.beginTurn(portFrame, portGuest, false);
    const lw::Size backGuest =
            mem.targetGuest(true, {1098, 618}, around, work);
    EXPECT_EQ(backGuest.width, 1098);
    EXPECT_EQ(backGuest.height, 618);
    const lw::Rect backFrame =
            mem.targetFrame(true, portFrame, 1098, 650, work);
    EXPECT_EQ(backFrame.left, landStart.left);
    EXPECT_EQ(backFrame.top, landStart.top);
    EXPECT_EQ(backFrame.right, landStart.right);
    EXPECT_EQ(backFrame.bottom, landStart.bottom);
    mem.finishTurn(backFrame, true);
}

TEST(LeanWindowFrame, RotationMemoryRestoresShrunkSizeAndPosition) {
    // On a 1920x1040 work area, turning 1098x650 landscape at (100, 100) to
    // portrait shrinks portrait to 567x1008 (+32 = 1040). Turning back must
    // restore both 1098x618 and (100, 100), and repeated turns stay steady.
    const lw::Rect work = {0, 0, 1920, 1040};
    const lw::Size around = {0, 32};
    const lw::Rect landStart = {100, 100, 1198, 750};
    const lw::Size landGuest = {1098, 618};

    lw::RotationMemory mem;
    lw::Rect curFrame = landStart;
    lw::Size curGuest = landGuest;
    for (int i = 0; i < 3; ++i) {
        // Landscape -> Portrait.
        mem.beginTurn(curFrame, curGuest, true);
        const lw::Size portGuest = mem.targetGuest(
                false, {curGuest.height, curGuest.width}, around, work);
        EXPECT_EQ(portGuest.width, 567);
        EXPECT_EQ(portGuest.height, 1008);
        const lw::Rect portFrame = mem.targetFrame(
                false, curFrame, portGuest.width, portGuest.height + 32, work);
        EXPECT_EQ(portFrame.top, 0);
        mem.finishTurn(portFrame, false);

        // Portrait -> Landscape (skin starts at portrait's shrunk scale).
        mem.beginTurn(portFrame, portGuest, false);
        const lw::Size backGuest = mem.targetGuest(
                true, {portGuest.height, portGuest.width}, around, work);
        EXPECT_EQ(backGuest.width, 1098);
        EXPECT_EQ(backGuest.height, 618);
        const lw::Rect backFrame = mem.targetFrame(
                true, portFrame, backGuest.width, backGuest.height + 32, work);
        EXPECT_EQ(backFrame.left, 100);
        EXPECT_EQ(backFrame.top, 100);
        EXPECT_EQ(backFrame.width(), 1098);
        EXPECT_EQ(backFrame.height(), 650);
        mem.finishTurn(backFrame, true);
        curFrame = backFrame;
        curGuest = backGuest;
    }
}

TEST(LeanWindowFrame, RotationMemoryDropsPositionAfterUserMove) {
    // Moving the portrait window forgets the old landscape position (so turning
    // back stays near where the user put it), while keeping the unshrunk size.
    const lw::Rect work = {0, 0, 1920, 1040};
    const lw::Size around = {0, 32};
    const lw::Rect landStart = {100, 100, 1198, 750};

    lw::RotationMemory mem;
    mem.beginTurn(landStart, {1098, 618}, true);
    const lw::Size portGuest =
            mem.targetGuest(false, {618, 1098}, around, work);
    const lw::Rect portPlaced = mem.targetFrame(
            false, landStart, portGuest.width, portGuest.height + 32, work);
    mem.finishTurn(portPlaced, false);

    // User drags portrait right by 700 px without resizing.
    const lw::Rect portMoved = {portPlaced.left + 700, portPlaced.top,
                                portPlaced.right + 700, portPlaced.bottom};
    mem.beginTurn(portMoved, portGuest, false);
    const lw::Size backGuest = mem.targetGuest(
            true, {portGuest.height, portGuest.width}, around, work);
    EXPECT_EQ(backGuest.width, 1098);
    EXPECT_EQ(backGuest.height, 618);
    const lw::Rect backFrame =
            mem.targetFrame(true, portMoved, 1098, 650, work);
    const lw::Rect centered =
            lw::placeKeepingCenter(portMoved, 1098, 650, work);
    EXPECT_EQ(backFrame.left, centered.left);
    EXPECT_EQ(backFrame.top, centered.top);
}

TEST(LeanWindowFrame, RotationMemoryForgetsAfterUserResize) {
    // Resizing the portrait window invalidates both saved size and position.
    const lw::Rect work = {0, 0, 1920, 1040};
    const lw::Size around = {0, 32};
    const lw::Rect landStart = {100, 100, 1198, 750};

    lw::RotationMemory mem;
    mem.beginTurn(landStart, {1098, 618}, true);
    const lw::Size portGuest =
            mem.targetGuest(false, {618, 1098}, around, work);
    const lw::Rect portPlaced = mem.targetFrame(
            false, landStart, portGuest.width, portGuest.height + 32, work);
    mem.finishTurn(portPlaced, false);

    // User shrinks portrait to 360x640 (+32 = 672).
    const lw::Rect portResized = {portPlaced.left, portPlaced.top,
                                  portPlaced.left + 360, portPlaced.top + 672};
    mem.beginTurn(portResized, {360, 640}, false);
    const lw::Size backGuest =
            mem.targetGuest(true, {640, 360}, around, work);
    EXPECT_EQ(backGuest.width, 640);
    EXPECT_EQ(backGuest.height, 360);
    const lw::Rect backFrame =
            mem.targetFrame(true, portResized, 640, 392, work);
    const lw::Rect centered =
            lw::placeKeepingCenter(portResized, 640, 392, work);
    EXPECT_EQ(backFrame.left, centered.left);
    EXPECT_EQ(backFrame.top, centered.top);
}

TEST(LeanWindowFrame, RotationMemoryClearResetsState) {
    const lw::Rect work = {0, 0, 2560, 1400};
    const lw::Rect landStart = {100, 100, 1198, 750};

    lw::RotationMemory mem;
    mem.beginTurn(landStart, {1098, 618}, true);
    const lw::Rect portFrame =
            mem.targetFrame(false, landStart, 618, 1130, work);
    mem.finishTurn(portFrame, false);

    mem.clear();
    mem.beginTurn(portFrame, {618, 1098}, false);
    const lw::Rect backFrame =
            mem.targetFrame(true, portFrame, 1098, 650, work);
    const lw::Rect centered =
            lw::placeKeepingCenter(portFrame, 1098, 650, work);
    EXPECT_EQ(backFrame.left, centered.left);
    EXPECT_EQ(backFrame.top, centered.top);
}

TEST(LeanWindowFrame, FullScreenLayoutHasNoResizeBandsOrCaption) {
    // When full screen hides the title bar and disables resize bands, every
    // coordinate (including y=0 for pulling down Android's status bar and all
    // four corners) must hit Client.
    const lw::Layout fullScreen = {2560, 1440, 0, 2560, 0, 0, 0, 0, 0, {}};
    EXPECT_EQ(lw::hitTest(fullScreen, 0, 0), Hit::Client);
    EXPECT_EQ(lw::hitTest(fullScreen, 1280, 0), Hit::Client);
    EXPECT_EQ(lw::hitTest(fullScreen, 2559, 0), Hit::Client);
    EXPECT_EQ(lw::hitTest(fullScreen, 0, 1439), Hit::Client);
    EXPECT_EQ(lw::hitTest(fullScreen, 2559, 1439), Hit::Client);
    EXPECT_EQ(lw::hitTest(fullScreen, 1280, 720), Hit::Client);
}

TEST(LeanWindowFrame, NormalPositionFromWorkspaceAccountsForTaskbarOffset) {
    // Bottom taskbar: work.left == monitor.left and work.top == monitor.top.
    const lw::Point bottom = lw::normalPositionFromWorkspace(
            {320, 180}, {0, 0, 2560, 1440}, {0, 0, 2560, 1380});
    EXPECT_EQ(bottom.x, 320);
    EXPECT_EQ(bottom.y, 180);

    // Top taskbar (60px tall) and left taskbar (80px wide) on primary monitor.
    const lw::Point topLeft = lw::normalPositionFromWorkspace(
            {100, 50}, {0, 0, 2560, 1440}, {80, 60, 2560, 1440});
    EXPECT_EQ(topLeft.x, 180);
    EXPECT_EQ(topLeft.y, 110);

    // Secondary monitor placed to the right with a top taskbar.
    const lw::Point secondary = lw::normalPositionFromWorkspace(
            {2660, 40}, {2560, 0, 4480, 1080}, {2560, 48, 4480, 1080});
    EXPECT_EQ(secondary.x, 2660);
    EXPECT_EQ(secondary.y, 88);
}

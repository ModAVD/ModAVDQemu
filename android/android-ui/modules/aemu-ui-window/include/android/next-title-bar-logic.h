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

#include <string_view>

// The layout and colours of the Next window's title bar (NextTitleBar), without
// any windowing system, so that they can be tested on their own. All lengths
// are logical pixels.
//
// From the left: the tabs, room to drag the window by, the Android buttons,
// the menu button and the window buttons. Buttons keep their width: one that
// has no room goes into the menu instead of being squeezed.
namespace android {
namespace next_title_bar {

// A multiple of four, so a whole number of pixels at 125, 150 and 175 %.
constexpr int kHeight = 40;
// Left of the first tab, between tabs, and the room left to drag by. A tab can
// be dragged too, so in a narrow window the stop button may take most of it.
constexpr int kMargin = 8;
constexpr int kTabGap = 4;
constexpr int kDragRoom = 24;
constexpr int kDragRoomBesideStop = 6;
// All tabs of a window are equally wide. The narrowest still shows a name of
// four Chinese characters; from kTabCross up there is room for a cross too.
constexpr int kTabMax = 180;
constexpr int kTabMin = 96;
constexpr int kTabCross = 120;
// The arrow that lists the apps whose tabs do not fit.
constexpr int kOverflow = 28;

// The buttons on the right of a window of a given width. The menu, minimize,
// maximize and close are always there.
struct Buttons {
    // The width of each Android button and the menu button, of each window
    // button, and of the gap with a line in it between the two groups.
    int tool;
    int window;
    int divider;
    // Whether the button has room; otherwise it is in the menu.
    bool volume;
    bool home;
    bool back;
    // Whether the stop button of the key mapping has room for its name.
    bool stopName;
};

Buttons buttonsFor(int windowWidth);

// How |count| tabs, the instance's own included, share |room|.
struct Tabs {
    // One tab with the instance's name that lists the apps when clicked:
    // always in a |portrait| window, and where two tabs do not fit.
    bool single;
    // The width of each tab, and how many are shown. The others are listed
    // under the arrow. Not for the single tab.
    int width;
    int shown;
};

Tabs tabsFor(int room, int count, bool portrait);

// The font to ask Qt for. Looking for a weight, a character or a second family
// that the first family does not have, Qt reads every font installed on the
// computer, once in each start and for a third of a second. A text of the
// title bar gets a family that has all of it.
struct Lettering {
    // Null: any text, in the system's font with Microsoft YaHei UI after it.
    const char* family;
    // As QFont::Weight.
    int weight;
    // Microsoft YaHei UI has no semibold. Asked for one, Windows draws the
    // regular letters twice, one pixel apart; so can the caller.
    bool twice;
};

Lettering letteringFor(std::string_view systemFamily, std::u16string_view text,
                       bool semibold);

// The colours lean_title_bar::palette() does not have, from the same place:
// the manager's internal/ui/web/app.css. #AARRGGBB where one is see-through.
struct Colors {
    // Icons and tabs at rest, and side notes.
    const char* quiet;
    const char* note;
    // The selected tab and the line around it.
    const char* tab;
    const char* tabEdge;
    // A panel under the title bar, a row of it under the mouse and the line
    // between two groups of rows.
    const char* panel;
    const char* panelHover;
    const char* panelLine;
    // The brand colour: what is busy; as text; behind text; on the slider.
    const char* accent;
    const char* accentText;
    const char* accentTint;
    const char* slider;
};

const Colors& colors(bool dark);

}  // namespace next_title_bar
}  // namespace android

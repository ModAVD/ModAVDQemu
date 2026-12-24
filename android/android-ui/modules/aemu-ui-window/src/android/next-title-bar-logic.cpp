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
#include "android/next-title-bar-logic.h"

#include <algorithm>

namespace android {
namespace next_title_bar {

namespace {

constexpr char kSegoe[] = "Segoe UI";
constexpr char kYaHei[] = "Microsoft YaHei UI";

bool between(char16_t c, char16_t first, char16_t last) {
    return first <= c && c <= last;
}

// The dashes, quotes, bullet and dots that both families have.
bool punctuation(char16_t c) {
    return c == 0x2010 || between(c, 0x2013, 0x2016) || between(c, 0x2018, 0x201e) ||
           between(c, 0x2020, 0x2022) || c == 0x2026;
}

// Latin, Greek and Cyrillic.
bool inSegoe(char16_t c) { return between(c, 0x20, 0x52f) || punctuation(c); }

// Latin-1, Chinese, kana and full-width characters.
bool inYaHei(char16_t c) {
    return between(c, 0x20, 0xff) || punctuation(c) || between(c, 0x3000, 0x303f) ||
           between(c, 0x3041, 0x3096) || between(c, 0x3099, 0x30ff) ||
           between(c, 0x3400, 0x4dbf) || between(c, 0x4e00, 0x9fff) ||
           between(c, 0xff01, 0xff5e);
}

}  // namespace

Buttons buttonsFor(int windowWidth) {
    if (windowWidth >= 440) {
        const bool wide = windowWidth >= 560;
        return {40, 46, 11, wide, true, true, wide};
    }
    // A portrait window is 360 wide on a 200 % screen. Home goes before back:
    // the list under the single tab starts with the home screen.
    return {36, 40, 0, false, windowWidth >= 360, windowWidth >= 324, false};
}

Tabs tabsFor(int room, int count, bool portrait) {
    count = std::max(1, count);
    // How many of the narrowest tabs fit.
    const auto fitting = [](int space) {
        return (space + kTabGap) / (kTabMin + kTabGap);
    };
    int shown = count;
    if (count > fitting(room)) {
        room -= kTabGap + kOverflow;
        shown = std::clamp(fitting(room), 1, count);
    }
    const bool single = portrait || (count > 1 && shown < 2);
    const int width = (room - kTabGap * (shown - 1)) / shown;
    return {single, std::clamp(width, 0, kTabMax), shown};
}

Lettering letteringFor(std::string_view systemFamily, std::u16string_view text,
                       bool semibold) {
    const bool segoe = systemFamily == kSegoe;
    if (segoe && std::all_of(text.begin(), text.end(), inSegoe)) {
        // The semibold is a family of its own.
        return {semibold ? "Segoe UI Semibold" : kSegoe, semibold ? 600 : 400, false};
    }
    if ((segoe || systemFamily == kYaHei) &&
        std::all_of(text.begin(), text.end(), inYaHei)) {
        return {kYaHei, 400, semibold};
    }
    return {nullptr, semibold ? 600 : 400, false};
}

const Colors& colors(bool dark) {
    static const Colors kLight = {
            "#66504A",    // --text-2
            "#7A635B",    // --text-3
            "#FFFFFF",    // --seg-on
            "#214A2C25",  // rgba(74, 44, 37, .13)
            "#FFFDFA",    // --raised
            "#F5EFE9",    // --hover over --raised
            "#EADFD4",    // --line
            "#F07060",    // --accent
            "#B2402E",    // --accent-text
            "#24F07060",  // --accent, 14 %
            "#C9503F",    // --bar-fill
    };
    static const Colors kDark = {
            "#D3C1B0",    // --text-2
            "#A8968A",    // --text-3
            "#342A25",    // --seg-on
            "#1AFDEFDC",  // rgba(253, 239, 220, .1)
            "#241C19",    // --raised
            "#312824",    // --hover over --raised
            "#2F2520",    // --line
            "#F07060",    // --accent
            "#F58A7B",    // --accent-text
            "#26F07060",  // --accent, 15 %
            "#F07060",    // --accent
    };
    return dark ? kDark : kLight;
}

}  // namespace next_title_bar
}  // namespace android

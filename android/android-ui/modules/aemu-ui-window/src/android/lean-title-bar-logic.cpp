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
#include "android/lean-title-bar-logic.h"

#include <cstring>

namespace android {
namespace lean_title_bar {

namespace {

// adb's own default server port.
constexpr long kDefaultAdbServerPort = 5037;
// AudioSystem.STREAM_MUSIC.
constexpr char kMusicStream[] = "3";

}  // namespace

std::vector<Item> items(bool volumeShown) {
    std::vector<Item> result;
    if (volumeShown) {
        result.push_back(Item::Volume);
    }
    result.insert(result.end(), {Item::Rotate, Item::Back, Item::Home,
                                 Item::Divider,
                                 Item::Minimize, Item::Maximize, Item::Close});
    return result;
}

bool volumeButtonShown(const char* audioBackend, bool noAudio) {
    if (noAudio) {
        return false;
    }
    return !audioBackend || std::strcmp(audioBackend, "none") != 0;
}

bool adbServerPortUsable(const char* value) {
    if (!value || !*value) {
        return false;
    }
    long port = 0;
    for (const char* c = value; *c; ++c) {
        if (*c < '0' || *c > '9') {
            return false;
        }
        port = port * 10 + (*c - '0');
        if (port > 65535) {
            return false;
        }
    }
    return port >= 1 && port != kDefaultAdbServerPort;
}

std::string resolveAdbServerPort(const char* optionValue,
                                 const char* envValue) {
    const char* chosen =
            (optionValue && *optionValue) ? optionValue : envValue;
    if (!adbServerPortUsable(chosen)) {
        return {};
    }
    long port = 0;
    for (const char* c = chosen; *c; ++c) {
        port = port * 10 + (*c - '0');
    }
    return std::to_string(port);
}

std::vector<std::string> withAdbServerPort(const std::string& port,
                                           std::vector<std::string> args) {
    if (!port.empty()) {
        args.insert(args.begin(), {"-P", port});
    }
    return args;
}

// `cmd media_session volume --adj same` adjusts by nothing and, with --show,
// brings up the system's volume panel, as a volume key does. On API 34 the
// shell's own `cmd media_session volume` is turned down by AppOps
// (com.android.server.media from uid 2000 may not AUDIO_MEDIA_VOLUME), so it
// goes through su first and falls back to the shell only where there is no
// su. adb shell joins the words and runs them in the guest's sh, so the || is
// the guest's.
std::vector<std::string> showVolumePanelArgs() {
    return {"shell",
            "su", "0", "cmd", "media_session", "volume", "--show",
            "--stream", kMusicStream, "--adj", "same",
            "||",
            "cmd", "media_session", "volume", "--show",
            "--stream", kMusicStream, "--adj", "same"};
}

std::vector<std::string> expandQuickSettingsArgs() {
    return {"shell", "cmd", "statusbar", "expand-settings"};
}

int rotateButtonTarget(int current, int initial) {
    if (current != initial) {
        return initial;
    }
    return initial == 0 ? 1 : 0;
}

int guestUserRotation(int skinRotation) {
    const int turns = ((skinRotation % 4) + 4) % 4;
    return (4 - turns) % 4;
}

std::vector<std::string> setUserRotationArgs(int userRotation) {
    return {"shell", "settings", "put", "system", "user_rotation",
            std::to_string(((userRotation % 4) + 4) % 4)};
}

std::vector<std::string> resetUserRotationWords(int lastSet, int initial) {
    const int wanted = guestUserRotation(initial);
    if (lastSet < 0 || lastSet == wanted) {
        return {};
    }
    std::vector<std::string> words = setUserRotationArgs(wanted);
    words.erase(words.begin());  // "shell"
    return words;
}

// One argument, the whole guest script: adb shell hands it to the guest's sh
// as it is. `settings` fails until the settings service is up. The boot
// animation is over when init has stopped it, or, without one, at
// sys.boot_completed=1 (an empty getprop makes the tests fail too).
std::vector<std::string> bootUserRotationArgs(int userRotation) {
    const std::string value = std::to_string(((userRotation % 4) + 4) % 4);
    return {"wait-for-device", "shell",
            "i=0; until settings put system user_rotation " + value +
                    " >/dev/null 2>&1; do i=$((i+1)); [ $i -lt 240 ] || "
                    "exit 1; sleep 0.25; done; until [ "
                    "x$(getprop init.svc.bootanim) = xstopped ] || [ "
                    "x$(getprop sys.boot_completed) = x1 ]; do sleep 0.2; "
                    "done"};
}

Theme themeFromEnv(const char* value) {
    if (!value) {
        return Theme::System;
    }
    const auto is = [value](const char* word) {
        size_t i = 0;
        for (; word[i]; ++i) {
            const char c = value[i];
            const char lower = (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
            if (lower != word[i]) {
                return false;
            }
        }
        return value[i] == '\0';
    };
    if (is("light")) {
        return Theme::Light;
    }
    if (is("dark")) {
        return Theme::Dark;
    }
    return Theme::System;
}

bool themeIsDark(Theme theme, bool systemAppsLight) {
    switch (theme) {
        case Theme::Light:
            return false;
        case Theme::Dark:
            return true;
        case Theme::System:
            break;
    }
    return !systemAppsLight;
}

// Keep these the same as the manager's top bar colours in ModAVDManager
// internal/ui/web/app.css (ModAVD#386), light from :root, dark from
// :root[data-theme="dark"]:
//   background  --bg (the top bar's --top-bg is --bg at .86 over --bg)
//   text        --text
//   hover       --hover over --bg
//   pressed     --press over --bg
//   divider     --line-2
const Palette& palette(bool dark) {
    static const Palette kLight = {
            "#F6F1EB",  // --bg
            "#34221D",  // --text
            "#EDE6E0",  // --hover, rgba(74, 44, 37, .055) over #F6F1EB
            "#E7DFD9",  // --press, rgba(74, 44, 37, .09) over #F6F1EB
            "#DCCDBF",  // --line-2
            ":/light/",
            0.5,
    };
    static const Palette kDark = {
            "#16110F",  // --bg
            "#F7EADB",  // --text
            "#241E1B",  // --hover, rgba(253, 239, 220, .06) over #16110F
            "#2D2724",  // --press, rgba(253, 239, 220, .1) over #16110F
            "#43362E",  // --line-2
            ":/dark/",
            0.4,
    };
    return dark ? kDark : kLight;
}

const char kCloseHover[] = "#C42B1C";
const char kClosePressed[] = "rgba(196, 43, 28, 0.9)";

bool isApkFileName(std::string_view path) {
    if (path.size() < 4) {
        return false;
    }
    const char* suffix = path.data() + (path.size() - 4);
    const auto lower = [](char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    return suffix[0] == '.' && lower(suffix[1]) == 'a' &&
           lower(suffix[2]) == 'p' && lower(suffix[3]) == 'k';
}

}  // namespace lean_title_bar
}  // namespace android

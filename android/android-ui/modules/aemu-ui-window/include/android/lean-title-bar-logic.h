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

#include <string>
#include <string_view>
#include <vector>

// What the lean window's title bar shows and what its volume and rotate
// buttons ask of the guest (ModAVD#226 volume, ModAVD#225 rotate), without any windowing system, so that it can be tested
// on its own.
namespace android {
namespace lean_title_bar {

// The title bar's buttons, left to right, after the icon and the title.
enum class Item {
    Volume,
    Rotate,
    Back,
    Home,
    Divider,
    Minimize,
    Maximize,
    Close,
};

// The title bar's items in order: volume when it is shown, rotate right next
// to back, then home, a divider and the window buttons. There is no screenshot
// button (ModAVD#231 had one); Ctrl+S still takes a screenshot.
std::vector<Item> items(bool volumeShown);

// Whether the title bar has the volume button: only while the emulator plays
// sound, that is neither -audio none nor -no-audio / -noaudio. |audioBackend|
// is the -audio value, null when not given.
bool volumeButtonShown(const char* audioBackend, bool noAudio);

// Whether an adb server port string (|value|, null when not set) names an adb
// server the title-bar controls may talk to: a decimal port in 1..65535 other
// than adb's default 5037, which the emulator must neither use nor start.
bool adbServerPortUsable(const char* value);

// Resolves the adb server port from -adb-server-port (|optionValue|) and
// ANDROID_ADB_SERVER_PORT (|envValue|). -adb-server-port takes precedence when
// non-empty; an unusable explicit -adb-server-port does not fall back to the
// environment. Returns the canonical decimal port string, or empty when
// neither names a usable private port.
std::string resolveAdbServerPort(const char* optionValue,
                                 const char* envValue);

// Prepends {"-P", port} to |args| when |port| is non-empty.
std::vector<std::string> withAdbServerPort(const std::string& port,
                                           std::vector<std::string> args);

// The adb arguments that bring up Android's own volume panel for the media
// stream (STREAM_MUSIC) without changing the volume, as the volume button's
// click does.
std::vector<std::string> showVolumePanelArgs();

// The adb arguments that expand Android's quick settings panel.
std::vector<std::string> expandQuickSettingsArgs();

// Rotations are SkinRotation values: 0, 1, 2, 3 for 0, 90, 180 and 270
// degrees clockwise.
//
// The rotate button (ModAVD#225) turns the window between the orientation it
// started at (|initial|, which EmulatorQtWindow works out from
// hw.initialOrientation: 0 for the skin's own orientation, 1 for portrait on
// a landscape skin, 3 for landscape on a portrait one) and the other one: from
// |initial| to the other orientation's rotation (1 when |initial| is 0, else
// 0); from anything else (180 or 270 from the console's rotate) back to
// |initial|.
int rotateButtonTarget(int current, int initial);

// Android's display rotation (Settings.System.USER_ROTATION, Surface.ROTATION_*)
// that draws the picture upright in a window turned by |skinRotation|: the
// window turned clockwise is the device turned clockwise, which Android
// answers by turning its picture the other way (ROTATION_270 for a quarter
// turn). The display is fixed to the user rotation (the manager's `wm
// fixed-to-user-rotation enabled`), so it follows only this, never the
// sensors.
int guestUserRotation(int skinRotation);

// The adb arguments that set the guest's display rotation to |userRotation|,
// as the rotate button's click does. The shell may write system settings.
std::vector<std::string> setUserRotationArgs(int userRotation);

// USER_ROTATION is a persistent setting: one the button left the guest at
// would be what Android starts with at the next boot, while the window starts
// at hw.initialOrientation again, and the picture would be turned until the
// manager sets it back after the boot. So the emulator's own shutdown first
// puts it back to what goes with |initial|. The guest shell words for that
// (`settings put system user_rotation N`), or none when the button has not
// set it (|lastSet| < 0) or left it at that value already.
std::vector<std::string> resetUserRotationWords(int lastSet, int initial);

// A shutdown the emulator does not see (the manager's, a crash, a kill) leaves
// whatever the button set. So as the guest boots, the window sets
// USER_ROTATION to |userRotation| (what goes with hw.initialOrientation) as
// soon as Android's settings service answers, before the lock screen shows: it
// waits for adbd, then tries every quarter second for up to a minute. Then it
// waits for the boot animation to be over (init has stopped it, or the boot
// has completed): the window, booted in the screen's own shape for it, turns
// to hw.initialOrientation then, and the rotate button is usable from then.
// The adb arguments.
std::vector<std::string> bootUserRotationArgs(int userRotation);

// The title bar's light and dark looks (ModAVD#386), the manager's theme.
enum class Theme {
    System,
    Light,
    Dark,
};

// The theme MODAVD_THEME (|value|, null when not set) asks for: "light",
// "dark" or "system", in any case. Anything else, or not set, is System.
Theme themeFromEnv(const char* value);

// Whether the title bar is drawn dark: Light and Dark as they say, System as
// Windows has it for apps (AppsUseLightTheme, |systemAppsLight|).
bool themeIsDark(Theme theme, bool systemAppsLight);

// One look of the title bar: CSS colours for the Qt style sheet and the icon
// set the buttons take their icons from.
struct Palette {
    const char* background;
    const char* text;
    // A button under the mouse, and pressed.
    const char* hover;
    const char* pressed;
    const char* divider;
    // ":/light/" (icons drawn dark) or ":/dark/" (icons drawn light).
    const char* iconSet;
    // A disabled button's icon is drawn at this opacity over the background:
    // greyed out, but still there, as while the guest boots (ModAVD#387).
    double disabledOpacity;
};

// The light or dark palette. Keep them the same as the manager's top bar
// colours in internal/ui/web/app.css (ModAVDManager), so that the title bar
// matches the manager and the boot cover it draws under the title bar.
const Palette& palette(bool dark);

// The close button under the mouse and pressed, in both themes: red with a
// white cross (the ":/dark/" close icon), as Windows 11 draws it.
extern const char kCloseHover[];
extern const char kClosePressed[];

// Whether |path| ends with ".apk" (ASCII case-insensitive), for drag-and-drop
// classification in EmulatorQtWindow.
bool isApkFileName(std::string_view path);

}  // namespace lean_title_bar
}  // namespace android

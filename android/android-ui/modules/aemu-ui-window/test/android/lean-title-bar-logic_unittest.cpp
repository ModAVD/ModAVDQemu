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
#include "android/magic-skin-orientation.h"
#include "android/next-title-bar-logic.h"
#include "android/skin-pose.h"

#include <gtest/gtest.h>

#include <cmath>

namespace tb = android::lean_title_bar;
using tb::Item;

TEST(LeanTitleBarLogic, ItemsWithVolume) {
    const std::vector<Item> expected = {
            Item::Volume,   Item::Rotate,   Item::Back,
            Item::Home,     Item::Divider,  Item::Minimize,
            Item::Maximize, Item::Close};
    EXPECT_EQ(tb::items(true), expected);
}

TEST(LeanTitleBarLogic, ItemsWithoutVolume) {
    // Rotate stays right next to back.
    const std::vector<Item> expected = {Item::Rotate,   Item::Back,
                                        Item::Home,     Item::Divider,
                                        Item::Minimize, Item::Maximize,
                                        Item::Close};
    EXPECT_EQ(tb::items(false), expected);
}

TEST(LeanTitleBarLogic, VolumeButtonShown) {
    // The manager leaves -audio out when the instance's sound is on.
    EXPECT_TRUE(tb::volumeButtonShown(nullptr, false));
    EXPECT_TRUE(tb::volumeButtonShown("", false));
    EXPECT_TRUE(tb::volumeButtonShown("dsound", false));
    // ... and passes -audio none when it is off.
    EXPECT_FALSE(tb::volumeButtonShown("none", false));
    EXPECT_FALSE(tb::volumeButtonShown(nullptr, true));
    EXPECT_FALSE(tb::volumeButtonShown("dsound", true));
    EXPECT_TRUE(tb::volumeButtonShown("nonex", false));
}

TEST(LeanTitleBarLogic, AdbServerPortUsable) {
    EXPECT_TRUE(tb::adbServerPortUsable("20089"));
    EXPECT_TRUE(tb::adbServerPortUsable("1"));
    EXPECT_TRUE(tb::adbServerPortUsable("65535"));
    EXPECT_TRUE(tb::adbServerPortUsable("5038"));
    EXPECT_FALSE(tb::adbServerPortUsable(nullptr));
    EXPECT_FALSE(tb::adbServerPortUsable(""));
    EXPECT_FALSE(tb::adbServerPortUsable("5037"));
    EXPECT_FALSE(tb::adbServerPortUsable("05037"));
    EXPECT_FALSE(tb::adbServerPortUsable("0"));
    EXPECT_FALSE(tb::adbServerPortUsable("65536"));
    EXPECT_FALSE(tb::adbServerPortUsable("123456789012"));
    EXPECT_FALSE(tb::adbServerPortUsable("-1"));
    EXPECT_FALSE(tb::adbServerPortUsable("0x4E89"));
    EXPECT_FALSE(tb::adbServerPortUsable(" 20089"));
    EXPECT_FALSE(tb::adbServerPortUsable("20089 "));
}

TEST(LeanTitleBarLogic, ResolveAdbServerPort) {
    // Only -adb-server-port (decoupled fishtank without env).
    EXPECT_EQ(tb::resolveAdbServerPort("20050", nullptr), "20050");
    EXPECT_EQ(tb::resolveAdbServerPort("20050", ""), "20050");
    EXPECT_EQ(tb::resolveAdbServerPort("020050", nullptr), "20050");
    // -adb-server-port takes precedence over ANDROID_ADB_SERVER_PORT.
    EXPECT_EQ(tb::resolveAdbServerPort("20050", "20049"), "20050");
    // Falls back to ANDROID_ADB_SERVER_PORT when option is absent or empty.
    EXPECT_EQ(tb::resolveAdbServerPort(nullptr, "20049"), "20049");
    EXPECT_EQ(tb::resolveAdbServerPort("", "20049"), "20049");
    // Explicit invalid or default-5037 option does not fall back to env.
    EXPECT_EQ(tb::resolveAdbServerPort("5037", "20049"), "");
    EXPECT_EQ(tb::resolveAdbServerPort("bad", "20049"), "");
    EXPECT_EQ(tb::resolveAdbServerPort("0", "20049"), "");
    EXPECT_EQ(tb::resolveAdbServerPort("65536", "20049"), "");
    // Unusable env or both absent yields empty.
    EXPECT_EQ(tb::resolveAdbServerPort(nullptr, "5037"), "");
    EXPECT_EQ(tb::resolveAdbServerPort(nullptr, "bad"), "");
    EXPECT_EQ(tb::resolveAdbServerPort(nullptr, nullptr), "");
    EXPECT_EQ(tb::resolveAdbServerPort("", ""), "");
}

TEST(LeanTitleBarLogic, WithAdbServerPort) {
    EXPECT_EQ(tb::withAdbServerPort("20050", {"shell", "id"}),
              (std::vector<std::string>{"-P", "20050", "shell", "id"}));
    EXPECT_EQ(tb::withAdbServerPort("", {"shell", "id"}),
              (std::vector<std::string>{"shell", "id"}));
}

TEST(LeanTitleBarLogic, ExpandQuickSettingsArgs) {
    const auto args = tb::expandQuickSettingsArgs();
    EXPECT_EQ(args, (std::vector<std::string>{"shell", "cmd", "statusbar",
                                              "expand-settings"}));
    EXPECT_EQ(tb::withAdbServerPort("20050", args),
              (std::vector<std::string>{"-P", "20050", "shell", "cmd",
                                        "statusbar", "expand-settings"}));
}

TEST(LeanTitleBarLogic, ThemeFromEnv) {
    // The manager passes MODAVD_THEME=light|dark|system (ModAVD#386).
    EXPECT_EQ(tb::themeFromEnv("light"), tb::Theme::Light);
    EXPECT_EQ(tb::themeFromEnv("dark"), tb::Theme::Dark);
    EXPECT_EQ(tb::themeFromEnv("system"), tb::Theme::System);
    EXPECT_EQ(tb::themeFromEnv("Light"), tb::Theme::Light);
    EXPECT_EQ(tb::themeFromEnv("DARK"), tb::Theme::Dark);
    // Not set, or not known: follow the system.
    EXPECT_EQ(tb::themeFromEnv(nullptr), tb::Theme::System);
    EXPECT_EQ(tb::themeFromEnv(""), tb::Theme::System);
    EXPECT_EQ(tb::themeFromEnv("auto"), tb::Theme::System);
    EXPECT_EQ(tb::themeFromEnv("lightx"), tb::Theme::System);
    EXPECT_EQ(tb::themeFromEnv("ligh"), tb::Theme::System);
    EXPECT_EQ(tb::themeFromEnv(" dark"), tb::Theme::System);
}

TEST(LeanTitleBarLogic, ThemeIsDark) {
    EXPECT_FALSE(tb::themeIsDark(tb::Theme::Light, false));
    EXPECT_FALSE(tb::themeIsDark(tb::Theme::Light, true));
    EXPECT_TRUE(tb::themeIsDark(tb::Theme::Dark, false));
    EXPECT_TRUE(tb::themeIsDark(tb::Theme::Dark, true));
    // AppsUseLightTheme.
    EXPECT_FALSE(tb::themeIsDark(tb::Theme::System, true));
    EXPECT_TRUE(tb::themeIsDark(tb::Theme::System, false));
}

TEST(LeanTitleBarLogic, Palette) {
    // Light draws the icons dark, dark draws them light.
    EXPECT_STREQ(tb::palette(false).iconSet, ":/light/");
    EXPECT_STREQ(tb::palette(true).iconSet, ":/dark/");
    EXPECT_STRNE(tb::palette(false).background, tb::palette(true).background);
    for (bool dark : {false, true}) {
        const tb::Palette& p = tb::palette(dark);
        EXPECT_STRNE(p.hover, p.background);
        EXPECT_STRNE(p.pressed, p.hover);
        EXPECT_GT(p.disabledOpacity, 0.0);
        EXPECT_LT(p.disabledOpacity, 1.0);
    }
}

namespace {

// "<family> <weight>", with "twice" for letters drawn that way.
std::string lettering(std::string_view system, std::u16string_view text,
                      bool semibold) {
    const auto l = android::next_title_bar::letteringFor(system, text, semibold);
    return (l.family ? l.family : "any") + (" " + std::to_string(l.weight)) +
           (l.twice ? " twice" : "");
}

}  // namespace

TEST(NextTitleBarLogic, LatinTextKeepsTheSystemFont) {
    for (const auto* text : {u"", u"emu-1", u"\u00c9mulateur \u2026 \u2013 \u201cx\u201d",
                             u"\u042d\u043c\u0443\u043b\u044f\u0442\u043e\u0440 \u03a9"}) {
        EXPECT_EQ(lettering("Segoe UI", text, false), "Segoe UI 400");
        EXPECT_EQ(lettering("Segoe UI", text, true), "Segoe UI Semibold 600");
    }
    EXPECT_EQ(lettering("Microsoft YaHei UI", u"emu-1", false), "Microsoft YaHei UI 400");
    EXPECT_EQ(lettering("Microsoft YaHei UI", u"emu-1", true),
              "Microsoft YaHei UI 400 twice");
}

TEST(NextTitleBarLogic, ChineseTextGetsYaHeiAlone) {
    for (const auto* system : {"Segoe UI", "Microsoft YaHei UI"}) {
        for (const auto* text : {u"\u6025\u505c", u"emu 1\uff1a\u660e\u65e5\u65b9\u821f\u2026",
                                 u"\u30a2\u30fc\u30af\u30ca\u30a4\u30c4"}) {
            EXPECT_EQ(lettering(system, text, false), "Microsoft YaHei UI 400");
            EXPECT_EQ(lettering(system, text, true), "Microsoft YaHei UI 400 twice");
        }
    }
}

TEST(NextTitleBarLogic, TextThatNeitherFontHasIsLeftToQt) {
    // Korean, an emoji, Thai, and Cyrillic beside Chinese.
    for (const auto* text : {u"\ud55c\uad6d\uc5b4", u"emu \U0001f600", u"\u0e44\u0e17\u0e22",
                             u"\u660e\u65e5 \u042d", u"\u660e\ud55c"}) {
        EXPECT_EQ(lettering("Segoe UI", text, false), "any 400");
        EXPECT_EQ(lettering("Segoe UI", text, true), "any 600");
    }
    EXPECT_EQ(lettering("Microsoft YaHei UI", u"\u042d", false), "any 400");
    // Windows in Japanese or with another font of the user's.
    EXPECT_EQ(lettering("Yu Gothic UI", u"emu-1", false), "any 400");
    EXPECT_EQ(lettering("Yu Gothic UI", u"\u6025", true), "any 600");
}

TEST(SkinPose, FourWaysToHoldADevice) {
    using android::skinRotationForPose;
    constexpr float g = 9.81f;
    for (int current : {0, 1, 2, 3}) {
        EXPECT_EQ(skinRotationForPose(0, g, 0, false, current), 0);
        EXPECT_EQ(skinRotationForPose(-g, 0, 0, false, current), 1);
        EXPECT_EQ(skinRotationForPose(0, -g, 0, false, current), 2);
        EXPECT_EQ(skinRotationForPose(g, 0, 0, false, current), 3);
        EXPECT_EQ(skinRotationForPose(0, 0, g, true, current), 0);
        EXPECT_EQ(skinRotationForPose(-g, 0, 0, true, current), 1);
        EXPECT_EQ(skinRotationForPose(0, 0, -g, true, current), 2);
        EXPECT_EQ(skinRotationForPose(g, 0, 0, true, current), 3);
        // The start of an instance: tilted back 4.75 degrees.
        EXPECT_EQ(skinRotationForPose(0, 9.776f, 0.812f, false, current), 0);
    }
}

TEST(SkinPose, KeepsTheRotationInBetween) {
    using android::skinRotationForPose;
    constexpr float g = 9.81f;
    for (int current : {0, 1, 2, 3}) {
        // Flat on a table, half way round, and no answer from the emulator.
        EXPECT_EQ(skinRotationForPose(0, 0, g, false, current), current);
        EXPECT_EQ(skinRotationForPose(7, 7, 0, false, current), current);
        EXPECT_EQ(skinRotationForPose(0, g, 0, true, current), current);
        EXPECT_EQ(skinRotationForPose(0, 0, 0, false, current), current);
        EXPECT_EQ(skinRotationForPose(NAN, NAN, NAN, false, current), current);
    }
}

TEST(LeanTitleBarLogic, ShowVolumePanelArgs) {
    // su first (the shell's own cmd media_session is refused on API 34), the
    // shell after; --adj same shows the panel without changing the volume.
    EXPECT_EQ(tb::showVolumePanelArgs(),
              (std::vector<std::string>{
                      "shell", "su", "0", "cmd", "media_session", "volume",
                      "--show", "--stream", "3", "--adj", "same", "||", "cmd",
                      "media_session", "volume", "--show", "--stream", "3",
                      "--adj", "same"}));
}

TEST(LeanTitleBarLogic, RotateButtonTarget) {
    // Started landscape (0): a quarter turn clockwise and back.
    EXPECT_EQ(tb::rotateButtonTarget(0, 0), 1);
    EXPECT_EQ(tb::rotateButtonTarget(1, 0), 0);
    // 180 / 270 (console rotate) go back to the start.
    EXPECT_EQ(tb::rotateButtonTarget(2, 0), 0);
    EXPECT_EQ(tb::rotateButtonTarget(3, 0), 0);
    // Started portrait on a landscape skin (1): landscape, then back.
    EXPECT_EQ(tb::rotateButtonTarget(1, 1), 0);
    EXPECT_EQ(tb::rotateButtonTarget(0, 1), 1);
    EXPECT_EQ(tb::rotateButtonTarget(2, 1), 1);
    // Started landscape on a portrait skin (3): portrait, then back.
    EXPECT_EQ(tb::rotateButtonTarget(3, 3), 0);
    EXPECT_EQ(tb::rotateButtonTarget(0, 3), 3);
}
TEST(LeanTitleBarLogic, GuestUserRotation) {
    // The window turned clockwise: Android turns its picture the other way.
    EXPECT_EQ(tb::guestUserRotation(0), 0);
    EXPECT_EQ(tb::guestUserRotation(1), 3);
    EXPECT_EQ(tb::guestUserRotation(2), 2);
    EXPECT_EQ(tb::guestUserRotation(3), 1);
    // Out of range wraps round.
    EXPECT_EQ(tb::guestUserRotation(4), 0);
    EXPECT_EQ(tb::guestUserRotation(5), 3);
    EXPECT_EQ(tb::guestUserRotation(-1), 1);
}

TEST(LeanTitleBarLogic, SetUserRotationArgs) {
    EXPECT_EQ(tb::setUserRotationArgs(3),
              (std::vector<std::string>{"shell", "settings", "put", "system",
                                        "user_rotation", "3"}));
    EXPECT_EQ(tb::setUserRotationArgs(0),
              (std::vector<std::string>{"shell", "settings", "put", "system",
                                        "user_rotation", "0"}));
    EXPECT_EQ(tb::setUserRotationArgs(5).back(), "1");
    EXPECT_EQ(tb::setUserRotationArgs(-1).back(), "3");
    // The button's two states, end to end.
    EXPECT_EQ(tb::setUserRotationArgs(
                      tb::guestUserRotation(tb::rotateButtonTarget(0, 0)))
                      .back(),
              "3");
    EXPECT_EQ(tb::setUserRotationArgs(
                      tb::guestUserRotation(tb::rotateButtonTarget(1, 0)))
                      .back(),
              "0");
}

TEST(LeanTitleBarLogic, ResetUserRotationWords) {
    // The button never set it, or left it at the start's: nothing to do.
    EXPECT_TRUE(tb::resetUserRotationWords(-1, 0).empty());
    EXPECT_TRUE(tb::resetUserRotationWords(0, 0).empty());
    EXPECT_TRUE(tb::resetUserRotationWords(3, 1).empty());
    // Left portrait after a landscape start, and the other way round.
    EXPECT_EQ(tb::resetUserRotationWords(3, 0),
              (std::vector<std::string>{"settings", "put", "system",
                                        "user_rotation", "0"}));
    EXPECT_EQ(tb::resetUserRotationWords(0, 1),
              (std::vector<std::string>{"settings", "put", "system",
                                        "user_rotation", "3"}));
}

TEST(LeanTitleBarLogic, BootUserRotationArgs) {
    const std::vector<std::string> args = tb::bootUserRotationArgs(0);
    ASSERT_EQ(args.size(), 3u);
    EXPECT_EQ(args[0], "wait-for-device");
    EXPECT_EQ(args[1], "shell");
    // One script: tries until the settings service answers, a minute at most,
    // then waits for the boot animation to be over.
    EXPECT_EQ(args[2],
              "i=0; until settings put system user_rotation 0 >/dev/null 2>&1; "
              "do i=$((i+1)); [ $i -lt 240 ] || exit 1; sleep 0.25; done; "
              "until [ x$(getprop init.svc.bootanim) = xstopped ] || "
              "[ x$(getprop sys.boot_completed) = x1 ]; do sleep 0.2; done");
    EXPECT_NE(tb::bootUserRotationArgs(3)[2].find("user_rotation 3 "),
              std::string::npos);
    EXPECT_NE(tb::bootUserRotationArgs(-1)[2].find("user_rotation 3 "),
              std::string::npos);
    // A portrait start on a landscape skin boots at ROTATION_270.
    EXPECT_NE(tb::bootUserRotationArgs(tb::guestUserRotation(1))[2].find(
                      "user_rotation 3 "),
              std::string::npos);
}

TEST(LeanTitleBarLogic, MagicSkinKeepsConfiguredOrientation) {
    // No skin.name: the magic skin is the AVD's own screen, and config.ini's
    // hw.initialOrientation is kept for the window to turn to after the boot
    // animation (a portrait instance on 1280x720).
    EXPECT_TRUE(magic_skin_keeps_configured_orientation(1280, 720, 1280, 720,
                                                        true));
    EXPECT_TRUE(magic_skin_keeps_configured_orientation(1920, 1080, 1920,
                                                        1080, true));
    // Without an orientation there is nothing to keep.
    EXPECT_FALSE(magic_skin_keeps_configured_orientation(1280, 720, 1280, 720,
                                                         false));
    // -skin of another shape (b/307180733): the skin's shape is all there is.
    EXPECT_FALSE(magic_skin_keeps_configured_orientation(720, 1280, 1280, 720,
                                                         true));
    EXPECT_FALSE(magic_skin_keeps_configured_orientation(1920, 1080, 1280,
                                                         720, true));
}

TEST(LeanTitleBarLogic, IsApkFileName) {
    EXPECT_TRUE(tb::isApkFileName("app.apk"));
    EXPECT_TRUE(tb::isApkFileName("C:\\Downloads\\APP.APK"));
    EXPECT_TRUE(tb::isApkFileName("/tmp/MyApp.Apk"));
    EXPECT_TRUE(tb::isApkFileName("game.aPk"));
    EXPECT_FALSE(tb::isApkFileName("app.xapk"));
    EXPECT_FALSE(tb::isApkFileName("app.apks"));
    EXPECT_FALSE(tb::isApkFileName("app.apk.txt"));
    EXPECT_FALSE(tb::isApkFileName("apk"));
    EXPECT_FALSE(tb::isApkFileName(""));
}
// Copyright 2026 ModAVD contributors. SPDX-License-Identifier: Apache-2.0
#pragma once

namespace modavd::keymap {
struct GuestLabel {
    const char* en;
    const char* zh;
};

constexpr GuestLabel guestKeyLabel(bool next, bool hold) {
    if (next) return hold ? GuestLabel{"Hold Android Back", "按住 Android 返回"}
                          : GuestLabel{"Press Android Back", "点按 Android 返回"};
    return hold ? GuestLabel{"Hold Android Escape", "按住 Android Esc"}
                : GuestLabel{"Press Android Escape", "点按 Android Esc"};
}

constexpr GuestLabel systemBackLabel(bool next) {
    return next ? GuestLabel{"Android Back (system action)", "Android 返回（系统操作）"}
                : GuestLabel{"Android Back", "Android 返回"};
}
}  // namespace modavd::keymap

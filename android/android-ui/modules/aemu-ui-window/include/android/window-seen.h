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

namespace android {

// Whether anybody can see the window, from what Windows says about it. Without
// any windowing system, so that it can be tested on its own; WindowsSeenWatch
// feeds it.
//
// A wrong "seen" only costs some work, a wrong "not seen" freezes a picture
// that somebody looks at. So whatever is not known counts as seen.
class WindowSeen {
public:
    // The native window is a new one, which has yet to be shown.
    void newWindow() { *this = WindowSeen(); }

    // The present state of the window. It counts from when the window was
    // visible for the first time: until then nobody has hidden it.
    void windowIs(bool visible) {
        mShown = mShown || visible;
        mHidden = mShown && !visible;
    }

    bool seen() const { return !mHidden; }

private:
    bool mShown = false;
    bool mHidden = false;
};

}  // namespace android

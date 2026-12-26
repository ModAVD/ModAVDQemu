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

#include <QImage>
#include <QPixmap>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <qwindowdefs.h>

#include <functional>
#include <memory>

// Shows the guest's picture with the graphics card instead of QPainter. The
// pixels go into a texture, the card scales them to the size they have in the
// window, and Windows places and turns that over the window (DirectComposition).
// It lies above everything that Qt paints in the window, and below native child
// windows and other windows.
//
// Used on the UI thread. An error is final: failed() stays true, and the owner
// goes back to painting. Nothing here waits for the graphics card or the
// monitor, except setFrame() when three pictures are still being copied, and
// place() for the first picture in a new size, for a tenth of a second at most.
class WindowsGpuPicture {
public:
    // Makes the device for the monitor that shows |window|, on a thread of its
    // own since loading a driver takes long. |changed| is called on the UI thread
    // once ready() or failed() is true, and when it fails later.
    WindowsGpuPicture(WId window, std::function<void()> changed);
    ~WindowsGpuPicture();
    WindowsGpuPicture(const WindowsGpuPicture&) = delete;
    WindowsGpuPicture& operator=(const WindowsGpuPicture&) = delete;

    // MODAVD_WINDOW_GPU=0 turns it off, and it is not tried in a remote session.
    // With 1 it is tried even if the window ended early the last times.
    static bool wanted();

    bool ready() const;
    bool failed() const;
    // Which card, or what went wrong, for the log.
    QString description() const;

    // The newest picture, in any format. It is shown by the next present().
    void setFrame(const QImage& frame);
    QSize frameSize() const;
    // The newest picture again, to go on without the card. Null after an error.
    QImage frame();

    // Where the picture goes in |window|, in its device pixels: |pixels| is the
    // area after |turns| counter-clockwise quarter turns, |clip| what may be
    // covered at all.
    void place(WId window, const QRect& pixels, int turns, const QRect& clip);
    // Whether the newest picture fits where place() has put the last one.
    bool placed(int turns) const;
    // A small picture over the guest's, at |at| in device pixels; null for none.
    void setBadge(const QPixmap& badge, const QPoint& at);

    // Brings the newest picture to the screen, or as soon as Windows takes the
    // next one. The last picture before a pause is never left out.
    void present();
    // While nobody can see the window: nothing is retried or watched.
    void setPaused(bool paused);
    // Off the screen; the pictures are gone, too.
    void hide();

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

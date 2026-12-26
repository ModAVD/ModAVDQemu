// Copyright 2026 jinghero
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
#include "android/skin/qt/windows-boot-cover.h"

#include <windows.h>

#include <QAbstractNativeEventFilter>
#include <QApplication>
#include <QKeyEvent>
#include <QTimer>

#include "android/skin/qt/emulator-container.h"
#include "android/skin/qt/emulator-qt-window.h"
#include "android/skin/qt/lean-title-bar.h"
#include "android/skin/qt/tool-window.h"

namespace {

// The manager owns the cover HWND and its target property. QEMU acknowledges
// on its own HWND only after disabling input. Destruction of the cover drops
// its property even if the manager exits without sending the release message.
constexpr wchar_t kTop[] = L"ModAVD.BootContentTop";
constexpr wchar_t kTarget[] = L"ModAVD.BootCoverTarget";
constexpr wchar_t kAccepted[] = L"ModAVD.BootCoverAccepted";

class WindowsBootCover final : public QObject, public QAbstractNativeEventFilter {
public:
    WindowsBootCover(EmulatorContainer* container, EmulatorQtWindow* guest)
        : QObject(container), mContainer(container), mGuest(guest) {
        qApp->installNativeEventFilter(this);
        connect(&mWatch, &QTimer::timeout, this, [this] {
            if (GetPropW(mCover, kTarget) != mOwner || owner() != mOwner) {
                release();
            }
        });
    }

    bool nativeEventFilter(const QByteArray& type, void* message,
                           qintptr* result) override {
        const auto* msg = static_cast<MSG*>(message);
        if (type != "windows_generic_MSG" || msg->message != mChanged ||
            !mChanged || !msg->hwnd || msg->hwnd != owner()) {
            return false;
        }
        HWND cover = reinterpret_cast<HWND>(msg->wParam);
        if (cover && GetPropW(cover, kTarget) == msg->hwnd) {
            bind(msg->hwnd, cover);
        } else if (mCover && cover == mCover) {
            release();
        }
        // Posted messages do not always have a result slot in Qt.
        if (result) {
            *result = 0;
        }
        return true;
    }

protected:
    bool eventFilter(QObject* target, QEvent* event) override {
        switch (event->type()) {
            case QEvent::ShortcutOverride:
            case QEvent::KeyPress:
            case QEvent::KeyRelease: {
                const auto* key = static_cast<QKeyEvent*>(event);
                if (key->modifiers() == Qt::AltModifier &&
                    (key->key() == Qt::Key_F4 || key->key() == Qt::Key_Space)) {
                    return false;
                }
                break;
            }
            case QEvent::Wheel:
            case QEvent::InputMethod:
                break;
            default:
                return false;
        }
        auto* widget = qobject_cast<QWidget*>(target);
        if (!widget || widget->window() != mContainer) {
            return false;
        }
        event->accept();
        return true;
    }

private:
    HWND owner() const {
        return reinterpret_cast<HWND>(mContainer->internalWinId());
    }

    void bind(HWND window, HWND cover) {
        auto* tools = mGuest->toolWindow();
        if (!tools || (ToolWindow::inWindowNav() && !tools->leanTitleBar())) {
            return;
        }
        if (tools->leanTitleBar()) {
            tools->leanTitleBar()->setBootCovered(true);
        }
        mOwner = window;
        mCover = cover;
        if (!mWatch.isActive()) {
            qApp->installEventFilter(this);
            mWatch.start(100);
        }
        SetPropW(mOwner, kAccepted, mCover);
        // The picture below it is painted, not shown by the graphics card.
        mGuest->update();
    }

    void release() {
        mWatch.stop();
        qApp->removeEventFilter(this);
        if (owner() == mOwner) {
            RemovePropW(mOwner, kAccepted);
        }
        mCover = nullptr;
        mOwner = nullptr;
        auto* tools = mGuest->toolWindow();
        if (tools && tools->leanTitleBar()) {
            tools->leanTitleBar()->setBootCovered(false);
        }
    }

    const UINT mChanged = RegisterWindowMessageW(L"ModAVD.BootCoverChanged");
    EmulatorContainer* const mContainer;
    EmulatorQtWindow* const mGuest;
    HWND mOwner = nullptr;
    HWND mCover = nullptr;
    QTimer mWatch;
};
}  // namespace

void installWindowsBootCover(EmulatorContainer* container, EmulatorQtWindow* guest) {
    new WindowsBootCover(container, guest);
}

void publishBootContentTop(WId window, int physicalPixels) {
    if (window) {
        // Zero denotes an older QEMU. Full toolbar mode has zero inset.
        SetPropW(reinterpret_cast<HWND>(window), kTop,
                 reinterpret_cast<HANDLE>(static_cast<INT_PTR>(physicalPixels + 1)));
    }
}

bool windowsBootCoverActive(WId window) {
    return window && GetPropW(reinterpret_cast<HWND>(window), kAccepted);
}

void publishWindowsBootClosing() {
    // Keep the event alive until the process exits, including the interval
    // after the last window disappears while Android finishes shutting down.
    static HANDLE closing = nullptr;
    if (closing) {
        return;
    }
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        return;
    }
    const quint64 birth = (quint64(created.dwHighDateTime) << 32) |
                          created.dwLowDateTime;
    const auto name = QStringLiteral("Local\\ModAVD.BootClosing.%1.%2")
                              .arg(GetCurrentProcessId()).arg(birth).toStdWString();
    closing = CreateEventW(nullptr, TRUE, TRUE, name.c_str());
    if (closing) {
        SetEvent(closing);
    }
}

// Copyright (C) 2016 The Android Open Source Project
//
// This software is licensed under the terms of the GNU General Public
// License version 2, as published by the Free Software Foundation, and
// may be copied, distributed, and modified under those terms.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.

#pragma once

#include <qcoreevent.h>                    // for QEvent::Type, QEvent (ptr ...
#include <qobjectdefs.h>                   // for Q_OBJECT, signals, slots
#include <QEvent>                          // for QEvent
#include <QList>                           // for QList
#include <QMargins>                        // for QMargins
#include <QRect>                           // for QRect
#include <QScrollArea>                     // for QScrollArea
#include <QSize>                           // for QSize
#include <QString>                         // for QString
#include <QTimer>                          // for QTimer

#include <memory>

#include "aemu/base/EventNotificationSupport.h"
#include "aemu/base/memory/OnDemand.h"  // for OnDemand
#include "android/skin/qt/ModalOverlay.h"  // for ModalOverlay, ModalOverlay...
#include "android/skin/qt/OverlayMessageCenter.h"
#include "host-common/MultiDisplay.h"

class EmulatorQtWindow;
class QCloseEvent;
class QFocusEvent;
class QInputMethodEvent;
class QKeyEvent;
class QMoveEvent;
class QObject;
class QResizeEvent;
class QShowEvent;
class QSize;
class QString;
class QWidget;
class VirtualSceneInfoDialog;
class GlassesStatusOverlay;
class WindowsLeanFrame;

class EmulatorContainer : public QScrollArea {
    Q_OBJECT

public:
    // The window flags of the lean window, which draws its own title bar
    // (ModAVD#58): frameless to Qt, see WindowsLeanFrame.
    static constexpr Qt::WindowFlags kLeanWindowFlags =
            Qt::Window | Qt::FramelessWindowHint | Qt::WindowSystemMenuHint |
            Qt::WindowMinimizeButtonHint;

    explicit EmulatorContainer(EmulatorQtWindow* window);
    virtual ~EmulatorContainer();

    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    bool event(QEvent* e) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void moveEvent(QMoveEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool viewportEvent(QEvent* event) override;

    void show();
    void showMinimized();

    void stopResizeTimer();
    QSize viewportSize() const;

    // The lean title bar takes the top of the window, above the guest screen.
    void setLeanTitleBarHeight(int height);
    // Where the lean title bar goes: along the top of the window, or of the
    // part of it that is on the screen when it is maximized.
    QRect leanTitleBarGeometry() const;
    // Gives the native window the lean window's frame again; Qt resets the
    // window style whenever it changes the window flags.
    void applyLeanFrame();

    // The room the window has for the guest screen: all of it but the lean
    // title bar and, maximized, what hangs over the screen.
    QSize guestAreaSize() const;
    // Whether the window can have another shape than the guest screen, which
    // is then centered in it between black bars (ModAVD#161): the lean window
    // on Windows, which the system maximizes and snaps.
    bool letterboxes() const;
    // Whether the system holds the window at a size of its own choosing:
    // maximized or snapped.
    bool heldBySystem() const;
    // Whether the window is maximized, as the system has it; snapped is not.
    bool isWindowMaximized() const;
    // The lean title bar's maximize / restore button (ModAVD#185): maximizes
    // the window, or restores it when it is maximized. On Windows that is the
    // system command a double click on the title bar gives.
    void toggleMaximized();
    // Borderless full screen on the Windows lean window: hides the lean title
    // bar, covers the nearest monitor including the taskbar, and restores the
    // previous normal/maximized placement on exit.
    bool isLeanFullScreen() const { return mLeanFullScreen; }
    void setLeanFullScreen(bool fullScreen);
    void toggleLeanFullScreen();
    bool hasPreFullScreenPos() const { return mHasPreFullScreenPos; }
    QPoint preFullScreenPos() const { return mPreFullScreenPos; }

protected:
    bool nativeEvent(const QByteArray& eventType,
                     void* message,
                     qintptr* result) override;

public:

    void prepareForRotation() { mRotating = true; }

    Ui::OverlayMessageCenter& messageCenter();

signals:
    void showModalOverlay(QString text);
    void hideModalOverlay();
    void setModalOverlayFunc(QString text,
                             Ui::ModalOverlay::OverlayButtonFunc func);
    void showVirtualSceneInfoDialog();
    void hideVirtualSceneInfoDialog();
    void displayPowerModeChanged(uint32_t displayId, int mode);

private slots:
    void slot_resizeDone();
    void slot_showModalOverlay(QString text);
    void slot_hideModalOverlay();
    void slot_setModalOverlayFunc(QString text,
                                  Ui::ModalOverlay::OverlayButtonFunc func);
    void slot_showVirtualSceneInfoDialog();
    void slot_hideVirtualSceneInfoDialog();
    void slot_messagesResized();
    void slot_displayPowerModeChanged(uint32_t displayId, int mode);

private:
    void refitLeanFullScreenSoon();
    void startResizeTimer();
    void updateLeanMargins();
    void adjustModalOverlayGeometry();
    void adjustVirtualSceneDialogGeometry();
    void adjustMessagesOverlayGeometry();
    void adjustGlassesStatusOverlayGeometry();

    QString getBootProp(const char* prop);

    EmulatorQtWindow* mEmulatorWindow;
    Ui::ModalOverlay* mModalOverlay = nullptr;
    VirtualSceneInfoDialog* mVirtualSceneInfo = nullptr;
    GlassesStatusOverlay* mGlassesStatusOverlay = nullptr;
    bool mShouldCreateVirtualSceneInfo = false;
    bool mVirtualSceneWindowShown = false;
    android::base::MemberOnDemandT<Ui::OverlayMessageCenter, QWidget*>
            mMessages;
    QList<QEvent::Type> mEventBuffer;
    QTimer mResizeTimer;
    bool mRotating = false;
    int mLeanTitleBarHeight = 0;
    // What a maximized lean window leaves empty along its edges, the part of
    // it that hangs over the screen. Logical pixels.
    QMargins mLeanInset;
#ifdef _WIN32
    std::unique_ptr<WindowsLeanFrame> mLeanFrame;
    bool mLeanFrameThemeConnected = false;
#endif
    bool mLeanFullScreen = false;
    bool mHasPreFullScreenPos = false;
    QPoint mPreFullScreenPos;
    std::unique_ptr<android::base::RaiiEventListener<
            android::DisplayPowerModeNotificationSupport,
            android::DisplayPowerModeChangeEvent>>
            mDisplayPowerModeEventListener;
};

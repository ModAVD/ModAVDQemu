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

#include <QString>
#include <QWidget>

#include <functional>

class QEvent;
class QFrame;
class QLabel;
class QPushButton;
class QResizeEvent;

// The title bar the lean window draws itself (ModAVD#58), at the top of the
// emulator window: the window's icon and title on the left, then screenshot
// (ModAVD#231), volume while the emulator plays sound (ModAVD#226), rotate
// (ModAVD#225), back,
// home, a divider, minimize, maximize / restore (ModAVD#185) and close on the
// right (lean_title_bar::items()). It shows the title and icon of the window
// it sits in. Moving the window by the title bar, and the system menu, are
// the window's (WindowsLeanFrame); this only has the buttons.
//
// It is drawn light or dark as the manager's theme (ModAVD#386): MODAVD_THEME
// is light, dark or system (the default); system follows Windows' app mode
// and changes with it.
class LeanTitleBar : public QWidget {
    Q_OBJECT

public:
    // Logical pixels.
    static constexpr int kHeight = 32;

    LeanTitleBar(QWidget* window, bool volumeShown, bool keymapShown);

    // Whether the lean window is drawn dark now: MODAVD_THEME, and for system
    // Windows' AppsUseLightTheme. The window's border follows it too.
    static bool darkTheme();

    // Where the buttons start, in logical pixels from the left edge.
    int buttonsLeft() const;
    void setButtonsEnabled(bool enabled);
    void setBootCovered(bool covered);

    QPushButton* keymapButton() const { return mKeymap; }
    QPushButton* screenshotButton() const { return mScreenshot; }
    // Null without sound.
    QPushButton* volumeButton() const { return mVolume; }
    // Whether the volume button can be used: without adb it is disabled
    // and its tool tip says |reason| (the only title bar button with one).
    void setVolumeAvailable(bool available, const QString& reason);
    bool volumeAvailable() const { return mVolumeAvailable; }
    // A short note under the screenshot button that goes away by itself, as
    // when a screenshot was not saved; it does not stop anything.
    void showScreenshotNotice(const QString& text);
    QPushButton* rotateButton() const { return mRotate; }
    // Whether the rotate button can be used, as setVolumeAvailable(): it
    // turns the guest's picture over adb.
    void setRotateAvailable(bool available, const QString& reason);
    bool rotateAvailable() const { return mRotateAvailable; }
    QPushButton* backButton() const { return mBack; }
    QPushButton* homeButton() const { return mHome; }
    QPushButton* minimizeButton() const { return mMinimize; }
    QPushButton* maximizeButton() const { return mMaximize; }
    QPushButton* closeButton() const { return mClose; }

    // Where the maximize / restore button learns whether the window is
    // maximized; it asks whenever the window's state or size changes.
    // Without it the button takes the window to be maximized as Qt has it.
    void setMaximizedQuery(std::function<bool()> query);
    // Shows maximize or restore on the button, as the window is now.
    void updateMaximizeButton();
    // The mouse over the maximize / restore button when the window, not Qt,
    // sees it (WindowsLeanFrame): highlighted while |hot|, pressed while
    // |down|.
    void setMaximizeButtonMouse(bool hot, bool down);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    QPushButton* addButton(const char* icon, const QString& tip, int iconSize);
    // Draws the title bar light or dark, as darkTheme() is now.
    void applyTheme();
    // The button's icon from the theme's icon set.
    void updateButtonIcon(QPushButton* button);
    void updateGuestButtons();
    void updateTitle();
    void updateIcon();

    QWidget* mWindow;
    QLabel* mIcon = nullptr;
    QLabel* mTitle = nullptr;
    QPushButton* mKeymap = nullptr;
    QPushButton* mScreenshot = nullptr;
    QPushButton* mVolume = nullptr;
    bool mVolumeAvailable = true;
    QPushButton* mRotate = nullptr;
    bool mRotateAvailable = true;
    bool mButtonsEnabled = true;
    bool mBootCovered = false;
    QPushButton* mBack = nullptr;
    QPushButton* mHome = nullptr;
    QFrame* mDivider = nullptr;
    QPushButton* mMinimize = nullptr;
    QPushButton* mMaximize = nullptr;
    QPushButton* mClose = nullptr;
    std::function<bool()> mMaximizedQuery;
    // Whether the button shows restore.
    bool mShowsRestore = false;
    bool mMaximizeHot = false;
    bool mDark = true;
    // The mouse over the close button, which shows a white cross on red then.
    bool mCloseHot = false;
};

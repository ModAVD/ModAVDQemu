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

#include <QHash>
#include <QIcon>
#include <QList>
#include <QRect>
#include <QString>
#include <QWidget>

#include <functional>

class QEvent;
class QFontMetrics;
class QFrame;
class QLabel;
class QMenu;
class QPushButton;
class QResizeEvent;
class QShortcut;

// Whether the window speaks Chinese: the manager's language (MODAVD_LANG) or,
// when it does not name one, the system's.
bool leanChinese();
QString leanText(const char* english, const char* chinese);

// |name| of an instance as it fits into |width|: what is cut is in the middle,
// so that the number at the end, which tells instances apart, stays.
QString leanInstanceName(const QFontMetrics& metrics, const QString& name, int width);

// The title bar the lean window draws itself (ModAVD#58), at the top of the
// emulator window: the window icon and title on the left, then volume while
// the emulator plays sound (ModAVD#226), rotate (ModAVD#225), back,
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
    virtual int buttonsLeft() const;
    void setButtonsEnabled(bool enabled);
    void setBootCovered(bool covered);

    // Only the Fishtank entry point opts in. Without this, keep the original
    // instance title and native caption, with no tab controls or shortcuts.
    virtual void enableAppTabs();

    // Task IDs are opaque and specific to this emulator instance. An empty
    // active ID selects the fixed Android Home tab; an unmatched ID selects
    // nothing. The app list must not contain the Home tab.
    struct AppTab {
        QString id;
        QString title;
        QIcon icon;
        bool closeable = true;
    };
    // |waiting|: the active tab is the one that was clicked, and Android has
    // not switched to it yet.
    virtual void setAppTabs(const QList<AppTab>& tabs, const QString& activeId,
                            bool waiting = false);
    virtual void setAppTabsEnabled(bool enabled);
    // Interactive part of the tab strip, relative to this widget. The empty
    // area beside it remains native window caption.
    virtual QRect appTabClientRect() const;

signals:
    void appTabActivated(const QString& id);
    void appTabClosed(const QString& id);

public:

    QPushButton* keymapButton() const { return mKeymap; }
    QPushButton* keymapStopButton() const { return mKeymapStop; }
    virtual void setKeymapStopState(bool visible, bool stopped);
    // Null without sound.
    QPushButton* volumeButton() const { return mVolume; }
    // Whether the volume button can be used: without adb it is disabled
    // and its tool tip says |reason|, after the button's name.
    void setVolumeAvailable(bool available, const QString& reason);
    bool volumeAvailable() const { return mVolumeAvailable; }
    void setMediaMuted(bool muted);
    QPushButton* rotateButton() const { return mRotate; }
    // Whether the rotate button can be used, as setVolumeAvailable(): it
    // turns the guest's picture over adb.
    void setRotateAvailable(bool available, const QString& reason);
    bool rotateAvailable() const { return mRotateAvailable; }
    // The guest was asked to turn, and its picture has not yet.
    virtual void setRotating(bool) {}
    // Says |text| for some seconds, if the title bar has a place for that.
    virtual bool showNotice(const QString& text) { return false; }
    // Which of back and home the AVD has; some have neither.
    virtual void setNavigationShown(bool back, bool home);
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
    // The button's icon name in the icon sets, without the set.
    static constexpr char kIconProperty[] = "leanIcon";

    // For a title bar that makes the buttons below itself and calls
    // watchWindow() when it has them.
    struct OwnButtons {};
    LeanTitleBar(QWidget* window, OwnButtons);
    void watchWindow();

    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

    // Draws the title bar light or dark, as darkTheme() is now.
    virtual void applyTheme();
    // The button's icon from the theme's icon set.
    virtual void updateButtonIcon(QPushButton* button);
    virtual void updateGuestButtons();
    virtual void updateTitle();
    virtual void updateIcon();

    QWidget* const mWindow;
    QPushButton* mKeymap = nullptr;
    QPushButton* mKeymapStop = nullptr;
    QPushButton* mVolume = nullptr;
    QPushButton* mRotate = nullptr;
    QPushButton* mBack = nullptr;
    QPushButton* mHome = nullptr;
    QPushButton* mMinimize = nullptr;
    QPushButton* mMaximize = nullptr;
    QPushButton* mClose = nullptr;
    bool mDark;
    bool mButtonsEnabled = true;
    bool mBootCovered = false;
    // Why the volume and rotate buttons cannot be used; empty when they can.
    QString mVolumeReason;
    QString mRotateReason;

private:
    QPushButton* addButton(const char* icon, const QString& tip, int iconSize);
    QPushButton* addAppTabButton(QWidget* parent, bool checkable);
    void updateAppTabAvailability();
    bool showAppTabStrip() const;
    void updateAppTabRoom();
    void layoutAppTabs();
    void activateAppTab(const QString& id);
    void closeAppTab(const QString& id);
    void showAppTabOverflow();
    QList<QPushButton*> appTabFocusOrder() const;
    void focusAppTabs();

    struct AppTabWidgets {
        QWidget* chip = nullptr;
        QPushButton* activate = nullptr;
        QPushButton* close = nullptr;
    };

    QLabel* mIcon = nullptr;
    QLabel* mTitle = nullptr;
    QWidget* mTitleArea = nullptr;
    QWidget* mAppTabControls = nullptr;
    QPushButton* mDesktopTab = nullptr;
    QPushButton* mAppTabsOverflow = nullptr;
    QMenu* mAppTabsMenu = nullptr;
    QMenu* mCloseAppTabsMenu = nullptr;
    QShortcut* mAppTabShortcut = nullptr;
    QList<AppTab> mAppTabs;
    QList<QString> mOverflowAppTabs;
    QHash<QString, AppTabWidgets> mAppTabWidgets;
    QIcon mAppTabFallback;
    QIcon mInstanceIcon;
    QString mInstanceTitle;
    QString mActiveAppTabId = QStringLiteral("unavailable");
    bool mAppTabsEnabled = false;
    bool mVolumeAvailable = true;
    bool mRotateAvailable = true;
    bool mKeymapStopped = false;
    QFrame* mDivider = nullptr;
    std::function<bool()> mMaximizedQuery;
    // Whether the button shows restore.
    bool mShowsRestore = false;
    bool mMaximizeHot = false;
    // The mouse over the close button, which shows a white cross on red then.
    bool mCloseHot = false;
};

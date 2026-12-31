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

#include "android/next-title-bar-logic.h"
#include "android/skin/qt/lean-title-bar.h"
#include "android/skin/qt/next-panel.h"

#include <QHash>
#include <QList>
#include <QPointer>
#include <QTimer>

#include <functional>

class MediaVolume;
class QKeyEvent;
class QShortcut;

// The title bar of the Next window on Windows. Its buttons are taller than
// LeanTitleBar's and never squeezed: what has no room, and what is used less
// often, is in a menu. All tabs are equally wide; a portrait window has one,
// which lists the apps. next-title-bar-logic.h has the sizes.
class NextTitleBar final : public LeanTitleBar {
    Q_OBJECT

public:
    static constexpr int kHeight = android::next_title_bar::kHeight;

    NextTitleBar(QWidget* window, bool volumeShown, bool keymapShown);
    ~NextTitleBar() override;

    int buttonsLeft() const override { return mButtonsLeft; }
    void setNavigationShown(bool back, bool home) override;
    void setKeymapStopState(bool visible, bool stopped) override;
    void setRecordingState(bool active, bool playing, bool paused, int seconds, int count);
    void showRecordingNotice(const QString& text);
    void setRotating(bool rotating) override;
    bool showNotice(const QString& text) override;
    void showHintNotice(const QString& text, const QString& icon);

    void enableAppTabs() override;
    void setAppTabs(const QList<AppTab>& tabs, const QString& activeId,
                    bool waiting = false) override;
    void setAppTabsEnabled(bool enabled) override;
    QRect appTabClientRect() const override;

    // What the volume button, or the menu without it, controls.
    void setMediaVolume(MediaVolume* volume);
    // What the menu says beside rotate, and whether it ticks the frame rate.
    void setRotateNote(std::function<QString()> note) { mRotateNote = std::move(note); }
    void setFrameRateShown(std::function<bool()> shown) { mFrameRateShown = std::move(shown); }
    void setQuickSettingsAvailable(bool available, const QString& reason);
    void setFullScreenQuery(std::function<bool()> fullScreen) {
        mFullScreen = std::move(fullScreen);
    }
    void dismissPanel() { closePanel(); }

signals:
    // Rows of the menu that are no buttons of LeanTitleBar.
    void screenshotRequested();
    void recordingsRequested();
    void recordingPauseRequested();
    void recordingFinishRequested();
    void quickSettingsRequested();
    // The user leaves the app or screen that is in front.
    void guestScreenLeft();
    void fullScreenToggled();
    void frameRateToggled();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void applyTheme() override;
    void updateButtonIcon(QPushButton* button) override;
    void updateGuestButtons() override;
    void updateTitle() override;
    void updateIcon() override;

private:
    class BarButton;
    class Tab;
    enum class Shown { Nothing, Menu, Apps, Volume };

    BarButton* addButton(int kind, const char* icon, const QString& name);
    BarButton* stopButton() const;
    bool guestReady() const { return mButtonsEnabled && !mBootCovered; }
    void relayout();
    // Picks the buttons that have room at this width.
    android::next_title_bar::Buttons pickButtons() const;
    bool portrait() const { return mWindow->height() - kHeight > width(); }
    int tabCount() const;
    // Puts the tabs into the |room| right of the left margin.
    void layoutTabs(int room);
    void placeTab(Tab* tab, int x, int width);
    const AppTab* activeApp() const;
    void leaveScreen(bool leaving);
    QString appName(const AppTab& tab) const;
    QIcon instancePicture() const;
    void activate(const QString& id);
    void closeTab(const QString& id);

    void openPanel(Shown what, QPushButton* anchor);
    void showAnchorOpen(bool open);
    void placeNotice();
    void flushRecordingNotice();
    void fillPanel();
    // After a change of what the open panel shows.
    void refreshPanel();
    void fillMenu(next_ui::Panel* menu);
    void fillApps(next_ui::Panel* list);
    void closePanel();
    void pressAt(const QPoint& global);

    QList<QPushButton*> tabOrder() const;
    void focusTabs();
    bool moveFocus(QPushButton* from, const QKeyEvent* key);

    BarButton* mMore;
    BarButton* mRecordingPause = nullptr;
    BarButton* mRecordingFinish = nullptr;
    BarButton* mOverflow;
    // How the buttons are laid out now.
    android::next_title_bar::Buttons mSizes = {};
    int mButtonsLeft = 0;
    // Where the line between the Android and the window buttons is, or -1.
    int mLineLeft = -1;
    bool mHasBack = true;
    bool mHasHome = true;
    bool mRecordingActive = false;
    QString mPendingRecordingNotice;
    bool mStopShown = false;

    // The instance's own tab, or the one tab that lists the apps.
    Tab* mInstance;
    QHash<QString, Tab*> mTabs;
    QList<AppTab> mApps;
    // The apps behind the arrow.
    QList<QString> mHidden;
    QString mActive = QStringLiteral("unavailable");
    bool mWaiting = false;
    bool mSingle = false;
    bool mTabsReady = false;
    int mTabsRight = 0;
    // After a click on a cross the tabs keep their width while the mouse stays
    // on them, so that the next cross comes under it. 0: they take all room.
    int mHeldWidth = 0;
    QTimer mHold;
    // Says that Android is starting, right of the instance's name.
    QTimer mSlowStart;
    bool mStarting = false;
    QShortcut* mShortcut = nullptr;

    QPointer<next_ui::Notice> mNotice;
    QPointer<next_ui::Panel> mPanel;
    QPointer<QPushButton> mAnchor;
    Shown mShown = Shown::Nothing;
    MediaVolume* mMedia = nullptr;
    std::function<QString()> mRotateNote;
    std::function<bool()> mFrameRateShown;
    bool mQuickSettingsAvailable = true;
    QString mQuickSettingsReason;
    std::function<bool()> mFullScreen;
    bool mRotating = false;
};

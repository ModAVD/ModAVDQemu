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

#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <optional>

class QLabel;
class QPushButton;
class QSlider;

// The media volume of the window's own instance, read and set with adb. Every
// answer of Android's names the level and whether it is muted; until the
// answer to the last change is there, level() is what was asked for.
class MediaVolume final : public QObject {
    Q_OBJECT

public:
    // |port| is the manager's private adb server. |androidPanel| brings up
    // Android's own volume panel, for a guest that answers in another way.
    MediaVolume(const QString& adb,
                const QString& port,
                const QString& serial,
                std::function<void()> androidPanel,
                QObject* parent);
    ~MediaVolume() override;

    int level() const { return mLevel; }
    bool muted() const { return mMuted; }
    // 0 until Android has answered for the first time.
    int highest() const { return mHighest; }
    // Android has answered, but never in a way this can read.
    bool unreadable() const { return mUnreadable; }

    void refresh();
    void setLevel(int level);
    void setMuted(bool muted);
    void showAndroidPanel() { mAndroidPanel(); }

signals:
    void changed();
    // Android did not do what was asked.
    void refused(const QString& reason);

private:
    enum class Action { Read, Mute, Unmute, Set };
    struct Request {
        Action action;
        int level;
    };

    void ask(Request request);
    void finish(bool ok);

    QProcess mAdb;
    QStringList mShell;
    QTimer mTimeout;
    std::function<void()> mAndroidPanel;
    Request mRequest = {Action::Read, 0};
    // The latest change asked for while adb was busy with another one.
    std::optional<Request> mNext;
    int mLevel = 0;
    bool mMuted = false;
    int mHighest = 0;
    // What Android's last answer said.
    int mAnsweredLevel = 0;
    bool mAnsweredMuted = false;
    bool mUnreadable = false;
};

// A mute button, a slider and the level, for a panel of the title bar.
class VolumeRow final : public QWidget {
public:
    VolumeRow(MediaVolume* volume, bool dark, QWidget* parent);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    void showLevel();

    MediaVolume* mVolume;
    QPushButton* mSpeaker;
    QSlider* mSlider;
    QLabel* mNumber;
    QPushButton* mAndroidPanel;
};

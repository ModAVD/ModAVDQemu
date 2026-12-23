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
#include "android/skin/qt/next-volume.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QToolTip>

#include <algorithm>
#include <utility>

#include "android/skin/qt/lean-display-rotation.h"
#include "android/skin/qt/lean-title-bar.h"
#include "android/skin/qt/next-panel.h"

namespace {

constexpr int kAdbTimeoutMs = 5000;

// A click anywhere on the track should land on that step and start a normal
// Qt drag. QSlider otherwise pages towards the click.
class VolumeSlider final : public QSlider {
public:
    explicit VolumeSlider(QWidget* parent) : QSlider(Qt::Horizontal, parent) {
        setPageStep(1);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            QStyleOptionSlider opt;
            initStyleOption(&opt);
            const QRect handle = style()->subControlRect(
                    QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
            if (!handle.contains(event->pos())) {
                setValue(QStyle::sliderValueFromPosition(
                        minimum(), maximum(), event->pos().x() - handle.width() / 2,
                        width() - handle.width(), opt.upsideDown));
            }
        }
        QSlider::mousePressEvent(event);
    }
};

class SpeakerButton final : public QPushButton {
public:
    SpeakerButton(bool dark, QWidget* parent) : QPushButton(parent), mDark(dark) {
        setFixedSize(30, 30);
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_Hover);
    }
    void setSilent(bool silent) {
        mSilent = silent;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const auto& colors = next_ui::look(mDark);
        QPainter painter(this);
        if (isEnabled() && underMouse()) {
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(isDown() ? colors.hover : colors.panelHover);
            painter.drawRoundedRect(QRectF(rect()), 8, 8);
        }
        next_ui::drawIcon(painter,
                          mSilent ? QStringLiteral("key_volume_mute")
                                  : QStringLiteral("volume_up"),
                          QRectF(6, 6, 18, 18), colors.quiet);
    }

private:
    const bool mDark;
    bool mSilent = false;
};

}  // namespace

MediaVolume::MediaVolume(const QString& adb,
                         const QString& port,
                         const QString& serial,
                         std::function<void()> androidPanel,
                         QObject* parent)
    : QObject(parent),
      mShell({"-P", port, "-s", serial, "shell"}),
      mAndroidPanel(std::move(androidPanel)) {
    // The same instance and private server as the rotation watcher. No host
    // shell interprets the guest command or the adb path.
    limitToStandardHandles(&mAdb);
    mAdb.setProgram(adb);
    mAdb.setStandardErrorFile(QProcess::nullDevice());
    mTimeout.setSingleShot(true);
    connect(&mTimeout, &QTimer::timeout, &mAdb, &QProcess::kill);
    connect(&mAdb, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) {
                    finish(false);
                }
            });
    connect(&mAdb, &QProcess::finished, this,
            [this](int code, QProcess::ExitStatus status) {
                finish(status == QProcess::NormalExit && code == 0);
            });
}

MediaVolume::~MediaVolume() {
    disconnect(&mAdb, nullptr, this, nullptr);
    if (mAdb.state() != QProcess::NotRunning) {
        mAdb.kill();
        mAdb.waitForFinished(500);
    }
}

void MediaVolume::refresh() {
    // The answer to a change says the same.
    if (mAdb.state() == QProcess::NotRunning) {
        ask({Action::Read, 0});
    }
}

void MediaVolume::setLevel(int level) {
    level = std::clamp(level, 0, mHighest);
    // The left end mutes. Writing a zero would lose the guest's last audible
    // level, and leave nothing to go back to.
    ask({level == 0 ? Action::Mute : Action::Set, level});
    mLevel = level;
    mMuted = level == 0;
    emit changed();
}

void MediaVolume::setMuted(bool muted) {
    ask({muted ? Action::Mute : Action::Unmute, 0});
    mMuted = muted;
    emit changed();
}

void MediaVolume::ask(Request request) {
    if (mAdb.state() != QProcess::NotRunning) {
        // Only the last of several quick changes counts.
        mNext = request;
        return;
    }
    mRequest = request;
    QString command;
    switch (request.action) {
        case Action::Read:
            break;
        case Action::Mute:
            command = QStringLiteral("cmd audio adj-mute 3");
            break;
        case Action::Unmute:
            command = QStringLiteral("cmd audio adj-unmute 3");
            break;
        case Action::Set:
            command = QStringLiteral("cmd audio set-volume 3 %1").arg(request.level);
            break;
    }
    if (!command.isEmpty()) {
        command += QStringLiteral(" >/dev/null && ");
    }
    // Read both in the same adb call. A muted stream reports level zero even
    // when a louder one is stored, and only Android can bring that back.
    command += QStringLiteral(
            "cmd audio is-stream-mute 3 && cmd media_session volume --stream 3 --get");
    mTimeout.start(kAdbTimeoutMs);
    mAdb.start(mAdb.program(), mShell + QStringList{command});
}

void MediaVolume::finish(bool ok) {
    mTimeout.stop();
    const auto reply = QString::fromUtf8(mAdb.readAllStandardOutput()).trimmed();
    if (const auto next = std::exchange(mNext, std::nullopt)) {
        // Never go back to the result of an older change.
        ask(*next);
        return;
    }
    static const QRegularExpression answer(
            R"(^(true|false)\r?\n(?:[^\n]*\n)*\[V\] volume is (\d+) in range \[0\.\.(\d+)\]$)");
    const auto match = answer.match(reply);
    const int level = match.captured(2).toInt();
    const int highest = match.captured(3).toInt();
    const bool answered = ok && match.hasMatch() && highest > 0 && level <= highest;
    if (answered) {
        mAnsweredMuted = match.captured(1) == QLatin1String("true");
        mAnsweredLevel = level;
        mHighest = highest;
    }
    mUnreadable = !answered && mHighest == 0;
    mLevel = mAnsweredLevel;
    mMuted = mAnsweredMuted;
    emit changed();
    const Action action = mRequest.action;
    if (action == Action::Read) {
        return;
    }
    if (!answered || (action == Action::Mute) != mMuted ||
        (action == Action::Set && level != mRequest.level)) {
        emit refused(leanText("Android kept its volume", "安卓没有改动音量"));
    } else if (action == Action::Unmute && level == 0) {
        emit refused(leanText("The volume is at zero, drag it up",
                                   "音量是零，往右拖就有声音"));
    }
}

VolumeRow::VolumeRow(MediaVolume* volume, bool dark, QWidget* parent)
    : QWidget(parent), mVolume(volume) {
    const auto& colors = next_ui::look(dark);
    setFixedHeight(36);
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(4, 0, 10, 0);
    row->setSpacing(6);

    auto* speaker = new SpeakerButton(dark, this);
    mSpeaker = speaker;
    mSlider = new VolumeSlider(this);
    mSlider->setAccessibleName(leanText("Media volume", "媒体音量"));
    mSlider->setFixedHeight(28);
    mSlider->setMinimumWidth(120);
    mSlider->setStyleSheet(
            QStringLiteral(
                    "QSlider::groove:horizontal { height: 4px; background: %1; border-radius: 2px; }"
                    "QSlider::sub-page:horizontal { background: %2; border-radius: 2px; }"
                    "QSlider::handle:horizontal { background: %2; width: 14px; margin: -5px 0; border-radius: 7px; }"
                    "QSlider::handle:horizontal:disabled, QSlider::sub-page:horizontal:disabled { background: %1; }")
                    .arg(colors.line.name(), colors.slider.name()));
    mNumber = new QLabel(this);
    mNumber->setFixedWidth(18);
    mNumber->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    mNumber->setStyleSheet(QStringLiteral("color: %1; font-size: 12px;")
                                   .arg(colors.note.name()));
    mAndroidPanel = new QPushButton(
            leanText("Open Android's volume panel", "打开安卓音量面板"), this);
    mAndroidPanel->setFocusPolicy(Qt::NoFocus);
    mAndroidPanel->setStyleSheet(
            QStringLiteral("QPushButton { color: %1; background: transparent; border: 0;"
                           " border-radius: 6px; font-size: 13px; padding: 5px; }"
                           "QPushButton:hover { background: %2; }")
                    .arg(colors.text.name(), colors.panelHover.name()));
    row->addWidget(mSpeaker);
    row->addWidget(mSlider, 1);
    row->addWidget(mNumber);
    row->addWidget(mAndroidPanel, 1);

    connect(mSpeaker, &QPushButton::clicked, volume,
            [volume] { volume->setMuted(!volume->muted()); });
    connect(mSlider, &QSlider::valueChanged, volume, &MediaVolume::setLevel);
    connect(mAndroidPanel, &QPushButton::clicked, this, [this] {
        window()->close();
        mVolume->showAndroidPanel();
    });
    connect(volume, &MediaVolume::changed, this, &VolumeRow::showLevel);
    connect(volume, &MediaVolume::refused, this, [this](const QString& reason) {
        QToolTip::showText(mapToGlobal(QPoint(0, height())), reason, this);
    });
    showLevel();
    // The level may have been changed in Android since.
    volume->refresh();
}

void VolumeRow::showLevel() {
    const bool known = mVolume->highest() > 0;
    const bool silent = known && (mVolume->muted() || mVolume->level() == 0);
    const int shown = mVolume->muted() ? 0 : mVolume->level();
    const bool usable = !mVolume->unreadable();
    const bool swapped = mAndroidPanel->isHidden() != usable;
    mSlider->setVisible(usable);
    mNumber->setVisible(usable);
    mAndroidPanel->setVisible(!usable);
    mSlider->setEnabled(known);
    mSpeaker->setEnabled(known && usable);
    static_cast<SpeakerButton*>(mSpeaker)->setSilent(silent);
    const auto name = mVolume->muted() ? leanText("Unmute media", "取消媒体静音")
                                       : leanText("Mute media", "媒体静音");
    mSpeaker->setAccessibleName(name);
    mNumber->setText(known ? QString::number(shown) : QString());
    const QSignalBlocker quiet(mSlider);
    mSlider->setRange(0, std::max(1, mVolume->highest()));
    mSlider->setValue(shown);
    if (auto* panel = dynamic_cast<next_ui::Panel*>(window()); panel && swapped) {
        panel->refit();
    }
}

void VolumeRow::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right) {
        if (mSlider->isEnabled()) {
            mSlider->setValue(mSlider->value() +
                              (event->key() == Qt::Key_Left ? -1 : 1));
        }
        // Taken in any case: it came from the panel and must not go back.
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

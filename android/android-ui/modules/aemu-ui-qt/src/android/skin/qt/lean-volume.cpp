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
#include "android/skin/qt/lean-volume.h"

#include <QPushButton>
#include <QString>
#ifdef _WIN32
#include <QFrame>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QScreen>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTimer>
#include <QToolTip>

#include "android/skin/qt/lean-display-rotation.h"
#endif

#include <string>
#include <utility>

#include "android/emulation/control/adb/AdbInterface.h"
#include "android/lean-title-bar-logic.h"
#include "android/skin/qt/lean-title-bar.h"

namespace tb = android::lean_title_bar;
using android::emulation::AdbInterface;
using android::emulation::OptionalAdbCommandResult;

namespace {

constexpr int kAdbTimeoutMs = 5000;

#ifdef _WIN32
// A click anywhere on the track should land on that step and start a normal
// Qt drag. QSlider otherwise pages towards the click.
class VolumeSlider final : public QSlider {
public:
    explicit VolumeSlider(QWidget* parent) : QSlider(Qt::Horizontal, parent) {
        setAccessibleName(tr("媒体音量"));
        setPageStep(1);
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

class MediaVolumePopup final : public QFrame {
public:
    MediaVolumePopup(LeanTitleBar* bar, const QString& adb, const QString& port,
                     const QString& serial, std::function<void()> nativePanel)
        : QFrame(bar, Qt::Popup | Qt::FramelessWindowHint),
          mBar(bar), mButton(bar->volumeButton()) {
        setObjectName("leanVolumePopup");
        setAttribute(Qt::WA_TranslucentBackground);
        setFixedSize(224, 44);
        auto* row = new QHBoxLayout(this);
        row->setContentsMargins(5, 5, 14, 5);
        row->setSpacing(9);
        mSpeaker.setFixedSize(34, 34);
        mSpeaker.setIconSize(QSize(20, 20));
        mSlider.setFixedHeight(32);
        row->addWidget(&mSpeaker);
        row->addWidget(&mSlider, 1);
        row->addWidget(&mFallback, 1);
        mFallback.hide();
        connect(&mFallback, &QPushButton::clicked, this, [this, nativePanel] {
            close();
            nativePanel();
        });
        connect(&mSpeaker, &QPushButton::clicked, this, [this] {
            run(mMuted ? Action::Unmute : Action::Mute);
        });
        connect(&mSlider, &QSlider::valueChanged, this, [this](int index) {
            if (busy()) {
                mPending = index;
            } else {
                run(Action::Set, index);
            }
        });

        // Use the same instance and private server as the rotation watcher.
        // No host shell interprets the guest command or the adb path.
        limitToStandardHandles(&mAdb);
        mAdb.setProgram(adb);
        mAdb.setStandardErrorFile(QProcess::nullDevice());
        mTarget = {"-P", port, "-s", serial, "shell"};
        mTimeout.setSingleShot(true);
        connect(&mTimeout, &QTimer::timeout, &mAdb, &QProcess::kill);
        connect(&mAdb, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart) {
                finish(false);
            }
        });
        connect(&mAdb, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
            finish(status == QProcess::NormalExit && code == 0);
        });

        connect(mButton, &QPushButton::clicked, this, &MediaVolumePopup::toggle);
        mButton->installEventFilter(this);
        if (mButton->isEnabled()) {
            run(Action::Read);
        }
    }

    ~MediaVolumePopup() override {
        // The title bar may already be deleting its buttons.
        disconnect(&mAdb, nullptr, this, nullptr);
        if (busy()) {
            mAdb.kill();
        }
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QStyleOption opt;
        opt.initFrom(this);
        QPainter painter(this);
        style()->drawPrimitive(QStyle::PE_Widget, &opt, &painter, this);
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == mButton) {
            if (event->type() == QEvent::EnabledChange && !mButton->isEnabled()) {
                close();
                mPending.reset();
            } else if ((event->type() == QEvent::EnabledChange ||
                        event->type() == QEvent::Enter) &&
                       mButton->isEnabled() && !isVisible() && !busy()) {
                // Refresh changes made in Android, without polling the guest.
                run(Action::Read);
            }
        }
        return QFrame::eventFilter(watched, event);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (!rect().contains(event->pos())) {
            // Consume dismissal, including a second click on the anchor.
            setAttribute(Qt::WA_NoMouseReplay);
            close();
            return;
        }
        QFrame::mousePressEvent(event);
    }

private:
    enum class Action { Read, Mute, Unmute, Set };

    void toggle() {
        if (isVisible()) {
            close();
            return;
        }
        const auto& p = tb::palette(LeanTitleBar::darkTheme());
        setStyleSheet(QStringLiteral(
                "#leanVolumePopup { background: %1; border: 1px solid %5; border-radius: 8px; }"
                "QPushButton { color: %2; background: transparent; border: 0; border-radius: 5px; }"
                "QPushButton:hover { background: %3; }"
                "QPushButton:pressed { background: %4; }"
                "QSlider::groove:horizontal { height: 4px; background: %5; border-radius: 2px; }"
                "QSlider::sub-page:horizontal { background: %2; border-radius: 2px; }"
                "QSlider::handle:horizontal { background: %2; width: 14px; margin: -5px 0; border-radius: 7px; }"
                "QSlider::handle:horizontal:disabled, QSlider::sub-page:horizontal:disabled { background: %5; }")
                .arg(p.background, p.text, p.hover, p.pressed, p.divider));

        mSlider.show();
        mFallback.hide();
        mSpeaker.setIcon(mButton->icon());
        mSpeaker.setEnabled(false);
        mSlider.setEnabled(false);
        setAttribute(Qt::WA_NoMouseReplay, false);
        QPoint pos = mButton->mapToGlobal(QPoint(0, mButton->height() + 4));
        const auto area = mButton->screen()->availableGeometry();
        pos.setX(qBound(area.left(), pos.x(), qMax(area.left(), area.right() - width() + 1)));
        if (pos.y() + height() > area.bottom() + 1) {
            pos.setY(mButton->mapToGlobal(QPoint(0, -height() - 4)).y());
        }
        move(pos);
        show();
        if (!busy()) {
            run(Action::Read);
        }
    }

    bool busy() const { return mAdb.state() != QProcess::NotRunning; }

    void run(Action action, int index = 0) {
        // The left end mutes too. Writing a literal zero would discard the
        // guest's last audible step, leaving nothing to restore.
        if (action == Action::Set && index == 0) {
            action = Action::Mute;
        }
        mAction = action;
        mIndex = index;
        mSpeaker.setEnabled(false);
        QString command;
        switch (action) {
            case Action::Read:
                break;
            case Action::Mute:
                command = "cmd audio adj-mute 3";
                break;
            case Action::Unmute:
                command = "cmd audio adj-unmute 3";
                break;
            case Action::Set:
                command = QStringLiteral("cmd audio set-volume 3 %1").arg(index);
                break;
        }
        if (!command.isEmpty()) {
            command += " >/dev/null && ";
        }
        // Read both in the same adb invocation. A muted stream reports zero
        // even when its stored level is nonzero. Only Android restores it.
        command += "cmd audio is-stream-mute 3 && cmd media_session volume --stream 3 --get";
        mTimeout.start(kAdbTimeoutMs);
        mAdb.setArguments(mTarget + QStringList{command});
        mAdb.start();
    }

    void finish(bool ok) {
        mTimeout.stop();
        const auto reply = QString::fromUtf8(mAdb.readAllStandardOutput()).trimmed();
        if (!mButton->isEnabled()) {
            return;
        }
        static const QRegularExpression volume(
                R"(^(true|false)\r?\n(?:[^\n]*\n)*\[V\] volume is (\d+) in range \[0\.\.(\d+)\]$)");
        const auto match = volume.match(reply);
        bool validLevel = false;
        const int level = match.captured(2).toInt(&validLevel);
        const int high = match.captured(3).toInt();
        if (!ok || !validLevel || high <= 0 || level > high) {
            mPending.reset();
            mSlider.hide();
            mFallback.show();
            return;
        }
        mMuted = match.captured(1) == "true";
        mBar->setMediaMuted(mMuted);
        mSpeaker.setIcon(mButton->icon());
        const auto name = mMuted ? tr("取消媒体静音") : tr("媒体静音");
        mSpeaker.setAccessibleName(name);
        mSpeaker.setToolTip(name);

        // While dragging, only send the most recent step. Never snap the
        // thumb back to the result of an older write.
        if (auto next = std::exchange(mPending, std::nullopt)) {
            run(Action::Set, *next);
            return;
        }
        const QSignalBlocker block(&mSlider);
        mSlider.setRange(0, high);
        mSlider.setValue(level);
        mSlider.setEnabled(true);
        mSpeaker.setEnabled(true);
        if (isVisible() &&
            ((mAction == Action::Mute && !mMuted) ||
             (mAction == Action::Unmute && mMuted) ||
             (mAction == Action::Set && (level != mIndex || mMuted)))) {
            QToolTip::showText(mapToGlobal(QPoint(0, height())),
                               tr("安卓未确认媒体音量变更"), this);
        } else if (isVisible() && mAction == Action::Unmute && level == 0) {
            QToolTip::showText(mapToGlobal(QPoint(0, height())),
                               tr("媒体音量为零，请拖动滑条调高"), this);
        }
    }

    LeanTitleBar* mBar;
    QPushButton* mButton;
    QPushButton mSpeaker{this};
    VolumeSlider mSlider{this};
    QPushButton mFallback{tr("打开安卓音量面板"), this};
    QProcess mAdb;
    QStringList mTarget;
    QTimer mTimeout;
    Action mAction = Action::Read;
    bool mMuted = false;
    int mIndex = 0;
    std::optional<int> mPending;
};
#endif  // _WIN32

}  // namespace

LeanVolumeControl::LeanVolumeControl(LeanTitleBar* titleBar,
                                     AdbGetter adb,
                                     std::string adbServerPort)
    : QObject(titleBar),
      mTitleBar(titleBar),
      mAdb(std::move(adb)),
      mAdbServerPort(tb::resolveAdbServerPort(
              adbServerPort.empty() ? nullptr : adbServerPort.c_str(),
              nullptr)) {
    if (mAdbServerPort.empty()) {
        mTitleBar->setVolumeAvailable(
                false, QString::fromUtf8("音量：没有可用的 adb 服务，调不了"));
    }
}

void LeanVolumeControl::checkAvailable(std::optional<int> nextSerialPort) {
    if (!mTitleBar->volumeAvailable()) {
        return;
    }
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || adb->adbPath().empty()) {
        mTitleBar->setVolumeAvailable(
                false, QString::fromUtf8("音量：没找到 adb，调不了"));
        return;
    }
#ifdef _WIN32
    if (nextSerialPort) {
        const std::string serial = "emulator-" + std::to_string(*nextSerialPort);
        if (*nextSerialPort > 0 && *nextSerialPort <= 65535 && adb->serialString().empty()) {
            adb->setSerialNumberPort(*nextSerialPort);
        }
        if (*nextSerialPort <= 0 || *nextSerialPort > 65535 ||
            adb->serialString() != serial) {
            mTitleBar->setVolumeAvailable(false, tr("音量：无法确认当前实例"));
            return;
        }
        new MediaVolumePopup(mTitleBar, QString::fromStdString(adb->adbPath()),
                             QString::fromStdString(mAdbServerPort),
                             QString::fromStdString(serial),
                             [this] { showPanel(); });
        return;
    }
#endif
    connect(mTitleBar->volumeButton(), &QPushButton::clicked, this,
            &LeanVolumeControl::showPanel);
}

void LeanVolumeControl::showPanel() {
    AdbInterface* adb = mAdb ? mAdb() : nullptr;
    if (!adb || mAdbServerPort.empty()) {
        return;
    }
    // The panel is the answer; the command's own result says nothing more.
    adb->runAdbCommand(
            tb::withAdbServerPort(mAdbServerPort, tb::showVolumePanelArgs()),
            [](const OptionalAdbCommandResult&) {}, kAdbTimeoutMs, false);
}

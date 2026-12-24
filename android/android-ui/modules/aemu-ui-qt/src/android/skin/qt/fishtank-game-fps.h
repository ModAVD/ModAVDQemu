// Copyright 2026 ModAVD contributors.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "android/skin/qt/guest-present-fps-wire.h"
#ifdef _WIN32
#include "android/skin/qt/next-panel.h"
#endif

#include <QEvent>
#include <QFontMetrics>
#include <QKeySequence>
#include <QLocale>
#include <QPainter>
#include <QPixmap>
#include <QShortcut>
#include <QTimer>
#include <QtMath>
#include <QWidget>

#include <atomic>
#include <memory>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

class FishtankGameFps final : public QObject {
public:
    explicit FishtankGameFps(QWidget* screen, std::shared_ptr<std::atomic<int>> lastRate)
        : mScreen(screen), mLastRate(std::move(lastRate)) {
        auto* shortcut = new QShortcut(
            QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F12), screen);
        shortcut->setAutoRepeat(false);
        connect(shortcut, &QShortcut::activated, this, [this] { toggle(); });
        connect(&mTimer, &QTimer::timeout, this, [this] { refreshRate(); });
        if (qgetenv("MODAVD_SHOW_FPS") == "1") toggle();
    }

    bool enabled() const { return mEnabled; }
    bool running() const noexcept { return mRunning; }
    int guestRate() const noexcept { return mLastRate->load(std::memory_order_relaxed); }

    // No rate comes in while the picture stream is paused.
    void setPaused(bool paused) {
        mPaused = paused;
        reconcile();
    }

    void toggle() {
        mEnabled = !mEnabled;
        if (mEnabled) {
            mScreen->installEventFilter(this);
            if (mScreen->window() != mScreen) mScreen->window()->installEventFilter(this);
        } else {
            mScreen->removeEventFilter(this);
            if (mScreen->window() != mScreen) mScreen->window()->removeEventFilter(this);
        }
        reconcile();
    }

    // What to show over the guest's picture at |at|, null for nothing.
    QPixmap badge(const QRect& guest, qreal dpr, QPoint* at) {
        if (!mRunning || mRate == guest_present_fps_wire::kUnknownRate) return {};
        if (mBadge.isNull() || mBadge.devicePixelRatio() != dpr) renderBadge(dpr);
        mBadgeRect = QRect(guest.topLeft() + QPoint(8, 8),
                           mBadge.deviceIndependentSize().toSize());
        *at = mBadgeRect.topLeft();
        return mBadge;
    }

    void paint(QPainter& p, const QRect& guest, qreal dpr, const QPaintEvent&) {
        QPoint at;
        const QPixmap shown = p.isActive() ? badge(guest, dpr, &at) : QPixmap();
        if (!shown.isNull()) p.drawPixmap(at, shown);
    }

#ifdef _WIN32
    bool nativeMenu(void* message, qintptr* result) {
        constexpr UINT kToggleFps = 0x1CA0;
        const auto* msg = static_cast<const MSG*>(message);
        if (msg->message == WM_INITMENUPOPUP) {
            HMENU menu = reinterpret_cast<HMENU>(msg->wParam);
            if (!menu || menu != GetSystemMenu(msg->hwnd, FALSE)) return false;
            if (GetMenuState(menu, kToggleFps, MF_BYCOMMAND) == UINT(-1)) {
                InsertMenuW(menu, SC_CLOSE, MF_BYCOMMAND | MF_STRING, kToggleFps,
                  mChinese ? L"显示安卓帧率\tCtrl+Shift+F12"
                           : L"Show Android FPS\tCtrl+Shift+F12");
            }
            CheckMenuItem(menu, kToggleFps, MF_BYCOMMAND |
                          (mEnabled ? MF_CHECKED : MF_UNCHECKED));
        } else if (msg->message == WM_SYSCOMMAND &&
                   (msg->wParam & 0xfff0) == kToggleFps) {
            toggle();
            if (result) *result = 0;
            return true;
        }
        return false;
    }
#endif

protected:
    bool eventFilter(QObject*, QEvent* event) override {
        switch (event->type()) {
        case QEvent::Hide: setRunning(false); break;
        case QEvent::Show:
        case QEvent::WindowStateChange:
            QTimer::singleShot(0, this, [this] { reconcile(); });
            break;
        default: break;
        }
        return false;
    }

private:
    void reconcile() {
        setRunning(mEnabled && !mPaused && mScreen->isVisible() &&
                   !mScreen->window()->isMinimized());
    }

    void setRunning(bool value) {
        if (mRunning == value) return;
        mRunning = value;
        mScreen->update();
        if (mRunning) {
            refreshRate();
            mTimer.start(100);
        } else {
            mTimer.stop();
        }
    }

    void refreshRate() {
        const int value = mLastRate->load(std::memory_order_relaxed);
        if (mRate == value) return;
        mRate = value;
        mBadge = QPixmap();
        if (mBadgeRect.isEmpty()) mScreen->update();
        else mScreen->update(mBadgeRect);
    }

    static QString badgeText(int rate) { return QStringLiteral("%1FPS").arg(rate); }

    void renderBadge(qreal dpr) {
#ifdef _WIN32
        const QFont font = next_ui::sized(mScreen->font(), 13, badgeText(8888), true);
        const auto draw = next_ui::drawText;
#else
        QFont font = mScreen->font();
        font.setPixelSize(13);
        font.setWeight(QFont::DemiBold);
        const auto draw = [](QPainter& p, const QRectF& rect, int flags,
                             const QString& text) { p.drawText(rect, flags, text); };
#endif
        const QFontMetrics metrics(font);
        const QSize size(metrics.horizontalAdvance(badgeText(8888)) + 18,
                         metrics.height() + 8);
        mBadge = QPixmap(qCeil(size.width() * dpr), qCeil(size.height() * dpr));
        mBadge.setDevicePixelRatio(dpr);
        mBadge.fill(Qt::transparent);
        QPainter p(&mBadge);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 180));
        p.drawRoundedRect(QRect(QPoint(), size), 5, 5);
        p.setPen(Qt::white);
        p.setFont(font);
        draw(p, QRect(QPoint(), size), Qt::AlignCenter, badgeText(mRate));
    }

    QWidget* mScreen;
    std::shared_ptr<std::atomic<int>> mLastRate;
    QTimer mTimer;
    QPixmap mBadge;
    QRect mBadgeRect;
    int mRate = guest_present_fps_wire::kUnknownRate;
    bool mEnabled = false;
    bool mPaused = false;
    bool mRunning = false;
    const bool mChinese = QLocale().language() == QLocale::Chinese;
};

// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <QPainter>
#include <QImage>
#include <QFontMetrics>
#include <QtGlobal>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <optional>

namespace android::skin {
// Workers count actual SDK submissions. Only the GUI samples and renders the
// badge; no game-frame pixels are ever mutated for telemetry.
class HostFrameRateBadge final {
public:
    using Clock = std::chrono::steady_clock;
    void countPresented(uint64_t n = 1) noexcept {
        mPresented.fetch_add(n, std::memory_order_relaxed);
    }
    void reset(Clock::time_point now = Clock::now()) noexcept {
        mStart = now;
        mLastPresented = mPresented.load(std::memory_order_relaxed);
        mOutputRate.reset();
    }
    std::optional<int> sample(Clock::time_point now = Clock::now()) noexcept {
        if (mStart == Clock::time_point{}) { reset(now); return {}; }
        const double seconds = std::chrono::duration<double>(now - mStart).count();
        if (seconds > 2.5 || seconds < 0.0) { reset(now); return {}; }
        if (seconds < 1.0) return mOutputRate;
        const auto presented = mPresented.load(std::memory_order_relaxed);
        mOutputRate = static_cast<int>(std::lround(double(presented - mLastPresented) / seconds));
        mLastPresented = presented;
        mStart = now;
        return mOutputRate;
    }
    static QString text(int guestRate, int outputRate) {
        const QString source = guestRate >= 0 ? QString::number(guestRate) : QStringLiteral("?");
        return QStringLiteral("FPS%1(%2)").arg(source, QString::number(outputRate));
    }
    static QImage render(const QString& text, QFont font, qreal scale) {
        font.setPixelSize(qMax(10, qRound(13 * scale)));
        font.setWeight(QFont::DemiBold);
        const QFontMetrics metrics(font);
        const int pad = qMax(3, qRound(6 * scale));
        QImage image(metrics.horizontalAdvance(text) + 2 * pad,
                     metrics.height() + pad, QImage::Format_ARGB32_Premultiplied);
        if (image.isNull()) return image;
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setFont(font);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 180));
        painter.drawRoundedRect(image.rect(), 4 * scale, 4 * scale);
        painter.setPen(Qt::white);
        painter.drawText(image.rect(), Qt::AlignCenter, text);
        painter.end();
        return image;
    }
private:
    std::atomic<uint64_t> mPresented{0};
    Clock::time_point mStart{};
    uint64_t mLastPresented=0;
    std::optional<int> mOutputRate;
};
} // namespace android::skin

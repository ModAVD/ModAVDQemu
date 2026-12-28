// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <QObject>
#include <QImage>
#include <QRect>
#include <QSize>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
class QWidget;
namespace modavd::frame_inputs {class PendingRendererFrame;}
namespace android::skin {
class HostNativeFrameWindow final : public QObject {
public:
    using Fallback = std::function<void(const QImage&)>;
    using Telemetry = std::function<std::pair<int,bool>()>;
    explicit HostNativeFrameWindow(QWidget* owner,Fallback fallback,Telemetry telemetry);
    ~HostNativeFrameWindow() override;
    static bool requested();
    void setViewport(const QRect& logical,const QSize& physical,bool visible,double dpr,int guestRate,bool showRate);
    // Source-thread entry points: copy borrowed shared-memory storage once.
    void enqueueOwnedFrame(const QImage& frame);
    void enqueueBorrowedFrame(const QImage& frame);
    void notifyDisplay(uint32_t display);
    bool presenting() const noexcept;
    // GUI thread only. The backend gave up for good: the window shows the picture itself.
    bool failed() const noexcept;
    bool canReceiveExplicitRendererFrame() const noexcept;
    void enqueueExplicitRendererFrame(std::shared_ptr<modavd::frame_inputs::PendingRendererFrame>);
protected:
    bool eventFilter(QObject*, QEvent*) override;
private:
    struct Impl;
    std::unique_ptr<Impl> m;
};
}

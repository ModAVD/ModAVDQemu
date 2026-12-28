// SPDX-License-Identifier: Apache-2.0
#include "host-native-frame-window.h"
#include "host-frame-rate-badge.h"
#include "host-fg-capabilities.h"
#include "dlss-host-cadence.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QWidget>
#include <QCoreApplication>
#include <QMetaObject>
#include <QDebug>
#include <QEvent>
#include <QTimer>
#include <cstdio>
#if defined(MODAVD_HOST_FRAMEGEN_XESS) || defined(MODAVD_HOST_FRAMEGEN_FSR) || defined(MODAVD_HOST_FRAMEGEN_DLSS)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#ifdef MODAVD_HOST_FRAMEGEN_XESS
#include "xess-host-presenter.h"
#endif
#ifdef MODAVD_HOST_FRAMEGEN_FSR
#include "fsr-split-presenter.h"
#endif
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
#include "dlss-host-presenter.h"
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
#include "capture-v4-frame.h"
#endif
#endif
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <atomic>
#include <chrono>
#include <utility>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <thread>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace android::skin {
namespace {
using NativeClock=std::chrono::steady_clock;
enum class Backend { None, Fsr, Xess, Dlss, Spatial };
unsigned spatialTarget(){
#ifndef MODAVD_HOST_SUPER_RESOLUTION
    // Without FSR1, only an explicitly selected DLSS SR path can request a native presenter.
    if(qgetenv("MODAVD_HOST_SUPER_RESOLUTION_BACKEND")!="dlss")return 0;
#endif
    const auto target=qgetenv("MODAVD_HOST_SUPER_RESOLUTION");
    if(target=="1080p")return 1080;
    if(target=="1440p")return 1440;
    if(target=="2160p")return 2160;
    return 0;
}
Backend backend() {
    const auto spatial=spatialTarget()?Backend::Spatial:Backend::None;
    if(qEnvironmentVariableIntValue("MODAVD_HOST_FRAME_GENERATION")!=1){
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
        if(spatialTarget()&&qgetenv("MODAVD_HOST_SUPER_RESOLUTION_BACKEND")=="dlss")return Backend::Dlss;
#endif
        return spatial;
    }
    const bool fsr=qEnvironmentVariableIntValue("MODAVD_HOST_FRAME_GENERATION_FSR")==1;
    const bool xess=qEnvironmentVariableIntValue("MODAVD_HOST_FRAME_GENERATION_XESS")==1;
    const bool dlss=qEnvironmentVariableIntValue("MODAVD_HOST_FRAME_GENERATION_DLSS")==1;
    if(int(fsr)+int(xess)+int(dlss)!=1)return spatial;
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
    if(dlss)return Backend::Dlss;
#endif
#ifdef MODAVD_HOST_FRAMEGEN_FSR
    if(fsr)return Backend::Fsr;
#endif
#ifdef MODAVD_HOST_FRAMEGEN_XESS
    if(xess)return Backend::Xess;
#endif
    return spatial;
}
const char* label(Backend backend) {return backend==Backend::Fsr?"FSR":backend==Backend::Dlss?"DLSS":backend==Backend::Spatial?"SR":"XeSS";}
// Cumulative, actually accepted/presented work. Submission is not presentation,
// particularly for a provider with an independent presentation worker.
struct PresenterStats {
    uint64_t accepted=0,output=0,providerIngress=0,real=0,generated=0;
    uint64_t generationBusy=0,ringBusy=0,evictedReal=0,skippedGenerated=0;
    uint64_t droppedReal=0,stoppedReal=0,failedReal=0,presentBackpressure=0;
};
struct Presenter {
    using Observer=std::function<void()>;
    virtual ~Presenter()=default;
    virtual bool submit(const QImage&,float,bool)=0; // false is measured overload, not failure
    virtual bool submitRenderer(const std::shared_ptr<modavd::frame_inputs::PendingRendererFrame>&){return false;}
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
    virtual bool submitV4(const std::shared_ptr<modavd::CaptureV4Frame>&){return false;}
#endif
    virtual PresenterStats snapshot()=0;
    virtual bool asynchronous() const noexcept {return false;}
};
#ifdef MODAVD_HOST_FRAMEGEN_XESS
struct XessPresenter final : Presenter {
    Context context;
    PresenterStats counts;
    XessPresenter(HWND hwnd,const QSize& size,const std::wstring& dir) {
        bool parsed=false;
        const int n=qEnvironmentVariableIntValue("MODAVD_HOST_FRAME_GENERATION_MULTIPLIER",&parsed);
        if(qEnvironmentVariableIsSet("MODAVD_HOST_FRAME_GENERATION_MULTIPLIER")&&!parsed)
            throw std::runtime_error("invalid XeSS multiplier");
        const unsigned multiplier=parsed&&n>0?unsigned(n):parsed?0u:2u;
        context.open(hwnd,size.width(),size.height(),dir,true,multiplier,spatialTarget());
    }
    bool submit(const QImage& image,float ms,bool reset) override {
        auto r=context.present(image.constBits(),size_t(image.bytesPerLine()),ms,reset,
                               image.format()==QImage::Format_RGB888);
        if(r.frameGenResult<0)throw std::runtime_error("XeSS frame generation failed: "+std::to_string(r.frameGenResult));
        ++counts.accepted;counts.output+=r.framesPresented;
        return true;
    }
    PresenterStats snapshot() override { return counts; }
};
#endif
#ifdef MODAVD_HOST_FRAMEGEN_FSR
struct FsrPresenter final : Presenter {
    modavd::FsrSplitPresenter context;
    uint32_t lastCount=0;
    uint64_t outputCount=0;
    FsrPresenter(HWND hwnd,const QSize& size,const std::wstring& dir,Observer notify,bool frameGeneration=true) {
        if(!context.open(hwnd,unsigned(size.width()),unsigned(size.height()),dir,frameGeneration,std::move(notify),spatialTarget()))
            throw std::runtime_error(context.error());
        lastCount=context.presentCount();
    }
    bool submit(const QImage& image,float ms,bool reset) override {
        using Result=modavd::FsrSplitPresenter::SubmitResult;
        const auto result=context.submit(image.constBits(),size_t(image.bytesPerLine()),ms,reset,
                                         image.format()==QImage::Format_RGB888);
        if(result==Result::Failed)throw std::runtime_error(context.error());
        return result==Result::Accepted;
    }
    bool asynchronous() const noexcept override {return true;}
    PresenterStats snapshot() override {
        const auto actual=context.stats();
        if(actual.failed)throw std::runtime_error(context.error());
        // Extend the native DXGI uint32 counter across any wrap. Never derive
        // the HUD rate from source admissions or assume a generated frame.
        outputCount+=uint32_t(actual.dxgiPresentCount-lastCount);
        lastCount=actual.dxgiPresentCount;
        PresenterStats s{};
        s.accepted=actual.accepted;s.output=outputCount;s.providerIngress=actual.ingress;
        s.real=actual.presentedReal;s.generated=actual.presentedGenerated;
        s.generationBusy=actual.generationBusy;s.ringBusy=actual.ringBusy;
        s.evictedReal=actual.evictedReal;s.skippedGenerated=actual.skippedGenerated;
        s.droppedReal=actual.droppedReal;s.stoppedReal=actual.stoppedReal;
        s.failedReal=actual.failedReal;s.presentBackpressure=actual.presentBackpressure;
        return s;
    }
};
#endif
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
struct DlssPresenter final : Presenter {
    modavd::DlssHostPresenter context;
    PresenterStats counts;
    DlssPresenter(HWND hwnd,const QSize& size,const std::wstring& dir) {
        bool parsed=false;int n=qEnvironmentVariableIntValue("MODAVD_HOST_FRAME_GENERATION_MULTIPLIER",&parsed);
        const unsigned multiplier=qEnvironmentVariableIntValue("MODAVD_HOST_FRAME_GENERATION")==1?(parsed?unsigned(n):2):1;
        context.open(hwnd,unsigned(size.width()),unsigned(size.height()),(std::filesystem::path(dir)/L"dlss").wstring(),multiplier,spatialTarget());
    }
    bool submit(const QImage& image,float,bool reset) override {
        const auto r=context.present(image.constBits(),size_t(image.bytesPerLine()),reset,image.format()==QImage::Format_RGB888);
        // No SDK call was made: a default-constructed SDK status is irrelevant.
        if(!r.submitted)return false;
        if(r.status)throw std::runtime_error("DLSS frame generation status: "+std::to_string(r.status));
        if(!r.presented)return false; // keep the RGB surface until a successful SDK presentation
        ++counts.accepted;counts.output+=r.presented;return true;
    }
    bool submitRenderer(const std::shared_ptr<modavd::frame_inputs::PendingRendererFrame>& frame) override {
        const auto r=context.presentRenderer(frame);
        if(!r)return false;
        if(r->status)throw std::runtime_error("DLSS renderer generation status: "+std::to_string(r->status));
        if(!r->presented)return false; // a zero count cannot make the child visible
        ++counts.accepted;counts.output+=r->presented;return true;
    }
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
    bool submitV4(const std::shared_ptr<modavd::CaptureV4Frame>& frame) override {
        const auto r=context.presentV4(frame);
        if(!r||!r->presented)return false;
        if(r->status)throw std::runtime_error("V4 DLSS status "+std::to_string(r->status));
        ++counts.accepted;counts.output+=r->presented;return true;
    }
#endif

    PresenterStats snapshot() override {return counts;}
};
#endif
std::unique_ptr<Presenter> openPresenter(Backend kind,HWND hwnd,const QSize& size,Presenter::Observer notify) {
    if(spatialTarget()&&qgetenv("MODAVD_HOST_SUPER_RESOLUTION_BACKEND")=="dlss"&&kind!=Backend::Dlss)
        throw std::runtime_error("DLSS SR requires DLSS presenter (FG off or DLSS FG)");
    const auto dir=QCoreApplication::applicationDirPath().toStdWString();
#ifdef MODAVD_HOST_FRAMEGEN_FSR
    if(kind==Backend::Fsr)return std::make_unique<FsrPresenter>(hwnd,size,dir,std::move(notify));
#ifdef MODAVD_HOST_SUPER_RESOLUTION
    if(kind==Backend::Spatial)return std::make_unique<FsrPresenter>(hwnd,size,dir,std::move(notify),false);
#endif
#endif
#ifdef MODAVD_HOST_FRAMEGEN_XESS
    if(kind==Backend::Xess)return std::make_unique<XessPresenter>(hwnd,size,dir);
#endif
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
    if(kind==Backend::Dlss)return std::make_unique<DlssPresenter>(hwnd,size,dir);
#endif
    throw std::runtime_error("host frame generation backend unavailable");
}
LRESULT CALLBACK surfaceProc(HWND hwnd,UINT message,WPARAM w,LPARAM l) {
    switch(message) {
    case WM_NCHITTEST:return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
    case WM_ERASEBKGND:return 1;
    default:return DefWindowProcW(hwnd,message,w,l);
    }
}
}
struct HostNativeFrameWindow::Impl {
    struct Job {QImage image; QSize size; uint64_t epoch, sequence; NativeClock::time_point arrival;
        std::shared_ptr<modavd::frame_inputs::PendingRendererFrame> rendererFrame{};
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
        std::shared_ptr<modavd::CaptureV4Frame> v4Frame{};
#endif
        bool nativeFrame() const noexcept {
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
            return bool(rendererFrame) || bool(v4Frame);
#else
            return bool(rendererFrame);
#endif
        }
    };
    // Only three explicit leases may be outstanding on the authenticated pipe.
    static constexpr size_t kRendererQueueLimit=3;
    HostNativeFrameWindow* self;
    QWidget* owner;
    Fallback fallback;
    Telemetry telemetry;
    Backend kind=backend();
    HostFrameRateBadge rate;
    HWND hwnd=nullptr,hudWindow=nullptr,hudOwner=nullptr;
    // GUI-only fields. The independent owned layered popup is DWM-composited
    // above the native DXGI child, not drawn into its surface.
    QRect physicalRect;
    QTimer hudTimer;
    QImage hudImage;
    QString hudText;
    qreal hudDpr=1.0,renderedDpr=0.0;
    bool ready=false,failed=false,hudVisible=false,hudBitmapReady=false;
    bool hudPaintWarned=false,hudPaintReported=false;
    QPoint hudScreenPosition;
    // Shared source/worker configuration and single latest-frame mailbox.
    std::mutex mutex;
    std::condition_variable cv;
    QSize size,sourceExtent;
    bool active=false,stopping=false,providerUpdate=false;
    bool nativeShown=false,fallbackPosted=false;
    QImage latestReal; // owned, immutable source frame, guarded by mutex
    uint64_t epoch=1,received=0,dropped=0,sequence=0,visibilityGeneration=0;
    uint32_t display=std::numeric_limits<uint32_t>::max();
    std::optional<Job> job;
    std::deque<Job> rendererJobs;
    NativeClock::time_point lastRendererIngress{};
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
    NativeClock::time_point lastV4Ingress{};
#endif
    void clearQueuedLocked(){
        if(job){++dropped;job.reset();}
        dropped+=rendererJobs.size();rendererJobs.clear();lastRendererIngress={};
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
        lastV4Ingress={};
#endif
    }
    std::thread worker;
    explicit Impl(HostNativeFrameWindow* q,QWidget* view,Fallback cb,Telemetry readTelemetry)
        :self(q),owner(view),fallback(std::move(cb)),telemetry(std::move(readTelemetry)) {
        WNDCLASSW wc{};wc.hInstance=GetModuleHandleW(nullptr);wc.lpfnWndProc=surfaceProc;wc.lpszClassName=L"ModAVDHostFrameSurface";
        RegisterClassW(&wc);
        // Do not force owner to become native: it would change Qt titlebar z-order.
        hwnd=CreateWindowExW(WS_EX_TRANSPARENT|WS_EX_NOACTIVATE,wc.lpszClassName,L"",WS_CHILD|WS_DISABLED,
            0,0,1,1,reinterpret_cast<HWND>(owner->window()->winId()),nullptr,wc.hInstance,nullptr);
        if(!hwnd){failed=true;return;}
        wc.lpszClassName=L"ModAVDHostFrameRateBadge";
        RegisterClassW(&wc);
        // DXGI can occlude an ordinary sibling child HWND even at the correct
        // child z-order. A top-level owned popup is independently composited.
        // Ownership keeps it above its emulator, without global topmost or focus.
        hudOwner=reinterpret_cast<HWND>(owner->window()->winId());
        hudWindow=CreateWindowExW(WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_TRANSPARENT,
            wc.lpszClassName,L"",WS_POPUP|WS_DISABLED,0,0,1,1,hudOwner,
            nullptr,wc.hInstance,nullptr);
        if(!hudWindow)qWarning()<<"host FPS overlay create failed:"<<GetLastError();
        QObject::connect(&hudTimer,&QTimer::timeout,self,[this]{refreshHud();});
        worker=std::thread([this]{loop();});
    }
    ~Impl(){
        hudTimer.stop();
        {std::lock_guard<std::mutex> lock(mutex);stopping=true;clearQueuedLocked();}
        cv.notify_one();if(worker.joinable())worker.join();
        if(hudWindow)DestroyWindow(hudWindow);
        if(hwnd)DestroyWindow(hwnd);
    }
    void hideHud(){
        if(hudWindow&&hudVisible)ShowWindow(hudWindow,SW_HIDE);
        hudVisible=false;
    }
    bool hudPoint(const QSize& imageSize,POINT* pt) const {
        const int pad=qMax(3,qRound(6*hudDpr));
        if(!hudOwner||!pt||imageSize.isEmpty()||
           imageSize.width()+2*pad>physicalRect.width()||
           imageSize.height()+2*pad>physicalRect.height())return false;
        *pt=POINT{physicalRect.x()+pad,physicalRect.y()+pad};
        return ClientToScreen(hudOwner,pt)!=FALSE;
    }
    bool ownerForeground() const {
        const HWND foreground=GetForegroundWindow();
        return foreground&&hudOwner&&
            GetAncestor(foreground,GA_ROOTOWNER)==GetAncestor(hudOwner,GA_ROOTOWNER);
    }
    bool uploadHud(const QImage& image){
        POINT pt{};
        if(image.format()!=QImage::Format_ARGB32_Premultiplied||
           !hudPoint(image.size(),&pt))return false;
        // UpdateLayeredWindow submits the actual alpha-blended pixels to the
        // desktop compositor. WM_PAINT on the old sibling was not sufficient.
        BITMAPINFO info{};
        info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=image.width();
        info.bmiHeader.biHeight=-image.height();
        info.bmiHeader.biPlanes=1;
        info.bmiHeader.biBitCount=32;
        info.bmiHeader.biCompression=BI_RGB;
        HDC screen=GetDC(nullptr);
        if(!screen)return false;
        HDC dc=CreateCompatibleDC(screen);
        void* pixels=nullptr;
        HBITMAP bitmap=dc?CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0):nullptr;
        bool uploaded=false;
        DWORD error=ERROR_SUCCESS;
        if(bitmap&&pixels){
            const HGDIOBJ old=SelectObject(dc,bitmap);
            if(old&&old!=HGDI_ERROR){
                for(int y=0;y<image.height();++y)
                    std::memcpy(static_cast<unsigned char*>(pixels)+size_t(y)*image.width()*4,
                                image.constScanLine(y),size_t(image.width())*4);
                SIZE extent{image.width(),image.height()};
                POINT origin{0,0};
                BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
                uploaded=UpdateLayeredWindow(hudWindow,screen,&pt,&extent,dc,&origin,0,&blend,ULW_ALPHA)!=FALSE;
                if(!uploaded)error=GetLastError();
                SelectObject(dc,old);
            }else error=GetLastError();
        }else error=GetLastError();
        if(bitmap)DeleteObject(bitmap);
        if(dc)DeleteDC(dc);
        ReleaseDC(nullptr,screen);
        if(!uploaded){
            if(!hudPaintWarned){hudPaintWarned=true;qWarning()<<"host FPS layered popup upload failed:"<<error;}
            return false;
        }
        hudScreenPosition=QPoint(pt.x,pt.y);
        if(!hudPaintReported){
            hudPaintReported=true;
            fprintf(stderr,"HOST_FPS_HUD layered popup uploaded %dx%d\n",image.width(),image.height());
            fflush(stderr);
        }
        return true;
    }
    void positionHud(){
        if(!hudWindow||!hudBitmapReady||hudImage.isNull())return;
        POINT pt{};
        if(!hudPoint(hudImage.size(),&pt)){hideHud();return;}
        const QPoint screenPos(pt.x,pt.y);
        if(screenPos!=hudScreenPosition){
            // Do not elevate the popup above other applications while following
            // the owner. Windows owns the group z-order, including deactivation.
            if(!SetWindowPos(hudWindow,nullptr,pt.x,pt.y,0,0,
                SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER)){hideHud();return;}
            hudScreenPosition=screenPos;
        }
        // An already visible owned popup naturally follows its owner behind
        // unrelated foreground applications. On initial show or restore, wait
        // for this owner to be active rather than raising a background window.
        if(!hudVisible&&ownerForeground()){
            ShowWindow(hudWindow,SW_SHOWNOACTIVATE);
            hudVisible=IsWindowVisible(hudWindow)!=FALSE;
        }
    }
    void refreshHud(){
        if(!ready||failed||!hudWindow||!owner->isVisible()||owner->window()->isMinimized()){
            hideHud();return;
        }
        const auto values=telemetry?telemetry():std::pair<int,bool>{-1,false};
        const auto output=rate.sample();
        if(!values.second||!output){hideHud();return;}
        const QString text=kind==Backend::Spatial?QStringLiteral("%1FPS").arg(values.first>=0?values.first:*output):HostFrameRateBadge::text(values.first,*output);
        const bool repaint=text!=hudText||hudDpr!=renderedDpr||!hudBitmapReady;
        if(repaint){
            QImage image=HostFrameRateBadge::render(text,owner->font(),hudDpr);
            if(image.isNull()||!uploadHud(image)){hudBitmapReady=false;hideHud();return;}
            hudImage=std::move(image);hudText=text;renderedDpr=hudDpr;hudBitmapReady=true;
        }
        // Follow native title bar drags even between paint/resize callbacks.
        positionHud();
    }
    void visibility(bool visible){
        if(!visible){hudTimer.stop();hideHud();}
        if(hwnd)ShowWindow(hwnd,visible?SW_SHOWNOACTIVATE:SW_HIDE);
    }
    // On fallback, draw the latest real image without waiting for another input.
    void exposeOriginal(){
        visibility(false);
        QImage image;
        {std::lock_guard<std::mutex> lock(mutex);nativeShown=false;image=latestReal;}
        if(!image.isNull())fallback(image);else owner->update();
    }
    void suspend(){
        {std::lock_guard<std::mutex> lock(mutex);
         if(!active&&!nativeShown)return;
         active=false;nativeShown=false;++epoch;clearQueuedLocked();}
        ready=false;exposeOriginal();cv.notify_one();
    }
    void postFallback(){
        QMetaObject::invokeMethod(self,[this]{
            QImage image;
            {std::lock_guard<std::mutex> lock(mutex);
             fallbackPosted=false;
             if(!nativeShown)image=latestReal;}
            if(!image.isNull())fallback(image);
        },Qt::QueuedConnection);
    }
    void configure(const QRect& logical,const QSize& physical,bool visible,double dpr,int,bool hud) {
        if(failed||!hwnd)return;
        visible=visible&&physical.width()>=64&&physical.height()>=64;
        const QPoint mapped=owner->mapTo(owner->window(),logical.topLeft());
        QRect rect(qRound(mapped.x()*dpr),qRound(mapped.y()*dpr),physical.width(),physical.height());
        const bool moved=rect!=physicalRect;
        const bool dpiChanged=hudDpr!=dpr;
        hudDpr=dpr;
        if(moved){
            physicalRect=rect;
            SetWindowPos(hwnd,HWND_BOTTOM,rect.x(),rect.y(),rect.width(),rect.height(),SWP_NOACTIVATE);
            if(hudVisible&&!dpiChanged)positionHud();
        }
        if(!hud)hideHud();
        bool changed=false;
        {std::lock_guard<std::mutex> lock(mutex);
         size=physical;
         if(active!=visible){
             active=visible;nativeShown=false;++epoch;clearQueuedLocked();
             changed=true;
         }}
        if(changed){ready=false;exposeOriginal();cv.notify_one();}
        else if(ready&&hud&&(dpiChanged||!hudVisible))refreshHud();
    }
    void enqueue(QImage image,NativeClock::time_point arrival){
        if(image.isNull())return;
        uint64_t hideEpoch=0;
        bool queued=false,post=false;
        {std::lock_guard<std::mutex> lock(mutex);
         if(stopping)return;
         // The retained frame and native job share immutable owned storage.
         // Do not post a GUI callback for every native frame merely to retain it.
         latestReal=image;
         const auto inputExtent=image.size();
         // Keep the newest owned RGB and its coalesced GUI fallback even when
         // a frame-owned GPU submission has priority on the presentation worker.
         const bool rendererOwnsQueue=kind==Backend::Dlss&&(!rendererJobs.empty()||
             (lastRendererIngress!=NativeClock::time_point{}&&
              arrival-lastRendererIngress<std::chrono::milliseconds(250)));
         bool v4OwnsQueue=false;
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
         v4OwnsQueue=kind==Backend::Dlss&&lastV4Ingress!=NativeClock::time_point{}&&
             arrival-lastV4Ingress<std::chrono::milliseconds(150);
#endif
         if(!rendererOwnsQueue&&!v4OwnsQueue){
             if(sourceExtent!=inputExtent){
                 sourceExtent=inputExtent;nativeShown=false;hideEpoch=++epoch;
                 clearQueuedLocked();
             }
             const bool orientationMismatch=(size.width()>size.height()&&inputExtent.width()<inputExtent.height()) ||
                 (size.width()<size.height()&&inputExtent.width()>inputExtent.height());
             if(active&&orientationMismatch){
                 active=false;nativeShown=false;hideEpoch=++epoch;clearQueuedLocked();
             }
             if(active){
                 ++received;if(job)++dropped;
                 // SDK uses the guest extent; native DXGI/DWM scales to the viewport.
                 job=Job{std::move(image),inputExtent,epoch,++sequence,arrival};queued=true;
             }
         }
         if(!nativeShown&&!fallbackPosted){fallbackPosted=true;post=true;}
        }
        if(hideEpoch)postHide(hideEpoch);
        if(post)postFallback();
        if(queued||hideEpoch)cv.notify_one();
    }
    void enqueueRenderer(std::shared_ptr<modavd::frame_inputs::PendingRendererFrame> frame,
                         NativeClock::time_point arrival){
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
        if(!frame||kind!=Backend::Dlss)return;
        const auto extent=modavd::rendererFrameExtent(frame);
        if(!extent.width||!extent.height)return;
        const QSize inputExtent(int(extent.width),int(extent.height));
        uint64_t hideEpoch=0;bool queued=false;
        {std::lock_guard<std::mutex> lock(mutex);
         if(stopping||!active)return;
         // Orientation transitions must keep Qt's original view available.
         if((size.width()>size.height()&&inputExtent.width()<inputExtent.height())||
            (size.width()<size.height()&&inputExtent.width()>inputExtent.height()))return;
         if(sourceExtent!=inputExtent){
             sourceExtent=inputExtent;nativeShown=false;hideEpoch=++epoch;clearQueuedLocked();
         }
         ++received;
         if(rendererJobs.size()<kRendererQueueLimit){
             if(job){++dropped;job.reset();}
             rendererJobs.push_back(Job{QImage{},inputExtent,epoch,++sequence,arrival,std::move(frame)});
             lastRendererIngress=arrival;queued=true;
         }else ++dropped; // lease destruction certifies NeverConsumed, not a GPU fence
        }
        if(hideEpoch)postHide(hideEpoch);
        if(queued||hideEpoch)cv.notify_one();
#else
        (void)frame;(void)arrival;
#endif
    }
    void displayChanged(uint32_t id) {
        uint64_t e=0;
        {std::lock_guard<std::mutex> lock(mutex);
         if(display==id)return;
         display=id;nativeShown=false;e=++epoch;clearQueuedLocked();
        }
        cv.notify_one();postHide(e);
    }
    void postHide(uint64_t e){
        QMetaObject::invokeMethod(self,[this,e]{
            bool hide=false;
            {std::lock_guard<std::mutex> lock(mutex);if(epoch==e&&!nativeShown){ready=false;hide=true;}}
            if(hide)exposeOriginal();
        },Qt::QueuedConnection);
    }
    void reportReady(uint64_t e) {
        uint64_t generation=0;
        {std::lock_guard<std::mutex> lock(mutex);generation=visibilityGeneration;}
        QMetaObject::invokeMethod(self,[this,e,generation]{
            bool show=false;
            {std::lock_guard<std::mutex> lock(mutex);if(!failed&&active&&epoch==e&&visibilityGeneration==generation){ready=true;nativeShown=true;show=true;}}
            if(show){
                visibility(true);rate.reset();hudTimer.start(100);refreshHud();
            }
        },Qt::QueuedConnection);
    }
    void reportFailure(uint64_t e,std::string reason) {
        QMetaObject::invokeMethod(self,[this,e,reason=std::move(reason)]{
            {std::lock_guard<std::mutex> lock(mutex);
             if(epoch!=e)return;
             failed=true;ready=false;active=false;nativeShown=false;++epoch;clearQueuedLocked();
            }
            // Any child window keeps the graphics card's picture on its slower path.
            if(hwnd)SetParent(hwnd,HWND_MESSAGE);
            exposeOriginal();cv.notify_one();
            qWarning()<<label(kind)<<"host display fallback:"<<QString::fromStdString(reason);
        },Qt::QueuedConnection);
    }
    void loop(){
        std::unique_ptr<Presenter> ctx;
        uint64_t currentEpoch=0,lastSequence=0,attempts=0;
        auto last=NativeClock::time_point{},report=NativeClock::now();
        double ageSumMs=0,ageMaxMs=0,prepareSumMs=0,presentSumMs=0;
        bool notifiedReady=false;
        unsigned consecutiveDlssFailures=0;
        auto retryAt=NativeClock::time_point{};
        float expectedPeriod=0.f;
        PresenterStats observed{},interval{};
        modavd::DlssAcceptedCadence dlssCadence;
        auto dlssLastReturned=NativeClock::time_point{};
        uint64_t dlssResets=0,dlssCoalesced=0;
        std::vector<double> dlssAnchors,dlssReturns,dlssAges;
        if(kind==Backend::Dlss){dlssAnchors.reserve(1024);dlssReturns.reserve(1024);dlssAges.reserve(1024);}
        auto clearDlssSamples=[&]{
            dlssResets=dlssCoalesced=0;dlssAnchors.clear();dlssReturns.clear();dlssAges.clear();
        };
        auto appendDlssSample=[](std::vector<double>& values,double value){
            // More than 4096 real anchors in one five-second interval is
            // outside the supported source cadence. Bound diagnostic memory.
            if(values.size()<4096)values.push_back(value);
        };
        auto quantiles=[](std::vector<double>& values){
            if(values.empty())return std::pair<double,double>{0,0};
            std::sort(values.begin(),values.end());
            const auto at=[&](double p){return values[(std::max)(size_t(1),size_t(std::ceil(values.size()*p)))-1];};
            return std::pair<double,double>{at(.95),at(.99)};
        };
        // All provider reads stay on its owning producer worker. The async
        // thread only posts a wake-up, so teardown cannot race a GUI snapshot.
        auto sample=[&]{
            if(!ctx)return;
            const auto actual=ctx->snapshot();
            const auto now=NativeClock::now();
            const double elapsed=std::chrono::duration<double>(now-report).count();
            uint64_t input=0,overwritten=0;
            {std::lock_guard<std::mutex> lock(mutex);
             if(epoch!=currentEpoch||stopping)return;
             rate.countPresented(actual.output-observed.output);
             if(elapsed>=5.0){input=received;overwritten=dropped;received=dropped=0;}}
            const bool freshOutput=actual.output>observed.output;
            observed=actual;
            // Async output may arrive after the last source frame. Wake-up from
            // the first real presentation makes even a static initial scene visible.
            if(!notifiedReady&&freshOutput&&(ctx->asynchronous()?actual.real>0:actual.output>0)){
                notifiedReady=true;reportReady(currentEpoch);
            }
            if(elapsed<5.0)return;
            fprintf(stderr,"HOST_%s source=%.2f present=%.2f ingress=%.2f dropped=%llu queueMeanMs=%.2f queueMaxMs=%.2f prepareMeanMs=%.3f providerMeanMs=%.3f",
                kind==Backend::Fsr?"FSR":kind==Backend::Dlss?"DLSS":kind==Backend::Spatial?"SR":"XESS",(actual.accepted-interval.accepted)/elapsed,
                (actual.output-interval.output)/elapsed,input/elapsed,(unsigned long long)overwritten,
                attempts?ageSumMs/attempts:0,ageMaxMs,attempts?prepareSumMs/attempts:0,
                attempts?presentSumMs/attempts:0);
            if(ctx->asynchronous()){
                fprintf(stderr," providerIngress=%.2f real=%.2f generated=%.2f generationBusy=%llu ringBusy=%llu evictedReal=%llu skippedGenerated=%llu droppedReal=%llu stoppedReal=%llu failedReal=%llu presentBackpressure=%llu",
                    (actual.providerIngress-interval.providerIngress)/elapsed,
                    (actual.real-interval.real)/elapsed,(actual.generated-interval.generated)/elapsed,
                    (unsigned long long)(actual.generationBusy-interval.generationBusy),
                    (unsigned long long)(actual.ringBusy-interval.ringBusy),
                    (unsigned long long)(actual.evictedReal-interval.evictedReal),
                    (unsigned long long)(actual.skippedGenerated-interval.skippedGenerated),
                    (unsigned long long)(actual.droppedReal-interval.droppedReal),
                    (unsigned long long)(actual.stoppedReal-interval.stoppedReal),
                    (unsigned long long)(actual.failedReal-interval.failedReal),
                    (unsigned long long)(actual.presentBackpressure-interval.presentBackpressure));
            }
            if(kind==Backend::Dlss){
                const auto anchor=quantiles(dlssAnchors),returned=quantiles(dlssReturns),age=quantiles(dlssAges);
                fprintf(stderr," outputKind=SDKProxy historyResets=%llu coalescedAnchors=%llu anchorSamples=%zu anchorP95Ms=%.3f anchorP99Ms=%.3f returnP95Ms=%.3f returnP99Ms=%.3f sourceAgeP95Ms=%.3f",
                        (unsigned long long)dlssResets,(unsigned long long)dlssCoalesced,dlssAnchors.size(),
                        anchor.first,anchor.second,returned.first,returned.second,age.first);
                clearDlssSamples();
            }
            fputc('\n',stderr);fflush(stderr);
            interval=actual;report=now;attempts=0;
            ageSumMs=ageMaxMs=prepareSumMs=presentSumMs=0;
        };
        while(true){
            std::optional<Job> next;
            {std::unique_lock<std::mutex> lock(mutex);
             const auto wake=[this,currentEpoch]{
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
                 if(kind==Backend::Dlss&&active&&modavd::captureV4Pending())return true;
#endif
                 return stopping||job.has_value()||!rendererJobs.empty()||epoch!=currentEpoch||providerUpdate;};
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
             if(kind==Backend::Dlss&&active)cv.wait_for(lock,std::chrono::milliseconds(8),wake);
             else
#endif
             if(retryAt!=NativeClock::time_point{}&&kind!=Backend::Dlss){
                 const auto now=NativeClock::now();
                 const auto wait=retryAt>now?std::chrono::duration_cast<std::chrono::milliseconds>(retryAt-now)+std::chrono::milliseconds(1):std::chrono::milliseconds(0);
                 const auto rejectedSeq=job?job->sequence:0;
                 cv.wait_for(lock,std::min(wait,std::chrono::milliseconds(4)),[&]{
                     return stopping||epoch!=currentEpoch||providerUpdate||(job&&job->sequence!=rejectedSeq);
                 });
                 retryAt={};
             }else if(ctx&&ctx->asynchronous())cv.wait_for(lock,std::chrono::milliseconds(100),wake);
             else cv.wait(lock,wake);
             if(stopping)break;
             providerUpdate=false;
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
             if(kind==Backend::Dlss&&active){
                 auto v4=modavd::takeCaptureV4Frame();
                 if(v4){
                     QSize extent(int(v4->packet.width),int(v4->packet.height));
                     if((size.width()>=size.height())==(extent.width()>=extent.height())){
                         if(sourceExtent!=extent){sourceExtent=extent;nativeShown=false;++epoch;clearQueuedLocked();postHide(epoch);}
                         lastV4Ingress=NativeClock::now();
                         ++received;if(job){++dropped;job.reset();}
                         next=Job{QImage{},extent,epoch,++sequence,lastV4Ingress,{},std::move(v4)};
                     }
                 }
             }
#endif
             if(!next&&!job&&rendererJobs.empty()&&epoch!=currentEpoch){currentEpoch=epoch;lock.unlock();ctx.reset();last={};continue;}
             if(!next){
                 if(!rendererJobs.empty()){next=std::move(rendererJobs.front());rendererJobs.pop_front();}
                 else if(job){next=std::move(*job);job.reset();}
             }
             if(next&&next->epoch!=epoch)continue;
            }
            try {
                if(!next){
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
                    bool stale=false;
                    {std::lock_guard<std::mutex> lock(mutex);
                     if(kind==Backend::Dlss&&lastV4Ingress!=NativeClock::time_point{}&&
                        NativeClock::now()-lastV4Ingress>=std::chrono::milliseconds(150)){
                         lastV4Ingress={};nativeShown=false;++visibilityGeneration;stale=true;
                     }}
                    if(stale){notifiedReady=false;postHide(currentEpoch);ctx.reset();last={};lastSequence=0;continue;}
#endif
                    sample();continue;
                }
                if(kind==Backend::Dlss&&NativeClock::now()<retryAt)continue;
                if(!ctx||currentEpoch!=next->epoch){
                    ctx.reset();currentEpoch=next->epoch;last={};lastSequence=0;expectedPeriod=0.f;
                    dlssCadence.clear();dlssLastReturned={};clearDlssSamples();
                    const auto e=currentEpoch;
                    // A provider observer is an independent presentation-thread
                    // notification. It never reenters provider, GUI, or device.
                    ctx=openPresenter(kind,hwnd,next->size,[this,e]{
                        {std::lock_guard<std::mutex> lock(mutex);
                         if(stopping||epoch!=e)return;providerUpdate=true;}
                        cv.notify_one();
                    });
                      // Model open may take seconds. Never present the stale
                      // frame captured before opening or touch a stopped epoch.
                      bool cancelled=false;
                      {
                          std::lock_guard<std::mutex> lock(mutex);
                          if(stopping||epoch!=e)cancelled=true;
                          else if(!next->nativeFrame()&&!rendererJobs.empty())cancelled=true;
                          else if(!next->nativeFrame()&&job&&job->epoch==e){
                              if(job->size!=next->size)cancelled=true;
                              else{next=std::move(*job);job.reset();}
                          }
                          if(!cancelled)received=dropped=0;
                      }
                      if(cancelled){ctx.reset();continue;}
                    report=NativeClock::now();attempts=0;observed={};interval={};
                    ageSumMs=ageMaxMs=prepareSumMs=presentSumMs=0;notifiedReady=false;
                }
                const auto prepareStart=NativeClock::now();
                const auto format=next->image.format();
                // Public screencap SHM remains RGB888; upload directly to GPU staging.
                const QImage image=(format==QImage::Format_RGB888||format==QImage::Format_RGBA8888)
                    ?next->image:next->image.convertToFormat(QImage::Format_RGBA8888);
                if(image.isNull()&&!next->nativeFrame())continue;
                bool reset=last==NativeClock::time_point{};
                float ms=reset?16.667f:std::chrono::duration<float,std::milli>(next->arrival-last).count();
                const bool coalesced=lastSequence&&next->sequence!=lastSequence+1;
                const auto dlssDecision=dlssCadence.evaluate(ms,reset);
                // A routine mailbox overwrite is not a camera cut for DLSS.
                // Its real-anchor timestamps establish the actual cadence.
                if(kind==Backend::Dlss){reset=dlssDecision.reset;ms=dlssDecision.periodMs;}
                else{
                    if(coalesced)reset=true;
                    if(ctx->asynchronous()){
                        // FSR accepts ordinary variable cadence, including valid
                        // short arrival bursts. Reset only on a real sequence gap,
                        // first frame, invalid timing, or prolonged interruption.
                        if(!std::isfinite(ms)||ms<=0.f||ms>100.f){
                            reset=true;ms=16.667f;expectedPeriod=0.f;
                        }
                    }else{
                        // Preserve the existing XeSS synchronous timing behavior.
                        if(ms>100.f||ms<1.f){reset=true;ms=16.667f;expectedPeriod=0.f;}
                        else if(expectedPeriod>0.f&&(ms>expectedPeriod*1.8f||ms<expectedPeriod*.5f))reset=true;
                    }
                }
                const auto presentStart=NativeClock::now();
                const double age=std::chrono::duration<double,std::milli>(presentStart-next->arrival).count();
                bool accepted=false;
#ifdef MODAVD_CAPTURE_V4_PROTOCOL
                if(next->v4Frame){
                    accepted=ctx->submitV4(next->v4Frame);
                    if(!accepted){
                        {std::lock_guard<std::mutex> lock(mutex);
                         if(epoch==next->epoch){nativeShown=false;lastV4Ingress={};++visibilityGeneration;}}
                        notifiedReady=false;postHide(next->epoch);last={};lastSequence=0;continue;
                    }
                }else
#endif
                if(next->rendererFrame){
                    accepted=ctx->submitRenderer(next->rendererFrame);
                    if(!accepted){
                        // 0.59 Qt owns the current authoritative RGB frame.
                        // Reveal it; do not feed an unrelated screenshot to this lease.
                        {std::lock_guard<std::mutex> lock(mutex);
                         if(epoch==next->epoch){nativeShown=false;lastRendererIngress={};++visibilityGeneration;}}
                        notifiedReady=false;postHide(next->epoch);
                        last={};lastSequence=0;
                        continue;
                    }
                }else{
                    accepted=ctx->submit(image,ms,reset);
                    if(!accepted&&kind==Backend::Dlss){
                        if(notifiedReady){
                            {std::lock_guard<std::mutex> lock(mutex);
                             if(epoch==next->epoch){nativeShown=false;++visibilityGeneration;}}
                            postHide(next->epoch);notifiedReady=false;
                        }
                        // Cadence is measured from the last actual SDK anchor.
                        // A single miss need not destroy temporal history.
                        continue;
                    }else if(!accepted){
                        // Retain the latest rejected frame so a static screen
                        // still shows it once a GPU ring/generation slot frees.
                        std::lock_guard<std::mutex> lock(mutex);
                        if(!stopping&&epoch==next->epoch&&!job.has_value()){
                            job=std::move(*next);
                            retryAt=NativeClock::now()+std::chrono::milliseconds(4);
                        }
                        continue;
                    }
                }
                const auto presentEnd=NativeClock::now();
                if(accepted){
                    if(kind==Backend::Dlss){consecutiveDlssFailures=0;
                        if(last!=NativeClock::time_point{})
                            appendDlssSample(dlssAnchors,std::chrono::duration<double,std::milli>(next->arrival-last).count());
                        if(dlssLastReturned!=NativeClock::time_point{})
                            appendDlssSample(dlssReturns,std::chrono::duration<double,std::milli>(presentEnd-dlssLastReturned).count());
                        appendDlssSample(dlssAges,age);
                        if(reset)++dlssResets;
                        if(coalesced)++dlssCoalesced;
                        dlssLastReturned=presentEnd;
                        dlssCadence.accepted(dlssDecision);
                    }else{
                        if(!reset)expectedPeriod=expectedPeriod>0.f?.85f*expectedPeriod+.15f*ms:ms;
                        else if(!expectedPeriod)expectedPeriod=ms;
                    }
                    last=next->arrival;lastSequence=next->sequence;
                }
                ++attempts;
                ageSumMs+=age;ageMaxMs=std::max(ageMaxMs,age);
                prepareSumMs+=std::chrono::duration<double,std::milli>(presentStart-prepareStart).count();
                presentSumMs+=std::chrono::duration<double,std::milli>(presentEnd-presentStart).count();
                sample();
            }catch(const std::exception& e){
                const auto failedEpoch=currentEpoch;
                if(kind==Backend::Dlss&&++consecutiveDlssFailures<=2){
                    // Never resubmit the failed lease. Keeping failed GPU input
                    // pins remains the context destructor's responsibility.
                    {std::lock_guard<std::mutex> lock(mutex);
                     if(epoch==failedEpoch){nativeShown=false;++visibilityGeneration;clearQueuedLocked();}}
                    fprintf(stderr,"HOST_DLSS renderer_rebuild=%u reason=%s\n",consecutiveDlssFailures,e.what());
                    notifiedReady=false;postHide(failedEpoch);ctx.reset();
                    last={};lastSequence=0;expectedPeriod=0.f;
                    retryAt=NativeClock::now()+std::chrono::milliseconds(250*consecutiveDlssFailures);
                    continue;
                }
                {std::lock_guard<std::mutex> lock(mutex);
                 if(epoch==failedEpoch){active=false;nativeShown=false;clearQueuedLocked();}}
                reportFailure(failedEpoch,e.what());
                ctx.reset();last={};lastSequence=0;expectedPeriod=0.f;
            }
        }
        ctx.reset();
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
        if(kind==Backend::Dlss)modavd::DlssHostPresenter::closeRuntime();
#endif
    }

};
HostNativeFrameWindow::HostNativeFrameWindow(QWidget* owner,Fallback cb,Telemetry telemetry)
    :m(std::make_unique<Impl>(this,owner,std::move(cb),std::move(telemetry))) {
    owner->installEventFilter(this);
    if(owner->window()!=owner)owner->window()->installEventFilter(this);
}
HostNativeFrameWindow::~HostNativeFrameWindow(){
    if(m){
        // Remove filters before destroying native children so a synchronous
        // native-window message cannot re-enter a half-destroyed Impl.
        m->owner->removeEventFilter(this);
        if(m->owner->window()!=m->owner)m->owner->window()->removeEventFilter(this);
        m.reset();
    }
}
bool HostNativeFrameWindow::eventFilter(QObject*,QEvent* event){
    if(!m)return false;
    switch(event->type()){
    case QEvent::Hide:m->suspend();break;
    case QEvent::WindowStateChange:
        if(m->owner->window()->isMinimized())m->suspend();
        else m->owner->update();
        break;
    case QEvent::Show:
    case QEvent::Resize:
    case QEvent::ScreenChangeInternal:m->owner->update();break;
    case QEvent::Move:if(m->hudVisible)m->positionHud();break;
    case QEvent::WindowActivate:m->refreshHud();break;
    default:break;
    }
    return false;
}
bool HostNativeFrameWindow::requested(){return backend()!=Backend::None;}
void HostNativeFrameWindow::setViewport(const QRect& r,const QSize& size,bool visible,double dpr,int guest,bool hud){m->configure(r,size,visible,dpr,guest,hud);}
void HostNativeFrameWindow::enqueueOwnedFrame(const QImage& frame){m->enqueue(frame,NativeClock::now());}
void HostNativeFrameWindow::enqueueBorrowedFrame(const QImage& frame){const auto arrival=NativeClock::now();m->enqueue(frame.copy(),arrival);}
void HostNativeFrameWindow::enqueueExplicitRendererFrame(std::shared_ptr<modavd::frame_inputs::PendingRendererFrame> frame){m->enqueueRenderer(std::move(frame),NativeClock::now());}
bool HostNativeFrameWindow::failed() const noexcept {return !m||m->failed;}
bool HostNativeFrameWindow::canReceiveExplicitRendererFrame() const noexcept {
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
    if(!m||m->kind!=Backend::Dlss||!modavd::rendererMetadataConsumerBuilt())return false;
    std::lock_guard<std::mutex> lock(m->mutex);
    return m->active&&!m->failed&&!m->stopping;
#else
    return false;
#endif
}
void HostNativeFrameWindow::notifyDisplay(uint32_t id){m->displayChanged(id);}
bool HostNativeFrameWindow::presenting() const noexcept {
    if(!m)return false;
    std::lock_guard<std::mutex> lock(m->mutex);
    return m->ready&&!m->failed&&m->nativeShown;
}
}
#else
namespace android::skin {
struct HostNativeFrameWindow::Impl{};
HostNativeFrameWindow::HostNativeFrameWindow(QWidget*,Fallback,Telemetry){}
HostNativeFrameWindow::~HostNativeFrameWindow()=default;
bool HostNativeFrameWindow::requested(){return false;}
void HostNativeFrameWindow::setViewport(const QRect&,const QSize&,bool,double,int,bool){}
bool HostNativeFrameWindow::eventFilter(QObject*,QEvent*){return false;}
void HostNativeFrameWindow::enqueueOwnedFrame(const QImage&){}
void HostNativeFrameWindow::enqueueBorrowedFrame(const QImage&){}
void HostNativeFrameWindow::enqueueExplicitRendererFrame(std::shared_ptr<modavd::frame_inputs::PendingRendererFrame>){}
bool HostNativeFrameWindow::failed() const noexcept{return true;}
bool HostNativeFrameWindow::canReceiveExplicitRendererFrame() const noexcept{return false;}
void HostNativeFrameWindow::notifyDisplay(uint32_t){}
bool HostNativeFrameWindow::presenting() const noexcept{return false;}
}
#endif

#ifdef _WIN32
extern "C" int modavdHostFgCapabilitiesJson(){
    modavd::HostFgCapabilities dlss,dlssSr,xess;
#ifdef MODAVD_HOST_FRAMEGEN_DLSS
    dlss=modavd::queryDlssCapabilities();
    dlssSr=modavd::queryDlssSrCapabilities();
#endif
#ifdef MODAVD_HOST_FRAMEGEN_XESS
    xess=modavd::queryXessCapabilities();
#endif
    auto backendJson=[](const modavd::HostFgCapabilities& caps){
        return QJsonObject{{"available",caps.available},{"max_multiplier",int(caps.maxMultiplier)},
                           {"adapter_luid",QString::fromStdString(caps.adapterLuid)},
                           {"adapter_name",QString::fromUtf8(caps.adapterName.data(),int(caps.adapterName.size()))}};
    };
    auto dlssJson=backendJson(dlss);
    dlssJson.insert("dynamic_supported",dlss.dynamicSupported);
    const auto json=QJsonDocument(QJsonObject{{"schema",1},{"dlss",dlssJson},{"dlss_sr",backendJson(dlssSr)},{"xess",backendJson(xess)}})
                    .toJson(QJsonDocument::Compact);
    std::fwrite(json.constData(),1,size_t(json.size()),stdout);
    std::fputc('\n',stdout);
    std::fflush(stdout);
    return 0;
}
#endif

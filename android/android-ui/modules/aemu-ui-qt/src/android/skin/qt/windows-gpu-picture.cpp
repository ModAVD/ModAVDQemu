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
#include "android/skin/qt/windows-gpu-picture.h"

#include <windows.h>

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <QCoreApplication>
#include <QDate>
#include <QPointer>
#include <QSettings>
#include <QStringList>
#include <QTimer>
#include <QTransform>

#include <atomic>
#include <cstring>
#include <thread>
#include <utility>

#include "android/skin/qt/fishtank-presentation.h"
#include "android/skin/qt/frame-scaler.h"
#include "android/skin/qt/windows-gpu-picture-shaders.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kUploads = 3;
// While Windows does not take the next picture yet: how soon to ask again, and
// how soon once it has not for a while, for example with the monitor off.
constexpr int kRetryMs = 3;
constexpr int kSlowRetryMs = 100;
constexpr int kFastRetries = 100;
constexpr int kFirstPictureMs = 100;
// A driver that takes the window down with it does so early.
constexpr int kTrialMs = 5000;
constexpr int kMaxEnded = 2;
constexpr char kTrials[] = "modavd/window_gpu_trials";
// How often to ask whether the card and the desktop are still there.
constexpr int kWatchMs = 2000;

// The release tool allows only certain system libraries in the import table, and
// a missing one is no reason not to start.
template <typename Fn>
Fn systemFunction(const wchar_t* dll, const char* name) {
    const HMODULE module =
            LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return module ? reinterpret_cast<Fn>(GetProcAddress(module, name))
                  : nullptr;
}

QString hex(HRESULT hr) {
    return QStringLiteral("0x%1").arg(static_cast<quint32>(hr), 8, 16,
                                      QLatin1Char('0'));
}

// The card that drives |monitor|. Its pictures reach the screen without a copy
// to another card, whichever card the emulator itself uses.
ComPtr<IDXGIAdapter1> adapterOf(IDXGIFactory1* factory, HMONITOR monitor) {
    ComPtr<IDXGIAdapter1> adapter, first;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        if (!first) first = adapter;
        ComPtr<IDXGIOutput> output;
        for (UINT k = 0; adapter->EnumOutputs(k, &output) == S_OK; ++k) {
            DXGI_OUTPUT_DESC desc;
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) {
                return adapter;
            }
            output.Reset();
        }
        adapter.Reset();
    }
    return first;
}

// A driver can take the whole program down. So that it does not do that at every
// start, each window leaves a mark before it loads the driver, and takes it back
// once the picture has been on the screen for a while, or when it closes.
class Trial {
public:
    // False when the last windows with this driver ended early. It is tried again
    // the next day, or with another driver.
    static bool begin(const QString& driver) {
        QSettings settings;
        settings.beginGroup(QLatin1String(kTrials));
        int ended = 0;
        for (const QString& mark : settings.childKeys()) {
            if (running(mark)) continue;  // another window that is starting now
            const QStringList left = settings.value(mark).toStringList();
            if (left == valueFor(driver)) {
                ++ended;
            } else if (left.value(1) != valueFor(driver)[1]) {
                settings.remove(mark);  // from another day
            }
        }
        if (ended >= kMaxEnded) return false;
        settings.endGroup();
        set(driver);
        return true;
    }

    static void set(const QString& driver) {
        QSettings settings;
        settings.beginGroup(QLatin1String(kTrials));
        settings.setValue(own(), valueFor(driver));
        settings.sync();
    }

    // This driver works, which also speaks for it in the windows that ended.
    static void passed(const QString& driver) {
        QSettings settings;
        settings.beginGroup(QLatin1String(kTrials));
        for (const QString& mark : settings.childKeys()) {
            if (mark == own() ||
                (settings.value(mark).toStringList().value(0) == driver && !running(mark))) {
                settings.remove(mark);
            }
        }
    }

private:
    static QStringList valueFor(const QString& driver) {
        return {driver, QDate::currentDate().toString(Qt::ISODate)};
    }

    // A process number comes again, together with the time of the start it does not.
    static QString markOf(HANDLE process, DWORD id) {
        FILETIME created{}, exited, kernel, user;
        GetProcessTimes(process, &created, &exited, &kernel, &user);
        return QStringLiteral("%1-%2").arg(id).arg(
                (static_cast<quint64>(created.dwHighDateTime) << 32) |
                created.dwLowDateTime);
    }

    static QString own() { return markOf(GetCurrentProcess(), GetCurrentProcessId()); }

    static bool running(const QString& mark) {
        const DWORD id = mark.section(QLatin1Char('-'), 0, 0).toUInt();
        const HANDLE process = OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, id);
        if (!process) return false;
        const bool same = WaitForSingleObject(process, 0) == WAIT_TIMEOUT &&
                          markOf(process, id) == mark;
        CloseHandle(process);
        return same;
    }
};
struct Device {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDCompositionDevice> composition;
    QString text;  // the card, or what went wrong
    QString card;
    bool ok = false;
};

Device makeDevice(HMONITOR monitor, std::atomic<bool>* marked) {
    Device made;
    const auto failed = [&made](const char* step, HRESULT hr) {
        made.text = QStringLiteral("%1: %2").arg(QLatin1String(step), hex(hr));
        return made;
    };
    static const auto createFactory =
            systemFunction<decltype(&CreateDXGIFactory1)>(L"dxgi.dll",
                                                          "CreateDXGIFactory1");
    if (!createFactory) return failed("dxgi.dll", E_NOTIMPL);
    HRESULT hr = createFactory(IID_PPV_ARGS(&made.factory));
    if (FAILED(hr)) return failed("CreateDXGIFactory1", hr);
    const auto adapter = adapterOf(made.factory.Get(), monitor);
    DXGI_ADAPTER_DESC1 desc{};
    if (!adapter || FAILED(hr = adapter->GetDesc1(&desc))) {
        return failed("no display adapter", hr);
    }
    LARGE_INTEGER version{};
    adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version);
    const QString driver =
            QStringLiteral("%1.%2.%3.%4")
                    .arg(HIWORD(version.HighPart)).arg(LOWORD(version.HighPart))
                    .arg(HIWORD(version.LowPart)).arg(LOWORD(version.LowPart));
    const QString card =
            QStringLiteral("%1 (%2:%3, driver %4)")
                    .arg(QString::fromWCharArray(desc.Description))
                    .arg(desc.VendorId, 4, 16, QLatin1Char('0'))
                    .arg(desc.DeviceId, 4, 16, QLatin1Char('0'))
                    .arg(driver);
    made.card = card;
    if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
        made.text = QStringLiteral("no graphics card, only ") + card;
        return made;
    }
    if (qgetenv("MODAVD_WINDOW_GPU") != "1") {
        if (!Trial::begin(card)) {
            made.text = QStringLiteral("until tomorrow, since the last windows ended early with ") + card;
            return made;
        }
        *marked = true;
    }
    static const auto createDevice =
            systemFunction<decltype(&D3D11CreateDevice)>(L"d3d11.dll",
                                                         "D3D11CreateDevice");
    static const auto createComposition =
            systemFunction<decltype(&DCompositionCreateDevice)>(
                    L"dcomp.dll", "DCompositionCreateDevice");
    if (!createDevice || !createComposition) {
        return failed("d3d11.dll or dcomp.dll", E_NOTIMPL);
    }
    const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    hr = createDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                      D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
                      D3D11_SDK_VERSION, &made.device, nullptr, &made.context);
    if (FAILED(hr)) return failed("D3D11CreateDevice", hr);
    ComPtr<IDXGIDevice1> dxgi;
    if (FAILED(hr = made.device.As(&dxgi))) return failed("IDXGIDevice1", hr);
    // One small copy per picture should not queue behind a game that keeps the
    // card busy. Nothing is lost if Windows does not allow it.
    dxgi->SetGPUThreadPriority(5);
    hr = createComposition(dxgi.Get(), IID_PPV_ARGS(&made.composition));
    if (FAILED(hr)) return failed("DCompositionCreateDevice", hr);
    made.text = card;
    made.ok = true;
    return made;
}

}  // namespace

struct WindowsGpuPicture::Impl {
    Device gpu;
    bool ready = false;
    bool failed = false;
    std::thread maker;
    QObject context;  // its queued calls end with this object
    QTimer retry;
    QTimer watch;
    QTimer trial;
    std::atomic<bool> marked{false};  // also set by |maker|
    bool tried = false;               // place() has been called
    int retries = 0;
    bool paused = false;
    std::function<void()> changed;

    // The pictures on their way to the card, and the newest of them.
    ComPtr<ID3D11Texture2D> uploads[kUploads];
    QSize size;
    int newest = -1;
    bool dirty = false;

    // The swap chain has the size that the picture has in the window, before it is
    // turned, and is made for pictures of the size |chainFrame|. When the sizes
    // differ, the picture goes through |scaled|, which holds it halved |halvings|
    // times as well.
    ComPtr<IDXGISwapChain2> chain;
    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID3D11RenderTargetView> canvas;
    QSize chainSize, chainFrame;
    ComPtr<ID3D11Texture2D> scaled;
    ComPtr<ID3D11ShaderResourceView> scaledView;
    ComPtr<ID3D11SamplerState> smooth;
    UINT halvings = 0;
    D3D11_BOX used{};
    ComPtr<ID3D11VertexShader> cover;
    ComPtr<ID3D11PixelShader> scale;
    HANDLE wait = nullptr;
    bool turnTaken = false;  // |wait| was signalled and not used yet

    HWND window = nullptr;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> root, picture, badge;
    QRect pixels, clip;
    int turns = 0;
    qint64 badgeKey = 0;
    QPoint badgeAt;

    ~Impl() {
        if (maker.joinable()) maker.join();
        // The card may still work on these.
        if (target) target->SetRoot(nullptr);
        if (gpu.composition) gpu.composition->Commit();
        if (wait) CloseHandle(wait);
        if (marked) Trial::passed(gpu.card);
    }

    bool check(HRESULT hr, const char* step) {
        if (SUCCEEDED(hr)) return true;
        if (!failed) {
            gpu.text = QStringLiteral("%1: %2").arg(QLatin1String(step), hex(hr));
            if (gpu.device && (hr == DXGI_ERROR_DEVICE_REMOVED ||
                               hr == DXGI_ERROR_DEVICE_RESET)) {
                gpu.text += QStringLiteral(" (%1)").arg(
                        hex(gpu.device->GetDeviceRemovedReason()));
            }
        }
        // Nobody may be calling just now, with a still screen for example.
        if (!failed) QMetaObject::invokeMethod(&context, changed, Qt::QueuedConnection);
        failed = true;
        ready = false;
        retry.stop();
        watch.stop();
        return false;
    }

    // Three textures in the computer's memory that the card can copy from. The
    // pictures are written straight into them, and can be read again.
    bool makeUploads(const QSize& wanted) {
        if (size == wanted && uploads[0]) return true;
        newest = -1;
        dirty = false;
        for (auto& upload : uploads) {
            upload.Reset();
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = wanted.width();
            desc.Height = wanted.height();
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE | D3D11_CPU_ACCESS_READ;
            if (!check(gpu.device->CreateTexture2D(&desc, nullptr, &upload),
                       "CreateTexture2D")) {
                return false;
            }
        }
        size = wanted;
        return true;
    }

    // One that the card has finished with, never the newest picture. Only when it
    // has two copies outstanding does this wait for the older one.
    int mapFree(D3D11_MAPPED_SUBRESOURCE* mapped) {
        const int start = newest + 1;
        for (int i = 0; i < kUploads; ++i) {
            const int at = (start + i) % kUploads;
            if (at == newest) continue;
            const HRESULT hr = gpu.context->Map(uploads[at].Get(), 0, D3D11_MAP_WRITE,
                                                D3D11_MAP_FLAG_DO_NOT_WAIT, mapped);
            if (hr == DXGI_ERROR_WAS_STILL_DRAWING) continue;
            return check(hr, "Map") ? at : -1;
        }
        const int at = start % kUploads;
        return check(gpu.context->Map(uploads[at].Get(), 0, D3D11_MAP_WRITE, 0, mapped),
                     "Map") ? at : -1;
    }

    // The same filters as FrameScaler: halved, each pixel the mean of four, while
    // the picture is at least twice as large as wanted, then bilinear. A last row or
    // column that cannot be halved is left out there and here; without that the card
    // would skip lines in the middle.
    bool makeScaling(const QSize& wanted) {
        halvings = 0;
        while ((size.width() >> (halvings + 1)) >= wanted.width() &&
               (size.height() >> (halvings + 1)) >= wanted.height()) {
            ++halvings;
        }
        auto* device = gpu.device.Get();
        if (!cover &&
            (!check(device->CreateVertexShader(kCoverShader, sizeof(kCoverShader), nullptr,
                                               &cover), "CreateVertexShader") ||
             !check(device->CreatePixelShader(kScaleShader, sizeof(kScaleShader), nullptr,
                                              &scale), "CreatePixelShader"))) {
            return false;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = size.width() >> halvings << halvings;
        desc.Height = size.height() >> halvings << halvings;
        used = {0, 0, 0, desc.Width, desc.Height, 1};
        desc.MipLevels = halvings + 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = halvings ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampler.MaxAnisotropy = 1;
        sampler.MinLOD = sampler.MaxLOD = static_cast<float>(halvings);
        scaledView.Reset();
        return check(device->CreateTexture2D(&desc, nullptr, &scaled), "CreateTexture2D") &&
               check(device->CreateShaderResourceView(scaled.Get(), nullptr, &scaledView),
                     "CreateShaderResourceView") &&
               check(device->CreateSamplerState(&sampler, &smooth), "CreateSamplerState") &&
               check(device->CreateRenderTargetView(back.Get(), nullptr, &canvas),
                     "CreateRenderTargetView");
    }

    bool makeChain(const QSize& wanted) {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = wanted.width();
        desc.Height = wanted.height();
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        ComPtr<IDXGISwapChain1> made;
        ComPtr<IDXGISwapChain2> next;
        if (!check(gpu.factory->CreateSwapChainForComposition(gpu.device.Get(), &desc,
                                                              nullptr, &made),
                   "CreateSwapChainForComposition") ||
            !check(made.As(&next), "IDXGISwapChain2") ||
            !check(next->SetMaximumFrameLatency(1), "SetMaximumFrameLatency")) {
            return false;
        }
        if (wait) CloseHandle(wait);
        wait = next->GetFrameLatencyWaitableObject();
        turnTaken = false;
        canvas.Reset();
        back.Reset();
        scaledView.Reset();
        scaled.Reset();
        chain = std::move(next);
        chainSize = wanted;
        chainFrame = size;
        return check(chain->GetBuffer(0, IID_PPV_ARGS(&back)), "GetBuffer") &&
               (wanted == size || makeScaling(wanted));
    }

    void draw() {
        auto* context = gpu.context.Get();
        auto* upload = uploads[newest].Get();
        if (!scaled) {
            context->CopyResource(back.Get(), upload);
            return;
        }
        context->CopySubresourceRegion(scaled.Get(), 0, 0, 0, 0, upload, 0, &used);
        if (halvings) context->GenerateMips(scaledView.Get());
        const D3D11_VIEWPORT all = {0, 0, static_cast<float>(chainSize.width()),
                                    static_cast<float>(chainSize.height()), 0, 1};
        context->RSSetViewports(1, &all);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(cover.Get(), nullptr, 0);
        context->PSSetShader(scale.Get(), nullptr, 0);
        context->PSSetSamplers(0, 1, smooth.GetAddressOf());
        context->PSSetShaderResources(0, 1, scaledView.GetAddressOf());
        // Presenting takes the target away each time.
        context->OMSetRenderTargets(1, canvas.GetAddressOf(), nullptr);
        context->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr;
        context->PSSetShaderResources(0, 1, &none);
    }

    bool makeTarget(HWND wanted) {
        auto* dc = gpu.composition.Get();
        // A window takes one target of this kind at a time.
        target.Reset();
        window = nullptr;
        if (!root) {
            if (!check(dc->CreateVisual(&root), "CreateVisual") ||
                !check(dc->CreateVisual(&picture), "CreateVisual") ||
                !check(dc->CreateVisual(&badge), "CreateVisual")) {
                return false;
            }
            root->SetBorderMode(DCOMPOSITION_BORDER_MODE_HARD);
            root->AddVisual(picture.Get(), FALSE, nullptr);
            root->AddVisual(badge.Get(), TRUE, picture.Get());
        }
        if (!check(dc->CreateTargetForHwnd(wanted, FALSE, &target),
                   "CreateTargetForHwnd")) {
            return false;
        }
        window = wanted;
        return true;
    }

    // Copies the newest picture into the swap chain, if Windows takes one now.
    // False when it does not, or when there is nothing new.
    bool flip() {
        if (failed || !dirty || newest < 0 || !chain || chainFrame != size) return false;
        if (!turnTaken && WaitForSingleObject(wait, 0) != WAIT_OBJECT_0) {
            // Interval by interval, not a loop: the newest picture is sent as soon
            // as there is room, also when no other follows it.
            const bool slow = ++retries > kFastRetries;
            retry.setTimerType(slow ? Qt::CoarseTimer : Qt::PreciseTimer);
            if (!paused) retry.start(slow ? kSlowRetryMs : kRetryMs);
            return false;
        }
        turnTaken = true;
        draw();
        if (!check(chain->Present(0, 0), "Present")) return false;
        turnTaken = false;
        dirty = false;
        retries = 0;
        retry.stop();
        return true;
    }

    // Waits until the card has drawn the first picture of a new swap chain. Shown
    // before that, the chain is black, for as long as a game keeps the card busy.
    void finishFirst() {
        ComPtr<IDXGIDevice2> dxgi;
        const HANDLE drawn = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (drawn && SUCCEEDED(gpu.device.As(&dxgi)) &&
            SUCCEEDED(dxgi->EnqueueSetEvent(drawn))) {
            WaitForSingleObject(drawn, kFirstPictureMs);
        }
        if (drawn) CloseHandle(drawn);
    }

    // The card's driver and the desktop window manager can restart, and then the
    // picture is gone. With a still screen no other call would notice.
    void checkDevice() {
        BOOL valid = TRUE;
        if (check(gpu.composition->CheckDeviceState(&valid), "CheckDeviceState") && !valid) {
            check(DXGI_ERROR_DEVICE_REMOVED, "DirectComposition");
        }
    }
};

WindowsGpuPicture::WindowsGpuPicture(WId window, std::function<void()> changed)
    : mImpl(std::make_unique<Impl>()) {
    auto* impl = mImpl.get();
    impl->changed = std::move(changed);
    impl->retry.setSingleShot(true);
    QObject::connect(&impl->retry, &QTimer::timeout, [impl] { impl->flip(); });
    impl->watch.setInterval(kWatchMs);
    impl->watch.setTimerType(Qt::VeryCoarseTimer);
    QObject::connect(&impl->watch, &QTimer::timeout, [impl] { impl->checkDevice(); });
    impl->trial.setSingleShot(true);
    QObject::connect(&impl->trial, &QTimer::timeout, [impl] {
        if (impl->marked.exchange(false)) Trial::passed(impl->gpu.card);
    });
    const HMONITOR monitor = MonitorFromWindow(reinterpret_cast<HWND>(window),
                                               MONITOR_DEFAULTTONEAREST);
    impl->maker = std::thread([impl, monitor] {
        // ~Impl waits for this thread, and |context| drops the call after that.
        auto made = std::make_shared<Device>(makeDevice(monitor, &impl->marked));
        QMetaObject::invokeMethod(&impl->context, [impl, made] {
            impl->gpu = std::move(*made);
            impl->ready = impl->gpu.ok;
            impl->failed = !impl->gpu.ok;
            // The driver has not taken the window with it so far. Without a mark the
            // next step for it is place().
            if (impl->marked) impl->trial.start(impl->failed ? 0 : kTrialMs);
            impl->changed();
        }, Qt::QueuedConnection);
    });
}

WindowsGpuPicture::~WindowsGpuPicture() = default;

bool WindowsGpuPicture::wanted() {
    // In a remote session the picture is sent over the network, not shown by a card.
    return qgetenv("MODAVD_WINDOW_GPU") != "0" && !GetSystemMetrics(SM_REMOTESESSION);
}

bool WindowsGpuPicture::ready() const { return mImpl->ready; }
bool WindowsGpuPicture::failed() const { return mImpl->failed; }
QString WindowsGpuPicture::description() const { return mImpl->gpu.text; }
QSize WindowsGpuPicture::frameSize() const { return mImpl->size; }

void WindowsGpuPicture::setFrame(const QImage& frame) {
    auto& d = *mImpl;
    if (!d.ready || frame.isNull() || !d.makeUploads(frame.size())) return;
    D3D11_MAPPED_SUBRESOURCE mapped;
    const int at = d.mapFree(&mapped);
    if (at < 0) return;
    auto* out = static_cast<uint8_t*>(mapped.pData);
    const int stride = static_cast<int>(mapped.RowPitch);
    if (frame.format() != QImage::Format_RGB888 ||
        !android::skin::FrameScaler::rgb888ToArgb(
                frame.constBits(), static_cast<int>(frame.bytesPerLine()), out,
                stride, frame.width(), frame.height())) {
        const QImage rgb = frame.convertToFormat(QImage::Format_RGB32);
        for (int y = 0; y < rgb.height(); ++y) {
            std::memcpy(out + static_cast<size_t>(y) * stride, rgb.constScanLine(y),
                        static_cast<size_t>(rgb.width()) * 4);
        }
    }
    d.gpu.context->Unmap(d.uploads[at].Get(), 0);
    d.newest = at;
    d.dirty = true;
    // It may need another place. present() or place() come next.
    d.retry.stop();
}

QImage WindowsGpuPicture::frame() {
    auto& d = *mImpl;
    if (!d.ready || d.newest < 0) return {};
    D3D11_MAPPED_SUBRESOURCE mapped;
    auto* upload = d.uploads[d.newest].Get();
    if (!d.check(d.gpu.context->Map(upload, 0, D3D11_MAP_READ, 0, &mapped), "Map")) {
        return {};
    }
    const QImage copy = QImage(static_cast<const uchar*>(mapped.pData), d.size.width(),
                               d.size.height(), static_cast<qsizetype>(mapped.RowPitch),
                               QImage::Format_RGB32).copy();
    d.gpu.context->Unmap(upload, 0);
    return copy;
}

bool WindowsGpuPicture::placed(int turns) const {
    const auto& d = *mImpl;
    return d.ready && d.window && d.chain && d.chainFrame == d.size && d.turns == turns;
}

void WindowsGpuPicture::place(WId window, const QRect& pixels, int turns,
                              const QRect& clip) {
    auto& d = *mImpl;
    if (!d.ready || d.newest < 0 || pixels.isEmpty()) return;
    const auto hwnd = reinterpret_cast<HWND>(window);
    const bool newTarget = d.window != hwnd;
    const QSize upright = fishtank::turned(pixels.size(), turns);
    // A turn changes the picture as well, so it takes the same way as a new size.
    const bool newChain = !d.chain || d.chainFrame != d.size || d.chainSize != upright ||
                          d.turns != turns;
    if (!newTarget && !newChain && d.pixels == pixels && d.turns == turns &&
        d.clip == clip) {
        return;
    }
    if (!d.tried) {
        d.tried = true;
        if (qgetenv("MODAVD_WINDOW_GPU") != "1") {
            if (!d.marked.exchange(true)) Trial::set(d.gpu.card);
            d.trial.start(kTrialMs);
        }
    }
    if (newTarget && !d.makeTarget(hwnd)) return;
    if (newChain) {
        // The picture is in the new swap chain before the old one leaves the
        // screen, and its place changes in the same step.
        if (!d.makeChain(upright)) return;
        d.dirty = true;
        if (d.flip()) d.finishFirst();
        if (d.failed || !d.check(d.picture->SetContent(d.chain.Get()), "SetContent")) return;
    }
    d.pixels = pixels;
    d.turns = turns;
    d.clip = clip;
    // Pixel for pixel: scaled by Windows, or by the monitor's own hardware, the
    // picture could be softer, and differently so with each card.
    const QTransform to = fishtank::toDisplay(pixels, turns);
    const D2D_MATRIX_3X2_F matrix = {
            static_cast<float>(to.m11()), static_cast<float>(to.m12()),
            static_cast<float>(to.m21()), static_cast<float>(to.m22()),
            static_cast<float>(to.dx()),  static_cast<float>(to.dy())};
    const D2D_RECT_F area = {static_cast<float>(clip.left()), static_cast<float>(clip.top()),
                             static_cast<float>(clip.left() + clip.width()),
                             static_cast<float>(clip.top() + clip.height())};
    d.picture->SetBitmapInterpolationMode(
            DCOMPOSITION_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    if (!d.check(d.picture->SetTransform(matrix), "SetTransform") ||
        !d.check(d.root->SetClip(area), "SetClip") ||
        (newTarget && !d.check(d.target->SetRoot(d.root.Get()), "SetRoot"))) {
        return;
    }
    d.check(d.gpu.composition->Commit(), "Commit");
    if (newChain) {
        // Lets go of the old swap chain now, not with the next picture.
        d.gpu.context->Flush();
        // A new one can stay black until its second picture, which a still screen
        // would not bring.
        d.dirty = true;
    }
    if (!d.paused && !d.watch.isActive()) d.watch.start();
}

void WindowsGpuPicture::setBadge(const QPixmap& badge, const QPoint& at) {
    auto& d = *mImpl;
    if (!d.ready || !d.badge) return;
    const qint64 key = badge.isNull() ? 0 : badge.cacheKey();
    if (key == d.badgeKey && at == d.badgeAt) return;
    if (key != d.badgeKey) {
        ComPtr<IDCompositionSurface> surface;
        if (key) {
            const QImage image =
                    badge.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
            const UINT width = image.width(), height = image.height();
            ComPtr<ID3D11Texture2D> texture;
            POINT offset{};
            if (!d.check(d.gpu.composition->CreateSurface(
                                 width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
                                 DXGI_ALPHA_MODE_PREMULTIPLIED, &surface),
                         "CreateSurface") ||
                !d.check(surface->BeginDraw(nullptr, IID_PPV_ARGS(&texture), &offset),
                         "BeginDraw")) {
                return;
            }
            const D3D11_BOX box = {static_cast<UINT>(offset.x), static_cast<UINT>(offset.y), 0,
                                   offset.x + width, offset.y + height, 1};
            d.gpu.context->UpdateSubresource(texture.Get(), 0, &box, image.constBits(),
                                             static_cast<UINT>(image.bytesPerLine()), 0);
            if (!d.check(surface->EndDraw(), "EndDraw")) return;
        }
        if (!d.check(d.badge->SetContent(surface.Get()), "SetContent")) return;
        d.badgeKey = key;
    }
    d.badgeAt = at;
    d.badge->SetOffsetX(static_cast<float>(at.x()));
    d.badge->SetOffsetY(static_cast<float>(at.y()));
    d.check(d.gpu.composition->Commit(), "Commit");
}

void WindowsGpuPicture::present() {
    auto& d = *mImpl;
    if (d.ready) d.flip();
}

void WindowsGpuPicture::setPaused(bool paused) {
    auto& d = *mImpl;
    if (d.paused == paused) return;
    d.paused = paused;
    if (paused) {
        d.retry.stop();
        d.watch.stop();
    } else if (d.ready && d.window) {
        d.retries = 0;
        d.watch.start();
        d.checkDevice();
        d.flip();
    }
}

void WindowsGpuPicture::hide() {
    auto& d = *mImpl;
    d.retry.stop();
    d.watch.stop();
    if (d.target) {
        d.target->SetRoot(nullptr);
        d.picture->SetContent(nullptr);
        d.gpu.composition->Commit();
    }
    // The next picture starts from the beginning, not from what was shown last.
    d.target.Reset();
    d.window = nullptr;
    d.canvas.Reset();
    d.back.Reset();
    d.scaledView.Reset();
    d.scaled.Reset();
    d.chain.Reset();
    d.chainSize = d.chainFrame = {};
    for (auto& upload : d.uploads) upload.Reset();
    d.size = {};
    d.newest = -1;
    d.dirty = false;
    // Direct3D frees released textures only with the next work for the card.
    if (d.gpu.context) d.gpu.context->Flush();
}

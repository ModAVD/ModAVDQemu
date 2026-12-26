// SPDX-License-Identifier: Apache-2.0
#if defined(_WIN32) && defined(MODAVD_CAPTURE_V4_PROTOCOL)
#include "capture-v4-consumer.h"
#include "android/skin/qt/capture-v4-frame.h"
#include <array>
#include <chrono>
#include <cstring>
#include <new>

namespace android::fishtank {
namespace capture_v4 = ::modavd::capture_v4;
using Microsoft::WRL::ComPtr;

namespace {

// RAII NT handle wrapper: guarantees CloseHandle() immediately on scope exit.
struct UniqueHandle {
    HANDLE h = nullptr;
    UniqueHandle() noexcept = default;
    explicit UniqueHandle(HANDLE handle) noexcept : h(handle) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& other) noexcept : h(other.h) { other.h = nullptr; }
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset();
            h = other.h;
            other.h = nullptr;
        }
        return *this;
    }
    void reset() noexcept {
        if (h) {
            CloseHandle(h);
            h = nullptr;
        }
    }
    explicit operator bool() const noexcept { return h != nullptr; }
};

uint64_t luidToU64(LUID v) noexcept {
    uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(v));
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

bool sameComObject(IUnknown* a, IUnknown* b) noexcept {
    ComPtr<IUnknown> ia, ib;
    return a && b && SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&ia))) &&
           SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&ib))) && ia.Get() == ib.Get();
}

bool onDevice(ID3D12DeviceChild* child, ID3D12Device* device) noexcept {
    ComPtr<ID3D12Device> owner;
    return child && SUCCEEDED(child->GetDevice(IID_PPV_ARGS(&owner))) &&
           sameComObject(owner.Get(), device);
}

bool validateSourceTexture(ID3D12Resource* res,
                           ID3D12Device* device,
                           const capture_v4::Bundle& b,
                           size_t index) noexcept {
    if (!res || !onDevice(res, device)) return false;
    const auto desc = res->GetDesc();
    const DXGI_FORMAT expectedFmt = (index == 0) ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R32_FLOAT;
    constexpr D3D12_RESOURCE_FLAGS kAllowedFlags =
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Format != expectedFmt ||
        desc.Width != b.width || desc.Height != b.height || desc.DepthOrArraySize != 1 ||
        desc.MipLevels != 1 || desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 ||
        desc.Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN ||
        (desc.Flags & ~kAllowedFlags) != 0) {
        return false;
    }
    D3D12_HEAP_PROPERTIES heap{};
    D3D12_HEAP_FLAGS heapFlags{};
    if (FAILED(res->GetHeapProperties(&heap, &heapFlags)) ||
        heap.Type != D3D12_HEAP_TYPE_DEFAULT ||
        !(heapFlags & D3D12_HEAP_FLAG_SHARED) ||
        (heapFlags & D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER)) {
        return false;
    }
    const auto allocInfo = device->GetResourceAllocationInfo(1, 1, &desc);
    if (!allocInfo.Alignment || !allocInfo.SizeInBytes || allocInfo.SizeInBytes == UINT64_MAX ||
        allocInfo.SizeInBytes > b.resources[index].allocationBytes) {
        return false;
    }
    return true;
}

template <typename T>
struct CachedObject {
    capture_v4::Id id{};
    ComPtr<T> obj;
    void reset() noexcept {
        id = {};
        obj.Reset();
    }
};

struct SlotCache {
    CachedObject<ID3D12Resource> color;
    CachedObject<ID3D12Resource> depth;
    CachedObject<ID3D12Fence> ready;
    CachedObject<ID3D12Fence> retired;
    void reset() noexcept {
        color.reset();
        depth.reset();
        ready.reset();
        retired.reset();
    }
};

struct PoolResources {
    ComPtr<ID3D12Resource> color;
    ComPtr<ID3D12Resource> depth;
};

struct PoolEntry {
    std::shared_ptr<::modavd::CaptureV4PoolSlot> slot;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> cmdList;
    uint64_t nextGeneration = 1;
};

}  // namespace

struct CaptureV4Consumer::Impl {
    static constexpr size_t kRingSlots = capture_v4::kMaxPendingBundles;
    static constexpr size_t kPoolCount = 4;

    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> localFence;
    HANDLE localEvent = nullptr;
    uint64_t localFenceValue = 0;
    uint64_t adapterWord = 0;

    std::array<SlotCache, kRingSlots> slotCaches{};
    std::array<PoolEntry, kPoolCount> pool{};

    ~Impl() { reset(); }

    void reset() noexcept {
        if (queue && localFence && localEvent && device &&
            SUCCEEDED(device->GetDeviceRemovedReason())) {
            const uint64_t waitVal = ++localFenceValue;
            if (SUCCEEDED(queue->Signal(localFence.Get(), waitVal)) &&
                localFence->GetCompletedValue() < waitVal &&
                SUCCEEDED(localFence->SetEventOnCompletion(waitVal, localEvent))) {
                WaitForSingleObject(localEvent, 2000);
            }
        }
        for (auto& sc : slotCaches) sc.reset();
        for (auto& p : pool) {
            p.cmdList.Reset();
            p.allocator.Reset();
            p.slot.reset();
        }
        localFence.Reset();
        queue.Reset();
        device.Reset();
        adapterWord = 0;
        if (localEvent) {
            CloseHandle(localEvent);
            localEvent = nullptr;
        }
    }

    bool ensureDevice(ID3D12Device* dev, uint64_t expectedAdapter) noexcept {
        if (!dev || dev->GetDeviceRemovedReason() != S_OK || dev->GetNodeCount() != 1) {
            return false;
        }
        const uint64_t luid = luidToU64(dev->GetAdapterLuid());
        if (luid != expectedAdapter) return false;

        if (device.Get() == dev) return true;

        reset();
        device = dev;
        adapterWord = luid;

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&localFence)))) {
            reset();
            return false;
        }
        localEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!localEvent) {
            reset();
            return false;
        }
        for (size_t i = 0; i < kPoolCount; ++i) {
            if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                      IID_PPV_ARGS(&pool[i].allocator))) ||
                FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                 pool[i].allocator.Get(), nullptr,
                                                 IID_PPV_ARGS(&pool[i].cmdList))) ||
                FAILED(pool[i].cmdList->Close())) {
                reset();
                return false;
            }
        }
        return true;
    }

    PoolEntry* acquirePoolEntry(uint32_t width, uint32_t height) noexcept {
        PoolEntry* chosen = nullptr;
        uint32_t chosenIndex = 0;
        for (size_t i = 0; i < kPoolCount; ++i) {
            if (!pool[i].slot || pool[i].slot.use_count() == 1) {
                chosen = &pool[i];
                chosenIndex = static_cast<uint32_t>(i);
                break;
            }
        }
        if (!chosen) return nullptr;

        if (chosen->slot && chosen->slot->width == width && chosen->slot->height == height &&
            chosen->slot->adapterLuid == adapterWord && chosen->slot->colorHandle &&
            chosen->slot->depthHandle && chosen->slot->ownerKeepAlive) {
            return chosen;
        }

        auto newSlot = std::make_shared<::modavd::CaptureV4PoolSlot>();
        auto keep = std::make_shared<PoolResources>();

        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        hp.CreationNodeMask = 1;
        hp.VisibleNodeMask = 1;

        auto makeSharedTex = [&](DXGI_FORMAT fmt, ComPtr<ID3D12Resource>& outRes, HANDLE& outHandle) -> bool {
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            d.Width = width;
            d.Height = height;
            d.DepthOrArraySize = 1;
            d.MipLevels = 1;
            d.Format = fmt;
            d.SampleDesc.Count = 1;
            d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            d.Flags = D3D12_RESOURCE_FLAG_NONE;
            if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &d,
                                                       D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                       IID_PPV_ARGS(&outRes)))) {
                return false;
            }
            if (FAILED(device->CreateSharedHandle(outRes.Get(), nullptr, GENERIC_ALL, nullptr, &outHandle)) ||
                !outHandle) {
                return false;
            }
            return true;
        };

        if (!makeSharedTex(DXGI_FORMAT_R8G8B8A8_UNORM, keep->color, newSlot->colorHandle) ||
            !makeSharedTex(DXGI_FORMAT_R32_FLOAT, keep->depth, newSlot->depthHandle)) {
            return nullptr;
        }

        newSlot->poolIndex = chosenIndex;
        newSlot->generation = chosen->nextGeneration++;
        newSlot->adapterLuid = adapterWord;
        newSlot->width = width;
        newSlot->height = height;
        newSlot->ownerKeepAlive = std::move(keep);
        chosen->slot = std::move(newSlot);
        return chosen;
    }

    template <typename T>
    bool openOrReuse(CachedObject<T>& cache,
                     const capture_v4::Id& id,
                     UniqueHandle& incoming) noexcept {
        if (cache.obj && cache.id == id && onDevice(cache.obj.Get(), device.Get())) {
            // Cache hit: immediately close duplicate NT handle.
            incoming.reset();
            return true;
        }
        cache.reset();
        ComPtr<T> opened;
        const HRESULT hr = device->OpenSharedHandle(incoming.h, IID_PPV_ARGS(&opened));
        // Zero-leak rule: close incoming NT handle immediately after OpenSharedHandle.
        incoming.reset();
        if (FAILED(hr) || !opened || !onDevice(opened.Get(), device.Get())) {
            return false;
        }
        cache.id = id;
        cache.obj = std::move(opened);
        return true;
    }
};

CaptureV4Consumer::CaptureV4Consumer() : impl_(std::make_unique<Impl>()) {}
CaptureV4Consumer::~CaptureV4Consumer() = default;

void CaptureV4Consumer::reset() noexcept {
    if (impl_) impl_->reset();
}

bool CaptureV4Consumer::consume(const capture_v4::Bundle& b,
                                ID3D12Device* device,
                                capture_v4::Ack& outAck) noexcept {
    // Always wrap all four incoming NT handles immediately in RAII UniqueHandle.
    UniqueHandle hColor(reinterpret_cast<HANDLE>(uintptr_t(b.resources[0].receiverHandle)));
    UniqueHandle hDepth(reinterpret_cast<HANDLE>(uintptr_t(b.resources[1].receiverHandle)));
    UniqueHandle hReady(reinterpret_cast<HANDLE>(uintptr_t(b.ready.receiverHandle)));
    UniqueHandle hRetired(reinterpret_cast<HANDLE>(uintptr_t(b.retired.receiverHandle)));

    outAck = {b.token, b.retired.object, b.retired.value, capture_v4::Disposition::NoneConsumed};

    if (!capture_v4::valid(b)) return true;

    // Validate distinct kernel handle objects before opening/closing.
    using CompareFn = BOOL(WINAPI*)(HANDLE, HANDLE);
    const auto kernelbase = GetModuleHandleW(L"kernelbase.dll");
    const auto cmpHandles =
        kernelbase ? reinterpret_cast<CompareFn>(GetProcAddress(kernelbase, "CompareObjectHandles"))
                   : nullptr;
    if (!cmpHandles) return true;

    const HANDLE raw[4] = {hColor.h, hDepth.h, hReady.h, hRetired.h};
    for (size_t i = 0; i < 4; ++i) {
        DWORD flags = 0;
        if (!raw[i] || !GetHandleInformation(raw[i], &flags) ||
            (flags & HANDLE_FLAG_PROTECT_FROM_CLOSE)) {
            return true;
        }
        for (size_t j = 0; j < i; ++j) {
            if (raw[i] == raw[j] || cmpHandles(raw[i], raw[j])) return true;
        }
    }

    if (!impl_->ensureDevice(device, b.adapter)) return true;

    auto& sc = impl_->slotCaches[b.slotIndex];
    if (!impl_->openOrReuse(sc.color, b.resources[0].object, hColor) ||
        !impl_->openOrReuse(sc.depth, b.resources[1].object, hDepth) ||
        !impl_->openOrReuse(sc.ready, b.ready.object, hReady) ||
        !impl_->openOrReuse(sc.retired, b.retired.object, hRetired)) {
        sc.reset();
        return true;
    }

    if (sameComObject(sc.ready.obj.Get(), sc.retired.obj.Get()) ||
        sameComObject(sc.color.obj.Get(), sc.depth.obj.Get()) ||
        !validateSourceTexture(sc.color.obj.Get(), impl_->device.Get(), b, 0) ||
        !validateSourceTexture(sc.depth.obj.Get(), impl_->device.Get(), b, 1)) {
        sc.reset();
        return true;
    }

    const uint64_t readyCompleted = sc.ready.obj->GetCompletedValue();
    const uint64_t retiredCompleted = sc.retired.obj->GetCompletedValue();
    if (readyCompleted == UINT64_MAX || retiredCompleted == UINT64_MAX ||
        retiredCompleted >= b.retired.value) {
        sc.reset();
        return true;
    }

    PoolEntry* entry = impl_->acquirePoolEntry(b.width, b.height);
    if (!entry || !entry->slot || !entry->slot->ownerKeepAlive) {
        return true;
    }
    auto* dstKeep = static_cast<PoolResources*>(entry->slot->ownerKeepAlive.get());

    if (FAILED(entry->allocator->Reset()) ||
        FAILED(entry->cmdList->Reset(entry->allocator.Get(), nullptr))) {
        return false;
    }

    D3D12_RESOURCE_BARRIER pre[4]{};
    pre[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    pre[0].Transition = {sc.color.obj.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
    pre[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    pre[1].Transition = {sc.depth.obj.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE};
    pre[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    pre[2].Transition = {dstKeep->color.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    pre[3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    pre[3].Transition = {dstKeep->depth.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
    entry->cmdList->ResourceBarrier(4, pre);

    entry->cmdList->CopyResource(dstKeep->color.Get(), sc.color.obj.Get());
    entry->cmdList->CopyResource(dstKeep->depth.Get(), sc.depth.obj.Get());

    D3D12_RESOURCE_BARRIER post[4]{};
    for (size_t i = 0; i < 4; ++i) {
        post[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        post[i].Transition = {pre[i].Transition.pResource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                              pre[i].Transition.StateAfter, D3D12_RESOURCE_STATE_COMMON};
    }
    entry->cmdList->ResourceBarrier(4, post);

    if (FAILED(entry->cmdList->Close())) return false;

    if (FAILED(impl_->queue->Wait(sc.ready.obj.Get(), b.ready.value))) return false;
    ID3D12CommandList* lists[] = {entry->cmdList.Get()};
    impl_->queue->ExecuteCommandLists(1, lists);

    const uint64_t waitVal = ++impl_->localFenceValue;
    // Signal the cross-process retired fence BEFORE localFence so the retired
    // fence is guaranteed completed on the GPU before the Ack is sent.
    if (FAILED(impl_->queue->Signal(sc.retired.obj.Get(), b.retired.value)) ||
        FAILED(impl_->queue->Signal(impl_->localFence.Get(), waitVal))) {
        return false;
    }

    if (impl_->localFence->GetCompletedValue() < waitVal) {
        if (FAILED(impl_->localFence->SetEventOnCompletion(waitVal, impl_->localEvent))) {
            return false;
        }
        const ULONGLONG deadline = GetTickCount64() + 5000;
        while (impl_->localFence->GetCompletedValue() < waitVal) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline ||
                WaitForSingleObject(impl_->localEvent, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) {
                return false;
            }
        }
    }

    if (impl_->localFence->GetCompletedValue() == UINT64_MAX ||
        impl_->device->GetDeviceRemovedReason() != S_OK) {
        return false;
    }

    if (capture_v4::sdkInputVerified(b)) {
        auto frame = std::shared_ptr<::modavd::CaptureV4Frame>(new (std::nothrow) ::modavd::CaptureV4Frame());
        if (frame) {
            frame->packet = b;
            frame->poolSlot = entry->slot;
            frame->admitted = std::chrono::steady_clock::now();
            ::modavd::offerCaptureV4Frame(std::move(frame));
        }
    }

    outAck = {b.token, b.retired.object, b.retired.value, capture_v4::Disposition::AllGpuCopied};
    return true;
}

}  // namespace android::fishtank
#endif

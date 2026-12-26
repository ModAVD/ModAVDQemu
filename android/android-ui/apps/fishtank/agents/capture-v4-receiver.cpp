// SPDX-License-Identifier: Apache-2.0
#if defined(_WIN32) && defined(MODAVD_CAPTURE_V4_PROTOCOL)
#include "capture-v4-receiver.h"
#include "capture-v4-consumer.h"
#include "android/skin/qt/capture-v4-frame.h"
#include <capture-v4-wire.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>

namespace android::fishtank {
namespace capture_v4 = ::modavd::capture_v4;
using Microsoft::WRL::ComPtr;

namespace {

void diagnostic(const char* phase, const char* result, DWORD error = 0) noexcept {
    std::fprintf(stderr, "HOST_CAPTURE_V4 receiver_phase=%s result=%s win32_error=%lu\n",
                 phase, result, static_cast<unsigned long>(error));
    std::fflush(stderr);
}

ComPtr<ID3D12Device> openD3D12Device(uint64_t adapterWord) noexcept {
    static const auto dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static const auto d3d = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto factoryFn = dxgi ? reinterpret_cast<decltype(&CreateDXGIFactory2)>(
                                      GetProcAddress(dxgi, "CreateDXGIFactory2"))
                                : nullptr;
    const auto deviceFn = d3d ? reinterpret_cast<decltype(&D3D12CreateDevice)>(
                                    GetProcAddress(d3d, "D3D12CreateDevice"))
                              : nullptr;
    if (!factoryFn || !deviceFn) return {};
    LUID id{};
    static_assert(sizeof(id) == sizeof(adapterWord));
    std::memcpy(&id, &adapterWord, sizeof(id));
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    if (FAILED(factoryFn(0, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumAdapterByLuid(id, IID_PPV_ARGS(&adapter)))) {
        return {};
    }
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
        FAILED(deviceFn(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) {
        return {};
    }
    return device;
}

}  // namespace

std::shared_ptr<CaptureV4Receiver> CaptureV4Receiver::open() {
    HANDLE h[2]{};
    const char* names[2] = {"MODAVD_PRESENT_PIPE_READ", "MODAVD_PRESENT_PIPE_WRITE"};
    bool anyEnvSet = false;
    for (unsigned i = 0; i < 2; ++i) {
        char text[32]{};
        const DWORD len = GetEnvironmentVariableA(names[i], text, sizeof(text));
        SetEnvironmentVariableA(names[i], nullptr);
        if (!len) continue;
        anyEnvSet = true;
        if (len >= sizeof(text)) {
            diagnostic(i ? "open_write" : "open_read", "invalid_length");
            continue;
        }
        uintptr_t word = 0;
        const auto parsed = std::from_chars(text, text + len, word);
        if (parsed.ec != std::errc() || parsed.ptr != text + len ||
            !capture_v4::validHandle(word)) {
            diagnostic(i ? "open_write" : "open_read", "invalid_handle_number");
            continue;
        }
        HANDLE candidate = reinterpret_cast<HANDLE>(word);
        DWORD flags = 0;
        if (GetFileType(candidate) != FILE_TYPE_PIPE) {
            diagnostic(i ? "open_write" : "open_read", "not_pipe", GetLastError());
        } else if (!GetHandleInformation(candidate, &flags)) {
            diagnostic(i ? "open_write" : "open_read", "get_info_failed", GetLastError());
        } else if (!(flags & HANDLE_FLAG_INHERIT)) {
            diagnostic(i ? "open_write" : "open_read", "not_inherited");
        } else {
            h[i] = candidate;
        }
    }

    if (!anyEnvSet) {
        return {};
    }

    if (!h[0] || !h[1] || h[0] == h[1] ||
        !SetHandleInformation(h[0], HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(h[1], HANDLE_FLAG_INHERIT, 0)) {
        diagnostic("open", "rejected_pair", GetLastError());
        if (h[0]) CloseHandle(h[0]);
        if (h[1] && h[1] != h[0]) CloseHandle(h[1]);
        return {};
    }

    diagnostic("open", "pipe_pair_valid");
    return std::shared_ptr<CaptureV4Receiver>(new CaptureV4Receiver(h[0], h[1]));
}

CaptureV4Receiver::CaptureV4Receiver(HANDLE readPipe, HANDLE writePipe) noexcept
    : read_(readPipe), write_(writePipe) {}

CaptureV4Receiver::~CaptureV4Receiver() {
    stop();
    if (read_) { CloseHandle(read_); read_ = nullptr; }
    if (write_) { CloseHandle(write_); write_ = nullptr; }
}

bool CaptureV4Receiver::start(std::shared_ptr<EngineExitWatcher> engine) {
    if (!engine || worker_.joinable() || stopping_.load(std::memory_order_acquire)) return false;
    auto self = shared_from_this();
    try {
        worker_ = std::thread([self, engine = std::move(engine)] { self->run(*engine); });
        return true;
    } catch (...) {
        return false;
    }
}

void CaptureV4Receiver::stop() noexcept {
    std::lock_guard<std::mutex> lock(stopMutex_);
    stopping_.store(true, std::memory_order_release);
    if (!worker_.joinable()) return;
    if (worker_.get_id() == std::this_thread::get_id()) {
        worker_.detach();
        return;
    }
    const auto deadline = GetTickCount64() + 3000;
    while (!exited_.load(std::memory_order_acquire) && GetTickCount64() < deadline) {
        CancelSynchronousIo(worker_.native_handle());
        Sleep(1);
    }
    if (exited_.load(std::memory_order_acquire)) worker_.join();
    else worker_.detach();
}

bool CaptureV4Receiver::readBytes(uint8_t* dst,
                                  size_t size,
                                  ULONGLONG deadline,
                                  const char* phase) noexcept {
    size_t at = 0;
    while (at < size && !stopping_.load(std::memory_order_acquire) && GetTickCount64() < deadline) {
        DWORD available = 0;
        if (!PeekNamedPipe(read_, nullptr, 0, nullptr, &available, nullptr)) {
            if (phase) diagnostic(phase, "peek_failed", GetLastError());
            return false;
        }
        if (!available) {
            Sleep(1);
            continue;
        }
        DWORD n = 0;
        if (!ReadFile(read_, dst + at, static_cast<DWORD>((std::min)(size_t(available), size - at)),
                      &n, nullptr)) {
            if (phase) diagnostic(phase, "read_failed", GetLastError());
            return false;
        }
        if (!n) {
            if (phase) diagnostic(phase, "empty_read");
            return false;
        }
        at += n;
    }
    if (at != size && phase) {
        diagnostic(phase, stopping_.load(std::memory_order_acquire) ? "stopped" : "deadline");
    }
    return at == size;
}

bool CaptureV4Receiver::writeBytes(const uint8_t* src, size_t size, const char* phase) noexcept {
    size_t at = 0;
    while (at < size && !stopping_.load(std::memory_order_acquire)) {
        DWORD n = 0;
        if (!WriteFile(write_, src + at, static_cast<DWORD>(size - at), &n, nullptr)) {
            if (phase) diagnostic(phase, "write_failed", GetLastError());
            return false;
        }
        if (!n) {
            if (phase) diagnostic(phase, "empty_write");
            return false;
        }
        at += n;
    }
    return at == size;
}

void CaptureV4Receiver::run(EngineExitWatcher& engine) noexcept {
    struct ExitGuard {
        CaptureV4Receiver* self;
        ~ExitGuard() {
            if (self->read_) { CloseHandle(self->read_); self->read_ = nullptr; }
            if (self->write_) { CloseHandle(self->write_); self->write_ = nullptr; }
            self->exited_.store(true, std::memory_order_release);
        }
    } done{this};

    try {
        if (!engine.pinnedEnginePid()) {
            diagnostic("worker", "engine_not_pinned");
            return;
        }
        diagnostic("worker", "started");

        std::array<uint8_t, capture_v4::kHelloBytes> helloBytes{};
        capture_v4::Hello hello{};
        diagnostic("hello", "waiting_120s");
        if (!readBytes(helloBytes.data(), helloBytes.size(), GetTickCount64() + 120000, "hello")) return;
        if (!capture_v4::decode(helloBytes.data(), helloBytes.size(), hello) ||
            hello.kind != capture_v4::Kind::Engine) {
            diagnostic("hello", "invalid_wire");
            return;
        }

        const auto pinned = engine.pinnedEnginePid();
        capture_v4::ReceiverHandshake machine(hello, pinned, GetCurrentProcessId(), true);
        capture_v4::Request request{};
        if (!machine.request(request)) {
            diagnostic("hello", "identity_rejected");
            return;
        }
        diagnostic("hello", "validated");

        const auto reqWire = capture_v4::encode(request);
        if (!writeBytes(reqWire.data(), reqWire.size(), "request")) return;
        diagnostic("request", "sent");

        std::array<uint8_t, capture_v4::kControlBytes> ctrlBytes{};
        capture_v4::Control challenge{}, proof{}, ready{}, readyAck{};
        if (!readBytes(ctrlBytes.data(), ctrlBytes.size(), GetTickCount64() + 10000, "challenge")) return;
        if (!capture_v4::decode(ctrlBytes.data(), ctrlBytes.size(), challenge) ||
            !machine.acceptChallenge(challenge)) {
            diagnostic("challenge", "rejected");
            return;
        }
        diagnostic("challenge", "validated");

        const uint64_t peerHandle = engine.duplicateReceiverProcess(hello.enginePid);
        if (!machine.proof(peerHandle, proof)) {
            diagnostic("proof", "rejected", GetLastError());
            return;
        }
        const auto proofWire = capture_v4::encode(proof);
        if (!writeBytes(proofWire.data(), proofWire.size(), "proof")) return;
        diagnostic("proof", "sent");

        if (!readBytes(ctrlBytes.data(), ctrlBytes.size(), GetTickCount64() + 10000, "ready")) return;
        if (!capture_v4::decode(ctrlBytes.data(), ctrlBytes.size(), ready) ||
            !machine.acceptReady(ready, readyAck)) {
            diagnostic("ready", "rejected");
            return;
        }
        const auto readyAckWire = capture_v4::encode(readyAck);
        if (!machine.ackWritten(writeBytes(readyAckWire.data(), readyAckWire.size(), "ready_ack"))) {
            diagnostic("ready_ack", "rejected");
            return;
        }

        ::modavd::beginCaptureV4Session(hello.session);
        struct SessionGuard {
            uint64_t s;
            ~SessionGuard() { ::modavd::endCaptureV4Session(s); }
        } sessionGuard{hello.session};

        capture_v4::Ledger ledger(machine);
        std::fprintf(stderr, "HOST_CAPTURE_V4 receiver_ready=1 session=%llu\n",
                     static_cast<unsigned long long>(hello.session));
        std::fflush(stderr);

        CaptureV4Consumer consumer;
        ComPtr<ID3D12Device> device;
        uint64_t adapter = 0;
        bool firstBundle = true;

        while (!stopping_.load(std::memory_order_acquire)) {
            std::array<uint8_t, capture_v4::kBundleBytes> wire{};
            capture_v4::Bundle bundle{};
            DWORD available = 0;
            while (!stopping_.load(std::memory_order_acquire)) {
                if (!PeekNamedPipe(read_, nullptr, 0, nullptr, &available, nullptr)) {
                    if (!stopping_.load(std::memory_order_acquire)) {
                        std::fprintf(stderr, "HOST_CAPTURE_V4 receiver_read_ended=pipe_failure\n");
                        std::fflush(stderr);
                    }
                    return;
                }
                if (available > 0) break;
                Sleep(1);
            }
            if (stopping_.load(std::memory_order_acquire)) return;
            const ULONGLONG bundleDeadline = GetTickCount64() + 10000;
            if (!readBytes(wire.data(), wire.size(), bundleDeadline)) {
                if (!stopping_.load(std::memory_order_acquire)) {
                    std::fprintf(stderr, "HOST_CAPTURE_V4 receiver_read_ended=%s\n",
                                 GetTickCount64() >= bundleDeadline ? "bundle_timeout" : "pipe_failure");
                    std::fflush(stderr);
                }
                return;
            }
            if (!capture_v4::decode(wire.data(), wire.size(), bundle) || !ledger.offer(bundle)) {
                // Close any incoming handles before aborting session.
                for (const auto& r : bundle.resources) {
                    if (r.receiverHandle) CloseHandle(reinterpret_cast<HANDLE>(uintptr_t(r.receiverHandle)));
                }
                if (bundle.ready.receiverHandle) {
                    CloseHandle(reinterpret_cast<HANDLE>(uintptr_t(bundle.ready.receiverHandle)));
                }
                if (bundle.retired.receiverHandle) {
                    CloseHandle(reinterpret_cast<HANDLE>(uintptr_t(bundle.retired.receiverHandle)));
                }
                diagnostic("bundle", "decode_or_ledger_rejected");
                return;
            }
            firstBundle = false;

            if (!device || adapter != bundle.adapter || FAILED(device->GetDeviceRemovedReason())) {
                consumer.reset();
                device = openD3D12Device(bundle.adapter);
                adapter = bundle.adapter;
            }

            capture_v4::Ack ack{};
            if (!consumer.consume(bundle, device.Get(), ack)) {
                diagnostic("consume", "indeterminate_gpu_failure");
                return;
            }

            if (!ledger.confirm(ack)) {
                diagnostic("ack", "ledger_confirm_failed");
                return;
            }
            const auto encodedAck = capture_v4::encode(ack);
            if (!writeBytes(encodedAck.data(), encodedAck.size(), "ack")) return;

            if (bundle.token.capture <= 3 || bundle.token.capture % 120 == 0) {
                std::fprintf(stderr,
                             "HOST_CAPTURE_V4 capture=%llu post=%llu slot=%u disposition=%u "
                             "extent=%ux%u depth_src=%ux%u draws=%u conv=%u\n",
                             static_cast<unsigned long long>(ack.token.capture),
                             static_cast<unsigned long long>(bundle.provenance.postSerial),
                             bundle.slotIndex,
                             static_cast<unsigned>(ack.disposition),
                             bundle.width, bundle.height,
                             bundle.sourceDepthWidth, bundle.sourceDepthHeight,
                             bundle.depthWriteDraws,
                             static_cast<unsigned>(bundle.conventions.depth));
                std::fflush(stderr);
            }
        }
    } catch (...) {
        diagnostic("worker", "exception");
    }
}

}  // namespace android::fishtank
#endif

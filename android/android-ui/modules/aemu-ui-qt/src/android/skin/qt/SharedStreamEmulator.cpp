// Copyright 2025 The Android Open Source Project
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
#include "android/skin/qt/SharedStreamEmulator.h"
#include "android/skin/qt/guest-present-fps-wire.h"

#include <algorithm>
#include <chrono>
#include <limits>

#include "aemu/base/logging/Log.h"
#include "android/emulation/control/utils/EmulatorGrcpClient.h"
#include "emulator_controller.grpc.pb.h"

#ifdef _WIN32
#include <windows.h>

#include "aemu/base/Uuid.h"
#include "android/skin/qt/fishtank-rgb.h"

namespace {

// NamedSharedMemory on the engine side adds the SHM_ prefix. A fresh
// page-file mapping for each connection survives a late server write, but
// leaves no temporary file when a window closes before the server does.
std::shared_ptr<fishtank::RgbSlots> createRgbSlots(const std::string& id, size_t capacity) {
    const size_t size = fishtank::RgbSlots::kHeader + 2 * capacity;
    const std::string name = "SHM_modavd-fishtank-" + id;
    HANDLE mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                        static_cast<DWORD>(size), name.c_str());
    if (!mapping) return {};
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mapping);
        return {};
    }
    void* data = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, size);
    if (!data) {
        CloseHandle(mapping);
        return {};
    }
    return {new fishtank::RgbSlots(data, capacity), [mapping, data](fishtank::RgbSlots* slots) {
        delete slots;
        UnmapViewOfFile(data);
        CloseHandle(mapping);
    }};
}

}  // namespace
#endif

using android::emulation::control::EmulatorController;

struct SharedStreamEmulator::Stub {
    std::unique_ptr<EmulatorController::Stub> stub;
};

SharedStreamEmulator::SharedStreamEmulator(
        std::string_view handle,
        FrameCallback callback,
        int width,
        int height,
        StreamTransport transport,
        std::shared_ptr<android::emulation::control::EmulatorGrpcClient> client,
        uint32_t displayId, bool reportGuestFrames)
    : mWidth(width),
      mHeight(height),
      mDisplayId(displayId),
      mReportGuestFrames(reportGuestFrames),
      mClient(client),
      mHandle(handle),
      mTransport(transport),
      mFrameCallback(std::move(callback)) {
    if (!mClient) {
        mClient = android::emulation::control::EmulatorGrpcClient::me();
    }
    mStub = std::make_unique<SharedStreamEmulator::Stub>();
    mStub->stub = mClient->stub<EmulatorController>();
}

SharedStreamEmulator::~SharedStreamEmulator() {
    stopStream();
}

size_t SharedStreamEmulator::rgb888BufferSize(int width, int height) {
    if (width <= 0 || height <= 0) {
        return 0;
    }
    // 新引擎打开映射时按 4 字节对齐行距。旋转后每行的填充量可能不同。
    const auto bytes = [](uint64_t w, uint64_t h) {
        return ((w * 3 + 3) & ~uint64_t{3}) * h;
    };
    const auto size = std::max(bytes(width, height), bytes(height, width));
    return size <= std::numeric_limits<size_t>::max() ? size : 0;
}

void SharedStreamEmulator::startStream() {
    if (mIsStreaming) {
        return;
    }

    if (!mClient || !mStub || !mStub->stub) {
        LOG(ERROR) << "gRPC client not initialized.";
        return;
    }

    mIsStreaming = true;
    mOpenStream = !mPaused;
    mStreamThread = std::thread(&SharedStreamEmulator::streamLoop, this);
}

void SharedStreamEmulator::stopStream() {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mIsStreaming = false;
        if (mContext) {
            mContext->TryCancel();
        }
    }
    mWake.notify_one();

    if (mStreamThread.joinable()) {
        mStreamThread.join();
    }
}

void SharedStreamEmulator::setPaused(bool paused) {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mPaused == paused) return;
        mPaused = paused;
        mOpenStream = !paused;
        if (paused && mContext) {
            mContext->TryCancel();
        }
    }
    mWake.notify_one();
}

void SharedStreamEmulator::streamLoop() {
    std::unique_lock<std::mutex> lock(mMutex);
    while (true) {
        mWake.wait(lock, [this] { return !mIsStreaming || mOpenStream; });
        if (!mIsStreaming) {
            return;
        }
        mOpenStream = false;
        // In place before the lock is released, so that whoever ends the
        // stream from now on finds something to cancel.
        mContext = mClient->newContext();
        lock.unlock();
        const bool fallback = readStream(mContext.get());
        lock.lock();
        mContext.reset();
        if (fallback && !mPaused) mOpenStream = true;
#ifdef _WIN32
        // Do not keep a disconnected primary display interactive. Back off
        // after an unexpected end, waking immediately for pause or shutdown.
        if (mRgbCallback &&
            mIsStreaming && !mPaused && !mOpenStream) {
            mWake.wait_for(lock, std::chrono::seconds(1),
                    [this] { return !mIsStreaming || mPaused || mOpenStream; });
            mOpenStream = !mPaused;
        }
#endif
    }
}

bool SharedStreamEmulator::readStream(grpc::ClientContext* context) {
    // An opted-in consumer must start each connection without a prior sample.
    if (mReportGuestFrames && mFrameCallback) mFrameCallback(nullptr);
    android::emulation::control::ImageFormat request;
    request.set_format(android::emulation::control::ImageFormat::RGB888);

    request.set_width(mWidth);
    request.set_height(mHeight);
    request.set_display(mDisplayId);
    if (mReportGuestFrames) {
        context->AddMetadata(std::string(guest_present_fps_wire::kMetadata),
                             std::string(guest_present_fps_wire::kVersion));
    }

    auto* transport = request.mutable_transport();
    if (mTransport == StreamTransport::MMAP) {
        transport->set_channel(
                android::emulation::control::ImageTransport::MMAP);
        transport->set_handle(mHandle);
    } else {
        transport->set_channel(android::emulation::control::ImageTransport::
                                       TRANSPORT_CHANNEL_UNSPECIFIED);
    }

#ifdef _WIN32
    bool fallback = false;
    bool negotiated = false;
    std::shared_ptr<fishtank::RgbSlots> rgb;
    if (mSlotCapacity && mSlotCapacity <= fishtank::RgbSlots::kMaxCapacity) {
        const auto id = android::base::Uuid::generate().toString();
        rgb = createRgbSlots(id, mSlotCapacity);
        if (rgb) {
            context->AddMetadata("x-modavd-rgb-slots-v1", std::to_string(mSlotCapacity));
            transport->set_handle(id);
        }
    }
#endif
    auto reader = mStub->stub->streamScreenshot(context, request);

    android::emulation::control::Image image;
    while (mIsStreaming && reader->Read(&image)) {
#ifdef _WIN32
        if (mRgbCallback && image.has_format()) {
            if (rgb) {
                const auto& reply = image.format().transport();
                if (reply.channel() != android::emulation::control::ImageTransport::MMAP) {
                    // A legacy engine has already sent the actual pixels.
                    LOG(INFO) << "Screenshot stream using inline RGB instead of shared slots";
                    rgb.reset();
                    mSlotCapacity = 0;
                } else if (reply.handle() != transport->handle() ||
                           fishtank::RgbSlots::ticketOf(image.image()) <= 0) {
                    context->TryCancel();
                    fallback = true;
                    break;
                } else if (!std::exchange(negotiated, true)) {
                    LOG(INFO) << "Screenshot stream negotiated shared RGB slots";
                }
            }
            mRgbCallback(&image, rgb);
            continue;
        }
#endif
        if (mFrameCallback) {
            mFrameCallback(&image);
        }
    }

    if (mReportGuestFrames && mFrameCallback) mFrameCallback(nullptr);
    auto status = reader->Finish();
#ifdef _WIN32
    // A transport outage tells us nothing about slot support. Re-offer a
    // new mapping on reconnect. Only a rejected mapping or an invalid reply
    // warrants falling back to inline pixels.
    if (rgb && (fallback || (!negotiated &&
            (status.error_code() == grpc::StatusCode::INVALID_ARGUMENT ||
             status.error_code() == grpc::StatusCode::PERMISSION_DENIED ||
             status.error_code() == grpc::StatusCode::NOT_FOUND ||
             status.error_code() == grpc::StatusCode::OUT_OF_RANGE)))) {
        LOG(INFO) << "Screenshot stream using inline RGB instead of shared slots";
        mSlotCapacity = 0;
        return true;
    }
#endif
    if (!status.ok() && status.error_code() != grpc::StatusCode::CANCELLED) {
        LOG(ERROR) << "Screenshot stream finished with error: "
                   << status.error_code()
                   << ", msg: " << status.error_message();
    }
    return false;
}

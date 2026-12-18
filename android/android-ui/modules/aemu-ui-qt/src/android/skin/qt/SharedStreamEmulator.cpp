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
#include <limits>

#include "aemu/base/logging/Log.h"
#include "android/emulation/control/utils/EmulatorGrcpClient.h"
#include "emulator_controller.grpc.pb.h"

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
    mStreamThread = std::thread(&SharedStreamEmulator::streamLoop, this);
}

void SharedStreamEmulator::stopStream() {
    if (!mIsStreaming) {
        mReader.reset();
        mContext.reset();
        return;
    }

    mIsStreaming = false;
    if (mContext) {
        mContext->TryCancel();
    }

    if (mStreamThread.joinable()) {
        mStreamThread.join();
    }
    mReader.reset();
    mContext.reset();
}

void SharedStreamEmulator::streamLoop() {
    // An opted-in consumer must start each connection without a prior sample.
    if (mReportGuestFrames && mFrameCallback) mFrameCallback(nullptr);
    mContext = mClient->newContext();
    android::emulation::control::ImageFormat request;
    request.set_format(android::emulation::control::ImageFormat::RGB888);

    request.set_width(mWidth);
    request.set_height(mHeight);
    request.set_display(mDisplayId);
    if (mReportGuestFrames) {
        mContext->AddMetadata(std::string(guest_present_fps_wire::kMetadata),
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

    mReader = mStub->stub->streamScreenshot(mContext.get(), request);

    android::emulation::control::Image image;
    while (mIsStreaming && mReader->Read(&image)) {
        if (mFrameCallback) {
            mFrameCallback(&image);
        }
    }

    if (mReportGuestFrames && mFrameCallback) mFrameCallback(nullptr);
    auto status = mReader->Finish();
    if (!status.ok() && status.error_code() != grpc::StatusCode::CANCELLED) {
        LOG(ERROR) << "Screenshot stream finished with error: "
                   << status.error_code()
                   << ", msg: " << status.error_message();
    }
}

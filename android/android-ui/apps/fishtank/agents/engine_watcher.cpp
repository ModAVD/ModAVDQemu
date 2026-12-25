// Copyright 2026 ClozyA
// SPDX-License-Identifier: Apache-2.0

#include "engine_watcher.h"

#include <charconv>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <signal.h>
#include <unistd.h>
#endif

namespace android::fishtank {
namespace {

uint32_t currentPid() {
#ifdef _WIN32
    return static_cast<uint32_t>(GetCurrentProcessId());
#else
    return static_cast<uint32_t>(getpid());
#endif
}

#ifdef _WIN32

class Win32EngineExitWatcher final : public EngineExitWatcher {
public:
    Win32EngineExitWatcher(HANDLE processHandle, HANDLE stopEvent)
        : mProcessHandle(processHandle), mStopEvent(stopEvent) {}

    ~Win32EngineExitWatcher() override { stop(); }

    uint32_t pinnedEnginePid() override {
        std::lock_guard<std::mutex> lock(mMutex);
        return mProcessHandle&&WaitForSingleObject(mProcessHandle,0)==WAIT_TIMEOUT?GetProcessId(mProcessHandle):0;
    }
    uint64_t duplicateReceiverProcess(uint32_t enginePid) override {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mProcessHandle || GetProcessId(mProcessHandle) != enginePid ||
            WaitForSingleObject(mProcessHandle, 0) != WAIT_TIMEOUT) return 0;
        // Holding mProcessHandle pins process identity, so PID cannot be
        // reused between discovery and the additional access open.
        HANDLE target = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, enginePid);
        if (!target) return 0;
        HANDLE remote = nullptr;
        if (GetProcessId(target) != enginePid || WaitForSingleObject(target, 0) != WAIT_TIMEOUT ||
            !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), target,
                &remote, PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                FALSE, 0)) remote = nullptr;
        CloseHandle(target);
        return reinterpret_cast<uintptr_t>(remote);
    }

    void start(std::function<void()> onExit) override {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mStarted || mStopped || !mProcessHandle || !mStopEvent) {
            return;
        }
        mStarted = true;
        HANDLE handles[2] = {mStopEvent, mProcessHandle};
        mThread = std::thread(
                [stopEvent = handles[0], processHandle = handles[1],
                 onExit = std::move(onExit)]() {
                    // Put stopEvent first so an explicit stop() wins if both
                    // handles happen to be signaled at the same time.
                    HANDLE waitHandles[2] = {stopEvent, processHandle};
                    const DWORD result =
                            WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                    if (result == WAIT_OBJECT_0 + 1 && onExit) {
                        onExit();
                    }
                });
    }

    void stop() override {
        std::lock_guard<std::mutex> lock(mMutex);
        mStopped = true;
        if (mStopEvent) {
            SetEvent(mStopEvent);
        }
        if (mThread.joinable()) {
            mThread.join();
        }
        if (mStopEvent) {
            CloseHandle(mStopEvent);
            mStopEvent = nullptr;
        }
        if (mProcessHandle) {
            CloseHandle(mProcessHandle);
            mProcessHandle = nullptr;
        }
    }

private:
    std::mutex mMutex;
    HANDLE mProcessHandle = nullptr;
    HANDLE mStopEvent = nullptr;
    bool mStarted = false;
    bool mStopped = false;
    std::thread mThread;
};

#else

constexpr auto kPosixPollInterval = std::chrono::milliseconds(250);

bool posixPidAlive(pid_t pid) {
    return kill(pid, 0) == 0 || errno == EPERM;
}

class PosixEngineExitWatcher final : public EngineExitWatcher {
public:
    explicit PosixEngineExitWatcher(pid_t pid) : mPid(pid) {}

    ~PosixEngineExitWatcher() override { stop(); }

    void start(std::function<void()> onExit) override {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mStarted || mStopped) {
            return;
        }
        mStarted = true;
        mThread = std::thread([this, onExit = std::move(onExit)]() {
            std::unique_lock<std::mutex> lk(mMutex);
            while (!mStopped) {
                if (!posixPidAlive(mPid)) {
                    lk.unlock();
                    if (onExit) {
                        onExit();
                    }
                    return;
                }
                mCv.wait_for(lk, kPosixPollInterval,
                             [this] { return mStopped; });
            }
        });
    }

    void stop() override {
        std::thread toJoin;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mStopped = true;
            mCv.notify_all();
            toJoin = std::move(mThread);
        }
        if (toJoin.joinable()) {
            toJoin.join();
        }
    }

private:
    const pid_t mPid;
    std::mutex mMutex;
    std::condition_variable mCv;
    bool mStarted = false;
    bool mStopped = false;
    std::thread mThread;
};

#endif

}  // namespace

uint32_t parseDiscoveryPid(std::string_view discoveryFile) {
    const size_t sep = discoveryFile.find_last_of("/\\");
    const std::string_view base =
            sep == std::string_view::npos ? discoveryFile
                                          : discoveryFile.substr(sep + 1);
    constexpr std::string_view kPrefix = "pid_";
    constexpr std::string_view kSuffix = ".ini";
    if (base.size() <= kPrefix.size() + kSuffix.size() ||
        base.substr(0, kPrefix.size()) != kPrefix ||
        base.substr(base.size() - kSuffix.size()) != kSuffix) {
        return 0;
    }
    const std::string_view digits = base.substr(
            kPrefix.size(), base.size() - kPrefix.size() - kSuffix.size());
    if (digits.empty() || digits[0] == '0') {
        return 0;
    }
    for (char c : digits) {
        if (c < '0' || c > '9') {
            return 0;
        }
    }
    uint32_t pid = 0;
    const auto result =
            std::from_chars(digits.data(), digits.data() + digits.size(), pid);
    if (result.ec != std::errc() ||
        result.ptr != digits.data() + digits.size() || pid == 0) {
        return 0;
    }
    return pid;
}

std::unique_ptr<EngineExitWatcher> EngineExitWatcher::open(
        std::string_view discoveryFile) {
    return openPid(parseDiscoveryPid(discoveryFile));
}

std::unique_ptr<EngineExitWatcher> EngineExitWatcher::openPid(uint32_t pid) {
    if (pid == 0 || pid == currentPid()) {
        return nullptr;
    }
#ifdef _WIN32
    HANDLE processHandle =
            OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!processHandle) {
        return nullptr;
    }
    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent) {
        CloseHandle(processHandle);
        return nullptr;
    }
    return std::make_unique<Win32EngineExitWatcher>(processHandle, stopEvent);
#else
    if (pid > static_cast<uint64_t>(std::numeric_limits<pid_t>::max())) {
        return nullptr;
    }
    const pid_t target = static_cast<pid_t>(pid);
    if (!posixPidAlive(target)) {
        return nullptr;
    }
    return std::make_unique<PosixEngineExitWatcher>(target);
#endif
}

}  // namespace android::fishtank

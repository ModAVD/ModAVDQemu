// Copyright 2026 ClozyA
// SPDX-License-Identifier: Apache-2.0

#include "engine_watcher.h"

#include "android/decoupled-exit-policy.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace android::fishtank {
namespace {

class ChildProcess {
public:
    ChildProcess() = default;
    ~ChildProcess() { killAndWait(); }

    bool start() {
#ifdef _WIN32
        wchar_t exePath[MAX_PATH] = {};
        const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) {
            return false;
        }
        // Spawn a paused copy of this test executable (using --gtest_filter=""
        // is fast, so use CREATE_SUSPENDED and keep it alive until terminated).
        std::wstring cmd = std::wstring(L"\"") + exePath + L"\" --gtest_list_tests";
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(exePath, cmd.data(), nullptr, nullptr, FALSE,
                            CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
                            nullptr, &si, &pi)) {
            return false;
        }
        mProcess = pi.hProcess;
        mThread = pi.hThread;
        mPid = static_cast<uint32_t>(pi.dwProcessId);
        return true;
#else
        if (pipe(mPipe) != 0) {
            return false;
        }
        const pid_t child = fork();
        if (child < 0) {
            close(mPipe[0]);
            close(mPipe[1]);
            mPipe[0] = mPipe[1] = -1;
            return false;
        }
        if (child == 0) {
            close(mPipe[1]);
            char buf = 0;
            (void)read(mPipe[0], &buf, 1);
            _exit(0);
        }
        close(mPipe[0]);
        mPipe[0] = -1;
        mPid = static_cast<uint32_t>(child);
        return true;
#endif
    }

    uint32_t pid() const { return mPid; }

    void killAndWait() {
#ifdef _WIN32
        if (mProcess) {
            TerminateProcess(mProcess, 0);
            WaitForSingleObject(mProcess, 5000);
            CloseHandle(mProcess);
            mProcess = nullptr;
        }
        if (mThread) {
            CloseHandle(mThread);
            mThread = nullptr;
        }
#else
        if (mPipe[1] >= 0) {
            close(mPipe[1]);
            mPipe[1] = -1;
        }
        if (mPid != 0) {
            int status = 0;
            waitpid(static_cast<pid_t>(mPid), &status, 0);
            mPid = 0;
        }
#endif
    }

private:
    uint32_t mPid = 0;
#ifdef _WIN32
    HANDLE mProcess = nullptr;
    HANDLE mThread = nullptr;
#else
    int mPipe[2] = {-1, -1};
#endif
};

TEST(EngineWatcherTest, ParsesDiscoveryPidStrictly) {
    EXPECT_EQ(1234u, parseDiscoveryPid("pid_1234.ini"));
    EXPECT_EQ(42u, parseDiscoveryPid("C:\\Temp\\avd\\running\\pid_42.ini"));
    EXPECT_EQ(99999u, parseDiscoveryPid("/tmp/avd/running/pid_99999.ini"));

    EXPECT_EQ(0u, parseDiscoveryPid(""));
    EXPECT_EQ(0u, parseDiscoveryPid("custom.ini"));
    EXPECT_EQ(0u, parseDiscoveryPid("pid_.ini"));
    EXPECT_EQ(0u, parseDiscoveryPid("pid_0.ini"));
    EXPECT_EQ(0u, parseDiscoveryPid("pid_0123.ini"));
    EXPECT_EQ(0u, parseDiscoveryPid("pid_-1.ini"));
    EXPECT_EQ(0u, parseDiscoveryPid("pid_12a.ini"));
    EXPECT_EQ(0u, parseDiscoveryPid("xpid_12.ini"));
    EXPECT_EQ(0u, parseDiscoveryPid("pid_12.ini.bak"));
    EXPECT_EQ(0u, parseDiscoveryPid("pid_99999999999999999999.ini"));
}

TEST(EngineWatcherTest, RejectsInvalidAndSelfPid) {
    EXPECT_EQ(nullptr, EngineExitWatcher::open(""));
    EXPECT_EQ(nullptr, EngineExitWatcher::open("custom.ini"));
    EXPECT_EQ(nullptr, EngineExitWatcher::openPid(0));
#ifdef _WIN32
    const uint32_t self = static_cast<uint32_t>(GetCurrentProcessId());
#else
    const uint32_t self = static_cast<uint32_t>(getpid());
#endif
    EXPECT_EQ(nullptr, EngineExitWatcher::openPid(self));
    EXPECT_EQ(nullptr,
              EngineExitWatcher::open("pid_" + std::to_string(self) + ".ini"));
}

TEST(EngineWatcherTest, FiresWhenTargetProcessExits) {
    ChildProcess child;
    ASSERT_TRUE(child.start());

    auto watcher = EngineExitWatcher::open(
            "C:\\avd\\running\\pid_" + std::to_string(child.pid()) + ".ini");
    ASSERT_NE(nullptr, watcher);

    std::promise<void> exited;
    auto future = exited.get_future();
    std::atomic<int> calls{0};
    watcher->start([&] {
        if (++calls == 1) {
            exited.set_value();
        }
    });

    // Must not fire while the engine process is still alive.
    EXPECT_EQ(std::future_status::timeout,
              future.wait_for(std::chrono::milliseconds(150)));
    EXPECT_EQ(0, calls.load());

    child.killAndWait();
    ASSERT_EQ(std::future_status::ready,
              future.wait_for(std::chrono::seconds(5)));
    watcher->stop();
    EXPECT_EQ(1, calls.load());
}

TEST(EngineWatcherTest, FiresImmediatelyIfProcessExitedBeforeStart) {
    ChildProcess child;
    ASSERT_TRUE(child.start());

    auto watcher = EngineExitWatcher::openPid(child.pid());
    ASSERT_NE(nullptr, watcher);

    child.killAndWait();

    std::promise<void> exited;
    auto future = exited.get_future();
    watcher->start([&] { exited.set_value(); });
    EXPECT_EQ(std::future_status::ready,
              future.wait_for(std::chrono::seconds(5)));
    watcher->stop();
}

TEST(EngineWatcherTest, StopCancelsWaitWithoutFiringCallback) {
    ChildProcess child;
    ASSERT_TRUE(child.start());

    auto watcher = EngineExitWatcher::openPid(child.pid());
    ASSERT_NE(nullptr, watcher);

    std::atomic<int> calls{0};
    watcher->start([&] { ++calls; });
    watcher->stop();
    watcher->stop();  // Idempotent.

    child.killAndWait();
    EXPECT_EQ(0, calls.load());
}

TEST(EngineWatcherTest,
     LiveProcessDisconnectRecoveryAndOutageDoNotQuitUntilProcessExits) {
    ChildProcess child;
    ASSERT_TRUE(child.start());

    auto watcher = EngineExitWatcher::open(
            "C:\\avd\\running\\pid_" + std::to_string(child.pid()) + ".ini");
    ASSERT_NE(nullptr, watcher);

    std::mutex policyMutex;
    android::DecoupledExitPolicy policy(/*downPollsToQuit=*/10);
    std::atomic<int> quitCalls{0};
    std::promise<void> exited;
    auto future = exited.get_future();

    watcher->start([&] {
        std::lock_guard<std::mutex> lock(policyMutex);
        if (policy.onProcessExited() !=
            android::DecoupledExitPolicy::Action::None) {
            if (++quitCalls == 1) {
                exited.set_value();
            }
        }
    });

    // While the engine process is alive: stream disconnects, channel fails for
    // more than 5 s (simulated 12 polls), recovers to READY/IDLE, then fails
    // again for more than 5 s without any new disconnect callback.
    {
        std::lock_guard<std::mutex> lock(policyMutex);
        EXPECT_EQ(android::DecoupledExitPolicy::Action::None,
                  policy.onStreamDisconnected());
        EXPECT_FALSE(policy.pollTimerRunning());
        for (int i = 0; i < 12; ++i) {
            EXPECT_EQ(android::DecoupledExitPolicy::Action::None,
                      policy.onChannelPoll(false));
        }
        EXPECT_EQ(android::DecoupledExitPolicy::Action::None,
                  policy.onChannelPoll(true));
        for (int i = 0; i < 12; ++i) {
            EXPECT_EQ(android::DecoupledExitPolicy::Action::None,
                      policy.onChannelPoll(false));
        }
        EXPECT_FALSE(policy.pollTimerRunning());
        EXPECT_FALSE(policy.quitTriggered());
    }
    EXPECT_EQ(std::future_status::timeout,
              future.wait_for(std::chrono::milliseconds(150)));
    EXPECT_EQ(0, quitCalls.load());

    // Only once the engine process truly exits does the window quit once.
    child.killAndWait();
    ASSERT_EQ(std::future_status::ready,
              future.wait_for(std::chrono::seconds(5)));
    watcher->stop();
    EXPECT_EQ(1, quitCalls.load());

    // Duplicate notifications after exit do not trigger a second quit.
    {
        std::lock_guard<std::mutex> lock(policyMutex);
        EXPECT_EQ(android::DecoupledExitPolicy::Action::None,
                  policy.onProcessExited());
    }
    EXPECT_EQ(1, quitCalls.load());
}

}  // namespace
}  // namespace android::fishtank

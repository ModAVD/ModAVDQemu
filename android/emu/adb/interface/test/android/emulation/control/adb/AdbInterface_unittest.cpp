// Copyright (C) 2016 The Android Open Source Project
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

#include "android/emulation/control/adb/AdbInterface.h"
#include "aemu/base/Optional.h"
#include "android/emulation/control/TestAdbInterface.h"

#include "aemu/base/async/Looper.h"
#include "aemu/base/files/PathUtils.h"
#include "android/base/testing/TestSystem.h"
#include "aemu/base/threads/Async.h"
#include "android/emulation/ConfigDirs.h"
#include "android/console.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <future>
#include <memory>
#include <thread>

using android::base::AsyncThreadWithLooper;
using android::base::Looper;
using android::base::Optional;
using android::base::PathUtils;
using android::base::System;
using android::base::TestSystem;
using android::base::TestTempDir;
using android::emulation::AdbInterface;
using android::emulation::FakeAdbDaemon;
using android::emulation::StaticAdbLocator;

class AdbInterfaceTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!mAsyncThread)
            mAsyncThread.reset(new AsyncThreadWithLooper);
        mLooper = mAsyncThread->getLooper();
    }

    void TearDown() override {
        mAsyncThread.reset();
        mLooper = nullptr;
    }

    std::unique_ptr<AsyncThreadWithLooper> mAsyncThread;
    Looper* mLooper;
};

class AdbTestSystem : public TestSystem {
public:
    AdbTestSystem(bool success = true)
        : TestSystem("/progdir",
                     System::kProgramBitness,
                     "/homedir",
                     "/appdir"),
          mSuccess(success) {}

    Optional<std::string> runCommandWithResult(
            const std::vector<std::string>& commandLine,
            System::Duration timeoutMs = kInfinite,
            System::ProcessExitCode* outExitCode = nullptr) override {
        mLastCommand = commandLine;
        if (!mSuccess)
            return {};

        return Optional(std::string("Android Debug Bridge version 2.3.41"));
    }

    bool runCommand(const std::vector<std::string>& commandLine,
                    RunOptions options,
                    System::Duration timeoutMs,
                    System::ProcessExitCode* outExitCode,
                    System::Pid* outChildPid,
                    const std::string& outputFilePath) override {
        mLastCommand = commandLine;
        ++mRuns;
        if (outExitCode) *outExitCode = mFailures-- > 0 ? 1 : 0;
        return true;
    }

    std::vector<std::string> mLastCommand;
    std::atomic_int mRuns{0};
    // So many commands fail before one succeeds.
    std::atomic_int mFailures{0};

private:
    bool mSuccess;
};

TEST_F(AdbInterfaceTest, create) {
    // Default creation still works..
    EXPECT_NE(nullptr, AdbInterface::create(nullptr).get());
}

TEST_F(AdbInterfaceTest, findAdbFromAndroidSdkRootIgnoreBadExec) {
    // We should not find an ADB executable that does not provide a proper
    // version string. or fails to execute.
    AdbTestSystem system(false);
    TestTempDir* dir = system.getTempRoot();
    ASSERT_TRUE(dir->makeSubDir("Sdk"));
    ASSERT_TRUE(dir->makeSubDir("Sdk/platforms"));
    ASSERT_TRUE(dir->makeSubDir("Sdk/platform-tools"));
    ASSERT_TRUE(
            dir->makeSubFile(PathUtils::join("Sdk", "platform-tools",
                                             PathUtils::toExecutableName("adb"))
                                     .c_str()));
    std::string sdkRoot = PathUtils::join(dir->path(), "Sdk");
    system.envSet("ANDROID_SDK_ROOT", sdkRoot);

    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbDaemon(new FakeAdbDaemon())
                       .build();
    std::string expectedAdbPath = PathUtils::join(
            sdkRoot, "platform-tools", PathUtils::toExecutableName("adb"));
    EXPECT_NE(expectedAdbPath, adb->detectedAdbPath());
}

TEST_F(AdbInterfaceTest, findAdbFromAndroidSdkRoot) {
    AdbTestSystem system;
    TestTempDir* dir = system.getTempRoot();
    ASSERT_TRUE(dir->makeSubDir("Sdk"));
    ASSERT_TRUE(dir->makeSubDir("Sdk/platforms"));
    ASSERT_TRUE(dir->makeSubDir("Sdk/platform-tools"));
    ASSERT_TRUE(
            dir->makeSubFile(PathUtils::join("Sdk", "platform-tools",
                                             PathUtils::toExecutableName("adb"))
                                     .c_str()));
    std::string sdkRoot = PathUtils::join(dir->path(), "Sdk");
    system.envSet("ANDROID_SDK_ROOT", sdkRoot);

    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbDaemon(new FakeAdbDaemon())
                       .build();
    std::string expectedAdbPath = PathUtils::join(
            sdkRoot, "platform-tools", PathUtils::toExecutableName("adb"));
    EXPECT_EQ(expectedAdbPath, adb->detectedAdbPath());
}

TEST_F(AdbInterfaceTest, deriveAdbFromExecutable) {
    AdbTestSystem system;
    TestTempDir* dir = system.getTempRoot();

    ASSERT_TRUE(dir->makeSubDir("Sdk"));
    ASSERT_TRUE(dir->makeSubDir("Sdk/tools"));
    ASSERT_TRUE(dir->makeSubDir("Sdk/platforms"));
    ASSERT_TRUE(dir->makeSubDir("Sdk/platform-tools"));
    ASSERT_TRUE(
            dir->makeSubFile(PathUtils::join("Sdk", "platform-tools",
                                             PathUtils::toExecutableName("adb"))
                                     .c_str()));
    system.envSet("ANDROID_EMULATOR_LAUNCHER_DIR", dir->path());
    std::string sdkRoot = PathUtils::join(dir->path(), "Sdk");
    system.setLauncherDirectory(PathUtils::join(sdkRoot, "tools"));
    EXPECT_EQ(PathUtils::join(sdkRoot, "tools"), system.getLauncherDirectory());
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbDaemon(new FakeAdbDaemon())
                       .build();
    std::string expectedAdbPath = PathUtils::join(
            sdkRoot, "platform-tools", PathUtils::toExecutableName("adb"));
    EXPECT_EQ(expectedAdbPath, adb->detectedAdbPath());
}

TEST_F(AdbInterfaceTest, findAdbOnPath) {
    AdbTestSystem system;
    TestTempDir* dir = system.getTempRoot();

    ASSERT_TRUE(dir->makeSubDir("some_dir"));
    ASSERT_TRUE(dir->makeSubFile(
            PathUtils::join("some_dir", PathUtils::toExecutableName("adb"))
                    .c_str()));
    std::string execPath = PathUtils::join(dir->path(), "some_dir");
    std::string expectedAdbPath =
            PathUtils::join(execPath, PathUtils::toExecutableName("adb"));
    system.setWhich(expectedAdbPath);
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbDaemon(new FakeAdbDaemon())
                       .build();
    EXPECT_EQ(expectedAdbPath, adb->detectedAdbPath());
}

TEST_F(AdbInterfaceTest, staleAdbVersion) {
    auto daemon = new FakeAdbDaemon();
    auto locator = new StaticAdbLocator({{"v1", 1}, {"v2", 2}, {"v3", 3}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .build();

    // We should have selected an ancient adb version as we have no new ones.
    EXPECT_FALSE(adb->isAdbVersionCurrent());
}

TEST_F(AdbInterfaceTest, noStaleAdbVersion) {
    auto daemon = new FakeAdbDaemon();
    auto locator = new StaticAdbLocator({{"v1", 1}, {"v2", 2}, {"v3", 40}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .build();

    // We should not have selected an ancient adb version
    EXPECT_TRUE(adb->isAdbVersionCurrent());
}

TEST_F(AdbInterfaceTest, recentAdbVersion) {
    auto daemon = new FakeAdbDaemon();
    auto locator = new StaticAdbLocator({{"v1", 1}, {"v2", 2}, {"v3", 40}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .build();

    // We have selected a modern one
    daemon->setProtocolVersion(android::base::makeOptional(40));
    EXPECT_EQ("v3", adb->adbPath());
    EXPECT_TRUE(adb->isAdbVersionCurrent());
}

TEST_F(AdbInterfaceTest, selectMatchingAdb) {
    auto daemon = new FakeAdbDaemon();
    auto locator = new StaticAdbLocator({{"v1", 1}, {"v2", 2}, {"v3", 3}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .build();

    // Unknown protocol, we should pick the first.
    daemon->setProtocolVersion({});
    EXPECT_EQ("v1", adb->adbPath());

    daemon->setProtocolVersion(android::base::makeOptional(3));
    EXPECT_EQ("v3", adb->adbPath());

    daemon->setProtocolVersion(android::base::makeOptional(2));
    EXPECT_EQ("v2", adb->adbPath());
    // Different protocols: the daemon decides.
    EXPECT_GT(daemon->queries(), 0);
}

TEST_F(AdbInterfaceTest, sameProtocolDoesNotAskDaemon) {
    auto daemon = new FakeAdbDaemon();
    auto locator = new StaticAdbLocator({{"a", 41}, {"b", 41}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .build();

    daemon->setProtocolVersion(android::base::makeOptional(41));
    EXPECT_EQ("a", adb->adbPath());
    EXPECT_EQ("a", adb->adbPath());
    EXPECT_TRUE(adb->isAdbVersionCurrent());
    EXPECT_EQ(0, daemon->queries());
}

TEST_F(AdbInterfaceTest, sameStaleProtocolIsNotCurrent) {
    auto daemon = new FakeAdbDaemon();
    auto locator = new StaticAdbLocator({{"a", 31}, {"b", 31}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .build();

    EXPECT_EQ("a", adb->adbPath());
    EXPECT_FALSE(adb->isAdbVersionCurrent());
    EXPECT_EQ(0, daemon->queries());
}

TEST_F(AdbInterfaceTest, minimumProtocolIsCurrent) {
    auto daemon = new FakeAdbDaemon();
    auto locator = new StaticAdbLocator({{"a", 32}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .build();

    EXPECT_EQ("a", adb->adbPath());
    EXPECT_TRUE(adb->isAdbVersionCurrent());
}

class CountingAdbLocator : public StaticAdbLocator {
public:
    using StaticAdbLocator::StaticAdbLocator;

    Optional<int> getAdbProtocolVersion(std::string_view adbPath) override {
        ++mProbes;
        return StaticAdbLocator::getAdbProtocolVersion(adbPath);
    }

    int mProbes = 0;
};

TEST_F(AdbInterfaceTest, detectsAtOnceWithoutCustomPath) {
    auto locator = new CountingAdbLocator({{"a", 41}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(new FakeAdbDaemon())
                       .build();

    EXPECT_EQ(1, locator->mProbes);
    EXPECT_FALSE(adb->hasCustomAdbPath());

    // One that comes later does not bring the detection back.
    adb->setCustomAdbPath("custom");
    EXPECT_TRUE(adb->hasCustomAdbPath());
    EXPECT_EQ("custom", adb->adbPath());
    EXPECT_EQ("a", adb->detectedAdbPath());
    EXPECT_EQ(1, locator->mProbes);
}

TEST_F(AdbInterfaceTest, customPathPutsDetectionOff) {
    auto locator = new CountingAdbLocator({{"a", 41}, {"b", 41}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(new FakeAdbDaemon())
                       .setCustomAdbPath("custom")
                       .build();

    EXPECT_TRUE(adb->hasCustomAdbPath());
    EXPECT_EQ("custom", adb->adbPath());
    EXPECT_EQ(0, locator->mProbes);

    // Asked for: found once, and the custom path stays the one to use.
    EXPECT_TRUE(adb->isAdbVersionCurrent());
    EXPECT_EQ("a", adb->detectedAdbPath());
    EXPECT_EQ("custom", adb->adbPath());
    EXPECT_EQ(2, locator->mProbes);
}

TEST_F(AdbInterfaceTest, detectsWhenCustomPathIsTakenAway) {
    auto locator = new CountingAdbLocator({{"v1", 40}, {"v2", 41}});
    auto daemon = new FakeAdbDaemon();
    daemon->setProtocolVersion(android::base::makeOptional(41));
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .setCustomAdbPath("custom")
                       .build();
    EXPECT_EQ(0, daemon->queries());

    adb->setCustomAdbPath("");
    EXPECT_FALSE(adb->hasCustomAdbPath());
    EXPECT_EQ("v2", adb->adbPath());
    EXPECT_EQ(2, locator->mProbes);
    EXPECT_EQ(1, daemon->queries());
    EXPECT_TRUE(adb->isAdbVersionCurrent());
}

// The end of a command used to be noticed up to a second late.
TEST_F(AdbInterfaceTest, reportsTheEndAtOnce) {
    AdbTestSystem system;
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(new StaticAdbLocator({{"adb", 40}}))
                       .setAdbDaemon(new FakeAdbDaemon())
                       .build();

    std::vector<std::thread::id> threads;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; i++) {
        std::promise<bool> ended;
        auto cmd = adb->runAdbCommand(
                {"shell", "sync"},
                [&](const android::emulation::OptionalAdbCommandResult& result) {
                    threads.push_back(std::this_thread::get_id());
                    ended.set_value(result && result->exit_code == 0);
                },
                5000);
        EXPECT_TRUE(ended.get_future().get());
        while (cmd->inFlight()) {
            std::this_thread::yield();
        }
    }
    EXPECT_LT(std::chrono::steady_clock::now() - start,
              std::chrono::seconds(2));

    // All on the looper's thread.
    for (const auto& id : threads) {
        EXPECT_EQ(threads[0], id);
    }
    EXPECT_NE(std::this_thread::get_id(), threads[0]);
}

TEST_F(AdbInterfaceTest, cancelledCommandDoesNotReport) {
    AdbTestSystem system;
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(new StaticAdbLocator({{"adb", 40}}))
                       .setAdbDaemon(new FakeAdbDaemon())
                       .build();

    // Keeps the looper busy until the command is cancelled.
    std::promise<void> cancelled;
    mLooper->scheduleCallback(
            [future = cancelled.get_future().share()] { future.wait(); });
    bool reported = false;
    auto cmd = adb->runAdbCommand(
            {"shell", "sync"},
            [&](const android::emulation::OptionalAdbCommandResult&) {
                reported = true;
            },
            5000);
    EXPECT_TRUE(cmd->inFlight());
    cmd->cancel();
    cancelled.set_value();
    while (cmd->inFlight()) {
        std::this_thread::yield();
    }
    EXPECT_FALSE(reported);
}

// The number of retries only covers the start of adb and of the device if they
// do not follow each other at once.
TEST_F(AdbInterfaceTest, pausesBeforeRetryingQueuedCommand) {
    AdbTestSystem system;
    system.mFailures = 1;
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(new StaticAdbLocator({{"adb", 40}}))
                       .setAdbDaemon(new FakeAdbDaemon())
                       .build();

    std::promise<bool> ended;
    const auto start = std::chrono::steady_clock::now();
    adb->enqueueCommand(
            {"shell", "true"},
            [&](const android::emulation::OptionalAdbCommandResult& result) {
                ended.set_value(result && result->exit_code == 0);
            });
    EXPECT_TRUE(ended.get_future().get());
    EXPECT_EQ(2, system.mRuns);
    EXPECT_GE(std::chrono::steady_clock::now() - start,
              std::chrono::milliseconds(900));
}

TEST_F(AdbInterfaceTest, forgetsTheQueueWithTheInterface) {
    AdbTestSystem system;
    system.mFailures = 100;
    const auto build = [this] {
        return AdbInterface::Builder()
                .setLooper(mLooper)
                .setAdbLocator(new StaticAdbLocator({{"adb", 40}}))
                .setAdbDaemon(new FakeAdbDaemon())
                .build();
    };
    auto adb = build();
    adb->enqueueCommand({"shell", "true"}, nullptr);
    for (int i = 0; i < 200 && system.mRuns == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(1, system.mRuns);
    // While the retry waits for its pause to end.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    adb.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    EXPECT_EQ(1, system.mRuns);

    system.mFailures = 0;
    adb = build();
    std::promise<bool> ended;
    adb->enqueueCommand(
            {"shell", "true"},
            [&](const android::emulation::OptionalAdbCommandResult& result) {
                ended.set_value(result && result->exit_code == 0);
            });
    auto done = ended.get_future();
    ASSERT_EQ(std::future_status::ready, done.wait_for(std::chrono::seconds(5)));
    EXPECT_TRUE(done.get());
    EXPECT_EQ(2, system.mRuns);
}

TEST_F(AdbInterfaceTest, useSerialNumberFromAgent) {
    AdbTestSystem system;
    auto daemon = new FakeAdbDaemon();
    auto locator = new StaticAdbLocator({{"adb", 40}});
    auto adb = AdbInterface::Builder()
                       .setLooper(mLooper)
                       .setAdbLocator(locator)
                       .setAdbDaemon(daemon)
                       .build();

    // Set the serial number port in the agent.
    getConsoleAgents()->settings->set_android_serial_number_port(5556);

    // Run a command.
    auto cmd = adb->runAdbCommand({"shell", "ls"}, [](const android::emulation::OptionalAdbCommandResult&) {}, 5000);

    // Wait for the command to "finish" (it's async).
    int retries = 100;
    while (cmd->inFlight() && retries-- > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // Verify that the command used -s emulator-5556
    bool foundSerial = false;
    for (size_t i = 0; i < system.mLastCommand.size(); ++i) {
        if (system.mLastCommand[i] == "-s" &&
            i + 1 < system.mLastCommand.size() &&
            system.mLastCommand[i + 1] == "emulator-5556") {
            foundSerial = true;
            break;
        }
    }
    EXPECT_TRUE(foundSerial);
}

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

#include "android/emulation/control/ApkInstaller.h"

#include "aemu/base/Compiler.h"

#include "android/base/system/System.h"
#include "android/base/testing/TestLooper.h"
#include "android/base/testing/TestSystem.h"
#include "android/emulation/control/TestAdbInterface.h"

#include <gtest/gtest.h>

#include <atomic>
#include <fstream>
#include <istream>
#include <ostream>
#include <string>
#include <vector>

using android::base::System;
using android::base::TestSystem;
using android::base::TestTempDir;
using android::emulation::ApkInstaller;

using std::ofstream;
using std::string;

TEST(ApkInstaller, parseOutputForFailureNoFile) {
    string errorString;
    std::ifstream f("i-dont-exist.txt");
    EXPECT_FALSE(ApkInstaller::parseOutputForFailure(f, &errorString));
    EXPECT_STREQ(errorString.c_str(), ApkInstaller::kDefaultErrorString);
}

TEST(ApkInstaller, parseOutputForFailureBadOutput) {
    TestSystem system("/progdir", System::kProgramBitness, "/homedir",
                      "/appdir");
    TestTempDir* dir = system.getTempRoot();
    string outputFile = dir->makeSubPath("output.txt");

    ofstream ofs(outputFile);
    EXPECT_TRUE(ofs.is_open());
    ofs << "I'm incorrectly formatted!\n"
           "Failure....\n";
    ofs.close();

    string errorString;
    std::ifstream f(outputFile.c_str());
    EXPECT_FALSE(ApkInstaller::parseOutputForFailure(f, &errorString));
    EXPECT_STREQ(errorString.c_str(), ApkInstaller::kDefaultErrorString);
}

TEST(ApkInstaller, parseOutputForFailureDeviceFull) {
    TestSystem system("/progdir", System::kProgramBitness, "/homedir",
                      "/appdir");
    TestTempDir* dir = system.getTempRoot();
    string outputFile = dir->makeSubPath("output.txt");

    ofstream ofs(outputFile);
    EXPECT_TRUE(ofs.is_open());
    ofs << "[ 92%] /data/local/tmp/a-big-apk.apk\n"
           "[ 92%] /data/local/tmp/a-big-apk.apk\n"
           "[ 92%] /data/local/tmp/a-big-apk.apk\n"
           "adb: error: failed to copy 'a-big-apk.apk' to "
           "'/data/local/tmp/a-big-apk.apk': No space left on device\n";

    ofs.close();

    string errorString;
    std::ifstream f(outputFile.c_str());
    EXPECT_FALSE(ApkInstaller::parseOutputForFailure(f, &errorString));
}

TEST(ApkInstaller, parseOutputForFailureInstallFailed) {
    TestSystem system("/progdir", System::kProgramBitness, "/homedir",
                      "/appdir");
    TestTempDir* dir = system.getTempRoot();
    string outputFile = dir->makeSubPath("output.txt");

    ofstream ofs(outputFile);
    EXPECT_TRUE(ofs.is_open());
    ofs << "542 KB/s (25370 bytes in 0.045s)\n"
           "        pkg: /data/local/tmp/an-apk-that-failed.apk\n"
           "Failure [INSTALL_FAILED_OLDER_SDK]\n";
    ofs.close();

    string errorString;
    std::ifstream f(outputFile.c_str());
    EXPECT_FALSE(ApkInstaller::parseOutputForFailure(f, &errorString));
    EXPECT_STREQ(errorString.c_str(), "INSTALL_FAILED_OLDER_SDK");
}

TEST(ApkInstaller, parseOutputForFailureInstallSuccess) {
    TestSystem system("/progdir", System::kProgramBitness, "/homedir",
                      "/appdir");
    TestTempDir* dir = system.getTempRoot();
    string outputFile = dir->makeSubPath("output.txt");

    ofstream ofs(outputFile);
    EXPECT_TRUE(ofs.is_open());
    ofs << "5196 KB/s (1097196 bytes in 0.206s)\n"
           "         pkg: /data/local/tmp/an-apk-that-installed.apk\n"
           "Success\n";
    ofs.close();

    string errorString;
    std::ifstream f(outputFile.c_str());
    EXPECT_TRUE(ApkInstaller::parseOutputForFailure(f, &errorString));
}

TEST(ApkInstaller, installPassesPrivateAdbServerPort) {
    TestSystem system(PATH_SEP "progdir", System::kProgramBitness,
                      PATH_SEP "homedir", PATH_SEP "appdir");
    TestTempDir* dir = system.getTempRoot();
    const string apkPath = dir->makeSubPath("test.APK");
    ASSERT_TRUE(dir->makeSubFile("test.APK"));

    android::base::TestLooper looper;
    auto adb = android::emulation::AdbInterface::Builder()
                       .setLooper(&looper)
                       .setAdbLocator(new android::emulation::StaticAdbLocator(
                               {{"adb", 40}}))
                       .build();
    adb->setSerialNumberPort(20070);

    std::vector<std::string> seenCommand;
    std::atomic_bool done{false};
    struct State {
        std::vector<std::string>* command;
    } state{&seenCommand};

    system.setShellCommand(
            [](void* opaque, const std::vector<std::string>& command,
               System::Duration, System::ProcessExitCode* outExitCode,
               System::Pid*, const std::string& outputFile) -> bool {
                *static_cast<State*>(opaque)->command = command;
                if (!outputFile.empty()) {
                    ofstream out(outputFile);
                    out << "Success\n";
                }
                if (outExitCode) {
                    *outExitCode = 0;
                }
                return true;
            },
            &state);

    ApkInstaller installer(adb.get(), "20050");
    ApkInstaller::Result gotResult = ApkInstaller::Result::kUnknownError;
    installer.install(apkPath, [&](ApkInstaller::Result result, std::string) {
        gotResult = result;
        done = true;
    });

    while (!done) {
        auto now = system.getHighResTimeUs() + 1000;
        looper.runOneIterationWithDeadlineMs(now / 1000);
        system.setUnixTimeUs(now);
    }

    EXPECT_EQ(gotResult, ApkInstaller::Result::kSuccess);
    EXPECT_EQ(seenCommand,
              (std::vector<std::string>{"adb", "-s", "emulator-20070", "-P",
                                        "20050", "install", "-r", "-t",
                                        apkPath}));
}

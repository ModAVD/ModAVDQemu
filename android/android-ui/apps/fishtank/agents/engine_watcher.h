// Copyright 2026 ClozyA
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

namespace android::fishtank {

// Parses the engine PID from a discovery file path ending in "pid_<pid>.ini".
// Returns 0 when the filename does not match or the PID is invalid.
uint32_t parseDiscoveryPid(std::string_view discoveryFile);

// Watches the decoupled emulator engine process and invokes a one-shot
// callback once that process exits.
//
// Call open() before confirming the gRPC channel so an OS process handle is
// acquired while the engine is still alive (preventing PID-reuse races on
// Windows). Call start() once the UI is ready to handle quit notifications,
// and call stop() before destroying the callback target.
class EngineExitWatcher {
public:
    virtual ~EngineExitWatcher() = default;

    // Opens a watcher for the PID named by |discoveryFile| ("pid_<pid>.ini").
    // Returns nullptr if the path has no valid PID, refers to the current
    // process, or the process cannot be opened.
    static std::unique_ptr<EngineExitWatcher> open(
            std::string_view discoveryFile);

    // Opens a watcher directly for |pid| (rejects 0 and the current PID).
    static std::unique_ptr<EngineExitWatcher> openPid(uint32_t pid);

    // Starts watching on a background thread. |onExit| is invoked at most once
    // on that thread if the engine process exits before stop() is called.
    virtual void start(std::function<void()> onExit) = 0;

    // Stops watching and joins the background thread. Safe to call multiple
    // times or without start().
    virtual void stop() = 0;
#ifdef _WIN32
    // Only for the manager-owned private pipe, after authenticated discovery.
    // Return a limited receiver process handle duplicated into the exact
    // still-held engine process; never resolve from an arbitrary caller PID.
    virtual uint64_t duplicateReceiverProcess(uint32_t enginePid) = 0;
    // Query the already pinned live engine, not a new process by supplied PID.
    virtual uint32_t pinnedEnginePid() = 0;
#endif
};

}  // namespace android::fishtank

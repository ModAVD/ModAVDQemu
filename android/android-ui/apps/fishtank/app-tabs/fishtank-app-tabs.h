// Copyright 2026 wess09
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>

class EmulatorQtWindow;

namespace android::fishtank {

// Fishtank has already matched its gRPC backend before this is called. A
// standalone window without the manager's private port still gets Desktop.
void installAppTabs(EmulatorQtWindow& window,
                    const std::string& adbPath,
                    const std::string& requestedConsole,
                    const std::string& discoveredConsole,
                    const char* commandLineAdbPort);

}  // namespace android::fishtank

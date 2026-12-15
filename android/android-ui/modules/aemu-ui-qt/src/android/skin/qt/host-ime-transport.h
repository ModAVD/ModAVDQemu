// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <string>

// 每个窗口独占一个传输。除状态回调外，各方法均在界面线程调用。
class HostImeTransport {
public:
    struct State {
        bool connected = false;
        uint32_t version = 0;
        bool active = false;
        uint32_t inputType = 0;
        uint32_t imeOptions = 0;
        bool hasCursor = false;
        int32_t cursorLeft = 0;
        int32_t cursorTop = 0;
        int32_t cursorRight = 0;
        int32_t cursorBottom = 0;
        bool textMode = false;
    };

    enum Change : unsigned {
        kConnectionChanged = 1 << 0,
        kFocusChanged = 1 << 1,
        kCursorChanged = 1 << 2,
    };
    static constexpr uint8_t kKeyDownUp = 2;
    using StateCallback = std::function<void(const State&, unsigned)>;

    virtual ~HostImeTransport() = default;
    virtual void subscribe(StateCallback callback) = 0;
    virtual void unsubscribe() = 0;
    virtual State getState() const = 0;
    virtual void setTextMode(bool on) = 0;
    virtual bool sendCommit(const std::string& text) = 0;
    virtual bool sendPreedit(int32_t cursor, const std::string& text) = 0;
    virtual bool sendFinishComposing() = 0;
    virtual bool sendKey(uint32_t keycode,
                         uint32_t metaState,
                         uint8_t action) = 0;
    virtual bool sendDelete(int32_t before, int32_t after) = 0;
};

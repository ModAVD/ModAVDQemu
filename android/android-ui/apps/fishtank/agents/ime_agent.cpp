// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0

#include "ime_agent.h"

#include <QDebug>
#include <QThread>
#include <QTimer>
#include <QtEndian>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkProxy>
#include <QtNetwork/QTcpSocket>

#include <algorithm>
#include <charconv>
#include <mutex>
#include <utility>

namespace android::fishtank {
namespace {

using State = HostImeTransport::State;
constexpr int kMaxPayload = 65536;
constexpr int kMaxPending = 1024 * 1024;
constexpr int kTimeoutMs = 5000;
constexpr int kFirstRetryMs = 500;

int portNumber(const std::string& value) {
    int port = 0;
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, port);
    if (result.ec != std::errc() || result.ptr != end || port <= 0 ||
        port > 65535 || value != std::to_string(port)) {
        return 0;
    }
    return port;
}

QByteArray le32(uint32_t value) {
    char bytes[4];
    qToLittleEndian(value, bytes);
    return QByteArray(bytes, 4);
}

QByteArray frame(char type, const QByteArray& data = {}) {
    return le32(1 + data.size()) + type + data;
}

// 只有 enqueue 从界面线程调用。套接字、握手、读写和退避都在工作线程。
class ImeWorker final : public QObject {
public:
    using Notify = std::function<void(State, unsigned, uint64_t)>;

    ImeWorker(int console, int server, Notify notify)
        : mTransport("host:transport:emulator-" + QByteArray::number(console)),
          mServer(server),
          mNotify(std::move(notify)) {
        mSocket.setProxy(QNetworkProxy::NoProxy);
        mSocket.setReadBufferSize(kMaxPayload + 4);
        for (auto timer : {&mReadTimeout, &mWriteTimeout}) {
            timer->setSingleShot(true);
            connect(timer, &QTimer::timeout, this, &ImeWorker::retry);
        }
        connect(&mSocket, &QTcpSocket::connected, this, [this] {
            mSocket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
            request(mTransport);
        });
        connect(&mSocket, &QTcpSocket::errorOccurred, this, &ImeWorker::retry);
        connect(&mSocket, &QTcpSocket::disconnected, this, &ImeWorker::retry);
        connect(&mSocket, &QTcpSocket::readyRead, this, &ImeWorker::receive);
        connect(&mSocket, &QTcpSocket::bytesWritten, this, [this] {
            if (!mSocket.bytesToWrite()) {
                mWriteTimeout.stop();
                flushQueue();
            }
        });
    }

    ~ImeWorker() override {
        mSocket.disconnect(this);
        mSocket.abort();
    }

    void start() {
        mStage = Stage::Transport;
        mReadTimeout.start(kTimeoutMs);
        mSocket.connectToHost(QHostAddress::LocalHost, mServer);
    }

    bool enqueue(uint64_t epoch, const QByteArray& bytes) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (epoch != mEpoch ||
            bytes.size() > kMaxPending - mInFlight - mQueue.size()) {
            return false;
        }
        // 只投递唤醒，不把输入副本堆到 Qt 事件队列里。
        if (mQueue.isEmpty()) {
            QMetaObject::invokeMethod(this, &ImeWorker::flushQueue,
                                      Qt::QueuedConnection);
        }
        mQueue.append(bytes);
        return true;
    }

private:
    enum class Stage { Retry, Transport, Service, Version, Ready };

    void retry() {
        if (mStage == Stage::Retry) {
            return;
        }
        if (mRetryMs == kFirstRetryMs) {
            qDebug("modavd_ime: 连接失败或中断，阶段 %d，将退避重试",
                   int(mStage));
        }
        mStage = Stage::Retry;
        mReadTimeout.stop();
        mWriteTimeout.stop();
        mSocket.abort();
        resetQueue();
        if (mState.connected) {
            mState = {};
            mNotify(mState, HostImeTransport::kConnectionChanged, mEpoch);
        }
        QTimer::singleShot(mRetryMs, this, &ImeWorker::start);
        mRetryMs = std::min(mRetryMs * 2, 30000);
    }

    void resetQueue() {
        std::lock_guard<std::mutex> lock(mMutex);
        ++mEpoch;
        mQueue.clear();
        mInFlight = mSocket.bytesToWrite();
    }

    void flushQueue() {
        if (mStage != Stage::Ready || mSocket.bytesToWrite()) {
            return;
        }
        QByteArray bytes;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            bytes.swap(mQueue);
            mInFlight = bytes.size();
        }
        if (!bytes.isEmpty()) {
            mWriteTimeout.start(kTimeoutMs);
            if (mSocket.write(bytes) != bytes.size()) {
                retry();
            }
        }
    }

    void request(const QByteArray& service) {
        const auto bytes =
                QByteArray::number(service.size(), 16).rightJustified(4, '0') +
                service;
        if (mSocket.write(bytes) != bytes.size()) {
            retry();
        }
    }

    void receive() {
        while (mStage != Stage::Retry && mSocket.bytesAvailable() >= 4) {
            if (mStage == Stage::Transport || mStage == Stage::Service) {
                if (mSocket.read(4) != "OKAY") {
                    retry();  // 包括 FAIL，不记录服务返回的任何字符串。
                    return;
                }
                if (mStage == Stage::Transport) {
                    mStage = Stage::Service;
                    request("localabstract:modavd_ime");
                } else {
                    mStage = Stage::Version;
                }
                continue;
            }

            const auto size =
                    qFromLittleEndian<quint32>(mSocket.peek(4).constData());
            if (!size || size > kMaxPayload) {
                retry();
                return;
            }
            if (mSocket.bytesAvailable() < 4 + size) {
                break;
            }
            mSocket.skip(4);
            const auto payload = mSocket.read(size);
            if (payload.size() != size || !handleFrame(payload)) {
                retry();
                return;
            }
            if (mReceivedFocus) {
                mReadTimeout.stop();
            }
        }
        // 完整 F 后允许长期空闲。半帧只从收到首字节开始计时。
        if (mStage == Stage::Ready && mSocket.bytesAvailable() &&
            !mReadTimeout.isActive()) {
            mReadTimeout.start(kTimeoutMs);
        }
    }

    bool handleFrame(const QByteArray& payload) {
        const char* p = payload.constData();
        if (mStage == Stage::Version) {
            if (*p != 'V' || payload.size() < 5) {
                return false;
            }
            const auto version = qFromLittleEndian<quint32>(p + 1);
            if (!version) {
                return false;
            }
            const auto reply = frame('V', le32(1));
            if (mSocket.write(reply) != reply.size()) {
                return false;
            }
            mStage = Stage::Ready;
            mReceivedFocus = false;
            mState.connected = true;
            mState.version = version;
            qDebug("modavd_ime: v1 握手完成");
            mNotify(mState, HostImeTransport::kConnectionChanged, mEpoch);
            return true;
        }
        if (*p == 'F' && payload.size() >= 10 && (p[1] == 0 || p[1] == 1)) {
            // 焦点变更后，旧编辑框的待发输入和光标都作废。
            resetQueue();
            mState.active = p[1] == 1;
            mState.inputType = qFromLittleEndian<quint32>(p + 2);
            mState.imeOptions = qFromLittleEndian<quint32>(p + 6);
            mState.hasCursor = false;
            mReceivedFocus = true;
            mRetryMs = kFirstRetryMs;
            mNotify(mState, HostImeTransport::kFocusChanged, mEpoch);
            return true;
        }
        if (*p == 'R' && payload.size() >= 17) {
            mState.cursorLeft = qFromLittleEndian<qint32>(p + 1);
            mState.cursorTop = qFromLittleEndian<qint32>(p + 5);
            mState.cursorRight = qFromLittleEndian<qint32>(p + 9);
            mState.cursorBottom = qFromLittleEndian<qint32>(p + 13);
            mState.hasCursor = true;
            mNotify(mState, HostImeTransport::kCursorChanged, mEpoch);
            return true;
        }
        return false;
    }

    const QByteArray mTransport;
    const int mServer;
    const Notify mNotify;
    QTcpSocket mSocket{this};
    QTimer mReadTimeout{this};
    QTimer mWriteTimeout{this};
    Stage mStage = Stage::Retry;
    int mRetryMs = kFirstRetryMs;
    State mState;
    bool mReceivedFocus = false;

    // 界面线程只能向它已看到的连接和焦点发送，限额包括 Qt 尚未写完的整批数据。
    std::mutex mMutex;
    uint64_t mEpoch = 0;
    QByteArray mQueue;
    qint64 mInFlight = 0;
};

class ImeAgent final : public QObject, public HostImeTransport {
public:
    ImeAgent(int console, int server) {
        mWorker = new ImeWorker(
                console, server,
                [this](State state, unsigned changes, uint64_t epoch) {
                    QMetaObject::invokeMethod(
                            this,
                            [this, state, changes, epoch] {
                                const bool textMode = mState.textMode;
                                mState = state;
                                mState.textMode = textMode;
                                mEpoch = epoch;
                                if (mCallback) {
                                    mCallback(mState, changes);
                                }
                            },
                            Qt::QueuedConnection);
                });
        mWorker->moveToThread(&mThread);
        connect(&mThread, &QThread::started, mWorker, &ImeWorker::start);
        connect(&mThread, &QThread::finished, mWorker, &QObject::deleteLater);
        mThread.start();
    }

    ~ImeAgent() override {
        unsubscribe();
        mThread.quit();
        mThread.wait();
    }

    void subscribe(StateCallback callback) override {
        mCallback = std::move(callback);
        if (mState.connected && mCallback) {
            mCallback(mState,
                      kConnectionChanged | kFocusChanged | kCursorChanged);
        }
    }
    void unsubscribe() override { mCallback = {}; }
    State getState() const override { return mState; }
    void setTextMode(bool on) override { mState.textMode = on; }

    bool sendCommit(const std::string& text) override {
        if (text.size() > kMaxPending) {
            return false;
        }
        QByteArray batch;
        size_t pos = 0;
        do {
            size_t end = std::min(pos + kMaxPayload - 1, text.size());
            while (end < text.size() && (text[end] & 0xc0) == 0x80) {
                if (end == pos) {
                    return false;
                }
                --end;
            }
            batch += frame('C', QByteArray(text.data() + pos, end - pos));
            pos = end;
        } while (pos < text.size());
        return send(batch);
    }

    bool sendPreedit(int32_t cursor, const std::string& text) override {
        return text.size() <= kMaxPayload - 5 &&
               send(frame('P', le32(cursor) + QByteArray::fromStdString(text)));
    }
    bool sendFinishComposing() override { return send(frame('E')); }
    bool sendKey(uint32_t code, uint32_t meta, uint8_t action) override {
        return action <= kKeyDownUp &&
               send(frame('K', le32(code) + le32(meta) + char(action)));
    }
    bool sendDelete(int32_t before, int32_t after) override {
        return before >= 0 && after >= 0 &&
               send(frame('D', le32(before) + le32(after)));
    }

private:
    bool send(const QByteArray& bytes) {
        return mState.connected && mState.active && mState.textMode &&
               mWorker->enqueue(mEpoch, bytes);
    }

    QThread mThread;
    ImeWorker* mWorker;
    StateCallback mCallback;
    State mState;
    uint64_t mEpoch = 0;
};

}  // namespace

std::unique_ptr<HostImeTransport> createImeAgent(
        const std::string& requestedSerial,
        const std::string& discoveredSerial,
        const std::string& adbServerPort) {
    const int console = portNumber(requestedSerial);
    const int server = portNumber(adbServerPort);
    if (!console || requestedSerial != discoveredSerial || !server ||
        server == 5037) {
        qDebug("modavd_ime: 串号或专用 adb 端口无效，未连接");
        return nullptr;
    }
    return std::make_unique<ImeAgent>(console, server);
}

}  // namespace android::fishtank

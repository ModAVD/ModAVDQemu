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
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace android::fishtank {
namespace {

using State = HostImeTransport::State;
constexpr int kMaxPayload = 65536;
constexpr int kMaxPending = 1024 * 1024;
constexpr int kMaxVerifyOutput = 65536;
constexpr int kTimeoutMs = 5000;
constexpr int kFirstRetryMs = 500;
constexpr char kExpectedImePackage[] = "org.modavd.ime";
constexpr uint64_t kMinAppUid = 10000;
constexpr uint64_t kPerUserUidRange = 100000;

// 通过专用 adb 连接以 root 核对 /data/system/packages.list、/proc/net/unix 和
// /proc/<pid>/fd，输出固定格式供宿主侧校验，不依赖客体额外工具（如 ss）。
// 文件名可能含换行，不能靠 ls 的目录标题判断进程。每行单独取 PID 和 fd，
// 再读一次链接确认它确实指向这个套接字，保留所有持有者交给宿主逐一核对。
const QByteArray& peerVerifyService() {
    static const QByteArray kService = [] {
        const QByteArray script =
                "echo /proc/[0-9]*/fd/* | xargs ls -ld 2>/dev/null | "
                "awk -v pkg=org.modavd.ime -v sock=@modavd_ime \""
                "FILENAME==\\\"/data/system/packages.list\\\" { if (\\$1==pkg) print \\\"PKG \\\" \\$2; next } "
                "FILENAME==\\\"/proc/net/unix\\\" { if (NF==8 && \\$5==\\\"0001\\\" && \\$8==sock) { print \\\"SOCK \\\" \\$6 \\\" \\\" \\$7; want[\\$7]=1 } next } "
                "NF>=3 && \\$(NF-1)==\\\"->\\\" && \\$NF ~ /^socket:\\\\[[0-9]+\\\\]\\$/ { "
                "ino=\\$NF; sub(/^socket:\\\\[/,\\\"\\\",ino); sub(/\\\\]\\$/,\\\"\\\",ino); "
                "n=split(\\$(NF-2),p,\\\"/\\\"); "
                "if (ino in want && n>2 && p[n-2] ~ /^[0-9]+\\$/ && p[n-1]==\\\"fd\\\" && p[n] ~ /^[0-9]+\\$/) "
                "print \\\"FD \\\" ino \\\" \\\" p[n-2] \\\" \\\" p[n] }\" "
                "/data/system/packages.list /proc/net/unix - | "
                "while read kind a b c; do "
                "if [ \"$kind\" = \"FD\" ]; then "
                "[ \"$(readlink /proc/$b/fd/$c 2>/dev/null)\" = \"socket:[$a]\" ] || continue; "
                "uid=$(awk \"/^Uid:/{print \\$2 \\\" \\\" \\$3 \\\" \\\" \\$4 \\\" \\\" \\$5}\" /proc/$b/status 2>/dev/null); "
                "cmd=$(tr \"\\0\" \"\\n\" < /proc/$b/cmdline 2>/dev/null | head -n 1); "
                "printf \"OWNER %s %s %s %s\\n\" \"$a\" \"$b\" \"$uid\" \"$cmd\"; "
                "elif [ \"$kind\" = \"PKG\" ]; then printf \"PKG %s\\n\" \"$a\"; "
                "elif [ \"$kind\" = \"SOCK\" ]; then printf \"SOCK %s %s\\n\" \"$a\" \"$b\"; fi; "
                "done; echo END";
        return QByteArray("shell:if [ \"$(id -u)\" = 0 ]; then sh -c '") +
               script + "'; else su 0 sh -c '" + script + "'; fi";
    }();
    return kService;
}

bool parseUint64(std::string_view value, uint64_t* out) {
    if (value.empty()) {
        return false;
    }
    uint64_t parsed = 0;
    const auto* end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, parsed);
    if (result.ec != std::errc() || result.ptr != end) {
        return false;
    }
    *out = parsed;
    return true;
}

std::string sanitizeForLog(std::string_view raw) {
    std::string out;
    const size_t limit = std::min<size_t>(raw.size(), 64);
    out.reserve(limit);
    for (size_t i = 0; i < limit; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        out.push_back((c >= 0x20 && c <= 0x7e) ? static_cast<char>(c) : '?');
    }
    if (raw.size() > limit) {
        out += "...";
    }
    return out;
}

bool uidMatchesPackage(uint64_t uid, uint64_t pkgUid) {
    if (pkgUid < kMinAppUid || uid < kMinAppUid) {
        return false;
    }
    return uid == pkgUid || (uid % kPerUserUidRange) == pkgUid;
}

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

QByteArray adbRequest(const QByteArray& service) {
    return QByteArray::number(service.size(), 16).rightJustified(4, '0') +
           service;
}

// 只有 enqueue 从界面线程调用。套接字、握手、校验、读写和退避都在工作线程。
class ImeWorker final : public QObject {
public:
    using Notify = std::function<void(State, unsigned, uint64_t)>;

    ImeWorker(int console, int server, Notify notify)
        : mTransport("host:transport:emulator-" + QByteArray::number(console)),
          mServer(server),
          mNotify(std::move(notify)) {
        mSocket.setProxy(QNetworkProxy::NoProxy);
        mSocket.setReadBufferSize(kMaxPayload + 4);
        mVerifySocket.setProxy(QNetworkProxy::NoProxy);
        mVerifySocket.setReadBufferSize(kMaxVerifyOutput);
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

        connect(&mVerifySocket, &QTcpSocket::connected, this, [this] {
            if (mStage != Stage::Verify ||
                mVerifyStage != VerifyStage::Transport) {
                return;
            }
            const auto bytes = adbRequest(mTransport);
            if (mVerifySocket.write(bytes) != bytes.size()) {
                failVerify("发送校验传输请求失败");
            }
        });
        connect(&mVerifySocket, &QTcpSocket::errorOccurred, this,
                [this](QAbstractSocket::SocketError error) {
                    if (mStage != Stage::Verify ||
                        mVerifyStage == VerifyStage::Idle) {
                        return;
                    }
                    if (error == QAbstractSocket::RemoteHostClosedError &&
                        mVerifyStage == VerifyStage::Output) {
                        return;
                    }
                    failVerify("校验连接出错");
                });
        connect(&mVerifySocket, &QTcpSocket::readyRead, this,
                &ImeWorker::receiveVerify);
        connect(&mVerifySocket, &QTcpSocket::disconnected, this,
                &ImeWorker::finishVerify);
    }

    ~ImeWorker() override {
        mVerifySocket.disconnect(this);
        mVerifySocket.abort();
        mSocket.disconnect(this);
        mSocket.abort();
    }

    void start() {
        mStage = Stage::Transport;
        mPendingVersion = 0;
        mReceivedFocus = false;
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
    enum class Stage { Retry, Transport, Service, Version, Verify, Ready };
    enum class VerifyStage { Idle, Transport, Service, Output };

    void stopVerifySocket() {
        mVerifyStage = VerifyStage::Idle;
        mVerifyOutput.clear();
        mVerifySocket.abort();
    }

    void failVerify(const std::string& reason) {
        if (mStage != Stage::Verify) {
            return;
        }
        if (mLastVerifyWarning != reason || mRetryMs == kFirstRetryMs) {
            mLastVerifyWarning = reason;
            qWarning("modavd_ime: 拒绝未通过校验的对端（%s），不发送输入",
                     reason.c_str());
        }
        retry();
    }

    void startVerify(uint32_t version) {
        mPendingVersion = version;
        mStage = Stage::Verify;
        mVerifyStage = VerifyStage::Transport;
        mVerifyOutput.clear();
        mReadTimeout.start(kTimeoutMs);
        mVerifySocket.abort();
        mVerifySocket.connectToHost(QHostAddress::LocalHost, mServer);
    }

    void receiveVerify() {
        if (mStage != Stage::Verify || mVerifyStage == VerifyStage::Idle) {
            return;
        }
        if (mVerifyStage == VerifyStage::Transport ||
            mVerifyStage == VerifyStage::Service) {
            while (mVerifyStage == VerifyStage::Transport ||
                   mVerifyStage == VerifyStage::Service) {
                if (mVerifySocket.bytesAvailable() < 4) {
                    return;
                }
                if (mVerifySocket.read(4) != "OKAY") {
                    failVerify("adb 校验通道返回失败");
                    return;
                }
                if (mVerifyStage == VerifyStage::Transport) {
                    mVerifyStage = VerifyStage::Service;
                    const auto bytes = adbRequest(peerVerifyService());
                    if (mVerifySocket.write(bytes) != bytes.size()) {
                        failVerify("发送校验命令失败");
                        return;
                    }
                } else {
                    mVerifyStage = VerifyStage::Output;
                }
            }
        }
        if (mVerifyStage == VerifyStage::Output &&
            mVerifySocket.bytesAvailable() > 0) {
            const auto chunk = mVerifySocket.readAll();
            if (mVerifyOutput.size() + chunk.size() > kMaxVerifyOutput) {
                failVerify("校验输出超出上限");
                return;
            }
            mVerifyOutput.append(chunk);
        }
    }

    void finishVerify() {
        if (mStage != Stage::Verify || mVerifyStage == VerifyStage::Idle) {
            return;
        }
        receiveVerify();
        if (mStage != Stage::Verify) {
            return;
        }
        if (mVerifyStage != VerifyStage::Output) {
            failVerify("校验通道提前断开");
            return;
        }
        const std::string output(mVerifyOutput.constData(),
                                 static_cast<size_t>(mVerifyOutput.size()));
        stopVerifySocket();

        const auto verdict = verifyModavdImePeerOutput(output);
        if (!verdict.ok) {
            failVerify(verdict.reason);
            return;
        }

        const auto reply = frame('V', le32(1));
        if (mSocket.write(reply) != reply.size()) {
            retry();
            return;
        }
        mStage = Stage::Ready;
        mReceivedFocus = false;
        mReadTimeout.start(kTimeoutMs);
        mState.connected = true;
        mState.version = mPendingVersion;
        mLastVerifyWarning.clear();
        qDebug("modavd_ime: 对端校验通过（org.modavd.ime），v1 握手完成");
        mNotify(mState, HostImeTransport::kConnectionChanged, mEpoch);
        if (mSocket.bytesAvailable() > 0) {
            receive();
        }
    }

    void retry() {
        if (mStage == Stage::Retry) {
            return;
        }
        if (mStage == Stage::Verify && mLastVerifyWarning.empty()) {
            mLastVerifyWarning = "校验超时或连接中断";
            qWarning("modavd_ime: 无法完成对端校验（%s），不发送输入",
                     mLastVerifyWarning.c_str());
        } else if (mRetryMs == kFirstRetryMs) {
            qDebug("modavd_ime: 连接失败或中断，阶段 %d，将退避重试",
                   int(mStage));
        }
        mStage = Stage::Retry;
        mPendingVersion = 0;
        mReceivedFocus = false;
        mReadTimeout.stop();
        mWriteTimeout.stop();
        stopVerifySocket();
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
        const auto bytes = adbRequest(service);
        if (mSocket.write(bytes) != bytes.size()) {
            retry();
        }
    }

    void receive() {
        if (mStage == Stage::Verify) {
            return;
        }
        while (mStage != Stage::Retry && mStage != Stage::Verify &&
               mSocket.bytesAvailable() >= 4) {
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
            if (mStage == Stage::Ready && mReceivedFocus) {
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
            // 对端已 accept 并发出 V 帧；确认 @modavd_ime 归属 org.modavd.ime
            // 后再回复 V 进入 Ready，不向未验明身份的对端发送任何数据。
            startVerify(version);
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
    QTcpSocket mVerifySocket{this};
    QTimer mReadTimeout{this};
    QTimer mWriteTimeout{this};
    Stage mStage = Stage::Retry;
    VerifyStage mVerifyStage = VerifyStage::Idle;
    QByteArray mVerifyOutput;
    uint32_t mPendingVersion = 0;
    std::string mLastVerifyWarning;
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

PeerVerificationResult verifyModavdImePeerOutput(const std::string& output) {
    struct OwnerRecord {
        uint64_t inode = 0;
        uint64_t pid = 0;
        uint64_t ruid = 0;
        uint64_t euid = 0;
        uint64_t suid = 0;
        uint64_t fsuid = 0;
        std::string cmd;
    };

    bool sawEnd = false;
    bool hasPkg = false;
    uint64_t pkgUid = 0;
    std::set<uint64_t> allInodes;
    std::set<uint64_t> connectedInodes;
    std::vector<OwnerRecord> owners;

    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (sawEnd) {
            return {false, "校验输出在结束标记后仍有额外内容"};
        }
        if (line == "END") {
            sawEnd = true;
            continue;
        }
        if (line.rfind("PKG ", 0) == 0) {
            std::istringstream iss(line.substr(4));
            std::string uidStr, extra;
            uint64_t uid = 0;
            if (!(iss >> uidStr) || (iss >> extra) ||
                !parseUint64(uidStr, &uid) || uid < kMinAppUid ||
                uid >= kPerUserUidRange) {
                return {false, "packages.list 中的 org.modavd.ime UID 无效"};
            }
            if (hasPkg && pkgUid != uid) {
                return {false, "packages.list 中存在冲突的 org.modavd.ime UID"};
            }
            hasPkg = true;
            pkgUid = uid;
            continue;
        }
        if (line.rfind("SOCK ", 0) == 0) {
            std::istringstream iss(line.substr(5));
            std::string state, inoStr, extra;
            uint64_t ino = 0;
            if (!(iss >> state >> inoStr) || (iss >> extra) ||
                state.size() != 2 || !parseUint64(inoStr, &ino) || ino == 0) {
                return {false, "无法解析 /proc/net/unix 中的套接字项"};
            }
            allInodes.insert(ino);
            if (state == "03") {
                connectedInodes.insert(ino);
            }
            continue;
        }
        if (line.rfind("OWNER ", 0) == 0) {
            const std::string_view rest = std::string_view(line).substr(6);
            size_t pos = 0;
            uint64_t fields[6] = {};
            for (int i = 0; i < 6; ++i) {
                while (pos < rest.size() && rest[pos] == ' ') {
                    ++pos;
                }
                const size_t start = pos;
                while (pos < rest.size() && rest[pos] != ' ') {
                    ++pos;
                }
                if (start == pos ||
                    !parseUint64(rest.substr(start, pos - start), &fields[i])) {
                    return {false, "无法解析套接字持有进程的身份信息"};
                }
            }
            if (fields[0] == 0 || fields[1] == 0) {
                return {false, "套接字持有进程的 inode 或 PID 无效"};
            }
            std::string cmd;
            if (pos < rest.size() && rest[pos] == ' ') {
                cmd.assign(rest.substr(pos + 1));
            }
            owners.push_back(OwnerRecord{
                    fields[0], fields[1], fields[2], fields[3], fields[4],
                    fields[5], std::move(cmd)});
            continue;
        }
        return {false, "校验命令输出了未预期的内容（可能缺少 root 权限）"};
    }

    if (!sawEnd) {
        return {false, "校验命令未正常结束（可能缺少 root 权限）"};
    }
    if (!hasPkg) {
        return {false, "未在 packages.list 中找到 org.modavd.ime"};
    }
    if (connectedInodes.empty()) {
        return {false, "未在 /proc/net/unix 中找到已连接的 @modavd_ime 套接字"};
    }

    std::set<uint64_t> ownedInodes;
    for (const auto& owner : owners) {
        if (allInodes.find(owner.inode) == allInodes.end()) {
            return {false, "持有进程记录与 @modavd_ime 套接字列表不一致"};
        }
        const bool sameUids = owner.ruid == owner.euid &&
                              owner.ruid == owner.suid &&
                              owner.ruid == owner.fsuid;
        if (!sameUids || !uidMatchesPackage(owner.ruid, pkgUid) ||
            owner.cmd != kExpectedImePackage) {
            return {false,
                    "持有进程不是 org.modavd.ime（pid=" +
                            std::to_string(owner.pid) +
                            ", uid=" + std::to_string(owner.ruid) + ", cmd=" +
                            sanitizeForLog(owner.cmd) + "）"};
        }
        ownedInodes.insert(owner.inode);
    }

    for (const uint64_t ino : allInodes) {
        if (ownedInodes.find(ino) == ownedInodes.end()) {
            return {false, "存在无法确认归属的 @modavd_ime 套接字（inode=" +
                                   std::to_string(ino) + "）"};
        }
    }
    return {true, {}};
}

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

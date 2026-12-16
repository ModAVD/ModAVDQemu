// Copyright 2026 qiyinxi
// SPDX-License-Identifier: Apache-2.0

#include "ime_agent.h"

#include <gtest/gtest.h>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QTimer>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

namespace android::fishtank {
namespace {

const QByteArray kHello = QByteArray::fromHex("05000000 56 01000000");
const QByteArray kFocus =
        QByteArray::fromHex("0a000000 46 01 01000200 06000012");
const QByteArray kCursor =
        QByteArray::fromHex("11000000 52 ffffffff 02000000 04030201 00000080");
const QByteArray kValidPeerProbe =
        "PKG 10235\r\n"
        "SOCK 01 12698\r\n"
        "SOCK 03 12699\r\n"
        "OWNER 12698 1343 10235 10235 10235 10235 org.modavd.ime\r\n"
        "OWNER 12699 1343 10235 10235 10235 10235 org.modavd.ime\r\n"
        "END\r\n";
const QByteArray kHijackedPeerProbe =
        "PKG 10235\r\n"
        "SOCK 01 20001\r\n"
        "SOCK 03 20002\r\n"
        "OWNER 20001 4040 10299 10299 10299 10299 com.evil.ime\r\n"
        "OWNER 20002 4040 10299 10299 10299 10299 com.evil.ime\r\n"
        "END\r\n";
const QByteArray kMixedToctouPeerProbe =
        "PKG 10235\r\n"
        "SOCK 01 12698\r\n"
        "SOCK 03 20002\r\n"
        "OWNER 12698 1343 10235 10235 10235 10235 org.modavd.ime\r\n"
        "OWNER 20002 4040 10299 10299 10299 10299 com.evil.ime\r\n"
        "END\r\n";

template <class Predicate>
bool waitFor(Predicate ready, int timeoutMs = 3000) {
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return ready();
}

class ImeAgentTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        static int argc = 1;
        static char name[] = "ime-test";
        static char* argv[] = {name, nullptr};
        static QCoreApplication app(argc, argv);
    }

    void SetUp() override {
        ASSERT_TRUE(server.listen(QHostAddress::LocalHost, 0));
        port = std::to_string(server.serverPort());
    }

    void start() {
        agent = createImeAgent("5554", "5554", port);
        ASSERT_NE(nullptr, agent);
        agent->subscribe(
                [this](const HostImeTransport::State& state, unsigned) {
                    EXPECT_EQ(QCoreApplication::instance()->thread(),
                              QThread::currentThread());
                    ++callbacks;
                    if (!state.connected) {
                        ++disconnects;
                    }
                    agent->setTextMode(state.connected && state.active);
                });
    }

    void expectBytesOn(QTcpSocket* socket, const QByteArray& bytes) {
        ASSERT_TRUE(waitFor(
                [&] { return socket->bytesAvailable() >= bytes.size(); }));
        EXPECT_EQ(bytes, socket->read(bytes.size()));
    }

    void expectBytes(const QByteArray& bytes) {
        expectBytesOn(peer, bytes);
    }

    void acceptTransport() {
        ASSERT_TRUE(waitFor([&] { return server.hasPendingConnections(); }));
        peer = server.nextPendingConnection();
        ASSERT_NE(nullptr, peer);
        ASSERT_NO_FATAL_FAILURE(
                expectBytes("001chost:transport:emulator-5554"));
    }

    void openService() {
        ASSERT_NO_FATAL_FAILURE(acceptTransport());
        peer->write("OKAY");
        ASSERT_NO_FATAL_FAILURE(expectBytes("0018localabstract:modavd_ime"));
    }

    QTcpSocket* acceptVerifyShell() {
        EXPECT_TRUE(waitFor([&] { return server.hasPendingConnections(); }));
        QTcpSocket* verifyPeer = server.nextPendingConnection();
        EXPECT_NE(nullptr, verifyPeer);
        if (!verifyPeer) {
            return nullptr;
        }
        expectBytesOn(verifyPeer, "001chost:transport:emulator-5554");
        verifyPeer->write("OKAY");
        verifyPeer->flush();
        EXPECT_TRUE(waitFor([&] { return verifyPeer->bytesAvailable() >= 4; }));
        bool ok = false;
        const int len = verifyPeer->read(4).toInt(&ok, 16);
        EXPECT_TRUE(ok);
        EXPECT_GT(len, 6);
        EXPECT_TRUE(
                waitFor([&] { return verifyPeer->bytesAvailable() >= len; }));
        const QByteArray cmd = verifyPeer->read(len);
        EXPECT_TRUE(cmd.startsWith("shell:"));
        return verifyPeer;
    }

    void answerVerify(const QByteArray& probeOutput, bool okService = true) {
        QTcpSocket* verifyPeer = acceptVerifyShell();
        ASSERT_NE(nullptr, verifyPeer);
        if (!okService) {
            verifyPeer->write("FAIL0004deny");
            verifyPeer->flush();
            verifyPeer->disconnectFromHost();
            return;
        }
        verifyPeer->write("OKAY" + probeOutput);
        verifyPeer->flush();
        verifyPeer->disconnectFromHost();
    }

    void handshake() {
        ASSERT_NO_FATAL_FAILURE(openService());
        peer->write("OKAY" + kHello.left(2));
        peer->flush();
        EXPECT_FALSE(agent->getState().connected);
        peer->write(kHello.mid(2));
        peer->flush();
        ASSERT_NO_FATAL_FAILURE(answerVerify(kValidPeerProbe));
        ASSERT_NO_FATAL_FAILURE(expectBytes(kHello));
        peer->write(kFocus + kCursor);
        ASSERT_TRUE(waitFor([&] { return agent->getState().hasCursor; }));
        ASSERT_TRUE(agent->getState().textMode);
    }

    QTcpServer server;
    QTcpSocket* peer = nullptr;
    std::string port;
    int callbacks = 0;
    int disconnects = 0;
    std::unique_ptr<HostImeTransport> agent;
};

TEST_F(ImeAgentTest, RequiresMatchingSerialAndPrivatePort) {
    EXPECT_FALSE(createImeAgent("5554", "5556", port));
    EXPECT_FALSE(createImeAgent("5554", "", port));
    EXPECT_FALSE(createImeAgent("default", "default", port));
    EXPECT_FALSE(createImeAgent("0", "0", port));
    for (const auto* invalid : {"", "0", "5037", "65536", "123x", "-1"}) {
        EXPECT_FALSE(createImeAgent("5554", "5554", invalid));
    }
    EXPECT_FALSE(server.hasPendingConnections());
}

TEST_F(ImeAgentTest, AdbFailureAndBackoffLeaveUiResponsive) {
    QElapsedTimer timer;
    timer.start();
    ASSERT_NO_FATAL_FAILURE(start());
    EXPECT_LT(timer.elapsed(), 1000);
    ASSERT_NO_FATAL_FAILURE(acceptTransport());
    peer->write("FAIL0004test");
    ASSERT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
    bool tick = false;
    QTimer::singleShot(10, &server, [&] { tick = true; });
    ASSERT_TRUE(waitFor([&] { return tick; }, 300));
    EXPECT_FALSE(server.hasPendingConnections());
    ASSERT_NO_FATAL_FAILURE(openService());
    peer->write("FAIL");
    ASSERT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
    EXPECT_EQ(0, callbacks);
}

TEST_F(ImeAgentTest, FocusCursorAndFrameOrder) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());
    const auto state = agent->getState();
    EXPECT_EQ(1u, state.version);
    EXPECT_EQ(0x20001u, state.inputType);
    EXPECT_EQ(0x12000006u, state.imeOptions);
    EXPECT_EQ(-1, state.cursorLeft);
    EXPECT_EQ(2, state.cursorTop);
    EXPECT_EQ(0x01020304, state.cursorRight);
    EXPECT_EQ(INT32_MIN, state.cursorBottom);

    ASSERT_TRUE(agent->sendPreedit(2, "ab"));
    ASSERT_TRUE(agent->sendCommit("\xe4\xbd\xa0\xf0\x9f\x98\x80"));
    ASSERT_TRUE(agent->sendPreedit(-1, "ab"));
    ASSERT_TRUE(agent->sendPreedit(-1, ""));
    ASSERT_TRUE(agent->sendFinishComposing());
    ASSERT_TRUE(agent->sendKey(29, 0x1001, 2));
    ASSERT_TRUE(agent->sendDelete(2, 3));
    ASSERT_NO_FATAL_FAILURE(
            expectBytes(QByteArray::fromHex("07000000 50 02000000 6162"
                                            "08000000 43 e4bda0 f09f9880"
                                            "07000000 50 ffffffff 6162"
                                            "05000000 50 ffffffff"
                                            "01000000 45"
                                            "0a000000 4b 1d000000 01100000 02"
                                            "09000000 44 02000000 03000000")));

    peer->write(QByteArray::fromHex("0a000000 46 00 00000000 00000000"));
    ASSERT_TRUE(waitFor([&] { return !agent->getState().textMode; }));
    EXPECT_FALSE(agent->getState().hasCursor);
    EXPECT_FALSE(agent->sendCommit("inactive"));
}

TEST_F(ImeAgentTest, DisconnectDropsPreviousInputEvenWithUiStalled) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());
    ASSERT_TRUE(agent->sendCommit(std::string(900000, 'x')));
    peer->abort();
    // 主线程不泵事件，断线通知仍在排队，工作线程已经开始下一次连接。
    ASSERT_TRUE(server.waitForNewConnection(3000));
    ASSERT_TRUE(agent->getState().active);
    EXPECT_FALSE(agent->sendCommit("stale"));
    ASSERT_NO_FATAL_FAILURE(handshake());
    EXPECT_EQ(1, disconnects);
    ASSERT_TRUE(agent->sendCommit("new"));
    ASSERT_NO_FATAL_FAILURE(
            expectBytes(QByteArray::fromHex("04000000 43 6e6577")));
}

TEST_F(ImeAgentTest, NewWindowReceivesCurrentState) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());
    agent.reset();
    ASSERT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());
    agent->setTextMode(false);
    EXPECT_FALSE(agent->sendKey(29, 0, 2));
    agent->setTextMode(true);
    for (int i = 0; i < 10; ++i) {
        ASSERT_TRUE(agent->sendCommit("a"));
        ASSERT_NO_FATAL_FAILURE(
                expectBytes(QByteArray::fromHex("02000000 43 61")));
    }
}

TEST_F(ImeAgentTest, DestroyStopsConnectionAndCallbacks) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());
    const int count = callbacks;
    agent->unsubscribe();
    peer->write(kFocus);
    peer->flush();
    ASSERT_TRUE(waitFor([&] { return !agent->getState().hasCursor; }));
    EXPECT_EQ(count, callbacks);
    agent.reset();
    ASSERT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
    EXPECT_EQ(count, callbacks);
    EXPECT_FALSE(waitFor([&] { return server.hasPendingConnections(); }, 750));
}

TEST_F(ImeAgentTest, CloseDoesNotWaitForStalledAdb) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(acceptTransport());
    QElapsedTimer timer;
    timer.start();
    agent.reset();
    EXPECT_LT(timer.elapsed(), 1000);
    EXPECT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
}

TEST_F(ImeAgentTest, RejectsBadVersionAndInvalidLength) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(openService());
    peer->write("OKAY" + QByteArray::fromHex("05000000 56 00000000"));
    ASSERT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
    EXPECT_EQ(0, callbacks);
    ASSERT_NO_FATAL_FAILURE(handshake());
    peer->write(QByteArray::fromHex("01000100"));
    ASSERT_TRUE(waitFor([&] { return disconnects == 1; }));
    EXPECT_FALSE(agent->getState().textMode);
    EXPECT_FALSE(agent->getState().hasCursor);
}

TEST_F(ImeAgentTest, PartialFrameTimesOut) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());
    peer->write(kFocus.left(1));
    ASSERT_TRUE(waitFor([&] { return disconnects == 1; }, 7000));
    EXPECT_FALSE(agent->getState().connected);
}

TEST_F(ImeAgentTest, BoundedQueueAndUtf8Boundary) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());
    EXPECT_FALSE(agent->sendPreedit(0, std::string(65532, 'a')));
    EXPECT_FALSE(agent->sendCommit(std::string(1024 * 1024, 'b')));
    EXPECT_FALSE(agent->sendKey(0, 0, 3));
    EXPECT_FALSE(agent->sendDelete(-1, 2));
    const std::string prefix(65534, 'c');
    ASSERT_TRUE(agent->sendCommit(prefix + "\xf0\x9f\x98\x80"));
    ASSERT_NO_FATAL_FAILURE(
            expectBytes(QByteArray::fromHex("ffff0000 43") +
                        QByteArray::fromStdString(prefix) +
                        QByteArray::fromHex("05000000 43 f09f9880")));
}

TEST(ImePeerVerifyTest, ParserAcceptsOnlyLegitimateModavdImeOwners) {
    // 正常单用户与多用户 UID。
    EXPECT_TRUE(verifyModavdImePeerOutput(kValidPeerProbe.toStdString()).ok);
    EXPECT_TRUE(verifyModavdImePeerOutput(
                        "PKG 10235\n"
                        "SOCK 01 10\n"
                        "SOCK 03 11\n"
                        "OWNER 10 99 110235 110235 110235 110235 org.modavd.ime\n"
                        "OWNER 11 99 110235 110235 110235 110235 org.modavd.ime\n"
                        "END\n")
                        .ok);

    // 另一应用抢先监听与接入。
    auto hijacked = verifyModavdImePeerOutput(kHijackedPeerProbe.toStdString());
    EXPECT_FALSE(hijacked.ok);
    EXPECT_NE(hijacked.reason.find("com.evil.ime"), std::string::npos);

    // TOCTOU：攻击者接住连接后关闭监听，真输入法随后重新监听。
    EXPECT_FALSE(verifyModavdImePeerOutput(kMixedToctouPeerProbe.toStdString())
                         .ok);

    // 伪造 cmdline 但 UID 不匹配。
    EXPECT_FALSE(verifyModavdImePeerOutput(
                         "PKG 10235\n"
                         "SOCK 03 11\n"
                         "OWNER 11 99 10299 10299 10299 10299 org.modavd.ime\n"
                         "END\n")
                         .ok);

    // shell (2000) 或 root (0) 监听。
    EXPECT_FALSE(verifyModavdImePeerOutput(
                         "PKG 10235\n"
                         "SOCK 03 11\n"
                         "OWNER 11 99 2000 2000 2000 2000 sh\n"
                         "END\n")
                         .ok);

    // 缺少已连接套接字（03）、存在未认领 inode、缺少 PKG、缺少 END、额外输出。
    EXPECT_FALSE(verifyModavdImePeerOutput(
                         "PKG 10235\n"
                         "SOCK 01 10\n"
                         "OWNER 10 99 10235 10235 10235 10235 org.modavd.ime\n"
                         "END\n")
                         .ok);
    EXPECT_FALSE(verifyModavdImePeerOutput(
                         "PKG 10235\n"
                         "SOCK 01 10\n"
                         "SOCK 03 11\n"
                         "OWNER 10 99 10235 10235 10235 10235 org.modavd.ime\n"
                         "END\n")
                         .ok);
    EXPECT_FALSE(verifyModavdImePeerOutput(
                         "SOCK 03 11\n"
                         "OWNER 11 99 10235 10235 10235 10235 org.modavd.ime\n"
                         "END\n")
                         .ok);
    EXPECT_FALSE(verifyModavdImePeerOutput(
                         "PKG 10235\n"
                         "SOCK 03 11\n"
                         "OWNER 11 99 10235 10235 10235 10235 org.modavd.ime\n")
                         .ok);
    EXPECT_FALSE(verifyModavdImePeerOutput("su: not found\n").ok);
    EXPECT_FALSE(verifyModavdImePeerOutput("").ok);

    // 恶意 cmdline 中的控制字符会被清洗。
    auto ctrl = verifyModavdImePeerOutput(
            "PKG 10235\n"
            "SOCK 03 11\n"
            "OWNER 11 99 10299 10299 10299 10299 evil\x1b[31mapp\n"
            "END\n");
    EXPECT_FALSE(ctrl.ok);
    EXPECT_EQ(ctrl.reason.find('\x1b'), std::string::npos);
}

TEST_F(ImeAgentTest, RejectsHijackedListenerAndLogsWithoutSendingInput) {
    static std::vector<std::string> warnings;
    warnings.clear();
    const auto prevHandler = qInstallMessageHandler(
            [](QtMsgType type, const QMessageLogContext&, const QString& msg) {
                if (type == QtWarningMsg) {
                    warnings.push_back(msg.toStdString());
                }
            });

    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(openService());
    // 攻击者抢先监听并发来合法的 V 与 F 帧。
    peer->write("OKAY" + kHello + kFocus);
    peer->flush();
    ASSERT_NO_FATAL_FAILURE(answerVerify(kHijackedPeerProbe));
    ASSERT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
    // 未向攻击者回复 V 帧或发送任何输入，也不进入已连接状态。
    EXPECT_EQ(0, peer->bytesAvailable());
    EXPECT_EQ(0, callbacks);
    EXPECT_FALSE(agent->getState().connected);
    EXPECT_FALSE(agent->sendCommit("secret"));

    bool logged = false;
    for (const auto& w : warnings) {
        if (w.find("modavd_ime:") != std::string::npos &&
            w.find("com.evil.ime") != std::string::npos) {
            logged = true;
            break;
        }
    }
    EXPECT_TRUE(logged);
    qInstallMessageHandler(prevHandler);

    // 退避重试后若真正输入法恢复监听，应能正常完成握手并送字。
    ASSERT_NO_FATAL_FAILURE(handshake());
    ASSERT_TRUE(agent->sendCommit("ok"));
    ASSERT_NO_FATAL_FAILURE(
            expectBytes(QByteArray::fromHex("03000000 43 6f6b")));
}

TEST_F(ImeAgentTest, RejectsMixedOwnerToctouAndVerifyFailure) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(openService());
    peer->write("OKAY" + kHello);
    peer->flush();
    ASSERT_NO_FATAL_FAILURE(answerVerify(kMixedToctouPeerProbe));
    ASSERT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
    EXPECT_EQ(0, peer->bytesAvailable());
    EXPECT_EQ(0, callbacks);

    // 校验通道被拒绝（FAIL）时同样按失败关闭。
    ASSERT_NO_FATAL_FAILURE(openService());
    peer->write("OKAY" + kHello);
    peer->flush();
    ASSERT_NO_FATAL_FAILURE(answerVerify({}, /*okService=*/false));
    ASSERT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState;
    }));
    EXPECT_EQ(0, peer->bytesAvailable());
    EXPECT_EQ(0, callbacks);
}

TEST_F(ImeAgentTest, BuffersFocusFramesDuringVerification) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(openService());
    // V、F、R 连续到达时，校验完成前不会先通知 UI 或回发 V。
    peer->write("OKAY" + kHello + kFocus + kCursor);
    peer->flush();
    QTcpSocket* verifyPeer = acceptVerifyShell();
    ASSERT_NE(nullptr, verifyPeer);
    EXPECT_FALSE(agent->getState().connected);
    EXPECT_EQ(0, callbacks);
    EXPECT_EQ(0, peer->bytesAvailable());

    verifyPeer->write("OKAY" + kValidPeerProbe);
    verifyPeer->flush();
    verifyPeer->disconnectFromHost();

    ASSERT_NO_FATAL_FAILURE(expectBytes(kHello));
    ASSERT_TRUE(waitFor([&] { return agent->getState().hasCursor; }));
    EXPECT_TRUE(agent->getState().connected);
    EXPECT_TRUE(agent->getState().textMode);
}

TEST_F(ImeAgentTest, CloseDuringVerificationDoesNotHang) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(openService());
    peer->write("OKAY" + kHello);
    peer->flush();
    QTcpSocket* verifyPeer = acceptVerifyShell();
    ASSERT_NE(nullptr, verifyPeer);
    QElapsedTimer timer;
    timer.start();
    agent.reset();
    EXPECT_LT(timer.elapsed(), 1000);
    EXPECT_TRUE(waitFor([&] {
        return peer->state() == QAbstractSocket::UnconnectedState &&
               verifyPeer->state() == QAbstractSocket::UnconnectedState;
    }));
}

TEST_F(ImeAgentTest, PeerDisconnectDuringVerificationRetriesCleanly) {
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(openService());
    peer->write("OKAY" + kHello);
    peer->flush();
    QTcpSocket* verifyPeer = acceptVerifyShell();
    ASSERT_NE(nullptr, verifyPeer);
    peer->abort();
    ASSERT_TRUE(waitFor([&] {
        return verifyPeer->state() == QAbstractSocket::UnconnectedState;
    }));
    EXPECT_EQ(0, callbacks);
    ASSERT_NO_FATAL_FAILURE(handshake());
}

TEST_F(ImeAgentTest, ReconnectVerifyTimeoutReleasesBothSocketsAndRetries) {
    // 已有焦点的正常会话断线重连后，若校验迟迟未结束，宿主必须按时释放两条连接
    // 并重试，且校验未通过期间绝不回发 V 帧或发送输入。
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());
    ASSERT_TRUE(agent->getState().textMode);

    peer->abort();
    ASSERT_TRUE(waitFor([&] { return disconnects == 1; }));
    const int callbacksBefore = callbacks;

    ASSERT_NO_FATAL_FAILURE(openService());
    peer->write("OKAY" + kHello);
    peer->flush();
    QTcpSocket* verifyPeer = acceptVerifyShell();
    ASSERT_NE(nullptr, verifyPeer);
    verifyPeer->write("OKAY");
    verifyPeer->flush();

    EXPECT_FALSE(agent->getState().connected);
    EXPECT_FALSE(agent->sendCommit("blocked"));

    ASSERT_TRUE(waitFor(
            [&] {
                return peer->state() == QAbstractSocket::UnconnectedState &&
                       verifyPeer->state() == QAbstractSocket::UnconnectedState;
            },
            7000));
    EXPECT_EQ(0, peer->bytesAvailable());
    EXPECT_EQ(callbacksBefore, callbacks);
    EXPECT_FALSE(agent->getState().connected);
    EXPECT_FALSE(agent->sendCommit("still-blocked"));

    ASSERT_NO_FATAL_FAILURE(handshake());
    ASSERT_TRUE(agent->sendCommit("ok"));
    ASSERT_NO_FATAL_FAILURE(
            expectBytes(QByteArray::fromHex("03000000 43 6f6b")));
}

TEST_F(ImeAgentTest, ReconnectFocusTimeoutRetriesAfterSuccessfulVerify) {
    // 已有焦点的正常会话断线重连并校验成功后，若新的首帧焦点迟迟未到，
    // 宿主必须按时断开并重试，不能沿用上一轮的焦点标志停掉超时。
    ASSERT_NO_FATAL_FAILURE(start());
    ASSERT_NO_FATAL_FAILURE(handshake());

    peer->abort();
    ASSERT_TRUE(waitFor([&] { return disconnects == 1; }));

    ASSERT_NO_FATAL_FAILURE(openService());
    peer->write("OKAY" + kHello);
    peer->flush();
    ASSERT_NO_FATAL_FAILURE(answerVerify(kValidPeerProbe));
    ASSERT_NO_FATAL_FAILURE(expectBytes(kHello));
    ASSERT_TRUE(waitFor([&] { return agent->getState().connected; }));
    EXPECT_FALSE(agent->getState().active);
    EXPECT_FALSE(agent->sendCommit("no-focus"));

    ASSERT_TRUE(waitFor(
            [&] {
                return peer->state() == QAbstractSocket::UnconnectedState &&
                       disconnects == 2;
            },
            7000));
    EXPECT_FALSE(agent->getState().connected);

    ASSERT_NO_FATAL_FAILURE(handshake());
    ASSERT_TRUE(agent->sendCommit("ok"));
    ASSERT_NO_FATAL_FAILURE(
            expectBytes(QByteArray::fromHex("03000000 43 6f6b")));
}

}  // namespace
}  // namespace android::fishtank

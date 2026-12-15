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

    void expectBytes(const QByteArray& bytes) {
        ASSERT_TRUE(waitFor(
                [&] { return peer->bytesAvailable() >= bytes.size(); }));
        EXPECT_EQ(bytes, peer->read(bytes.size()));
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

    void handshake() {
        ASSERT_NO_FATAL_FAILURE(openService());
        peer->write("OKAY" + kHello.left(2));
        peer->flush();
        EXPECT_FALSE(agent->getState().connected);
        peer->write(kHello.mid(2));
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

}  // namespace
}  // namespace android::fishtank

// C:\Users\tuan\Desktop\AeroDes\src\common\net.hpp
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "common/crypto.hpp"
#include "common/protocol.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace aerodes {

uint64_t nowMicros();

class WsaScope {
public:
    WsaScope();
    ~WsaScope();
    bool ok() const { return ok_; }

private:
    bool ok_ = false;
};

class SocketGuard {
public:
    SocketGuard() = default;
    explicit SocketGuard(SOCKET s) : sock_(s) {}
    ~SocketGuard() { close(); }

    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;

    SocketGuard(SocketGuard&& other) noexcept : sock_(other.sock_) {
        other.sock_ = INVALID_SOCKET;
    }
    SocketGuard& operator=(SocketGuard&& other) noexcept {
        if (this != &other) {
            close();
            sock_ = other.sock_;
            other.sock_ = INVALID_SOCKET;
        }
        return *this;
    }

    SOCKET get() const { return sock_; }
    bool valid() const { return sock_ != INVALID_SOCKET; }

    void reset(SOCKET s = INVALID_SOCKET) {
        close();
        sock_ = s;
    }

    SOCKET release() {
        SOCKET s = sock_;
        sock_ = INVALID_SOCKET;
        return s;
    }

    void close() {
        if (sock_ != INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

private:
    SOCKET sock_ = INVALID_SOCKET;
};

bool configureTcpSocket(SOCKET s, int recvTimeoutMs = 15000, int sendTimeoutMs = 10000);
bool configureUdpSocket(SOCKET s, int recvTimeoutMs = 200);
SocketGuard createTcpListener(uint16_t port);
SocketGuard connectTcp(const std::string& host, uint16_t port, int timeoutMs = 8000);
SocketGuard createUdpBound(uint16_t port);
bool resolveAddress(const std::string& host, uint16_t port, sockaddr_storage& outAddr, int& outLen);
std::string formatPeerAddress(const sockaddr_storage& addr);

class TcpChannel {
public:
    TcpChannel() = default;
    explicit TcpChannel(SocketGuard sock);

    void attach(SocketGuard sock);
    void close();
    bool isOpen() const { return sock_.valid(); }
    SOCKET nativeHandle() const { return sock_.get(); }

    bool sendPlain(MsgType type, std::span<const uint8_t> payload);
    bool recvPlain(MsgType& outType, std::vector<uint8_t>& outPayload);

    bool enableEncryption(
        const Key256& sendKey,
        const Key256& recvKey,
        uint32_t sendPrefix,
        uint32_t recvPrefix);

    bool sendEncrypted(MsgType type, std::span<const uint8_t> payload);
    bool recvEncrypted(MsgType& outType, std::vector<uint8_t>& outPayload);

private:
    bool sendAll(const uint8_t* data, size_t len);
    bool recvAll(uint8_t* data, size_t len);

    SocketGuard sock_;
    std::mutex sendMutex_;
    std::mutex recvMutex_;
    AesGcmCipher sendCipher_;
    AesGcmCipher recvCipher_;
    uint32_t sendPrefix_ = 0;
    uint32_t recvPrefix_ = 0;
    uint64_t sendSeq_ = 1;
    uint64_t recvSeq_ = 1;
};

bool makeUdpHelloAuthTag(
    const Key256& udpKey,
    uint32_t sessionId,
    uint8_t outTag[32]);

class UdpVideoSender {
public:
    bool init(const Key256& udpKey, uint32_t sessionId);

    bool sendFrame(
        SOCKET udpSock,
        const sockaddr_storage& peerAddr,
        int peerAddrLen,
        const VideoFrameMeta& meta,
        std::span<const uint8_t> h264Data);

private:
    AesGcmCipher cipher_;
    uint32_t sessionId_ = 0;
    std::vector<uint8_t> plainBuf_;
    std::vector<uint8_t> cipherBuf_;
    std::vector<uint8_t> pktBuf_;
};

class UdpVideoReceiver {
public:
    bool init(const Key256& udpKey, uint32_t sessionId);
    void reset();

    // Feed a single received UDP datagram.
    // Returns true when a complete authenticated frame is ready in outMeta / outH264.
    // Sets outDroppedFrame = true if an older frame had to be discarded incomplete.
    bool pushDatagram(
        std::span<const uint8_t> datagram,
        VideoFrameMeta& outMeta,
        std::vector<uint8_t>& outH264,
        bool& outDroppedFrame);

private:
    struct FrameSlot {
        bool active = false;
        uint32_t frameId = 0;
        uint8_t flags = 0;
        uint16_t fragCount = 0;
        uint16_t receivedCount = 0;
        std::vector<uint8_t> receivedMask;
        std::vector<std::vector<uint8_t>> frags;
    };

    AesGcmCipher cipher_;
    uint32_t sessionId_ = 0;
    uint32_t lastDeliveredFrameId_ = 0;
    std::vector<FrameSlot> slots_;
    std::vector<uint8_t> reassembled_;
    std::vector<uint8_t> plain_;
};

} // namespace aerodes

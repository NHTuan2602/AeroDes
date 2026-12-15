// C:\Users\tuan\Desktop\AeroDes\src\common\net.cpp
#include "common/net.hpp"

#include <mswsock.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace aerodes {

uint64_t nowMicros() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

WsaScope::WsaScope() {
    WSADATA wsa{};
    ok_ = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
}

WsaScope::~WsaScope() {
    if (ok_) {
        WSACleanup();
    }
}

bool configureTcpSocket(SOCKET s, int recvTimeoutMs, int sendTimeoutMs) {
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    BOOL keepalive = TRUE;
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&keepalive), sizeof(keepalive));

    int bufSize = 4 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));

    DWORD rcvTo = static_cast<DWORD>(recvTimeoutMs);
    DWORD sndTo = static_cast<DWORD>(sendTimeoutMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTo), sizeof(rcvTo));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sndTo), sizeof(sndTo));
    return true;
}

bool configureUdpSocket(SOCKET s, int recvTimeoutMs) {
    int bufSize = 4 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));

    DWORD rcvTo = static_cast<DWORD>(recvTimeoutMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTo), sizeof(rcvTo));

    // Prevent Windows WSAECONNRESET (10054) on UDP recvfrom when peer port unreachable
    DWORD bytesReturned = 0;
    BOOL newBehavior = FALSE;
    WSAIoctl(
        s,
        SIO_UDP_CONNRESET,
        &newBehavior,
        sizeof(newBehavior),
        nullptr,
        0,
        &bytesReturned,
        nullptr,
        nullptr);
    return true;
}

SocketGuard createTcpListener(uint16_t port) {
    SocketGuard s(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (!s.valid()) {
        return {};
    }

    BOOL reuse = TRUE;
    setsockopt(s.get(), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(s.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        return {};
    }
    if (listen(s.get(), 4) != 0) {
        return {};
    }
    return s;
}

SocketGuard connectTcp(const std::string& host, uint16_t port, int timeoutMs) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* res = nullptr;
    std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return {};
    }

    SocketGuard sock;
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        SocketGuard s(socket(p->ai_family, p->ai_socktype, p->ai_protocol));
        if (!s.valid()) {
            continue;
        }

        u_long nonBlocking = 1;
        ioctlsocket(s.get(), FIONBIO, &nonBlocking);

        int r = connect(s.get(), p->ai_addr, static_cast<int>(p->ai_addrlen));
        bool connected = (r == 0);
        if (!connected && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(s.get(), &wfds);
            FD_SET(s.get(), &efds);

            timeval tv{};
            tv.tv_sec = timeoutMs / 1000;
            tv.tv_usec = (timeoutMs % 1000) * 1000;

            int sel = select(0, nullptr, &wfds, &efds, &tv);
            if (sel > 0 && FD_ISSET(s.get(), &wfds)) {
                int soErr = 0;
                int errLen = sizeof(soErr);
                if (getsockopt(s.get(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &errLen) == 0 && soErr == 0) {
                    connected = true;
                }
            }
        }

        nonBlocking = 0;
        ioctlsocket(s.get(), FIONBIO, &nonBlocking);

        if (connected) {
            configureTcpSocket(s.get());
            sock = std::move(s);
            break;
        }
    }

    freeaddrinfo(res);
    return sock;
}

SocketGuard createUdpBound(uint16_t port) {
    SocketGuard s(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (!s.valid()) {
        return {};
    }

    BOOL reuse = TRUE;
    setsockopt(s.get(), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(s.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        return {};
    }

    configureUdpSocket(s.get());
    return s;
}

bool resolveAddress(const std::string& host, uint16_t port, sockaddr_storage& outAddr, int& outLen) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;

    addrinfo* res = nullptr;
    std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return false;
    }

    std::memset(&outAddr, 0, sizeof(outAddr));
    std::memcpy(&outAddr, res->ai_addr, res->ai_addrlen);
    outLen = static_cast<int>(res->ai_addrlen);
    freeaddrinfo(res);
    return true;
}

std::string formatPeerAddress(const sockaddr_storage& addr) {
    char ip[INET6_ADDRSTRLEN] = {};
    uint16_t port = 0;
    if (addr.ss_family == AF_INET) {
        const auto* a4 = reinterpret_cast<const sockaddr_in*>(&addr);
        inet_ntop(AF_INET, &a4->sin_addr, ip, sizeof(ip));
        port = ntohs(a4->sin_port);
    } else if (addr.ss_family == AF_INET6) {
        const auto* a6 = reinterpret_cast<const sockaddr_in6*>(&addr);
        inet_ntop(AF_INET6, &a6->sin6_addr, ip, sizeof(ip));
        port = ntohs(a6->sin6_port);
    }
    return std::string(ip) + ":" + std::to_string(port);
}

TcpChannel::TcpChannel(SocketGuard sock) : sock_(std::move(sock)) {}

void TcpChannel::attach(SocketGuard sock) {
    std::scoped_lock lk(sendMutex_, recvMutex_);
    sock_ = std::move(sock);
    sendCipher_.reset();
    recvCipher_.reset();
    sendSeq_ = 1;
    recvSeq_ = 1;
}

void TcpChannel::close() {
    if (sock_.valid()) {
        shutdown(sock_.get(), SD_BOTH);
        sock_.close();
    }
}

bool TcpChannel::sendAll(const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int chunk = static_cast<int>(std::min<size_t>(len - sent, 1u << 20));
        int n = send(sock_.get(), reinterpret_cast<const char*>(data + sent), chunk, 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool TcpChannel::recvAll(uint8_t* data, size_t len) {
    size_t recvd = 0;
    while (recvd < len) {
        int chunk = static_cast<int>(std::min<size_t>(len - recvd, 1u << 20));
        int n = recv(sock_.get(), reinterpret_cast<char*>(data + recvd), chunk, 0);
        if (n <= 0) {
            return false;
        }
        recvd += static_cast<size_t>(n);
    }
    return true;
}

bool TcpChannel::sendPlain(MsgType type, std::span<const uint8_t> payload) {
    std::lock_guard<std::mutex> lk(sendMutex_);
    if (!sock_.valid() || payload.size() > kMaxPacketBytes) {
        return false;
    }
    uint8_t hdr[5];
    uint32_t len = static_cast<uint32_t>(payload.size());
    hdr[0] = static_cast<uint8_t>(type);
    std::memcpy(hdr + 1, &len, 4);
    if (!sendAll(hdr, sizeof(hdr))) {
        return false;
    }
    if (!payload.empty() && !sendAll(payload.data(), payload.size())) {
        return false;
    }
    return true;
}

bool TcpChannel::recvPlain(MsgType& outType, std::vector<uint8_t>& outPayload) {
    std::lock_guard<std::mutex> lk(recvMutex_);
    if (!sock_.valid()) {
        return false;
    }
    uint8_t hdr[5];
    if (!recvAll(hdr, sizeof(hdr))) {
        return false;
    }
    uint32_t len = 0;
    std::memcpy(&len, hdr + 1, 4);
    if (len > kMaxPacketBytes) {
        return false;
    }
    outType = static_cast<MsgType>(hdr[0]);
    outPayload.resize(len);
    if (len > 0 && !recvAll(outPayload.data(), len)) {
        return false;
    }
    return true;
}

bool TcpChannel::enableEncryption(
    const Key256& sendKey,
    const Key256& recvKey,
    uint32_t sendPrefix,
    uint32_t recvPrefix) {
    std::scoped_lock lk(sendMutex_, recvMutex_);
    sendPrefix_ = sendPrefix;
    recvPrefix_ = recvPrefix;
    sendSeq_ = 1;
    recvSeq_ = 1;
    return sendCipher_.init(sendKey) && recvCipher_.init(recvKey);
}

bool TcpChannel::sendEncrypted(MsgType type, std::span<const uint8_t> payload) {
    std::lock_guard<std::mutex> lk(sendMutex_);
    if (!sock_.valid() || !sendCipher_.isInitialized() || payload.size() > kMaxPacketBytes) {
        return false;
    }

    std::vector<uint8_t> plain(1 + payload.size());
    plain[0] = static_cast<uint8_t>(type);
    if (!payload.empty()) {
        std::memcpy(plain.data() + 1, payload.data(), payload.size());
    }

    const uint64_t seq = sendSeq_++;
    const Nonce96 nonce = AesGcmCipher::makeNonce(sendPrefix_, seq);

    uint8_t aad[8];
    std::memcpy(aad, &seq, 8);

    std::vector<uint8_t> cipher;
    if (!sendCipher_.encrypt(nonce, aad, plain, cipher)) {
        return false;
    }

    uint32_t wireLen = static_cast<uint32_t>(cipher.size());
    uint8_t hdr[12];
    std::memcpy(hdr, &wireLen, 4);
    std::memcpy(hdr + 4, &seq, 8);

    if (!sendAll(hdr, sizeof(hdr))) {
        return false;
    }
    return sendAll(cipher.data(), cipher.size());
}

bool TcpChannel::recvEncrypted(MsgType& outType, std::vector<uint8_t>& outPayload) {
    std::lock_guard<std::mutex> lk(recvMutex_);
    if (!sock_.valid() || !recvCipher_.isInitialized()) {
        return false;
    }

    uint8_t hdr[12];
    if (!recvAll(hdr, sizeof(hdr))) {
        return false;
    }

    uint32_t wireLen = 0;
    uint64_t seq = 0;
    std::memcpy(&wireLen, hdr, 4);
    std::memcpy(&seq, hdr + 4, 8);

    if (wireLen < 17 || wireLen > kMaxPacketBytes + 64) {
        return false;
    }
    if (seq != recvSeq_) {
        return false;
    }
    recvSeq_++;

    std::vector<uint8_t> cipher(wireLen);
    if (!recvAll(cipher.data(), wireLen)) {
        return false;
    }

    const Nonce96 nonce = AesGcmCipher::makeNonce(recvPrefix_, seq);
    uint8_t aad[8];
    std::memcpy(aad, &seq, 8);

    std::vector<uint8_t> plain;
    if (!recvCipher_.decrypt(nonce, aad, cipher, plain) || plain.empty()) {
        return false;
    }

    outType = static_cast<MsgType>(plain[0]);
    outPayload.assign(plain.begin() + 1, plain.end());
    return true;
}

bool makeUdpHelloAuthTag(
    const Key256& udpKey,
    uint32_t sessionId,
    uint8_t outTag[32]) {
    uint8_t msg[13];
    std::memcpy(msg, "udp-hello", 9);
    std::memcpy(msg + 9, &sessionId, 4);
    Key256 mac{};
    if (!hmacSha256(udpKey, msg, mac)) {
        return false;
    }
    std::memcpy(outTag, mac.data(), 32);
    return true;
}

bool UdpVideoSender::init(const Key256& udpKey, uint32_t sessionId) {
    sessionId_ = sessionId;
    return cipher_.init(udpKey);
}

bool UdpVideoSender::sendFrame(
    SOCKET udpSock,
    const sockaddr_storage& peerAddr,
    int peerAddrLen,
    const VideoFrameMeta& meta,
    std::span<const uint8_t> h264Data) {
    if (udpSock == INVALID_SOCKET || !cipher_.isInitialized() || h264Data.empty()) {
        return false;
    }

    plainBuf_.resize(sizeof(VideoFrameMeta) + h264Data.size());
    std::memcpy(plainBuf_.data(), &meta, sizeof(VideoFrameMeta));
    std::memcpy(plainBuf_.data() + sizeof(VideoFrameMeta), h264Data.data(), h264Data.size());

    uint8_t aad[8];
    std::memcpy(aad, &sessionId_, 4);
    std::memcpy(aad + 4, &meta.frameId, 4);

    const Nonce96 nonce = AesGcmCipher::makeNonce(sessionId_, meta.frameId);
    if (!cipher_.encrypt(nonce, aad, plainBuf_, cipherBuf_)) {
        return false;
    }

    const size_t totalSize = cipherBuf_.size();
    const size_t fragCount = (totalSize + kUdpMaxFragPayload - 1) / kUdpMaxFragPayload;
    if (fragCount == 0 || fragCount > 4096) {
        return false;
    }

    for (size_t i = 0; i < fragCount; ++i) {
        const size_t offset = i * kUdpMaxFragPayload;
        const uint16_t chunkLen = static_cast<uint16_t>(
            std::min<size_t>(kUdpMaxFragPayload, totalSize - offset));

        UdpVideoFragHeader hdr{};
        hdr.magic = kProtoMagic;
        hdr.type = static_cast<uint8_t>(UdpPktType::VideoFrag);
        hdr.flags = meta.flags;
        hdr.payloadLen = chunkLen;
        hdr.sessionId = sessionId_;
        hdr.frameId = meta.frameId;
        hdr.fragIdx = static_cast<uint16_t>(i);
        hdr.fragCount = static_cast<uint16_t>(fragCount);

        pktBuf_.resize(sizeof(UdpVideoFragHeader) + chunkLen);
        std::memcpy(pktBuf_.data(), &hdr, sizeof(hdr));
        std::memcpy(pktBuf_.data() + sizeof(hdr), cipherBuf_.data() + offset, chunkLen);

        int sent = sendto(
            udpSock,
            reinterpret_cast<const char*>(pktBuf_.data()),
            static_cast<int>(pktBuf_.size()),
            0,
            reinterpret_cast<const sockaddr*>(&peerAddr),
            peerAddrLen);
        if (sent != static_cast<int>(pktBuf_.size())) {
            return false;
        }
    }
    return true;
}

bool UdpVideoReceiver::init(const Key256& udpKey, uint32_t sessionId) {
    sessionId_ = sessionId;
    lastDeliveredFrameId_ = 0;
    slots_.assign(4, FrameSlot{});
    return cipher_.init(udpKey);
}

void UdpVideoReceiver::reset() {
    lastDeliveredFrameId_ = 0;
    for (auto& s : slots_) {
        s.active = false;
        s.receivedCount = 0;
    }
}

bool UdpVideoReceiver::pushDatagram(
    std::span<const uint8_t> datagram,
    VideoFrameMeta& outMeta,
    std::vector<uint8_t>& outH264,
    bool& outDroppedFrame) {
    outDroppedFrame = false;

    if (datagram.size() < sizeof(UdpVideoFragHeader) || !cipher_.isInitialized()) {
        return false;
    }

    UdpVideoFragHeader hdr{};
    std::memcpy(&hdr, datagram.data(), sizeof(hdr));
    if (hdr.magic != kProtoMagic ||
        hdr.type != static_cast<uint8_t>(UdpPktType::VideoFrag) ||
        hdr.sessionId != sessionId_) {
        return false;
    }
    if (hdr.fragCount == 0 || hdr.fragCount > 4096 || hdr.fragIdx >= hdr.fragCount) {
        return false;
    }
    if (datagram.size() != sizeof(UdpVideoFragHeader) + hdr.payloadLen) {
        return false;
    }
    if (hdr.frameId <= lastDeliveredFrameId_) {
        return false;
    }

    FrameSlot* slot = nullptr;
    for (auto& s : slots_) {
        if (s.active && s.frameId == hdr.frameId) {
            slot = &s;
            break;
        }
    }

    if (!slot) {
        for (auto& s : slots_) {
            if (!s.active) {
                slot = &s;
                break;
            }
        }
    }

    if (!slot) {
        // Evict oldest active slot
        slot = &slots_[0];
        for (auto& s : slots_) {
            if (s.frameId < slot->frameId) {
                slot = &s;
            }
        }
        if (slot->active && slot->frameId < hdr.frameId) {
            outDroppedFrame = true;
        }
        slot->active = false;
    }

    if (!slot->active) {
        slot->active = true;
        slot->frameId = hdr.frameId;
        slot->flags = hdr.flags;
        slot->fragCount = hdr.fragCount;
        slot->receivedCount = 0;
        slot->receivedMask.assign(hdr.fragCount, 0);
        slot->frags.assign(hdr.fragCount, {});
    }

    if (slot->fragCount != hdr.fragCount) {
        return false;
    }

    if (!slot->receivedMask[hdr.fragIdx]) {
        slot->receivedMask[hdr.fragIdx] = 1;
        slot->frags[hdr.fragIdx].assign(
            datagram.begin() + sizeof(UdpVideoFragHeader),
            datagram.end());
        slot->receivedCount++;
    }

    if (slot->receivedCount < slot->fragCount) {
        return false;
    }

    // Complete! Reassemble and decrypt.
    size_t totalBytes = 0;
    for (const auto& f : slot->frags) {
        totalBytes += f.size();
    }
    reassembled_.clear();
    reassembled_.reserve(totalBytes);
    for (const auto& f : slot->frags) {
        reassembled_.insert(reassembled_.end(), f.begin(), f.end());
    }

    const uint32_t completedFrameId = slot->frameId;
    slot->active = false;

    // Discard any older incomplete frames
    for (auto& s : slots_) {
        if (s.active && s.frameId < completedFrameId) {
            s.active = false;
            outDroppedFrame = true;
        }
    }

    uint8_t aad[8];
    std::memcpy(aad, &sessionId_, 4);
    std::memcpy(aad + 4, &completedFrameId, 4);

    const Nonce96 nonce = AesGcmCipher::makeNonce(sessionId_, completedFrameId);
    if (!cipher_.decrypt(nonce, aad, reassembled_, plain_)) {
        return false;
    }

    if (plain_.size() <= sizeof(VideoFrameMeta)) {
        return false;
    }

    std::memcpy(&outMeta, plain_.data(), sizeof(VideoFrameMeta));
    outH264.assign(plain_.begin() + sizeof(VideoFrameMeta), plain_.end());

    if (lastDeliveredFrameId_ != 0 && completedFrameId > lastDeliveredFrameId_ + 1) {
        outDroppedFrame = true;
    }
    lastDeliveredFrameId_ = completedFrameId;
    return true;
}

} // namespace aerodes

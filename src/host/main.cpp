// C:\Users\tuan\Desktop\AeroDes\src\host\main.cpp
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mfapi.h>
#include <mmsystem.h>

#include "common/crypto.hpp"
#include "common/net.hpp"
#include "common/protocol.hpp"
#include "host/capture.hpp"
#include "host/encoder.hpp"
#include "host/input_injector.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> gStop{false};

BOOL WINAPI consoleCtrlHandler(DWORD ctrlType) {
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_CLOSE_EVENT || ctrlType == CTRL_BREAK_EVENT) {
        gStop.store(true);
        return TRUE;
    }
    return FALSE;
}

struct HostConfig {
    std::string password;
    uint16_t port = aerodes::kDefaultPort;
    uint32_t monitor = 0;
    uint32_t fps = 60;
    uint32_t bitrateKbps = 6000;
    bool preferHardware = true;
};

void printUsage() {
    std::cout
        << "AeroDesHost - Windows Remote Desktop Host (C++20)\n"
        << "Usage:\n"
        << "  AeroDesHost.exe --password <PASS> [--port 48100] [--monitor 0] [--fps 60] [--bitrate 6000] [--software]\n";
}

bool parseArgs(int argc, char** argv, HostConfig& cfg) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "--password" || arg == "-p") && i + 1 < argc) {
            cfg.password = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            cfg.port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if (arg == "--monitor" && i + 1 < argc) {
            cfg.monitor = static_cast<uint32_t>(std::stoi(argv[++i]));
        } else if (arg == "--fps" && i + 1 < argc) {
            cfg.fps = std::clamp<uint32_t>(static_cast<uint32_t>(std::stoi(argv[++i])), 10, 60);
        } else if (arg == "--bitrate" && i + 1 < argc) {
            cfg.bitrateKbps = std::clamp<uint32_t>(static_cast<uint32_t>(std::stoi(argv[++i])), 500, 30000);
        } else if (arg == "--software") {
            cfg.preferHardware = false;
        } else if (arg == "--help" || arg == "-h") {
            printUsage();
            return false;
        }
    }
    if (cfg.password.empty()) {
        std::cout << "Enter session password (minimum 4 chars): ";
        std::getline(std::cin, cfg.password);
    }
    if (cfg.password.size() < 4) {
        std::cerr << "[ERROR] Password must be at least 4 characters.\n";
        return false;
    }
    return true;
}

void printLocalIps(uint16_t port) {
    char hostName[256] = {};
    if (gethostname(hostName, sizeof(hostName)) != 0) {
        return;
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(hostName, nullptr, &hints, &res) != 0 || !res) {
        return;
    }
    std::cout << "Available Host IPv4 addresses (port " << port << "):\n";
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        auto* a4 = reinterpret_cast<sockaddr_in*>(p->ai_addr);
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &a4->sin_addr, ip, sizeof(ip));
        std::string s(ip);
        std::string tag = (s.rfind("100.", 0) == 0) ? "  [Tailscale]" : "";
        std::cout << "  - " << s << ":" << port << tag << "\n";
    }
    freeaddrinfo(res);
}

void runSession(
    aerodes::SocketGuard clientSock,
    const sockaddr_storage& tcpPeer,
    SOCKET udpSock,
    const HostConfig& cfg) {
    using namespace aerodes;

    const std::string peerStr = formatPeerAddress(tcpPeer);
    std::cout << "\n[SESSION] Incoming TCP connection from " << peerStr << "\n";

    configureTcpSocket(clientSock.get(), 15000, 10000);
    TcpChannel tcp(std::move(clientSock));

    DxgiCapture capture;
    std::string err;
    if (!capture.init(cfg.monitor, err)) {
        std::cerr << "[ERROR] Capture init failed: " << err << "\n";
        return;
    }

    // 1. Send HelloChallenge
    HelloChallengeMsg hello{};
    hello.magic = kProtoMagic;
    hello.version = kProtoVersion;
    hello.width = capture.width();
    hello.height = capture.height();
    hello.fps = static_cast<uint16_t>(cfg.fps);
    if (!randomBytes(hello.salt, sizeof(hello.salt)) ||
        !randomBytes(hello.serverNonce, sizeof(hello.serverNonce))) {
        std::cerr << "[ERROR] RNG failed.\n";
        return;
    }
    if (!tcp.sendPlain(MsgType::HelloChallenge, serializeStruct(hello))) {
        std::cerr << "[SESSION] Failed to send HelloChallenge.\n";
        return;
    }

    // 2. Receive AuthResponse
    MsgType msgType{};
    std::vector<uint8_t> payload;
    if (!tcp.recvPlain(msgType, payload) || msgType != MsgType::AuthResponse) {
        std::cerr << "[SESSION] Expected AuthResponse, closing.\n";
        return;
    }

    AuthResponseMsg authResp{};
    if (!deserializeStruct(payload.data(), payload.size(), authResp)) {
        return;
    }

    // 3. Verify PBKDF2-HMAC-SHA256 client proof
    Key256 masterKey{};
    if (!pbkdf2Sha256(cfg.password, hello.salt, kPbkdf2Iterations, masterKey)) {
        return;
    }

    std::vector<uint8_t> proofInput;
    proofInput.reserve(64 + 6);
    proofInput.insert(proofInput.end(), hello.serverNonce, hello.serverNonce + 32);
    proofInput.insert(proofInput.end(), authResp.clientNonce, authResp.clientNonce + 32);
    const char* cLabel = "client";
    proofInput.insert(proofInput.end(), cLabel, cLabel + 6);

    Key256 expectedClientProof{};
    if (!hmacSha256(masterKey, proofInput, expectedClientProof)) {
        return;
    }

    AuthResultMsg authRes{};
    if (!constantTimeEqual(expectedClientProof, authResp.clientProof)) {
        std::cerr << "[AUTH] Invalid password from " << peerStr << " (rate-limiting 1.5s)\n";
        authRes.ok = 0;
        tcp.sendPlain(MsgType::AuthResult, serializeStruct(authRes));
        Sleep(1500);
        return;
    }

    // Compute server proof for mutual authentication
    std::vector<uint8_t> sProofInput;
    sProofInput.reserve(64 + 6);
    sProofInput.insert(sProofInput.end(), authResp.clientNonce, authResp.clientNonce + 32);
    sProofInput.insert(sProofInput.end(), hello.serverNonce, hello.serverNonce + 32);
    const char* sLabel = "server";
    sProofInput.insert(sProofInput.end(), sLabel, sLabel + 6);

    Key256 serverProof{};
    if (!hmacSha256(masterKey, sProofInput, serverProof)) {
        return;
    }

    Key256 c2sKey{}, s2cKey{}, udpKey{};
    if (!deriveSessionKeys(masterKey, hello.serverNonce, authResp.clientNonce, c2sKey, s2cKey, udpKey)) {
        return;
    }

    uint32_t sessionId = 0;
    randomBytes(reinterpret_cast<uint8_t*>(&sessionId), sizeof(sessionId));
    if (sessionId == 0) sessionId = 1;

    uint32_t activeFps = authResp.desiredFps > 0
        ? std::clamp<uint32_t>(authResp.desiredFps, 10, 60)
        : cfg.fps;
    uint32_t activeBitrate = authResp.desiredBitrateKbps > 0
        ? std::clamp<uint32_t>(authResp.desiredBitrateKbps, 500, 30000)
        : cfg.bitrateKbps;
    uint32_t activeMaxHeight = authResp.targetMaxHeight;
    if (authResp.presetId >= 1 && authResp.presetId <= 3) {
        const auto spec = getPresetSpec(static_cast<QualityPreset>(authResp.presetId));
        if (authResp.desiredFps == 0) activeFps = spec.fps;
        if (authResp.desiredBitrateKbps == 0) activeBitrate = spec.bitrateKbps;
        if (activeMaxHeight == 0) activeMaxHeight = spec.maxHeight;
    }

    if (activeMaxHeight > 0) {
        capture.setMaxOutputHeight(activeMaxHeight);
    }

    std::atomic<uint8_t> videoMode{authResp.transportMode};

    authRes.ok = 1;
    authRes.transportMode = authResp.transportMode;
    authRes.sessionId = sessionId;
    authRes.width = capture.width();
    authRes.height = capture.height();
    std::memcpy(authRes.serverProof, serverProof.data(), 32);

    if (!tcp.sendPlain(MsgType::AuthResult, serializeStruct(authRes))) {
        return;
    }

    if (!tcp.enableEncryption(s2cKey, c2sKey, sessionId ^ 0x53324301u, sessionId ^ 0x43325302u)) {
        std::cerr << "[ERROR] Failed to initialize AES-256-GCM session keys.\n";
        return;
    }

    UdpVideoSender udpSender;
    if (!udpSender.init(udpKey, sessionId)) {
        std::cerr << "[ERROR] Failed to initialize UDP AES-256-GCM cipher.\n";
        return;
    }

    H264Encoder encoder;
    std::string encInfo;
    if (!encoder.init(capture.width(), capture.height(), activeFps, activeBitrate, cfg.preferHardware, encInfo)) {
        std::cerr << "[ERROR] H264Encoder init failed: " << encInfo << "\n";
        return;
    }

    std::cout << "[SESSION] Authenticated " << peerStr
              << " | " << capture.width() << "x" << capture.height()
              << " @ " << activeFps << "fps, " << activeBitrate << "kbps"
              << " | GPU=" << capture.adapterName()
              << " | Color=" << (capture.usingGpuColorConvert() ? "GPU" : "CPU")
              << " | Enc=" << encInfo << "\n";

    InputInjector input;
    input.setMonitorRect(capture.monitorRect());

    std::atomic<bool> sessionAlive{true};
    std::atomic<bool> needKeyframe{true};
    std::mutex qualityMtx;
    bool qualityDirty = false;
    uint32_t reqFps = activeFps;
    uint32_t reqBitrate = activeBitrate;
    uint32_t reqMaxHeight = activeMaxHeight;

    std::mutex udpPeerMtx;
    sockaddr_storage udpPeerAddr{};
    int udpPeerLen = 0;
    std::atomic<bool> udpPeerReady{false};

    // Thread 1: Control channel receiver (mouse, keyboard, clipboard, PLI, quality, ping)
    std::thread ctrlThread([&]() {
        MsgType t{};
        std::vector<uint8_t> data;
        while (sessionAlive.load() && !gStop.load()) {
            if (!tcp.recvEncrypted(t, data)) {
                sessionAlive.store(false);
                break;
            }
            switch (t) {
                case MsgType::MouseMove: {
                    MouseMoveMsg m{};
                    if (deserializeStruct(data.data(), data.size(), m)) {
                        input.onMouseMove(m);
                    }
                    break;
                }
                case MsgType::MouseButton: {
                    MouseButtonMsg m{};
                    if (deserializeStruct(data.data(), data.size(), m)) {
                        input.onMouseButton(m);
                    }
                    break;
                }
                case MsgType::MouseWheel: {
                    MouseWheelMsg m{};
                    if (deserializeStruct(data.data(), data.size(), m)) {
                        input.onMouseWheel(m);
                    }
                    break;
                }
                case MsgType::KeyEvent: {
                    KeyEventMsg m{};
                    if (deserializeStruct(data.data(), data.size(), m)) {
                        input.onKeyEvent(m);
                    }
                    break;
                }
                case MsgType::ClipboardText: {
                    if (!data.empty() && data.size() <= 1024 * 1024) {
                        std::string text(reinterpret_cast<const char*>(data.data()), data.size());
                        input.setClipboardUtf8(text);
                    }
                    break;
                }
                case MsgType::RequestKeyframe: {
                    needKeyframe.store(true);
                    break;
                }
                case MsgType::QualityControl: {
                    QualityControlMsg q{};
                    if (deserializeStruct(data.data(), data.size(), q)) {
                        std::lock_guard<std::mutex> lk(qualityMtx);
                        if (q.presetId >= 1 && q.presetId <= 3) {
                            const auto spec = getPresetSpec(static_cast<QualityPreset>(q.presetId));
                            reqFps = q.targetFps >= 10 && q.targetFps <= 60 ? q.targetFps : spec.fps;
                            reqBitrate = q.targetBitrateKbps >= 500 && q.targetBitrateKbps <= 30000 ? q.targetBitrateKbps : spec.bitrateKbps;
                            reqMaxHeight = q.targetMaxHeight > 0 ? q.targetMaxHeight : spec.maxHeight;
                        } else {
                            if (q.targetBitrateKbps >= 500 && q.targetBitrateKbps <= 30000) {
                                reqBitrate = q.targetBitrateKbps;
                            }
                            if (q.targetFps >= 10 && q.targetFps <= 60) {
                                reqFps = q.targetFps;
                            }
                            if (q.targetMaxHeight > 0) {
                                reqMaxHeight = q.targetMaxHeight;
                            }
                        }
                        videoMode.store(q.transportMode);
                        qualityDirty = true;
                        needKeyframe.store(true);
                    }
                    break;
                }
                case MsgType::ReleaseKeys: {
                    input.releaseAll();
                    break;
                }
                case MsgType::Ping: {
                    tcp.sendEncrypted(MsgType::Pong, data);
                    break;
                }
                case MsgType::Disconnect: {
                    sessionAlive.store(false);
                    break;
                }
                default:
                    break;
            }
        }
    });

    // Thread 2: UDP Hello listener (learns client's UDP endpoint once authenticated)
    std::thread udpThread([&]() {
        uint8_t expectedTag[32];
        makeUdpHelloAuthTag(udpKey, sessionId, expectedTag);

        uint8_t buf[256];
        while (sessionAlive.load() && !gStop.load()) {
            sockaddr_storage from{};
            int fromLen = sizeof(from);
            int n = recvfrom(udpSock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (n == static_cast<int>(sizeof(UdpHelloPacket))) {
                UdpHelloPacket pkt{};
                std::memcpy(&pkt, buf, sizeof(pkt));
                if (pkt.magic == kProtoMagic &&
                    pkt.type == static_cast<uint8_t>(UdpPktType::Hello) &&
                    pkt.sessionId == sessionId &&
                    constantTimeEqual(pkt.authTag, expectedTag)) {
                    std::lock_guard<std::mutex> lk(udpPeerMtx);
                    udpPeerAddr = from;
                    udpPeerLen = fromLen;
                    if (!udpPeerReady.exchange(true)) {
                        std::cout << "[UDP] Video peer registered: " << formatPeerAddress(from) << "\n";
                        needKeyframe.store(true);
                    }
                }
            }
        }
    });

    // Main loop: Capture -> Encode -> Send Video
    std::vector<uint8_t> nv12Buf;
    std::vector<uint8_t> h264Buf;
    std::vector<uint8_t> tcpFrameBuf;
    bool hasLastFrame = false;

    uint32_t frameId = 1;
    const uint64_t sessionStartUs = nowMicros();
    uint64_t lastStatUs = sessionStartUs;
    uint32_t statFrames = 0;
    uint64_t statBytes = 0;
    uint64_t lastFrameSentUs = 0;

    while (sessionAlive.load() && !gStop.load()) {
        const uint64_t loopStartUs = nowMicros();

        bool applyQuality = false;
        uint32_t newFps = activeFps;
        uint32_t newBr = activeBitrate;
        uint32_t newMaxH = activeMaxHeight;
        {
            std::lock_guard<std::mutex> lk(qualityMtx);
            if (qualityDirty) {
                applyQuality = true;
                newFps = reqFps;
                newBr = reqBitrate;
                newMaxH = reqMaxHeight;
                qualityDirty = false;
            }
        }
        if (applyQuality) {
            const uint32_t oldW = capture.width();
            const uint32_t oldH = capture.height();
            if (newMaxH != activeMaxHeight) {
                activeMaxHeight = newMaxH;
                capture.setMaxOutputHeight(activeMaxHeight);
            }
            const bool resOrFpsChanged =
                (capture.width() != oldW) || (capture.height() != oldH) || (newFps != activeFps);
            activeFps = newFps;
            activeBitrate = newBr;

            if (resOrFpsChanged) {
                if (!encoder.init(capture.width(), capture.height(), activeFps, activeBitrate, cfg.preferHardware, encInfo)) {
                    std::cerr << "[ERROR] Encoder reinit after quality switch failed: " << encInfo << "\n";
                    sessionAlive.store(false);
                    break;
                }
                DisplayChangedMsg dc{capture.width(), capture.height()};
                tcp.sendEncrypted(MsgType::DisplayChanged, serializeStruct(dc));
                hasLastFrame = false;
            } else {
                encoder.setBitrate(activeBitrate);
            }
            needKeyframe.store(true);
            std::cout << "[QUALITY] Switched -> " << capture.width() << "x" << capture.height()
                      << " @ " << activeFps << "fps, " << activeBitrate << "kbps\n";
        }

        const uint32_t frameIntervalUs = 1000000u / std::max<uint32_t>(10, activeFps);
        const uint32_t timeoutMs = std::max<uint32_t>(4, frameIntervalUs / 1000u);

        CaptureStatus cst = capture.captureNv12(timeoutMs, nv12Buf);
        if (cst == CaptureStatus::AccessLost) {
            std::cout << "[CAPTURE] Desktop access lost (UAC/resolution change), reinitializing...\n";
            capture.reset();
            Sleep(250);
            if (!capture.init(cfg.monitor, err, activeMaxHeight)) {
                Sleep(500);
                continue;
            }
            input.setMonitorRect(capture.monitorRect());
            if (!encoder.init(capture.width(), capture.height(), activeFps, activeBitrate, cfg.preferHardware, encInfo)) {
                std::cerr << "[ERROR] Encoder reinit failed: " << encInfo << "\n";
                sessionAlive.store(false);
                break;
            }
            DisplayChangedMsg dc{capture.width(), capture.height()};
            tcp.sendEncrypted(MsgType::DisplayChanged, serializeStruct(dc));
            needKeyframe.store(true);
            hasLastFrame = false;
            continue;
        } else if (cst == CaptureStatus::Error) {
            Sleep(50);
            continue;
        }

        bool shouldEncode = false;
        if (cst == CaptureStatus::Ok) {
            hasLastFrame = true;
            shouldEncode = true;
        } else if (cst == CaptureStatus::Timeout && hasLastFrame) {
            // Re-encode last frame when a keyframe was requested or every 500ms keep-fresh
            if (needKeyframe.load() || (loopStartUs - lastFrameSentUs) > 500000ull) {
                shouldEncode = true;
            }
        }

        if (shouldEncode) {
            const bool wantKey = needKeyframe.exchange(false);
            const uint64_t tsHns = (loopStartUs - sessionStartUs) * 10ull;
            bool isKey = false;

            if (encoder.encode(nv12Buf, tsHns, wantKey, h264Buf, isKey) && !h264Buf.empty()) {
                VideoFrameMeta meta{};
                meta.frameId = frameId++;
                meta.timestampUs = loopStartUs - sessionStartUs;
                meta.flags = isKey ? kVideoFlagKeyframe : 0;

                const bool useUdp =
                    (videoMode.load() == static_cast<uint8_t>(VideoTransportMode::UdpPreferred)) &&
                    udpPeerReady.load();

                bool sentOk = false;
                if (useUdp) {
                    sockaddr_storage peerCopy{};
                    int peerLenCopy = 0;
                    {
                        std::lock_guard<std::mutex> lk(udpPeerMtx);
                        peerCopy = udpPeerAddr;
                        peerLenCopy = udpPeerLen;
                    }
                    sentOk = udpSender.sendFrame(udpSock, peerCopy, peerLenCopy, meta, h264Buf);
                } else {
                    tcpFrameBuf.resize(sizeof(VideoFrameMeta) + h264Buf.size());
                    std::memcpy(tcpFrameBuf.data(), &meta, sizeof(VideoFrameMeta));
                    std::memcpy(tcpFrameBuf.data() + sizeof(VideoFrameMeta), h264Buf.data(), h264Buf.size());
                    sentOk = tcp.sendEncrypted(MsgType::VideoFrameTcp, tcpFrameBuf);
                    if (!sentOk) {
                        sessionAlive.store(false);
                    }
                }

                if (sentOk) {
                    lastFrameSentUs = loopStartUs;
                    statFrames++;
                    statBytes += h264Buf.size();
                }
            }
        }

        // Log stats every 5 seconds
        const uint64_t nowUs = nowMicros();
        if (nowUs - lastStatUs >= 5000000ull) {
            const double sec = static_cast<double>(nowUs - lastStatUs) / 1e6;
            const double fpsVal = static_cast<double>(statFrames) / sec;
            const double kbpsVal = (static_cast<double>(statBytes) * 8.0 / 1000.0) / sec;
            const uint64_t uptimeMin = (nowUs - sessionStartUs) / 60000000ull;
            const char* modeTag =
                (videoMode.load() == static_cast<uint8_t>(VideoTransportMode::UdpPreferred) && udpPeerReady.load())
                    ? "UDP"
                    : "TCP";
            std::cout << "[STATS] Uptime=" << uptimeMin << "m | "
                      << static_cast<int>(fpsVal + 0.5) << " fps | "
                      << static_cast<int>(kbpsVal + 0.5) << " kbps | "
                      << modeTag << "\n";
            statFrames = 0;
            statBytes = 0;
            lastStatUs = nowUs;
        }

        // Frame pacing
        const uint64_t elapsedUs = nowMicros() - loopStartUs;
        if (elapsedUs < frameIntervalUs) {
            const DWORD sleepMs = static_cast<DWORD>((frameIntervalUs - elapsedUs) / 1000u);
            if (sleepMs > 0) {
                Sleep(sleepMs);
            }
        }
    }

    sessionAlive.store(false);
    tcp.close();
    input.releaseAll();

    if (ctrlThread.joinable()) ctrlThread.join();
    if (udpThread.joinable()) udpThread.join();

    std::cout << "[SESSION] Disconnected from " << peerStr << ". Waiting for next connection...\n";
}

} // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);

    HostConfig cfg;
    if (!parseArgs(argc, argv, cfg)) {
        timeEndPeriod(1);
        return 1;
    }

    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        std::cerr << "[ERROR] CoInitializeEx failed.\n";
        timeEndPeriod(1);
        return 1;
    }
    if (FAILED(MFStartup(MF_VERSION))) {
        std::cerr << "[ERROR] MFStartup failed.\n";
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    aerodes::WsaScope wsa;
    if (!wsa.ok()) {
        std::cerr << "[ERROR] WSAStartup failed.\n";
        MFShutdown();
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    auto listener = aerodes::createTcpListener(cfg.port);
    auto udpSock = aerodes::createUdpBound(cfg.port);
    if (!listener.valid() || !udpSock.valid()) {
        std::cerr << "[ERROR] Failed to bind TCP/UDP port " << cfg.port << ".\n";
        MFShutdown();
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    std::cout << "==============================================\n";
    std::cout << "  AeroDesHost Ready (No Session Time Limit)\n";
    std::cout << "==============================================\n";
    printLocalIps(cfg.port);
    std::cout << "Press Ctrl+C to stop host.\n\n";

    while (!gStop.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(listener.get(), &rfds);
        timeval tv{0, 250000}; // 250ms poll for Ctrl+C responsiveness

        int sel = select(0, &rfds, nullptr, nullptr, &tv);
        if (sel > 0 && FD_ISSET(listener.get(), &rfds)) {
            sockaddr_storage peer{};
            int peerLen = sizeof(peer);
            SOCKET raw = accept(listener.get(), reinterpret_cast<sockaddr*>(&peer), &peerLen);
            if (raw != INVALID_SOCKET) {
                runSession(aerodes::SocketGuard(raw), peer, udpSock.get(), cfg);
            }
        }
    }

    std::cout << "\n[HOST] Shutting down cleanly.\n";
    listener.close();
    udpSock.close();
    MFShutdown();
    CoUninitialize();
    timeEndPeriod(1);
    return 0;
}

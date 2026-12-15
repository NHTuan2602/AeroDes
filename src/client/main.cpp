// C:\Users\tuan\Desktop\AeroDes\src\client\main.cpp
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <mfapi.h>
#include <mmsystem.h>

#include "client/decoder.hpp"
#include "client/renderer.hpp"
#include "common/crypto.hpp"
#include "common/net.hpp"
#include "common/protocol.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr UINT WM_APP_UPDATE_TITLE = WM_APP + 1;
constexpr UINT WM_APP_AUTH_FAILED  = WM_APP + 2;

struct ClientConfig {
    std::string host = "127.0.0.1";
    uint16_t port = aerodes::kDefaultPort;
    std::string password;
    uint16_t fps = 60;
    uint16_t bitrateKbps = 6000;
    bool tcpVideoOnly = false;
};

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
    return s;
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), len);
    return w;
}

std::string getClientClipboardUtf8() {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(nullptr)) {
        return {};
    }
    std::string out;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const wchar_t* wstr = static_cast<const wchar_t*>(GlobalLock(hData));
        if (wstr) {
            out = wideToUtf8(wstr);
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return out;
}

// ============================================================================
// Native Win32 Connection Dialog (no external UI framework needed)
// ============================================================================
struct ConnectDialogState {
    ClientConfig* cfg = nullptr;
    bool accepted = false;
    bool done = false;
    HWND editHost = nullptr;
    HWND editPort = nullptr;
    HWND editPass = nullptr;
    HWND editFps = nullptr;
    HWND editBitrate = nullptr;
    HWND chkTcpOnly = nullptr;
};

constexpr int IDC_BTN_CONNECT = 1001;
constexpr int IDC_BTN_CANCEL  = 1002;

LRESULT CALLBACK connectDlgProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<ConnectDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        case WM_CREATE: {
            HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
            auto makeLabel = [&](const wchar_t* text, int x, int y, int w, int h) {
                HWND ctl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE,
                                           x, y, w, h, hwnd, nullptr, nullptr, nullptr);
                SendMessageW(ctl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            };
            auto makeEdit = [&](const wchar_t* text, int x, int y, int w, int h, DWORD extraStyle = 0) {
                HWND ctl = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", text,
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | extraStyle,
                                           x, y, w, h, hwnd, nullptr, nullptr, nullptr);
                SendMessageW(ctl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
                return ctl;
            };

            makeLabel(L"Host IP (Tailscale / LAN):", 16, 18, 160, 20);
            st->editHost = makeEdit(utf8ToWide(st->cfg->host).c_str(), 180, 14, 210, 24);

            makeLabel(L"Port:", 16, 52, 160, 20);
            st->editPort = makeEdit(std::to_wstring(st->cfg->port).c_str(), 180, 48, 90, 24, ES_NUMBER);

            makeLabel(L"Password:", 16, 86, 160, 20);
            st->editPass = makeEdit(utf8ToWide(st->cfg->password).c_str(), 180, 82, 210, 24, ES_PASSWORD);

            makeLabel(L"FPS (10-60):", 16, 120, 160, 20);
            st->editFps = makeEdit(std::to_wstring(st->cfg->fps).c_str(), 180, 116, 90, 24, ES_NUMBER);

            makeLabel(L"Bitrate (kbps):", 16, 154, 160, 20);
            st->editBitrate = makeEdit(std::to_wstring(st->cfg->bitrateKbps).c_str(), 180, 150, 90, 24, ES_NUMBER);

            st->chkTcpOnly = CreateWindowExW(
                0, L"BUTTON", L"Force TCP video (use only if UDP is blocked)",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                16, 188, 370, 22, hwnd, nullptr, nullptr, nullptr);
            SendMessageW(st->chkTcpOnly, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            if (st->cfg->tcpVideoOnly) {
                SendMessageW(st->chkTcpOnly, BM_SETCHECK, BST_CHECKED, 0);
            }

            HWND btnOk = CreateWindowExW(
                0, L"BUTTON", L"Connect",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                190, 226, 95, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_CONNECT)), nullptr, nullptr);
            SendMessageW(btnOk, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

            HWND btnCancel = CreateWindowExW(
                0, L"BUTTON", L"Cancel",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                295, 226, 95, 30, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_CANCEL)), nullptr, nullptr);
            SendMessageW(btnCancel, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);

            SetFocus(st->cfg->host == "127.0.0.1" ? st->editHost : st->editPass);
            return 0;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            if (id == IDC_BTN_CONNECT) {
                wchar_t buf[256] = {};
                GetWindowTextW(st->editHost, buf, 256);
                st->cfg->host = wideToUtf8(buf);

                GetWindowTextW(st->editPort, buf, 256);
                int p = _wtoi(buf);
                st->cfg->port = static_cast<uint16_t>(std::clamp(p, 1, 65535));

                GetWindowTextW(st->editPass, buf, 256);
                st->cfg->password = wideToUtf8(buf);

                GetWindowTextW(st->editFps, buf, 256);
                st->cfg->fps = static_cast<uint16_t>(std::clamp(_wtoi(buf), 10, 60));

                GetWindowTextW(st->editBitrate, buf, 256);
                st->cfg->bitrateKbps = static_cast<uint16_t>(std::clamp(_wtoi(buf), 500, 30000));

                st->cfg->tcpVideoOnly = (SendMessageW(st->chkTcpOnly, BM_GETCHECK, 0, 0) == BST_CHECKED);

                if (st->cfg->host.empty() || st->cfg->password.empty()) {
                    MessageBoxW(hwnd, L"Please enter both Host IP and Password.", L"AeroDes", MB_ICONWARNING);
                    return 0;
                }
                st->accepted = true;
                st->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_BTN_CANCEL) {
                st->accepted = false;
                st->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) {
                st->accepted = false;
                st->done = true;
            }
            DestroyWindow(hwnd);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool showConnectDialog(HINSTANCE hInst, ClientConfig& cfg) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = connectDlgProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"AeroDesConnectDlg";
    RegisterClassExW(&wc);

    ConnectDialogState st{};
    st.cfg = &cfg;

    const int w = 420;
    const int h = 305;
    const int sx = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    const int sy = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        wc.lpszClassName,
        L"AeroDes Client — Connect",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        sx, sy, w, h,
        nullptr, nullptr, hInst, &st);
    if (!dlg) {
        return false;
    }

    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);

    MSG msg{};
    while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return st.accepted;
}

// ============================================================================
// Main Viewer Application State
// ============================================================================
class ViewerApp {
public:
    ClientConfig cfg;
    HWND hwnd = nullptr;
    aerodes::D3D11Nv12Renderer renderer;

    std::atomic<bool> running{true};
    std::atomic<bool> connected{false};
    std::atomic<bool> authFailed{false};
    std::atomic<uint32_t> rttMs{0};
    std::atomic<uint32_t> fpsStat{0};
    std::atomic<uint32_t> remoteWidth{0};
    std::atomic<uint32_t> remoteHeight{0};
    std::atomic<bool> usingUdp{false};

    std::mutex tcpPtrMtx;
    aerodes::TcpChannel* activeTcp = nullptr;

    std::mutex titleMtx;
    std::wstring statusText = L"Connecting...";

    // Fullscreen state
    bool isFullscreen = false;
    WINDOWPLACEMENT prevPlacement{sizeof(WINDOWPLACEMENT)};
    DWORD prevStyle = 0;

    std::thread netThread;

    void setStatus(const std::wstring& s) {
        {
            std::lock_guard<std::mutex> lk(titleMtx);
            statusText = s;
        }
        if (hwnd) {
            PostMessageW(hwnd, WM_APP_UPDATE_TITLE, 0, 0);
        }
    }

    void sendControl(aerodes::MsgType type, const std::vector<uint8_t>& payload) {
        std::lock_guard<std::mutex> lk(tcpPtrMtx);
        if (activeTcp && activeTcp->isOpen() && connected.load()) {
            activeTcp->sendEncrypted(type, payload);
        }
    }

    void toggleFullscreen() {
        if (!hwnd) return;
        if (!isFullscreen) {
            prevStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
            GetWindowPlacement(hwnd, &prevPlacement);
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
                SetWindowLongPtrW(hwnd, GWL_STYLE, prevStyle & ~WS_OVERLAPPEDWINDOW);
                SetWindowPos(
                    hwnd, HWND_TOP,
                    mi.rcMonitor.left, mi.rcMonitor.top,
                    mi.rcMonitor.right - mi.rcMonitor.left,
                    mi.rcMonitor.bottom - mi.rcMonitor.top,
                    SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
                isFullscreen = true;
            }
        } else {
            SetWindowLongPtrW(hwnd, GWL_STYLE, prevStyle);
            SetWindowPlacement(hwnd, &prevPlacement);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            isFullscreen = false;
        }
    }

    void startNetworkLoop() {
        netThread = std::thread([this]() { networkWorker(); });
    }

    void stop() {
        running.store(false);
        {
            std::lock_guard<std::mutex> lk(tcpPtrMtx);
            if (activeTcp) {
                activeTcp->sendEncrypted(aerodes::MsgType::Disconnect, {});
                activeTcp->close();
            }
        }
        if (netThread.joinable()) {
            netThread.join();
        }
    }

private:
    void networkWorker() {
        using namespace aerodes;

        CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        while (running.load() && !authFailed.load()) {
            setStatus(L"Connecting to " + utf8ToWide(cfg.host) + L":" + std::to_wstring(cfg.port) + L"...");

            auto sock = connectTcp(cfg.host, cfg.port, 6000);
            if (!sock.valid()) {
                setStatus(L"Cannot reach host. Retrying in 2s...");
                for (int i = 0; i < 20 && running.load(); ++i) Sleep(100);
                continue;
            }

            TcpChannel tcp(std::move(sock));
            MsgType t{};
            std::vector<uint8_t> payload;

            // 1. Receive HelloChallenge
            if (!tcp.recvPlain(t, payload) || t != MsgType::HelloChallenge) {
                setStatus(L"Handshake failed. Retrying in 2s...");
                Sleep(2000);
                continue;
            }
            HelloChallengeMsg hello{};
            if (!deserializeStruct(payload.data(), payload.size(), hello) ||
                hello.magic != kProtoMagic || hello.version != kProtoVersion) {
                setStatus(L"Protocol version mismatch.");
                Sleep(2000);
                continue;
            }

            // 2. Derive PBKDF2 key & send AuthResponse
            Key256 masterKey{};
            if (!pbkdf2Sha256(cfg.password, hello.salt, kPbkdf2Iterations, masterKey)) {
                Sleep(2000);
                continue;
            }

            AuthResponseMsg authReq{};
            if (!randomBytes(authReq.clientNonce, sizeof(authReq.clientNonce))) {
                Sleep(2000);
                continue;
            }

            std::vector<uint8_t> proofInput;
            proofInput.reserve(64 + 6);
            proofInput.insert(proofInput.end(), hello.serverNonce, hello.serverNonce + 32);
            proofInput.insert(proofInput.end(), authReq.clientNonce, authReq.clientNonce + 32);
            const char* cLabel = "client";
            proofInput.insert(proofInput.end(), cLabel, cLabel + 6);

            Key256 clientProof{};
            if (!hmacSha256(masterKey, proofInput, clientProof)) {
                Sleep(2000);
                continue;
            }
            std::memcpy(authReq.clientProof, clientProof.data(), 32);
            authReq.desiredFps = cfg.fps;
            authReq.desiredBitrateKbps = cfg.bitrateKbps;
            authReq.transportMode = static_cast<uint8_t>(
                cfg.tcpVideoOnly ? VideoTransportMode::TcpOnly : VideoTransportMode::UdpPreferred);

            if (!tcp.sendPlain(MsgType::AuthResponse, serializeStruct(authReq))) {
                Sleep(2000);
                continue;
            }

            // 3. Receive AuthResult & verify server mutual proof
            if (!tcp.recvPlain(t, payload) || t != MsgType::AuthResult) {
                Sleep(2000);
                continue;
            }
            AuthResultMsg authRes{};
            if (!deserializeStruct(payload.data(), payload.size(), authRes) || authRes.ok == 0) {
                authFailed.store(true);
                setStatus(L"Authentication failed (wrong password).");
                PostMessageW(hwnd, WM_APP_AUTH_FAILED, 0, 0);
                break;
            }

            std::vector<uint8_t> sProofInput;
            sProofInput.reserve(64 + 6);
            sProofInput.insert(sProofInput.end(), authReq.clientNonce, authReq.clientNonce + 32);
            sProofInput.insert(sProofInput.end(), hello.serverNonce, hello.serverNonce + 32);
            const char* sLabel = "server";
            sProofInput.insert(sProofInput.end(), sLabel, sLabel + 6);
            Key256 expectedServerProof{};
            if (!hmacSha256(masterKey, sProofInput, expectedServerProof) ||
                !constantTimeEqual(expectedServerProof, authRes.serverProof)) {
                authFailed.store(true);
                setStatus(L"Host authentication verification failed.");
                PostMessageW(hwnd, WM_APP_AUTH_FAILED, 0, 0);
                break;
            }

            Key256 c2sKey{}, s2cKey{}, udpKey{};
            if (!deriveSessionKeys(masterKey, hello.serverNonce, authReq.clientNonce, c2sKey, s2cKey, udpKey)) {
                Sleep(2000);
                continue;
            }

            const uint32_t sessionId = authRes.sessionId;
            if (!tcp.enableEncryption(c2sKey, s2cKey, sessionId ^ 0x43325302u, sessionId ^ 0x53324301u)) {
                Sleep(2000);
                continue;
            }

            remoteWidth.store(authRes.width);
            remoteHeight.store(authRes.height);

            // Init Decoder
            std::mutex decoderMtx;
            H264Decoder decoder;
            if (!decoder.init(authRes.width, authRes.height)) {
                setStatus(L"H.264 decoder init failed.");
                Sleep(2000);
                continue;
            }

            // Register active TCP channel
            {
                std::lock_guard<std::mutex> lk(tcpPtrMtx);
                activeTcp = &tcp;
            }
            connected.store(true);

            std::atomic<bool> sessionAlive{true};
            std::atomic<uint32_t> framesDecoded{0};
            std::atomic<bool> receivedAnyUdp{false};
            std::atomic<uint64_t> lastPliUs{0};
            usingUdp.store(!cfg.tcpVideoOnly);

            auto decodeAndRender = [&](const VideoFrameMeta& meta, std::span<const uint8_t> h264) {
                std::lock_guard<std::mutex> lk(decoderMtx);
                DecodedNv12Frame frame;
                if (decoder.decode(h264, meta.timestampUs * 10ull, frame)) {
                    remoteWidth.store(frame.width);
                    remoteHeight.store(frame.height);
                    renderer.presentNv12(frame.width, frame.height, frame.nv12);
                    framesDecoded.fetch_add(1);
                }
            };

            // Optional UDP Video Receiver Thread
            SocketGuard udpSock;
            sockaddr_storage hostUdpAddr{};
            int hostUdpAddrLen = 0;
            std::thread udpThread;

            if (!cfg.tcpVideoOnly && resolveAddress(cfg.host, cfg.port, hostUdpAddr, hostUdpAddrLen)) {
                udpSock = createUdpBound(0);
                if (udpSock.valid()) {
                    udpThread = std::thread([&]() {
                        UdpVideoReceiver receiver;
                        if (!receiver.init(udpKey, sessionId)) {
                            return;
                        }

                        UdpHelloPacket helloPkt{};
                        helloPkt.magic = kProtoMagic;
                        helloPkt.type = static_cast<uint8_t>(UdpPktType::Hello);
                        helloPkt.sessionId = sessionId;
                        makeUdpHelloAuthTag(udpKey, sessionId, helloPkt.authTag);

                        auto sendHello = [&]() {
                            sendto(
                                udpSock.get(),
                                reinterpret_cast<const char*>(&helloPkt),
                                sizeof(helloPkt),
                                0,
                                reinterpret_cast<const sockaddr*>(&hostUdpAddr),
                                hostUdpAddrLen);
                        };
                        sendHello();

                        uint8_t buf[2048];
                        std::vector<uint8_t> h264;
                        uint64_t startUs = nowMicros();
                        uint64_t lastHelloUs = startUs;
                        bool fellBackToTcp = false;

                        while (sessionAlive.load() && running.load()) {
                            sockaddr_storage from{};
                            int fromLen = sizeof(from);
                            int n = recvfrom(udpSock.get(), reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                             reinterpret_cast<sockaddr*>(&from), &fromLen);
                            if (n > 0) {
                                receivedAnyUdp.store(true);
                                VideoFrameMeta meta{};
                                bool dropped = false;
                                if (receiver.pushDatagram(std::span<const uint8_t>(buf, static_cast<size_t>(n)), meta, h264, dropped)) {
                                    decodeAndRender(meta, h264);
                                }
                                if (dropped) {
                                    uint64_t now = nowMicros();
                                    uint64_t prev = lastPliUs.load();
                                    if (now - prev > 250000ull && lastPliUs.compare_exchange_strong(prev, now)) {
                                        tcp.sendEncrypted(MsgType::RequestKeyframe, {});
                                    }
                                }
                            } else {
                                uint64_t now = nowMicros();
                                if (!receivedAnyUdp.load()) {
                                    if (now - lastHelloUs > 400000ull && !fellBackToTcp) {
                                        sendHello();
                                        lastHelloUs = now;
                                    }
                                    if (now - startUs > 2500000ull && !fellBackToTcp) {
                                        // Fallback cleanly to TCP video if UDP blocked
                                        fellBackToTcp = true;
                                        usingUdp.store(false);
                                        QualityControlMsg q{};
                                        q.targetFps = cfg.fps;
                                        q.targetBitrateKbps = cfg.bitrateKbps;
                                        q.transportMode = static_cast<uint8_t>(VideoTransportMode::TcpOnly);
                                        tcp.sendEncrypted(MsgType::QualityControl, serializeStruct(q));
                                    }
                                }
                            }
                        }
                    });
                }
            }

            // Heartbeat & Stats Thread (Ping every 2s, update title every 1s)
            std::thread hbThread([&]() {
                uint64_t lastPingUs = 0;
                uint64_t lastStatUs = nowMicros();
                while (sessionAlive.load() && running.load()) {
                    Sleep(250);
                    uint64_t now = nowMicros();
                    if (now - lastPingUs >= 2000000ull) {
                        PingPongMsg p{now};
                        if (!tcp.sendEncrypted(MsgType::Ping, serializeStruct(p))) {
                            sessionAlive.store(false);
                            break;
                        }
                        lastPingUs = now;
                    }
                    if (now - lastStatUs >= 1000000ull) {
                        uint32_t f = framesDecoded.exchange(0);
                        fpsStat.store(f);
                        lastStatUs = now;

                        wchar_t titleBuf[256];
                        std::swprintf(
                            titleBuf,
                            std::size(titleBuf),
                            L"%hs | %ux%u | %u fps | %u ms | %ls",
                            cfg.host.c_str(),
                            remoteWidth.load(),
                            remoteHeight.load(),
                            fpsStat.load(),
                            rttMs.load(),
                            usingUdp.load() ? L"UDP" : L"TCP");
                        setStatus(titleBuf);
                    }
                }
            });

            // TCP Receive Loop (Pong, DisplayChanged, VideoFrameTcp, Disconnect)
            tcp.sendEncrypted(MsgType::RequestKeyframe, {});
            while (sessionAlive.load() && running.load()) {
                MsgType rType{};
                std::vector<uint8_t> rData;
                if (!tcp.recvEncrypted(rType, rData)) {
                    sessionAlive.store(false);
                    break;
                }
                switch (rType) {
                    case MsgType::VideoFrameTcp: {
                        if (rData.size() > sizeof(VideoFrameMeta)) {
                            VideoFrameMeta meta{};
                            std::memcpy(&meta, rData.data(), sizeof(meta));
                            decodeAndRender(
                                meta,
                                std::span<const uint8_t>(rData.data() + sizeof(meta), rData.size() - sizeof(meta)));
                        }
                        break;
                    }
                    case MsgType::Pong: {
                        PingPongMsg p{};
                        if (deserializeStruct(rData.data(), rData.size(), p)) {
                            uint64_t now = nowMicros();
                            if (now >= p.timestampUs) {
                                rttMs.store(static_cast<uint32_t>((now - p.timestampUs) / 1000ull));
                            }
                        }
                        break;
                    }
                    case MsgType::DisplayChanged: {
                        DisplayChangedMsg dc{};
                        if (deserializeStruct(rData.data(), rData.size(), dc)) {
                            std::lock_guard<std::mutex> lk(decoderMtx);
                            decoder.init(dc.width, dc.height);
                            remoteWidth.store(dc.width);
                            remoteHeight.store(dc.height);
                            tcp.sendEncrypted(MsgType::RequestKeyframe, {});
                        }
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

            sessionAlive.store(false);
            connected.store(false);
            {
                std::lock_guard<std::mutex> lk(tcpPtrMtx);
                activeTcp = nullptr;
            }
            tcp.close();
            udpSock.close();

            if (udpThread.joinable()) udpThread.join();
            if (hbThread.joinable()) hbThread.join();

            if (running.load() && !authFailed.load()) {
                setStatus(L"Connection lost. Reconnecting in 2s...");
                for (int i = 0; i < 20 && running.load(); ++i) Sleep(100);
            }
        }

        CoUninitialize();
    }
};

LRESULT CALLBACK viewerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* app = reinterpret_cast<ViewerApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        case WM_SIZE: {
            if (app && wParam != SIZE_MINIMIZED) {
                app->renderer.resize(LOWORD(lParam), HIWORD(lParam));
            }
            return 0;
        }
        case WM_APP_UPDATE_TITLE: {
            if (app) {
                std::wstring s;
                {
                    std::lock_guard<std::mutex> lk(app->titleMtx);
                    s = app->statusText;
                }
                std::wstring title = L"AeroDes — " + s + L"  [Ctrl+Alt+F: Fullscreen | K: Keyframe | V: Clipboard]";
                SetWindowTextW(hwnd, title.c_str());
            }
            return 0;
        }
        case WM_APP_AUTH_FAILED: {
            MessageBoxW(hwnd, L"Authentication failed (wrong password or host mismatch).", L"AeroDes", MB_ICONERROR);
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (app && app->connected.load()) {
                uint16_t nx = 0, ny = 0;
                if (app->renderer.mapWindowToRemote(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), nx, ny)) {
                    aerodes::MouseMoveMsg m{nx, ny};
                    app->sendControl(aerodes::MsgType::MouseMove, aerodes::serializeStruct(m));
                }
            }
            return 0;
        }
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP: {
            if (app && app->connected.load()) {
                uint16_t nx = 0, ny = 0;
                if (app->renderer.mapWindowToRemote(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), nx, ny)) {
                    aerodes::MouseButtonMsg m{};
                    m.normX = nx;
                    m.normY = ny;
                    switch (msg) {
                        case WM_LBUTTONDOWN: m.button = aerodes::kMouseBtnLeft; m.isDown = 1; SetCapture(hwnd); break;
                        case WM_LBUTTONUP:   m.button = aerodes::kMouseBtnLeft; m.isDown = 0; ReleaseCapture(); break;
                        case WM_RBUTTONDOWN: m.button = aerodes::kMouseBtnRight; m.isDown = 1; break;
                        case WM_RBUTTONUP:   m.button = aerodes::kMouseBtnRight; m.isDown = 0; break;
                        case WM_MBUTTONDOWN: m.button = aerodes::kMouseBtnMiddle; m.isDown = 1; break;
                        case WM_MBUTTONUP:   m.button = aerodes::kMouseBtnMiddle; m.isDown = 0; break;
                        case WM_XBUTTONDOWN:
                            m.button = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? aerodes::kMouseBtnX1 : aerodes::kMouseBtnX2;
                            m.isDown = 1;
                            break;
                        case WM_XBUTTONUP:
                            m.button = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? aerodes::kMouseBtnX1 : aerodes::kMouseBtnX2;
                            m.isDown = 0;
                            break;
                    }
                    app->sendControl(aerodes::MsgType::MouseButton, aerodes::serializeStruct(m));
                }
            }
            return 0;
        }
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            if (app && app->connected.load()) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                uint16_t nx = 0, ny = 0;
                if (app->renderer.mapWindowToRemote(pt.x, pt.y, nx, ny)) {
                    aerodes::MouseWheelMsg m{};
                    m.delta = GET_WHEEL_DELTA_WPARAM(wParam);
                    m.isHorizontal = (msg == WM_MOUSEHWHEEL) ? 1 : 0;
                    m.normX = nx;
                    m.normY = ny;
                    app->sendControl(aerodes::MsgType::MouseWheel, aerodes::serializeStruct(m));
                }
            }
            return 0;
        }
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP: {
            if (!app) break;
            const bool isUp = (msg == WM_KEYUP || msg == WM_SYSKEYUP);
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;

            if (!isUp && ctrl && alt) {
                if (wParam == 'F') {
                    app->toggleFullscreen();
                    return 0;
                }
                if (wParam == 'K') {
                    app->sendControl(aerodes::MsgType::RequestKeyframe, {});
                    return 0;
                }
                if (wParam == 'V') {
                    std::string clip = getClientClipboardUtf8();
                    if (!clip.empty() && clip.size() <= 1024 * 1024) {
                        std::vector<uint8_t> bytes(clip.begin(), clip.end());
                        app->sendControl(aerodes::MsgType::ClipboardText, bytes);
                    }
                    return 0;
                }
                if (wParam == 'Q') {
                    DestroyWindow(hwnd);
                    return 0;
                }
            }

            if (app->connected.load()) {
                aerodes::KeyEventMsg m{};
                m.scanCode = static_cast<uint16_t>((lParam >> 16) & 0xFF);
                m.vkCode = static_cast<uint16_t>(wParam & 0xFFFF);
                if (isUp) m.flags |= aerodes::kKeyFlagUp;
                if ((lParam & (1LL << 24)) != 0) m.flags |= aerodes::kKeyFlagExtended;
                app->sendControl(aerodes::MsgType::KeyEvent, aerodes::serializeStruct(m));
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool parseCommandLine(ClientConfig& cfg, bool& hasAllRequired) {
    hasAllRequired = false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;

    bool gotHost = false;
    bool gotPass = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if ((arg == L"--host" || arg == L"-h") && i + 1 < argc) {
            cfg.host = wideToUtf8(argv[++i]);
            gotHost = true;
        } else if (arg == L"--port" && i + 1 < argc) {
            cfg.port = static_cast<uint16_t>(std::clamp(_wtoi(argv[++i]), 1, 65535));
        } else if ((arg == L"--password" || arg == L"-p") && i + 1 < argc) {
            cfg.password = wideToUtf8(argv[++i]);
            gotPass = true;
        } else if (arg == L"--fps" && i + 1 < argc) {
            cfg.fps = static_cast<uint16_t>(std::clamp(_wtoi(argv[++i]), 10, 60));
        } else if (arg == L"--bitrate" && i + 1 < argc) {
            cfg.bitrateKbps = static_cast<uint16_t>(std::clamp(_wtoi(argv[++i]), 500, 30000));
        } else if (arg == L"--tcp-video") {
            cfg.tcpVideoOnly = true;
        }
    }
    LocalFree(argv);
    hasAllRequired = (gotHost && gotPass);
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        timeEndPeriod(1);
        return 1;
    }
    if (FAILED(MFStartup(MF_VERSION))) {
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    aerodes::WsaScope wsa;
    if (!wsa.ok()) {
        MFShutdown();
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    ViewerApp app;
    bool cliComplete = false;
    parseCommandLine(app.cfg, cliComplete);
    if (!cliComplete) {
        if (!showConnectDialog(hInst, app.cfg)) {
            MFShutdown();
            CoUninitialize();
            timeEndPeriod(1);
            return 0;
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = viewerWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = L"AeroDesViewerWindow";
    RegisterClassExW(&wc);

    app.hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"AeroDes — Connecting...",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 760,
        nullptr, nullptr, hInst, &app);
    if (!app.hwnd) {
        MFShutdown();
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    RECT rc{};
    GetClientRect(app.hwnd, &rc);
    if (!app.renderer.init(app.hwnd, static_cast<uint32_t>(rc.right - rc.left), static_cast<uint32_t>(rc.bottom - rc.top))) {
        MessageBoxW(app.hwnd, L"Failed to initialize Direct3D 11 renderer.", L"AeroDes", MB_ICONERROR);
        DestroyWindow(app.hwnd);
        MFShutdown();
        CoUninitialize();
        timeEndPeriod(1);
        return 1;
    }

    ShowWindow(app.hwnd, nCmdShow);
    UpdateWindow(app.hwnd);

    app.startNetworkLoop();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    app.stop();
    app.renderer.reset();

    MFShutdown();
    CoUninitialize();
    timeEndPeriod(1);
    return 0;
}

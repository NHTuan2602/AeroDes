// C:\Users\tuan\Desktop\AeroDes\src\common\protocol.hpp
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace aerodes {

constexpr uint32_t kProtoMagic = 0x44524541u; // "AERD"
constexpr uint16_t kProtoVersion = 1;
constexpr uint16_t kDefaultPort = 48100;
constexpr uint32_t kMaxPacketBytes = 8u * 1024u * 1024u;
constexpr uint16_t kUdpMaxFragPayload = 1150;
constexpr uint32_t kPbkdf2Iterations = 100000;

enum class MsgType : uint8_t {
    HelloChallenge  = 1,
    AuthResponse    = 2,
    AuthResult      = 3,

    MouseMove       = 10,
    MouseButton     = 11,
    MouseWheel      = 12,
    KeyEvent        = 13,
    ClipboardText   = 14,
    RequestKeyframe = 15,
    QualityControl  = 16,
    Ping            = 17,
    Pong            = 18,
    VideoFrameTcp   = 19,
    DisplayChanged  = 20,
    Disconnect      = 21,
    ReleaseKeys     = 22,
};

enum class QualityPreset : uint8_t {
    Custom       = 0,
    StrongFullHd = 1, // 1080p, 60 fps, 8000 kbps
    WeakLowRes   = 2, // 480p,  30 fps, 1500 kbps
    GameplayMid  = 3, // 720p,  60 fps, 4500 kbps
};

struct QualityPresetSpec {
    QualityPreset id;
    uint16_t maxHeight;
    uint16_t fps;
    uint16_t bitrateKbps;
    const char* shortName;
};

inline QualityPresetSpec getPresetSpec(QualityPreset preset) {
    switch (preset) {
        case QualityPreset::StrongFullHd:
            return {QualityPreset::StrongFullHd, 1080, 60, 8000, "1080p60"};
        case QualityPreset::WeakLowRes:
            return {QualityPreset::WeakLowRes, 480, 30, 1500, "480p30"};
        case QualityPreset::GameplayMid:
            return {QualityPreset::GameplayMid, 720, 60, 4500, "720p60-Game"};
        default:
            return {QualityPreset::Custom, 0, 60, 6000, "Custom"};
    }
}

enum class UdpPktType : uint8_t {
    Hello     = 1,
    VideoFrag = 2,
};

enum class VideoTransportMode : uint8_t {
    UdpPreferred = 0,
    TcpOnly      = 1,
};

constexpr uint8_t kVideoFlagKeyframe = 0x01;

constexpr uint8_t kMouseBtnLeft   = 1;
constexpr uint8_t kMouseBtnRight  = 2;
constexpr uint8_t kMouseBtnMiddle = 3;
constexpr uint8_t kMouseBtnX1     = 4;
constexpr uint8_t kMouseBtnX2     = 5;

constexpr uint16_t kKeyFlagUp       = 0x0001;
constexpr uint16_t kKeyFlagExtended = 0x0002;

#pragma pack(push, 1)

struct HelloChallengeMsg {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    uint8_t  salt[32];
    uint8_t  serverNonce[32];
    uint32_t width;
    uint32_t height;
    uint16_t fps;
    uint16_t flags;
};

struct AuthResponseMsg {
    uint8_t  clientNonce[32];
    uint8_t  clientProof[32];
    uint16_t desiredFps;
    uint16_t desiredBitrateKbps;
    uint8_t  transportMode;   // VideoTransportMode
    uint16_t targetMaxHeight; // 0 = native, 1080 = Full HD, 720 = Gameplay, 480 = Weak net
    uint8_t  presetId;        // QualityPreset
};

struct AuthResultMsg {
    uint8_t  ok;
    uint8_t  transportMode;
    uint16_t reserved;
    uint32_t sessionId;
    uint32_t width;
    uint32_t height;
    uint8_t  serverProof[32];
};

struct MouseMoveMsg {
    uint16_t normX; // 0..65535
    uint16_t normY; // 0..65535
};

struct MouseButtonMsg {
    uint8_t  button; // kMouseBtn*
    uint8_t  isDown; // 1 = down, 0 = up
    uint16_t normX;
    uint16_t normY;
};

struct MouseWheelMsg {
    int16_t  delta;
    uint8_t  isHorizontal;
    uint8_t  reserved;
    uint16_t normX;
    uint16_t normY;
};

struct KeyEventMsg {
    uint16_t scanCode;
    uint16_t flags; // kKeyFlag*
    uint16_t vkCode;
    uint16_t reserved;
};

struct QualityControlMsg {
    uint16_t targetFps;
    uint16_t targetBitrateKbps;
    uint8_t  transportMode;   // VideoTransportMode
    uint16_t targetMaxHeight; // 0 = native, 1080 = Full HD, 720 = Gameplay, 480 = Weak net
    uint8_t  presetId;        // QualityPreset
};

struct PingPongMsg {
    uint64_t timestampUs;
};

struct DisplayChangedMsg {
    uint32_t width;
    uint32_t height;
};

struct VideoFrameMeta {
    uint32_t frameId;
    uint64_t timestampUs;
    uint8_t  flags; // kVideoFlagKeyframe
    uint8_t  reserved[3];
};

struct UdpHelloPacket {
    uint32_t magic;
    uint8_t  type; // UdpPktType::Hello
    uint8_t  reserved[3];
    uint32_t sessionId;
    uint8_t  authTag[32];
};

struct UdpVideoFragHeader {
    uint32_t magic;
    uint8_t  type; // UdpPktType::VideoFrag
    uint8_t  flags;
    uint16_t payloadLen;
    uint32_t sessionId;
    uint32_t frameId;
    uint16_t fragIdx;
    uint16_t fragCount;
};

#pragma pack(pop)

template <typename T>
inline std::vector<uint8_t> serializeStruct(const T& obj) {
    std::vector<uint8_t> out(sizeof(T));
    std::memcpy(out.data(), &obj, sizeof(T));
    return out;
}

template <typename T>
inline bool deserializeStruct(const uint8_t* data, size_t size, T& out) {
    if (size < sizeof(T)) {
        return false;
    }
    std::memcpy(&out, data, sizeof(T));
    return true;
}

} // namespace aerodes

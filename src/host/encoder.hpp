// C:\Users\tuan\Desktop\AeroDes\src\host\encoder.hpp
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>
#include <wrl/client.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace aerodes {

using Microsoft::WRL::ComPtr;

class H264Encoder {
public:
    H264Encoder() = default;
    ~H264Encoder() { reset(); }

    bool init(
        uint32_t width,
        uint32_t height,
        uint32_t fps,
        uint32_t bitrateKbps,
        bool preferHardware,
        std::string& outInfo);

    void reset();

    bool encode(
        std::span<const uint8_t> nv12Frame,
        uint64_t timestampHns,
        bool forceKeyframe,
        std::vector<uint8_t>& outH264,
        bool& outIsKeyframe);

    bool setBitrate(uint32_t bitrateKbps);
    void requestKeyframe();

    bool isHardware() const { return isHardware_; }
    std::string encoderName() const { return encoderName_; }

private:
    bool tryInitMft(
        ComPtr<IMFTransform> mft,
        const std::string& name,
        bool hardware,
        uint32_t width,
        uint32_t height,
        uint32_t fps,
        uint32_t bitrateKbps);

    bool encodeSync(IMFSample* inputSample, std::vector<uint8_t>& outH264, bool& outIsKeyframe);
    bool encodeAsync(IMFSample* inputSample, std::vector<uint8_t>& outH264, bool& outIsKeyframe);
    bool pullOutputSample(std::vector<uint8_t>& outH264, bool& outIsKeyframe);
    static bool containsIdrOrSps(std::span<const uint8_t> annexB);

    ComPtr<IMFTransform> mft_;
    ComPtr<IMFMediaEventGenerator> eventGen_;
    ComPtr<ICodecAPI> codecApi_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t fps_ = 60;
    uint64_t frameDurationHns_ = 166666;
    bool isAsync_ = false;
    bool isHardware_ = false;
    bool providesSamples_ = false;
    uint32_t outputBufferSize_ = 0;
    std::string encoderName_;
};

} // namespace aerodes

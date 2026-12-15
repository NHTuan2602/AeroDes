// C:\Users\tuan\Desktop\AeroDes\src\client\decoder.hpp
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
#include <vector>

namespace aerodes {

using Microsoft::WRL::ComPtr;

struct DecodedNv12Frame {
    uint32_t width = 0;       // Visible display width
    uint32_t height = 0;      // Visible display height
    std::vector<uint8_t> nv12; // Tightly packed Y (width*height) + UV (width*height/2)
};

class H264Decoder {
public:
    H264Decoder() = default;
    ~H264Decoder() { reset(); }

    bool init(uint32_t initialWidth, uint32_t initialHeight);
    void reset();
    void flush();

    // Feed an H.264 Annex-B Access Unit. Returns true if a decoded frame was produced.
    bool decode(std::span<const uint8_t> h264Data, uint64_t timestampHns, DecodedNv12Frame& outFrame);

    uint32_t displayWidth() const { return dispWidth_; }
    uint32_t displayHeight() const { return dispHeight_; }

private:
    bool configureOutputType();
    bool extractNv12(IMFSample* sample, DecodedNv12Frame& outFrame);

    ComPtr<IMFTransform> mft_;
    uint32_t codedWidth_ = 0;
    uint32_t codedHeight_ = 0;
    uint32_t dispWidth_ = 0;
    uint32_t dispHeight_ = 0;
    uint32_t stride_ = 0;
    uint32_t outputBufSize_ = 0;
    bool providesSamples_ = false;
};

} // namespace aerodes

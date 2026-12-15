// C:\Users\tuan\Desktop\AeroDes\src\host\encoder.cpp
#include "host/encoder.hpp"

#include <mferror.h>
#include <strmif.h>
#include <wmcodecdsp.h>
#include <cstring>

namespace aerodes {

namespace {

std::string wideToUtf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) {
        return {};
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::string getFriendlyName(IMFActivate* act) {
    wchar_t* name = nullptr;
    UINT32 cch = 0;
    if (SUCCEEDED(act->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &cch)) && name) {
        std::string s = wideToUtf8(name);
        CoTaskMemFree(name);
        return s;
    }
    return "Unknown H264 MFT";
}

} // namespace

void H264Encoder::reset() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    codecApi_.Reset();
    eventGen_.Reset();
    mft_.Reset();
    isAsync_ = false;
    isHardware_ = false;
    providesSamples_ = false;
    outputBufferSize_ = 0;
    encoderName_.clear();
}

bool H264Encoder::init(
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    uint32_t bitrateKbps,
    bool preferHardware,
    std::string& outInfo) {
    reset();

    MFT_REGISTER_TYPE_INFO inInfo{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO outInfoType{MFMediaType_Video, MFVideoFormat_H264};

    auto tryCategory = [&](UINT32 enumFlags, bool hardware) -> bool {
        IMFActivate** ppActivate = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFTEnumEx(
            MFT_CATEGORY_VIDEO_ENCODER,
            enumFlags,
            &inInfo,
            &outInfoType,
            &ppActivate,
            &count);
        if (FAILED(hr) || count == 0) {
            if (ppActivate) {
                CoTaskMemFree(ppActivate);
            }
            return false;
        }

        bool ok = false;
        for (UINT32 i = 0; i < count && !ok; ++i) {
            std::string name = getFriendlyName(ppActivate[i]);
            ComPtr<IMFTransform> mft;
            if (SUCCEEDED(ppActivate[i]->ActivateObject(IID_PPV_ARGS(&mft)))) {
                if (tryInitMft(mft, name, hardware, width, height, fps, bitrateKbps)) {
                    ok = true;
                } else {
                    ppActivate[i]->ShutdownObject();
                }
            }
        }

        for (UINT32 i = 0; i < count; ++i) {
            ppActivate[i]->Release();
        }
        CoTaskMemFree(ppActivate);
        return ok;
    };

    if (preferHardware) {
        if (tryCategory(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, true)) {
            outInfo = "Hardware: " + encoderName_;
            return true;
        }
    }

    if (tryCategory(MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, false)) {
        outInfo = "Software: " + encoderName_;
        return true;
    }

    // Explicit fallback to built-in Windows H.264 Software Encoder MFT
    ComPtr<IMFTransform> swMft;
    if (SUCCEEDED(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&swMft)))) {
        if (tryInitMft(swMft, "Microsoft H264 Video Encoder MFT", false, width, height, fps, bitrateKbps)) {
            outInfo = "Software: " + encoderName_;
            return true;
        }
    }

    outInfo = "No compatible Media Foundation H.264 encoder found";
    return false;
}

bool H264Encoder::tryInitMft(
    ComPtr<IMFTransform> mft,
    const std::string& name,
    bool hardware,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    uint32_t bitrateKbps) {
    reset();

    ComPtr<IMFAttributes> attrs;
    UINT32 asyncVal = 0;
    if (SUCCEEDED(mft->GetAttributes(&attrs)) && attrs) {
        attrs->GetUINT32(MF_TRANSFORM_ASYNC, &asyncVal);
        if (asyncVal) {
            if (FAILED(attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE))) {
                return false;
            }
        }
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }

    isAsync_ = (asyncVal != 0);
    if (isAsync_) {
        if (FAILED(mft.As(&eventGen_))) {
            return false;
        }
    }

    mft.As(&codecApi_);
    if (codecApi_) {
        VARIANT v{};
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codecApi_->SetValue(&CODECAPI_AVLowLatencyMode, &v);

        v.vt = VT_UI4;
        v.ulVal = eAVEncCommonRateControlMode_LowDelayVBR;
        if (FAILED(codecApi_->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v))) {
            v.ulVal = eAVEncCommonRateControlMode_CBR;
            codecApi_->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);
        }

        v.vt = VT_UI4;
        v.ulVal = bitrateKbps * 1000u;
        codecApi_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);

        v.vt = VT_UI4;
        v.ulVal = fps * 2; // 2-second GOP
        codecApi_->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);

        v.vt = VT_UI4;
        v.ulVal = 0; // No B-frames for minimum latency
        codecApi_->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &v);
    }

    // 1. Configure Output Media Type (H.264) BEFORE Input Type
    ComPtr<IMFMediaType> outType;
    if (FAILED(MFCreateMediaType(&outType))) {
        return false;
    }
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, bitrateKbps * 1000u);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    if (FAILED(mft->SetOutputType(0, outType.Get(), 0))) {
        outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);
        if (FAILED(mft->SetOutputType(0, outType.Get(), 0))) {
            return false;
        }
    }

    // 2. Configure Input Media Type (NV12)
    ComPtr<IMFMediaType> inType;
    if (FAILED(MFCreateMediaType(&inType))) {
        return false;
    }
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    inType->SetUINT32(MF_MT_DEFAULT_STRIDE, width);

    if (FAILED(mft->SetInputType(0, inType.Get(), 0))) {
        return false;
    }

    MFT_OUTPUT_STREAM_INFO outStreamInfo{};
    if (FAILED(mft->GetOutputStreamInfo(0, &outStreamInfo))) {
        return false;
    }
    providesSamples_ =
        ((outStreamInfo.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0);
    outputBufferSize_ = outStreamInfo.cbSize > 0 ? outStreamInfo.cbSize : (width * height * 2);

    if (FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0))) {
        return false;
    }
    if (FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0))) {
        return false;
    }

    mft_ = mft;
    width_ = width;
    height_ = height;
    fps_ = fps;
    frameDurationHns_ = 10000000ull / (fps > 0 ? fps : 60);
    isHardware_ = hardware;
    encoderName_ = name;
    return true;
}

bool H264Encoder::setBitrate(uint32_t bitrateKbps) {
    if (!codecApi_) {
        return false;
    }
    VARIANT v{};
    v.vt = VT_UI4;
    v.ulVal = bitrateKbps * 1000u;
    return SUCCEEDED(codecApi_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v));
}

void H264Encoder::requestKeyframe() {
    if (!codecApi_) {
        return;
    }
    VARIANT v{};
    v.vt = VT_UI4;
    v.ulVal = 1;
    codecApi_->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
}

bool H264Encoder::containsIdrOrSps(std::span<const uint8_t> annexB) {
    for (size_t i = 0; i + 4 < annexB.size(); ++i) {
        if (annexB[i] == 0x00 && annexB[i + 1] == 0x00) {
            size_t nalPos = 0;
            if (annexB[i + 2] == 0x01) {
                nalPos = i + 3;
            } else if (annexB[i + 2] == 0x00 && annexB[i + 3] == 0x01) {
                nalPos = i + 4;
            }
            if (nalPos > 0 && nalPos < annexB.size()) {
                uint8_t nalType = annexB[nalPos] & 0x1F;
                if (nalType == 5 || nalType == 7) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool H264Encoder::encode(
    std::span<const uint8_t> nv12Frame,
    uint64_t timestampHns,
    bool forceKeyframe,
    std::vector<uint8_t>& outH264,
    bool& outIsKeyframe) {
    outH264.clear();
    outIsKeyframe = false;

    const size_t expected = static_cast<size_t>(width_) * height_ * 3 / 2;
    if (!mft_ || nv12Frame.size() < expected) {
        return false;
    }

    if (forceKeyframe) {
        requestKeyframe();
    }

    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(expected), &buf))) {
        return false;
    }

    BYTE* dst = nullptr;
    if (FAILED(buf->Lock(&dst, nullptr, nullptr))) {
        return false;
    }
    std::memcpy(dst, nv12Frame.data(), expected);
    buf->Unlock();
    buf->SetCurrentLength(static_cast<DWORD>(expected));

    ComPtr<IMFSample> sample;
    if (FAILED(MFCreateSample(&sample))) {
        return false;
    }
    sample->AddBuffer(buf.Get());
    sample->SetSampleTime(static_cast<LONGLONG>(timestampHns));
    sample->SetSampleDuration(static_cast<LONGLONG>(frameDurationHns_));

    if (isAsync_) {
        return encodeAsync(sample.Get(), outH264, outIsKeyframe);
    }
    return encodeSync(sample.Get(), outH264, outIsKeyframe);
}

bool H264Encoder::pullOutputSample(std::vector<uint8_t>& outH264, bool& outIsKeyframe) {
    MFT_OUTPUT_DATA_BUFFER outData{};
    ComPtr<IMFSample> allocatedSample;
    if (!providesSamples_) {
        ComPtr<IMFMediaBuffer> outBuf;
        if (FAILED(MFCreateMemoryBuffer(outputBufferSize_, &outBuf))) {
            return false;
        }
        if (FAILED(MFCreateSample(&allocatedSample))) {
            return false;
        }
        allocatedSample->AddBuffer(outBuf.Get());
        outData.pSample = allocatedSample.Get();
    }

    DWORD status = 0;
    HRESULT hr = mft_->ProcessOutput(0, 1, &outData, &status);
    if (outData.pEvents) {
        outData.pEvents->Release();
        outData.pEvents = nullptr;
    }

    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
        return false;
    }
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        ComPtr<IMFMediaType> newType;
        if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, &newType))) {
            mft_->SetOutputType(0, newType.Get(), 0);
        }
        return false;
    }
    if (FAILED(hr) || !outData.pSample) {
        return false;
    }

    ComPtr<IMFSample> sampleHolder;
    if (providesSamples_) {
        sampleHolder.Attach(outData.pSample);
    } else {
        sampleHolder = allocatedSample;
    }

    UINT32 cleanPoint = 0;
    sampleHolder->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint);

    ComPtr<IMFMediaBuffer> contiguous;
    if (FAILED(sampleHolder->ConvertToContiguousBuffer(&contiguous))) {
        return false;
    }

    BYTE* data = nullptr;
    DWORD dataLen = 0;
    if (FAILED(contiguous->Lock(&data, nullptr, &dataLen))) {
        return false;
    }

    if (data && dataLen > 0) {
        outH264.assign(data, data + dataLen);
        outIsKeyframe = (cleanPoint != 0) || containsIdrOrSps(outH264);
    }
    contiguous->Unlock();
    return !outH264.empty();
}

bool H264Encoder::encodeSync(IMFSample* inputSample, std::vector<uint8_t>& outH264, bool& outIsKeyframe) {
    HRESULT hr = mft_->ProcessInput(0, inputSample, 0);
    if (hr == MF_E_NOTACCEPTING) {
        pullOutputSample(outH264, outIsKeyframe);
        hr = mft_->ProcessInput(0, inputSample, 0);
    }
    if (FAILED(hr)) {
        return false;
    }

    std::vector<uint8_t> chunk;
    bool chunkKey = false;
    while (pullOutputSample(chunk, chunkKey)) {
        outH264.insert(outH264.end(), chunk.begin(), chunk.end());
        outIsKeyframe = outIsKeyframe || chunkKey;
        chunk.clear();
        chunkKey = false;
    }
    return true;
}

bool H264Encoder::encodeAsync(IMFSample* inputSample, std::vector<uint8_t>& outH264, bool& outIsKeyframe) {
    bool inputFed = false;
    for (int iter = 0; iter < 32; ++iter) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = eventGen_->GetEvent(0, &ev);
        if (FAILED(hr) || !ev) {
            return false;
        }
        MediaEventType evType = MEUnknown;
        ev->GetType(&evType);

        if (evType == METransformNeedInput) {
            if (!inputFed) {
                if (FAILED(mft_->ProcessInput(0, inputSample, 0))) {
                    return false;
                }
                inputFed = true;
            } else {
                // Encoder buffered the frame and wants the next one
                return true;
            }
        } else if (evType == METransformHaveOutput) {
            std::vector<uint8_t> chunk;
            bool chunkKey = false;
            if (pullOutputSample(chunk, chunkKey)) {
                outH264.insert(outH264.end(), chunk.begin(), chunk.end());
                outIsKeyframe = outIsKeyframe || chunkKey;
            }
            if (inputFed && !outH264.empty()) {
                return true;
            }
        } else if (evType == MEError) {
            return false;
        }
    }
    return inputFed;
}

} // namespace aerodes

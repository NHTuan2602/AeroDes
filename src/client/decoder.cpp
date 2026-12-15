// C:\Users\tuan\Desktop\AeroDes\src\client\decoder.cpp
#include "client/decoder.hpp"

#include <mferror.h>
#include <strmif.h>
#include <wmcodecdsp.h>

#include <algorithm>
#include <cstring>

namespace aerodes {

void H264Decoder::reset() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    mft_.Reset();
    codedWidth_ = codedHeight_ = 0;
    dispWidth_ = dispHeight_ = 0;
    stride_ = 0;
    outputBufSize_ = 0;
    providesSamples_ = false;
}

void H264Decoder::flush() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
}

bool H264Decoder::init(uint32_t initialWidth, uint32_t initialHeight) {
    reset();

    if (FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_)))) {
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(mft_->GetAttributes(&attrs)) && attrs) {
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }

    ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(mft_.As(&codecApi)) && codecApi) {
        VARIANT v{};
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &v);
    }

    ComPtr<IMFMediaType> inType;
    if (FAILED(MFCreateMediaType(&inType))) {
        reset();
        return false;
    }
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (initialWidth >= 16 && initialHeight >= 16) {
        MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, initialWidth, initialHeight);
    }

    if (FAILED(mft_->SetInputType(0, inType.Get(), 0))) {
        reset();
        return false;
    }

    if (!configureOutputType()) {
        reset();
        return false;
    }

    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

bool H264Decoder::configureOutputType() {
    for (DWORD idx = 0;; ++idx) {
        ComPtr<IMFMediaType> outType;
        HRESULT hr = mft_->GetOutputAvailableType(0, idx, &outType);
        if (hr == MF_E_NO_MORE_TYPES || FAILED(hr)) {
            return false;
        }
        GUID subtype{};
        if (SUCCEEDED(outType->GetGUID(MF_MT_SUBTYPE, &subtype)) && subtype == MFVideoFormat_NV12) {
            if (FAILED(mft_->SetOutputType(0, outType.Get(), 0))) {
                continue;
            }

            UINT32 w = 0, h = 0;
            MFGetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, &w, &h);
            codedWidth_ = w;
            codedHeight_ = h;
            dispWidth_ = w;
            dispHeight_ = h;

            MFVideoArea area{};
            UINT32 areaSize = 0;
            if (SUCCEEDED(outType->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), &areaSize)) &&
                areaSize == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
                dispWidth_ = static_cast<uint32_t>(area.Area.cx);
                dispHeight_ = static_cast<uint32_t>(area.Area.cy);
            }

            UINT32 s = 0;
            if (SUCCEEDED(outType->GetUINT32(MF_MT_DEFAULT_STRIDE, &s)) && s > 0) {
                stride_ = s;
            } else {
                stride_ = codedWidth_;
            }

            MFT_OUTPUT_STREAM_INFO info{};
            if (SUCCEEDED(mft_->GetOutputStreamInfo(0, &info))) {
                providesSamples_ =
                    ((info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0);
                outputBufSize_ = info.cbSize > 0 ? info.cbSize : (codedWidth_ * codedHeight_ * 3 / 2);
            }
            return true;
        }
    }
}

bool H264Decoder::extractNv12(IMFSample* sample, DecodedNv12Frame& outFrame) {
    if (!sample || dispWidth_ < 2 || dispHeight_ < 2 || codedHeight_ < dispHeight_) {
        return false;
    }

    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(sample->ConvertToContiguousBuffer(&buf))) {
        return false;
    }

    const uint32_t w = dispWidth_ & ~1u;
    const uint32_t h = dispHeight_ & ~1u;
    const size_t ySize = static_cast<size_t>(w) * h;
    outFrame.width = w;
    outFrame.height = h;
    outFrame.nv12.resize(ySize + ySize / 2);

    ComPtr<IMF2DBuffer> buf2d;
    if (SUCCEEDED(buf.As(&buf2d)) && buf2d) {
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        if (FAILED(buf2d->Lock2D(&scan0, &pitch))) {
            return false;
        }
        const uint32_t rowStride = pitch > 0 ? static_cast<uint32_t>(pitch) : stride_;
        for (uint32_t y = 0; y < h; ++y) {
            std::memcpy(outFrame.nv12.data() + static_cast<size_t>(y) * w, scan0 + static_cast<size_t>(y) * rowStride, w);
        }
        const uint8_t* srcUV = scan0 + static_cast<size_t>(codedHeight_) * rowStride;
        uint8_t* dstUV = outFrame.nv12.data() + ySize;
        for (uint32_t y = 0; y < h / 2; ++y) {
            std::memcpy(dstUV + static_cast<size_t>(y) * w, srcUV + static_cast<size_t>(y) * rowStride, w);
        }
        buf2d->Unlock2D();
        return true;
    }

    BYTE* data = nullptr;
    DWORD dataLen = 0;
    if (FAILED(buf->Lock(&data, nullptr, &dataLen))) {
        return false;
    }
    const uint32_t rowStride = std::max(stride_, codedWidth_);
    const size_t minNeeded = static_cast<size_t>(codedHeight_) * rowStride + static_cast<size_t>(h / 2) * rowStride;
    if (dataLen < minNeeded) {
        buf->Unlock();
        return false;
    }

    for (uint32_t y = 0; y < h; ++y) {
        std::memcpy(outFrame.nv12.data() + static_cast<size_t>(y) * w, data + static_cast<size_t>(y) * rowStride, w);
    }
    const uint8_t* srcUV = data + static_cast<size_t>(codedHeight_) * rowStride;
    uint8_t* dstUV = outFrame.nv12.data() + ySize;
    for (uint32_t y = 0; y < h / 2; ++y) {
        std::memcpy(dstUV + static_cast<size_t>(y) * w, srcUV + static_cast<size_t>(y) * rowStride, w);
    }
    buf->Unlock();
    return true;
}

bool H264Decoder::decode(std::span<const uint8_t> h264Data, uint64_t timestampHns, DecodedNv12Frame& outFrame) {
    if (!mft_ || h264Data.empty()) {
        return false;
    }

    ComPtr<IMFMediaBuffer> inBuf;
    if (FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(h264Data.size()), &inBuf))) {
        return false;
    }
    BYTE* dst = nullptr;
    if (FAILED(inBuf->Lock(&dst, nullptr, nullptr))) {
        return false;
    }
    std::memcpy(dst, h264Data.data(), h264Data.size());
    inBuf->Unlock();
    inBuf->SetCurrentLength(static_cast<DWORD>(h264Data.size()));

    ComPtr<IMFSample> inSample;
    if (FAILED(MFCreateSample(&inSample))) {
        return false;
    }
    inSample->AddBuffer(inBuf.Get());
    inSample->SetSampleTime(static_cast<LONGLONG>(timestampHns));

    HRESULT hr = mft_->ProcessInput(0, inSample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        // Drain one pending output then retry input
        DecodedNv12Frame dummy;
        MFT_OUTPUT_DATA_BUFFER drain{};
        DWORD st = 0;
        mft_->ProcessOutput(0, 1, &drain, &st);
        if (drain.pSample) drain.pSample->Release();
        if (drain.pEvents) drain.pEvents->Release();
        hr = mft_->ProcessInput(0, inSample.Get(), 0);
    }
    if (FAILED(hr)) {
        return false;
    }

    bool gotFrame = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
        MFT_OUTPUT_DATA_BUFFER outData{};
        ComPtr<IMFSample> allocSample;
        if (!providesSamples_) {
            ComPtr<IMFMediaBuffer> outBuf;
            if (FAILED(MFCreateMemoryBuffer(std::max<uint32_t>(outputBufSize_, 1920 * 1088 * 2), &outBuf))) {
                break;
            }
            if (FAILED(MFCreateSample(&allocSample))) {
                break;
            }
            allocSample->AddBuffer(outBuf.Get());
            outData.pSample = allocSample.Get();
        }

        DWORD status = 0;
        hr = mft_->ProcessOutput(0, 1, &outData, &status);
        if (outData.pEvents) {
            outData.pEvents->Release();
            outData.pEvents = nullptr;
        }

        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (!configureOutputType()) {
                break;
            }
            continue;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            break;
        }
        if (FAILED(hr) || !outData.pSample) {
            break;
        }

        ComPtr<IMFSample> sampleHolder;
        if (providesSamples_) {
            sampleHolder.Attach(outData.pSample);
        } else {
            sampleHolder = allocSample;
        }

        if (extractNv12(sampleHolder.Get(), outFrame)) {
            gotFrame = true;
        }
    }

    return gotFrame;
}

} // namespace aerodes

// C:\Users\tuan\Desktop\AeroDes\src\common\d3d_utils.hpp
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace aerodes {

using Microsoft::WRL::ComPtr;

inline uint32_t alignEven(uint32_t v) {
    v &= ~1u;
    return v < 16u ? 16u : v;
}

inline void computeScaledDimensions(
    uint32_t srcWidth,
    uint32_t srcHeight,
    uint32_t maxHeight,
    uint32_t& outWidth,
    uint32_t& outHeight) {
    const uint32_t sw = alignEven(srcWidth);
    const uint32_t sh = alignEven(srcHeight);
    if (maxHeight == 0 || sh <= maxHeight) {
        outWidth = sw;
        outHeight = sh;
        return;
    }
    outHeight = alignEven(maxHeight);
    const double scaledW = (static_cast<double>(sw) * static_cast<double>(outHeight)) / static_cast<double>(sh);
    outWidth = alignEven(static_cast<uint32_t>(scaledW + 0.5));
}

// GPU BGRA -> scaled NV12 converter via D3D11 VideoProcessor with CPU BT.709 fallback.
class BgraToNv12Converter {
public:
    bool init(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        uint32_t inWidth,
        uint32_t inHeight,
        uint32_t outWidth = 0,
        uint32_t outHeight = 0);

    bool setOutputSize(uint32_t outWidth, uint32_t outHeight);
    void reset();

    // Converts a GPU BGRA texture to tightly packed NV12 bytes (outWidth * outHeight * 3 / 2).
    bool convert(ID3D11Texture2D* bgraTex, std::vector<uint8_t>& outNv12);

    uint32_t inputWidth() const { return inWidth_; }
    uint32_t inputHeight() const { return inHeight_; }
    uint32_t width() const { return outWidth_; }
    uint32_t height() const { return outHeight_; }
    bool usingGpu() const { return useGpu_; }

private:
    bool initGpuPath();
    bool convertGpu(ID3D11Texture2D* bgraTex, std::vector<uint8_t>& outNv12);
    bool convertCpuFallback(ID3D11Texture2D* bgraTex, std::vector<uint8_t>& outNv12);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11VideoDevice> videoDevice_;
    ComPtr<ID3D11VideoContext> videoContext_;
    ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    ComPtr<ID3D11VideoProcessor> vp_;
    ComPtr<ID3D11Texture2D> bgraCopyTex_;
    ComPtr<ID3D11Texture2D> nv12GpuTex_;
    ComPtr<ID3D11Texture2D> nv12StagingTex_;
    ComPtr<ID3D11VideoProcessorInputView> inputView_;
    ComPtr<ID3D11VideoProcessorOutputView> outputView_;

    ComPtr<ID3D11Texture2D> cpuBgraStaging_;

    uint32_t inWidth_ = 0;
    uint32_t inHeight_ = 0;
    uint32_t outWidth_ = 0;
    uint32_t outHeight_ = 0;
    bool useGpu_ = false;
};

} // namespace aerodes

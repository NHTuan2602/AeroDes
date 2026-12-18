// C:\Users\tuan\Desktop\AeroDes\src\host\capture.hpp
#pragma once

#include "common/d3d_utils.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace aerodes {

enum class CaptureStatus {
    Ok,
    Timeout,
    AccessLost,
    Error,
};

class DxgiCapture {
public:
    DxgiCapture() = default;
    ~DxgiCapture() { reset(); }

    bool init(uint32_t monitorIndex, std::string& outError, uint32_t maxOutputHeight = 0);
    bool setMaxOutputHeight(uint32_t maxOutputHeight);
    void reset();

    CaptureStatus captureNv12(uint32_t timeoutMs, std::vector<uint8_t>& outNv12);

    uint32_t width() const { return converter_.width(); }
    uint32_t height() const { return converter_.height(); }
    uint32_t nativeWidth() const { return converter_.inputWidth(); }
    uint32_t nativeHeight() const { return converter_.inputHeight(); }
    RECT monitorRect() const { return monitorRect_; }
    bool usingGpuColorConvert() const { return converter_.usingGpu(); }
    std::string adapterName() const { return adapterName_; }

private:
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    BgraToNv12Converter converter_;
    RECT monitorRect_{0, 0, 1920, 1080};
    std::string adapterName_;
};

} // namespace aerodes

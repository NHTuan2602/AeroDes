// C:\Users\tuan\Desktop\AeroDes\src\common\d3d_utils.cpp
#include "common/d3d_utils.hpp"

#include <algorithm>
#include <cstring>

namespace aerodes {

bool BgraToNv12Converter::init(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    uint32_t width,
    uint32_t height) {
    reset();
    if (!device || !context || width < 16 || height < 16) {
        return false;
    }

    device_ = device;
    context_ = context;
    width_ = alignEven(width);
    height_ = alignEven(height);

    if (initGpuPath()) {
        useGpu_ = true;
        return true;
    }

    // Fallback: CPU staging texture for BGRA readback
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width_;
    desc.Height = height_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &cpuBgraStaging_))) {
        reset();
        return false;
    }

    useGpu_ = false;
    return true;
}

void BgraToNv12Converter::reset() {
    outputView_.Reset();
    inputView_.Reset();
    nv12StagingTex_.Reset();
    nv12GpuTex_.Reset();
    bgraCopyTex_.Reset();
    vp_.Reset();
    vpEnum_.Reset();
    videoContext_.Reset();
    videoDevice_.Reset();
    cpuBgraStaging_.Reset();
    context_.Reset();
    device_.Reset();
    width_ = 0;
    height_ = 0;
    useGpu_ = false;
}

bool BgraToNv12Converter::initGpuPath() {
    if (FAILED(device_.As(&videoDevice_)) || FAILED(context_.As(&videoContext_))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC contentDesc{};
    contentDesc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    contentDesc.InputWidth = width_;
    contentDesc.InputHeight = height_;
    contentDesc.OutputWidth = width_;
    contentDesc.OutputHeight = height_;
    contentDesc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&contentDesc, &vpEnum_))) {
        return false;
    }
    if (FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) {
        return false;
    }

    // Intermediate BGRA texture (needed because DXGI duplication texture may not allow VideoProcessor input directly)
    D3D11_TEXTURE2D_DESC bgraDesc{};
    bgraDesc.Width = width_;
    bgraDesc.Height = height_;
    bgraDesc.MipLevels = 1;
    bgraDesc.ArraySize = 1;
    bgraDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bgraDesc.SampleDesc.Count = 1;
    bgraDesc.Usage = D3D11_USAGE_DEFAULT;
    bgraDesc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&bgraDesc, nullptr, &bgraCopyTex_))) {
        return false;
    }

    D3D11_TEXTURE2D_DESC nv12Desc{};
    nv12Desc.Width = width_;
    nv12Desc.Height = height_;
    nv12Desc.MipLevels = 1;
    nv12Desc.ArraySize = 1;
    nv12Desc.Format = DXGI_FORMAT_NV12;
    nv12Desc.SampleDesc.Count = 1;
    nv12Desc.Usage = D3D11_USAGE_DEFAULT;
    nv12Desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&nv12Desc, nullptr, &nv12GpuTex_))) {
        return false;
    }

    D3D11_TEXTURE2D_DESC stagingDesc = nv12Desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device_->CreateTexture2D(&stagingDesc, nullptr, &nv12StagingTex_))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
    ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivDesc.Texture2D.MipSlice = 0;
    if (FAILED(videoDevice_->CreateVideoProcessorInputView(
            bgraCopyTex_.Get(), vpEnum_.Get(), &ivDesc, &inputView_))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
    ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovDesc.Texture2D.MipSlice = 0;
    if (FAILED(videoDevice_->CreateVideoProcessorOutputView(
            nv12GpuTex_.Get(), vpEnum_.Get(), &ovDesc, &outputView_))) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE inCs{};
    inCs.Usage = 0;
    inCs.RGB_Range = 0; // Full range 0-255 RGB
    videoContext_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &inCs);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
    outCs.Usage = 0;
    outCs.YCbCr_Matrix = 1; // BT.709
    outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    videoContext_->VideoProcessorSetOutputColorSpace(vp_.Get(), &outCs);

    return true;
}

bool BgraToNv12Converter::convert(ID3D11Texture2D* bgraTex, std::vector<uint8_t>& outNv12) {
    if (!bgraTex) {
        return false;
    }
    if (useGpu_) {
        return convertGpu(bgraTex, outNv12);
    }
    return convertCpuFallback(bgraTex, outNv12);
}

bool BgraToNv12Converter::convertGpu(ID3D11Texture2D* bgraTex, std::vector<uint8_t>& outNv12) {
    D3D11_BOX box{};
    box.left = 0;
    box.top = 0;
    box.front = 0;
    box.right = width_;
    box.bottom = height_;
    box.back = 1;
    context_->CopySubresourceRegion(bgraCopyTex_.Get(), 0, 0, 0, 0, bgraTex, 0, &box);

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inputView_.Get();

    if (FAILED(videoContext_->VideoProcessorBlt(vp_.Get(), outputView_.Get(), 0, 1, &stream))) {
        return false;
    }

    context_->CopyResource(nv12StagingTex_.Get(), nv12GpuTex_.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(nv12StagingTex_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }

    const size_t ySize = static_cast<size_t>(width_) * height_;
    const size_t uvSize = ySize / 2;
    outNv12.resize(ySize + uvSize);

    const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
    uint8_t* dstY = outNv12.data();
    for (uint32_t y = 0; y < height_; ++y) {
        std::memcpy(dstY + y * width_, src + y * mapped.RowPitch, width_);
    }

    const uint8_t* srcUV = src + static_cast<size_t>(height_) * mapped.RowPitch;
    uint8_t* dstUV = outNv12.data() + ySize;
    for (uint32_t y = 0; y < height_ / 2; ++y) {
        std::memcpy(dstUV + y * width_, srcUV + y * mapped.RowPitch, width_);
    }

    context_->Unmap(nv12StagingTex_.Get(), 0);
    return true;
}

bool BgraToNv12Converter::convertCpuFallback(ID3D11Texture2D* bgraTex, std::vector<uint8_t>& outNv12) {
    D3D11_BOX box{};
    box.left = 0;
    box.top = 0;
    box.front = 0;
    box.right = width_;
    box.bottom = height_;
    box.back = 1;
    context_->CopySubresourceRegion(cpuBgraStaging_.Get(), 0, 0, 0, 0, bgraTex, 0, &box);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(cpuBgraStaging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }

    const size_t ySize = static_cast<size_t>(width_) * height_;
    outNv12.resize(ySize + ySize / 2);

    const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
    uint8_t* dstY = outNv12.data();
    uint8_t* dstUV = outNv12.data() + ySize;

    auto clampByte = [](int v) -> uint8_t {
        return static_cast<uint8_t>(std::clamp(v, 0, 255));
    };

    for (uint32_t y = 0; y < height_; ++y) {
        const uint8_t* row = src + y * mapped.RowPitch;
        uint8_t* yOut = dstY + y * width_;
        for (uint32_t x = 0; x < width_; ++x) {
            const int b = row[x * 4 + 0];
            const int g = row[x * 4 + 1];
            const int r = row[x * 4 + 2];
            yOut[x] = clampByte(((47 * r + 157 * g + 16 * b + 128) >> 8) + 16);
        }
    }

    for (uint32_t y = 0; y < height_; y += 2) {
        const uint8_t* row0 = src + y * mapped.RowPitch;
        const uint8_t* row1 = src + (y + 1) * mapped.RowPitch;
        uint8_t* uvOut = dstUV + (y / 2) * width_;
        for (uint32_t x = 0; x < width_; x += 2) {
            const int b = (row0[x * 4 + 0] + row0[(x + 1) * 4 + 0] + row1[x * 4 + 0] + row1[(x + 1) * 4 + 0]) >> 2;
            const int g = (row0[x * 4 + 1] + row0[(x + 1) * 4 + 1] + row1[x * 4 + 1] + row1[(x + 1) * 4 + 1]) >> 2;
            const int r = (row0[x * 4 + 2] + row0[(x + 1) * 4 + 2] + row1[x * 4 + 2] + row1[(x + 1) * 4 + 2]) >> 2;
            uvOut[x + 0] = clampByte(((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128);
            uvOut[x + 1] = clampByte(((112 * r - 102 * g - 10 * b + 128) >> 8) + 128);
        }
    }

    context_->Unmap(cpuBgraStaging_.Get(), 0);
    return true;
}

} // namespace aerodes

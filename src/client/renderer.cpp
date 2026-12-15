// C:\Users\tuan\Desktop\AeroDes\src\client\renderer.cpp
#include "client/renderer.hpp"

#include <d3d11_4.h>

#include <algorithm>
#include <cstring>
#include <iterator>

namespace aerodes {

void D3D11Nv12Renderer::reset() {
    std::lock_guard<std::mutex> lk(mtx_);
    vpInView_.Reset();
    nv12Gpu_.Reset();
    nv12Staging_.Reset();
    vpOutView_.Reset();
    vp_.Reset();
    vpEnum_.Reset();
    videoContext_.Reset();
    videoDevice_.Reset();
    rtv_.Reset();
    swapChain_.Reset();
    context_.Reset();
    device_.Reset();
    srcWidth_ = srcHeight_ = 0;
    useGpuVp_ = false;
}

bool D3D11Nv12Renderer::init(HWND hwnd, uint32_t winWidth, uint32_t winHeight) {
    reset();
    std::lock_guard<std::mutex> lk(mtx_);
    hwnd_ = hwnd;
    winWidth_ = std::max<uint32_t>(16, winWidth);
    winHeight_ = std::max<uint32_t>(16, winHeight);

    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 2;
    scd.BufferDesc.Width = winWidth_;
    scd.BufferDesc.Height = winHeight_;
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = hwnd_;
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
    };
    D3D_FEATURE_LEVEL created{};

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        flags,
        levels,
        static_cast<UINT>(std::size(levels)),
        D3D11_SDK_VERSION,
        &scd,
        &swapChain_,
        &device_,
        &created,
        &context_);
    if (FAILED(hr)) {
        scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            flags,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            &scd,
            &swapChain_,
            &device_,
            &created,
            &context_);
    }
    if (FAILED(hr)) {
        return false;
    }

    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    useGpuVp_ = SUCCEEDED(device_.As(&videoDevice_)) && SUCCEEDED(context_.As(&videoContext_));
    return ensureSwapChainResources();
}

bool D3D11Nv12Renderer::ensureSwapChainResources() {
    rtv_.Reset();
    vpOutView_.Reset();

    ComPtr<ID3D11Texture2D> backBuf;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuf)))) {
        return false;
    }
    if (FAILED(device_->CreateRenderTargetView(backBuf.Get(), nullptr, &rtv_))) {
        return false;
    }
    if (useGpuVp_ && vpEnum_) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
        ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ovDesc.Texture2D.MipSlice = 0;
        if (FAILED(videoDevice_->CreateVideoProcessorOutputView(backBuf.Get(), vpEnum_.Get(), &ovDesc, &vpOutView_))) {
            useGpuVp_ = false;
        }
    }
    return true;
}

bool D3D11Nv12Renderer::ensureFrameResources(uint32_t frameWidth, uint32_t frameHeight) {
    if (srcWidth_ == frameWidth && srcHeight_ == frameHeight && (!useGpuVp_ || (vp_ && vpInView_ && vpOutView_))) {
        return true;
    }

    srcWidth_ = frameWidth;
    srcHeight_ = frameHeight;
    vpInView_.Reset();
    nv12Gpu_.Reset();
    nv12Staging_.Reset();
    vpOutView_.Reset();
    vp_.Reset();
    vpEnum_.Reset();

    if (!useGpuVp_) {
        return true;
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = frameWidth;
    desc.InputHeight = frameHeight;
    desc.OutputWidth = winWidth_;
    desc.OutputHeight = winHeight_;
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(videoDevice_->CreateVideoProcessorEnumerator(&desc, &vpEnum_)) ||
        FAILED(videoDevice_->CreateVideoProcessor(vpEnum_.Get(), 0, &vp_))) {
        useGpuVp_ = false;
        return true;
    }

    D3D11_TEXTURE2D_DESC nvDesc{};
    nvDesc.Width = frameWidth;
    nvDesc.Height = frameHeight;
    nvDesc.MipLevels = 1;
    nvDesc.ArraySize = 1;
    nvDesc.Format = DXGI_FORMAT_NV12;
    nvDesc.SampleDesc.Count = 1;
    nvDesc.Usage = D3D11_USAGE_DEFAULT;
    nvDesc.BindFlags = D3D11_BIND_DECODER;

    if (FAILED(device_->CreateTexture2D(&nvDesc, nullptr, &nv12Gpu_))) {
        nvDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device_->CreateTexture2D(&nvDesc, nullptr, &nv12Gpu_))) {
            useGpuVp_ = false;
            return true;
        }
    }

    D3D11_TEXTURE2D_DESC stDesc = nvDesc;
    stDesc.Usage = D3D11_USAGE_STAGING;
    stDesc.BindFlags = 0;
    stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateTexture2D(&stDesc, nullptr, &nv12Staging_))) {
        useGpuVp_ = false;
        return true;
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
    ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivDesc.Texture2D.MipSlice = 0;
    if (FAILED(videoDevice_->CreateVideoProcessorInputView(nv12Gpu_.Get(), vpEnum_.Get(), &ivDesc, &vpInView_))) {
        useGpuVp_ = false;
        return true;
    }

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE inCs{};
    inCs.YCbCr_Matrix = 1; // BT.709
    inCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    videoContext_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &inCs);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
    outCs.RGB_Range = 0; // Full range RGB
    videoContext_->VideoProcessorSetOutputColorSpace(vp_.Get(), &outCs);

    D3D11_VIDEO_COLOR bg{};
    bg.RGBA.R = 0.05f;
    bg.RGBA.G = 0.05f;
    bg.RGBA.B = 0.07f;
    bg.RGBA.A = 1.0f;
    videoContext_->VideoProcessorSetOutputBackgroundColor(vp_.Get(), FALSE, &bg);

    return ensureSwapChainResources();
}

void D3D11Nv12Renderer::resize(uint32_t winWidth, uint32_t winHeight) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!swapChain_ || winWidth < 16 || winHeight < 16) {
        return;
    }
    winWidth_ = winWidth;
    winHeight_ = winHeight;

    rtv_.Reset();
    vpOutView_.Reset();
    if (SUCCEEDED(swapChain_->ResizeBuffers(0, winWidth_, winHeight_, DXGI_FORMAT_B8G8R8A8_UNORM, 0))) {
        ensureSwapChainResources();
    }
}

RECT D3D11Nv12Renderer::computeDestRect(uint32_t winW, uint32_t winH, uint32_t srcW, uint32_t srcH) const {
    if (srcW == 0 || srcH == 0 || winW == 0 || winH == 0) {
        return RECT{0, 0, static_cast<LONG>(winW), static_cast<LONG>(winH)};
    }
    const double winAspect = static_cast<double>(winW) / static_cast<double>(winH);
    const double srcAspect = static_cast<double>(srcW) / static_cast<double>(srcH);

    LONG dstW = static_cast<LONG>(winW);
    LONG dstH = static_cast<LONG>(winH);
    if (winAspect > srcAspect) {
        dstW = static_cast<LONG>(winH * srcAspect + 0.5);
    } else {
        dstH = static_cast<LONG>(winW / srcAspect + 0.5);
    }

    const LONG x0 = (static_cast<LONG>(winW) - dstW) / 2;
    const LONG y0 = (static_cast<LONG>(winH) - dstH) / 2;
    return RECT{x0, y0, x0 + dstW, y0 + dstH};
}

bool D3D11Nv12Renderer::presentNv12(uint32_t frameWidth, uint32_t frameHeight, std::span<const uint8_t> nv12) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!device_ || !swapChain_ || frameWidth < 16 || frameHeight < 16) {
        return false;
    }
    const size_t expected = static_cast<size_t>(frameWidth) * frameHeight * 3 / 2;
    if (nv12.size() < expected) {
        return false;
    }

    if (!ensureFrameResources(frameWidth, frameHeight)) {
        return false;
    }

    lastDestRect_ = computeDestRect(winWidth_, winHeight_, frameWidth, frameHeight);

    if (!useGpuVp_ || !vp_ || !vpInView_ || !vpOutView_) {
        return presentCpuFallback(frameWidth, frameHeight, nv12);
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(nv12Staging_.Get(), 0, D3D11_MAP_WRITE, 0, &mapped))) {
        return false;
    }

    uint8_t* dst = static_cast<uint8_t*>(mapped.pData);
    for (uint32_t y = 0; y < frameHeight; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * mapped.RowPitch, nv12.data() + static_cast<size_t>(y) * frameWidth, frameWidth);
    }
    const uint8_t* srcUV = nv12.data() + static_cast<size_t>(frameWidth) * frameHeight;
    uint8_t* dstUV = dst + static_cast<size_t>(frameHeight) * mapped.RowPitch;
    for (uint32_t y = 0; y < frameHeight / 2; ++y) {
        std::memcpy(dstUV + static_cast<size_t>(y) * mapped.RowPitch, srcUV + static_cast<size_t>(y) * frameWidth, frameWidth);
    }
    context_->Unmap(nv12Staging_.Get(), 0);

    context_->CopyResource(nv12Gpu_.Get(), nv12Staging_.Get());

    RECT srcRect{0, 0, static_cast<LONG>(frameWidth), static_cast<LONG>(frameHeight)};
    RECT targetRect{0, 0, static_cast<LONG>(winWidth_), static_cast<LONG>(winHeight_)};

    videoContext_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &srcRect);
    videoContext_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &lastDestRect_);
    videoContext_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &targetRect);

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = vpInView_.Get();

    if (FAILED(videoContext_->VideoProcessorBlt(vp_.Get(), vpOutView_.Get(), 0, 1, &stream))) {
        return false;
    }

    swapChain_->Present(0, 0);
    return true;
}

bool D3D11Nv12Renderer::presentCpuFallback(uint32_t frameWidth, uint32_t frameHeight, std::span<const uint8_t> nv12) {
    // Fallback via GDI StretchDIBits directly to HWND if D3D11 VideoProcessor is unavailable
    cpuBgraBuf_.resize(static_cast<size_t>(frameWidth) * frameHeight * 4);
    const uint8_t* yPlane = nv12.data();
    const uint8_t* uvPlane = nv12.data() + static_cast<size_t>(frameWidth) * frameHeight;

    auto clampB = [](int v) -> uint8_t { return static_cast<uint8_t>(std::clamp(v, 0, 255)); };
    for (uint32_t y = 0; y < frameHeight; ++y) {
        for (uint32_t x = 0; x < frameWidth; ++x) {
            const int Y = static_cast<int>(yPlane[y * frameWidth + x]) - 16;
            const int U = static_cast<int>(uvPlane[(y / 2) * frameWidth + (x & ~1u) + 0]) - 128;
            const int V = static_cast<int>(uvPlane[(y / 2) * frameWidth + (x & ~1u) + 1]) - 128;
            const int c = 298 * Y;
            const int r = (c + 409 * V + 128) >> 8;
            const int g = (c - 100 * U - 208 * V + 128) >> 8;
            const int b = (c + 516 * U + 128) >> 8;
            const size_t idx = (static_cast<size_t>(y) * frameWidth + x) * 4;
            cpuBgraBuf_[idx + 0] = clampB(b);
            cpuBgraBuf_[idx + 1] = clampB(g);
            cpuBgraBuf_[idx + 2] = clampB(r);
            cpuBgraBuf_[idx + 3] = 255;
        }
    }

    HDC hdc = GetDC(hwnd_);
    if (!hdc) {
        return false;
    }
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(frameWidth);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(frameHeight);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    SetStretchBltMode(hdc, HALFTONE);
    StretchDIBits(
        hdc,
        lastDestRect_.left,
        lastDestRect_.top,
        lastDestRect_.right - lastDestRect_.left,
        lastDestRect_.bottom - lastDestRect_.top,
        0,
        0,
        static_cast<int>(frameWidth),
        static_cast<int>(frameHeight),
        cpuBgraBuf_.data(),
        &bmi,
        DIB_RGB_COLORS,
        SRCCOPY);
    ReleaseDC(hwnd_, hdc);
    return true;
}

bool D3D11Nv12Renderer::mapWindowToRemote(int winX, int winY, uint16_t& outNormX, uint16_t& outNormY) const {
    std::lock_guard<std::mutex> lk(mtx_);
    const int dstW = lastDestRect_.right - lastDestRect_.left;
    const int dstH = lastDestRect_.bottom - lastDestRect_.top;
    if (dstW <= 1 || dstH <= 1) {
        return false;
    }

    const double nx = static_cast<double>(winX - lastDestRect_.left) / static_cast<double>(dstW - 1);
    const double ny = static_cast<double>(winY - lastDestRect_.top) / static_cast<double>(dstH - 1);
    const double cx = std::clamp(nx, 0.0, 1.0);
    const double cy = std::clamp(ny, 0.0, 1.0);

    outNormX = static_cast<uint16_t>(cx * 65535.0 + 0.5);
    outNormY = static_cast<uint16_t>(cy * 65535.0 + 0.5);
    return true;
}

} // namespace aerodes

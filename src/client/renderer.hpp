// C:\Users\tuan\Desktop\AeroDes\src\client\renderer.hpp
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace aerodes {

using Microsoft::WRL::ComPtr;

class D3D11Nv12Renderer {
public:
    D3D11Nv12Renderer() = default;
    ~D3D11Nv12Renderer() { reset(); }

    bool init(HWND hwnd, uint32_t winWidth, uint32_t winHeight);
    void reset();
    void resize(uint32_t winWidth, uint32_t winHeight);

    bool presentNv12(uint32_t frameWidth, uint32_t frameHeight, std::span<const uint8_t> nv12);

    // Maps client-window pixel coordinates (x, y) into normalized [0..65535] remote desktop coords.
    bool mapWindowToRemote(int winX, int winY, uint16_t& outNormX, uint16_t& outNormY) const;

private:
    bool ensureSwapChainResources();
    bool ensureFrameResources(uint32_t frameWidth, uint32_t frameHeight);
    RECT computeDestRect(uint32_t winW, uint32_t winH, uint32_t srcW, uint32_t srcH) const;
    bool presentCpuFallback(uint32_t frameWidth, uint32_t frameHeight, std::span<const uint8_t> nv12);

    mutable std::mutex mtx_;
    HWND hwnd_ = nullptr;
    uint32_t winWidth_ = 1280;
    uint32_t winHeight_ = 720;
    uint32_t srcWidth_ = 0;
    uint32_t srcHeight_ = 0;
    RECT lastDestRect_{0, 0, 1280, 720};

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain> swapChain_;
    ComPtr<ID3D11RenderTargetView> rtv_;

    bool useGpuVp_ = false;
    ComPtr<ID3D11VideoDevice> videoDevice_;
    ComPtr<ID3D11VideoContext> videoContext_;
    ComPtr<ID3D11VideoProcessorEnumerator> vpEnum_;
    ComPtr<ID3D11VideoProcessor> vp_;
    ComPtr<ID3D11VideoProcessorOutputView> vpOutView_;
    ComPtr<ID3D11Texture2D> nv12Staging_;
    ComPtr<ID3D11Texture2D> nv12Gpu_;
    ComPtr<ID3D11VideoProcessorInputView> vpInView_;

    std::vector<uint8_t> cpuBgraBuf_;
};

} // namespace aerodes

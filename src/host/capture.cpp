// C:\Users\tuan\Desktop\AeroDes\src\host\capture.cpp
#include "host/capture.hpp"

#include <d3d11_4.h>

#include <iterator>
#include <sstream>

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

} // namespace

void DxgiCapture::reset() {
    converter_.reset();
    duplication_.Reset();
    context_.Reset();
    device_.Reset();
    adapterName_.clear();
}

bool DxgiCapture::init(uint32_t monitorIndex, std::string& outError, uint32_t maxOutputHeight) {
    reset();

    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        outError = "CreateDXGIFactory1 failed";
        return false;
    }

    ComPtr<IDXGIAdapter1> chosenAdapter;
    ComPtr<IDXGIOutput> chosenOutput;
    DXGI_OUTPUT_DESC chosenOutDesc{};
    DXGI_ADAPTER_DESC1 chosenAdapterDesc{};

    uint32_t desktopIdx = 0;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 aDesc{};
        adapter->GetDesc1(&aDesc);
        if (aDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            continue;
        }

        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_OUTPUT_DESC oDesc{};
            output->GetDesc(&oDesc);
            if (!oDesc.AttachedToDesktop) {
                continue;
            }

            if (desktopIdx == monitorIndex) {
                chosenAdapter = adapter;
                chosenOutput = output;
                chosenOutDesc = oDesc;
                chosenAdapterDesc = aDesc;
                break;
            }
            desktopIdx++;
        }
        if (chosenOutput) {
            break;
        }
    }

    if (!chosenAdapter || !chosenOutput) {
        std::ostringstream oss;
        oss << "No active desktop output found at monitor index " << monitorIndex
            << " (found " << desktopIdx << " attached monitors)";
        outError = oss.str();
        return false;
    }

    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
    };
    D3D_FEATURE_LEVEL createdLevel{};

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    hr = D3D11CreateDevice(
        chosenAdapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        flags,
        levels,
        static_cast<UINT>(std::size(levels)),
        D3D11_SDK_VERSION,
        &device_,
        &createdLevel,
        &context_);
    if (FAILED(hr)) {
        flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        hr = D3D11CreateDevice(
            chosenAdapter.Get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            flags,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            &device_,
            &createdLevel,
            &context_);
    }
    if (FAILED(hr)) {
        outError = "D3D11CreateDevice failed";
        reset();
        return false;
    }

    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    ComPtr<IDXGIOutput1> output1;
    if (FAILED(chosenOutput.As(&output1))) {
        outError = "QueryInterface(IDXGIOutput1) failed";
        reset();
        return false;
    }

    hr = output1->DuplicateOutput(device_.Get(), &duplication_);
    if (FAILED(hr)) {
        std::ostringstream oss;
        oss << "DuplicateOutput failed (HRESULT=0x" << std::hex << static_cast<uint32_t>(hr) << ")";
        outError = oss.str();
        reset();
        return false;
    }

    monitorRect_ = chosenOutDesc.DesktopCoordinates;
    const uint32_t w = static_cast<uint32_t>(monitorRect_.right - monitorRect_.left);
    const uint32_t h = static_cast<uint32_t>(monitorRect_.bottom - monitorRect_.top);
    adapterName_ = wideToUtf8(chosenAdapterDesc.Description);

    uint32_t outW = w;
    uint32_t outH = h;
    computeScaledDimensions(w, h, maxOutputHeight, outW, outH);

    if (!converter_.init(device_.Get(), context_.Get(), w, h, outW, outH)) {
        outError = "BgraToNv12Converter init failed";
        reset();
        return false;
    }

    return true;
}

bool DxgiCapture::setMaxOutputHeight(uint32_t maxOutputHeight) {
    if (!device_ || !context_) {
        return false;
    }
    uint32_t outW = 0;
    uint32_t outH = 0;
    computeScaledDimensions(converter_.inputWidth(), converter_.inputHeight(), maxOutputHeight, outW, outH);
    return converter_.setOutputSize(outW, outH);
}

CaptureStatus DxgiCapture::captureNv12(uint32_t timeoutMs, std::vector<uint8_t>& outNv12) {
    if (!duplication_) {
        return CaptureStatus::Error;
    }

    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    ComPtr<IDXGIResource> desktopRes;
    HRESULT hr = duplication_->AcquireNextFrame(timeoutMs, &frameInfo, &desktopRes);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return CaptureStatus::Timeout;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_REMOVED) {
        return CaptureStatus::AccessLost;
    }
    if (FAILED(hr)) {
        return CaptureStatus::Error;
    }

    struct FrameReleaser {
        IDXGIOutputDuplication* dup;
        ~FrameReleaser() {
            if (dup) {
                dup->ReleaseFrame();
            }
        }
    } releaser{duplication_.Get()};

    ComPtr<ID3D11Texture2D> desktopTex;
    if (FAILED(desktopRes.As(&desktopTex))) {
        return CaptureStatus::Error;
    }

    if (!converter_.convert(desktopTex.Get(), outNv12)) {
        return CaptureStatus::Error;
    }

    return CaptureStatus::Ok;
}

} // namespace aerodes

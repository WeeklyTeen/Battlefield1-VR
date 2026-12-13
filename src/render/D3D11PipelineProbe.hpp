#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <string>
#include <chrono>

namespace bf1vr::render {

using Microsoft::WRL::ComPtr;

class D3D11PipelineProbe {
public:
    D3D11PipelineProbe() = default;
    ~D3D11PipelineProbe() = default;

    // 在每一帧 Present 前后进行黑匣子采样
    void OnFrameBegin();
    void OnPresentCaptured(IDXGISwapChain* swapChain, ID3D11DeviceContext* context);

    // 请求截图下一帧（自动或由手柄按键触发）
    void RequestScreenshot(const std::string& customName = "") {
        m_screenshotRequested = true;
        m_customScreenshotName = customName;
    }

private:
    void CapturePipelineSnapshot(IDXGISwapChain* swapChain, ID3D11DeviceContext* context);
    void CaptureScreenshot(IDXGISwapChain* swapChain, ID3D11DeviceContext* context);

    std::chrono::steady_clock::time_point m_lastFrameTime{};
    uint64_t m_sampledFrameCount = 0;
    bool m_snapshotTakenOnce = false;

    // 截图触发控制
    bool m_screenshotRequested = false;
    uint32_t m_autoScreenshotCountdown = 300; // 进入 3D 渲染后第 300 帧自动抓拍
    std::string m_customScreenshotName;

    // 独立可复用的暂存纹理 (Staging Texture)
    ComPtr<ID3D11Texture2D> m_stagingTexture;
    UINT m_stagingWidth = 0;
    UINT m_stagingHeight = 0;

    // 性能指标累积
    double m_accumulatedCpuTimeMs = 0.0;
    uint32_t m_fpsCounter = 0;
};

} // namespace bf1vr::render

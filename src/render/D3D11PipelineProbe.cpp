#include "D3D11PipelineProbe.hpp"
#include "PngSaver.hpp"
#include "../module/Logger.hpp"
#include <filesystem>
#include <sstream>
#include <iomanip>

namespace bf1vr::render {

static const char* DxgiFormatToString(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "R8G8B8A8_UNORM_SRGB";
    case DXGI_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "B8G8R8A8_UNORM_SRGB";
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return "R16G16B16A16_FLOAT";
    case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10_FLOAT";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "R10G10B10A2_UNORM";
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return "D24_UNORM_S8_UINT";
    case DXGI_FORMAT_D32_FLOAT: return "D32_FLOAT";
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return "D32_FLOAT_S8X24_UINT";
    case DXGI_FORMAT_R24G8_TYPELESS: return "R24G8_TYPELESS";
    case DXGI_FORMAT_R32_TYPELESS: return "R32_TYPELESS";
    default: return "OTHER_OR_UNKNOWN";
    }
}

void D3D11PipelineProbe::OnFrameBegin() {
    auto now = std::chrono::steady_clock::now();
    if (m_lastFrameTime.time_since_epoch().count() > 0) {
        double frameTimeMs = std::chrono::duration<double, std::milli>(now - m_lastFrameTime).count();
        m_accumulatedCpuTimeMs += frameTimeMs;
    }
    m_lastFrameTime = now;
    m_sampledFrameCount++;
    m_fpsCounter++;
}

void D3D11PipelineProbe::CapturePipelineSnapshot(IDXGISwapChain* swapChain, ID3D11DeviceContext* context) {
    if (!swapChain || !context) return;

    std::stringstream ss;
    ss << "\n======================================================\n";
    ss << "   [D3D11 Pipeline Flight Black Box Snapshot]\n";
    ss << "   Captured at Frame: " << m_sampledFrameCount << "\n";
    ss << "======================================================\n";

    // 1. SwapChain 基础参数
    DXGI_SWAP_CHAIN_DESC scd{};
    swapChain->GetDesc(&scd);
    ss << "1. SwapChain Properties:\n";
    ss << "   - Window: " << scd.OutputWindow << " (Windowed: " << scd.Windowed << ")\n";
    ss << "   - Resolution: " << scd.BufferDesc.Width << "x" << scd.BufferDesc.Height << "\n";
    ss << "   - Format: " << DxgiFormatToString(scd.BufferDesc.Format) << " (" << scd.BufferDesc.Format << ")\n";
    ss << "   - BufferCount: " << scd.BufferCount << ", SwapEffect: " << scd.SwapEffect << "\n";
    ss << "   - MSAA: Count=" << scd.SampleDesc.Count << ", Quality=" << scd.SampleDesc.Quality << "\n";

    // 2. 绑定在流水线上的 RenderTargets 与 DepthStencil
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { nullptr };
    ID3D11DepthStencilView* dsv = nullptr;
    context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);

    ss << "2. Active Output Merger Targets:\n";
    UINT rtvCount = 0;
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        if (rtvs[i]) {
            rtvCount++;
            D3D11_RENDER_TARGET_VIEW_DESC rdesc{};
            rtvs[i]->GetDesc(&rdesc);
            ss << "   - RTV[" << i << "]: Format=" << DxgiFormatToString(rdesc.Format)
               << ", Dimension=" << rdesc.ViewDimension << "\n";
            rtvs[i]->Release();
        }
    }
    if (rtvCount == 0) {
        ss << "   - Active RTVs: None directly bound at Present boundary (already unbound or post-process complete)\n";
    }

    if (dsv) {
        D3D11_DEPTH_STENCIL_VIEW_DESC ddesc{};
        dsv->GetDesc(&ddesc);
        ss << "   - Active DSV: Format=" << DxgiFormatToString(ddesc.Format)
           << ", Dimension=" << ddesc.ViewDimension << "\n";

        // 获取底层深度纹理的真实尺寸
        ComPtr<ID3D11Resource> dres;
        dsv->GetResource(&dres);
        if (dres) {
            ComPtr<ID3D11Texture2D> dtex;
            if (SUCCEEDED(dres.As(&dtex))) {
                D3D11_TEXTURE2D_DESC td{};
                dtex->GetDesc(&td);
                ss << "     -> Depth Texture Resolution: " << td.Width << "x" << td.Height
                   << ", Format: " << DxgiFormatToString(td.Format)
                   << ", BindFlags: 0x" << std::hex << td.BindFlags << std::dec << "\n";
            }
        }
        dsv->Release();
    } else {
        ss << "   - Active DSV: None bound at Present (standard for post-processing)\n";
    }

    // 3. 活跃视口与深度范围 (判定 Reversed-Z)
    UINT vpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    context->RSGetViewports(&vpCount, vps);

    ss << "3. Active Rasterizer Viewports (Count: " << vpCount << "):\n";
    for (UINT i = 0; i < vpCount; ++i) {
        ss << "   - VP[" << i << "]: Rect=(" << vps[i].TopLeftX << ", " << vps[i].TopLeftY
           << ", " << vps[i].Width << "x" << vps[i].Height << ")"
           << ", DepthRange=[" << vps[i].MinDepth << " .. " << vps[i].MaxDepth << "]\n";
        if (vps[i].MinDepth > vps[i].MaxDepth) {
            ss << "     * Detected Inverted/Reversed-Z depth mapping! (P09 projection must match)\n";
        }
    }

    // 4. Vertex Shader 常量缓冲区分布 (P09/P11 关键)
    ID3D11Buffer* vsCBs[4] = { nullptr };
    context->VSGetConstantBuffers(0, 4, vsCBs);
    ss << "4. Vertex Shader Constant Buffers (Slots 0..3):\n";
    for (UINT i = 0; i < 4; ++i) {
        if (vsCBs[i]) {
            D3D11_BUFFER_DESC bdesc{};
            vsCBs[i]->GetDesc(&bdesc);
            ss << "   - VS CB[slot " << i << "]: ByteWidth=" << bdesc.ByteWidth
               << " bytes, Usage=" << bdesc.Usage
               << ", CPUAccess=0x" << std::hex << bdesc.CPUAccessFlags << std::dec << "\n";
            vsCBs[i]->Release();
        }
    }

    ss << "======================================================\n";
    bf1vr::Log(ss.str());
}

void D3D11PipelineProbe::CaptureScreenshot(IDXGISwapChain* swapChain, ID3D11DeviceContext* context) {
    if (!swapChain || !context) return;

    ComPtr<ID3D11Device> device;
    if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&device))) || !device) return;

    ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) || !backBuffer) return;

    D3D11_TEXTURE2D_DESC bbDesc{};
    backBuffer->GetDesc(&bbDesc);

    if (!m_stagingTexture || m_stagingWidth != bbDesc.Width || m_stagingHeight != bbDesc.Height) {
        D3D11_TEXTURE2D_DESC td = bbDesc;
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        td.MiscFlags = 0;
        td.SampleDesc.Count = 1;
        td.SampleDesc.Quality = 0;

        m_stagingTexture.Reset();
        HRESULT hr = device->CreateTexture2D(&td, nullptr, &m_stagingTexture);
        if (FAILED(hr) || !m_stagingTexture) {
            bf1vr::Log("[Flight Black Box ERROR] Failed to create Staging Texture for screenshot.");
            return;
        }
        m_stagingWidth = bbDesc.Width;
        m_stagingHeight = bbDesc.Height;
    }

    if (bbDesc.SampleDesc.Count > 1) {
        context->ResolveSubresource(m_stagingTexture.Get(), 0, backBuffer.Get(), 0, bbDesc.Format);
    } else {
        context->CopyResource(m_stagingTexture.Get(), backBuffer.Get());
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT hr = context->Map(m_stagingTexture.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (SUCCEEDED(hr)) {
        bool isBgra = (bbDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || bbDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);

        std::filesystem::path saveDirPath = "captures";
        wchar_t exePathBuf[MAX_PATH] = {};
        const DWORD exePathLen = GetModuleFileNameW(nullptr, exePathBuf, MAX_PATH);
        if (exePathLen > 0 && exePathLen < MAX_PATH) {
            saveDirPath = std::filesystem::path(exePathBuf).parent_path() / L"captures";
        }
        std::error_code ec;
        std::filesystem::create_directories(saveDirPath, ec);
        const std::string saveDir = saveDirPath.string();

        std::string fileName = m_customScreenshotName.empty() ?
            (saveDir + "\\campaign_frame_" + std::to_string(m_sampledFrameCount) + ".png") :
            (saveDir + "\\" + m_customScreenshotName + ".png");

        bool downsample = (bbDesc.Width > 1920);
        bool ok = SaveRgbaToPng(fileName, bbDesc.Width, bbDesc.Height,
                                reinterpret_cast<const uint8_t*>(mapped.pData),
                                mapped.RowPitch, isBgra, downsample);
        context->Unmap(m_stagingTexture.Get(), 0);

        if (ok) {
            bf1vr::Log("[Flight Black Box SUCCESS] Lossless visual screenshot captured: " + fileName);
        } else {
            bf1vr::Log("[Flight Black Box ERROR] Failed to write PNG screenshot: " + fileName);
        }
    }
}

void D3D11PipelineProbe::OnPresentCaptured(IDXGISwapChain* swapChain, ID3D11DeviceContext* context) {
    // 自动或手动截图触发
    if (m_screenshotRequested) {
        m_screenshotRequested = false;
        CaptureScreenshot(swapChain, context);
    } else if (m_autoScreenshotCountdown > 0) {
        m_autoScreenshotCountdown--;
        if (m_autoScreenshotCountdown == 0) {
            CaptureScreenshot(swapChain, context);
        }
    }

    // 定期或首次采样：在第 120 帧（游戏 3D 渲染就绪时）与每 3000 帧采样一次
    if (!m_snapshotTakenOnce && m_sampledFrameCount >= 120) {
        m_snapshotTakenOnce = true;
        CapturePipelineSnapshot(swapChain, context);
    } else if (m_sampledFrameCount % 3000 == 0) {
        CapturePipelineSnapshot(swapChain, context);
    }

    // 性能指标周期统计（每 300 帧统计一次平均帧时与 FPS）
    if (m_sampledFrameCount % 300 == 0 && m_fpsCounter > 0) {
        double avgFrameTimeMs = m_accumulatedCpuTimeMs / m_fpsCounter;
        double currentFps = 1000.0 / (avgFrameTimeMs > 0.001 ? avgFrameTimeMs : 16.66);
        bf1vr::Log(std::string("[Performance P10] FPS: ") + std::to_string(static_cast<int>(currentFps)) +
                   ", Avg FrameTime: " + std::to_string(avgFrameTimeMs) + " ms");

        m_accumulatedCpuTimeMs = 0.0;
        m_fpsCounter = 0;
    }
}

} // namespace bf1vr::render

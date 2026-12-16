#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "../render/D3D11Device.hpp"
#include <vector>
#include <string>
#include <memory>
#include <wrl/client.h>

namespace bf1vr::xr {

using Microsoft::WRL::ComPtr;

enum class OpenXrRuntimeKind {
    Unknown = 0,
    VDXR,
    SteamVR,
    Oculus,
    Pico,
    WMR
};

struct ActiveCompositorSnapshot {
    bool virtualDesktopRunning = false; // VirtualDesktop.Streamer.exe
    bool steamVrRunning = false;        // vrserver.exe / vrcompositor.exe
    bool oculusRunning = false;         // OculusDash.exe / OVRServer_x64.exe
    bool picoConnectRunning = false;    // PICO Connect / Streaming Assistant
};

struct RuntimeRoutingDecision {
    bool shouldSetEnv = false;          // true => set process XR_RUNTIME_JSON to targetRuntime's manifest
    OpenXrRuntimeKind targetRuntime = OpenXrRuntimeKind::Unknown;
    std::string reason;
};

const char* OpenXrRuntimeKindToString(OpenXrRuntimeKind kind) noexcept;
OpenXrRuntimeKind ClassifyOpenXrRuntimePath(const std::string& runtimePathUtf8);
OpenXrRuntimeKind ParseOpenXrRuntimeConfig(const std::string& configValue);
RuntimeRoutingDecision DecideInitialRuntimeRouting(
    const std::string& configOpenXrRuntime,
    const std::string& registryActiveRuntimePath,
    const ActiveCompositorSnapshot& compositors,
    bool hasUserEnvOverride);
std::vector<OpenXrRuntimeKind> BuildFallbackRuntimeCandidates(
    OpenXrRuntimeKind failedRuntime,
    const ActiveCompositorSnapshot& compositors);
bool ShouldRetryWithFallbackRuntime(XrResult failureResult) noexcept;

struct SwapchainEyeResources {
    XrSwapchain swapchain = XR_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<ComPtr<ID3D11Texture2D>> textureList;
    std::vector<ComPtr<ID3D11RenderTargetView>> rtvList;
    ComPtr<ID3D11Texture2D> depthTexture;
    ComPtr<ID3D11DepthStencilView> dsv;
};

class XrContext {
public:
    XrContext();
    ~XrContext();

    // 初始化 OpenXR 实例、系统以及 D3D11 适配器要求
    bool InitializeInstanceAndSystem();

    // 获取 OpenXR 推荐的显卡 LUID 及最低特性级别
    LUID GetRequiredAdapterLuid() const { return m_graphicsRequirements.adapterLuid; }
    D3D_FEATURE_LEVEL GetMinFeatureLevel() const { return m_graphicsRequirements.minFeatureLevel; }

    // 使用已初始化的 D3D11 设备创建 OpenXR 会话并分配双眼 Swapchain
    bool InitializeSessionAndSwapchains(render::D3D11Device& d3d11);
    bool InitializeSessionAndSwapchains(ID3D11Device* device);

    // 轮询会话事件（处理生命周期状态变迁与交互配置变更）
    void PollEvents(bool& outExitRequested);

    // 帧循环阶段：等待与开始帧
    bool BeginFrame(XrFrameState& outFrameState);

    // 定位双眼视角（在预测显示时刻）
    bool LocateViews(XrTime predictedDisplayTime, std::vector<XrView>& outViews);

    // 获取指定眼的渲染交换链资源
    SwapchainEyeResources& GetEyeResources(size_t eyeIndex) { return m_eyeResources[eyeIndex]; }
    size_t GetEyeCount() const { return m_eyeResources.size(); }
    DXGI_FORMAT GetSwapchainFormat() const { return m_swapchainFormat; }
    bool IsSwapchainSRGB() const {
        return m_swapchainFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
               m_swapchainFormat == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    }

    // 提交渲染完成的双眼层并结束帧
    bool EndFrame(XrTime predictedDisplayTime,
                  const std::vector<XrCompositionLayerProjectionView>& projectionViews,
                  bool shouldRender);

    // 状态查询
    XrInstance GetInstance() const { return m_instance; }
    XrSession GetSession() const { return m_session; }
    XrSpace GetAppSpace() const { return m_appSpace; }
    XrSessionState GetSessionState() const { return m_sessionState; }
    bool IsSessionRunning() const { return m_isSessionRunning; }
    bool IsSessionFocused() const { return m_sessionState == XR_SESSION_STATE_FOCUSED; }
    const std::string& GetRuntimeName() const { return m_runtimeName; }

    // 扩展与交互配置变更查询
    bool IsExtensionEnabled(const char* extensionName) const;
    const std::vector<std::string>& GetEnabledExtensions() const { return m_enabledExtensions; }
    bool ConsumeInteractionProfileChanged();

    void Shutdown();

private:
    bool CheckExtensionSupported(const char* extensionName, XrResult* outLastError = nullptr);
    bool TryInitializeInstanceAndSystemOnce(XrResult& outFailureResult);

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSystemId m_systemId = XR_NULL_SYSTEM_ID;
    XrSession m_session = XR_NULL_HANDLE;
    XrSpace m_appSpace = XR_NULL_HANDLE;
    XrSpace m_viewSpace = XR_NULL_HANDLE;

    XrSessionState m_sessionState = XR_SESSION_STATE_UNKNOWN;
    bool m_isSessionRunning = false;
    bool m_interactionProfileChanged = false;
    DXGI_FORMAT m_swapchainFormat = DXGI_FORMAT_UNKNOWN;
    std::string m_runtimeName;
    std::vector<std::string> m_enabledExtensions;

    XrGraphicsRequirementsD3D11KHR m_graphicsRequirements{ XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR };
    std::vector<XrViewConfigurationView> m_viewConfigViews;
    std::vector<SwapchainEyeResources> m_eyeResources;

    // 扩展函数指针
    PFN_xrGetD3D11GraphicsRequirementsKHR m_pfnGetD3D11GraphicsRequirementsKHR = nullptr;
};

} // namespace bf1vr::xr

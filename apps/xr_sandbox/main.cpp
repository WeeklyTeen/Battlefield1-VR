#include "../../src/xr/XrContext.hpp"
#include "../../src/xr/XrActions.hpp"
#include "../../src/render/D3D11Device.hpp"
#include "../../src/render/D3D11SceneRenderer.hpp"
#include "../../src/math/XrMath.hpp"

#include <iostream>
#include <chrono>
#include <thread>
#include <vector>
#include <windows.h>

using namespace bf1vr;

static bool g_running = true;

static BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType) {
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_CLOSE_EVENT) {
        std::cout << "\n[BF1VR Sandbox] Exit signal received. Shutting down gracefully..." << std::endl;
        g_running = false;
        return TRUE;
    }
    return FALSE;
}

int main(int argc, char* argv[]) {
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    std::cout << "======================================================" << std::endl;
    std::cout << "   Battlefield 1 VR Mod - P03 Independent XR Sandbox" << std::endl;
    std::cout << "======================================================" << std::endl;
    std::cout << "[Info] This is an independent VR testbed for OpenXR & D3D11." << std::endl;
    std::cout << "[Info] No BF1 files or processes are touched.\n" << std::endl;

    // 1. 初始化 OpenXR 实例与系统
    xr::XrContext xrContext;
    if (!xrContext.InitializeInstanceAndSystem()) {
        std::cerr << "[Fatal] OpenXR instance or system initialization failed." << std::endl;
        std::cerr << "[Hint] Ensure SteamVR or PICO Connect is running and OpenXR runtime is active." << std::endl;
        return 1;
    }

    // 2. 初始化匹配 OpenXR 要求的 D3D11 设备
    render::D3D11Device d3d11;
    LUID adapterLuid = xrContext.GetRequiredAdapterLuid();
    if (!d3d11.Initialize(&adapterLuid, xrContext.GetMinFeatureLevel())) {
        std::cerr << "[Fatal] D3D11 device initialization failed for required adapter." << std::endl;
        return 1;
    }

    // 3. 创建会话、参考空间与双眼 Swapchains
    if (!xrContext.InitializeSessionAndSwapchains(d3d11)) {
        std::cerr << "[Fatal] OpenXR session and swapchains initialization failed." << std::endl;
        return 1;
    }

    // 4. 初始化动作系统 (Actions)
    xr::XrActions xrActions;
    if (!xrActions.Initialize(xrContext.GetInstance(), xrContext.GetSession(), xrContext.GetAppSpace())) {
        std::cerr << "[Fatal] OpenXR actions initialization failed." << std::endl;
        return 1;
    }

    // 5. 初始化场景渲染器
    render::D3D11SceneRenderer sceneRenderer;
    if (!sceneRenderer.Initialize(d3d11.GetDevice())) {
        std::cerr << "[Fatal] Scene renderer initialization failed." << std::endl;
        return 1;
    }

    math::TrackingOrigin trackingOrigin;
    bool lastSnapTurnTriggered = false;

    std::cout << "\n[Sandbox Ready] Entering OpenXR frame loop..." << std::endl;
    std::cout << "[Controls in VR]:" << std::endl;
    std::cout << "  - Move Right Thumbstick Left/Right: Snap Turn 45 deg" << std::endl;
    std::cout << "  - Press Right Thumbstick Click or Button A: Recenter" << std::endl;
    std::cout << "  - Look down: 10cm minor grid lines and 1m major grid lines on floor" << std::endl;
    std::cout << "  - Look forward: Reference 0.5m pedestal and 10cm calibration block" << std::endl;
    std::cout << "  - Press Ctrl+C in console to exit.\n" << std::endl;

    auto lastLogTime = std::chrono::steady_clock::now();
    uint32_t frameCount = 0;

    // 6. 核心 OpenXR 帧循环
    while (g_running) {
        bool exitRequested = false;
        xrContext.PollEvents(exitRequested);
        if (exitRequested) {
            std::cout << "[OpenXR] Runtime requested application exit." << std::endl;
            break;
        }

        if (!xrContext.IsSessionRunning()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        XrFrameState frameState{ XR_TYPE_FRAME_STATE };
        if (!xrContext.BeginFrame(frameState)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        // 同步控制器输入与手部空间
        xrActions.Sync(xrContext.GetSession(), xrContext.GetAppSpace(), frameState.predictedDisplayTime);

        // 处理控制器输入：快转与重定位
        const auto& rightInput = xrActions.GetInputState(xr::HandIndex::Right);
        if (std::abs(rightInput.thumbstick.x) > 0.65f) {
            if (!lastSnapTurnTriggered) {
                float snapAngle = (rightInput.thumbstick.x > 0.0f) ? DirectX::XM_PIDIV4 : -DirectX::XM_PIDIV4;
                trackingOrigin.AddSnapTurn(snapAngle);
                lastSnapTurnTriggered = true;
                std::cout << "[Input] Snap turn applied: " << (snapAngle > 0.0f ? "+45" : "-45") << " deg" << std::endl;
            }
        } else {
            lastSnapTurnTriggered = false;
        }

        // 定位双眼视角
        std::vector<XrView> views;
        bool viewsLocated = xrContext.LocateViews(frameState.predictedDisplayTime, views);

        // 重定位触发 (A 键或右摇杆按下)
        if (rightInput.primaryButton || rightInput.thumbstickClick) {
            if (viewsLocated && !views.empty()) {
                trackingOrigin.Recenter(views[0].pose.position, 0.0f);
                std::cout << "[Input] Tracking space recentered at current head position." << std::endl;
            }
        }

        std::vector<XrCompositionLayerProjectionView> projectionViews;
        if (frameState.shouldRender && viewsLocated) {
            projectionViews.resize(views.size());
            DirectX::XMMATRIX worldFromTracking = trackingOrigin.GetWorldFromTracking();

            for (size_t i = 0; i < views.size(); ++i) {
                auto& eyeRes = xrContext.GetEyeResources(i);

                // 获取 OpenXR 交换链图像索引
                uint32_t imageIndex = 0;
                XrSwapchainImageAcquireInfo acquireInfo{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
                xrAcquireSwapchainImage(eyeRes.swapchain, &acquireInfo, &imageIndex);

                XrSwapchainImageWaitInfo waitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
                waitInfo.timeout = XR_INFINITE_DURATION;
                xrWaitSwapchainImage(eyeRes.swapchain, &waitInfo);

                // 依据 OpenXR 姿态与 FOV 转换相机矩阵
                DirectX::XMMATRIX trackingFromEye = math::PoseToMatrix(views[i].pose);
                DirectX::XMMATRIX worldFromEye = trackingFromEye * worldFromTracking;
                DirectX::XMVECTOR det;
                DirectX::XMMATRIX viewMatrix = DirectX::XMMatrixInverse(&det, worldFromEye);
                DirectX::XMMATRIX projMatrix = math::CreateProjectionMatrixD3D11(views[i].fov, 0.05f, 500.0f, false);

                // 渲染单眼场景
                sceneRenderer.RenderEye(
                    d3d11.GetContext(),
                    eyeRes.rtvList[imageIndex].Get(),
                    eyeRes.dsv.Get(),
                    eyeRes.width,
                    eyeRes.height,
                    viewMatrix,
                    projMatrix,
                    xrActions.GetGripPose(xr::HandIndex::Left),
                    xrActions.GetGripPose(xr::HandIndex::Right),
                    worldFromTracking
                );

                // 释放图像
                XrSwapchainImageReleaseInfo releaseInfo{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
                xrReleaseSwapchainImage(eyeRes.swapchain, &releaseInfo);

                // 填充投影层视图数据
                projectionViews[i].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
                projectionViews[i].pose = views[i].pose;
                projectionViews[i].fov = views[i].fov;
                projectionViews[i].subImage.swapchain = eyeRes.swapchain;
                projectionViews[i].subImage.imageRect.offset = { 0, 0 };
                projectionViews[i].subImage.imageRect.extent = {
                    static_cast<int32_t>(eyeRes.width),
                    static_cast<int32_t>(eyeRes.height)
                };
                projectionViews[i].subImage.imageArrayIndex = 0;
            }
        }

        xrContext.EndFrame(frameState.predictedDisplayTime, projectionViews, frameState.shouldRender && viewsLocated);
        frameCount++;

        // 定期输出日志统计
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastLogTime).count();
        if (elapsed >= 3000) {
            float fps = (frameCount * 1000.0f) / elapsed;
            const auto& leftGrip = xrActions.GetGripPose(xr::HandIndex::Left);
            const auto& rightGrip = xrActions.GetGripPose(xr::HandIndex::Right);

            std::cout << "[Sandbox FPS: " << static_cast<int>(fps)
                      << "] LeftHand: " << (leftGrip.isPoseValid ? "Tracked" : "Lost")
                      << ", RightHand: " << (rightGrip.isPoseValid ? "Tracked" : "Lost")
                      << ", Views: " << (viewsLocated ? "OK" : "Waiting") << std::endl;

            frameCount = 0;
            lastLogTime = now;
        }
    }

    std::cout << "[BF1VR Sandbox] Cleaning up resources..." << std::endl;
    xrActions.Shutdown();
    xrContext.Shutdown();
    std::cout << "[BF1VR Sandbox] Exit completed." << std::endl;
    return 0;
}

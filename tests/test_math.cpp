#include "../src/math/XrMath.hpp"
#include "../src/bf1/FrostbiteRenderView.hpp"
#include "../src/bf1/FrostbiteGameRendererHook.hpp"
#include "../src/bf1/FrostbiteWeaponBridge.hpp"
#include "../src/input/VRInputMapper.hpp"
#include "../src/input/VirtualXInputHook.hpp"
#include "../src/input/CinemaLaserMath.hpp"
#include "../src/module/VRConfig.hpp"
#include "../src/render/VRGamePresenter.hpp"
#include "../src/xr/XrActions.hpp"
#include "../src/xr/XrContext.hpp"
#include <d3dcompiler.h>
#include <xinput.h>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <cassert>
#include <cmath>
#include <string>
#include <vector>

using namespace bf1vr;
using namespace bf1vr::math;
using namespace bf1vr::bf1;
using namespace bf1vr::input;
using namespace bf1vr::render;
using namespace bf1vr::xr;
using namespace DirectX;

static bool FloatNear(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) < eps;
}

static void TestIdentityPose() {
    XrPosef idPose{
        { 0.0f, 0.0f, 0.0f, 1.0f }, // quaternion identity (x,y,z,w)
        { 0.0f, 0.0f, 0.0f }        // position zero
    };

    XMMATRIX world = PoseToMatrix(idPose);
    XMMATRIX expected = XMMatrixIdentity();

    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            assert(FloatNear(world.r[r].m128_f32[c], expected.r[r].m128_f32[c]));
        }
    }

    XMMATRIX view = PoseToViewMatrix(idPose);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            assert(FloatNear(view.r[r].m128_f32[c], expected.r[r].m128_f32[c]));
        }
    }
    std::cout << "[PASS] TestIdentityPose" << std::endl;
}

static void TestTranslationAndRotation() {
    // 旋转 90 度绕 Y 轴
    // q = [0, sin(45 deg), 0, cos(45 deg)] = [0, 0.7071068, 0, 0.7071068]
    float halfAngle = DirectX::XM_PIDIV4; // 45 deg
    XrPosef pose{
        { 0.0f, std::sin(halfAngle), 0.0f, std::cos(halfAngle) },
        { 10.0f, 2.0f, 5.0f }
    };

    XMMATRIX world = PoseToMatrix(pose);
    XMMATRIX view = PoseToViewMatrix(pose);

    // 验证 World * View == Identity
    XMMATRIX mult = world * view;
    XMMATRIX identity = XMMatrixIdentity();
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            assert(FloatNear(mult.r[r].m128_f32[c], identity.r[r].m128_f32[c], 1e-3f));
        }
    }

    // 验证在物体局部坐标系的原点 (0,0,0,1)，世界坐标为 (10, 2, 5, 1)
    XMVECTOR localOrigin = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
    XMVECTOR worldOrigin = XMVector4Transform(localOrigin, world);
    assert(FloatNear(XMVectorGetX(worldOrigin), 10.0f));
    assert(FloatNear(XMVectorGetY(worldOrigin), 2.0f));
    assert(FloatNear(XMVectorGetZ(worldOrigin), 5.0f));

    std::cout << "[PASS] TestTranslationAndRotation" << std::endl;
}

static void TestProjectionMatrix() {
    XrFovf fov{
        -0.785398f, // left -45 deg
         0.785398f, // right +45 deg
         0.785398f, // up +45 deg
        -0.785398f  // down -45 deg
    };

    float nearZ = 0.1f;
    float farZ = 100.0f;
    XMMATRIX proj = CreateProjectionMatrixD3D11(fov, nearZ, farZ, false);

    // 在相机空间中，前向为 -Z (OpenXR 约定)
    // 测试近平面上的点 (0, 0, -nearZ, 1)
    XMVECTOR pNear = XMVectorSet(0.0f, 0.0f, -nearZ, 1.0f);
    XMVECTOR clipNear = XMVector4Transform(pNear, proj);
    // 透视除法后 Z_ndc = clipZ / clipW
    float wNear = XMVectorGetW(clipNear);
    float zNear = XMVectorGetZ(clipNear) / wNear;
    assert(FloatNear(zNear, 0.0f, 1e-3f)); // D3D11 标准近平面为 0.0

    // 测试远平面上的点 (0, 0, -farZ, 1)
    XMVECTOR pFar = XMVectorSet(0.0f, 0.0f, -farZ, 1.0f);
    XMVECTOR clipFar = XMVector4Transform(pFar, proj);
    float wFar = XMVectorGetW(clipFar);
    float zFar = XMVectorGetZ(clipFar) / wFar;
    assert(FloatNear(zFar, 1.0f, 1e-3f)); // D3D11 标准远平面为 1.0

    std::cout << "[PASS] TestProjectionMatrix" << std::endl;
}

static void TestRecenterAndSnapTurn() {
    TrackingOrigin origin;
    origin.Recenter(XrVector3f{ 5.0f, 1.7f, 3.0f }, 0.0f);

    assert(FloatNear(origin.centerOffset.x, 5.0f));
    assert(FloatNear(origin.centerOffset.z, 3.0f));
    assert(FloatNear(origin.centerOffset.y, 0.0f)); // Y 保持地面不动

    // 快转 45 度
    origin.AddSnapTurn(DirectX::XM_PIDIV4);
    assert(FloatNear(origin.snapTurnYaw, DirectX::XM_PIDIV4));

    // 获取转换矩阵并变换原点头部位置
    XMMATRIX worldFromTracking = origin.GetWorldFromTracking();
    XMVECTOR headPos = XMVectorSet(5.0f, 1.7f, 3.0f, 1.0f);
    XMVECTOR worldPos = XMVector4Transform(headPos, worldFromTracking);

    // X, Z 应该被平移归零，仅保留 Y
    assert(FloatNear(XMVectorGetX(worldPos), 0.0f));
    assert(FloatNear(XMVectorGetZ(worldPos), 0.0f));
    assert(FloatNear(XMVectorGetY(worldPos), 1.7f));

    std::cout << "[PASS] TestRecenterAndSnapTurn" << std::endl;
}

static void TestAsymmetricReverseZProjection() {
    // 非对称 PICO 风格单眼 FOV (鼻侧与颞侧张角不同)
    XrFovf asymFov{
        -0.92f, // left
         0.76f, // right
         0.83f, // up
        -0.89f  // down
    };
    const float nearZ = 0.06f;
    const float farZ  = 36000.0f;
    XMMATRIX proj = CreateProjectionMatrixD3D11(asymFov, nearZ, farZ, true);

    // 验证 z_view = -1 平面上四条视锥边界射线精确投影到 NDC x,y = +/-1.0
    const float tl = std::tan(asymFov.angleLeft);
    const float tr = std::tan(asymFov.angleRight);
    const float td = std::tan(asymFov.angleDown);
    const float tu = std::tan(asymFov.angleUp);

    XMVECTOR cBL = XMVector4Transform(XMVectorSet(tl, td, -1.0f, 1.0f), proj);
    assert(FloatNear(XMVectorGetX(cBL) / XMVectorGetW(cBL), -1.0f, 1e-4f));
    assert(FloatNear(XMVectorGetY(cBL) / XMVectorGetW(cBL), -1.0f, 1e-4f));

    XMVECTOR cTR = XMVector4Transform(XMVectorSet(tr, tu, -1.0f, 1.0f), proj);
    assert(FloatNear(XMVectorGetX(cTR) / XMVectorGetW(cTR),  1.0f, 1e-4f));
    assert(FloatNear(XMVectorGetY(cTR) / XMVectorGetW(cTR),  1.0f, 1e-4f));

    // 验证 Reverse-Z: near -> 1.0, far -> 0.0
    XMVECTOR cNear = XMVector4Transform(XMVectorSet(0.0f, 0.0f, -nearZ, 1.0f), proj);
    assert(FloatNear(XMVectorGetZ(cNear) / XMVectorGetW(cNear), 1.0f, 1e-4f));

    XMVECTOR cFar = XMVector4Transform(XMVectorSet(0.0f, 0.0f, -farZ, 1.0f), proj);
    assert(FloatNear(XMVectorGetZ(cFar) / XMVectorGetW(cFar), 0.0f, 1e-4f));

    std::cout << "[PASS] TestAsymmetricReverseZProjection" << std::endl;
}

static void TestFrostbiteRenderViewAndStereoIPD() {
    std::vector<uint8_t> rvLeft(FrostbiteRenderView::kRenderViewSize, 0);
    std::vector<uint8_t> rvRight(FrostbiteRenderView::kRenderViewSize, 0);

    const float nearZ = 0.06f;
    const float farZ  = 36000.0f;
    std::memcpy(rvLeft.data()  + FrostbiteRenderView::kOffNearPlane, &nearZ, sizeof(float));
    std::memcpy(rvLeft.data()  + FrostbiteRenderView::kOffFarPlane,  &farZ,  sizeof(float));
    std::memcpy(rvRight.data() + FrostbiteRenderView::kOffNearPlane, &nearZ, sizeof(float));
    std::memcpy(rvRight.data() + FrostbiteRenderView::kOffFarPlane,  &farZ,  sizeof(float));

    // 模拟战壕内士兵位置 (-111.16f, 99.31f, -646.63f)，朝向偏航角 -1.4874 rad，双眼 IPD = 63mm
    XMFLOAT3 soldierEyePos{ -111.1625f, 99.3093f, -646.6311f };
    const float gameYaw = -1.4874f;
    XrVector3f hmdOrigin{ 0.2f, 1.65f, -0.1f };
    XrPosef leftStage{  { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.2f - 0.0315f, 1.65f, -0.1f } };
    XrPosef rightStage{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.2f + 0.0315f, 1.65f, -0.1f } };

    XMMATRIX leftWorld  = FrostbiteRenderView::ComposeEyeWorldMatrix(leftStage,  hmdOrigin, 0.0f, 0.0f, soldierEyePos, gameYaw);
    XMMATRIX rightWorld = FrostbiteRenderView::ComposeEyeWorldMatrix(rightStage, hmdOrigin, 0.0f, 0.0f, soldierEyePos, gameYaw);

    XrFovf leftFov{  -0.90f, 0.78f, 0.85f, -0.87f };
    XrFovf rightFov{ -0.78f, 0.90f, 0.85f, -0.87f };

    FrostbiteRenderView::WriteEyeToRenderView(rvLeft.data(),  leftWorld,  leftFov);
    FrostbiteRenderView::WriteEyeToRenderView(rvRight.data(), rightWorld, rightFov);

    // 1. 验证左右眼世界基线间距精确等于 63.0mm，且方向沿士兵世界 Right 轴
    XMFLOAT4X4 lt{}, rt{};
    std::memcpy(&lt, rvLeft.data()  + FrostbiteRenderView::kOffTransform, sizeof(lt));
    std::memcpy(&rt, rvRight.data() + FrostbiteRenderView::kOffTransform, sizeof(rt));
    float dx = rt._41 - lt._41;
    float dy = rt._42 - lt._42;
    float dz = rt._43 - lt._43;
    float ipdDist = std::sqrt(dx * dx + dy * dy + dz * dz);
    assert(FloatNear(ipdDist, 0.063f, 1e-4f));
    float dotRight = (dx * lt._11 + dy * lt._12 + dz * lt._13) / ipdDist;
    assert(FloatNear(dotRight, 1.0f, 1e-4f));

    // 2. 验证 dirtyFlags == 0 且 View * ViewInverse == Identity, Proj * ProjInverse == Identity
    uint32_t dirty = 99;
    std::memcpy(&dirty, rvLeft.data() + FrostbiteRenderView::kOffDirtyFlags, sizeof(dirty));
    assert(dirty == 0);

    XMFLOAT4X4 vMat{}, viMat{}, vpMat{};
    std::memcpy(&vMat,  rvLeft.data() + FrostbiteRenderView::kOffView,        sizeof(vMat));
    std::memcpy(&viMat, rvLeft.data() + FrostbiteRenderView::kOffViewInverse, sizeof(viMat));
    std::memcpy(&vpMat, rvLeft.data() + FrostbiteRenderView::kOffViewProj,    sizeof(vpMat));
    XMMATRIX prod = XMLoadFloat4x4(&vMat) * XMLoadFloat4x4(&viMat);
    assert(FloatNear(prod.r[0].m128_f32[0], 1.0f, 1e-3f));
    assert(FloatNear(prod.r[3].m128_f32[0], 0.0f, 1e-2f));

    // 3. 验证视锥正前方 10 米处的世界点对全部 6 个外法线视锥平面满足 n.p + d < 0 (不被误剔除)
    XMVECTOR ptInside = XMVectorSet(
        lt._41 - lt._31 * 10.0f,
        lt._42 - lt._32 * 10.0f,
        lt._43 - lt._33 * 10.0f,
        1.0f);
    for (int p = 0; p < 6; ++p) {
        XMFLOAT4 pl{};
        std::memcpy(&pl, rvLeft.data() + FrostbiteRenderView::kOffFrustumPlanes + p * sizeof(XMFLOAT4), sizeof(pl));
        float signedDist = pl.x * XMVectorGetX(ptInside) + pl.y * XMVectorGetY(ptInside) + pl.z * XMVectorGetZ(ptInside) + pl.w;
        assert(signedDist < -0.05f);
    }

    // 4. 验证相机后方 5 米处的世界点被 Near 平面 (Plane[1]) 正确判定在视锥外 (n.p + d > 0)
    XMVECTOR ptBehind = XMVectorSet(
        lt._41 + lt._31 * 5.0f,
        lt._42 + lt._32 * 5.0f,
        lt._43 + lt._33 * 5.0f,
        1.0f);
    XMFLOAT4 nearPlane{};
    std::memcpy(&nearPlane, rvLeft.data() + FrostbiteRenderView::kOffFrustumPlanes + 1 * sizeof(XMFLOAT4), sizeof(nearPlane));
    float behindDist = nearPlane.x * XMVectorGetX(ptBehind) + nearPlane.y * XMVectorGetY(ptBehind) + nearPlane.z * XMVectorGetZ(ptBehind) + nearPlane.w;
    assert(behindDist > 5.0f);

    std::cout << "[PASS] TestFrostbiteRenderViewAndStereoIPD" << std::endl;
}

static void TestSymmetricEnvelopeAndAsymmetricSubfrustumUV() {
    // PICO 4 Pro 实测非对称左右眼视锥 (proj20 = -0.1743 / +0.1743，颞侧比鼻侧宽 ~10 度)
    const XrFovf leftAsym{  -0.9013f,  0.7264f,  0.7900f, -0.8250f };
    const XrFovf rightAsym{ -0.7264f,  0.9013f,  0.7900f, -0.8250f };

    const XrFovf leftSym  = MakeSymmetricEnvelopeFov(leftAsym);
    const XrFovf rightSym = MakeSymmetricEnvelopeFov(rightAsym);

    // 1. 验证对称包络视锥的 proj[2][0] 与 proj[2][1] 严格为 0，与寒霜 RenderView::updateMatrices 对称重算完全一致
    const XMMATRIX symProjL = CreateProjectionMatrixD3D11(leftSym, 0.06f, 36000.0f, true);
    assert(FloatNear(symProjL.r[2].m128_f32[0], 0.0f, 1e-6f));
    assert(FloatNear(symProjL.r[2].m128_f32[1], 0.0f, 1e-6f));

    // 2. 验证左右眼 0 度光轴射线 (x_view = 0, y_view = 0) 经 UvScaleOffset 变换后精确采样寒霜纹理中心 (0.5, 0.5)
    const XMFLOAT4 uvL = ComputeAsymmetricSubfrustumUvScaleOffset(leftAsym);
    const XMFLOAT4 uvR = ComputeAsymmetricSubfrustumUvScaleOffset(rightAsym);

    const float lL = std::tan(leftAsym.angleLeft);
    const float rL = std::tan(leftAsym.angleRight);
    const float bL = std::tan(leftAsym.angleDown);
    const float tL = std::tan(leftAsym.angleUp);
    const float uXrAxisL = -lL / (rL - lL);
    const float vXrAxisL =  tL / (tL - bL);
    assert(FloatNear(uXrAxisL * uvL.x + uvL.z, 0.5f, 1e-6f));
    assert(FloatNear(vXrAxisL * uvL.y + uvL.w, 0.5f, 1e-6f));

    const float lR = std::tan(rightAsym.angleLeft);
    const float rR = std::tan(rightAsym.angleRight);
    const float uXrAxisR = -lR / (rR - lR);
    assert(FloatNear(uXrAxisR * uvR.x + uvR.z, 0.5f, 1e-6f));

    // 3. 验证整个 OpenXR Swapchain [0, 1]^2 采样区间严格落在寒霜对称包络纹理 [0, 1]^2 内部，无越界黑边
    assert(uvL.z >= -1e-6f && (uvL.x + uvL.z) <= 1.0f + 1e-6f);
    assert(uvR.z >= -1e-6f && (uvR.x + uvR.z) <= 1.0f + 1e-6f);
    assert(uvL.w >= -1e-6f && (uvL.y + uvL.w) <= 1.0f + 1e-6f);

    // 4. 验证鼻梁正前方有限距离 D = 1.5m 处的 3D 世界目标 (0, 0, -1.5m) 满足自然人眼内聚视差：
    //    在左眼位于光轴右侧 (u_fb > 0.5)，在右眼位于光轴左侧 (u_fb < 0.5)！
    const float halfIpd = 0.03188f;
    const float targetDist = 1.5f;
    const float hxL = std::tan(leftSym.angleRight);
    const float hxR = std::tan(rightSym.angleRight);
    const float uFbTargetInLeftEye  = ((+halfIpd / targetDist) + hxL) / (2.0f * hxL);
    const float uFbTargetInRightEye = ((-halfIpd / targetDist) + hxR) / (2.0f * hxR);
    assert(uFbTargetInLeftEye  > 0.5f);
    assert(uFbTargetInRightEye < 0.5f);

    std::cout << "[PASS] TestSymmetricEnvelopeAndAsymmetricSubfrustumUV" << std::endl;
}

static XrQuaternionf YawQuat(float yawRad) {
    return XrQuaternionf{ 0.0f, std::sin(yawRad * 0.5f), 0.0f, std::cos(yawRad * 0.5f) };
}

static XrVector3f BodyLocalToWorld(const XrPosef& hmdPose, float right, float up, float fwd) {
    const float yaw = VRInputMapper::ExtractYawRadians(hmdPose.orientation);
    const float cosY = std::cos(yaw);
    const float sinY = std::sin(yaw);
    // Inverse of WorldToBodyLocal:
    //   horizontalRight   = ( cosY, 0, -sinY)
    //   horizontalForward = (-sinY, 0, -cosY)
    return XrVector3f{
        hmdPose.position.x + right * cosY - fwd * sinY,
        hmdPose.position.y + up,
        hmdPose.position.z - right * sinY - fwd * cosY
    };
}

static void TestVRConfigParseSerializeSanitize() {
    VRConfig cfg{};
    assert(cfg.enableComfortVignette == true);
    assert(cfg.enableDynamic3DReticle == true);
    assert(cfg.immersiveMode == false);
    assert(FloatNear(cfg.snapTurnDegrees, 45.0f));
    assert(FloatNear(cfg.autoSprintStickThreshold, 0.88f));
    assert(FloatNear(cfg.physicalCrouchDropMeters, 0.32f));
    assert(FloatNear(cfg.foregripSnapRadiusMeters, 0.38f));
    assert(FloatNear(cfg.foregripReleaseRadiusMeters, 0.48f));
    assert(FloatNear(cfg.foregripHintRadiusMeters, 0.40f));

    // Test BOM, comments, case-insensitivity, and ordering/clamping sanitization
    const std::string ini =
        "\xEF\xBB\xBF[ComfortAndVisuals]\n"
        "enableComfortVignette = false # inline comment\n"
        "comfortVignetteInnerRadius = 0.60\n"
        "comfortVignetteOuterRadius = 0.40 ; inverted -> must clamp > inner\n"
        "enableDynamic3DReticle = 0\n"
        "immersiveMode = true\n"
        "resolutionScale = 1.25\n"
        "snapTurnDegrees = 30.0\n"
        "foregripSnapRadiusMeters = 0.28\n"
        "foregripReleaseRadiusMeters = 0.20 ; inverted -> must clamp >= snap + 0.03\n"
        "hapticsStrength = 1.50\n";

    assert(cfg.ParseFromString(ini));
    assert(cfg.enableComfortVignette == false);
    assert(cfg.enableDynamic3DReticle == false);
    assert(cfg.immersiveMode == true);
    assert(FloatNear(cfg.comfortVignetteInnerRadius, 0.60f));
    assert(cfg.comfortVignetteOuterRadius >= cfg.comfortVignetteInnerRadius + 0.02f - 1e-5f);
    assert(FloatNear(cfg.resolutionScale, 1.25f));
    assert(FloatNear(cfg.snapTurnDegrees, 30.0f));
    assert(FloatNear(cfg.foregripSnapRadiusMeters, 0.28f));
    assert(cfg.foregripReleaseRadiusMeters >= cfg.foregripSnapRadiusMeters + 0.03f - 1e-5f);
    assert(FloatNear(cfg.hapticsStrength, 1.50f));

    // Round-trip serialization
    const std::string serialized = cfg.SerializeToString();
    VRConfig roundTrip{};
    assert(roundTrip.ParseFromString(serialized));
    assert(roundTrip.enableComfortVignette == cfg.enableComfortVignette);
    assert(roundTrip.enableDynamic3DReticle == cfg.enableDynamic3DReticle);
    assert(roundTrip.immersiveMode == cfg.immersiveMode);
    VRConfig aliasCfg{};
    assert(aliasCfg.ParseFromString("enableImmersiveMode = 1\n"));
    assert(aliasCfg.immersiveMode == true);
    assert(FloatNear(roundTrip.resolutionScale, cfg.resolutionScale, 1e-2f));
    assert(FloatNear(roundTrip.snapTurnDegrees, cfg.snapTurnDegrees, 1e-2f));
    assert(FloatNear(roundTrip.hapticsStrength, cfg.hapticsStrength, 1e-2f));

    // Verify distinct weapon haptic profiles exist and are bounded
    const HapticProfile pistol  = XrActions::GetWeaponHapticProfile(WeaponHapticKind::Pistol);
    const HapticProfile rifle   = XrActions::GetWeaponHapticProfile(WeaponHapticKind::BoltRifle);
    const HapticProfile shotgun = XrActions::GetWeaponHapticProfile(WeaponHapticKind::Shotgun);
    const HapticProfile wall    = XrActions::GetWeaponHapticProfile(WeaponHapticKind::WallBump);
    assert(shotgun.amplitude > rifle.amplitude && rifle.amplitude > pistol.amplitude);
    assert(shotgun.durationSeconds > rifle.durationSeconds && rifle.durationSeconds > pistol.durationSeconds);
    assert(wall.amplitude > 0.0f && wall.amplitude <= 1.0f);

    std::cout << "[PASS] TestVRConfigParseSerializeSanitize" << std::endl;
}

static void TestRightGripBodyZonesAndActions() {
    const VRConfig cfg{};

    // Verify body-zone classification across two different HMD yaw orientations (0 deg and +90 deg)
    const float testYaws[2] = { 0.0f, DirectX::XM_PIDIV2 };
    for (float yaw : testYaws) {
        const XrPosef hmd{ YawQuat(yaw), { 1.5f, 1.65f, -2.0f } };

        // 1. Right Shoulder -> SwitchPrimaryWeapon
        const XrVector3f rightShoulderPos = BodyLocalToWorld(hmd, +0.24f, -0.05f, -0.18f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, rightShoulderPos) == BodyZone::RightShoulder);

        // 2a. Right Hip Holster -> SwitchSecondaryWeapon
        const XrVector3f rightHipPos = BodyLocalToWorld(hmd, +0.24f, -0.62f, +0.02f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, rightHipPos) == BodyZone::RightHipHolster);

        // 2b. Left Hip Holster (cross-draw) -> SwitchSecondaryWeapon
        const XrVector3f leftHipPos = BodyLocalToWorld(hmd, -0.24f, -0.62f, +0.04f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, leftHipPos) == BodyZone::LeftHipHolster);

        // 3. Chest -> Grenade / Gadget 1 / Gadget 2
        const XrVector3f chestPos = BodyLocalToWorld(hmd, +0.02f, -0.30f, +0.18f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, chestPos) == BodyZone::Chest);

        // 4. Face / Mask -> ToggleGasMask
        const XrVector3f facePos = BodyLocalToWorld(hmd, +0.01f, -0.03f, +0.12f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, facePos) == BodyZone::FaceMask);

        // 5. Forward / Ground pointing -> WorldPointing (Interact)
        const XrVector3f forwardPos = BodyLocalToWorld(hmd, +0.15f, -0.35f, +0.58f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, forwardPos) == BodyZone::WorldPointing);
    }

    // Stateful Right-Grip action verification
    VRInputMapper mapper;
    const XrPosef hmd{ YawQuat(0.0f), { 0.0f, 1.65f, 0.0f } };

    auto PressAndReleaseRightGrip = [&](const XrVector3f& handPos, float rightStickY = 0.0f) -> VRInputFrameOutput {
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.rightHandPose.isActive = true;
        in.rightHandPose.isPoseValid = true;
        in.rightHandPose.pose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, handPos };
        in.rightInput.grip = 0.90f;
        in.rightInput.thumbstick = XrVector2f{ 0.0f, rightStickY };
        VRInputFrameOutput pressOut = mapper.Update(in, cfg);

        // Release grip for next gesture
        in.rightInput.grip = 0.0f;
        in.rightInput.thumbstick = XrVector2f{ 0.0f, 0.0f };
        mapper.Update(in, cfg);
        return pressOut;
    };

    // Right Shoulder -> Primary
    {
        auto out = PressAndReleaseRightGrip(BodyLocalToWorld(hmd, +0.24f, -0.05f, -0.18f));
        assert(out.currentRightHandZone == BodyZone::RightShoulder);
        assert(out.HasAction(GameplayAction::SwitchPrimaryWeapon));
        assert(out.bodyZoneSelectEvent);
    }
    // Right Hip -> Secondary Sidearm
    {
        auto out = PressAndReleaseRightGrip(BodyLocalToWorld(hmd, +0.25f, -0.60f, +0.02f));
        assert(out.currentRightHandZone == BodyZone::RightHipHolster);
        assert(out.HasAction(GameplayAction::SwitchSecondaryWeapon));
    }
    // Left Hip -> Secondary Sidearm (both hips supported!)
    {
        auto out = PressAndReleaseRightGrip(BodyLocalToWorld(hmd, -0.25f, -0.60f, +0.02f));
        assert(out.currentRightHandZone == BodyZone::LeftHipHolster);
        assert(out.HasAction(GameplayAction::SwitchSecondaryWeapon));
    }
    // Chest direct -> Wave 5 arms chest grenade on press and throws on >= 0.22m pull-away
    {
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.rightHandPose.isActive = true;
        in.rightHandPose.isPoseValid = true;
        in.rightHandPose.pose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f) };
        in.rightInput.grip = 0.90f;
        auto armOut = mapper.Update(in, cfg);
        assert(armOut.currentRightHandZone == BodyZone::Chest);
        assert(armOut.chestGrenadeArmed == true);
        assert(!armOut.HasAction(GameplayAction::EquipOrThrowGrenade));

        // Pull hand >= 0.22m forward from chest grab point -> throws grenade once
        in.rightHandPose.pose.position = BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.44f);
        auto throwOut = mapper.Update(in, cfg);
        assert(throwOut.HasAction(GameplayAction::EquipOrThrowGrenade));
        assert(throwOut.chestGrenadeArmed == false);

        in.rightInput.grip = 0.0f;
        mapper.Update(in, cfg);
    }
    // Chest + Right Stick Up -> Gadget 1
    {
        auto out = PressAndReleaseRightGrip(BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f), +0.85f);
        assert(out.currentRightHandZone == BodyZone::Chest);
        assert(out.HasAction(GameplayAction::EquipGadget1));
        assert(!out.HasAction(GameplayAction::SpotTarget)); // Right Grip suppresses Spot
    }
    // Chest + Right Stick Down -> Gadget 2
    {
        auto out = PressAndReleaseRightGrip(BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f), -0.85f);
        assert(out.currentRightHandZone == BodyZone::Chest);
        assert(out.HasAction(GameplayAction::EquipGadget2));
    }
    // Face -> Gas Mask
    {
        auto out = PressAndReleaseRightGrip(BodyLocalToWorld(hmd, 0.0f, -0.02f, +0.12f));
        assert(out.currentRightHandZone == BodyZone::FaceMask);
        assert(out.HasAction(GameplayAction::ToggleGasMask));
    }
    // Forward / Ground -> Interact
    {
        auto out = PressAndReleaseRightGrip(BodyLocalToWorld(hmd, +0.15f, -0.35f, +0.58f));
        assert(out.currentRightHandZone == BodyZone::WorldPointing);
        assert(out.HasAction(GameplayAction::InteractOrEnterVehicle));
    }
    // Wave 5: Vehicle exit moved to unified long-press B (>= 0.55s); holding Right Grip >= 0.55s MUST NOT exit!
    {
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.20f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.inVehicleOrTurret = true;
        in.rightHandPose.isActive = true;
        in.rightHandPose.isPoseValid = true;
        in.rightHandPose.pose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, +0.20f, -0.30f, +0.50f) };
        in.rightInput.grip = 0.90f;

        assert(!mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle));
        assert(!mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle));
        assert(!mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle)); // 0.60s Right Grip does NOT exit
        in.rightInput.grip = 0.0f;
        mapper.Update(in, cfg);

        // Long-press B (>= 0.55s) emits ExitVehicle cleanly
        in.rightInput.secondaryButton = true;
        auto o1 = mapper.Update(in, cfg); // 0.20s
        assert(!o1.HasAction(GameplayAction::ExitVehicle));
        auto o2 = mapper.Update(in, cfg); // 0.40s
        assert(!o2.HasAction(GameplayAction::ExitVehicle));
        auto o3 = mapper.Update(in, cfg); // 0.60s >= 0.55s
        assert(o3.HasAction(GameplayAction::ExitVehicle));
        in.rightInput.secondaryButton = false;
        mapper.Update(in, cfg);
    }
    // Auto-sprint outer ring (>0.88) vs suppressed when aiming iron sights
    {
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.leftInput.thumbstick = XrVector2f{ 0.0f, 0.95f };
        in.isIronSightAiming = false;
        auto sprintOut = mapper.Update(in, cfg);
        assert(sprintOut.autoSprintHeld == true);

        in.isIronSightAiming = true;
        auto adsOut = mapper.Update(in, cfg);
        assert(adsOut.autoSprintHeld == false);
    }

    std::cout << "[PASS] TestRightGripBodyZonesAndActions" << std::endl;
}

static void TestTwoHandedForegripHysteresisAndBarrelMath() {
    VRConfig cfg{};
    cfg.foregripSnapRadiusMeters = 0.22f;
    cfg.foregripReleaseRadiusMeters = 0.32f;

    VRInputMapper mapper;
    const XrPosef hmd{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
    const XrPosef rightPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.20f, 1.35f, -0.30f } };
    const XrVector3f foregripAnchor{ 0.20f, 1.35f, -0.58f }; // 28cm forward of right hand (-Z)

    auto MakeFrame = [&](const XrVector3f& leftPos, float leftGrip) -> VRInputFrameInput {
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.rightHandPose.isActive = true;
        in.rightHandPose.isPoseValid = true;
        in.rightHandPose.pose = rightPose;
        in.leftHandPose.isActive = true;
        in.leftHandPose.isPoseValid = true;
        in.leftHandPose.pose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, leftPos };
        in.leftInput.grip = leftGrip;
        in.hasForegripAnchor = true;
        in.foregripAnchorPos = foregripAnchor;
        in.allowTwoHandedForegrip = true;
        return in;
    };

    // 1. Outside snap radius (0.28m > 0.22m) even with grip pressed -> MUST NOT snap
    {
        auto out = mapper.Update(MakeFrame(XrVector3f{ 0.20f - 0.28f, 1.35f, -0.58f }, 0.90f), cfg);
        assert(!out.foregrip.isTwoHandedGripping);
        assert(!out.foregrip.snapEvent);
    }

    // 2. Inside snap radius (0.12m <= 0.22m) with left grip > 0.55 -> SNAPS & emits ForegripSnap haptic
    {
        // Aim slightly right (+X) and up (+Y) along left-right vector
        const XrVector3f leftPos{ 0.28f, 1.43f, -0.58f }; // dist to anchor = sqrt(0.08^2 + 0.08^2) = 0.113m <= 0.22m
        auto out = mapper.Update(MakeFrame(leftPos, 0.85f), cfg);
        assert(out.foregrip.isTwoHandedGripping);
        assert(out.foregrip.snapEvent);
        assert(!out.foregrip.releaseEvent);

        // Verify barrel direction vector == normalize(leftPos - rightPos)
        const float dx = leftPos.x - rightPose.position.x;
        const float dy = leftPos.y - rightPose.position.y;
        const float dz = leftPos.z - rightPose.position.z;
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        assert(FloatNear(out.foregrip.barrelForward.x, dx / len, 1e-4f));
        assert(FloatNear(out.foregrip.barrelForward.y, dy / len, 1e-4f));
        assert(FloatNear(out.foregrip.barrelForward.z, dz / len, 1e-4f));

        // Verify orthonormal right-handed basis (right . up == 0, right . fwd == 0, up . fwd == 0)
        const float dotRU = out.foregrip.barrelRight.x * out.foregrip.barrelUp.x +
                            out.foregrip.barrelRight.y * out.foregrip.barrelUp.y +
                            out.foregrip.barrelRight.z * out.foregrip.barrelUp.z;
        const float dotRF = out.foregrip.barrelRight.x * out.foregrip.barrelForward.x +
                            out.foregrip.barrelRight.y * out.foregrip.barrelForward.y +
                            out.foregrip.barrelRight.z * out.foregrip.barrelForward.z;
        assert(FloatNear(dotRU, 0.0f, 1e-4f));
        assert(FloatNear(dotRF, 0.0f, 1e-4f));

        // Verify quaternion transforms local -Z forward to barrelForward
        const XMMATRIX rot = XMMatrixRotationQuaternion(XrQuaternionToXM(out.foregrip.twoHandedWeaponOrientation));
        const XMVECTOR qFwd = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), rot);
        assert(FloatNear(XMVectorGetX(qFwd), out.foregrip.barrelForward.x, 1e-3f));
        assert(FloatNear(XMVectorGetY(qFwd), out.foregrip.barrelForward.y, 1e-3f));
        assert(FloatNear(XMVectorGetZ(qFwd), out.foregrip.barrelForward.z, 1e-3f));

        // Cross-check FrostbiteWeaponBridge::ComputeTwoHandedWeaponMatrix agrees on forward axis
        const XMMATRIX bridgeMat = FrostbiteWeaponBridge::ComputeTwoHandedWeaponMatrix(
            PoseToMatrix(rightPose), XMFLOAT3(leftPos.x, leftPos.y, leftPos.z));
        const XMVECTOR bridgeFwd = XMVectorNegate(XMVectorSetW(bridgeMat.r[2], 0.0f));
        assert(FloatNear(XMVectorGetX(bridgeFwd), dx / len, 1e-4f));
        assert(FloatNear(XMVectorGetY(bridgeFwd), dy / len, 1e-4f));
        assert(FloatNear(XMVectorGetZ(bridgeFwd), dz / len, 1e-4f));
    }

    // 3. Hysteresis zone: dist = 0.27m (between 0.22m and 0.32m), grip = 0.45 (between 0.35 and 0.55) -> STAYS GRIPPED
    {
        auto out = mapper.Update(MakeFrame(XrVector3f{ 0.20f - 0.27f, 1.35f, -0.58f }, 0.45f), cfg);
        assert(out.foregrip.isTwoHandedGripping);
        assert(!out.foregrip.snapEvent);
        assert(!out.foregrip.releaseEvent);
    }

    // 4. Wave 3.2 Zero Forced Distance Detach: exceeding legacy release radius (0.35m and 0.85m) while Left Grip >= 0.35 -> STAYS GRIPPED!
    {
        auto outFar1 = mapper.Update(MakeFrame(XrVector3f{ 0.20f - 0.35f, 1.35f, -0.58f }, 0.80f), cfg);
        assert(outFar1.foregrip.isTwoHandedGripping);
        assert(!outFar1.foregrip.releaseEvent);

        auto outFar2 = mapper.Update(MakeFrame(XrVector3f{ 0.20f - 1.20f, 1.85f, -0.58f }, 0.45f), cfg);
        assert(outFar2.foregrip.isTwoHandedGripping);
        assert(!outFar2.foregrip.releaseEvent);
    }

    // 5. Release ONLY when grip analog < 0.35 (or !allowTwoHandedForegrip / tracking lost) -> RELEASES cleanly
    {
        auto relOut = mapper.Update(MakeFrame(XrVector3f{ 0.20f, 1.35f, -0.55f }, 0.20f), cfg);
        assert(!relOut.foregrip.isTwoHandedGripping);
        assert(relOut.foregrip.releaseEvent);

        // Re-snap cleanly and verify allowTwoHandedForegrip=false (e.g. switching to pistol) releases cleanly
        auto snapOut = mapper.Update(MakeFrame(XrVector3f{ 0.20f, 1.35f, -0.55f }, 0.80f), cfg);
        assert(snapOut.foregrip.isTwoHandedGripping);
        auto pistolFrame = MakeFrame(XrVector3f{ 0.20f, 1.35f, -0.55f }, 0.80f);
        pistolFrame.allowTwoHandedForegrip = false;
        auto pistolRel = mapper.Update(pistolFrame, cfg);
        assert(!pistolRel.foregrip.isTwoHandedGripping);
        assert(pistolRel.foregrip.releaseEvent);
    }

    std::cout << "[PASS] TestTwoHandedForegripHysteresisAndBarrelMath" << std::endl;
}

static void TestPhysicalSquatCrouchAndZeroDoubleDip() {
    VRConfig cfg{};
    cfg.physicalCrouchDropMeters = 0.32f;

    VRInputMapper mapper;
    const float standingHmdY = 1.68f;
    const float standingGameEyeY = 1.56f;
    const float crouchedGameEyeY = 1.10f;
    mapper.CalibrateStandingHeight(standingHmdY, standingGameEyeY);

    auto StepStance = [&](float hmdY, float gameEyeY) -> VRInputFrameOutput {
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, hmdY, 0.0f } };
        in.hmdPoseValid = true;
        in.hasGameEyeHeight = true;
        in.gameEyeHeightMeters = gameEyeY;
        return mapper.Update(in, cfg);
    };

    // 1. Standing upright: no crouch, zero compensation
    {
        auto out = StepStance(standingHmdY, standingGameEyeY);
        assert(!out.isPhysicalCrouching);
        assert(!out.crouchHeld);
        assert(FloatNear(out.stanceHeightCompensationMeters, 0.0f));
    }

    // 2. Slight knee bend (0.25m drop < 0.32m threshold): not crouched yet
    {
        auto out = StepStance(standingHmdY - 0.25f, standingGameEyeY);
        assert(!out.isPhysicalCrouching);
        assert(FloatNear(out.stanceHeightCompensationMeters, 0.0f));
    }

    // 3. Full physical squat (0.34m drop >= 0.32m threshold) while Frostbite drops soldier eye from 1.56m -> 1.10m
    {
        const float squatDrop = 0.34f;
        const float squatHmdY = standingHmdY - squatDrop;
        auto out = StepStance(squatHmdY, crouchedGameEyeY);
        assert(out.isPhysicalCrouching);
        assert(out.crouchHeld);
        assert(FloatNear(out.stanceHeightCompensationMeters, standingGameEyeY - crouchedGameEyeY, 1e-4f)); // +0.46m

        // Verify ZERO DOUBLE-DIP in final world VR eye Y:
        //   finalVrEyeY = (soldierCrouchEyeY + stanceComp) + (squatHmdY - standingHmdY)
        // Must equal standingGameEyeY - squatDrop (1.56 - 0.34 = 1.22m), NOT 1.10 - 0.34 = 0.76m!
        const float finalVrEyeY = (crouchedGameEyeY + out.stanceHeightCompensationMeters) + (squatHmdY - standingHmdY);
        const float expectedTruePhysicalEyeY = standingGameEyeY - squatDrop;
        assert(FloatNear(finalVrEyeY, expectedTruePhysicalEyeY, 1e-4f));
    }

    // 4. Release hysteresis (5cm => release threshold = 0.27m): at 0.29m drop, MUST STAY CROUCHED
    {
        auto out = StepStance(standingHmdY - 0.29f, crouchedGameEyeY);
        assert(out.isPhysicalCrouching);
        assert(FloatNear(out.stanceHeightCompensationMeters, 0.46f, 1e-4f));
    }

    // 5. Stand back up past release threshold (0.24m < 0.27m) -> releases crouch, zero compensation
    {
        auto out = StepStance(standingHmdY - 0.24f, standingGameEyeY);
        assert(!out.isPhysicalCrouching);
        assert(!out.crouchHeld);
        assert(FloatNear(out.stanceHeightCompensationMeters, 0.0f, 1e-4f));
    }

    // 6. Button Prone disables crouch compensation so player actually drops to prone eye height (~0.40m)
    assert(FloatNear(
        VRInputMapper::ComputeStanceHeightCompensation(true, true, 1.56f, 0.40f),
        0.0f, 1e-6f));

    std::cout << "[PASS] TestPhysicalSquatCrouchAndZeroDoubleDip" << std::endl;
}

static void TestSingleHandedBarrelJitterAndWallSafety() {
    const float maxRadius = 0.036f;

    // 1. Two-handed grip on rifle -> ZERO extra jitter & vanilla dispersion (1.0x)
    for (uint32_t i = 0; i < 64; ++i) {
        const BarrelJitterResult r = FrostbiteWeaponBridge::ComputeSingleHandedBarrelJitter(
            /*isOneHandedWeapon=*/false, /*isTwoHandedGripping=*/true, /*isFiring=*/true, maxRadius, i);
        assert(!r.appliedPenalty);
        assert(FloatNear(r.dispersionMultiplier, 1.0f));
        assert(FloatNear(r.pitchRad, 0.0f));
        assert(FloatNear(r.yawRad, 0.0f));
    }

    // 2. Vanilla one-handed sidearm (IsOneHanded == true) held one-handed -> ZERO extra penalty & vanilla dispersion (1.0x)
    for (uint32_t i = 0; i < 64; ++i) {
        const BarrelJitterResult r = FrostbiteWeaponBridge::ComputeSingleHandedBarrelJitter(
            /*isOneHandedWeapon=*/true, /*isTwoHandedGripping=*/false, /*isFiring=*/true, maxRadius, i);
        assert(!r.appliedPenalty);
        assert(FloatNear(r.dispersionMultiplier, 1.0f));
        assert(FloatNear(r.pitchRad, 0.0f));
        assert(FloatNear(r.yawRad, 0.0f));
    }

    // 3. Two-handed long gun held ONE-HANDED, not firing -> increased dispersion, zero active jitter
    {
        const BarrelJitterResult r = FrostbiteWeaponBridge::ComputeSingleHandedBarrelJitter(
            false, false, false, maxRadius, 0);
        assert(!r.appliedPenalty);
        assert(r.dispersionMultiplier > 1.5f);
        assert(FloatNear(r.pitchRad, 0.0f));
        assert(FloatNear(r.yawRad, 0.0f));
    }

    // 4. Two-handed long gun held ONE-HANDED while FIRING -> isotropic zero-mean disk jitter (NO upward climb!)
    constexpr uint32_t kSamples = 4096;
    double sumPitch = 0.0, sumYaw = 0.0;
    double sumPitchSq = 0.0, sumYawSq = 0.0;
    int posPitch = 0, negPitch = 0, posYaw = 0, negYaw = 0;

    for (uint32_t i = 0; i < kSamples; ++i) {
        const BarrelJitterResult r = FrostbiteWeaponBridge::ComputeSingleHandedBarrelJitter(
            false, false, true, maxRadius, i);
        assert(r.appliedPenalty);
        assert(r.dispersionMultiplier > 1.5f);

        const float rad = std::sqrt(r.pitchRad * r.pitchRad + r.yawRad * r.yawRad);
        assert(rad <= maxRadius + 1e-5f);

        sumPitch += r.pitchRad;
        sumYaw   += r.yawRad;
        sumPitchSq += static_cast<double>(r.pitchRad) * r.pitchRad;
        sumYawSq   += static_cast<double>(r.yawRad)   * r.yawRad;
        if (r.pitchRad >= 0.0f) ++posPitch; else ++negPitch;
        if (r.yawRad   >= 0.0f) ++posYaw;   else ++negYaw;
    }

    const double meanPitch = sumPitch / kSamples;
    const double meanYaw   = sumYaw   / kSamples;
    const double stdPitch  = std::sqrt(sumPitchSq / kSamples - meanPitch * meanPitch);
    const double stdYaw    = std::sqrt(sumYawSq   / kSamples - meanYaw   * meanYaw);

    // Zero-mean (no systematic upward pitch bias)
    assert(std::fabs(meanPitch) < 0.002);
    assert(std::fabs(meanYaw)   < 0.002);
    // Isotropic (pitch and yaw spread match uniform disk std = R/2 = 0.018 rad)
    assert(stdPitch > 0.015 && stdPitch < 0.021);
    assert(stdYaw   > 0.015 && stdYaw   < 0.021);
    assert(std::fabs(stdPitch - stdYaw) < 0.002);
    assert(std::abs(posPitch - negPitch) < 250);
    assert(std::abs(posYaw   - negYaw)   < 250);

    // 5. Barrel wall pushback (A08) & Head-in-wall blackout fade (A11) & Camera comfort classification
    assert(FloatNear(FrostbiteWeaponBridge::ComputeBarrelWallPushback(0.65f, 1.50f, true), 0.0f));
    assert(FloatNear(FrostbiteWeaponBridge::ComputeBarrelWallPushback(0.65f, 0.40f, true, 0.04f), 0.29f, 1e-4f));
    assert(FloatNear(FrostbiteWeaponBridge::ComputeHeadWallFadeAlpha(0.50f, 0.80f, true), 0.0f));
    assert(FloatNear(FrostbiteWeaponBridge::ComputeHeadWallFadeAlpha(0.50f, 0.45f, true), 1.0f));
    const float midFade = FrostbiteWeaponBridge::ComputeHeadWallFadeAlpha(0.50f, 0.585f, true);
    assert(midFade > 0.25f && midFade < 0.75f);

    assert(!FrostbiteWeaponBridge::IsRealtime3DCamera(ActiveCameraKind::NoneOrMenu));
    assert(FrostbiteWeaponBridge::IsRealtime3DCamera(ActiveCameraKind::InfantryFirstPerson));
    assert(FrostbiteWeaponBridge::IsRealtime3DCamera(ActiveCameraKind::VehicleOrTurret3D));
    assert(FrostbiteWeaponBridge::IsRealtime3DCamera(ActiveCameraKind::ForcedCutsceneOrDeath3D));
    assert(!FrostbiteWeaponBridge::RequiresComfortVignette(ActiveCameraKind::InfantryFirstPerson));
    assert(!FrostbiteWeaponBridge::RequiresComfortVignette(ActiveCameraKind::VehicleOrTurret3D));
    assert(FrostbiteWeaponBridge::RequiresComfortVignette(ActiveCameraKind::ForcedCutsceneOrDeath3D));

    std::cout << "[PASS] TestSingleHandedBarrelJitterAndWallSafety" << std::endl;
}

static void TestCameraWhitelistAndMenuSafeHudPolicy() {
    // 1. FrontEnd dummy base Camera (+0x3E2CF38), TargetCamera (+0x3E2CFE0), FreeCamera, and unknown RVAs MUST classify as NoneOrMenu
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E2CF38) == ActiveCameraKind::NoneOrMenu);
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E2CFE0) == ActiveCameraKind::NoneOrMenu);
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E23B10) == ActiveCameraKind::NoneOrMenu);
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x0000000) == ActiveCameraKind::NoneOrMenu);
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x1234567) == ActiveCameraKind::NoneOrMenu);

    // 2. Explicit in-level 3D cameras classify into exact categories
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3EAF0A0) == ActiveCameraKind::InfantryFirstPerson); // VeniceFPSCamera
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E23BB8) == ActiveCameraKind::InfantryFirstPerson); // FPSCamera
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E29AB0) == ActiveCameraKind::VehicleOrTurret3D);   // VehicleCamera
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E29D88) == ActiveCameraKind::VehicleOrTurret3D);   // StaticCamera
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E23790) == ActiveCameraKind::VehicleOrTurret3D);   // ChaseCamera
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3EAEF50) == ActiveCameraKind::VehicleOrTurret3D);   // UavCamera
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3EAF298) == ActiveCameraKind::ForcedCutsceneOrDeath3D); // AnimatedSoldierCamera
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E239C0) == ActiveCameraKind::ForcedCutsceneOrDeath3D); // CameraTrackCamera
    assert(FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(0x3E8C980) == ActiveCameraKind::ForcedCutsceneOrDeath3D); // SoldierCameraTrackCamera

    // 3. Menu-safe UISettings::DrawEnable policy: ONLY hide during live infantry combat with hidden Win32 cursor
    assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
        /*vrActive=*/true, ActiveCameraKind::InfantryFirstPerson, /*hasAliveSoldier=*/true, /*allowPeek=*/false, /*cursorVisible=*/false) == true);

    // Must NEVER hide UI when cursor is visible (ESC pause menu / main menu / big map)
    assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
        true, ActiveCameraKind::InfantryFirstPerson, true, false, /*cursorVisible=*/true) == false);
    // Must NEVER hide UI when player presses X peek
    assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
        true, ActiveCameraKind::InfantryFirstPerson, true, /*allowPeek=*/true, false) == false);
    // Must NEVER hide UI in Main Menu, Cutscene/Death quotes, Vehicles, Dead soldier, or VR inactive
    assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
        true, ActiveCameraKind::NoneOrMenu, true, false, false) == false);
    assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
        true, ActiveCameraKind::ForcedCutsceneOrDeath3D, true, false, false) == false);
    assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
        true, ActiveCameraKind::VehicleOrTurret3D, true, false, false) == false);
    assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
        true, ActiveCameraKind::InfantryFirstPerson, /*hasAliveSoldier=*/false, false, false) == false);
    assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
        /*vrActive=*/false, ActiveCameraKind::InfantryFirstPerson, true, false, false) == false);

    // 4. Immersive zero-UI mode policy: suppresses all native UI only when immersiveMode is true AND HUD hiding is permitted
    assert(FrostbiteWeaponBridge::ShouldSuppressAllNativeUi(
        true, ActiveCameraKind::InfantryFirstPerson, true, false, false, false, /*immersiveMode=*/false) == false);
    assert(FrostbiteWeaponBridge::ShouldSuppressAllNativeUi(
        true, ActiveCameraKind::InfantryFirstPerson, true, false, false, false, /*immersiveMode=*/true) == true);
    assert(FrostbiteWeaponBridge::ShouldSuppressAllNativeUi(
        true, ActiveCameraKind::VehicleOrTurret3D, true, false, false, /*inMounted=*/true, /*immersiveMode=*/true) == true);
    assert(FrostbiteWeaponBridge::ShouldSuppressAllNativeUi(
        true, ActiveCameraKind::InfantryFirstPerson, true, false, /*cursorVisible=*/true, false, true) == false);
    assert(FrostbiteWeaponBridge::ShouldSuppressAllNativeUi(
        true, ActiveCameraKind::InfantryFirstPerson, true, /*allowPeek=*/true, false, false, true) == false);
    assert(FrostbiteWeaponBridge::ShouldSuppressAllNativeUi(
        true, ActiveCameraKind::NoneOrMenu, true, false, false, false, true) == false);
    assert(FrostbiteWeaponBridge::ShouldSuppressAllNativeUi(
        true, ActiveCameraKind::ForcedCutsceneOrDeath3D, true, false, false, false, true) == false);

    std::cout << "[PASS] TestCameraWhitelistAndMenuSafeHudPolicy" << std::endl;
}

static void TestWave2ConfigRoundTripAndSetKeyValue() {
    VRConfig cfg{};
    assert(FloatNear(cfg.weaponAimPitchOffsetDeg, 0.0f));
    assert(FloatNear(cfg.weaponAimYawOffsetDeg, 0.0f));
    assert(FloatNear(cfg.weaponAimRollOffsetDeg, 0.0f));
    assert(FloatNear(cfg.weaponPosOffsetRight, 0.0f));
    assert(FloatNear(cfg.weaponPosOffsetUp, 0.0f));
    assert(FloatNear(cfg.weaponPosOffsetForward, 0.0f));
    assert(cfg.hide1pTorsoMesh == true);
    assert(cfg.enable1pArmIk == true);
    assert(cfg.showInHmdDebugPanel == false);
    assert(FloatNear(cfg.foregripHintRadiusMeters, 0.40f));

    // SetKeyValue hot-tuning & clamping bounds
    assert(cfg.SetKeyValue("weaponAimPitchOffsetDeg", "-18.5"));
    assert(cfg.SetKeyValue("weaponAimYawOffsetDeg", "7.25"));
    assert(cfg.SetKeyValue("weaponAimRollOffsetDeg", "-999.0")); // clamps to -45
    assert(cfg.SetKeyValue("weaponPosOffsetRight", "0.04"));
    assert(cfg.SetKeyValue("weaponPosOffsetUp", "-0.03"));
    assert(cfg.SetKeyValue("weaponPosOffsetForward", "0.99"));   // clamps to +0.35
    assert(cfg.SetKeyValue("hide1pTorsoMesh", "false"));
    assert(cfg.SetKeyValue("enable1pArmIk", "0"));
    assert(cfg.SetKeyValue("showInHmdDebugPanel", "true"));
    assert(cfg.SetKeyValue("foregripHintRadiusMeters", "0.31"));
    assert(!cfg.SetKeyValue("nonExistentKeyXYZ", "123"));

    assert(FloatNear(cfg.weaponAimPitchOffsetDeg, -18.5f));
    assert(FloatNear(cfg.weaponAimYawOffsetDeg, 7.25f));
    assert(FloatNear(cfg.weaponAimRollOffsetDeg, -45.0f));
    assert(FloatNear(cfg.weaponPosOffsetRight, 0.04f));
    assert(FloatNear(cfg.weaponPosOffsetUp, -0.03f));
    assert(FloatNear(cfg.weaponPosOffsetForward, 0.35f));
    assert(cfg.hide1pTorsoMesh == false);
    assert(cfg.enable1pArmIk == false);
    assert(cfg.showInHmdDebugPanel == true);
    assert(FloatNear(cfg.foregripHintRadiusMeters, 0.31f));

    // Serialize -> Parse round-trip
    const std::string iniText = cfg.SerializeToString();
    VRConfig rt{};
    assert(rt.ParseFromString(iniText));
    assert(FloatNear(rt.weaponAimPitchOffsetDeg, cfg.weaponAimPitchOffsetDeg, 1e-2f));
    assert(FloatNear(rt.weaponAimYawOffsetDeg, cfg.weaponAimYawOffsetDeg, 1e-2f));
    assert(FloatNear(rt.weaponAimRollOffsetDeg, cfg.weaponAimRollOffsetDeg, 1e-2f));
    assert(FloatNear(rt.weaponPosOffsetRight, cfg.weaponPosOffsetRight, 1e-2f));
    assert(FloatNear(rt.weaponPosOffsetUp, cfg.weaponPosOffsetUp, 1e-2f));
    assert(FloatNear(rt.weaponPosOffsetForward, cfg.weaponPosOffsetForward, 1e-2f));
    assert(rt.hide1pTorsoMesh == cfg.hide1pTorsoMesh);
    assert(rt.enable1pArmIk == cfg.enable1pArmIk);
    assert(rt.showInHmdDebugPanel == cfg.showInHmdDebugPanel);
    assert(FloatNear(rt.foregripHintRadiusMeters, cfg.foregripHintRadiusMeters, 1e-2f));

    // Verify BodyZoneHover haptic profile
    const HapticProfile hover = XrActions::GetWeaponHapticProfile(WeaponHapticKind::BodyZoneHover);
    assert(FloatNear(hover.amplitude, 0.12f, 1e-4f));
    assert(FloatNear(hover.frequencyHz, 165.0f, 1e-2f));
    assert(FloatNear(hover.durationSeconds, 0.014f, 1e-4f));

    std::cout << "[PASS] TestWave2ConfigRoundTripAndSetKeyValue" << std::endl;
}

static void TestSolveTwoBoneArmIKAndVirtualShoulder() {
    auto Dist3 = [](const XMFLOAT3& a, const XMFLOAT3& b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        const float dz = a.z - b.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };

    // 1. Virtual shoulder anchoring under HMD facing -Z (identity yaw)
    XMFLOAT4X4 hmdMat = MakeIdentityFloat4x4();
    hmdMat._41 = 10.0f;
    hmdMat._42 = 1.70f;
    hmdMat._43 = -5.0f;
    const XMFLOAT3 rShoulder = FrostbiteWeaponBridge::ComputeVirtualShoulderPos(hmdMat, true);
    const XMFLOAT3 lShoulder = FrostbiteWeaponBridge::ComputeVirtualShoulderPos(hmdMat, false);
    assert(FloatNear(rShoulder.x, 10.18f, 1e-4f));
    assert(FloatNear(lShoulder.x,  9.82f, 1e-4f));
    assert(FloatNear(rShoulder.y,  1.47f, 1e-4f));
    assert(FloatNear(rShoulder.z, -4.97f, 1e-4f));
    assert(FloatNear(Dist3(rShoulder, lShoulder), 0.36f, 1e-4f));

    // 2. Reachable wrist target: exact bone lengths L1=0.30m, L2=0.28m, bends toward down-outward pole
    const float L1 = 0.30f;
    const float L2 = 0.28f;
    const XMFLOAT3 shoulder{ 0.18f, 1.40f, 0.0f };
    const XMFLOAT3 target{ 0.22f, 1.32f, -0.42f }; // dist ~ 0.43m < 0.58m
    const XMFLOAT3 pole{ 0.4f, -1.0f, 0.2f };

    const TwoBoneArmIKResult ik = FrostbiteWeaponBridge::SolveTwoBoneArmIK(shoulder, target, pole, L1, L2);
    assert(ik.valid);
    assert(!ik.reachedFullExtension);
    assert(FloatNear(Dist3(ik.wristPos, target), 0.0f, 1e-4f));
    assert(FloatNear(Dist3(ik.shoulderPos, ik.elbowPos), L1, 1e-4f));
    assert(FloatNear(Dist3(ik.elbowPos, ik.wristPos), L2, 1e-4f));
    // Elbow must bend downward (below midpoint Y) and outward (+X) following pole
    const float midY = 0.5f * (shoulder.y + target.y);
    assert(ik.elbowPos.y < midY);
    assert(ik.elbowPos.x > shoulder.x);

    // 3. Over-extended wrist target (> L1 + L2): clamps gracefully without NaN, preserves bone lengths
    const XMFLOAT3 farTarget{ 0.18f, 1.40f, -1.20f };
    const TwoBoneArmIKResult farIk = FrostbiteWeaponBridge::SolveTwoBoneArmIK(shoulder, farTarget, pole, L1, L2);
    assert(farIk.valid);
    assert(farIk.reachedFullExtension);
    assert(FloatNear(Dist3(farIk.shoulderPos, farIk.elbowPos), L1, 1e-3f));
    assert(FloatNear(Dist3(farIk.elbowPos, farIk.wristPos), L2, 1e-3f));
    assert(Dist3(farIk.shoulderPos, farIk.wristPos) <= (L1 + L2) + 1e-4f);

    // 4. Degenerate near-zero target (< |L1 - L2|): clamps cleanly without NaN
    const TwoBoneArmIKResult nearIk = FrostbiteWeaponBridge::SolveTwoBoneArmIK(shoulder, shoulder, pole, L1, L2);
    assert(nearIk.valid);
    assert(std::isfinite(nearIk.elbowPos.x) && std::isfinite(nearIk.elbowPos.y) && std::isfinite(nearIk.elbowPos.z));
    assert(FloatNear(Dist3(nearIk.shoulderPos, nearIk.elbowPos), L1, 1e-3f));
    assert(FloatNear(Dist3(nearIk.elbowPos, nearIk.wristPos), L2, 1e-3f));

    std::cout << "[PASS] TestSolveTwoBoneArmIKAndVirtualShoulder" << std::endl;
}

static void TestWeaponErgonomicOffsetAndWave2InputFeatures() {
    // 1. ApplyWeaponErgonomicOffset: local translation (+Right/+Up/+Forward) + local pitch rotation
    VRConfig cfg{};
    cfg.weaponPosOffsetRight   = 0.05f;
    cfg.weaponPosOffsetUp      = 0.02f;
    cfg.weaponPosOffsetForward = 0.10f; // OpenXR local -Z forward
    cfg.weaponAimPitchOffsetDeg = 15.0f;

    // Base AimPose rotated +90 deg around Y (so local -Z points along -X, local +X points along -Z)
    const XrPosef baseAim{ YawQuat(DirectX::XM_PIDIV2), { 1.0f, 1.3f, -2.0f } };
    const XrPosef adj = VRInputMapper::ApplyWeaponErgonomicOffset(baseAim, cfg);

    // Verify local offset rotated into world space:
    //   localRight(+0.05) -> world (0, 0, -0.05)
    //   localUp(+0.02)    -> world (0, +0.02, 0)
    //   localFwd(+0.10)   -> world (-0.10, 0, 0)
    assert(FloatNear(adj.position.x, 1.0f - 0.10f, 1e-4f));
    assert(FloatNear(adj.position.y, 1.3f + 0.02f, 1e-4f));
    assert(FloatNear(adj.position.z, -2.0f - 0.05f, 1e-4f));

    // Verify local +15 deg pitch tilts barrel forward (-Z) upward (+sin(15 deg) in Y)
    const XMMATRIX adjRot = XMMatrixRotationQuaternion(XrQuaternionToXM(adj.orientation));
    const XMVECTOR adjFwd = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), adjRot);
    assert(FloatNear(XMVectorGetY(adjFwd), std::sin(15.0f * DirectX::XM_PI / 180.0f), 1e-3f));

    // 2. BodyZoneHover rising-edge haptic & <25cm foregrip proximity hint ring
    VRConfig defaultCfg{};
    defaultCfg.foregripHintRadiusMeters = 0.25f;
    VRInputMapper mapper;
    const XrPosef hmd{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };

    // Start in WorldPointing with rightAimPose valid & left hand 0.20m from foregrip anchor (< 0.25m) -> hint ring ON
    VRInputFrameInput in{};
    in.deltaTimeSeconds = 0.011f;
    in.hmdPose = hmd;
    in.hmdPoseValid = true;
    in.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.20f, 1.35f, -0.55f } } };
    in.rightAimPose  = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.20f, 1.35f, -0.30f } } };
    // Natural -45 deg barrel from (0.20, 1.35, -0.55) puts default 0.28m foregrip at (0.20, 1.152, -0.748) -> dist = 0.15m <= 0.25m
    in.leftHandPose  = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.05f, 1.152f, -0.748f } } };
    in.allowTwoHandedForegrip = true;

    auto out1 = mapper.Update(in, defaultCfg);
    assert(out1.effectiveRightWeaponPoseValid);
    assert(FloatNear(out1.effectiveRightWeaponPose.position.z, -0.55f, 1e-4f)); // Wave 3.2: palm-centered at rightHandPose (GripPose)
    assert(out1.foregrip.showProximityHintRing == true);
    assert(!out1.bodyZoneHoverEvent);

    // Move left hand away (> 0.25m) -> hint ring turns OFF
    in.leftHandPose.pose.position.x = -0.30f; // dist = 0.50m
    auto out2 = mapper.Update(in, defaultCfg);
    assert(out2.foregrip.showProximityHintRing == false);

    // Move right hand into RightShoulder -> BodyZoneHover fires ONCE on rising edge
    in.rightHandPose.pose.position = BodyLocalToWorld(hmd, +0.24f, -0.05f, -0.18f);
    auto hoverEnter = mapper.Update(in, defaultCfg);
    assert(hoverEnter.currentRightHandZone == BodyZone::RightShoulder);
    assert(hoverEnter.bodyZoneHoverEvent == true);
    assert(std::find(hoverEnter.hapticEvents.begin(), hoverEnter.hapticEvents.end(),
                     WeaponHapticKind::BodyZoneHover) != hoverEnter.hapticEvents.end());

    // Stay in RightShoulder next frame -> NO duplicate hover event
    auto hoverStay = mapper.Update(in, defaultCfg);
    assert(hoverStay.bodyZoneHoverEvent == false);

    // 3. ToggleDebugHud: Left Grip (> 0.55, NOT 2H gripping) + short-press X suppresses peekFullHudHeld & emits ToggleDebugHud
    in.rightHandPose.pose.position = BodyLocalToWorld(hmd, +0.15f, -0.35f, +0.58f);
    in.leftInput.grip = 0.85f;
    in.leftInput.primaryButton = true;
    auto dbgPress = mapper.Update(in, defaultCfg);
    assert(!dbgPress.foregrip.isTwoHandedGripping);
    assert(dbgPress.peekFullHudHeld == false); // suppressed while Left Grip > 0.55
    assert(!dbgPress.HasAction(GameplayAction::ToggleDebugHud)); // triggers on short release

    in.leftInput.primaryButton = false;
    auto dbgRelease = mapper.Update(in, defaultCfg);
    assert(dbgRelease.HasAction(GameplayAction::ToggleDebugHud));

    // Normal X hold (Left Grip = 0) -> peekFullHudHeld == true, no ToggleDebugHud
    in.leftInput.grip = 0.0f;
    in.leftInput.primaryButton = true;
    auto peekOut = mapper.Update(in, defaultCfg);
    assert(peekOut.peekFullHudHeld == true);
    assert(!peekOut.HasAction(GameplayAction::ToggleDebugHud));

    std::cout << "[PASS] TestWeaponErgonomicOffsetAndWave2InputFeatures" << std::endl;
}

static void TestDecoupledRigYawAndScanCodePulseQueue() {
    // 1. DecoupledRigYawState: latches on InfantryFirstPerson entry, immune to engine yaw updates, re-latches on respawn/recenter
    DecoupledRigYawState rigYaw{};
    const uintptr_t soldierA = 0x1A0000100ULL;
    const uintptr_t soldierB = 0x1A0000200ULL;

    // Initial latch on entering InfantryFirstPerson
    const float y0 = rigYaw.Update(true, soldierA, 1, -1.25f);
    assert(rigYaw.latched);
    assert(FloatNear(y0, -1.25f));

    // Engine updates incomingViewYaw wildly (as FrostbiteWeaponBridge syncs aimSim.m_yaw) -> MUST stay strictly -1.25f!
    assert(FloatNear(rigYaw.Update(true, soldierA, 1, -0.40f), -1.25f));
    assert(FloatNear(rigYaw.Update(true, soldierA, 1, +1.85f), -1.25f));
    assert(FloatNear(rigYaw.Update(true, 0,        1, +2.50f), -1.25f));

    // HMD Recenter (recenterEpoch increments 1 -> 2) -> re-latches cleanly
    assert(FloatNear(rigYaw.Update(true, soldierA, 2, 0.75f), 0.75f));
    assert(FloatNear(rigYaw.Update(true, soldierA, 2, 1.90f), 0.75f));

    // Death / Soldier switch (soldierA -> soldierB) -> re-latches cleanly
    assert(FloatNear(rigYaw.Update(true, soldierB, 2, -2.10f), -2.10f));
    assert(FloatNear(rigYaw.Update(true, soldierB, 2, -0.10f), -2.10f));

    // Leaving InfantryFirstPerson (e.g. cutscene/vehicle/menu) -> unlatches & passes through
    assert(FloatNear(rigYaw.Update(false, soldierB, 2, 0.33f), 0.33f));
    assert(!rigYaw.latched);

    // 2. ScanCodePulseQueue: verifies >= 4 frames AND >= 65ms hold duration before emitting key-up
    struct KeyEvent { uint16_t scan; bool ext; bool up; };
    std::vector<KeyEvent> events;
    ScanCodePulseQueue queue([&](uint16_t scan, bool ext, bool up) {
        events.push_back({ scan, ext, up });
    });

    // Enqueue Reload ('R', scan 0x13) with default >= 4 frames AND >= 65ms
    assert(queue.EnqueueRawScan('R', 0x13, false));
    assert(events.size() == 1 && events[0].scan == 0x13 && events[0].up == false);
    assert(!queue.IsEmpty());

    // Simulate 90Hz frames (11.11ms each): frames 1..5 (55.55ms < 65ms) MUST NOT release yet!
    for (int f = 0; f < 5; ++f) {
        queue.Tick(0.01111f);
        assert(events.size() == 1);
        assert(!queue.IsEmpty());
    }
    // Frame 6 (66.66ms >= 65ms AND 6 >= 4 frames) -> releases cleanly!
    queue.Tick(0.01111f);
    assert(events.size() == 2 && events[1].scan == 0x13 && events[1].up == true);
    assert(queue.IsEmpty());

    // Simulate slow 20fps frames (50ms each): frame 2 reaches 100ms >= 65ms, but MUST still hold until frame 4!
    events.clear();
    assert(queue.EnqueueRawScan('G', 0x22, false));
    queue.Tick(0.050f); // frame 1
    assert(events.size() == 1);
    queue.Tick(0.050f); // frame 2 (100ms, only 2 frames)
    assert(events.size() == 1);
    queue.Tick(0.050f); // frame 3
    assert(events.size() == 1);
    queue.Tick(0.050f); // frame 4 -> now both >= 4 frames and >= 65ms -> releases!
    assert(events.size() == 2 && events[1].up == true);
    assert(queue.IsEmpty());

    std::cout << "[PASS] TestDecoupledRigYawAndScanCodePulseQueue" << std::endl;
}

static void TestTransformHmdStickToSoldierBody() {
    WeaponBridgeState st{};
    float bx = 0.0f, by = 0.0f;

    // 1. Passthrough when hasBodyBasisXZ == false
    st.hasBodyBasisXZ = false;
    FrostbiteWeaponBridge::TransformHmdStickToSoldierBody(0.6f, 0.8f, st, bx, by);
    assert(FloatNear(bx, 0.6f) && FloatNear(by, 0.8f));

    // 2. Body facing North (0, -1), Right = (+1, 0)
    st.hasBodyBasisXZ = true;
    st.bodyFwdXZ   = XMFLOAT2(0.0f, -1.0f);
    st.bodyRightXZ = XMFLOAT2(1.0f,  0.0f);

    // 2a. HMD facing East (+1, 0) (turned 90 deg right): pushing stick Forward (+Y=1) MUST strafe Body Right (+1, 0)
    st.hmdFwdXZ   = XMFLOAT2(1.0f, 0.0f);
    st.hmdRightXZ = XMFLOAT2(0.0f, 1.0f);
    FrostbiteWeaponBridge::TransformHmdStickToSoldierBody(0.0f, 1.0f, st, bx, by);
    assert(FloatNear(bx, 1.0f) && FloatNear(by, 0.0f));

    // 2b. HMD facing South (0, +1) (turned 180 deg behind body): pushing stick Forward (+Y=1) MUST move Body Backward (0, -1)
    st.hmdFwdXZ   = XMFLOAT2(0.0f,  1.0f);
    st.hmdRightXZ = XMFLOAT2(-1.0f, 0.0f);
    FrostbiteWeaponBridge::TransformHmdStickToSoldierBody(0.0f, 1.0f, st, bx, by);
    assert(FloatNear(bx, 0.0f) && FloatNear(by, -1.0f));

    // 2c. HMD facing West (-1, 0) (turned 90 deg left): pushing stick Right (+X=1) MUST move Body Forward (0, +1)
    st.hmdFwdXZ   = XMFLOAT2(-1.0f,  0.0f);
    st.hmdRightXZ = XMFLOAT2( 0.0f, -1.0f);
    FrostbiteWeaponBridge::TransformHmdStickToSoldierBody(1.0f, 0.0f, st, bx, by);
    assert(FloatNear(bx, 0.0f) && FloatNear(by, 1.0f));

    std::cout << "[PASS] TestTransformHmdStickToSoldierBody" << std::endl;
}

static void TestWave3ConfigInertiaAndVirtualGunstock() {
    // 1. Wave 3 VRConfig fields, clamping, SetKeyValue, and round-trip
    VRConfig cfg{};
    assert(FloatNear(cfg.oneHandedWeightDamping, 1.0f));
    assert(FloatNear(cfg.virtualGunstockStrength, 0.75f));

    assert(cfg.SetKeyValue("oneHandedWeightDamping", "1.60"));
    assert(cfg.SetKeyValue("virtualGunstockStrength", "0.85"));
    assert(FloatNear(cfg.oneHandedWeightDamping, 1.60f));
    assert(FloatNear(cfg.virtualGunstockStrength, 0.85f));

    assert(cfg.SetKeyValue("oneHandedWeightDamping", "9.99"));  // clamps to 2.5
    assert(cfg.SetKeyValue("virtualGunstockStrength", "-5.0")); // clamps to 0.0
    assert(FloatNear(cfg.oneHandedWeightDamping, 2.50f));
    assert(FloatNear(cfg.virtualGunstockStrength, 0.00f));

    assert(cfg.SetKeyValue("oneHandedWeightDamping", "1.20"));
    assert(cfg.SetKeyValue("virtualGunstockStrength", "0.80"));
    const std::string ini = cfg.SerializeToString();
    VRConfig rt{};
    assert(rt.ParseFromString(ini));
    assert(FloatNear(rt.oneHandedWeightDamping, 1.20f, 1e-2f));
    assert(FloatNear(rt.virtualGunstockStrength, 0.80f, 1e-2f));

    // 2. Weapon-class mass factors
    assert(FloatNear(VRInputMapper::ComputeOneHandedMassFactor(19, 1.0f), 1.45f, 1e-4f)); // LMG
    assert(FloatNear(VRInputMapper::ComputeOneHandedMassFactor(20, 1.0f), 1.25f, 1e-4f)); // Sniper
    assert(FloatNear(VRInputMapper::ComputeOneHandedMassFactor(3,  1.0f), 1.25f, 1e-4f)); // AT
    assert(FloatNear(VRInputMapper::ComputeOneHandedMassFactor(18, 1.0f), 0.72f, 1e-4f)); // SMG
    assert(FloatNear(VRInputMapper::ComputeOneHandedMassFactor(17, 1.0f), 1.00f, 1e-4f)); // Shotgun/default
    assert(FloatNear(VRInputMapper::ComputeOneHandedMassFactor(19, 2.0f), 2.90f, 1e-4f));

    // 3. One-handed long-gun inertia: LMG lags more than SMG; pistol & 2H foregrip track 1:1
    const VRConfig defCfg{};
    const XrPosef hmd{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };

    auto RunOneStepOffset = [&](int32_t wpnClass, bool isOneHanded) -> float {
        VRInputMapper m;
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.0111f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.isOneHandedWeapon = isOneHanded;
        in.activeWeaponClass = wpnClass;
        in.isFirearmEquipped = true;
        in.rightAimPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.35f, -0.30f } } };
        in.rightHandPose = in.rightAimPose;
        m.Update(in, defCfg); // seed initial pose at x = 0.0

        in.rightAimPose.pose.position.x = 0.20f; // step +20cm right in one 90Hz frame
        in.rightHandPose = in.rightAimPose;
        auto out = m.Update(in, defCfg);
        return out.effectiveRightWeaponPose.position.x;
    };

    const float pistolX = RunOneStepOffset(-1, true);  // 1:1 instant
    const float smgX    = RunOneStepOffset(18, false); // lighter 2H SMG
    const float lmgX    = RunOneStepOffset(19, false); // heavier 2H LMG
    assert(FloatNear(pistolX, 0.20f, 1e-4f));
    assert(smgX > 0.01f && smgX < 0.19f);
    assert(lmgX > 0.005f && lmgX < smgX); // LMG has more inertia than SMG

    // 4. Left-Trigger Pure VR Virtual Gunstock vs Engine Secondary Use (RMB/Zoom)
    {
        VRInputMapper m;
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.0111f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.isOneHandedWeapon = true; // pistol: 0 weight lag, isolates gunstock smoothing
        in.isFirearmEquipped = true;
        in.inVehicleOrTurret = false;
        in.rightAimPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.40f, -0.30f } } };
        in.rightHandPose = in.rightAimPose;
        in.leftInput.trigger = 0.90f; // Left Trigger held

        auto gsSeed = m.Update(in, defCfg);
        assert(gsSeed.stabilizeAimHeld == true);
        assert(gsSeed.virtualGunstockActive == true);
        assert(gsSeed.engineSecondaryUseHeld == false); // MUST suppress engine RMB ADS on firearms!

        // Micro-tremor step of +10cm while gunstock active -> smoothed (not full +10cm)
        in.rightAimPose.pose.position.x = 0.10f;
        in.rightHandPose = in.rightAimPose;
        auto gsSmooth = m.Update(in, defCfg);
        assert(gsSmooth.virtualGunstockActive == true);
        assert(gsSmooth.engineSecondaryUseHeld == false);
        assert(gsSmooth.effectiveRightWeaponPose.position.x > 0.005f &&
               gsSmooth.effectiveRightWeaponPose.position.x < 0.095f);

        // Switch to non-firearm gadget (e.g. Dynamite detonator): MUST pass engineSecondaryUseHeld == true!
        in.isFirearmEquipped = false;
        auto gadgetOut = m.Update(in, defCfg);
        assert(gadgetOut.virtualGunstockActive == false);
        assert(gadgetOut.engineSecondaryUseHeld == true);

        // Firearm inside vehicle/turret: MUST pass engineSecondaryUseHeld == true!
        in.isFirearmEquipped = true;
        in.inVehicleOrTurret = true;
        auto vehOut = m.Update(in, defCfg);
        assert(vehOut.virtualGunstockActive == false);
        assert(vehOut.engineSecondaryUseHeld == true);
    }

    std::cout << "[PASS] TestWave3ConfigInertiaAndVirtualGunstock" << std::endl;
}

static void TestWave3_1ZeroTwistHandBasisAndGripAnchoredDeltaWep() {
    auto Vec3Near = [](FXMVECTOR a, FXMVECTOR b, float eps = 1e-5f) {
        XMFLOAT3 fa{}, fb{};
        XMStoreFloat3(&fa, a);
        XMStoreFloat3(&fb, b);
        return FloatNear(fa.x, fb.x, eps) && FloatNear(fa.y, fb.y, eps) && FloatNear(fa.z, fb.z, eps);
    };

    // 1. ChunkOriginQuat32 (CQ32) round-trip precision & bone[0] immutability invariant
    //    (live PID 38112 example: originChunk = (-83, 97, -647), i=1..158 worldPos = originChunk + raw[i].xyz)
    {
        const XMFLOAT3 originChunk(-83.0f, 97.0f, -647.0f);
        const XMFLOAT3 rawBone115(0.4125f, 1.3850f, -0.2750f);
        const XMFLOAT3 worldPos(
            originChunk.x + rawBone115.x,
            originChunk.y + rawBone115.y,
            originChunk.z + rawBone115.z);
        // Apply a 6DoF delta and write back relative to originChunk without modifying bone[0]
        const XMFLOAT3 targetWorld(worldPos.x + 0.12f, worldPos.y - 0.05f, worldPos.z + 0.28f);
        const XMFLOAT3 rawOut(
            targetWorld.x - originChunk.x,
            targetWorld.y - originChunk.y,
            targetWorld.z - originChunk.z);
        const XMFLOAT3 reconstructed(
            originChunk.x + rawOut.x,
            originChunk.y + rawOut.y,
            originChunk.z + rawOut.z);
        assert(FloatNear(reconstructed.x, targetWorld.x, 1e-4f));
        assert(FloatNear(reconstructed.y, targetWorld.y, 1e-4f));
        assert(FloatNear(reconstructed.z, targetWorld.z, 1e-4f));
    }

    // 2. Pistol-grip-anchored deltaWep = T(-origGrip) * R_orig^T * R_target * T(+targetGrip)
    //    Must map IK_Joint_RightHand(139) -> targetGrip (<1e-5m), rotate Wep_FX = origGrip + origWepRot*(0,0,+0.839)
    //    strictly along targetWepRot.row2 (+Forward), preserve rigid distances, and preserve RightHand(85) orientation!
    {
        const XMMATRIX origWepRot = XMMatrixRotationRollPitchYaw(0.15f, 0.72f, -0.08f);
        const XMVECTOR origGrip   = XMVectorSet(-82.5f, 98.35f, -647.2f, 1.0f);
        const XMVECTOR localWepRoot   = XMVectorSet(0.0f, 0.04f, 0.10f, 0.0f);
        const XMVECTOR localForegrip  = XMVectorSet(0.0f, 0.02f, 0.36f, 0.0f);
        const XMVECTOR localMuzzleFx  = XMVectorSet(0.0f, 0.0f,  0.839f, 0.0f);
        const XMVECTOR localRHandOff  = XMVectorSet(-0.01f, -0.02f, -0.03f, 0.0f);

        auto makeWorldM = [&](FXMMATRIX rot, FXMVECTOR localOff) -> XMMATRIX {
            XMMATRIX m = rot;
            m.r[3] = XMVectorSetW(XMVectorAdd(origGrip, XMVector3TransformNormal(localOff, origWepRot)), 1.0f);
            return m;
        };

        const XMMATRIX origRootM  = makeWorldM(origWepRot, localWepRoot);
        const XMMATRIX origFgM    = makeWorldM(origWepRot, localForegrip);
        const XMMATRIX origFxM    = makeWorldM(origWepRot, localMuzzleFx);
        const XMMATRIX rHandRelRot = XMMatrixRotationRollPitchYaw(-0.35f, 0.22f, 0.48f);
        const XMMATRIX origRHandM = makeWorldM(XMMatrixMultiply(rHandRelRot, origWepRot), localRHandOff);

        const XMMATRIX targetWepRot = XMMatrixRotationRollPitchYaw(-0.42f, -1.15f, 0.31f);
        const XMVECTOR targetGrip   = XMVectorSet(-82.1f, 98.52f, -646.9f, 1.0f);

        const XMMATRIX rotDelta = XMMatrixMultiply(XMMatrixTranspose(origWepRot), targetWepRot);
        const XMMATRIX toOrigin = XMMatrixTranslation(-XMVectorGetX(origGrip), -XMVectorGetY(origGrip), -XMVectorGetZ(origGrip));
        const XMMATRIX toTarget = XMMatrixTranslation(XMVectorGetX(targetGrip), XMVectorGetY(targetGrip), XMVectorGetZ(targetGrip));
        const XMMATRIX deltaWep = XMMatrixMultiply(XMMatrixMultiply(toOrigin, rotDelta), toTarget);

        // Grip maps exactly to targetGrip (< 1e-5m error; use relative precision around large coords via float32)
        const XMVECTOR movedGrip = XMVector3TransformCoord(origGrip, deltaWep);
        assert(Vec3Near(movedGrip, targetGrip, 1e-4f));

        // Verify local-space grip precision < 1e-5f (zero large-coord cancellation)
        {
            const XMVECTOR localOrigGrip   = XMVectorSet(0.50f, 1.35f, -0.20f, 1.0f);
            const XMVECTOR localTargetGrip = XMVectorSet(0.90f, 1.52f,  0.10f, 1.0f);
            const XMMATRIX localDelta = XMMatrixMultiply(
                XMMatrixMultiply(XMMatrixTranslation(-0.50f, -1.35f, 0.20f), rotDelta),
                XMMatrixTranslation(0.90f, 1.52f, 0.10f));
            const XMVECTOR localMovedGrip = XMVector3TransformCoord(localOrigGrip, localDelta);
            assert(Vec3Near(localMovedGrip, localTargetGrip, 1e-5f));
            const XMVECTOR localOrigFx = XMVectorAdd(localOrigGrip, XMVector3TransformNormal(localMuzzleFx, origWepRot));
            const XMVECTOR localMovedFx = XMVector3TransformCoord(localOrigFx, localDelta);
            const XMVECTOR expectedLocalFx = XMVectorAdd(localTargetGrip, XMVectorScale(targetWepRot.r[2], 0.839f));
            assert(Vec3Near(localMovedFx, expectedLocalFx, 1e-5f));
        }

        // Wep_Root rotation matches targetWepRot exactly
        const XMMATRIX movedRootM = XMMatrixMultiply(origRootM, deltaWep);
        assert(Vec3Near(movedRootM.r[0], targetWepRot.r[0], 1e-5f));
        assert(Vec3Near(movedRootM.r[1], targetWepRot.r[1], 1e-5f));
        assert(Vec3Near(movedRootM.r[2], targetWepRot.r[2], 1e-5f));

        // Wep_FX = origGrip + origWepRot*(0,0,+0.839) rotates strictly along targetWepRot.row2 (+Forward)
        const XMMATRIX movedFxM = XMMatrixMultiply(origFxM, deltaWep);
        const XMVECTOR movedFxDelta = XMVectorSubtract(movedFxM.r[3], targetGrip);
        const XMVECTOR movedFxDir   = XMVector3Normalize(movedFxDelta);
        assert(Vec3Near(movedFxDir, targetWepRot.r[2], 1e-4f));
        assert(FloatNear(XMVectorGetX(XMVector3Length(movedFxDelta)), 0.839f, 1e-4f));

        // Rigid distance from grip to foregrip (138) is invariant
        const XMMATRIX movedFgM = XMMatrixMultiply(origFgM, deltaWep);
        const float origFgDist  = XMVectorGetX(XMVector3Length(XMVectorSubtract(origFgM.r[3], origGrip)));
        const float movedFgDist = XMVectorGetX(XMVector3Length(XMVectorSubtract(movedFgM.r[3], targetGrip)));
        assert(FloatNear(origFgDist, movedFgDist, 1e-4f));

        // Zero-twist RightHand: local rotation relative to Wep_Root is 100% preserved
        const XMMATRIX movedRHandM = XMMatrixMultiply(origRHandM, deltaWep);
        const XMMATRIX movedRelRot = XMMatrixMultiply(movedRHandM, XMMatrixTranspose(targetWepRot));
        assert(Vec3Near(movedRelRot.r[0], rHandRelRot.r[0], 1e-5f));
        assert(Vec3Near(movedRelRot.r[1], rHandRelRot.r[1], 1e-5f));
        assert(Vec3Near(movedRelRot.r[2], rHandRelRot.r[2], 1e-5f));
    }

    // 3. Detached Free Left Hand basis (row0 = +Forward(-L.row2), row1 = +Right(+L.row0), row2 = cross(row0,row1) = -Up(-L.row1))
    //    Must be strictly orthonormal with |det - 1.0f| < 1e-5f (proper SO(3) rotation, zero wrist twist/reflection)!
    {
        const float testAngles[4][3] = {
            { 0.0f, 0.0f, 0.0f },
            { 0.65f, -1.25f, 0.40f },
            { -0.90f, 2.35f, -1.10f },
            { 1.35f, 0.15f, 2.80f },
        };
        for (const auto& ang : testAngles) {
            XMFLOAT4X4 L{};
            XMStoreFloat4x4(&L, XMMatrixRotationRollPitchYaw(ang[0], ang[1], ang[2]));
            const XMVECTOR lhR0 = XMVector3Normalize(XMVectorSet(-L._31, -L._32, -L._33, 0.0f)); // +Forward
            const XMVECTOR lhR1raw = XMVector3Normalize(XMVectorSet(L._11, L._12, L._13, 0.0f)); // +Right
            const XMVECTOR lhR2 = XMVector3Normalize(XMVector3Cross(lhR0, lhR1raw));             // -Up
            const XMVECTOR lhR1 = XMVector3Normalize(XMVector3Cross(lhR2, lhR0));                // +Right

            // Verify row2 == -L.row1 (-Up) and strict orthonormality
            const XMVECTOR negUp = XMVectorSet(-L._21, -L._22, -L._23, 0.0f);
            assert(Vec3Near(lhR2, negUp, 1e-5f));
            assert(Vec3Near(lhR1, lhR1raw, 1e-5f));
            assert(std::fabs(XMVectorGetX(XMVector3Dot(lhR0, lhR1))) < 1e-5f);
            assert(std::fabs(XMVectorGetX(XMVector3Dot(lhR1, lhR2))) < 1e-5f);
            assert(std::fabs(XMVectorGetX(XMVector3Dot(lhR2, lhR0))) < 1e-5f);

            // Verify SO(3): |det - 1.0f| < 1e-5f and unit quaternion round-trip
            XMMATRIX freeLeftRotM = XMMatrixIdentity();
            freeLeftRotM.r[0] = lhR0;
            freeLeftRotM.r[1] = lhR1;
            freeLeftRotM.r[2] = lhR2;
            const float det = XMVectorGetX(XMMatrixDeterminant(freeLeftRotM));
            assert(std::fabs(det - 1.0f) < 1e-5f);

            const XMVECTOR q = XMQuaternionNormalize(XMQuaternionRotationMatrix(freeLeftRotM));
            const XMMATRIX rt = XMMatrixRotationQuaternion(q);
            assert(Vec3Near(rt.r[0], lhR0, 1e-5f));
            assert(Vec3Near(rt.r[1], lhR1, 1e-5f));
            assert(Vec3Near(rt.r[2], lhR2, 1e-5f));
        }
    }

    std::cout << "[PASS] TestWave3_1ZeroTwistHandBasisAndGripAnchoredDeltaWep" << std::endl;
}

static void TestWave3_2Skin48ProtractionPistolAndAdsLock() {
    auto Dist3 = [](const XMFLOAT3& a, const XMFLOAT3& b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        const float dz = a.z - b.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };

    // 1. PackTransposedSkin48: skinning bind-pose vertex v_bind = v_local * ModelPose by m48 yields v_local * BoneRel to < 1e-5f
    {
        const XMMATRIX modelPose = XMMatrixMultiply(
            XMMatrixRotationRollPitchYaw(0.25f, -0.60f, 0.12f),
            XMMatrixTranslation(0.18f, 1.24f, -0.31f));
        const XMMATRIX invModelPose = XMMatrixInverse(nullptr, modelPose);
        const XMMATRIX boneRel = XMMatrixMultiply(
            XMMatrixRotationRollPitchYaw(-0.45f, 0.95f, -0.22f),
            XMMatrixTranslation(-0.12f, 1.48f, 0.42f));
        const XMMATRIX skinM = XMMatrixMultiply(invModelPose, boneRel);

        XMFLOAT4X4 sMat{};
        XMStoreFloat4x4(&sMat, skinM);
        float m48[12]{};
        FrostbiteWeaponBridge::PackTransposedSkin48(sMat, m48);
        assert(FloatNear(m48[0], sMat._11, 1e-6f) && FloatNear(m48[3], sMat._41, 1e-6f));
        assert(FloatNear(m48[4], sMat._12, 1e-6f) && FloatNear(m48[7], sMat._42, 1e-6f));
        assert(FloatNear(m48[8], sMat._13, 1e-6f) && FloatNear(m48[11], sMat._43, 1e-6f));

        // Bind-pose vertex v_bind = v_local * ModelPose -> skinned via m48 == v_local * BoneRel
        const XMFLOAT3 vLocal(0.37f, -0.82f, 0.54f);
        XMFLOAT3 vBind{}, vExpected{};
        XMStoreFloat3(&vBind, XMVector3TransformCoord(XMLoadFloat3(&vLocal), modelPose));
        XMStoreFloat3(&vExpected, XMVector3TransformCoord(XMLoadFloat3(&vLocal), boneRel));

        const float gx = m48[0] * vBind.x + m48[1] * vBind.y + m48[2]  * vBind.z + m48[3];
        const float gy = m48[4] * vBind.x + m48[5] * vBind.y + m48[6]  * vBind.z + m48[7];
        const float gz = m48[8] * vBind.x + m48[9] * vBind.y + m48[10] * vBind.z + m48[11];
        assert(FloatNear(gx, vExpected.x, 1e-5f));
        assert(FloatNear(gy, vExpected.y, 1e-5f));
        assert(FloatNear(gz, vExpected.z, 1e-5f));
    }

    // 2. Shoulder Protraction + SolveTwoBoneArmIK: < 0.01mm (1e-5m) wrist error even at dist = 0.72m > L1+L2 (0.54m)
    {
        const XMFLOAT3 sh(0.18f, 1.42f, 0.03f);
        const float l1 = 0.28f;
        const float l2 = 0.26f; // L1 + L2 = 0.54m

        // Within reach -> shoulder NOT shifted
        const XMFLOAT3 nearWrist(0.20f, 1.38f, -0.35f);
        const XMFLOAT3 shNear = FrostbiteWeaponBridge::ComputeProtractedShoulderPos(sh, nearWrist, l1, l2, 0.995f);
        assert(Dist3(shNear, sh) < 1e-6f);

        // Beyond full arm extension: dist(sh, farWrist) == 0.72m > 0.54m -> protracts shoulder forward
        const XMFLOAT3 farWrist(0.18f, 1.42f, 0.03f - 0.72f);
        assert(FloatNear(Dist3(sh, farWrist), 0.72f, 1e-5f));
        const XMFLOAT3 shProtracted = FrostbiteWeaponBridge::ComputeProtractedShoulderPos(sh, farWrist, l1, l2, 0.995f);
        assert(FloatNear(Dist3(shProtracted, farWrist), 0.995f * (l1 + l2), 1e-5f));

        // Feed protracted shoulder into SolveTwoBoneArmIK -> wrist matches target to < 1e-5m (< 0.01mm)!
        const TwoBoneArmIKResult ik = FrostbiteWeaponBridge::SolveTwoBoneArmIK(
            shProtracted, farWrist, XMFLOAT3(0.4f, -1.0f, 0.1f), l1, l2);
        assert(ik.valid);
        assert(Dist3(ik.wristPos, farWrist) < 1e-5f);
        assert(FloatNear(Dist3(ik.shoulderPos, ik.elbowPos), l1, 1e-4f));
        assert(FloatNear(Dist3(ik.elbowPos, ik.wristPos), l2, 1e-4f));
    }

    // 3. Pure One-Handed Pistol Recognition (M1911: swdIsOneHanded=false, animBaseSet=1 wabsPstl -> true)
    {
        assert(FrostbiteWeaponBridge::IsPureOneHandedWeapon(false, 1) == true);  // M1911 / sidearm
        assert(FrostbiteWeaponBridge::IsPureOneHandedWeapon(true,  0) == true);  // explicit IsOneHanded
        assert(FrostbiteWeaponBridge::IsPureOneHandedWeapon(false, 0) == false); // two-handed rifle
        assert(FrostbiteWeaponBridge::IsPureOneHandedWeapon(false, 2) == false); // grenade (not pistol)
        assert(FrostbiteWeaponBridge::IsPureOneHandedWeapon(false, -1) == false);
    }

    // 4. Palm-Centered GripPose Anchor (BuildBaseRightWeaponPose): 0.0f lever-arm shift & unconditional -45 deg natural barrel pitch
    {
        VRConfig cfg{};
        xr::HandPoseState grip{};
        grip.isActive = true;
        grip.isPoseValid = true;
        grip.pose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.15f, 1.32f, -0.42f } };

        xr::HandPoseState aim{};
        aim.isActive = true;
        aim.isPoseValid = true;
        // AimPose sits 7cm ahead of palm and pitched -20 deg
        const XMVECTOR aimQ = XMQuaternionRotationAxis(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), -20.0f * DirectX::XM_PI / 180.0f);
        aim.pose.position = { 0.15f, 1.36f, -0.49f };
        XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(&aim.pose.orientation), aimQ);

        // Case A: Both valid -> Wave 3.3 anchors BOTH position & base orientation on grip + unconditional kDefaultNaturalBarrelPitchDeg (-45 deg)
        const XrPosef bothPose = VRInputMapper::BuildBaseRightWeaponPose(grip, aim, cfg);
        assert(FloatNear(bothPose.position.x, grip.pose.position.x, 1e-5f));
        assert(FloatNear(bothPose.position.y, grip.pose.position.y, 1e-5f));
        assert(FloatNear(bothPose.position.z, grip.pose.position.z, 1e-5f));
        const XMMATRIX bothRot = XMMatrixRotationQuaternion(XrQuaternionToXM(bothPose.orientation));
        const XMVECTOR bothFwd = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), bothRot);
        assert(FloatNear(XMVectorGetY(bothFwd), std::sin(VRInputMapper::kDefaultNaturalBarrelPitchDeg * DirectX::XM_PI / 180.0f), 1e-3f));

        // Rotate aim tracking ring wildly while palm stays fixed -> ZERO lever-arm position shift!
        const XMVECTOR aimQ2 = XMQuaternionRotationRollPitchYaw(0.70f, 1.05f, -0.35f);
        aim.pose.position = { 0.22f, 1.40f, -0.35f }; // tracking ring swung 9cm
        XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(&aim.pose.orientation), aimQ2);
        const XrPosef rotatedPose = VRInputMapper::BuildBaseRightWeaponPose(grip, aim, cfg);
        assert(FloatNear(rotatedPose.position.x, grip.pose.position.x, 1e-6f));
        assert(FloatNear(rotatedPose.position.y, grip.pose.position.y, 1e-6f));
        assert(FloatNear(rotatedPose.position.z, grip.pose.position.z, 1e-6f));

        // Case B: Only GripPose valid -> pitches grip orientation by kDefaultNaturalBarrelPitchDeg (-45 deg) around local +X
        xr::HandPoseState invalidAim{};
        const XrPosef gripOnly = VRInputMapper::BuildBaseRightWeaponPose(grip, invalidAim, cfg);
        assert(FloatNear(gripOnly.position.x, grip.pose.position.x, 1e-5f));
        assert(FloatNear(gripOnly.position.y, grip.pose.position.y, 1e-5f));
        assert(FloatNear(gripOnly.position.z, grip.pose.position.z, 1e-5f));
        const XMMATRIX gripOnlyRot = XMMatrixRotationQuaternion(XrQuaternionToXM(gripOnly.orientation));
        const XMVECTOR gripOnlyFwd = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), gripOnlyRot);
        assert(FloatNear(XMVectorGetY(gripOnlyFwd), std::sin(VRInputMapper::kDefaultNaturalBarrelPitchDeg * DirectX::XM_PI / 180.0f), 1e-3f));

        // Case C: Near-vertical ComputeTwoHandedBasis pole fallback (barrel pointing straight up +Y)
        XrVector3f bFwd{}, bUp{}, bRight{};
        XrQuaternionf bQuat{};
        assert(VRInputMapper::ComputeTwoHandedBasis(
            grip.pose,
            XrVector3f{ grip.pose.position.x, grip.pose.position.y + 0.40f, grip.pose.position.z },
            bFwd, bUp, bRight, bQuat));
        assert(std::isfinite(bFwd.x) && std::isfinite(bUp.y) && std::isfinite(bRight.z) && std::isfinite(bQuat.w));
        assert(FloatNear(bFwd.y, 1.0f, 1e-4f));
        const float dotRU = bRight.x * bUp.x + bRight.y * bUp.y + bRight.z * bUp.z;
        const float dotRF = bRight.x * bFwd.x + bRight.y * bFwd.y + bRight.z * bFwd.z;
        assert(FloatNear(dotRU, 0.0f, 1e-4f));
        assert(FloatNear(dotRF, 0.0f, 1e-4f));
    }

    std::cout << "[PASS] TestWave3_2Skin48ProtractionPistolAndAdsLock" << std::endl;
}

static void TestWave3_3NaturalBarrelPitchAndRightHandedSnapTurn() {
    // 1. PICO 4 natural grip (+45 deg upward handle-parallel axis) -> BuildBaseRightWeaponPose MUST output dead-level horizontal (0, 0, -1)
    //    anchored strictly at rightGripPose.pose.position even when rightAimPose is ALSO active at +45 deg!
    {
        assert(FloatNear(VRInputMapper::kDefaultNaturalBarrelPitchDeg, -45.0f, 1e-5f));
        VRConfig cfg{}; // default weaponAimPitchOffsetDeg == 0.0f

        xr::HandPoseState grip{};
        grip.isActive = true;
        grip.isPoseValid = true;
        grip.pose.position = { 0.20f, 1.35f, -0.35f };
        // Controller held naturally: local -Z pitched +45 deg upward along handle shaft -> (0, +0.7071, -0.7071)
        const XMVECTOR handleUp45 = XMQuaternionRotationAxis(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), +45.0f * DirectX::XM_PI / 180.0f);
        XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(&grip.pose.orientation), handleUp45);

        const XMVECTOR rawGripFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), XMMatrixRotationQuaternion(handleUp45));
        assert(FloatNear(XMVectorGetY(rawGripFwd), +0.70710678f, 1e-4f));
        assert(FloatNear(XMVectorGetZ(rawGripFwd), -0.70710678f, 1e-4f));

        xr::HandPoseState aim = grip;
        aim.pose.position = { 0.20f, 1.42f, -0.42f }; // 7cm out on tracking ring

        // Both active -> dead-level horizontal forward (0, 0, -1), anchored at grip.pose.position
        const XrPosef posedBoth = VRInputMapper::BuildBaseRightWeaponPose(grip, aim, cfg);
        assert(FloatNear(posedBoth.position.x, grip.pose.position.x, 1e-5f));
        assert(FloatNear(posedBoth.position.y, grip.pose.position.y, 1e-5f));
        assert(FloatNear(posedBoth.position.z, grip.pose.position.z, 1e-5f));
        const XMMATRIX rotBoth = XMMatrixRotationQuaternion(XrQuaternionToXM(posedBoth.orientation));
        const XMVECTOR fwdBoth = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), rotBoth);
        assert(std::fabs(XMVectorGetX(fwdBoth)) < 1e-4f);
        assert(std::fabs(XMVectorGetY(fwdBoth)) < 1e-4f);
        assert(XMVectorGetZ(fwdBoth) < -0.999f);

        // Grip-only -> also dead-level horizontal (0, 0, -1)
        xr::HandPoseState noAim{};
        const XrPosef posedGripOnly = VRInputMapper::BuildBaseRightWeaponPose(grip, noAim, cfg);
        const XMMATRIX rotGrip = XMMatrixRotationQuaternion(XrQuaternionToXM(posedGripOnly.orientation));
        const XMVECTOR fwdGrip = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), rotGrip);
        assert(std::fabs(XMVectorGetY(fwdGrip)) < 1e-4f);
        assert(XMVectorGetZ(fwdGrip) < -0.999f);

        // Aim-only fallback -> also applies -45 deg pitch cleanly
        xr::HandPoseState noGrip{};
        const XrPosef posedAimOnly = VRInputMapper::BuildBaseRightWeaponPose(noGrip, aim, cfg);
        const XMMATRIX rotAim = XMMatrixRotationQuaternion(XrQuaternionToXM(posedAimOnly.orientation));
        const XMVECTOR fwdAim = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), rotAim);
        assert(std::fabs(XMVectorGetY(fwdAim)) < 1e-4f);
        assert(XMVectorGetZ(fwdAim) < -0.999f);
    }

    // 2. Right-Stick Snap Turn sign verification via TrackingOrigin::GetWorldFromTracking() / ComposeEyeWorldMatrix:
    //    Push Right Stick RIGHT (+0.85) -> -45 deg -> camera forward (0,0,-1) turns to (+0.7071, 0, -0.7071) (TURNED RIGHT!)
    //    Push Right Stick LEFT  (-0.85) -> +45 deg -> camera forward (0,0,-1) turns to (-0.7071, 0, -0.7071) (TURNED LEFT!)
    {
        VRConfig cfg{};
        cfg.snapTurnDegrees = 45.0f;
        VRInputMapper mapper;

        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
        in.hmdPoseValid = true;

        // Push RIGHT
        in.rightInput.thumbstick.x = +0.85f;
        auto turnRight = mapper.Update(in, cfg);
        assert(FloatNear(turnRight.snapTurnDeltaDegrees, -45.0f, 1e-4f));

        TrackingOrigin originR{};
        originR.AddSnapTurn(turnRight.snapTurnDeltaDegrees * DirectX::XM_PI / 180.0f);
        const XMMATRIX eyeWorldR = XMMatrixMultiply(
            PoseToMatrix(XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } }),
            originR.GetWorldFromTracking());
        const XMVECTOR fwdR = XMVectorNegate(XMVectorSetW(eyeWorldR.r[2], 0.0f)); // camera forward = -row2
        assert(XMVectorGetX(fwdR) > +0.70f);
        assert(FloatNear(XMVectorGetX(fwdR), +0.70710678f, 1e-4f));
        assert(FloatNear(XMVectorGetZ(fwdR), -0.70710678f, 1e-4f));

        // Hold RIGHT -> latched, no repeat
        auto holdRight = mapper.Update(in, cfg);
        assert(FloatNear(holdRight.snapTurnDeltaDegrees, 0.0f, 1e-5f));

        // Center stick -> releases latch
        in.rightInput.thumbstick.x = 0.0f;
        mapper.Update(in, cfg);

        // Push LEFT
        in.rightInput.thumbstick.x = -0.85f;
        auto turnLeft = mapper.Update(in, cfg);
        assert(FloatNear(turnLeft.snapTurnDeltaDegrees, +45.0f, 1e-4f));

        TrackingOrigin originL{};
        originL.AddSnapTurn(turnLeft.snapTurnDeltaDegrees * DirectX::XM_PI / 180.0f);
        const XMMATRIX eyeWorldL = XMMatrixMultiply(
            PoseToMatrix(XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } }),
            originL.GetWorldFromTracking());
        const XMVECTOR fwdL = XMVectorNegate(XMVectorSetW(eyeWorldL.r[2], 0.0f));
        assert(XMVectorGetX(fwdL) < -0.70f);
        assert(FloatNear(XMVectorGetX(fwdL), -0.70710678f, 1e-4f));
        assert(FloatNear(XMVectorGetZ(fwdL), -0.70710678f, 1e-4f));
    }

    std::cout << "[PASS] TestWave3_3NaturalBarrelPitchAndRightHandedSnapTurn" << std::endl;
}

static void TestWave3_4NonSingularTorsoMicroScaleHide() {
    // 1. Native zero-scale vs Wave 3.4 micro-scale threshold guards (zero threshold-trap!)
    assert(FrostbiteWeaponBridge::IsNativeZeroScaleBone(0.0f) == true);
    assert(FrostbiteWeaponBridge::IsNativeZeroScaleBone(0.5e-4f) == true);
    assert(FrostbiteWeaponBridge::IsNativeZeroScaleBone(FrostbiteWeaponBridge::kTorsoHideMicroScale) == false);
    assert(FrostbiteWeaponBridge::IsNativeZeroScaleBone(1.0f) == false);

    assert(FloatNear(FrostbiteWeaponBridge::ClampSkin48Scale(FrostbiteWeaponBridge::kTorsoHideMicroScale), 0.002f, 1e-6f));
    assert(FloatNear(FrostbiteWeaponBridge::ClampSkin48Scale(0.0002f), FrostbiteWeaponBridge::kMinSkin48Scale, 1e-6f));
    assert(FloatNear(FrostbiteWeaponBridge::ClampSkin48Scale(0.0f), 1.0f, 1e-6f));
    assert(FloatNear(FrostbiteWeaponBridge::ClampSkin48Scale(9.0f), 4.0f, 1e-6f));

    // 2. BuildScaledSkin48: strictly non-singular positive determinant (~8e-9 > 0) and collapses 1.5m bind vertex to <= 4mm of relTuckPos
    {
        const XMMATRIX modelPose = XMMatrixMultiply(
            XMMatrixRotationRollPitchYaw(0.18f, -0.45f, 0.07f),
            XMMatrixTranslation(0.02f, 0.96f, -0.04f)); // Hips/pelvis bind pose
        const XMMATRIX invModelPoseM = XMMatrixInverse(nullptr, modelPose);
        XMFLOAT4X4 invModelPose{};
        XMStoreFloat4x4(&invModelPose, invModelPoseM);

        XMFLOAT4 quatRot{};
        XMStoreFloat4(&quatRot, XMQuaternionNormalize(XMQuaternionRotationRollPitchYaw(-0.30f, 1.10f, 0.25f)));
        const XMFLOAT3 relTuckPos(0.15f, 1.32f, -0.62f);

        float m48[12]{};
        FrostbiteWeaponBridge::BuildScaledSkin48(
            invModelPose, quatRot, relTuckPos, FrostbiteWeaponBridge::kTorsoHideMicroScale, m48);

        // Verify upper-left 3x3 determinant of packed 3x4 GPU matrix is strictly positive (s^3 = 8e-9 > 0)
        const double a00 = m48[0], a01 = m48[1], a02 = m48[2];
        const double a10 = m48[4], a11 = m48[5], a12 = m48[6];
        const double a20 = m48[8], a21 = m48[9], a22 = m48[10];
        const double det3 =
            a00 * (a11 * a22 - a12 * a21) -
            a01 * (a10 * a22 - a12 * a20) +
            a02 * (a10 * a21 - a11 * a20);
        assert(std::isfinite(det3));
        assert(det3 > 1.0e-9 && det3 < 2.0e-8); // expected 0.002^3 = 8.0e-9

        // Transform a 1.5m offset leg/coat bind-pose vertex vBind = vLocal * modelPose -> collapses within <= 4mm (exact 3.0mm) of relTuckPos!
        const XMFLOAT3 vLocal(0.50f, -1.20f, 0.7483315f); // |vLocal| == 1.500m
        XMFLOAT3 vBind{};
        XMStoreFloat3(&vBind, XMVector3TransformCoord(XMLoadFloat3(&vLocal), modelPose));

        const float gx = m48[0] * vBind.x + m48[1] * vBind.y + m48[2]  * vBind.z + m48[3];
        const float gy = m48[4] * vBind.x + m48[5] * vBind.y + m48[6]  * vBind.z + m48[7];
        const float gz = m48[8] * vBind.x + m48[9] * vBind.y + m48[10] * vBind.z + m48[11];

        const float dx = gx - relTuckPos.x;
        const float dy = gy - relTuckPos.y;
        const float dz = gz - relTuckPos.z;
        const float collapsedDist = std::sqrt(dx * dx + dy * dy + dz * dz);
        assert(std::isfinite(collapsedDist));
        assert(collapsedDist <= 0.004f); // <= 4 mm (exact 1.5m * 0.002 = 3.0mm)
        assert(FloatNear(collapsedDist, 0.003f, 1e-4f));
    }

    std::cout << "[PASS] TestWave3_4NonSingularTorsoMicroScaleHide" << std::endl;
}

static void TestWave4MountedWeaponInputAndHaptics() {
    // 1. Mounted weapon haptic profiles
    {
        const HapticProfile mg = XrActions::GetWeaponHapticProfile(WeaponHapticKind::MountedMgShot);
        assert(FloatNear(mg.amplitude, 0.82f, 1e-4f));
        assert(FloatNear(mg.frequencyHz, 110.0f, 1e-2f));
        assert(FloatNear(mg.durationSeconds, 0.032f, 1e-4f));

        const HapticProfile heat = XrActions::GetWeaponHapticProfile(WeaponHapticKind::MountedMgOverheatWarning);
        assert(FloatNear(heat.amplitude, 0.55f, 1e-4f));
        assert(FloatNear(heat.frequencyHz, 260.0f, 1e-2f));
        assert(FloatNear(heat.durationSeconds, 0.040f, 1e-4f));

        const HapticProfile cannon = XrActions::GetWeaponHapticProfile(WeaponHapticKind::MountedCannonShot);
        assert(FloatNear(cannon.amplitude, 1.00f, 1e-4f));
        assert(FloatNear(cannon.frequencyHz, 65.0f, 1e-2f));
        assert(FloatNear(cannon.durationSeconds, 0.095f, 1e-4f));
    }

    // 2. Controller-pointed open-sight mounted MG (Vickers/Maxim: inMountedWeapon=true, damped=false, opticalScope=false)
    {
        VRConfig cfg{};
        VRInputMapper mapper;
        mapper.CalibrateStandingHeight(1.68f, 1.56f);

        // HMD looking 90 deg LEFT (+PI/2 yaw) to verify Left Stick stays 100% seat-local (NOT rotated by HMD yaw)
        const XMVECTOR hmdLeft90 = XMQuaternionRotationAxis(XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), DirectX::XM_PIDIV2);
        XrPosef hmdLookLeft{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.25f, 0.0f } }; // 0.43m drop (>0.32m) -> crouch MUST be suppressed while mounted!
        XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(&hmdLookLeft.orientation), hmdLeft90);

        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.0111f;
        in.hmdPose = hmdLookLeft;
        in.hmdPoseValid = true;
        in.hasGameEyeHeight = true;
        in.gameEyeHeightMeters = 1.10f;
        in.inMountedWeapon = true;
        in.inVehicleOrTurret = true;
        in.isMountedWeaponDamped = false;
        in.mountedWeaponHasOpticalScope = false;
        in.allowTwoHandedForegrip = true;
        in.isOneHandedWeapon = false;
        in.activeWeaponClass = 19; // LMG class (must still track 1:1 on mounted MG without infantry 1H mass lag!)
        in.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.20f, 1.35f, -0.35f } } };
        in.rightAimPose  = in.rightHandPose;
        // Left hand 1.5m away from right hand -> distance-free Left Grip (>0.55) MUST still latch 2H spade grip!
        in.leftHandPose  = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { -1.30f, 1.35f, -0.35f } } };

        // Seed 1:1 pose + verify seat-local Left Stick (when Left Grip is NOT held) + physical squat suppression
        in.leftInput.thumbstick = { 1.0f, 0.0f }; // full right -> seat-local +X (moveD=true, autoSprintHeld=false)
        in.leftInput.grip = 0.0f;
        in.leftInput.trigger = 0.90f; // Open-sight Left Trigger -> virtualGunstockActive, NO opticalScope, NO engineSecondaryUse
        auto out1 = mapper.Update(in, cfg);
        assert(out1.moveD == true && out1.moveW == false && out1.moveA == false && out1.moveS == false);
        assert(FloatNear(out1.moveHmdLocal.x, 1.0f, 1e-4f));
        assert(FloatNear(out1.vehicleDriveStick.x, 1.0f, 1e-4f));
        assert(FloatNear(out1.moveWorldDir.x, 1.0f, 1e-4f)); // unrotated seat-local!
        assert(FloatNear(out1.moveWorldDir.z, 0.0f, 1e-4f));
        assert(out1.autoSprintHeld == false);
        assert(out1.crouchHeld == false && out1.proneHeld == false);
        assert(FloatNear(out1.stanceHeightCompensationMeters, 0.0f, 1e-5f));
        assert(out1.virtualGunstockActive == true);
        assert(out1.opticalScopeActive == false);
        assert(out1.engineSecondaryUseHeld == false);

        // Wave 5 / 12: Distance-free Left Grip (>0.55) latches mountedLeftGripHeld=true (spade grip) AND
        // activates Left Grip vehicle chord (mutes moveD/vehicleDriveStick while pushing stick right -> NextVehicleSeat!)
        in.leftInput.grip = 0.85f;
        auto outChord = mapper.Update(in, cfg);
        assert(outChord.mountedLeftGripHeld == true);
        assert(outChord.foregrip.isTwoHandedGripping == false);
        assert(outChord.foregrip.showProximityHintRing == false);
        assert(outChord.vehicleLeftChordHeld == true);
        assert(outChord.vehicleLeftChordDir == 2u);
        assert(outChord.moveD == false && FloatNear(outChord.vehicleDriveStick.x, 0.0f, 1e-4f));
        assert(outChord.HasAction(GameplayAction::NextVehicleSeat));

        // Release Left Trigger & Left Grip -> 1:1 tracking (step +20cm right must track 1:1 immediately, zero 1H LMG lag)
        in.leftInput.trigger = 0.0f;
        in.leftInput.grip = 0.0f;
        in.leftInput.thumbstick = { 0.0f, 0.0f };
        mapper.Update(in, cfg);
        in.rightHandPose.pose.position.x = 0.40f;
        in.rightAimPose = in.rightHandPose;
        auto outStep = mapper.Update(in, cfg);
        assert(outStep.mountedLeftGripHeld == false);
        assert(outStep.foregrip.isTwoHandedGripping == false);
        assert(FloatNear(outStep.effectiveRightWeaponPose.position.x, 0.40f, 1e-4f));

        // Open-sight controller-pointed MG keeps Right-Stick Snap Turn
        in.rightInput.thumbstick.x = +0.85f;
        auto outSnap = mapper.Update(in, cfg);
        assert(FloatNear(outSnap.snapTurnDeltaDegrees, -45.0f, 1e-4f));
        in.rightInput.thumbstick.x = 0.0f;
        mapper.Update(in, cfg);

        // Wave 4.3 / 12: A short press -> SwitchVehicleFireType (jumpVaultHeld == false);
        // L3 & R3 are suppressed in vehicles (zero L3/R3 high-frequency dependency; Spot/Seat live on Left Grip + Stick!)
        in.rightInput.primaryButton = true;
        auto outAPress = mapper.Update(in, cfg);
        assert(outAPress.jumpVaultHeld == false);
        assert(outAPress.HasAction(GameplayAction::SwitchVehicleFireType));
        in.rightInput.primaryButton = false;
        mapper.Update(in, cfg);

        in.leftInput.thumbstickClick = true;
        mapper.Update(in, cfg);
        in.leftInput.thumbstickClick = false;
        auto outL3 = mapper.Update(in, cfg);
        assert(!outL3.HasAction(GameplayAction::SpotTarget));
        assert(!outL3.HasAction(GameplayAction::MeleeAttack));
        assert(!outL3.HasAction(GameplayAction::EquipMeleeWeapon));

        // Wave 5: B short press -> Reload; B long press (>= 0.55s) -> unified ExitVehicle
        in.rightInput.secondaryButton = true;
        in.deltaTimeSeconds = 0.10f;
        mapper.Update(in, cfg);
        in.rightInput.secondaryButton = false;
        auto outBShort = mapper.Update(in, cfg);
        assert(outBShort.HasAction(GameplayAction::Reload));

        in.rightInput.secondaryButton = true;
        in.deltaTimeSeconds = 0.60f;
        auto outBLong = mapper.Update(in, cfg);
        assert(outBLong.HasAction(GameplayAction::ExitVehicle));
        in.rightInput.secondaryButton = false;
        in.deltaTimeSeconds = 0.0111f;
        mapper.Update(in, cfg);

        // R3 short press suppressed in vehicles (never toggles 3P camera, Crouch, Prone, or blind seat cycle!)
        in.rightInput.thumbstickClick = true;
        mapper.Update(in, cfg);
        in.rightInput.thumbstickClick = false;
        auto outR3 = mapper.Update(in, cfg);
        assert(!outR3.HasAction(GameplayAction::CycleVehicleSeat));
        assert(!outR3.HasAction(GameplayAction::ToggleCrouch));
        assert(!outR3.HasAction(GameplayAction::ToggleProne));

        // Wave 5: Right Grip in RightShoulder zone while mounted holds tripod spade grip (mountedRightGripHeld=true),
        // MUST NOT switch primary and MUST NEVER emit ExitVehicle even on long hold!
        in.rightHandPose.pose.position = BodyLocalToWorld(hmdLookLeft, +0.24f, -0.05f, -0.18f);
        in.rightInput.grip = 0.90f;
        in.deltaTimeSeconds = 0.10f;
        auto outGripShort = mapper.Update(in, cfg);
        assert(outGripShort.mountedRightGripHeld == true);
        assert(!outGripShort.HasAction(GameplayAction::SwitchPrimaryWeapon));
        assert(!outGripShort.HasAction(GameplayAction::ExitVehicle));
        in.deltaTimeSeconds = 0.60f;
        auto outGripLong = mapper.Update(in, cfg);
        assert(outGripLong.mountedRightGripHeld == true);
        assert(!outGripLong.HasAction(GameplayAction::ExitVehicle));
        in.rightInput.grip = 0.0f;
        in.deltaTimeSeconds = 0.0111f;
        mapper.Update(in, cfg);

        // Wave 5: Right Grip in FaceMask zone while mounted:
        //   - short tap (< 0.55s) emits ToggleGasMask on release;
        //   - long hold (>= 0.55s) does NOT emit ExitVehicle (unified exit is Long-Press B).
        in.rightHandPose.pose.position = BodyLocalToWorld(hmdLookLeft, 0.0f, 0.0f, +0.10f);
        in.rightInput.grip = 0.90f;
        in.deltaTimeSeconds = 0.10f;
        auto outMaskPress = mapper.Update(in, cfg);
        assert(!outMaskPress.HasAction(GameplayAction::ToggleGasMask));
        assert(!outMaskPress.HasAction(GameplayAction::ExitVehicle));
        in.rightInput.grip = 0.0f;
        auto outMaskShortRel = mapper.Update(in, cfg);
        assert(outMaskShortRel.HasAction(GameplayAction::ToggleGasMask));
        assert(!outMaskShortRel.HasAction(GameplayAction::ExitVehicle));

        in.rightInput.grip = 0.90f;
        in.deltaTimeSeconds = 0.10f;
        mapper.Update(in, cfg);
        in.deltaTimeSeconds = 0.60f;
        auto outMaskLongHold = mapper.Update(in, cfg);
        assert(!outMaskLongHold.HasAction(GameplayAction::ExitVehicle));
        assert(!outMaskLongHold.HasAction(GameplayAction::ToggleGasMask));
    }

    // 3. Damped heavy weapon with optical scope (Field Gun FK96: isMountedWeaponDamped=true, mountedWeaponHasOpticalScope=true)
    {
        VRConfig cfg{};
        VRInputMapper mapper;

        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.0111f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.55f, 0.0f } };
        in.hmdPoseValid = true;
        in.inMountedWeapon = true;
        in.inVehicleOrTurret = true;
        in.isMountedWeaponDamped = true;
        in.mountedWeaponHasOpticalScope = true;
        in.allowTwoHandedForegrip = false;

        // Right Stick diagonal push -> outputs continuous turretAimStick, suppresses SnapTurn & Right-Stick-Up SpotTarget
        in.rightInput.thumbstick = { 0.80f, 0.90f };
        auto outRaw = mapper.Update(in, cfg);
        assert(FloatNear(outRaw.snapTurnDeltaDegrees, 0.0f, 1e-5f));
        assert(!outRaw.HasAction(GameplayAction::SpotTarget));
        assert(outRaw.turretAimStick.x > 0.60f && outRaw.turretAimStick.y > 0.70f);
        assert(outRaw.opticalScopeActive == false);
        assert(outRaw.engineSecondaryUseHeld == false);

        // Hold Left Trigger -> opticalScopeActive == true, engineSecondaryUseHeld == true, turretAimStick scaled by 0.40x fine aim!
        in.leftInput.trigger = 0.90f;
        auto outScoped = mapper.Update(in, cfg);
        assert(outScoped.opticalScopeActive == true);
        assert(outScoped.engineSecondaryUseHeld == true);
        assert(FloatNear(outScoped.turretAimStick.x, outRaw.turretAimStick.x * 0.40f, 1e-4f));
        assert(FloatNear(outScoped.turretAimStick.y, outRaw.turretAimStick.y * 0.40f, 1e-4f));
    }

    std::cout << "[PASS] TestWave4MountedWeaponInputAndHaptics" << std::endl;
}

static void TestWave4MountedWeaponBridgeMathAndClassification() {
    // 1. Optical scope classification
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponOpticalScope(0, 0, false, false) == false); // Vickers open sight
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponOpticalScope(0x1C1E0000, 0, false, false) == true);
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponOpticalScope(0, 0x1C1E0000, false, false) == true);
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponOpticalScope(0, 0, true, false) == true);
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponOpticalScope(0, 0, false, true) == true);

    // 2. Damping classification (Vickers 400 RPM vs Field Gun FK96 / heavy cannons)
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponDamped(false, 400.0f, 0, false) == false); // Vickers HMG
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponDamped(false, 600.0f, 250, false) == false);
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponDamped(true,  400.0f, 0, false) == true);  // damped RotationBody
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponDamped(false, 25.0f,  5, false) == true);  // low-RPM cannon
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponDamped(false, 0.0f,   1, false) == true);  // single-shot artillery
    assert(FrostbiteWeaponBridge::ClassifyMountedWeaponDamped(false, 400.0f, 0, true)  == true);  // heavy cannon name

    // 3. ComputeMountedTurretTargetYawPitch + ComposeMountedShootSpaceFromAngles round-trip & clamping
    {
        // Mount base rotated +30 deg around +Y (row0=+Left, row1=+Up, row2=+Fwd)
        const float baseYaw = 30.0f * DirectX::XM_PI / 180.0f;
        const float cb = std::cos(baseYaw);
        const float sb = std::sin(baseYaw);
        // Frostbite right-handed mount: +Fwd = (sin, 0, cos), +Up = (0, 1, 0), +Left = (cos, 0, -sin)
        XMFLOAT4X4 mountBase{};
        mountBase._11 = cb;  mountBase._12 = 0.0f; mountBase._13 = -sb; mountBase._14 = 0.0f;
        mountBase._21 = 0.0f; mountBase._22 = 1.0f; mountBase._23 = 0.0f; mountBase._24 = 0.0f;
        mountBase._31 = sb;  mountBase._32 = 0.0f; mountBase._33 =  cb; mountBase._34 = 0.0f;
        mountBase._41 = 10.0f; mountBase._42 = 2.0f; mountBase._43 = -5.0f; mountBase._44 = 1.0f;

        const float minYaw   = -60.0f * DirectX::XM_PI / 180.0f;
        const float maxYaw   = +60.0f * DirectX::XM_PI / 180.0f;
        const float minPitch = -15.0f * DirectX::XM_PI / 180.0f;
        const float maxPitch = +35.0f * DirectX::XM_PI / 180.0f;

        // Inside-limits target: localYaw = +20 deg, localPitch = +12 deg
        const float wantYaw   = +20.0f * DirectX::XM_PI / 180.0f;
        const float wantPitch = +12.0f * DirectX::XM_PI / 180.0f;
        const XMFLOAT3 pivot(10.0f, 2.2f, -5.0f);
        const XMFLOAT4X4 refShoot = FrostbiteWeaponBridge::ComposeMountedShootSpaceFromAngles(
            mountBase, pivot, wantYaw, wantPitch);

        // Verify orthonormal Frostbite shootSpace (row0=+Left, row1=+Up, row2=+Fwd)
        const XMVECTOR sL = XMVectorSet(refShoot._11, refShoot._12, refShoot._13, 0.0f);
        const XMVECTOR sU = XMVectorSet(refShoot._21, refShoot._22, refShoot._23, 0.0f);
        const XMVECTOR sF = XMVectorSet(refShoot._31, refShoot._32, refShoot._33, 0.0f);
        assert(FloatNear(XMVectorGetX(XMVector3Length(sL)), 1.0f, 1e-4f));
        assert(FloatNear(XMVectorGetX(XMVector3Length(sU)), 1.0f, 1e-4f));
        assert(FloatNear(XMVectorGetX(XMVector3Length(sF)), 1.0f, 1e-4f));
        assert(std::fabs(XMVectorGetX(XMVector3Dot(sL, sU))) < 1e-4f);
        assert(std::fabs(XMVectorGetX(XMVector3Dot(sU, sF))) < 1e-4f);
        assert(std::fabs(XMVectorGetX(XMVector3Dot(sF, sL))) < 1e-4f);

        float recoveredYaw = 0.0f, recoveredPitch = 0.0f;
        assert(FrostbiteWeaponBridge::ComputeMountedTurretTargetYawPitch(
            mountBase, XMFLOAT3(refShoot._31, refShoot._32, refShoot._33),
            minYaw, maxYaw, minPitch, maxPitch, recoveredYaw, recoveredPitch));
        assert(FloatNear(recoveredYaw, wantYaw, 1e-4f));
        assert(FloatNear(recoveredPitch, wantPitch, 1e-4f));

        // Out-of-limits target (directly behind mount & steep down) -> strictly clamped to [minYaw..maxYaw] x [minPitch..maxPitch]
        float clampedYaw = 0.0f, clampedPitch = 0.0f;
        assert(FrostbiteWeaponBridge::ComputeMountedTurretTargetYawPitch(
            mountBase, XMFLOAT3(-sb, -0.90f, -cb),
            minYaw, maxYaw, minPitch, maxPitch, clampedYaw, clampedPitch));
        assert(clampedYaw >= minYaw - 1e-5f && clampedYaw <= maxYaw + 1e-5f);
        assert(FloatNear(clampedPitch, minPitch, 1e-4f));

        // 4. ComputeMountedSightAnchorPos: pivot - row0*sideRight + row1*up - row2*back
        const XMFLOAT3 anchor = FrostbiteWeaponBridge::ComputeMountedSightAnchorPos(refShoot, 0.16f, 0.06f, 0.12f);
        assert(FloatNear(anchor.x, pivot.x - refShoot._11 * 0.16f + refShoot._21 * 0.06f - refShoot._31 * 0.12f, 1e-5f));
        assert(FloatNear(anchor.y, pivot.y - refShoot._12 * 0.16f + refShoot._22 * 0.06f - refShoot._32 * 0.12f, 1e-5f));
        assert(FloatNear(anchor.z, pivot.z - refShoot._13 * 0.16f + refShoot._23 * 0.06f - refShoot._33 * 0.12f, 1e-5f));
    }

    // 5. IntegrateDampedTurretAngles (+stickX turns RIGHT -> decreases yaw; +stickY elevates UP -> increases pitch; clamps)
    {
        float yOut = 0.0f, pOut = 0.0f;
        FrostbiteWeaponBridge::IntegrateDampedTurretAngles(
            0.0f, 0.0f, +1.0f, +0.5f, 0.05f, 0.80f, 0.60f, -0.50f, +0.50f, -0.20f, +0.30f, yOut, pOut);
        assert(FloatNear(yOut, -0.04f, 1e-5f));
        assert(FloatNear(pOut, +0.015f, 1e-5f));

        // Clamp saturation test
        FrostbiteWeaponBridge::IntegrateDampedTurretAngles(
            -0.49f, +0.29f, +1.0f, +1.0f, 0.10f, 1.0f, 1.0f, -0.50f, +0.50f, -0.20f, +0.30f, yOut, pOut);
        assert(FloatNear(yOut, -0.50f, 1e-5f));
        assert(FloatNear(pOut, +0.30f, 1e-5f));
    }

    // 6. DecoupledRigYawState::UpdateForCamera locks horizon yaw to mountHullYawRad in VehicleOrTurret3D
    {
        DecoupledRigYawState rigYaw{};
        const float y1 = rigYaw.UpdateForCamera(
            ActiveCameraKind::VehicleOrTurret3D, 0x1000, 1, /*incomingViewYaw=*/1.23f,
            /*inMountedWeapon=*/true, /*hasMountHullTransform=*/true, /*mountHullYawRad=*/0.42f);
        assert(FloatNear(y1, 0.42f, 1e-5f));
        // Swinging MG barrel changes incomingViewYaw wildly -> rig yaw stays 100% locked to mountHullYawRad!
        const float y2 = rigYaw.UpdateForCamera(
            ActiveCameraKind::VehicleOrTurret3D, 0x1000, 1, /*incomingViewYaw=*/-0.95f,
            true, true, 0.42f);
        assert(FloatNear(y2, 0.42f, 1e-5f));
        // Turning Field Gun carriage updates mountHullYawRad smoothly
        const float y3 = rigYaw.UpdateForCamera(
            ActiveCameraKind::VehicleOrTurret3D, 0x1000, 1, -0.95f,
            true, true, 0.68f);
        assert(FloatNear(y3, 0.68f, 1e-5f));
    }

    std::cout << "[PASS] TestWave4MountedWeaponBridgeMathAndClassification" << std::endl;
}

static void TestWave4_1ClientAimEntitySignsAndIMouseTurretServo() {
    // 1. ComputeClientAimEntityLocalYawPitch: exact PID 28892 sign convention
    //    simYaw = -atan2(localLeft, localFwd) (+ = RIGHT CW, - = LEFT CCW), simPitch = +asin(localUp) (+ = UP)
    {
        // Mount facing +Z: row0 = +Left (+X in FB right-handed), row1 = +Up (+Y), row2 = +Fwd (+Z)
        XMFLOAT4X4 mountBase{};
        mountBase._11 = 1.0f; mountBase._12 = 0.0f; mountBase._13 = 0.0f; mountBase._14 = 0.0f;
        mountBase._21 = 0.0f; mountBase._22 = 1.0f; mountBase._23 = 0.0f; mountBase._24 = 0.0f;
        mountBase._31 = 0.0f; mountBase._32 = 0.0f; mountBase._33 = 1.0f; mountBase._34 = 0.0f;
        mountBase._41 = 0.0f; mountBase._42 = 0.0f; mountBase._43 = 0.0f; mountBase._44 = 1.0f;

        const float minY = -1.0f, maxY = +1.0f, minP = -0.35f, maxP = +0.60f;

        // Pointing RIGHT (-row0) & UP (+row1) -> simYaw > 0, simPitch > 0
        float sy = 0.0f, sp = 0.0f;
        assert(FrostbiteWeaponBridge::ComputeClientAimEntityLocalYawPitch(
            mountBase, XMFLOAT3(-0.30f, +0.20f, 0.9327f), minY, maxY, minP, maxP, sy, sp));
        assert(sy > +0.25f && sy < +0.35f);
        assert(sp > +0.18f && sp < +0.22f);

        // Pointing LEFT (+row0) & DOWN (-row1) -> simYaw < 0, simPitch < 0
        assert(FrostbiteWeaponBridge::ComputeClientAimEntityLocalYawPitch(
            mountBase, XMFLOAT3(+0.30f, -0.20f, 0.9327f), minY, maxY, minP, maxP, sy, sp));
        assert(sy < -0.25f && sy > -0.35f);
        assert(sp < -0.18f && sp > -0.22f);

        // PID 28892 live mount transform numerical cross-check:
        //   m_baseTransform row2 = (-0.4401, 0, 0.8980), row0 = (+0.8980, 0, +0.4401)
        //   turning LEFT by +0.0808 rad & pitching UP by +0.0815 rad -> simYaw == -0.0808, simPitch == +0.0815
        XMFLOAT4X4 liveBase{};
        liveBase._11 =  0.8980f; liveBase._12 = 0.0f; liveBase._13 = 0.4401f; liveBase._14 = 0.0f;
        liveBase._21 =  0.0f;    liveBase._22 = 1.0f; liveBase._23 = 0.0f;    liveBase._24 = 0.0f;
        liveBase._31 = -0.4401f; liveBase._32 = 0.0f; liveBase._33 = 0.8980f; liveBase._34 = 0.0f;
        liveBase._44 =  1.0f;
        const float liveYaw = -0.080822f; // CCW left
        const float livePitch = +0.081485f;
        const float cP = std::cos(livePitch), sP = std::sin(livePitch);
        const float cY = std::cos(-liveYaw),  sY = std::sin(-liveYaw); // localLeft = +sin(-simYaw), localFwd = cos(-simYaw)
        const XMFLOAT3 liveFwd(
            (liveBase._31 * cY + liveBase._11 * sY) * cP,
            sP,
            (liveBase._33 * cY + liveBase._13 * sY) * cP);
        assert(FrostbiteWeaponBridge::ComputeClientAimEntityLocalYawPitch(
            liveBase, liveFwd, -1.5f, +1.5f, -0.5f, +0.8f, sy, sp));
        assert(FloatNear(sy, liveYaw, 1e-4f));
        assert(FloatNear(sp, livePitch, 1e-4f));

        // Out-of-range clamp check
        assert(FrostbiteWeaponBridge::ComputeClientAimEntityLocalYawPitch(
            mountBase, XMFLOAT3(-0.95f, +0.95f, 0.05f), minY, maxY, minP, maxP, sy, sp));
        assert(FloatNear(sy, maxY, 1e-5f));
        assert(FloatNear(sp, maxP, 1e-5f));
    }

    // 2. ComputeMountedTurretServoMouseDelta: signs, deadzone, 360-wrap, sensitivity scaling & closed-loop convergence
    {
        float fx = 0.0f, fy = 0.0f;
        int32_t dx = 0, dy = 0;

        // Target RIGHT (+0.20 rad) and UP (+0.15 rad) -> +dx (right), -dy (up)
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            0.0f, 0.0f, +0.20f, +0.15f, 0.07f, fx, fy, dx, dy, false);
        assert(dx > 0);
        assert(dy < 0);

        // Higher mouse sensitivity (0.14 vs 0.07) -> roughly half the counts for same error
        float fx2 = 0.0f, fy2 = 0.0f;
        int32_t dx2 = 0, dy2 = 0;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            0.0f, 0.0f, +0.20f, +0.15f, 0.14f, fx2, fy2, dx2, dy2, false);
        assert(dx2 > 0 && dx2 < dx);
        assert(dy2 < 0 && dy2 > dy);

        // Inside deadzone (<= 0.0015 rad) -> zero counts & resets fractional accumulators
        fx = 0.75f; fy = -0.75f;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            0.10f, 0.05f, 0.1008f, 0.0492f, 0.07f, fx, fy, dx, dy, false);
        assert(dx == 0 && dy == 0);
        assert(FloatNear(fx, 0.0f, 1e-6f) && FloatNear(fy, 0.0f, 1e-6f));

        // 360-degree turret wrap across +/-PI: cur=+3.10 -> target=-3.10 is shortest +0.083 rad RIGHT (+dx > 0!)
        fx = 0.0f; fy = 0.0f;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            +3.10f, 0.0f, -3.10f, 0.0f, 0.07f, fx, fy, dx, dy, true);
        assert(dx > 0 && dx <= 35);

        // Closed-loop convergence simulation using live BF1 analytical plant (sens / 25.0f = 0.07*0.1*0.4 = 0.0028 rad/count)
        float curY = -0.35f, curP = -0.10f;
        const float tgtY = +0.42f, tgtP = +0.24f;
        const float sens = 0.07f;
        fx = 0.0f; fy = 0.0f;
        for (int step = 0; step < 25; ++step) {
            FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
                curY, curP, tgtY, tgtP, sens, fx, fy, dx, dy, false);
            curY += static_cast<float>(dx) * (sens / 25.0f);
            curP -= static_cast<float>(dy) * (sens / 25.0f);
            assert(curY <= tgtY + 0.01f); // no overshoot
            assert(curP <= tgtP + 0.01f);
        }
        assert(std::fabs(curY - tgtY) <= 0.002f);
        assert(std::fabs(curP - tgtP) <= 0.002f);
    }

    // 3. ComputeDampedTurretStickMouseDelta: +stickX -> +dx (right), +stickY -> -dy (up), deadzone & sens scaling
    {
        float fx = 0.0f, fy = 0.0f;
        int32_t dx = 0, dy = 0;
        FrostbiteWeaponBridge::ComputeDampedTurretStickMouseDelta(
            +1.0f, +0.75f, 0.016f, 0.07f, fx, fy, dx, dy);
        assert(dx > 0);
        assert(dy < 0);

        // Deadzone -> 0 counts & resets frac
        FrostbiteWeaponBridge::ComputeDampedTurretStickMouseDelta(
            0.005f, -0.005f, 0.016f, 0.07f, fx, fy, dx, dy);
        assert(dx == 0 && dy == 0);
        assert(FloatNear(fx, 0.0f, 1e-6f) && FloatNear(fy, 0.0f, 1e-6f));
    }

    std::cout << "[PASS] TestWave4_1ClientAimEntitySignsAndIMouseTurretServo" << std::endl;
}

static void TestWave4_2ZeroDampingUnwrapSpadeGripAndMountedBodyHide() {
    // 1. Frostbite [0, 2*pi) left-locked yaw unwrap (PID 57744: -60 deg stored as 5.235988 rad)
    {
        const float unwrappedMinus60 = FrostbiteWeaponBridge::WrapAngleSignedPi(5.235988f);
        assert(FloatNear(unwrappedMinus60, -1.047198f, 1e-4f));
        assert(FloatNear(FrostbiteWeaponBridge::WrapAngleSignedPi(0.0f), 0.0f, 1e-6f));
        assert(FloatNear(FrostbiteWeaponBridge::WrapAngleSignedPi(DirectX::XM_2PI - 0.15f), -0.15f, 1e-4f));

        // Previously: errYaw = (-0.10) - 5.235988 = -5.336 -> dx = -180 (pinned hard left!).
        // Wave 4.2: unwrapped (-0.10) - (-1.0472) = +0.9472 -> dx > 0 (turns RIGHT cleanly)!
        float fx = 0.0f, fy = 0.0f;
        int32_t dx = 0, dy = 0;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            5.235988f, -0.180f, -0.10f, 0.0f, 0.07f, fx, fy, dx, dy, /*wrapYaw360=*/false);
        assert(dx > 300); // ~+0.9472 * 357.14 = +338 counts RIGHT!
        assert(dy < -50); // ~-0.180 * 357.14 = -64 counts UP!

        // Crossing 0 deg seamlessly from wrapped negative (-0.30 rad = 5.9832 rad) to +0.30 rad
        fx = 0.0f; fy = 0.0f;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            DirectX::XM_2PI - 0.30f, 0.0f, +0.30f, 0.0f, 0.07f, fx, fy, dx, dy, /*wrapYaw360=*/false);
        assert(dx > 200 && dx < 230); // +0.60 * 357.14 = +214 counts RIGHT!

        // Limited-arc tripod (wrapYaw360=false) MUST NOT wrap across rear 180 deg dead-band:
        // cur=-1.04 rad -> tgt=+1.04 rad goes through 0 (+2.08 rad -> +dx > 0)
        fx = 0.0f; fy = 0.0f;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            DirectX::XM_2PI - 1.04f, 0.0f, +1.04f, 0.0f, 0.07f, fx, fy, dx, dy, /*wrapYaw360=*/false);
        assert(dx > 700);
    }

    // 2. Zero-damping single-tick 1:1 dead-beat convergence (sens=0.07 -> 0.0028 rad/count) & onlineCountsScale [0.65, 1.55] clamp
    {
        float fx = 0.0f, fy = 0.0f;
        int32_t dx = 0, dy = 0;
        const float sens = 0.07f;
        float curY = 0.0f, curP = 0.0f;
        const float tgtY = +0.30f, tgtP = -0.20f;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            curY, curP, tgtY, tgtP, sens, fx, fy, dx, dy, false, 1.0f);
        curY += static_cast<float>(dx) * (sens / 25.0f);
        curP -= static_cast<float>(dy) * (sens / 25.0f);
        // 1 single tick closes >99% of error into/near the 0.0012 rad deadzone!
        assert(std::fabs(curY - tgtY) < 0.003f);
        assert(std::fabs(curP - tgtP) < 0.003f);

        // Subsequent ticks produce zero overshoot and settle cleanly
        for (int s = 0; s < 4; ++s) {
            FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
                curY, curP, tgtY, tgtP, sens, fx, fy, dx, dy, false, 1.0f);
            curY += static_cast<float>(dx) * (sens / 25.0f);
            curP -= static_cast<float>(dy) * (sens / 25.0f);
            assert(std::fabs(curY - tgtY) <= 0.003f);
            assert(std::fabs(curP - tgtP) <= 0.003f);
        }

        // Verify onlineCountsScale clamps strictly to [0.65f, 1.55f]
        float fxLow = 0.0f, fyLow = 0.0f, fxFloor = 0.0f, fyFloor = 0.0f;
        int32_t dxLow = 0, dyLow = 0, dxFloor = 0, dyFloor = 0;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(0.0f, 0.0f, 0.20f, 0.0f, sens, fxLow, fyLow, dxLow, dyLow, false, 0.10f);
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(0.0f, 0.0f, 0.20f, 0.0f, sens, fxFloor, fyFloor, dxFloor, dyFloor, false, 0.65f);
        assert(dxLow == dxFloor);

        float fxHigh = 0.0f, fyHigh = 0.0f, fxCeil = 0.0f, fyCeil = 0.0f;
        int32_t dxHigh = 0, dyHigh = 0, dxCeil = 0, dyCeil = 0;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(0.0f, 0.0f, 0.20f, 0.0f, sens, fxHigh, fyHigh, dxHigh, dyHigh, false, 9.00f);
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(0.0f, 0.0f, 0.20f, 0.0f, sens, fxCeil, fyCeil, dxCeil, dyCeil, false, 1.55f);
        assert(dxHigh == dxCeil);
        assert(dxCeil > dxFloor);
    }

    // 3. Side-by-side Spade-Grip 2H Mode (ComputeMountedSpadeGripAimDirection)
    {
        auto MakeHandM = [](float x, float y, float z, float yawRad = 0.0f) -> XMFLOAT4X4 {
            XMFLOAT4X4 m{};
            XMMATRIX r = XMMatrixRotationY(yawRad);
            r.r[3] = XMVectorSet(x, y, z, 1.0f);
            XMStoreFloat4x4(&m, r);
            return m;
        };

        bool hasLatched = false;
        float latchedBarYaw = 0.0f;
        // Side-by-side hands facing -Z: L=(-0.16, 1.20, 0.0), R=(+0.16, 1.20, 0.0)
        const XMFLOAT4X4 rNeutral = MakeHandM(+0.16f, 1.20f, 0.0f);
        const XMFLOAT4X4 lNeutral = MakeHandM(-0.16f, 1.20f, 0.0f);

        // Frame 1 (latch frame): ZERO jump — strictly (0, 0, -1), NOT 90 deg left!
        const XMFLOAT3 dir0 = FrostbiteWeaponBridge::ComputeMountedSpadeGripAimDirection(
            rNeutral, lNeutral, hasLatched, latchedBarYaw, 0.50f);
        assert(hasLatched == true);
        assert(FloatNear(dir0.x,  0.0f, 1e-4f));
        assert(FloatNear(dir0.y,  0.0f, 1e-4f));
        assert(FloatNear(dir0.z, -1.0f, 1e-4f));

        // Frame 2: push LEFT hand forward (z=-0.10) & pull RIGHT hand back (z=+0.10) -> turns RIGHT (+X > 0)!
        const XMFLOAT4X4 rPull = MakeHandM(+0.16f, 1.20f, +0.10f);
        const XMFLOAT4X4 lPush = MakeHandM(-0.16f, 1.20f, -0.10f);
        const XMFLOAT3 dirRight = FrostbiteWeaponBridge::ComputeMountedSpadeGripAimDirection(
            rPull, lPush, hasLatched, latchedBarYaw, 0.50f);
        assert(dirRight.x > +0.25f);
        assert(dirRight.z < -0.90f);

        // Frame 3: push RIGHT hand forward (z=-0.10) & pull LEFT hand back (z=+0.10) -> turns LEFT (-X < 0)!
        const XMFLOAT4X4 rPush = MakeHandM(+0.16f, 1.20f, -0.10f);
        const XMFLOAT4X4 lPull = MakeHandM(-0.16f, 1.20f, +0.10f);
        const XMFLOAT3 dirLeft = FrostbiteWeaponBridge::ComputeMountedSpadeGripAimDirection(
            rPush, lPull, hasLatched, latchedBarYaw, 0.50f);
        assert(dirLeft.x < -0.25f);
        assert(dirLeft.z < -0.90f);
    }

    // 4. Roomscale Walk-Away Arm Auto-Hide Hysteresis (>0.48m hide, <0.40m restore, XZ-only)
    {
        const XMFLOAT3 seat(10.0f, 1.50f, -20.0f);
        bool hidden = false;

        // Near seat (0.30m) & squatting in place (dy=-0.50m) -> stays visible
        hidden = FrostbiteWeaponBridge::ComputeMountedWalkAwayHideArms(XMFLOAT3(10.30f, 1.00f, -20.0f), seat, hidden);
        assert(hidden == false);

        // At exact hide threshold (0.48m <= 0.48m) while visible -> stays visible
        hidden = FrostbiteWeaponBridge::ComputeMountedWalkAwayHideArms(XMFLOAT3(10.48f, 1.50f, -20.0f), seat, hidden);
        assert(hidden == false);

        // Walked away (0.50m > 0.48m) -> hides arms!
        hidden = FrostbiteWeaponBridge::ComputeMountedWalkAwayHideArms(XMFLOAT3(10.50f, 1.50f, -20.0f), seat, hidden);
        assert(hidden == true);

        // Step slightly closer (0.44m >= 0.40m) while hidden -> stays hidden (hysteresis prevents flicker)
        hidden = FrostbiteWeaponBridge::ComputeMountedWalkAwayHideArms(XMFLOAT3(10.44f, 1.50f, -20.0f), seat, hidden);
        assert(hidden == true);

        // Step back behind spade grips (0.38m < 0.40m) -> restores arms!
        hidden = FrostbiteWeaponBridge::ComputeMountedWalkAwayHideArms(XMFLOAT3(10.38f, 1.50f, -20.0f), seat, hidden);
        assert(hidden == false);
    }

    std::cout << "[PASS] TestWave4_2ZeroDampingUnwrapSpadeGripAndMountedBodyHide" << std::endl;
}

static void TestWave4_3LeftPitchParityTankSponsonClassificationAndDirectBarrelServo() {
    // 1. BuildBaseLeftWeaponPose: -45 deg natural barrel pitch parity with Right Hand + mirrored lateral offsets
    {
        VRConfig cfg{};
        cfg.weaponAimPitchOffsetDeg = 5.0f;
        cfg.weaponAimYawOffsetDeg   = 8.0f;
        cfg.weaponPosOffsetRight    = 0.03f;

        const XMVECTOR handleUp45 = XMQuaternionRotationAxis(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), +45.0f * DirectX::XM_PI / 180.0f);
        xr::HandPoseState lGrip{};
        lGrip.isActive = true;
        lGrip.isPoseValid = true;
        lGrip.pose.position = { -0.16f, 1.30f, -0.35f };
        XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(&lGrip.pose.orientation), handleUp45);

        xr::HandPoseState rGrip = lGrip;
        rGrip.pose.position = { +0.16f, 1.30f, -0.35f };

        xr::HandPoseState emptyAim{};
        // Zero ergonomic offset -> both hands produce identical dead-level horizontal (0, 0, -1),
        // so ComputeMountedSpadeGripAimDirection aims dead-level (0, 0, -1) instead of +22.5 deg upward!
        VRConfig defCfg{};
        const XrPosef lBase = VRInputMapper::BuildBaseLeftWeaponPose(lGrip, emptyAim, defCfg);
        const XrPosef rBase = VRInputMapper::BuildBaseRightWeaponPose(rGrip, emptyAim, defCfg);
        const XMVECTOR lFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), XMMatrixRotationQuaternion(XrQuaternionToXM(lBase.orientation)));
        const XMVECTOR rFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), XMMatrixRotationQuaternion(XrQuaternionToXM(rBase.orientation)));
        assert(FloatNear(XMVectorGetX(lFwd),  0.0f, 1e-4f));
        assert(FloatNear(XMVectorGetY(lFwd),  0.0f, 1e-4f));
        assert(FloatNear(XMVectorGetZ(lFwd), -1.0f, 1e-4f));
        assert(FloatNear(XMVectorGetY(lFwd), XMVectorGetY(rFwd), 1e-5f));

        XMFLOAT4X4 lMat{}, rMat{};
        XMStoreFloat4x4(&lMat, PoseToMatrix(lBase));
        XMStoreFloat4x4(&rMat, PoseToMatrix(rBase));
        bool latched = false;
        float latchedYaw = 0.0f;
        const XMFLOAT3 spadeDir = FrostbiteWeaponBridge::ComputeMountedSpadeGripAimDirection(
            rMat, lMat, latched, latchedYaw, 0.50f);
        assert(FloatNear(spadeDir.x,  0.0f, 1e-4f));
        assert(FloatNear(spadeDir.y,  0.0f, 1e-4f));
        assert(FloatNear(spadeDir.z, -1.0f, 1e-4f));

        // With ergonomic offsets -> identical pitch (+5 deg), mirrored lateral position (-0.03 vs +0.03) and mirrored yaw!
        const XrPosef lAdj = VRInputMapper::BuildBaseLeftWeaponPose(lGrip, emptyAim, cfg);
        const XrPosef rAdj = VRInputMapper::BuildBaseRightWeaponPose(rGrip, emptyAim, cfg);
        const XMVECTOR lAdjFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), XMMatrixRotationQuaternion(XrQuaternionToXM(lAdj.orientation)));
        const XMVECTOR rAdjFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), XMMatrixRotationQuaternion(XrQuaternionToXM(rAdj.orientation)));
        assert(FloatNear(XMVectorGetY(lAdjFwd), XMVectorGetY(rAdjFwd), 1e-4f));
        assert(FloatNear(XMVectorGetX(lAdjFwd), -XMVectorGetX(rAdjFwd), 1e-4f));
        assert(FloatNear(lAdj.position.x - lGrip.pose.position.x, -(rAdj.position.x - rGrip.pose.position.x), 1e-4f));
    }

    // 2. ClassifyMountedSeatWeaponIsCannon: Mark V Sponson HE Shell / AT Shell / Case Shell vs pure LMG/HMG
    {
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("HE Shell",   550.0f,  1) == true);  // Mark V Sponson primary
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("AT Shell",   550.0f,  1) == true);
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("Case Shell", 550.0f,  1) == true);
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("FieldGun",   15.0f,   1) == true);
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("Heavy Cannon", 120.0f, 4) == true);
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("LMG",        599.0f, -1) == false); // Pure tank hull MG
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("HMG",        480.0f, -1) == false); // Vickers HMG
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("",           600.0f, 250) == false);
        assert(FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon("",           550.0f,  1) == true);  // breech loader fallback
    }

    // 3. ComputeDirectBarrelLocalErrorYawPitch (pure tank hull MG without ClientAimEntity): exact ClientAimEntity sign match + servo drive
    {
        // Barrel facing +Z: row0=+Left (+X), row1=+Up (+Y), row2=+Fwd (+Z)
        XMFLOAT4X4 barrel{};
        barrel._11 = 1.0f; barrel._22 = 1.0f; barrel._33 = 1.0f; barrel._44 = 1.0f;

        float errY = 0.0f, errP = 0.0f;
        // Desired RIGHT (-X) & UP (+Y) -> errSimYaw > 0 (CW right), errSimPitch > 0 (up)
        assert(FrostbiteWeaponBridge::ComputeDirectBarrelLocalErrorYawPitch(
            barrel, XMFLOAT3(-0.35f, +0.25f, 0.9028f), errY, errP));
        assert(errY > +0.30f && errY < +0.42f);
        assert(errP > +0.22f && errP < +0.28f);

        // Feeding cur=(0,0), target=(errY, errP) into IMouse servo drives +dx (right) & -dy (up) to close error in 1 tick!
        float fx = 0.0f, fy = 0.0f;
        int32_t dx = 0, dy = 0;
        FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
            0.0f, 0.0f, errY, errP, 0.07f, fx, fy, dx, dy, false, 1.0f);
        assert(dx > 100 && dy < -70);
        assert(std::fabs(static_cast<float>(dx) * (0.07f / 25.0f) - errY) <= 0.003f);
        assert(std::fabs(-static_cast<float>(dy) * (0.07f / 25.0f) - errP) <= 0.003f);

        // Desired LEFT (+X) & DOWN (-Y) -> errSimYaw < 0 (CCW left), errSimPitch < 0 (down)
        assert(FrostbiteWeaponBridge::ComputeDirectBarrelLocalErrorYawPitch(
            barrel, XMFLOAT3(+0.35f, -0.25f, 0.9028f), errY, errP));
        assert(errY < -0.30f && errY > -0.42f);
        assert(errP < -0.22f && errP > -0.28f);

        // Exact match with ComputeClientAimEntityLocalYawPitch on rotated barrel transform
        const float a = 0.72f;
        XMFLOAT4X4 rotBarrel{};
        rotBarrel._11 =  std::cos(a); rotBarrel._13 = -std::sin(a);
        rotBarrel._22 =  1.0f;
        rotBarrel._31 =  std::sin(a); rotBarrel._33 =  std::cos(a);
        rotBarrel._44 =  1.0f;
        const XMFLOAT3 targetDir(0.25f, 0.18f, 0.9513f);
        float directY = 0.0f, directP = 0.0f, aeY = 0.0f, aeP = 0.0f;
        assert(FrostbiteWeaponBridge::ComputeDirectBarrelLocalErrorYawPitch(rotBarrel, targetDir, directY, directP));
        assert(FrostbiteWeaponBridge::ComputeClientAimEntityLocalYawPitch(rotBarrel, targetDir, -3.14f, 3.14f, -1.5f, 1.5f, aeY, aeP));
        assert(FloatNear(directY, aeY, 1e-5f));
        assert(FloatNear(directP, aeP, 1e-5f));
    }

    // 4. Analytical IMouse::vt[8] ComputeDampedTurretStickMouseDelta (Wave 4.4: dt=0.020f -> effDtScale=0.06667, vehSens=0.20, sens=0.07 -> 47.62 -> dx=47, dy=-47)
    {
        float fx = 0.0f, fy = 0.0f;
        int32_t dx = 0, dy = 0;
        FrostbiteWeaponBridge::ComputeDampedTurretStickMouseDelta(+1.0f, +1.0f, 0.020f, 0.07f, fx, fy, dx, dy);
        assert(dx == 47);
        assert(dy == -47);
    }

    std::cout << "[PASS] TestWave4_3LeftPitchParityTankSponsonClassificationAndDirectBarrelServo" << std::endl;
}

static void TestWave4_4VirtualXInputMountedPitchTurretCurveAndCannonHudState() {
    // 1. VRConfig Wave 4.4 fields: defaults, clamping, SetKeyValue, Serialize/Parse round-trip
    {
        VRConfig cfg{};
        assert(FloatNear(cfg.mountedWeaponPitchOffsetDeg, -25.0f, 1e-4f));
        assert(FloatNear(cfg.turretStickSensitivity, 1.0f, 1e-4f));

        assert(cfg.SetKeyValue("mountedWeaponPitchOffsetDeg", "-30.5"));
        assert(cfg.SetKeyValue("turretStickSensitivity", "1.75"));
        assert(FloatNear(cfg.mountedWeaponPitchOffsetDeg, -30.5f, 1e-4f));
        assert(FloatNear(cfg.turretStickSensitivity, 1.75f, 1e-4f));

        assert(cfg.SetKeyValue("mountedWeaponPitchOffsetDeg", "-999.0")); // clamps to -60
        assert(cfg.SetKeyValue("turretStickSensitivity", "99.0"));        // clamps to 4.0
        assert(FloatNear(cfg.mountedWeaponPitchOffsetDeg, -60.0f, 1e-4f));
        assert(FloatNear(cfg.turretStickSensitivity, 4.0f, 1e-4f));

        assert(cfg.SetKeyValue("mountedWeaponPitchOffsetDeg", "-22.0"));
        assert(cfg.SetKeyValue("turretStickSensitivity", "1.25"));
        const std::string ini = cfg.SerializeToString();
        VRConfig rt{};
        assert(rt.ParseFromString(ini));
        assert(FloatNear(rt.mountedWeaponPitchOffsetDeg, -22.0f, 1e-2f));
        assert(FloatNear(rt.turretStickSensitivity, 1.25f, 1e-2f));
    }

    // 2. Stationary MG extraLocalPitchDeg = -25 deg (total -70 deg): upright +70 deg grip aims dead-level (0, 0, -1) on BOTH hands!
    {
        VRConfig cfg{};
        const XMVECTOR upright70 = XMQuaternionRotationAxis(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), +70.0f * DirectX::XM_PI / 180.0f);
        xr::HandPoseState rGrip{};
        rGrip.isActive = true;
        rGrip.isPoseValid = true;
        rGrip.pose.position = { +0.16f, 1.30f, -0.35f };
        XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(&rGrip.pose.orientation), upright70);

        xr::HandPoseState lGrip = rGrip;
        lGrip.pose.position.x = -0.16f;
        xr::HandPoseState noAim{};

        const XrPosef rMounted = VRInputMapper::BuildBaseRightWeaponPose(rGrip, noAim, cfg, cfg.mountedWeaponPitchOffsetDeg);
        const XrPosef lMounted = VRInputMapper::BuildBaseLeftWeaponPose(lGrip, noAim, cfg, cfg.mountedWeaponPitchOffsetDeg);
        const XMVECTOR rFwd = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), XMMatrixRotationQuaternion(XrQuaternionToXM(rMounted.orientation)));
        const XMVECTOR lFwd = XMVector3TransformNormal(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), XMMatrixRotationQuaternion(XrQuaternionToXM(lMounted.orientation)));
        assert(FloatNear(XMVectorGetX(rFwd),  0.0f, 1e-4f));
        assert(FloatNear(XMVectorGetY(rFwd),  0.0f, 1e-4f));
        assert(FloatNear(XMVectorGetZ(rFwd), -1.0f, 1e-4f));
        assert(FloatNear(XMVectorGetY(lFwd),  0.0f, 1e-4f));
        assert(FloatNear(XMVectorGetZ(lFwd), -1.0f, 1e-4f));

        // Verify VRInputMapper::Update automatically applies mountedWeaponPitchOffsetDeg (-70 total) for !isMountedWeaponDamped,
        // while infantry (inMountedWeapon=false) and damped cannon (isMountedWeaponDamped=true) stay at -45 deg!
        VRInputMapper mapper;
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.0111f;
        in.hmdPoseValid = true;
        in.inMountedWeapon = true;
        in.isMountedWeaponDamped = false;
        in.rightHandPose = rGrip;
        auto outMounted = mapper.Update(in, cfg);
        const XMVECTOR mFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f),
            XMMatrixRotationQuaternion(XrQuaternionToXM(outMounted.effectiveRightWeaponPose.orientation)));
        assert(FloatNear(XMVectorGetY(mFwd), 0.0f, 1e-4f));
        assert(FloatNear(XMVectorGetZ(mFwd), -1.0f, 1e-4f));

        // Infantry (inMountedWeapon=false) with +70 deg grip stays at -45 deg (+25 deg above horizon)
        in.inMountedWeapon = false;
        in.isOneHandedWeapon = true;
        auto outInf = mapper.Update(in, cfg);
        const XMVECTOR infFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f),
            XMMatrixRotationQuaternion(XrQuaternionToXM(outInf.effectiveRightWeaponPose.orientation)));
        assert(FloatNear(XMVectorGetY(infFwd), std::sin(25.0f * DirectX::XM_PI / 180.0f), 1e-3f));

        // Damped cannon (inMountedWeapon=true, isMountedWeaponDamped=true) also stays at -45 deg
        in.inMountedWeapon = true;
        in.isMountedWeaponDamped = true;
        auto outDamped = mapper.Update(in, cfg);
        const XMVECTOR dampFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f),
            XMMatrixRotationQuaternion(XrQuaternionToXM(outDamped.effectiveRightWeaponPose.orientation)));
        assert(FloatNear(XMVectorGetY(dampFwd), std::sin(25.0f * DirectX::XM_PI / 180.0f), 1e-3f));
    }

    // 3. ShapeDampedTurretStick & ApplyBf1GamepadAntiDeadzone
    {
        const XrVector2f sZero = VRInputMapper::ShapeDampedTurretStick({ 0.0f, 0.0f }, 1.0f);
        assert(FloatNear(sZero.x, 0.0f, 1e-6f) && FloatNear(sZero.y, 0.0f, 1e-6f));

        // Fine center precision: small deflection produces gentle output; ~82% deflection reaches 1.0 full traverse
        const XrVector2f sSmall = VRInputMapper::ShapeDampedTurretStick({ 0.20f, 0.0f }, 1.0f);
        assert(sSmall.x > 0.05f && sSmall.x < 0.20f);
        const XrVector2f sHigh = VRInputMapper::ShapeDampedTurretStick({ 0.82f, 0.0f }, 1.0f);
        assert(FloatNear(sHigh.x, 1.0f, 1e-4f));

        // Direction preservation on diagonal push
        const XrVector2f sDiag = VRInputMapper::ShapeDampedTurretStick({ 0.30f, 0.40f }, 1.0f);
        assert(FloatNear(sDiag.x / sDiag.y, 0.75f, 1e-4f));

        // BF1 gamepad anti-deadzone (axialFloor = 0.225f)
        const XrVector2f adZero = VRInputMapper::ApplyBf1GamepadAntiDeadzone({ 0.004f, -0.004f }, 0.225f);
        assert(FloatNear(adZero.x, 0.0f, 1e-6f) && FloatNear(adZero.y, 0.0f, 1e-6f));

        const XrVector2f adSmall = VRInputMapper::ApplyBf1GamepadAntiDeadzone({ 0.10f, -0.10f }, 0.225f);
        assert(FloatNear(adSmall.x, +(0.225f + 0.775f * 0.10f), 1e-4f));
        assert(FloatNear(adSmall.y, -(0.225f + 0.775f * 0.10f), 1e-4f));

        const XrVector2f adFull = VRInputMapper::ApplyBf1GamepadAntiDeadzone({ 1.0f, -1.0f }, 0.225f);
        assert(FloatNear(adFull.x, +1.0f, 1e-5f) && FloatNear(adFull.y, -1.0f, 1e-5f));
    }

    // 4. VirtualXInputHook converters + live local xinput1_4.dll hook round-trip
    {
        assert(VirtualXInputHook::FloatToThumbShort( 0.0f) == 0);
        assert(VirtualXInputHook::FloatToThumbShort( 1.0f) == 32767);
        assert(VirtualXInputHook::FloatToThumbShort(-1.0f) == -32767);
        assert(VirtualXInputHook::FloatToTriggerByte(0.0f) == 0);
        assert(VirtualXInputHook::FloatToTriggerByte(1.0f) == 255);

        auto& xhook = VirtualXInputHook::Instance();
        if (xhook.Initialize()) {
            assert(xhook.IsInstalled());
            VirtualGamepadFrameState st{};
            st.enabled = true;
            st.heldButtons = kXInputBtnLeftThumb;
            st.rightTrigger = 1.0f;
            st.thumbRX = 0.50f;
            st.thumbRY = -0.50f;
            xhook.UpdateFrameState(st, 0.0111f);
            xhook.QueueButtonPulse(kXInputBtnY, 4, 0.020f);

            HMODULE hXInput = GetModuleHandleW(L"xinput1_4.dll");
            if (!hXInput) hXInput = GetModuleHandleW(L"xinput1_3.dll");
            if (!hXInput) hXInput = GetModuleHandleW(L"xinput9_1_0.dll");
            assert(hXInput != nullptr);

            using PFN_GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
            using PFN_GetCaps  = DWORD(WINAPI*)(DWORD, DWORD, XINPUT_CAPABILITIES*);
            using PFN_SetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
            auto pGetState = reinterpret_cast<PFN_GetState>(GetProcAddress(hXInput, "XInputGetState"));
            auto pGetCaps  = reinterpret_cast<PFN_GetCaps>(GetProcAddress(hXInput, "XInputGetCapabilities"));
            auto pSetState = reinterpret_cast<PFN_SetState>(GetProcAddress(hXInput, "XInputSetState"));
            assert(pGetState && pGetCaps && pSetState);

            XINPUT_CAPABILITIES caps{};
            assert(pGetCaps(0, 0, &caps) == ERROR_SUCCESS);
            assert(caps.Type == XINPUT_DEVTYPE_GAMEPAD && caps.SubType == XINPUT_DEVSUBTYPE_GAMEPAD);

            // Poll 4 times while timer has not elapsed -> kXInputBtnY MUST stay asserted all 4 polls!
            for (int p = 0; p < 4; ++p) {
                XINPUT_STATE xs{};
                assert(pGetState(0, &xs) == ERROR_SUCCESS);
                assert((xs.Gamepad.wButtons & kXInputBtnLeftThumb) != 0);
                assert((xs.Gamepad.wButtons & kXInputBtnY) != 0);
                assert(xs.Gamepad.bRightTrigger == 255);
                assert(xs.Gamepad.sThumbRX > 15000 && xs.Gamepad.sThumbRY < -15000);
            }
            assert(xhook.IsActivelyPolledByEngine());

            // Advance time past 0.020s after 4 polls observed -> pulse expires cleanly!
            xhook.UpdateFrameState(st, 0.030f);
            XINPUT_STATE xsAfter{};
            assert(pGetState(0, &xsAfter) == ERROR_SUCCESS);
            assert((xsAfter.Gamepad.wButtons & kXInputBtnY) == 0);
            assert((xsAfter.Gamepad.wButtons & kXInputBtnLeftThumb) != 0);

            // Rumble capture via XInputSetState(0, ...)
            XINPUT_VIBRATION vib{ 32768, 65535 };
            assert(pSetState(0, &vib) == ERROR_SUCCESS);
            float rL = 0.0f, rR = 0.0f;
            xhook.GetLatestRumble(rL, rR);
            assert(FloatNear(rL, 32768.0f / 65535.0f, 1e-3f));
            assert(FloatNear(rR, 1.0f, 1e-3f));

            xhook.Shutdown();
        }
    }

    // 5. ResolveMountedWeaponUsesOverheat & FormatMountedFireTypeLabel
    {
        // Mark V HE Shell (rawUses=true, isCannon=true, mag=1) -> MUST be false (show Shell/Reload, NOT overheat!)
        assert(FrostbiteWeaponBridge::ResolveMountedWeaponUsesOverheat(true,  true,  1)  == false);
        assert(FrostbiteWeaponBridge::ResolveMountedWeaponUsesOverheat(true,  false, 30) == false);
        assert(FrostbiteWeaponBridge::ResolveMountedWeaponUsesOverheat(true,  false, 0)  == true);
        assert(FrostbiteWeaponBridge::ResolveMountedWeaponUsesOverheat(false, false, 0)  == false);

        char badge[12]{};
        FrostbiteWeaponBridge::FormatMountedFireTypeLabel("HE Shell",   true,  false, badge);
        assert(std::string(badge) == "HE");
        FrostbiteWeaponBridge::FormatMountedFireTypeLabel("Case Shell", true,  false, badge);
        assert(std::string(badge) == "CASE");
        FrostbiteWeaponBridge::FormatMountedFireTypeLabel("AT Shell",   true,  false, badge);
        assert(std::string(badge) == "AT");
        FrostbiteWeaponBridge::FormatMountedFireTypeLabel("Vickers",    false, true,  badge);
        assert(std::string(badge) == "HMG");
        FrostbiteWeaponBridge::FormatMountedFireTypeLabel("LMG",        false, false, badge);
        assert(std::string(badge) == "MG");
    }

    // 6. Analytical IMouse::vt[8] ComputeDampedTurretStickMouseDelta with live Mark V imouseDtScale44 = 0.0759f -> dx==54, dy==-54
    {
        float fx = 0.0f, fy = 0.0f;
        int32_t dx = 0, dy = 0;
        // countsPerTickFull = 0.0759 / (0.20 * 0.07 * 0.1) = 54.214 -> dx == 54, dy == -54 (18x Wave 4.3's 3 counts/tick!)
        FrostbiteWeaponBridge::ComputeDampedTurretStickMouseDelta(
            +1.0f, +1.0f, 0.0111f, 0.07f, fx, fy, dx, dy, /*imouseDtScale44=*/0.0759f, /*vehicleMouseSensitivity=*/0.20f);
        assert(dx == 54);
        assert(dy == -54);
    }

    std::cout << "[PASS] TestWave4_4VirtualXInputMountedPitchTurretCurveAndCannonHudState" << std::endl;
}

static void TestWave5ChestGrenadePullIronSightAlignTripodLeverAndRecoilSpring() {
    using namespace bf1vr;
    using namespace DirectX;

    // 1. VRConfig Wave 5 keys: defaults, clamping, INI round-trip, and SetKeyValue
    {
        VRConfig cfg{};
        assert(FloatNear(cfg.chestGrenadePullDistanceMeters, 0.22f, 1e-4f));
        assert(FloatNear(cfg.tripodTwoHandSmoothHz, 8.5f, 1e-4f));

        std::string err;
        assert(cfg.SetKeyValue("chestGrenadePullDistanceMeters", "0.90", &err));
        assert(FloatNear(cfg.chestGrenadePullDistanceMeters, 0.45f, 1e-4f)); // clamped upper
        assert(cfg.SetKeyValue("chestGrenadePullDistanceMeters", "0.02", &err));
        assert(FloatNear(cfg.chestGrenadePullDistanceMeters, 0.10f, 1e-4f)); // clamped lower
        assert(cfg.SetKeyValue("chestGrenadePullDistanceMeters", "0.26", &err));

        assert(cfg.SetKeyValue("tripodTwoHandSmoothHz", "99.0", &err));
        assert(FloatNear(cfg.tripodTwoHandSmoothHz, 30.0f, 1e-4f)); // clamped upper
        assert(cfg.SetKeyValue("tripodTwoHandSmoothHz", "0.5", &err));
        assert(FloatNear(cfg.tripodTwoHandSmoothHz, 2.0f, 1e-4f));  // clamped lower
        assert(cfg.SetKeyValue("tripodTwoHandSmoothHz", "10.5", &err));

        const std::string ini = cfg.SerializeToString();
        assert(ini.find("chestGrenadePullDistanceMeters") != std::string::npos);
        assert(ini.find("tripodTwoHandSmoothHz") != std::string::npos);

        VRConfig parsed{};
        assert(parsed.ParseFromString(ini));
        assert(FloatNear(parsed.chestGrenadePullDistanceMeters, 0.26f, 1e-3f));
        assert(FloatNear(parsed.tripodTwoHandSmoothHz, 10.5f, 1e-3f));
    }

    // 2. Chest pull-away grenade (Right Hand + Free Left Hand + body-local walking invariance + early cancel + foregrip priority)
    {
        VRConfig cfg{};
        VRInputMapper mapper;
        XrPosef hmd{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };

        auto makeBaseInput = [&]() {
            VRInputFrameInput in{};
            in.deltaTimeSeconds = 0.0111f;
            in.hmdPose = hmd;
            in.hmdPoseValid = true;
            in.allowTwoHandedForegrip = true;
            in.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, +0.35f, -0.35f, +0.55f) } };
            in.rightAimPose  = in.rightHandPose;
            in.leftHandPose  = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, -0.35f, -0.35f, +0.55f) } };
            return in;
        };

        // 2a. Right Hand: press at Chest -> armed (no premature throw); walk +5.0m with HMD+Hand -> still armed, no throw; release < 0.22m -> cancel (0 throws)
        {
            auto in = makeBaseInput();
            in.rightHandPose.pose.position = BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f);
            in.rightInput.grip = 0.90f;
            auto outArm = mapper.Update(in, cfg);
            assert(outArm.chestGrenadeArmed == true);
            assert(!outArm.HasAction(GameplayAction::EquipOrThrowGrenade));

            // Simulate player walking 5.0m forward: both HMD and Right Hand translate by +5.0m together
            in.hmdPose.position.z -= 5.0f;
            in.rightHandPose.pose.position.z -= 5.0f;
            in.leftHandPose.pose.position.z -= 5.0f;
            auto outWalk = mapper.Update(in, cfg);
            assert(outWalk.chestGrenadeArmed == true);
            assert(!outWalk.HasAction(GameplayAction::EquipOrThrowGrenade));

            // Early release inside chest (< 0.22m) cancels silently
            in.rightInput.grip = 0.0f;
            auto outCancel = mapper.Update(in, cfg);
            assert(outCancel.chestGrenadeArmed == false);
            assert(!outCancel.HasAction(GameplayAction::EquipOrThrowGrenade));
        }

        // 2b. Free Left Hand: arm at Chest, pull >= 0.22m away -> throws EquipOrThrowGrenade exactly once
        {
            auto in = makeBaseInput();
            in.leftHandPose.pose.position = BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f);
            in.leftInput.grip = 0.90f;
            auto outArm = mapper.Update(in, cfg);
            assert(outArm.chestGrenadeArmed == true);
            assert(!outArm.HasAction(GameplayAction::EquipOrThrowGrenade));

            // Pull left hand 0.15m (< 0.22m) -> still armed, not yet thrown
            in.leftHandPose.pose.position = BodyLocalToWorld(hmd, -0.15f, -0.28f, +0.18f);
            auto outMid = mapper.Update(in, cfg);
            assert(outMid.chestGrenadeArmed == true);
            assert(!outMid.HasAction(GameplayAction::EquipOrThrowGrenade));

            // Pull left hand 0.26m (>= 0.22m) -> triggers EquipOrThrowGrenade once and disarms
            in.leftHandPose.pose.position = BodyLocalToWorld(hmd, -0.26f, -0.28f, +0.18f);
            auto outThrow = mapper.Update(in, cfg);
            assert(outThrow.HasAction(GameplayAction::EquipOrThrowGrenade));
            assert(outThrow.chestGrenadeArmed == false);

            // Holding grip next frame does NOT re-trigger
            auto outHoldAfter = mapper.Update(in, cfg);
            assert(!outHoldAfter.HasAction(GameplayAction::EquipOrThrowGrenade));
            assert(outHoldAfter.chestGrenadeArmed == false);

            in.leftInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }

        // 2c. Foregrip priority: grabbing rifle foregrip positioned across Chest MUST latch foregrip and NOT arm Left-Hand grenade!
        {
            auto in = makeBaseInput();
            // Position right weapon so its foregrip anchor sits inside the Chest zone
            in.rightHandPose.pose.position = BodyLocalToWorld(hmd, +0.28f, -0.28f, +0.18f);
            in.rightAimPose = in.rightHandPose;
            const XrVector3f chestPos = BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f);
            in.hasForegripAnchor = true;
            in.foregripAnchorPos = chestPos;
            in.leftHandPose.pose.position = chestPos;
            in.leftInput.grip = 0.90f;

            auto outFg = mapper.Update(in, cfg);
            assert(outFg.foregrip.isTwoHandedGripping == true);
            assert(outFg.chestGrenadeArmed == false);
            assert(!outFg.HasAction(GameplayAction::EquipOrThrowGrenade));

            in.leftInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }
    }

    // 3. Unified Long-Press B (>= 0.55s) ExitVehicle on both stationary MG and damped cannon;
    //    holding Right Grip for 2.0s on stationary MG keeps mountedRightGripHeld==true and NEVER emits ExitVehicle
    {
        VRConfig cfg{};
        // 3a. Stationary MG (isMountedWeaponDamped = false)
        {
            VRInputMapper mapper;
            VRInputFrameInput in{};
            in.deltaTimeSeconds = 0.20f;
            in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.55f, 0.0f } };
            in.hmdPoseValid = true;
            in.inMountedWeapon = true;
            in.inVehicleOrTurret = true;
            in.isMountedWeaponDamped = false;
            in.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { +0.18f, 1.32f, -0.35f } } };
            in.rightAimPose  = in.rightHandPose;
            in.rightInput.grip = 0.90f;

            for (int i = 0; i < 10; ++i) { // 2.0s continuous Right Grip hold
                auto out = mapper.Update(in, cfg);
                assert(out.mountedRightGripHeld == true);
                assert(!out.HasAction(GameplayAction::ExitVehicle));
            }

            // Now hold B >= 0.55s -> emits ExitVehicle
            in.rightInput.secondaryButton = true;
            assert(!mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle)); // 0.20s
            assert(!mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle)); // 0.40s
            assert(mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle));  // 0.60s >= 0.55s
        }

        // 3b. Damped cannon / tank turret (isMountedWeaponDamped = true)
        {
            VRInputMapper mapper;
            VRInputFrameInput in{};
            in.deltaTimeSeconds = 0.20f;
            in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.55f, 0.0f } };
            in.hmdPoseValid = true;
            in.inMountedWeapon = true;
            in.inVehicleOrTurret = true;
            in.isMountedWeaponDamped = true;
            in.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { +0.18f, 1.32f, -0.35f } } };
            in.rightAimPose  = in.rightHandPose;

            in.rightInput.secondaryButton = true;
            assert(!mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle)); // 0.20s
            assert(!mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle)); // 0.40s
            assert(mapper.Update(in, cfg).HasAction(GameplayAction::ExitVehicle));  // 0.60s >= 0.55s
        }
    }

    // 4. VRInputMapper::ComputeIronSightEyeAlignment
    {
        // HMD at (0, 1.65, 0) looking along -Z (identity quaternion)
        const XrPosef hmd{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
        const XrVector3f fwd{ 0.0f, 0.0f, -1.0f };
        const XrVector3f up{ 0.0f, 1.0f, 0.0f };

        // Hip-fire (0.35m below eye) -> 0.0f
        const float alignHip = VRInputMapper::ComputeIronSightEyeAlignment(
            hmd, XrVector3f{ +0.15f, 1.65f - 0.35f, -0.30f }, fwd, up);
        assert(FloatNear(alignHip, 0.0f, 1e-4f));

        // Monotonic increase as sight line (+7.5cm above weapon grip) approaches Right Eye (+3.2cm X)
        const float alignMid = VRInputMapper::ComputeIronSightEyeAlignment(
            hmd, XrVector3f{ +0.032f, 1.65f - 0.075f - 0.11f, -0.28f }, fwd, up);
        const float alignRightEye = VRInputMapper::ComputeIronSightEyeAlignment(
            hmd, XrVector3f{ +0.032f, 1.65f - 0.075f, -0.28f }, fwd, up);
        const float alignLeftEye = VRInputMapper::ComputeIronSightEyeAlignment(
            hmd, XrVector3f{ -0.032f, 1.65f - 0.075f, -0.28f }, fwd, up);
        assert(alignMid > 0.05f && alignMid < alignRightEye);
        assert(alignRightEye > 0.95f);
        assert(alignLeftEye > 0.95f);

        // Twisted 90 deg sideways -> 0.0f even when close to eye
        const float alignSideways = VRInputMapper::ComputeIronSightEyeAlignment(
            hmd, XrVector3f{ +0.032f, 1.65f - 0.075f, -0.28f }, XrVector3f{ 1.0f, 0.0f, 0.0f }, up);
        assert(FloatNear(alignSideways, 0.0f, 1e-4f));
    }

    // 5. FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection
    {
        const XMFLOAT3 pivotWorld{ 0.0f, 1.40f, 0.0f };
        XMFLOAT3 parkedAim{ 0.0f, 0.0f, 1.0f }; // pointing along +Z
        bool hasParked = true;
        XMFLOAT3 virtualPivot{ 0.0f, 0.0f, 0.0f };
        uint8_t prevGripMask = 0;

        // 5a. Initial 1H clutch press with hand offset below & behind pivot -> 0.00 deg zero-jump!
        XMFLOAT3 rightHand{ +0.18f, 1.15f, -0.45f };
        XMFLOAT3 leftHand{ -0.18f, 1.15f, -0.45f };
        const XMFLOAT3 dirClutch = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
            pivotWorld, rightHand, leftHand, /*rightGrip=*/true, /*leftGrip=*/false,
            0.0111f, 8.5f, parkedAim, hasParked, virtualPivot, prevGripMask);
        assert(FloatNear(dirClutch.x, 0.0f, 1e-4f));
        assert(FloatNear(dirClutch.y, 0.0f, 1e-4f));
        assert(FloatNear(dirClutch.z, 1.0f, 1e-4f));
        assert(prevGripMask == 1u);

        // 5b. Real rear-breech tripod lever polarity:
        //   - Lift hand UP (+Y) -> barrel pitches DOWN (dir.y < 0)
        XMFLOAT3 rightHandUp = rightHand;
        rightHandUp.y += 0.15f;
        XMFLOAT3 dirUp = dirClutch;
        for (int i = 0; i < 20; ++i) {
            dirUp = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
                pivotWorld, rightHandUp, leftHand, true, false,
                0.0111f, 8.5f, parkedAim, hasParked, virtualPivot, prevGripMask);
        }
        assert(dirUp.y < -0.15f);

        //   - Push hand DOWN (-Y below clutch) -> barrel pitches UP (dir.y > 0)
        XMFLOAT3 rightHandDown = rightHand;
        rightHandDown.y -= 0.15f;
        XMFLOAT3 dirDown = dirUp;
        for (int i = 0; i < 40; ++i) {
            dirDown = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
                pivotWorld, rightHandDown, leftHand, true, false,
                0.0111f, 8.5f, parkedAim, hasParked, virtualPivot, prevGripMask);
        }
        assert(dirDown.y > +0.15f);

        //   - Move hand LEFT (-X) -> barrel swings RIGHT (+X > 0)
        XMFLOAT3 rightHandLeft = rightHand;
        rightHandLeft.x -= 0.18f;
        XMFLOAT3 dirLeft = dirDown;
        for (int i = 0; i < 40; ++i) {
            dirLeft = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
                pivotWorld, rightHandLeft, leftHand, true, false,
                0.0111f, 8.5f, parkedAim, hasParked, virtualPivot, prevGripMask);
        }
        assert(dirLeft.x > +0.15f);

        // 5c. Release both grips -> parks barrel rock-steady even if hands move wildly
        const XMFLOAT3 savedParked = dirLeft;
        const XMFLOAT3 dirParked = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
            pivotWorld, XMFLOAT3{ +1.5f, +3.0f, -2.0f }, XMFLOAT3{ -1.5f, +0.2f, +1.0f },
            /*rightGrip=*/false, /*leftGrip=*/false,
            0.0111f, 8.5f, parkedAim, hasParked, virtualPivot, prevGripMask);
        assert(FloatNear(dirParked.x, savedParked.x, 1e-5f));
        assert(FloatNear(dirParked.y, savedParked.y, 1e-5f));
        assert(FloatNear(dirParked.z, savedParked.z, 1e-5f));
        assert(prevGripMask == 0u);

        // 5d. Seamless 1H -> 2H transition (0.00 deg jump) and 2H 8.5Hz smoothing slower than 1H 28Hz
        XMFLOAT3 aim1H{ 0.0f, 0.0f, 1.0f }, aim2H{ 0.0f, 0.0f, 1.0f };
        bool has1H = true, has2H = true;
        XMFLOAT3 vp1H{}, vp2H{};
        uint8_t mask1H = 0, mask2H = 0;
        const XMFLOAT3 r0{ +0.18f, 1.20f, -0.45f };
        const XMFLOAT3 l0{ -0.18f, 1.20f, -0.45f };
        // Clutch 1H first, then add 2nd hand -> 0.00 deg jump on 1H -> 2H transition!
        FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
            pivotWorld, r0, l0, true, false, 0.0111f, 8.5f, aim1H, has1H, vp1H, mask1H);
        const XMFLOAT3 d1To2 = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
            pivotWorld, r0, l0, true, true, 0.0111f, 8.5f, aim1H, has1H, vp1H, mask1H);
        assert(FloatNear(d1To2.x, 0.0f, 1e-4f));
        assert(FloatNear(d1To2.y, 0.0f, 1e-4f));
        assert(FloatNear(d1To2.z, 1.0f, 1e-4f));

        // Compare single-tick response step: 2H (8.5Hz) moves less per tick than 1H (28Hz) for identical hand deflection
        XMFLOAT3 aimA{ 0.0f, 0.0f, 1.0f }, aimB{ 0.0f, 0.0f, 1.0f };
        bool hasA = true, hasB = true;
        XMFLOAT3 vpA{}, vpB{};
        uint8_t maskA = 0, maskB = 0;
        FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
            pivotWorld, r0, l0, true, false, 0.0111f, 8.5f, aimA, hasA, vpA, maskA);
        FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
            pivotWorld, r0, l0, true, true,  0.0111f, 8.5f, aimB, hasB, vpB, maskB);
        const XMFLOAT3 rMoved{ r0.x, r0.y + 0.15f, r0.z };
        const XMFLOAT3 lMoved{ l0.x, l0.y + 0.15f, l0.z };
        const XMFLOAT3 step1H = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
            pivotWorld, rMoved, lMoved, true, false, 0.0111f, 8.5f, aimA, hasA, vpA, maskA);
        const XMFLOAT3 step2H = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
            pivotWorld, rMoved, lMoved, true, true,  0.0111f, 8.5f, aimB, hasB, vpB, maskB);
        assert(std::fabs(step2H.y) > 0.01f);
        assert(std::fabs(step2H.y) < std::fabs(step1H.y));
    }

    // 6. FrostbiteWeaponBridge::StepCriticallyDampedRecoilAxis
    {
        float pos = 0.0f;
        float vel = 0.85f; // positive shot impulse
        float peakPos = 0.0f;
        bool passedPeak = false;
        float prevPos = 0.0f;
        for (int i = 0; i < 180; ++i) { // ~2.0s at 90Hz
            FrostbiteWeaponBridge::StepCriticallyDampedRecoilAxis(pos, vel, 18.0f, 1.0f / 90.0f);
            assert(std::isfinite(pos) && std::isfinite(vel));
            assert(pos >= -1e-6f); // critically damped: zero negative overshoot!
            if (pos > peakPos) {
                peakPos = pos;
            } else {
                passedPeak = true;
            }
            if (passedPeak) {
                assert(pos <= prevPos + 1e-6f); // monotonic decay back to 0
            }
            prevPos = pos;
        }
        assert(peakPos > 0.01f);
        assert(std::fabs(pos) < 1e-4f);
        assert(std::fabs(vel) < 1e-3f);
    }

    std::cout << "[PASS] TestWave5ChestGrenadePullIronSightAlignTripodLeverAndRecoilSpring" << std::endl;
}

static void TestWave5_1ShotgunPelletConePickupHoldSwitchDebounceAndCinemaConfig() {
    using namespace bf1vr;

    // 1. VRConfig Wave 5.1 keys: defaults, clamping, INI round-trip, and SetKeyValue
    {
        VRConfig cfg{};
        assert(FloatNear(cfg.cinemaFollowYawThresholdDeg, 28.0f, 1e-4f));
        assert(FloatNear(cfg.cinemaFollowPitchThresholdDeg, 18.0f, 1e-4f));

        std::string err;
        assert(cfg.SetKeyValue("cinemaFollowYawThresholdDeg", "90.0", &err));
        assert(FloatNear(cfg.cinemaFollowYawThresholdDeg, 60.0f, 1e-4f)); // clamped upper
        assert(cfg.SetKeyValue("cinemaFollowYawThresholdDeg", "2.0", &err));
        assert(FloatNear(cfg.cinemaFollowYawThresholdDeg, 10.0f, 1e-4f)); // clamped lower
        assert(cfg.SetKeyValue("cinemaFollowYawThresholdDeg", "32.5", &err));

        assert(cfg.SetKeyValue("cinemaFollowPitchThresholdDeg", "75.0", &err));
        assert(FloatNear(cfg.cinemaFollowPitchThresholdDeg, 45.0f, 1e-4f)); // clamped upper
        assert(cfg.SetKeyValue("cinemaFollowPitchThresholdDeg", "1.0", &err));
        assert(FloatNear(cfg.cinemaFollowPitchThresholdDeg, 8.0f, 1e-4f));  // clamped lower
        assert(cfg.SetKeyValue("cinemaFollowPitchThresholdDeg", "21.5", &err));

        const std::string ini = cfg.SerializeToString();
        assert(ini.find("cinemaFollowYawThresholdDeg") != std::string::npos);
        assert(ini.find("cinemaFollowPitchThresholdDeg") != std::string::npos);

        VRConfig parsed{};
        assert(parsed.ParseFromString(ini));
        assert(FloatNear(parsed.cinemaFollowYawThresholdDeg, 32.5f, 1e-3f));
        assert(FloatNear(parsed.cinemaFollowPitchThresholdDeg, 21.5f, 1e-3f));
    }

    // 2. Mounted SwitchVehicleFireType (A button) 0.30s debounce
    {
        VRConfig cfg{};
        VRInputMapper mapper;
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.05f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.55f, 0.0f } };
        in.hmdPoseValid = true;
        in.inMountedWeapon = true;
        in.inVehicleOrTurret = true;
        in.isMountedWeaponDamped = true;
        in.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { +0.18f, 1.32f, -0.35f } } };
        in.rightAimPose  = in.rightHandPose;

        // First press emits SwitchVehicleFireType
        in.rightInput.primaryButton = true;
        auto o1 = mapper.Update(in, cfg);
        assert(o1.HasAction(GameplayAction::SwitchVehicleFireType));

        // Release and immediately re-press at +0.10s (< 0.30s debounce) -> MUST be suppressed!
        in.rightInput.primaryButton = false;
        mapper.Update(in, cfg); // +0.05s
        in.rightInput.primaryButton = true;
        auto o2 = mapper.Update(in, cfg); // +0.10s total
        assert(!o2.HasAction(GameplayAction::SwitchVehicleFireType));

        // Release and wait past 0.30s cooldown (0.31s+) -> next press emits cleanly!
        in.rightInput.primaryButton = false;
        in.deltaTimeSeconds = 0.26f;
        mapper.Update(in, cfg); // elapsed since first press = 0.36s >= 0.30s
        in.rightInput.primaryButton = true;
        in.deltaTimeSeconds = 0.05f;
        auto o3 = mapper.Update(in, cfg);
        assert(o3.HasAction(GameplayAction::SwitchVehicleFireType));
    }

    // 3. WorldPointing dropped weapon pickup hold (>= 0.25s) for Right Hand and free Left Hand
    {
        VRConfig cfg{};
        VRInputMapper mapper;
        const XrPosef hmd{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };

        auto makeBase = [&]() {
            VRInputFrameInput in{};
            in.deltaTimeSeconds = 0.10f;
            in.hmdPose = hmd;
            in.hmdPoseValid = true;
            in.allowTwoHandedForegrip = true;
            in.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, +0.20f, -0.35f, +0.58f) } };
            in.rightAimPose  = in.rightHandPose;
            in.leftHandPose  = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, -0.25f, -0.35f, +0.58f) } };
            return in;
        };

        // 3a. Right Hand short tap (0.10s) -> InteractOrEnterVehicle, worldPickupHoldActive == false
        {
            auto in = makeBase();
            in.rightInput.grip = 0.90f;
            auto oTap = mapper.Update(in, cfg); // 0.10s
            assert(oTap.currentRightHandZone == BodyZone::WorldPointing);
            assert(oTap.HasAction(GameplayAction::InteractOrEnterVehicle));
            assert(oTap.worldPickupHoldActive == false);

            in.rightInput.grip = 0.0f;
            auto oRel = mapper.Update(in, cfg);
            assert(oRel.worldPickupHoldActive == false);
        }

        // 3b. Right Hand hold >= 0.25s -> worldPickupHoldActive == true, clears on release
        {
            auto in = makeBase();
            in.rightInput.grip = 0.90f;
            assert(mapper.Update(in, cfg).worldPickupHoldActive == false); // 0.10s
            assert(mapper.Update(in, cfg).worldPickupHoldActive == false); // 0.20s
            auto oHold = mapper.Update(in, cfg);                           // 0.30s >= 0.25s
            assert(oHold.worldPickupHoldActive == true);

            in.rightInput.grip = 0.0f;
            auto oRel = mapper.Update(in, cfg);
            assert(oRel.worldPickupHoldActive == false);
        }

        // 3c. Free Left Hand hold >= 0.25s in WorldPointing -> worldPickupHoldActive == true
        {
            auto in = makeBase();
            // Keep explicit foregrip far from left hand so left hand stays free
            in.hasForegripAnchor = true;
            in.foregripAnchorPos = BodyLocalToWorld(hmd, +0.50f, -0.25f, +0.60f);
            in.leftInput.grip = 0.90f;
            assert(mapper.Update(in, cfg).worldPickupHoldActive == false); // 0.10s
            assert(mapper.Update(in, cfg).worldPickupHoldActive == false); // 0.20s
            auto oHold = mapper.Update(in, cfg);                           // 0.30s >= 0.25s
            assert(oHold.foregrip.isTwoHandedGripping == false);
            assert(oHold.worldPickupHoldActive == true);

            in.leftInput.grip = 0.0f;
            assert(mapper.Update(in, cfg).worldPickupHoldActive == false);
        }

        // 3d. 2H Foregrip held >= 0.30s MUST keep worldPickupHoldActive == false
        {
            auto in = makeBase();
            in.hasForegripAnchor = true;
            in.foregripAnchorPos = in.leftHandPose.pose.position;
            in.leftInput.grip = 0.90f;
            for (int i = 0; i < 4; ++i) {
                auto oFg = mapper.Update(in, cfg);
                assert(oFg.foregrip.isTwoHandedGripping == true);
                assert(oFg.worldPickupHoldActive == false);
            }
            in.leftInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }

        // 3e. Chest grenade hold >= 0.30s MUST keep worldPickupHoldActive == false
        {
            auto in = makeBase();
            in.hasForegripAnchor = true;
            in.foregripAnchorPos = BodyLocalToWorld(hmd, +0.50f, -0.25f, +0.60f);
            in.leftHandPose.pose.position = BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f);
            in.leftInput.grip = 0.90f;
            for (int i = 0; i < 4; ++i) {
                auto oGren = mapper.Update(in, cfg);
                assert(oGren.chestGrenadeArmed == true);
                assert(oGren.worldPickupHoldActive == false);
            }
            in.leftInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }
    }

    // 4. FrostbiteWeaponBridge::ComputeEffectiveReticleHalfAngleRad (Standard/Slug vs Multi-Pellet Buckshot)
    {
        constexpr float kMinAds = 0.0072f;
        // 4a. Standard rifle / slug shotgun (isMultiPelletShotgun == false)
        const float rifleHip = FrostbiteWeaponBridge::ComputeEffectiveReticleHalfAngleRad(
            false, 0.0f, 0.055f, 0.0f, kMinAds);
        const float rifleMid = FrostbiteWeaponBridge::ComputeEffectiveReticleHalfAngleRad(
            false, 0.0f, 0.055f, 0.5f, kMinAds);
        const float rifleAds = FrostbiteWeaponBridge::ComputeEffectiveReticleHalfAngleRad(
            false, 0.0f, 0.055f, 1.0f, kMinAds);
        assert(FloatNear(rifleHip, 0.055f, 1e-5f));
        assert(rifleMid < rifleHip && rifleMid > rifleAds);
        assert(FloatNear(rifleAds, kMinAds, 1e-5f));

        // 4b. Multi-pellet buckshot shotgun (shotgunPelletConeRad = 0.056 rad)
        const float sgHipBase = FrostbiteWeaponBridge::ComputeEffectiveReticleHalfAngleRad(
            true, 0.056f, 0.018f, 0.0f, kMinAds);
        const float sgHipBloom = FrostbiteWeaponBridge::ComputeEffectiveReticleHalfAngleRad(
            true, 0.056f, 0.036f, 0.0f, kMinAds);
        const float sgAds = FrostbiteWeaponBridge::ComputeEffectiveReticleHalfAngleRad(
            true, 0.056f, 0.036f, 1.0f, kMinAds);
        assert(FloatNear(sgHipBase, 0.056f + 0.018f, 1e-5f));
        assert(sgHipBloom > sgHipBase);
        assert(FloatNear(sgAds, 0.056f, 1e-5f)); // preserves full physical buckshot cone (>= 7x rifle ADS ring)
        assert(sgAds > 7.0f * rifleAds);
    }

    std::cout << "[PASS] TestWave5_1ShotgunPelletConePickupHoldSwitchDebounceAndCinemaConfig" << std::endl;
}

static void TestWave5_2PickupPreAlignHipZoneAndEmbeddedHudBinkGuard() {
    using namespace bf1vr;

    const XrPosef hmd{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };

    // 1. ClassifyRightGripBodyZone: waist-side (+0.04m) stays HipHolster; waist-front (+0.25m) is WorldPointing
    {
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, BodyLocalToWorld(hmd, +0.25f, -0.60f, +0.04f)) == BodyZone::RightHipHolster);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, BodyLocalToWorld(hmd, -0.25f, -0.60f, +0.04f)) == BodyZone::LeftHipHolster);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, BodyLocalToWorld(hmd, +0.25f, -0.60f, +0.25f)) == BodyZone::WorldPointing);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, BodyLocalToWorld(hmd, -0.25f, -0.60f, +0.25f)) == BodyZone::WorldPointing);
    }

    // 2. worldPickupPreAlignHand (0.00s immediate pre-alignment) & worldPickupHoldActive (>= 0.25s)
    {
        VRConfig cfg{};
        VRInputMapper mapper;

        auto makeBase = [&]() {
            VRInputFrameInput in{};
            in.deltaTimeSeconds = 0.011f;
            in.hmdPose = hmd;
            in.hmdPoseValid = true;
            in.allowTwoHandedForegrip = true;
            in.hasForegripAnchor = true;
            in.foregripAnchorPos = BodyLocalToWorld(hmd, +0.50f, -0.25f, +0.60f); // keep foregrip away from test hand unless overridden
            in.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, +0.25f, -0.60f, +0.25f) } };
            in.rightAimPose  = in.rightHandPose;
            in.leftHandPose  = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, -0.25f, -0.60f, +0.04f) } };
            return in;
        };

        // 2a. Right Grip in WorldPointing (waist-front +0.25m): preAlignHand == 1 on first tick (0.011s), holdActive at >= 0.25s
        {
            auto in = makeBase();
            in.rightInput.grip = 0.90f;
            auto o0 = mapper.Update(in, cfg); // 0.011s
            assert(o0.currentRightHandZone == BodyZone::WorldPointing);
            assert(o0.worldPickupPreAlignHand == 1);
            assert(o0.worldPickupHoldActive == false);

            in.deltaTimeSeconds = 0.26f;
            auto o1 = mapper.Update(in, cfg); // 0.271s >= 0.25s
            assert(o1.worldPickupPreAlignHand == 1);
            assert(o1.worldPickupHoldActive == true);

            in.rightInput.grip = 0.0f;
            in.deltaTimeSeconds = 0.011f;
            auto oRel = mapper.Update(in, cfg);
            assert(oRel.worldPickupPreAlignHand == 0);
            assert(oRel.worldPickupHoldActive == false);
        }

        // 2b. Free Left Grip at waist-side (+0.04m) AND waist-front (+0.25m): preAlignHand == 2 immediately at 0.011s, holdActive at >= 0.25s
        for (float fwd : { +0.04f, +0.25f }) {
            auto in = makeBase();
            in.leftHandPose.pose.position = BodyLocalToWorld(hmd, -0.25f, -0.60f, fwd);
            in.leftInput.grip = 0.90f;
            auto o0 = mapper.Update(in, cfg); // 0.011s
            assert(o0.foregrip.isTwoHandedGripping == false);
            assert(o0.worldPickupPreAlignHand == 2);
            assert(o0.worldPickupHoldActive == false);

            in.deltaTimeSeconds = 0.26f;
            auto o1 = mapper.Update(in, cfg); // 0.271s >= 0.25s
            assert(o1.worldPickupPreAlignHand == 2);
            assert(o1.worldPickupHoldActive == true);

            in.leftInput.grip = 0.0f;
            in.deltaTimeSeconds = 0.011f;
            auto oRel = mapper.Update(in, cfg);
            assert(oRel.worldPickupPreAlignHand == 0);
            assert(oRel.worldPickupHoldActive == false);
        }

        // 2c. Non-pickup contexts MUST keep worldPickupPreAlignHand == 0:
        //   - Chest (Right & Left grenade)
        {
            auto in = makeBase();
            in.rightHandPose.pose.position = BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f);
            in.rightInput.grip = 0.90f;
            auto oR = mapper.Update(in, cfg);
            assert(oR.chestGrenadeArmed == true);
            assert(oR.worldPickupPreAlignHand == 0);
            in.rightInput.grip = 0.0f;
            mapper.Update(in, cfg);

            in.leftHandPose.pose.position = BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.18f);
            in.leftInput.grip = 0.90f;
            auto oL = mapper.Update(in, cfg);
            assert(oL.chestGrenadeArmed == true);
            assert(oL.worldPickupPreAlignHand == 0);
            in.leftInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }
        //   - RightHipHolster (Right Hand)
        {
            auto in = makeBase();
            in.rightHandPose.pose.position = BodyLocalToWorld(hmd, +0.25f, -0.60f, +0.04f);
            in.rightInput.grip = 0.90f;
            auto oHip = mapper.Update(in, cfg);
            assert(oHip.currentRightHandZone == BodyZone::RightHipHolster);
            assert(oHip.worldPickupPreAlignHand == 0);
            in.rightInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }
        //   - FaceMask (Right & Left Hand)
        {
            auto in = makeBase();
            in.rightHandPose.pose.position = BodyLocalToWorld(hmd, 0.0f, -0.02f, +0.12f);
            in.rightInput.grip = 0.90f;
            assert(mapper.Update(in, cfg).worldPickupPreAlignHand == 0);
            in.rightInput.grip = 0.0f;
            mapper.Update(in, cfg);

            in.leftHandPose.pose.position = BodyLocalToWorld(hmd, 0.0f, -0.02f, +0.12f);
            in.leftInput.grip = 0.90f;
            assert(mapper.Update(in, cfg).worldPickupPreAlignHand == 0);
            in.leftInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }
        //   - 2H Foregrip
        {
            auto in = makeBase();
            in.foregripAnchorPos = in.leftHandPose.pose.position;
            in.leftInput.grip = 0.90f;
            auto oFg = mapper.Update(in, cfg);
            assert(oFg.foregrip.isTwoHandedGripping == true);
            assert(oFg.worldPickupPreAlignHand == 0);
            in.leftInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }
        //   - Vehicle / Mounted mode
        {
            auto in = makeBase();
            in.inVehicleOrTurret = true;
            in.inMountedWeapon = true;
            in.rightInput.grip = 0.90f;
            in.leftInput.grip = 0.90f;
            auto oVeh = mapper.Update(in, cfg);
            assert(oVeh.worldPickupPreAlignHand == 0);
            assert(oVeh.worldPickupHoldActive == false);
            in.rightInput.grip = 0.0f;
            in.leftInput.grip = 0.0f;
            mapper.Update(in, cfg);
        }
    }

    // 3. bf1::FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink
    {
        using bf1::FrostbiteGameRendererHook;
        using bf1::ActiveCameraKind;

        // Engaged live 3D Infantry & VehicleOrTurret3D -> true
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            30, 30, true, 1, ActiveCameraKind::InfantryFirstPerson, true, true, false) == true);
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            45, 30, true, 2, ActiveCameraKind::VehicleOrTurret3D, true, false, true) == true);

        // Non-engaged / menu / cutscene / disabled world / 0 views / dead / unspawned -> false
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            29, 30, true, 1, ActiveCameraKind::InfantryFirstPerson, true, true, false) == false);
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            30, 30, true, 1, ActiveCameraKind::NoneOrMenu, true, true, false) == false);
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            30, 30, true, 1, ActiveCameraKind::ForcedCutsceneOrDeath3D, true, true, false) == false);
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            30, 30, false, 1, ActiveCameraKind::InfantryFirstPerson, true, true, false) == false);
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            30, 30, true, 0, ActiveCameraKind::InfantryFirstPerson, true, true, false) == false);
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            30, 30, true, 1, ActiveCameraKind::InfantryFirstPerson, false, true, false) == false);
        assert(FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            30, 30, true, 1, ActiveCameraKind::InfantryFirstPerson, true, false, false) == false);
    }

    std::cout << "[PASS] TestWave5_2PickupPreAlignHipZoneAndEmbeddedHudBinkGuard" << std::endl;
}

static void TestWave6SteamVrExactResolutionCursorClipAndZeroLatencyTankSlot() {
    using namespace bf1vr;

    // 1. Strict 1:1 SteamVR Resolution & Non-1:1 Aspect Ratio Support (VRGamePresenter::ComputeTargetEyeDimension)
    {
        // Exact PICO 4 SteamVR resolution (no 2024 or 2720 cap)
        assert(render::VRGamePresenter::ComputeTargetEyeDimension(4232, 1.0f) == 4232u);
        // Non-1:1 headset (e.g. Valve Index 2016 x 2240)
        assert(render::VRGamePresenter::ComputeTargetEyeDimension(2016, 1.0f) == 2016u);
        assert(render::VRGamePresenter::ComputeTargetEyeDimension(2240, 1.0f) == 2240u);
        // Ultra-high-res headset (no 4608 cap; clamped at 8192 and even-aligned)
        assert(render::VRGamePresenter::ComputeTargetEyeDimension(5100, 1.0f) == 5100u);
        assert(render::VRGamePresenter::ComputeTargetEyeDimension(4312, 1.0f) == 4312u);
        assert(render::VRGamePresenter::ComputeTargetEyeDimension(9999, 1.0f) == 8192u);
        assert(render::VRGamePresenter::ComputeTargetEyeDimension(100,  1.0f) == 512u);
        // Odd pixel rounds/aligns to even pixel (& ~1u)
        const UINT oddRes = render::VRGamePresenter::ComputeTargetEyeDimension(2017, 1.0f);
        assert((oddRes & 1u) == 0u);
        assert(oddRes >= 2016u && oddRes <= 2018u);
    }

    // 2. Monitor-WorkArea-Safe Cursor Clip (VRGamePresenter::ComputeVisibleClipRectAndCenter)
    {
        // 2a. 4232x4232 client at (0,0) on 3840x2160 monitor with 48px Windows 11 taskbar (rcWork bottom = 2112)
        RECT rawClient{ 0, 0, 4232, 4232 };
        RECT work4K{ 0, 0, 3840, 2112 };
        RECT vis4K{};
        POINT center4K{};
        assert(render::VRGamePresenter::ComputeVisibleClipRectAndCenter(rawClient, work4K, vis4K, center4K));
        assert(vis4K.left >= work4K.left && vis4K.top >= work4K.top);
        assert(vis4K.right <= work4K.right && vis4K.bottom <= work4K.bottom);
        assert(center4K.x >= work4K.left && center4K.x < work4K.right);
        assert(center4K.y >= work4K.top && center4K.y < work4K.bottom); // strictly above taskbar (2112)!

        // 2b. 4232x4232 client at (0,0) on 1920x1080 monitor with 48px taskbar (rcWork = 1920x1032)
        RECT work1080{ 0, 0, 1920, 1032 };
        RECT vis1080{};
        POINT center1080{};
        assert(render::VRGamePresenter::ComputeVisibleClipRectAndCenter(rawClient, work1080, vis1080, center1080));
        assert(vis1080.right <= work1080.right && vis1080.bottom <= work1080.bottom);
        assert(center1080.x >= 0 && center1080.x < 1920);
        assert(center1080.y >= 0 && center1080.y < 1032); // strictly inside 1080p work area!
    }

    // 3. Zero-Latency Tank Weapon Switch UI After Prior Watchdog Demotion
    {
        using Candidate = bf1::FrostbiteWeaponBridge::MountedSeatSlotCandidate;
        using Liveness  = bf1::FrostbiteWeaponBridge::MountedSeatLivenessState;

        constexpr uintptr_t kEntry = 0x11223344ull;
        constexpr uintptr_t kCwcHE = 0x20001000ull;
        constexpr uintptr_t kCwcMG = 0x20002000ull;

        Candidate slots[2]{};
        // Both start ambiguous (no unique flag yet) so Slot 0 wins initially
        slots[0] = Candidate{ kCwcHE, true, true, true, true, true, true, true };
        slots[1] = Candidate{ kCwcMG, true, true, true, true, true, true, true };

        Liveness live{};
        assert(bf1::FrostbiteWeaponBridge::SelectMountedWeaponSlotZeroLatency(kEntry, slots, 2, live) == 0u);

        // Seed watchdog on Slot 0 (HE)
        assert(!bf1::FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(kCwcHE, true, 100, 500, live, 4u));

        // 3a. Pause / 0-sim-tick render frames MUST NOT false-demote Slot 0!
        for (int f = 0; f < 30; ++f) {
            assert(!bf1::FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(kCwcHE, true, 100, 500, live, 4u));
        }
        assert(live.demotedCwc == 0);

        // 3b. Sim advances 4 ticks while Slot 0 vt[44] ticks stay frozen -> watchdog demotes Slot 0!
        assert(!bf1::FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(kCwcHE, true, 100, 501, live, 4u));
        assert(!bf1::FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(kCwcHE, true, 100, 502, live, 4u));
        assert(!bf1::FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(kCwcHE, true, 100, 503, live, 4u));
        assert(bf1::FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(kCwcHE, true, 100, 504, live, 4u));
        assert(live.demotedCwc == kCwcHE);

        // Slot 1 (MG) takes over immediately and proves live vt[44] ticks
        assert(bf1::FrostbiteWeaponBridge::SelectMountedWeaponSlotZeroLatency(kEntry, slots, 2, live) == 1u);
        assert(!bf1::FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(kCwcMG, true, 200, 505, live, 4u));
        assert(!bf1::FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(kCwcMG, true, 201, 506, live, 4u));
        assert(live.provenCwc == kCwcMG);
        assert(live.demotedCwc == kCwcHE);

        // 3c. Player presses A to switch BACK to Slot 0 (HE): engine flips stanceActive & cwcActiveFlag ->
        //     SelectMountedWeaponSlotZeroLatency MUST return 0 on the VERY FIRST CALL (0-frame latency) and clear demotedCwc!
        slots[0].stanceActive  = true;
        slots[0].cwcActiveFlag = true;
        slots[1].stanceActive  = false;
        slots[1].cwcActiveFlag = false;
        const size_t switchedIdx = bf1::FrostbiteWeaponBridge::SelectMountedWeaponSlotZeroLatency(kEntry, slots, 2, live);
        assert(switchedIdx == 0u);
        assert(live.demotedCwc == 0);
        assert(live.provenCwc == 0);

        // 3d. Even if StanceFilter lags 1 tick while unique cwcActiveFlag flips to Slot 1 first, Slot 1 still wins on Frame 0!
        slots[0].stanceActive  = true;
        slots[0].cwcActiveFlag = false;
        slots[1].stanceActive  = false;
        slots[1].cwcActiveFlag = true;
        assert(bf1::FrostbiteWeaponBridge::SelectMountedWeaponSlotZeroLatency(kEntry, slots, 2, live) == 1u);
    }

    std::cout << "[PASS] TestWave6SteamVrExactResolutionCursorClipAndZeroLatencyTankSlot" << std::endl;
}

static void TestWave8CinemaLaserRayQuadIntersection() {
    // 1. Canonical CinemaFlat quad at z = -2.0m, 3.2m x 1.8m (16:9), facing +Z toward viewer
    const XrPosef quadPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.5f, -2.0f } };
    const PlanarQuadFrame quad = MakePlanarQuadFromPose(quadPose, 3.2f, 1.8f);

    // 1a. Center hit from (0, 1.5, 0) looking straight along -Z -> (u=0.5, v=0.5, t=2.0m)
    {
        const XrPosef ctrlPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.5f, 0.0f } };
        const LaserQuadHit h = IntersectControllerPoseWithPlanarQuad(ctrlPose, quad);
        assert(h.hit);
        assert(FloatNear(h.distanceMeters, 2.0f, 1e-4f));
        assert(FloatNear(h.u, 0.5f, 1e-4f));
        assert(FloatNear(h.v, 0.5f, 1e-4f));
    }

    // 1b. Exact top-left corner (-1.6, 1.5 + 0.9, -2.0) -> (u=0.0, v=0.0)
    {
        const XMFLOAT3 origin{ 0.0f, 1.5f, 0.0f };
        const XMFLOAT3 toTopLeft{ -1.6f, +0.9f, -2.0f };
        const LaserQuadHit h = IntersectRayWithPlanarQuad(origin, toTopLeft, quad);
        assert(h.hit);
        assert(FloatNear(h.rawU, 0.0f, 1e-4f));
        assert(FloatNear(h.rawV, 0.0f, 1e-4f));
        assert(FloatNear(h.u, 0.0f, 1e-4f));
        assert(FloatNear(h.v, 0.0f, 1e-4f));
    }

    // 1c. Exact bottom-right corner (+1.6, 1.5 - 0.9, -2.0) -> (u=1.0, v=1.0)
    {
        const XMFLOAT3 origin{ 0.0f, 1.5f, 0.0f };
        const XMFLOAT3 toBottomRight{ +1.6f, -0.9f, -2.0f };
        const LaserQuadHit h = IntersectRayWithPlanarQuad(origin, toBottomRight, quad);
        assert(h.hit);
        assert(FloatNear(h.rawU, 1.0f, 1e-4f));
        assert(FloatNear(h.rawV, 1.0f, 1e-4f));
        assert(FloatNear(h.u, 1.0f, 1e-4f));
        assert(FloatNear(h.v, 1.0f, 1e-4f));
    }

    // 2. Rotated lazy-follow quad (yaw = +90 deg: quad sits at x = -2.0m, facing +X)
    {
        const XrPosef rotQuadPose{ YawQuat(DirectX::XM_PIDIV2), { -2.0f, 1.5f, 0.0f } };
        const PlanarQuadFrame rotQuad = MakePlanarQuadFromPose(rotQuadPose, 3.2f, 1.8f);
        // Controller at (0, 1.5, 0) also rotated +90 deg so its -Z ray points along -X toward quad center
        const XrPosef rotCtrlPose{ YawQuat(DirectX::XM_PIDIV2), { 0.0f, 1.5f, 0.0f } };
        const LaserQuadHit h = IntersectControllerPoseWithPlanarQuad(rotCtrlPose, rotQuad);
        assert(h.hit);
        assert(FloatNear(h.distanceMeters, 2.0f, 1e-4f));
        assert(FloatNear(h.u, 0.5f, 1e-4f));
        assert(FloatNear(h.v, 0.5f, 1e-4f));
    }

    // 3. Parallel ray rejection & behind-ray rejection
    {
        // Parallel along +X
        const LaserQuadHit hParallel = IntersectRayWithPlanarQuad(
            XMFLOAT3{ 0.0f, 1.5f, 0.0f }, XMFLOAT3{ 1.0f, 0.0f, 0.0f }, quad);
        assert(!hParallel.hit);

        // Pointing away (+Z) while quad is at z = -2.0m
        const LaserQuadHit hBehind = IntersectRayWithPlanarQuad(
            XMFLOAT3{ 0.0f, 1.5f, 0.0f }, XMFLOAT3{ 0.0f, 0.0f, +1.0f }, quad);
        assert(!hBehind.hit);

        // Controller too close (distance 0.02m <= minDistance 0.05m)
        const LaserQuadHit hTooClose = IntersectRayWithPlanarQuad(
            XMFLOAT3{ 0.0f, 1.5f, -1.98f }, XMFLOAT3{ 0.0f, 0.0f, -1.0f }, quad);
        assert(!hTooClose.hit);
    }

    // 4. Margin clamping ([-0.04, 1.04] hits & clamps to [0, 1]; outside misses)
    {
        // Just outside left edge: rawU = -0.025 (localX = -1.68m on width 3.2m) -> hit & clamp u = 0.0
        const LaserQuadHit hLeftMargin = IntersectRayWithPlanarQuad(
            XMFLOAT3{ 0.0f, 1.5f, 0.0f }, XMFLOAT3{ -1.68f, 0.0f, -2.0f }, quad, 0.04f);
        assert(hLeftMargin.hit);
        assert(hLeftMargin.rawU < 0.0f && hLeftMargin.rawU >= -0.04f);
        assert(FloatNear(hLeftMargin.u, 0.0f, 1e-6f));

        // Just outside bottom edge: rawV = +1.025 (localY = -0.945m on height 1.8m) -> hit & clamp v = 1.0
        const LaserQuadHit hBottomMargin = IntersectRayWithPlanarQuad(
            XMFLOAT3{ 0.0f, 1.5f, 0.0f }, XMFLOAT3{ 0.0f, -0.945f, -2.0f }, quad, 0.04f);
        assert(hBottomMargin.hit);
        assert(hBottomMargin.rawV > 1.0f && hBottomMargin.rawV <= 1.04f);
        assert(FloatNear(hBottomMargin.v, 1.0f, 1e-6f));

        // Beyond 0.04 margin: rawU = -0.0625 (localX = -1.80m) -> miss
        const LaserQuadHit hMiss = IntersectRayWithPlanarQuad(
            XMFLOAT3{ 0.0f, 1.5f, 0.0f }, XMFLOAT3{ -1.80f, 0.0f, -2.0f }, quad, 0.04f);
        assert(!hMiss.hit);
    }

    // 5. Trigger click hysteresis (0.55 press / 0.35 release) & strict in-window pixel clamp
    {
        bool pressed = false;
        pressed = UpdateAnalogHysteresis(pressed, 0.50f);
        assert(!pressed);
        pressed = UpdateAnalogHysteresis(pressed, 0.55f);
        assert(pressed);
        pressed = UpdateAnalogHysteresis(pressed, 0.40f); // hysteresis band stays held
        assert(pressed);
        pressed = UpdateAnalogHysteresis(pressed, 0.35f); // release <= 0.35
        assert(!pressed);

        const ScreenPixelPoint pTL = ProjectUvToClampedWindowPixel(0.0f, 0.0f, 100, 50, 1380, 770, 2);
        assert(pTL.x == 102 && pTL.y == 52);
        const ScreenPixelPoint pBR = ProjectUvToClampedWindowPixel(1.0f, 1.0f, 100, 50, 1380, 770, 2);
        assert(pBR.x == 1377 && pBR.y == 767);
        const ScreenPixelPoint pOut = ProjectUvToClampedWindowPixel(-0.5f, 1.8f, 100, 50, 1380, 770, 2);
        assert(pOut.x == 102 && pOut.y == 767);
    }

    // 6. Wave 8 Multiplayer Deploy Map StaticCamera classification (unspawned -> NoneOrMenu; mounted/occupied -> VehicleOrTurret3D)
    {
        using bf1::FrostbiteWeaponBridge;
        using bf1::ActiveCameraKind;
        assert(FrostbiteWeaponBridge::ClassifyStaticCameraWithSpawnContext(false, false) == ActiveCameraKind::NoneOrMenu);
        assert(FrostbiteWeaponBridge::ClassifyStaticCameraWithSpawnContext(true,  false) == ActiveCameraKind::VehicleOrTurret3D);
        assert(FrostbiteWeaponBridge::ClassifyStaticCameraWithSpawnContext(false, true)  == ActiveCameraKind::VehicleOrTurret3D);
        assert(FrostbiteWeaponBridge::ClassifyStaticCameraWithSpawnContext(true,  true)  == ActiveCameraKind::VehicleOrTurret3D);
    }

    std::cout << "[PASS] TestWave8CinemaLaserRayQuadIntersection" << std::endl;
}

static void TestWave9PerformanceConfigAndThreadBudget() {
    // 1. Default values & backwards compatibility with legacy INI lacking [Performance]
    {
        VRConfig defaults{};
        assert(defaults.enableAsyncXrSubmit == true);
        assert(defaults.unlockEngineMultithreading == true);
        assert(defaults.reuseLeftEyeSunShadows == true);

        const std::string legacyIni =
            "[ComfortAndVisuals]\n"
            "enableComfortVignette = false\n"
            "[LocomotionAndStance]\n"
            "snapTurnDegrees = 30.0\n";
        VRConfig legacy{};
        assert(legacy.ParseFromString(legacyIni));
        assert(legacy.enableComfortVignette == false);
        assert(FloatNear(legacy.snapTurnDegrees, 30.0f));
        assert(legacy.enableAsyncXrSubmit == true);
        assert(legacy.unlockEngineMultithreading == true);
        assert(legacy.reuseLeftEyeSunShadows == true);
    }

    // 2. Parsing 0/1/true/false, SetKeyValue, and SerializeToString round-trip for [Performance]
    {
        const std::string perfIni =
            "[Performance]\n"
            "enableAsyncXrSubmit = 0 # fallback to sync TID_Dx\n"
            "unlockEngineMultithreading = false\n"
            "reuseLeftEyeSunShadows = 0 ; off\n";
        VRConfig cfg{};
        assert(cfg.ParseFromString(perfIni));
        assert(cfg.enableAsyncXrSubmit == false);
        assert(cfg.unlockEngineMultithreading == false);
        assert(cfg.reuseLeftEyeSunShadows == false);

        assert(cfg.SetKeyValue("EnableAsyncXrSubmit", "1"));
        assert(cfg.SetKeyValue("unlockenginemultithreading", "true"));
        assert(cfg.SetKeyValue("REUSELEFTEYESUNSHADOWS", "0"));
        assert(cfg.enableAsyncXrSubmit == true);
        assert(cfg.unlockEngineMultithreading == true);
        assert(cfg.reuseLeftEyeSunShadows == false);

        const std::string serialized = cfg.SerializeToString();
        assert(serialized.find("[Performance]") != std::string::npos);
        assert(serialized.find("enableAsyncXrSubmit = true") != std::string::npos);
        assert(serialized.find("unlockEngineMultithreading = true") != std::string::npos);
        assert(serialized.find("reuseLeftEyeSunShadows = false") != std::string::npos);

        VRConfig rt{};
        assert(rt.ParseFromString(serialized));
        assert(rt.enableAsyncXrSubmit == true);
        assert(rt.unlockEngineMultithreading == true);
        assert(rt.reuseLeftEyeSunShadows == false);
    }

    // 3. Topology-aware Frostbite thread budget across 4C/4T..32C/64T with 8C/16T benchmark
    {
        const FrostbiteThreadBudget b4c4t   = ComputeFrostbiteThreadBudget(4, 4);
        const FrostbiteThreadBudget b4c8t   = ComputeFrostbiteThreadBudget(8, 4);
        const FrostbiteThreadBudget b6c12t  = ComputeFrostbiteThreadBudget(12, 6);
        const FrostbiteThreadBudget b8c16t  = ComputeFrostbiteThreadBudget(16, 8);
        const FrostbiteThreadBudget b12c24t = ComputeFrostbiteThreadBudget(24, 12);
        const FrostbiteThreadBudget b16c32t = ComputeFrostbiteThreadBudget(32, 16);
        const FrostbiteThreadBudget b32c64t = ComputeFrostbiteThreadBudget(64, 32);

        // Primary 8C/16T benchmark invariants
        assert(b8c16t.logicalThreads == 16u);
        assert(b8c16t.physicalCores == 8u);
        assert(b8c16t.maxProcessorCount == 16u);
        assert(b8c16t.minFreeProcessorCount == 0u);
        assert(b8c16t.workerJobCount == 14u);
        assert(b8c16t.parallelDispatchers >= 8u && b8c16t.parallelDispatchers <= 12u);
        assert(b8c16t.cullJobCount >= 8u && b8c16t.cullJobCount <= 12u);

        // Bounds & monotonic scaling across all tested topologies
        const FrostbiteThreadBudget all[] = { b4c4t, b4c8t, b6c12t, b8c16t, b12c24t, b16c32t, b32c64t };
        for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
            const auto& cur = all[i];
            assert(cur.maxProcessorCount >= 4u && cur.maxProcessorCount <= 32u);
            assert(cur.minFreeProcessorCount == 0u);
            assert(cur.workerJobCount >= 2u && cur.workerJobCount <= cur.maxProcessorCount);
            assert(cur.parallelDispatchers >= 2u && cur.parallelDispatchers <= cur.workerJobCount);
            assert(cur.cullJobCount >= 2u && cur.cullJobCount <= cur.workerJobCount);
            if (i > 0) {
                const auto& prev = all[i - 1];
                assert(cur.maxProcessorCount >= prev.maxProcessorCount);
                assert(cur.workerJobCount >= prev.workerJobCount);
                assert(cur.parallelDispatchers >= prev.parallelDispatchers);
                assert(cur.cullJobCount >= prev.cullJobCount);
            }
        }

        // Degenerate zero inputs fall back cleanly without underflow/zero jobs
        const FrostbiteThreadBudget bFallback = ComputeFrostbiteThreadBudget(0, 0);
        assert(bFallback.logicalThreads == 8u);
        assert(bFallback.physicalCores == 4u);
        assert(bFallback.workerJobCount >= 2u);
    }

    std::cout << "[PASS] TestWave9PerformanceConfigAndThreadBudget" << std::endl;
}

static void TestWave10ChestGadgetAndCinemaUiPolish() {
    const VRConfig cfg{};
    const XrPosef hmd{ YawQuat(0.0f), { 0.0f, 1.65f, 0.0f } };

    // 1. Sternum-flush chest placement (controller pressed flat against chest under HMD lenses: fwd = -0.05m)
    {
        const XrVector3f sternumRightChest = BodyLocalToWorld(hmd, +0.14f, -0.26f, -0.05f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, sternumRightChest) == BodyZone::Chest);
        const XrVector3f sternumLeftChest = BodyLocalToWorld(hmd, -0.14f, -0.32f, -0.04f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, sternumLeftChest) == BodyZone::Chest);
        // Right shoulder behind clavicle stays RightShoulder
        const XrVector3f shoulder = BodyLocalToWorld(hmd, +0.24f, -0.05f, -0.18f);
        assert(VRInputMapper::ClassifyRightGripBodyZone(hmd, shoulder) == BodyZone::RightShoulder);
    }

    // 2. Natural human order-of-input: Squeeze Right Grip FIRST at chest (stick=0 -> arms grenade),
    //    hold for several frames, THEN push Right Stick Up/Down -> equips Gadget 1/2 AND cancels grenade pull-away!
    {
        VRInputMapper mapper;
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.rightHandPose.isActive = true;
        in.rightHandPose.isPoseValid = true;
        in.rightHandPose.pose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, +0.10f, -0.28f, -0.03f) };

        // Frame 1: Squeeze Right Grip first while thumbstick is neutral
        in.rightInput.grip = 0.90f;
        in.rightInput.thumbstick = XrVector2f{ 0.0f, 0.0f };
        auto f1 = mapper.Update(in, cfg);
        assert(f1.currentRightHandZone == BodyZone::Chest);
        assert(f1.chestGrenadeArmed == true);
        assert(!f1.HasAction(GameplayAction::EquipGadget1));

        // Frames 2..4: Still holding Right Grip at chest with neutral stick
        for (int i = 0; i < 3; ++i) {
            auto holdOut = mapper.Update(in, cfg);
            assert(holdOut.chestGrenadeArmed == true);
            assert(!holdOut.HasAction(GameplayAction::EquipGadget1));
        }

        // Frame 5: Push Right Stick UP (even slightly diagonal x=+0.72, y=+0.78) while holding Right Grip
        in.rightInput.thumbstick = XrVector2f{ +0.72f, +0.78f };
        auto f5 = mapper.Update(in, cfg);
        assert(f5.HasAction(GameplayAction::EquipGadget1));
        assert(f5.chestGrenadeArmed == false); // Grenade pull-away canceled immediately!
        assert(FloatNear(f5.snapTurnDeltaDegrees, 0.0f, 1e-5f)); // Diagonal chest gadget push suppresses Snap Turn!
        assert(!f5.HasAction(GameplayAction::SpotTarget));

        // Frame 6: Keep stick held UP -> must NOT double-fire EquipGadget1 (single-toggle gadgets stay equipped!)
        auto f6 = mapper.Update(in, cfg);
        assert(!f6.HasAction(GameplayAction::EquipGadget1));

        // Frame 7: Pull right hand 0.40m away from chest while still holding Grip -> must NOT throw grenade!
        in.rightInput.thumbstick = XrVector2f{ 0.0f, 0.0f };
        in.rightHandPose.pose.position = BodyLocalToWorld(hmd, +0.10f, -0.28f, +0.40f);
        auto f7 = mapper.Update(in, cfg);
        assert(!f7.HasAction(GameplayAction::EquipOrThrowGrenade));

        // Release Grip
        in.rightInput.grip = 0.0f;
        mapper.Update(in, cfg);

        // Repeat for Gadget 2 (Grip first -> push Right Stick DOWN)
        in.rightHandPose.pose.position = BodyLocalToWorld(hmd, +0.08f, -0.30f, +0.05f);
        in.rightInput.grip = 0.90f;
        auto g1 = mapper.Update(in, cfg);
        assert(g1.chestGrenadeArmed == true);

        in.rightInput.thumbstick = XrVector2f{ -0.70f, -0.82f };
        auto g2 = mapper.Update(in, cfg);
        assert(g2.HasAction(GameplayAction::EquipGadget2));
        assert(g2.chestGrenadeArmed == false);
        assert(FloatNear(g2.snapTurnDeltaDegrees, 0.0f, 1e-5f));

        in.rightHandPose.pose.position = BodyLocalToWorld(hmd, +0.08f, -0.30f, +0.45f);
        auto g3 = mapper.Update(in, cfg);
        assert(!g3.HasAction(GameplayAction::EquipOrThrowGrenade));
    }

    // 3. Forgiving early-grip & pre-grip Spot suppression at Chest + AT Rocket Gun bipod secondary-use
    {
        VRInputMapper mapper;
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = hmd;
        in.hmdPoseValid = true;
        in.rightHandPose.isActive = true;
        in.rightHandPose.isPoseValid = true;

        // Hand in Chest pushing stick Up BEFORE grip -> must NOT misfire SpotTarget ('Q')
        in.rightHandPose.pose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, BodyLocalToWorld(hmd, 0.0f, -0.28f, +0.12f) };
        in.rightInput.grip = 0.0f;
        in.rightInput.thumbstick = XrVector2f{ 0.0f, +0.85f };
        auto preGrip = mapper.Update(in, cfg);
        assert(preGrip.currentRightHandZone == BodyZone::Chest);
        assert(!preGrip.HasAction(GameplayAction::SpotTarget));

        // Reset stick & test non-firearm two-handed gadget (AT Rocket Gun: isFirearmEquipped=false, isOneHandedWeapon=false)
        in.rightInput.thumbstick = XrVector2f{ 0.0f, 0.0f };
        in.isFirearmEquipped = false;
        in.isOneHandedWeapon = false;
        in.leftInput.trigger = 0.85f;
        auto atAim = mapper.Update(in, cfg);
        assert(atAim.engineSecondaryUseHeld == true);  // Deploys AT Rocket bipod / detonates Dynamite
        assert(atAim.virtualGunstockActive == true);   // Smooths two-handed gadget aim
    }

    // 4. CinemaFlat 150%-DPI work-area window fitting, anti-jitter laser focus guard & dominant-axis D-Pad classifier
    {
        // 4K 3840x2160 preferred window on a 150%-DPI 2556x1388 available work area -> fits strictly inside at 16:9 even pixels
        const FittedClientSize fit4k = ComputeFittedCinemaClientSize(2556, 1388, 3840, 2160);
        assert(fit4k.width <= 2556 && fit4k.height <= 1388);
        assert((fit4k.width & 1) == 0 && (fit4k.height & 1) == 0);
        assert(FloatNear(static_cast<float>(fit4k.width) / static_cast<float>(fit4k.height), 16.0f / 9.0f, 0.01f));

        // 1920x1080 window that already fits inside 2556x1388 -> preserved 1:1
        const FittedClientSize fit1080 = ComputeFittedCinemaClientSize(2556, 1388, 1920, 1080);
        assert(fit1080.width == 1920 && fit1080.height == 1080);

        // 1:1 square SteamVR target (4232x4232) rejected as desktop aspect -> fitted cleanly to 16:9 widescreen
        const FittedClientSize fitSquare = ComputeFittedCinemaClientSize(2556, 1388, 4232, 4232);
        assert(fitSquare.width <= 2556 && fitSquare.height <= 1388);
        assert(FloatNear(static_cast<float>(fitSquare.width) / static_cast<float>(fitSquare.height), 16.0f / 9.0f, 0.01f));

        // Anti-jitter laser gate
        assert(!ShouldUpdateLaserMouseCursor(false, 0.5f, 0.5f, 0.5f, 0.5f, false));
        assert(!ShouldUpdateLaserMouseCursor(true, 0.500f, 0.500f, 0.502f, 0.501f, false, 0.0038f));
        assert(ShouldUpdateLaserMouseCursor(true, 0.500f, 0.500f, 0.510f, 0.500f, false, 0.0038f));
        assert(ShouldUpdateLaserMouseCursor(false, 0.5f, 0.5f, 0.5f, 0.5f, true)); // Trigger click always wakes

        // Dominant cardinal stick classifier (prevents diagonal Up+Right double-stepping)
        assert(ClassifyDominantCardinalStick(0.10f, 0.12f, 0) == 0);
        assert(ClassifyDominantCardinalStick(0.62f, 0.75f, 0) == 1);  // Dominant Up
        assert(ClassifyDominantCardinalStick(0.30f, 0.42f, 1) == 1);  // Hysteresis holds Up above 0.35
        assert(ClassifyDominantCardinalStick(0.30f, 0.30f, 1) == 0);  // Releases below 0.35
        assert(ClassifyDominantCardinalStick(-0.78f, 0.60f, 0) == 3); // Dominant Left
    }

    std::cout << "[PASS] TestWave10ChestGadgetAndCinemaUiPolish" << std::endl;
}

static void TestWave11Mortar1pSingleEyeSniperScopeAndTrenchPeriscope() {
    using namespace bf1vr;
    using bf1::FrostbiteWeaponBridge;

    // 1. Support Mortar Metadata, 1st-Person Kneeling Anchor & Shell-Follow Blink Black-Fade State Machine
    {
        assert(FrostbiteWeaponBridge::IsDeployedMortarMetadata(
            "Gameplay/Gadgets/Support/Mortar/Mortar_Deployed_HE", "", "Mortar HE"));
        assert(FrostbiteWeaponBridge::IsDeployedMortarMetadata(
            "Gameplay/Gadgets/Support/Mortar/Mortar_Deployed_Air", "", "Smoke"));
        assert(!FrostbiteWeaponBridge::IsDeployedMortarMetadata(
            "Gameplay/Vehicles/Stationary/HMG_Vickers", "ID_P_VNAME_VICKERS", "HMG"));

        // Yaw = 0 -> forward is (0, 0, -1), backward is (0, 0, +1) -> kneeling eye at (10, 5 + 0.96, 20 + 0.52)
        const DirectX::XMFLOAT3 basePos(10.0f, 5.0f, 20.0f);
        const DirectX::XMFLOAT3 eye1p = FrostbiteWeaponBridge::ComputeMortar1pKneelingEyePos(basePos, 0.0f);
        assert(FloatNear(eye1p.x, 10.0f, 1e-4f));
        assert(FloatNear(eye1p.y, 5.96f, 1e-4f));
        assert(FloatNear(eye1p.z, 20.52f, 1e-4f));

        FrostbiteWeaponBridge::MortarRuntimeState ms{};
        const DirectX::XMFLOAT3 groundCam(10.0f, 6.45f, 22.10f);

        // Enter mortar on ground -> latched, not in shell cam, blinkFadeAlpha == 0
        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            ms, 0x21C07B8350ULL, true, false, groundCam, basePos, 0.25f, 0.011f);
        assert(ms.latchedAnchor == true);
        assert(ms.inShellCamera == false);
        assert(FloatNear(ms.blinkFadeAlpha, 0.0f, 1e-5f));

        // Traverse mortar azimuth on ground (cam moves slightly along 0.5m arc) -> stays in 1P ground mode
        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            ms, 0x21C07B8350ULL, true, false, DirectX::XMFLOAT3(10.45f, 6.48f, 22.02f), basePos, 0.25f, 0.011f);
        assert(ms.inShellCamera == false);

        // Fire shell -> StaticCamera jumps high along parabolic shell arc -> triggers instant 1.0 blink black-fade
        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            ms, 0x21C07B8350ULL, true, true, DirectX::XMFLOAT3(10.0f, 14.50f, 15.0f), basePos, 0.25f, 0.011f);
        assert(ms.inShellCamera == true);
        assert(FloatNear(ms.blinkFadeAlpha, 1.0f, 1e-5f));

        // During mid-flight (0.50s later), blink fade has smoothly opened back to 0.0 for clear 3D shell tracking
        for (int i = 0; i < 40; ++i) {
            FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
                ms, 0x21C07B8350ULL, true, false, DirectX::XMFLOAT3(10.0f, 38.0f, -20.0f), basePos, 0.25f, 0.015f);
        }
        assert(ms.inShellCamera == true);
        assert(FloatNear(ms.blinkFadeAlpha, 0.0f, 1e-4f));

        // Shell impacts & BF1 pulses 1-tick VeniceFPSCamera (!inDeployedMortar) before returning to ground StaticCamera:
        // Grace window preserves latched mortar anchor AND triggers instant 1.0 return blink fade!
        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            ms, 0, false, false, DirectX::XMFLOAT3{}, DirectX::XMFLOAT3{}, 0.0f, 0.011f);
        assert(ms.latchedAnchor == true);
        assert(ms.inShellCamera == false);
        assert(FloatNear(ms.blinkFadeAlpha, 1.0f, 1e-5f));

        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            ms, 0x21C07B8350ULL, true, false, groundCam, basePos, 0.25f, 0.011f);
        assert(ms.latchedAnchor == true);
        assert(ms.inShellCamera == false);
        assert(FloatNear(ms.baseYawRad, 0.25f, 1e-5f));
    }

    // 2. Infantry Weapon Optics Classification & True Retinal Angular Magnification Formula
    {
        // 2a. Iron Sights (SightType=3) & 1.5x Lens/Optical Reflex (SightType=4) MUST stay on 1:1 physical iron sights
        const auto iron = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 5, "U_SMLE_MkIII", "SMLE MKIII",
            3 /*IronSights*/, 44.0f, false, false, false, false, 0.0f);
        assert(!iron.hasMagnifiedRifleScope && !iron.isTrenchPeriscopeOrBinoculars);

        const auto reflex = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 18, 32, "U_MP18_Optical", "MP 18 Optical",
            4 /*ShortRange*/, 38.0f, false, false, false, false, 0.0f);
        assert(!reflex.hasMagnifiedRifleScope && !reflex.isTrenchPeriscopeOrBinoculars);

        // 2b. Scout Marksman (SightType=5, FOV=14.8266 -> 4.0x) & Sniper (SightType=6, FOV=7.4455 -> 8.0x)
        const auto marksman = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 5, "U_Gew98_Marksman", "Gewehr 98 Marksman",
            5 /*MediumRange*/, 14.8266f, true, false, false, false, 0.0f);
        assert(marksman.hasMagnifiedRifleScope && !marksman.isTrenchPeriscopeOrBinoculars);
        assert(FloatNear(marksman.magnification, 4.0f, 1e-2f));

        const auto sniper = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 5, "U_Gew98_Sniper", "Gewehr 98 Sniper",
            6 /*LongRange*/, 7.4455f, true, true, false, false, 0.0f);
        assert(sniper.hasMagnifiedRifleScope && !sniper.isTrenchPeriscopeOrBinoculars);
        assert(FloatNear(sniper.magnification, 8.0f, 1e-2f));

        // 2c. Trench Periscope (elevated +0.38m prism) vs Binoculars
        const auto peri = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            false, false, false, 28, 0, "U_TrenchPeriscope", "Trench Periscope",
            6, 11.8888f, false, true, true, true, 500.0f);
        assert(!peri.hasMagnifiedRifleScope);
        assert(peri.isTrenchPeriscopeOrBinoculars && peri.isElevatedTrenchPeriscope);
        assert(FloatNear(peri.magnification, 5.0f, 1e-2f));

        const auto binoc = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            false, false, false, 28, 0, "U_Binoculars", "Binoculars",
            6, 11.8888f, false, true, false, true, 500.0f);
        assert(binoc.isTrenchPeriscopeOrBinoculars && !binoc.isElevatedTrenchPeriscope);

        // 2d. Verify exact optical angular magnification identity: tan(eyepieceHalf) / tan(renderHalf) == M
        constexpr float kEyepieceHalf = 0.32f;
        const float renderHalf8x = FrostbiteWeaponBridge::ComputeOpticalScopeRenderHalfAngleRad(kEyepieceHalf, 8.0f);
        assert(FloatNear(std::tan(kEyepieceHalf) / std::tan(renderHalf8x), 8.0f, 1e-4f));

        // 2e. Horizon-leveled optical camera matrix must have zero roll (Right.y == 0)
        const DirectX::XMFLOAT4X4 lensMat = FrostbiteWeaponBridge::BuildHorizonLeveledOpticalCameraMatrix(
            DirectX::XMFLOAT3(1.0f, 2.0f, 3.0f),
            DirectX::XMFLOAT3(0.0f, 0.25f, -0.9682458f),
            0.0f);
        assert(FloatNear(lensMat._12, 0.0f, 1e-5f)); // Right.y == 0 (strictly level horizon!)
    }

    // 3. VRInputMapper Single-Eye Sniper Dominant-Eye Selection & Dual-Channel Trench Periscope Spotting
    {
        VRConfig cfg{};
        // Note: BuildBaseRightWeaponPose applies -45 deg pitch around local +X so physical PICO/Touch grip points level;
        // feed +45 deg around +X so the resulting effective barrel points dead-level along (0, 0, -1).
        const float half45 = 0.39269908f; // 22.5 deg
        const XrQuaternionf levelGripRot{ std::sin(half45), 0.0f, 0.0f, std::cos(half45) };

        const XrPosef hmd{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
        const XrVector3f leftEyePos{ -0.032f, 1.65f, 0.0f };
        const XrVector3f rightEyePos{ +0.032f, 1.65f, 0.0f };

        // 3a. Sniper rifle 2-Handed + Left Trigger -> EyeMask == 2 (Right Eye ONLY!), BreathHold == true;
        //     1-Handed + Left Trigger OR 2-Handed WITHOUT Left Trigger -> EyeMask == 0!
        {
            VRInputMapper mapper;
            VRInputFrameInput in{};
            in.deltaTimeSeconds = 0.011f;
            in.hmdPose = hmd;
            in.hmdPoseValid = true;
            in.hasStereoEyePoses = true;
            in.leftEyeStagePos = leftEyePos;
            in.rightEyeStagePos = rightEyePos;
            in.hasMagnifiedRifleScope = true;
            in.opticalMagnification = 8.0f;
            in.isFirearmEquipped = true;
            in.allowTwoHandedForegrip = true;
            in.rightHandPose = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.032f, 1.595f, -0.18f } } };
            in.rightAimPose  = in.rightHandPose;
            in.leftHandPose  = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.032f, 1.595f, -0.46f } } };

            // 1H + Left Trigger (Left Grip NOT held): EyeMask stays 0!
            in.leftInput.trigger = 0.90f;
            in.leftInput.grip    = 0.0f;
            auto o1hLt = mapper.Update(in, cfg);
            assert(o1hLt.foregrip.isTwoHandedGripping == false);
            assert(o1hLt.infantryOpticalEyeMask == 0u);

            // 2H WITHOUT Left Trigger: EyeMask stays 0 (no proximity auto-trigger)!
            in.leftInput.grip    = 0.90f;
            in.leftInput.trigger = 0.0f;
            auto o2hNoLt = mapper.Update(in, cfg);
            assert(o2hNoLt.foregrip.isTwoHandedGripping == true);
            assert(o2hNoLt.infantryOpticalEyeMask == 0u);

            // Hold 2H + Left Trigger while aligned to Right Eye -> EyeMask == 2 (Right Eye scoped, Left Eye 1:1 open!)
            in.leftInput.trigger = 0.90f;
            auto oRightEye = mapper.Update(in, cfg);
            assert(oRightEye.infantryOpticalEyeMask == 2u);
            assert(oRightEye.dominantAimingEyeIndex == 1u);
            assert(oRightEye.sniperBreathHoldActive == true);
            assert(oRightEye.engineSecondaryUseHeld == false);

            // Move 2H rifle across to Left Eye (-0.032m X) -> switches cleanly to EyeMask == 1 (Left Eye scoped, Right Eye 1:1 open!)
            in.rightHandPose.pose.position.x = -0.032f;
            in.rightAimPose.pose.position.x  = -0.032f;
            in.leftHandPose.pose.position.x  = -0.032f;
            auto oLeftEye = mapper.Update(in, cfg);
            assert(oLeftEye.infantryOpticalEyeMask == 1u);
            assert(oLeftEye.dominantAimingEyeIndex == 0u);

            // Release Left Trigger -> exits scope immediately back to dual-eye 1:1!
            in.leftInput.trigger = 0.0f;
            auto oRelLt = mapper.Update(in, cfg);
            assert(oRelLt.infantryOpticalEyeMask == 0u);
        }

        // 3b. Trench Periscope: NEVER auto-activates on proximity; activates ONLY when Left Trigger OR Right Trigger held;
        //     Right Trigger / Left Trigger / Right Stick Up emit GameplayAction::SpotTarget!
        {
            VRInputMapper mapper;
            VRInputFrameInput in{};
            in.deltaTimeSeconds = 0.05f;
            in.hmdPose = hmd;
            in.hmdPoseValid = true;
            in.isTrenchPeriscopeOrBinoculars = true;
            in.isElevatedTrenchPeriscope = true;
            in.isFirearmEquipped = false;
            in.opticalMagnification = 6.0f;
            // Raised in front of face (dist ~0.22m), NO trigger pressed -> MUST stay 0u!
            in.rightHandPose = { true, true, XrPosef{ levelGripRot, XrVector3f{ 0.0f, 1.60f, -0.21f } } };
            in.rightAimPose  = in.rightHandPose;

            auto oRaisedNoTrig = mapper.Update(in, cfg);
            assert(oRaisedNoTrig.infantryOpticalEyeMask == 0u);

            // Pull Right Trigger -> opens dual-tube periscope (3u) AND emits SpotTarget!
            in.rightInput.trigger = 0.90f;
            auto oTrigSpot = mapper.Update(in, cfg);
            assert(oTrigSpot.infantryOpticalEyeMask == 3u);
            assert(oTrigSpot.HasAction(GameplayAction::SpotTarget));

            // Release Right Trigger -> closes dual-tube periscope (0u); push Right Stick Up -> emits SpotTarget!
            in.rightInput.trigger = 0.0f;
            auto oReleased = mapper.Update(in, cfg);
            assert(oReleased.infantryOpticalEyeMask == 0u);
            in.rightInput.thumbstick.y = 0.85f;
            auto oStickSpot = mapper.Update(in, cfg);
            assert(oStickSpot.HasAction(GameplayAction::SpotTarget));
        }
    }

    std::cout << "[PASS] TestWave11Mortar1pSingleEyeSniperScopeAndTrenchPeriscope" << std::endl;
}

static void TestWave11_1MortarOrbitAllClassOpticsFlareExclusionAndFloatingPeriscope() {
    using namespace bf1vr;
    using bf1::FrostbiteWeaponBridge;

    // 1. Mortar 360-degree ground orbit MUST NOT false-trigger 3rd-person shell camera AND MUST orbit 1P yaw & eye pos live!
    {
        FrostbiteWeaponBridge::MortarRuntimeState ms{};
        const DirectX::XMFLOAT3 basePos(100.0f, 20.0f, -50.0f);
        constexpr float kOrbitRadius = 2.75f; // BF1 vanilla ground mortar 3P camera orbit radius
        constexpr float kGroundCamH  = 1.52f;

        // Sweep full 360 degrees (-pi .. +pi) around mortar base!
        // At 180 degrees, horizontal distance from initialGroundCamPos reaches 2 * 2.75m = 5.50m (> old buggy 2.40m threshold!).
        for (int step = 0; step <= 36; ++step) {
            const float yaw = -3.14159265f + (6.28318530f * static_cast<float>(step) / 36.0f);
            const DirectX::XMFLOAT3 camPos(
                basePos.x + std::sin(yaw) * kOrbitRadius,
                basePos.y + kGroundCamH,
                basePos.z + std::cos(yaw) * kOrbitRadius);
            FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
                ms, 0x20BE32B540ULL, true, false, camPos, basePos, yaw, 0.011f, false);
            assert(ms.inShellCamera == false);
            assert(FloatNear(ms.baseYawRad, yaw, 1e-5f));

            const DirectX::XMFLOAT3 eye1p = FrostbiteWeaponBridge::ComputeMortar1pKneelingEyePos(basePos, ms.baseYawRad);
            assert(FloatNear(eye1p.x, basePos.x + std::sin(yaw) * 0.52f, 1e-4f));
            assert(FloatNear(eye1p.y, basePos.y + 0.96f, 1e-4f));
            assert(FloatNear(eye1p.z, basePos.z + std::cos(yaw) * 0.52f, 1e-4f));
        }

        // Firing a shell and climbing to aerial apex (dby = +5.2m) transitions cleanly into shell camera + iris blink
        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            ms, 0x20BE32B540ULL, true, true,
            DirectX::XMFLOAT3(basePos.x, basePos.y + 5.20f, basePos.z - 6.0f),
            basePos, 0.50f, 0.011f, false);
        assert(ms.inShellCamera == true);
        assert(FloatNear(ms.blinkFadeAlpha, 1.0f, 1e-5f));
    }

    // 2. All-Class Tube Scopes vs Scout Iron-Sight Rifles vs Medic Optical vs Scout Flare Gun Exclusion
    {
        // 2a. Scout iron-sight bolt-action rifle (SightType=0 on base SWD, EnableBreathControl=true, real BF1 iron-sight fov=45.2 / 29.18 deg, UseWeaponMeshZoom1p=true)
        //     MUST NOT trigger single-eye scope!
        const auto scoutIronNoSuffix = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 5, "Weapons/SMLE/U_SMLE", "SMLE MKIII",
            0, 45.2f, /*enableBreathControl=*/true, /*fadeToBlack=*/false, false, false, 0.0f, /*useWeaponMeshZoom1p=*/true);
        assert(!scoutIronNoSuffix.hasMagnifiedRifleScope && !scoutIronNoSuffix.isTrenchPeriscopeOrBinoculars);

        const auto scoutIron2xNoSuffix = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 5, "Weapons/SMLE/U_SMLE", "SMLE MKIII",
            0, 29.18f, /*enableBreathControl=*/true, /*fadeToBlack=*/false, false, false, 0.0f, /*useWeaponMeshZoom1p=*/true);
        assert(!scoutIron2xNoSuffix.hasMagnifiedRifleScope && !scoutIron2xNoSuffix.isTrenchPeriscopeOrBinoculars);

        const auto scoutInfantry = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 5, "Weapons/SMLE/U_SMLE_Infantry", "SMLE MKIII",
            3, 29.18f, true, false, false, false, 0.0f, true);
        assert(!scoutInfantry.hasMagnifiedRifleScope);

        // 2b. Medic Marksman / Sniper & Support Telescopic / Suppressive MUST trigger single-eye tube scope at exact BF1 magnification!
        const auto medicSniper = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 21, 10, "Weapons/Mondragon/U_Mondragon_Sniper", "Mondragon",
            6 /*LongRange*/, 14.8266f /*4.0x*/, true, true, false, false, 0.0f, false);
        assert(medicSniper.hasMagnifiedRifleScope);
        assert(FloatNear(medicSniper.magnification, 4.0f, 1e-2f));

        const auto medicOptical = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 21, 10, "Weapons/Mondragon/U_Mondragon_Optical", "Mondragon",
            4 /*ShortRange*/, 29.18f /*2.0x*/, false, false, false, false, 0.0f, true);
        assert(!medicOptical.hasMagnifiedRifleScope); // Optical reflex lens stays bare-eye 1:1!

        const auto supportTelescopic = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 19, 30, "Weapons/BenetMercie/U_BenetMercie_Telescopic", "M1909 Benet-Mercie",
            5 /*MediumRange*/, 16.923f /*3.5x*/, true, true, false, false, 0.0f, false);
        assert(supportTelescopic.hasMagnifiedRifleScope);
        assert(FloatNear(supportTelescopic.magnification, 3.5f, 2e-2f));

        const auto sniper10x = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 5, "Weapons/M1903/U_M1903_Sniper", "M1903",
            6 /*LongRange*/, 5.9592f /*10.0x*/, true, true, false, false, 0.0f, false);
        assert(sniper10x.hasMagnifiedRifleScope);
        assert(FloatNear(sniper10x.magnification, 10.0f, 2e-2f));

        // 2c. Scout Flare Gun (even with empty name or "U_FlareGun_Spot", non-firearm gadget, maxRangeMeterDist=100, fov=30)
        //     MUST NEVER be classified as Trench Periscope or Binoculars!
        const auto flareNamed = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            false, true, false, 28, 1, "Weapons/Gadgets/FlareGun/U_FlareGun_Spot", "FlareGun",
            0, 30.0f, false, false, false, true, 100.0f, true);
        assert(!flareNamed.isTrenchPeriscopeOrBinoculars && !flareNamed.hasMagnifiedRifleScope);

        const auto flareUnnamedFallback = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            false, false, false, 28, 0, "", "",
            0, 30.0f, false, false, /*allowPeekOverCover=*/false, /*useDetailedRangeQuery=*/true, 100.0f, true);
        assert(!flareUnnamedFallback.isTrenchPeriscopeOrBinoculars && !flareUnnamedFallback.hasMagnifiedRifleScope);
    }

    // 3. Trench Periscope Upright Hand Angle & Side-by-Side Two-Hand Foregrip Suppression
    {
        VRConfig cfg{};
        VRInputMapper mapper;
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.016f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
        in.hmdPoseValid = true;
        in.isTrenchPeriscopeOrBinoculars = true;
        in.isElevatedTrenchPeriscope = true;
        in.isFirearmEquipped = false;
        in.allowTwoHandedForegrip = true; // caller may leave true; mapper must suppress rifle foregrip for periscope!
        in.opticalMagnification = 5.0f;

        // Natural pistol/handgun grip (+45 deg around +X with 0.0 deg extra pitch on top of -45 deg barrel pitch)
        // produces dead-level horizontal forward (0, 0, -1) on periscope, keeping masts vertical & wrist untwisted!
        const float half45 = 0.39269908f; // 22.5 deg
        const XrQuaternionf naturalGripRot{ std::sin(half45), 0.0f, 0.0f, std::cos(half45) };
        in.rightHandPose = { true, true, XrPosef{ naturalGripRot, XrVector3f{ +0.06f, 1.48f, -0.22f } } };
        in.rightAimPose  = in.rightHandPose;
        // Side-by-side left hand holding left handle of periscope with Left Grip pressed:
        in.leftHandPose  = { true, true, XrPosef{ naturalGripRot, XrVector3f{ -0.06f, 1.48f, -0.22f } } };
        in.leftInput.grip = 0.90f;

        auto outNoTrig = mapper.Update(in, cfg);
        assert(outNoTrig.infantryOpticalEyeMask == 0u); // Wave 11.3: zero proximity auto-open without trigger!
        assert(outNoTrig.foregrip.isTwoHandedGripping == false);
        in.leftInput.trigger = 0.90f;
        auto out = mapper.Update(in, cfg);
        assert(out.infantryOpticalEyeMask == 3u);
        assert(out.foregrip.isTwoHandedGripping == false); // MUST NOT snap side-by-side hands into 90-deg sideways rifle foregrip!
        // Verify effective right weapon forward points horizontally forward (-Z), NOT pitched into sky or ground!
        const DirectX::XMMATRIX m = math::PoseToMatrix(out.effectiveRightWeaponPose);
        DirectX::XMFLOAT4X4 mf{};
        DirectX::XMStoreFloat4x4(&mf, m);
        const float fwdY = -mf._32;
        const float fwdZ = -mf._33;
        assert(std::fabs(fwdY) < 0.02f && fwdZ < -0.995f);
    }

    std::cout << "[PASS] TestWave11_1MortarOrbitAllClassOpticsFlareExclusionAndFloatingPeriscope" << std::endl;
}

static std::string LoadSourceFileRelative(const char* relFromRoot) {
    static const char* kPrefixes[] = { "", "../", "../../", "../../../", "../../../../" };
    for (const char* pfx : kPrefixes) {
        std::ifstream ifs(std::string(pfx) + relFromRoot, std::ios::binary);
        if (ifs.is_open()) {
            std::ostringstream oss;
            oss << ifs.rdbuf();
            return oss.str();
        }
    }
    return {};
}

static std::string ExtractRawHlslSymbol(const std::string& cppSrc, const char* symbolName) {
    const std::string key = std::string(symbolName) + " = R\"(";
    const size_t pos = cppSrc.find(key);
    if (pos == std::string::npos) return {};
    const size_t start = pos + key.size();
    const size_t end = cppSrc.find(")\";", start);
    if (end == std::string::npos) return {};
    return cppSrc.substr(start, end - start);
}

static void VerifyStrictHlslCompile(
    const std::string& hlslSrc,
    const char* debugName,
    const char* entryPoint,
    const char* targetProfile)
{
    assert(!hlslSrc.empty());
    Microsoft::WRL::ComPtr<ID3DBlob> codeBlob;
    Microsoft::WRL::ComPtr<ID3DBlob> errBlob;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    const HRESULT hr = D3DCompile(
        hlslSrc.data(),
        hlslSrc.size(),
        debugName,
        nullptr,
        nullptr,
        entryPoint,
        targetProfile,
        flags,
        0,
        &codeBlob,
        &errBlob);
    if (FAILED(hr)) {
        if (errBlob && errBlob->GetBufferPointer()) {
            std::cerr << "[HLSL FAIL] " << debugName << ":" << entryPoint
                      << " -> " << static_cast<const char*>(errBlob->GetBufferPointer()) << std::endl;
        }
    }
    assert(hr == S_OK);
    assert(errBlob == nullptr || errBlob->GetBufferSize() == 0);
    assert(codeBlob != nullptr && codeBlob->GetBufferSize() > 0);
    std::cout << "  [HLSL OK] " << debugName << "::" << entryPoint << " (" << targetProfile
              << ") hr=0x0 (" << codeBlob->GetBufferSize() << " B)" << std::endl;
}

static void TestWave11_2AllClassOpticsEdgePeriscopeLowLeftMortarMapAndStrictShaders() {
    using namespace bf1vr;
    using bf1::FrostbiteWeaponBridge;

    // 1. All-Class Tube-Scope Classification (Frostbite internal _Wep_Scope / _Wep_Suppression / _Telescopic /
    //    _Marksman / _Sniper / _Patrol / <=22.8 deg physical FOV) vs Bare-Eye Exclusions vs Trench Periscope
    {
        // 1a. Real live-telemetry Frostbite unlock paths where base SightType=0 and FOV comes from WeaponZoomLevelModifier
        const auto m1917Suppressive = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 19, 250,
            "Xpack3/Gameplay/Weapons/BrowningM1917/U_BrowningM1917_Wep_Suppression", "M1917 MG",
            0, 10.0f, false, false, false, false, 0.0f, true);
        assert(m1917Suppressive.hasMagnifiedRifleScope && !m1917Suppressive.isTrenchPeriscopeOrBinoculars);
        assert(FloatNear(m1917Suppressive.magnification, FrostbiteWeaponBridge::ComputeFrostbiteTangentMagnification(10.0f), 1e-3f));

        const auto howellSniper = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 21, 21,
            "XPack4/Gameplay/Weapons/BSAHowellM1916/U_BSAHowellM1916_Wep_Scope", "Howell Automatic",
            0, 11.5f, false, false, false, false, 0.0f, true);
        assert(howellSniper.hasMagnifiedRifleScope && !howellSniper.isTrenchPeriscopeOrBinoculars);
        assert(FloatNear(howellSniper.magnification, FrostbiteWeaponBridge::ComputeFrostbiteTangentMagnification(11.5f), 1e-3f));

        const auto mosinMarksman = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 5,
            "XPack2/Gameplay/Weapons/MosinNagant1891/U_MosinNagant1891_Wep_Scope", "Mosin-Nagant M91",
            0, 8.0f, false, false, false, false, 0.0f, true);
        assert(mosinMarksman.hasMagnifiedRifleScope && !mosinMarksman.isTrenchPeriscopeOrBinoculars);
        assert(FloatNear(mosinMarksman.magnification, FrostbiteWeaponBridge::ComputeFrostbiteTangentMagnification(8.0f), 1e-3f));

        const auto patrolCarbineScope = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 20, 6,
            "XPack3/Gameplay/Weapons/Carcano1891/U_Carcano1891_Patrol", "Carcano M91",
            0, 16.92f, false, false, false, false, 0.0f, true);
        assert(patrolCarbineScope.hasMagnifiedRifleScope);

        const auto telescopicLmg = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 19, 47,
            "Gameplay/Weapons/LewisGun/U_LewisGun_Telescopic", "Lewis Gun",
            0, 16.92f, false, false, false, false, 0.0f, true);
        assert(telescopicLmg.hasMagnifiedRifleScope);

        // Physical FOV <= 22.8 deg rule even when unlock name carries no suffix and SightType==0
        const auto lowFovTubeScope = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 21, 10,
            "Gameplay/Weapons/Custom/U_SelfLoadingRifle", "SLR",
            0, 22.5f, false, false, false, false, 0.0f, true);
        assert(lowFovTubeScope.hasMagnifiedRifleScope);

        // 1b. Bare-eye iron / reflex / carbine / lens / shotgun / slug / pistol / flare exclusions
        const char* bareEyeAssets[] = {
            "Gameplay/Weapons/SMLE/U_SMLE_Infantry",
            "Gameplay/Weapons/CeiRigotti/U_CeiRigotti_Factory",
            "Gameplay/Weapons/Mondragon/U_Mondragon_Optical",
            "Gameplay/Weapons/M1907/U_M1907_Lens",
            "Gameplay/Weapons/SMLE/U_SMLE_Carbine",
            "Gameplay/Weapons/Model10/U_Model10_Slug",
        };
        for (const char* asset : bareEyeAssets) {
            // Even at 2.5x Optical minimum FOV (23.53 deg) or Slug (22.0 deg), nameForcesIronOrReflex keeps 1:1 bare-eye aim!
            const auto c = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
                true, false, false, 18, 10, asset, "BareEyeWeapon",
                0, 22.0f, false, false, false, false, 0.0f, true);
            assert(!c.hasMagnifiedRifleScope && !c.isTrenchPeriscopeOrBinoculars);
        }

        // Multi-pellet buckshot shotgun never enters rifle scope even if synthetic FOV <= 22.8
        const auto buckshot = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, /*isMultiPelletShotgun=*/true, 17, 6,
            "Gameplay/Weapons/Model10/U_Model10", "Model 10-A",
            0, 20.0f, false, false, false, false, 0.0f, true);
        assert(!buckshot.hasMagnifiedRifleScope && !buckshot.isTrenchPeriscopeOrBinoculars);

        // Parabellum LMG iron sights (fov=45.2), M1911 1H pistol (fov=45.2), Flare Gun (fov=42.0)
        const auto parabellumIron = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 19, 100,
            "XPack2/Gameplay/Weapons/ParabellumLMG/U_ParabellumLMG", "Parabellum MG14/17",
            0, 45.2f, false, false, false, false, 0.0f, true);
        assert(!parabellumIron.hasMagnifiedRifleScope && !parabellumIron.isTrenchPeriscopeOrBinoculars);

        const auto m1911 = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, /*isOneHandedWeapon=*/true, false, 16, 8,
            "Gameplay/Weapons/M1911/U_M1911", "M1911",
            0, 45.2f, false, false, false, false, 0.0f, true);
        assert(!m1911.hasMagnifiedRifleScope && !m1911.isTrenchPeriscopeOrBinoculars);

        const auto flareGun = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            false, true, false, 28, 1,
            "Gameplay/Gadgets/FlareGun/U_FlareGun", "Flare Gun - Spot",
            0, 42.0f, false, false, false, true, 100.0f, true);
        assert(!flareGun.hasMagnifiedRifleScope && !flareGun.isTrenchPeriscopeOrBinoculars);

        // 1c. Trench Periscope (U_TrPeriscope, fov=17.0 deg -> ~3.48x)
        const auto trPeriscope = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            false, true, false, 28, 0,
            "Gameplay/Gadgets/TrenchPeriscope/U_TrPeriscope", "Trench Periscope",
            0, 17.0f, false, true, true, true, 500.0f, false);
        assert(trPeriscope.isTrenchPeriscopeOrBinoculars && trPeriscope.isElevatedTrenchPeriscope);
        assert(!trPeriscope.hasMagnifiedRifleScope);
        assert(FloatNear(trPeriscope.magnification, FrostbiteWeaponBridge::ComputeFrostbiteTangentMagnification(17.0f), 1e-3f));

        // 1d. Wave 11.3 Pure Trigger-Gated 2-Handed Scoped Rifle/LMG Activation:
        //     2H raised to eye WITHOUT Left Trigger stays 0u; pressing Left Trigger while 2H engages 2u; releasing Left Grip or Left Trigger exits!
        {
            VRConfig cfg{};
            VRInputMapper mapper;
            const float half45 = 0.39269908f;
            const XrQuaternionf levelGripRot{ std::sin(half45), 0.0f, 0.0f, std::cos(half45) };

            VRInputFrameInput in{};
            in.deltaTimeSeconds = 0.011f;
            in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
            in.hmdPoseValid = true;
            in.hasStereoEyePoses = true;
            in.leftEyeStagePos  = XrVector3f{ -0.032f, 1.65f, 0.0f };
            in.rightEyeStagePos = XrVector3f{ +0.032f, 1.65f, 0.0f };
            in.hasMagnifiedRifleScope = true;
            in.opticalMagnification = 5.0f;
            in.isFirearmEquipped = true;
            in.allowTwoHandedForegrip = true;
            in.rightHandPose = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.032f, 1.562f, -0.20f } } };
            in.rightAimPose  = in.rightHandPose;
            in.leftHandPose  = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.032f, 1.562f, -0.48f } } };
            in.leftInput.grip = 0.90f;    // Holding foregrip 2-handed
            in.leftInput.trigger = 0.0f;  // Left Trigger NOT pressed

            auto o2hNoTrigger = mapper.Update(in, cfg);
            assert(o2hNoTrigger.foregrip.isTwoHandedGripping == true);
            assert(o2hNoTrigger.infantryOpticalEyeMask == 0u);

            in.leftInput.trigger = 0.90f; // Press Left Trigger while 2H gripping -> engages Right Eye scope!
            auto o2hTrigger = mapper.Update(in, cfg);
            assert(o2hTrigger.infantryOpticalEyeMask == 2u);

            // Releasing Left Grip while keeping Left Trigger held exits scope immediately (1H cannot open weapon scope!)
            in.leftInput.grip = 0.0f;
            auto o1hTrigger = mapper.Update(in, cfg);
            assert(o1hTrigger.foregrip.isTwoHandedGripping == false);
            assert(o1hTrigger.infantryOpticalEyeMask == 0u);
        }
    }

    // 2. Wide Edge-Framed Periscope Eyepiece (0.72 rad) -> Exact Magnification Preservation & Natural Pistol Grip
    {
        assert(bf1::kPeriscopeEyepieceHalfAngleRad >= render::VRGamePresenter::kOpticalEyepieceMinHalfAngleRad);
        assert(bf1::kPeriscopeEyepieceHalfAngleRad <= render::VRGamePresenter::kOpticalEyepieceMaxHalfAngleRad);
        assert(bf1::kRifleScopeEyepieceHalfAngleRad >= render::VRGamePresenter::kOpticalEyepieceMinHalfAngleRad);
        assert(bf1::kRifleScopeEyepieceHalfAngleRad <= render::VRGamePresenter::kOpticalEyepieceMaxHalfAngleRad);
        assert(bf1::kPeriscopeEyepieceHalfAngleRad > 0.65f); // Wide edge-framed dual-tube binocular window

        const float mags[] = { 2.5f, 3.48f, 4.0f, 5.0f, 6.0f, 8.0f, 10.0f };
        for (float M : mags) {
            const float renderHalfPeri = FrostbiteWeaponBridge::ComputeOpticalScopeRenderHalfAngleRad(
                bf1::kPeriscopeEyepieceHalfAngleRad, M);
            // Must fit inside FrostbiteGameRendererHook::InjectSingleEyeIntoViewInfo's [0.015, 0.75] safety clamp!
            assert(renderHalfPeri >= 0.015f && renderHalfPeri <= 0.75f);
            // Exact retinal angular magnification identity: tan(eyepieceHalf) / tan(renderHalf) == M
            assert(FloatNear(std::tan(bf1::kPeriscopeEyepieceHalfAngleRad) / std::tan(renderHalfPeri), M, 1e-4f));

            const float renderHalfRifle = FrostbiteWeaponBridge::ComputeOpticalScopeRenderHalfAngleRad(
                bf1::kRifleScopeEyepieceHalfAngleRad, M);
            assert(renderHalfRifle >= 0.015f && renderHalfRifle <= 0.75f);
            assert(FloatNear(std::tan(bf1::kRifleScopeEyepieceHalfAngleRad) / std::tan(renderHalfRifle), M, 1e-4f));
        }

        // Dual-tube binocular figure-8 aperture (centers at +/-0.21, radius 0.79 -> max |e.x| == 1.00)
        // mapped via scopeUv = 0.5 +/- 0.5 * e stays strictly inside [0.0, 1.0] with zero saturate() smearing!
        constexpr float kBarrelCx = 0.21f;
        constexpr float kBarrelR  = 0.79f;
        const float maxEx = kBarrelCx + kBarrelR;
        assert(FloatNear(maxEx, 1.0f, 1e-6f));
        const float minScopeU = 0.5f - 0.5f * maxEx;
        const float maxScopeU = 0.5f + 0.5f * maxEx;
        assert(minScopeU >= -1e-6f && maxScopeU <= 1.0f + 1e-6f);

        // Periscope NEVER activates without trigger (whether in front of face or behind RightShoulder),
        // and activates cleanly on EITHER Left Trigger OR Right Trigger!
        VRConfig cfg{};
        VRInputMapper mapper;
        const float half45 = 0.39269908f;
        const XrQuaternionf naturalGripRot{ std::sin(half45), 0.0f, 0.0f, std::cos(half45) };
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.016f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
        in.hmdPoseValid = true;
        in.isTrenchPeriscopeOrBinoculars = true;
        in.isElevatedTrenchPeriscope = true;
        in.isFirearmEquipped = false;
        in.rightHandPose = { true, true, XrPosef{ naturalGripRot, XrVector3f{ +0.04f, 1.41f, -0.24f } } };
        in.rightAimPose  = in.rightHandPose;
        assert(mapper.Update(in, cfg).infantryOpticalEyeMask == 0u);

        in.leftInput.trigger = 0.90f;
        assert(mapper.Update(in, cfg).infantryOpticalEyeMask == 3u);
        in.leftInput.trigger = 0.0f;
        assert(mapper.Update(in, cfg).infantryOpticalEyeMask == 0u);

        in.rightInput.trigger = 0.90f;
        assert(mapper.Update(in, cfg).infantryOpticalEyeMask == 3u);
        in.rightInput.trigger = 0.0f;
        assert(mapper.Update(in, cfg).infantryOpticalEyeMask == 0u);
    }

    // 3. Low-Left Slanted Mortar Tactical Map Placement, Exact Inner Circular UV Bounds & Outer-Top HUD Separation
    {
        using render::VRGamePresenter;
        using render::VRHudOverlay;

        const float testYaws[] = { 0.0f, 1.15f, -2.30f };
        for (float yaw : testYaws) {
            const DirectX::XMFLOAT3 eyeW(12.0f, 6.00f, -18.0f);
            const DirectX::XMFLOAT2 fwdXZ(-std::sin(yaw), -std::cos(yaw));
            const DirectX::XMFLOAT2 rightXZ(-fwdXZ.y, fwdXZ.x);

            DirectX::XMFLOAT3 boardCenterW{};
            const DirectX::XMMATRIX boardToWorld = VRGamePresenter::ComputeMortarMapBoardToWorld(eyeW, fwdXZ, &boardCenterW);

            // Verify low-left placement relative to mortar kneeling eye: forward > 0.40m, left (< 0 along rightXZ), down ~0.42m
            const float dx = boardCenterW.x - eyeW.x;
            const float dy = boardCenterW.y - eyeW.y;
            const float dz = boardCenterW.z - eyeW.z;
            const float projFwd   = dx * fwdXZ.x + dz * fwdXZ.y;
            const float projRight = dx * rightXZ.x + dz * rightXZ.y;
            const float horizDist = std::sqrt(dx * dx + dz * dz);
            const float downPitchDeg = std::atan2(-dy, horizDist) * (180.0f / 3.14159265f);

            assert(FloatNear(projFwd, VRGamePresenter::kMortarMapForwardOffsetMeters, 1e-4f));
            assert(FloatNear(projRight, -VRGamePresenter::kMortarMapLeftOffsetMeters, 1e-4f)); // Strictly on LEFT side!
            assert(FloatNear(dy, -VRGamePresenter::kMortarMapDownOffsetMeters, 1e-4f));
            assert(downPitchDeg >= 35.0f && downPitchDeg <= 40.0f); // ~36.8 deg comfortable downward gaze!

            // Verify tilted disc normal (+Z local) faces upward and squarely toward the player's eye (dot > 0.94)
            const DirectX::XMVECTOR normalW = DirectX::XMVector3Normalize(
                DirectX::XMVector4Transform(DirectX::XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f), boardToWorld));
            const DirectX::XMVECTOR toEyeDir = DirectX::XMVector3Normalize(
                DirectX::XMVectorSet(eyeW.x - boardCenterW.x, eyeW.y - boardCenterW.y, eyeW.z - boardCenterW.z, 0.0f));
            const float facingDot = DirectX::XMVectorGetX(DirectX::XMVector3Dot(normalW, toEyeDir));
            assert(DirectX::XMVectorGetY(normalW) > 0.78f); // sin(55 deg) = 0.81915
            assert(facingDot > 0.94f);

            // Verify HE / SMOKE HUD card anchor sits strictly outside & above the 0.220m outer top brass rim
            assert(VRGamePresenter::kMortarHudCardLocalOffsetY >= VRGamePresenter::kMortarMapHalfExtentMeters + 0.080f);
            const DirectX::XMVECTOR topRimW = DirectX::XMVector4Transform(
                DirectX::XMVectorSet(0.0f, VRGamePresenter::kMortarMapHalfExtentMeters, 0.0f, 1.0f), boardToWorld);
            const DirectX::XMVECTOR hudCardW = DirectX::XMVector4Transform(
                DirectX::XMVectorSet(0.0f, VRGamePresenter::kMortarHudCardLocalOffsetY, VRGamePresenter::kMortarHudCardLocalOffsetZ, 1.0f),
                boardToWorld);
            assert(DirectX::XMVectorGetY(hudCardW) > DirectX::XMVectorGetY(topRimW) + 0.04f);
        }

        // Verify Mortar Map UV cutout at 1920x1080 (16:9) and 4232x4232 (1:1 SteamVR per-eye)
        const UINT testRes[][2] = { { 1920u, 1080u }, { 2560u, 1440u }, { 4232u, 4232u } };
        for (const auto& wh : testRes) {
            const DirectX::XMFLOAT4 uv = VRGamePresenter::ComputeMortarMapUvScaleOffset(wh[0], wh[1]);
            assert(uv.x > 0.08f && uv.y > 0.08f);
            assert(uv.z >= 0.0f && uv.w >= 0.0f);
            assert(uv.z + uv.x <= 1.0f + 1e-6f);
            assert(uv.w + uv.y <= 1.0f + 1e-6f);
            // Square pixel cutout so circular minimap has 1:1 aspect ratio even on 4232x4232 1:1 targets
            assert(FloatNear(uv.x * static_cast<float>(wh[0]), uv.y * static_cast<float>(wh[1]), 1e-2f));
        }

        // Verify enlarged aerial mortar shell-cam view radius (0.265 / 0.365) & lowered periscope rangefinder Y
        assert(FloatNear(VRHudOverlay::kMortarShellCamInnerRadius, 0.265f, 1e-5f));
        assert(FloatNear(VRHudOverlay::kMortarShellCamOuterRadius, 0.365f, 1e-5f));
        assert(VRHudOverlay::kPeriscopeRangefinderCenterTanY <= -0.24f && VRHudOverlay::kPeriscopeRangefinderCenterTanY >= -0.32f);
    }

    // 4. Runtime D3DCompile Verification (D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3)
    //    across every HLSL shader in VRGamePresenter.cpp and VRHudOverlay.cpp
    {
        const std::string presenterSrc = LoadSourceFileRelative("src/render/VRGamePresenter.cpp");
        const std::string hudSrc       = LoadSourceFileRelative("src/render/VRHudOverlay.cpp");
        assert(!presenterSrc.empty() && !hudSrc.empty());

        const std::string screenHlsl   = ExtractRawHlslSymbol(presenterSrc, "g_screenShaderHLSL");
        const std::string colorHlsl    = ExtractRawHlslSymbol(presenterSrc, "g_colorShaderHLSL");
        const std::string hud3dHlsl    = ExtractRawHlslSymbol(hudSrc,       "g_hud3DShaderHLSL");
        const std::string vignetteHlsl = ExtractRawHlslSymbol(hudSrc,       "g_vignetteShaderHLSL");

        VerifyStrictHlslCompile(screenHlsl,   "VRGamePresenter::g_screenShaderHLSL",   "VSMain", "vs_5_0");
        VerifyStrictHlslCompile(screenHlsl,   "VRGamePresenter::g_screenShaderHLSL",   "PSMain", "ps_5_0");
        VerifyStrictHlslCompile(colorHlsl,    "VRGamePresenter::g_colorShaderHLSL",    "VSMain", "vs_5_0");
        VerifyStrictHlslCompile(colorHlsl,    "VRGamePresenter::g_colorShaderHLSL",    "PSMain", "ps_5_0");
        VerifyStrictHlslCompile(hud3dHlsl,    "VRHudOverlay::g_hud3DShaderHLSL",       "VSMain", "vs_5_0");
        VerifyStrictHlslCompile(hud3dHlsl,    "VRHudOverlay::g_hud3DShaderHLSL",       "PSMain", "ps_5_0");
        VerifyStrictHlslCompile(vignetteHlsl, "VRHudOverlay::g_vignetteShaderHLSL",    "VSMain", "vs_5_0");
        VerifyStrictHlslCompile(vignetteHlsl, "VRHudOverlay::g_vignetteShaderHLSL",    "PSMain", "ps_5_0");
    }

    std::cout << "[PASS] TestWave11_2AllClassOpticsEdgePeriscopeLowLeftMortarMapAndStrictShaders" << std::endl;
}

static void TestWave11_3FullMortarMapTriggerOpticsForegroundCullAndPeriscopeYaw180() {
    using namespace bf1vr;
    using bf1::FrostbiteWeaponBridge;
    using render::VRGamePresenter;

    // 1. Exact DICE MPSoldierHudWidget 512x512 Mortar Minimap UV Cutout ([50..562] x [50..562], center=(306, 306), radius=256)
    {
        const UINT testRes[][2] = { { 1920u, 1080u }, { 2560u, 1440u }, { 4232u, 4232u } };
        for (const auto& wh : testRes) {
            const float W = static_cast<float>(wh[0]);
            const float H = static_cast<float>(wh[1]);
            const float uiScale = (std::min)(W / 1920.0f, H / 1080.0f);
            const DirectX::XMFLOAT4 uv = VRGamePresenter::ComputeMortarMapUvScaleOffset(wh[0], wh[1]);

            // Center rawUv=(0.5, 0.5) MUST land dead-on virtual BFUI pixel (306.0, 306.0) from bottom-left!
            const float centerU = uv.z + 0.5f * uv.x;
            const float centerV = uv.w + 0.5f * uv.y;
            const float centerVirtX = (centerU * W) / uiScale;
            const float centerVirtBottomY = ((1.0f - centerV) * H) / uiScale;
            assert(FloatNear(centerVirtX, 306.0f, 1e-2f));
            assert(FloatNear(centerVirtBottomY, 306.0f, 1e-2f));

            // Inner brass bezel r = 0.948 MUST span >= 512.0 virtual px (>= 256.0 radius) in BOTH X and Y
            // (verifies 1920x1080 mapDv = 544/1080 = 0.5037 is NOT squashed by any 0.48 clamp!)
            const float innerSpanVirtX = (0.948f * uv.x * W) / uiScale;
            const float innerSpanVirtY = (0.948f * uv.y * H) / uiScale;
            assert(FloatNear(innerSpanVirtX, innerSpanVirtY, 1e-2f));
            assert(innerSpanVirtX >= 512.0f && innerSpanVirtX <= 520.0f);
        }

        // Enlarged 0.50m diameter board + outer-top HUD card separation (+8.5cm clear of rim)
        assert(FloatNear(VRGamePresenter::kMortarMapHalfExtentMeters, 0.25f, 1e-5f));
        assert(FloatNear(VRGamePresenter::kMortarHudCardLocalOffsetY - VRGamePresenter::kMortarMapHalfExtentMeters, 0.085f, 1e-4f));
    }

    // 2. U_TrPeriscope 180-Degree Local +Y Visual Matrix Flip (det == +1, +Y vertical preserved, eyepieces face player)
    {
        // Standard Frostbite firearm matrix facing North (-Z in OpenXR -> row2=(0,0,-1), row0=(-1,0,0), row1=(0,1,0))
        DirectX::XMFLOAT4X4 fbFirearm{};
        fbFirearm._11 = -1.0f; fbFirearm._12 = 0.0f; fbFirearm._13 =  0.0f; fbFirearm._14 = 0.0f;
        fbFirearm._21 =  0.0f; fbFirearm._22 = 1.0f; fbFirearm._23 =  0.0f; fbFirearm._24 = 0.0f;
        fbFirearm._31 =  0.0f; fbFirearm._32 = 0.0f; fbFirearm._33 = -1.0f; fbFirearm._34 = 0.0f;
        fbFirearm._41 =  1.2f; fbFirearm._42 = 1.5f; fbFirearm._43 = -0.3f; fbFirearm._44 = 0.0f;

        const DirectX::XMFLOAT4X4 fbPeri = FrostbiteWeaponBridge::FlipFrostbiteWeaponMatrixYaw180(fbFirearm);
        // row0 and row2 flip 180 deg around +Y; row1 (+Up) and row3 (translation) stay identical!
        assert(FloatNear(fbPeri._11, +1.0f, 1e-6f) && FloatNear(fbPeri._12, 0.0f, 1e-6f) && FloatNear(fbPeri._13, 0.0f, 1e-6f));
        assert(FloatNear(fbPeri._21,  0.0f, 1e-6f) && FloatNear(fbPeri._22, 1.0f, 1e-6f) && FloatNear(fbPeri._23, 0.0f, 1e-6f));
        assert(FloatNear(fbPeri._31,  0.0f, 1e-6f) && FloatNear(fbPeri._32, 0.0f, 1e-6f) && FloatNear(fbPeri._33, +1.0f, 1e-6f));
        assert(FloatNear(fbPeri._41,  1.2f, 1e-6f) && FloatNear(fbPeri._42, 1.5f, 1e-6f) && FloatNear(fbPeri._43, -0.3f, 1e-6f));

        // Right-handed orthonormal determinant det(3x3) == +1.0 (zero mirror inversion on 1P sleeve/glove normals!)
        const float det =
            fbPeri._11 * (fbPeri._22 * fbPeri._33 - fbPeri._23 * fbPeri._32) -
            fbPeri._12 * (fbPeri._21 * fbPeri._33 - fbPeri._23 * fbPeri._31) +
            fbPeri._13 * (fbPeri._21 * fbPeri._32 - fbPeri._22 * fbPeri._31);
        assert(FloatNear(det, 1.0f, 1e-5f));
    }

    // 3. Pure Trigger-Gated Scope & Lowered-Weapon Hold + True ZoomLevelData::FieldOfView Magnifications + Pass 1P Hide Toggle
    {
        VRConfig cfg{};
        VRInputMapper mapper;
        const float half45 = 0.39269908f;
        const XrQuaternionf levelGripRot{ std::sin(half45), 0.0f, 0.0f, std::cos(half45) };

        VRInputFrameInput in{};
        in.deltaTimeSeconds = 0.011f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
        in.hmdPoseValid = true;
        in.hasStereoEyePoses = true;
        in.leftEyeStagePos  = XrVector3f{ -0.032f, 1.65f, 0.0f };
        in.rightEyeStagePos = XrVector3f{ +0.032f, 1.65f, 0.0f };
        in.hasMagnifiedRifleScope = true;
        in.opticalMagnification = 4.0f;
        in.isFirearmEquipped = true;
        in.allowTwoHandedForegrip = true;

        // Holding 2H + Left Trigger while rifle is lowered at chest/hip (y = 1.15m, -0.50m below eye)
        // MUST STILL enter scoped state (so VRGamePresenter shifts the floating scope window toward the bottom edge until raised to eye height!)
        in.rightHandPose = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.06f, 1.15f, -0.25f } } };
        in.rightAimPose  = in.rightHandPose;
        in.leftHandPose  = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.06f, 1.15f, -0.53f } } };
        in.leftInput.grip    = 0.90f;
        in.leftInput.trigger = 0.90f;
        auto oLowered2hLt = mapper.Update(in, cfg);
        assert(oLowered2hLt.foregrip.isTwoHandedGripping == true);
        assert(oLowered2hLt.infantryOpticalEyeMask == 2u);

        // True ZoomLevelData::FieldOfView magnifications (M1917 Suppressive 16.86 deg -> 3.5x, Mosin Marksman 14.83 deg -> 4.0x, Huot Optical -> bare-eye)
        assert(FloatNear(FrostbiteWeaponBridge::ComputeFrostbiteTangentMagnification(16.86f), 3.51f, 0.03f));
        assert(FloatNear(FrostbiteWeaponBridge::ComputeFrostbiteTangentMagnification(14.83f), 4.00f, 0.03f));
        const auto huotOptical = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            true, false, false, 19, 26,
            "XPack1/Gameplay/Weapons/HuotAutoRifle/U_HuotAutoRifle_Wep_Range", "Huot Automatic",
            0, 29.18f, false, false, false, false, 0.0f, true);
        assert(!huotOptical.hasMagnifiedRifleScope && !huotOptical.isTrenchPeriscopeOrBinoculars);

        // Per-eye 1P foreground camera cull matrix & PickClosestAimingEyeForScope
        const DirectX::XMFLOAT4X4 optCam = FrostbiteWeaponBridge::BuildHorizonLeveledOpticalCameraMatrix(
            DirectX::XMFLOAT3(0.0f, 1.65f, 0.0f),
            DirectX::XMFLOAT3(0.0f, 0.0f, -1.0f),
            0.0f);
        const DirectX::XMFLOAT4X4 bareFg   = FrostbiteWeaponBridge::ComputeOpticalForegroundCullCameraMatrix(optCam, false);
        const DirectX::XMFLOAT4X4 scopedFg = FrostbiteWeaponBridge::ComputeOpticalForegroundCullCameraMatrix(optCam, true);
        // Bare eye pass keeps foreground camera untouched at (0, 1.65, 0)
        assert(FloatNear(bareFg._41, 0.0f, 1e-6f) && FloatNear(bareFg._42, 1.65f, 1e-6f) && FloatNear(bareFg._43, 0.0f, 1e-6f));
        // Scoped eye pass moves foreground camera +25m forward (-Z) and +25m up (+Y), placing a 1P gun mesh at z=-0.25m
        // +24.75m BEHIND the foreground camera (dot(gunPos - fgPos, fgFwd) = -24.75m < 0 -> 100% clipped by z_near!)
        assert(FloatNear(scopedFg._42, 1.65f + 25.0f, 1e-4f) && FloatNear(scopedFg._43, -25.0f, 1e-4f));
        const float gunForwardDepthFromScopedFg = (-0.25f - scopedFg._43) * (-scopedFg._33); // (-0.25 - (-25)) * (-1) = -24.75m
        assert(gunForwardDepthFromScopedFg < -20.0f);

        assert(FrostbiteWeaponBridge::PickClosestAimingEyeForScope(
            DirectX::XMFLOAT3(-0.032f, 1.65f, 0.0f),
            DirectX::XMFLOAT3(+0.032f, 1.65f, 0.0f),
            DirectX::XMFLOAT3(-0.030f, 1.20f, -0.30f),
            DirectX::XMFLOAT3(0.0f, 0.0f, -1.0f),
            DirectX::XMFLOAT3(0.0f, 1.0f, 0.0f)) == 0u);
        assert(FrostbiteWeaponBridge::PickClosestAimingEyeForScope(
            DirectX::XMFLOAT3(-0.032f, 1.65f, 0.0f),
            DirectX::XMFLOAT3(+0.032f, 1.65f, 0.0f),
            DirectX::XMFLOAT3(+0.030f, 1.20f, -0.30f),
            DirectX::XMFLOAT3(0.0f, 0.0f, -1.0f),
            DirectX::XMFLOAT3(0.0f, 1.0f, 0.0f)) == 1u);
    }

    std::cout << "[PASS] TestWave11_3FullMortarMapTriggerOpticsForegroundCullAndPeriscopeYaw180" << std::endl;
}

static void TestWave12Phase1VehiclesChordsAttitudeOpticsAndSeats() {
    using namespace bf1vr;
    using bf1::FrostbiteWeaponBridge;
    using bf1::VehicleSeatArchetype;
    using bf1::VehicleOpticalSightShape;
    using bf1::SmoothedVehicleAttitudeState;
    using bf1::ComputeVehicleRollComfortVignette;
    using bf1::BuildDownwardBombSightCameraMatrix;
    using render::VRGamePresenter;

    // 1. Authoritative Vehicle Archetype Classification & maxPlayers == 1 Bug Fix
    {
        // 1a. Single-seat Fighter Plane (maxPlayers=1) MUST classify as D4_FixedWingPilot_Stub, NEVER stationary!
        assert(!FrostbiteWeaponBridge::IsAuthoritativeStationaryVehicleMetadata(
            "vehicles.plane", "Gameplay/Vehicles/SPAD_S13/SPAD_S13", "ID_P_VNAME_FIGHTER", false));
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.plane", "Gameplay/Vehicles/SPAD_S13/SPAD_S13", "ID_P_VNAME_FIGHTER",
            false, 0, "InputConcepts_Airplane", 2, false, false, 1) == VehicleSeatArchetype::D4_FixedWingPilot_Stub);

        // 1b. Single-seat Cavalry Horse (maxPlayers=1) MUST classify as D5_CavalryRider_Stub, NEVER stationary!
        assert(!FrostbiteWeaponBridge::IsAuthoritativeStationaryVehicleMetadata(
            "vehicles.Horse", "Gameplay/Vehicles/Horse/Horse", "ID_P_VNAME_HORSE", false));
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.Horse", "Gameplay/Vehicles/Horse/Horse", "ID_P_VNAME_HORSE",
            false, 0, "InputConcepts_HorseV2", 5, false, false, 1) == VehicleSeatArchetype::D5_CavalryRider_Stub);

        // 1c. Single-seat FT-17 Light Tank & Artillery Truck (maxPlayers=1) MUST classify as D2_CombatDriver, NEVER stationary!
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.tank", "Gameplay/Vehicles/FT17/FT17", "ID_P_VNAME_FT17",
            false, 0, "InputConcepts_Tank", 4, true, false, 1) == VehicleSeatArchetype::D2_CombatDriver);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.tank", "Gameplay/Vehicles/PierceArrow/PierceArrow", "ID_P_VNAME_ARTILLERYTRUCK",
            false, 0, "InputConcepts_Tank", 4, true, false, 1) == VehicleSeatArchetype::D2_CombatDriver);

        // 1d. D1 Transport Drivers (Scout Car, Motorcycle, Armored Car Entry[0], Y-Lighter, M.A.S. 15 Boat)
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.car", "Gameplay/Vehicles/ScoutCar_M30/M30", "ID_P_VNAME_SCOUTCAR",
            false, 0, "InputConcepts_Car", 0, false, false, 3) == VehicleSeatArchetype::D1_TransportDriver);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.car", "Gameplay/Vehicles/Motorcycle_MC18J/MC18J", "ID_P_VNAME_MOTORCYCLE",
            false, 0, "InputConcepts_Car", 0, false, false, 2) == VehicleSeatArchetype::D1_TransportDriver);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.boat", "Gameplay/Vehicles/MAS15/MAS15_TorpedoBoat", "ID_P_VNAME_MAS15",
            false, 0, "InputConcepts_Car", 1, false, false, 4) == VehicleSeatArchetype::D1_TransportDriver);

        // 1e. D2 Combat Drivers (Mark V, A7V, St. Chamond, Putilov-Garford, L-Class Destroyer, Armored Train, Dreadnought, Char 2C)
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.tank", "Gameplay/Vehicles/MarkV/MarkV", "ID_P_VNAME_MARKV",
            false, 0, "InputConcepts_Tank", 4, true, false, 5) == VehicleSeatArchetype::D2_CombatDriver);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.tank", "Gameplay/Vehicles/PutilovGarford/Putilov", "ID_P_VNAME_PUTILOV",
            false, 0, "InputConcepts_Tank", 4, true, false, 3) == VehicleSeatArchetype::D2_CombatDriver);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.behemoth", "Gameplay/Vehicles/ArmoredTrain/ArmoredTrain", "ID_P_VNAME_ARMOREDTRAIN",
            false, 0, "InputConcepts_Tank", 2, true, true, 6) == VehicleSeatArchetype::D2_CombatDriver);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.behemoth", "Gameplay/Vehicles/IronDuke/Dreadnought", "ID_P_VNAME_DREADNOUGHT",
            false, 0, "InputConcepts_Tank", 1, true, true, 4) == VehicleSeatArchetype::D2_CombatDriver);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.destroyer", "Gameplay/Vehicles/LClassDestroyer/Destroyer", "ID_P_VNAME_DESTROYER",
            false, 0, "InputConcepts_Tank", 3, true, false, 4) == VehicleSeatArchetype::D2_CombatDriver);

        // 1f. D3 Hover Airship Pilots (L30 Zeppelin & C-Class Airship — even when C-Class uses InputConcepts_Airplane!)
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.zeppelin", "Gameplay/Vehicles/ger_zeppelin_l30/ger_zeppelin_l30", "ID_P_VNAME_ZEPPELIN",
            false, 0, "InputConcepts_Airplane", 1, false, false, 6) == VehicleSeatArchetype::D3_HoverAirshipPilot);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.airship", "Gameplay/Vehicles/fra_astratorresairship/CClassAirship", "ID_P_VNAME_AIRSHIP",
            false, 0, "InputConcepts_Airplane", 3, false, false, 4) == VehicleSeatArchetype::D3_HoverAirshipPilot);

        // 1g. W1 Open Pintles, W2 Damped Turrets, W3 Indirect Artillery, W4 Infantry Passengers
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.stationary", "Gameplay/Vehicles/Vickers/Vickers", "ID_P_VNAME_HMG",
            false, 0, "VeniceGunnerInputConcepts", 1, false, false, 1) == VehicleSeatArchetype::W1_OpenPintle);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.stationary", "Gameplay/Vehicles/FK96/FK96", "ID_P_VNAME_FIELDGUN",
            true, 0, "VeniceGunnerInputConcepts", 1, true, false, 1) == VehicleSeatArchetype::W2_DampedTurret);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.stationary", "Gameplay/Vehicles/BL9/BL9_SiegeGun", "ID_P_VNAME_BL9",
            true, 0, "VeniceGunnerInputConcepts", 3, true, true, 1) == VehicleSeatArchetype::W3_IndirectArtillery);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.behemoth", "Gameplay/Vehicles/IronDuke/Dreadnought", "ID_P_VNAME_DREADNOUGHT",
            false, 1, "VeniceGunnerInputConcepts", 1, true, true, 4) == VehicleSeatArchetype::W3_IndirectArtillery);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.car", "Gameplay/Vehicles/Motorcycle_MC18J/MC18J", "ID_P_VNAME_MOTORCYCLE",
            false, 1, "VeniceSoldierInputConcepts", 0, false, false, 2) == VehicleSeatArchetype::W4_InfantryPassenger);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "vehicles.bomber", "Gameplay/Vehicles/IlyaMuromets/Muromets", "ID_P_VNAME_BOMBER",
            false, 3, "VeniceSoldierInputConcepts", 0, false, false, 4) == VehicleSeatArchetype::W4_InfantryPassenger);

        // Indirect Artillery Metadata coverage
        assert(FrostbiteWeaponBridge::IsIndirectArtilleryMetadata("BL9_SiegeGun", "", "HE Shell", 0));
        assert(FrostbiteWeaponBridge::IsIndirectArtilleryMetadata("ru_dago_coastal", "", "305mm", 0));
        assert(FrostbiteWeaponBridge::IsIndirectArtilleryMetadata("IronDuke", "", "Main Gun", 1));
        assert(!FrostbiteWeaponBridge::IsIndirectArtilleryMetadata("IronDuke", "", "QF1 AA", 3));
        assert(FrostbiteWeaponBridge::IsIndirectArtilleryMetadata("PierceArrow", "", "Mortar HE", 0));
    }

    // 2. Human-Enterable Seat Cycling (skipping ForbiddenForHuman AI Entry[0] & Dreadnought empty Entry[2])
    {
        // Zeppelin AA: Entry[0] AI-locked, Entries [1,2,3,4,5] human-enterable -> mask = 0b00111110 (0x3E)
        const uint8_t zepAaMask = 0x3Eu;
        assert(FrostbiteWeaponBridge::CountHumanEnterableSeats(zepAaMask) == 5);
        assert(FrostbiteWeaponBridge::CycleHumanEnterableSeat(5, zepAaMask, +1) == 1); // wraps cleanly over AI seat 0!
        assert(FrostbiteWeaponBridge::CycleHumanEnterableSeat(1, zepAaMask, -1) == 5);
        assert(FrostbiteWeaponBridge::GetSeatIdkScanCodeForEntryOrder(0) == bf1::IdkKey::F1);
        assert(FrostbiteWeaponBridge::GetSeatIdkScanCodeForEntryOrder(6) == bf1::IdkKey::F7);
        assert(FrostbiteWeaponBridge::GetSeatIdkScanCodeForEntryOrder(7) == bf1::IdkKey::F8);

        // Dreadnought: Entries [0, 1, 3, 4] human-enterable (Entry[2] empty gap) -> mask = 0b00011011 (0x1B)
        const uint8_t dreadMask = 0x1Bu;
        assert(FrostbiteWeaponBridge::CountHumanEnterableSeats(dreadMask) == 4);
        assert(FrostbiteWeaponBridge::CycleHumanEnterableSeat(1, dreadMask, +1) == 3); // skips empty seat 2!
        assert(FrostbiteWeaponBridge::CycleHumanEnterableSeat(3, dreadMask, -1) == 1); // reverse skips seat 2!
        assert(FrostbiteWeaponBridge::CycleHumanEnterableSeat(4, dreadMask, +1) == 0);
        assert(FrostbiteWeaponBridge::CycleHumanEnterableSeat(0, dreadMask, -1) == 4);
    }

    // 3. Putilov-Garford 180-Degree Rear-Turret Mount Base Flip (det == +1, Up preserved, Forward/Right inverted)
    {
        assert(FrostbiteWeaponBridge::IsPutilovGarfordVehicle("Gameplay/Vehicles/PutilovGarford/Putilov", ""));
        assert(!FrostbiteWeaponBridge::IsPutilovGarfordVehicle("Gameplay/Vehicles/MarkV/MarkV", ""));

        XMFLOAT4X4 baseCam{};
        XMStoreFloat4x4(&baseCam, XMMatrixRotationY(0.55f) * XMMatrixTranslation(10.0f, 2.0f, -8.0f));

        // Front MG slot -> unchanged
        const XMFLOAT4X4 frontCam = FrostbiteWeaponBridge::ComputePutilovRearTurretMountBase(baseCam, true, false);
        assert(FloatNear(frontCam._11, baseCam._11, 1e-6f) && FloatNear(frontCam._33, baseCam._33, 1e-6f));

        // Rear 76mm cannon slot -> exact 180-deg flip around +Up (row0=-row0, row1=+row1, row2=-row2, pos unchanged, det=+1)
        const XMFLOAT4X4 rearCam = FrostbiteWeaponBridge::ComputePutilovRearTurretMountBase(baseCam, true, true);
        assert(FloatNear(rearCam._11, -baseCam._11, 1e-6f) && FloatNear(rearCam._13, -baseCam._13, 1e-6f));
        assert(FloatNear(rearCam._21,  baseCam._21, 1e-6f) && FloatNear(rearCam._22,  baseCam._22, 1e-6f));
        assert(FloatNear(rearCam._31, -baseCam._31, 1e-6f) && FloatNear(rearCam._33, -baseCam._33, 1e-6f));
        assert(FloatNear(rearCam._41, 10.0f, 1e-6f) && FloatNear(rearCam._42, 2.0f, 1e-6f) && FloatNear(rearCam._43, -8.0f, 1e-6f));
        const float det =
            rearCam._11 * (rearCam._22 * rearCam._33 - rearCam._23 * rearCam._32) -
            rearCam._12 * (rearCam._21 * rearCam._33 - rearCam._23 * rearCam._31) +
            rearCam._13 * (rearCam._21 * rearCam._32 - rearCam._22 * rearCam._31);
        assert(FloatNear(det, 1.0f, 1e-5f));
    }

    // 4. Vehicle Optical Sight Shape Classification, Slot Labels & Zero 2D HUD Leak on Vehicle Zoom
    {
        assert(FrostbiteWeaponBridge::ClassifyVehicleOpticalSightShape(
            VehicleSeatArchetype::D2_CombatDriver, true, 34.5f, "A7V", "HMG", false) == VehicleOpticalSightShape::RectangularVisorSlit);
        assert(FrostbiteWeaponBridge::ClassifyVehicleOpticalSightShape(
            VehicleSeatArchetype::W2_DampedTurret, true, 23.5f, "FK96", "HE Shell", false) == VehicleOpticalSightShape::CircularTelescopic);
        assert(FrostbiteWeaponBridge::ClassifyVehicleOpticalSightShape(
            VehicleSeatArchetype::D2_CombatDriver, true, 11.0f, "Destroyer", "Artillery Call-In", false) == VehicleOpticalSightShape::DualTubeBinocular);
        assert(FrostbiteWeaponBridge::ClassifyVehicleOpticalSightShape(
            VehicleSeatArchetype::D3_HoverAirshipPilot, true, 30.0f, "ger_zeppelin_l30", "Heavy Bombs", true) == VehicleOpticalSightShape::DownwardBombSight);
        assert(FrostbiteWeaponBridge::ClassifyVehicleOpticalSightShape(
            VehicleSeatArchetype::D3_HoverAirshipPilot, true, 11.0f, "fra_astratorresairship", "Barrage Call-In", false) == VehicleOpticalSightShape::DualTubeBinocular);

        // Vehicle optical zoom MUST keep vanilla 2D HUD hidden (zero 20-widget ghosting!)
        assert(FrostbiteWeaponBridge::ShouldHideVanillaHud(
            true, ActiveCameraKind::VehicleOrTurret3D, true, false, false,
            /*inMountedWeapon=*/true, /*mountedOpticalScopeActive=*/true) == true);

        // Tactical slot labels
        char lbl[12]{};
        FrostbiteWeaponBridge::FormatVehicleSlotLabel("EmergencyRepair", false, false, lbl);
        assert(std::string(lbl) == "REPAIR");
        FrostbiteWeaponBridge::FormatVehicleSlotLabel("SmokeDispenser", false, false, lbl);
        assert(std::string(lbl) == "SMOKE");
        FrostbiteWeaponBridge::FormatVehicleSlotLabel("CarrierPigeonArtillery", false, false, lbl);
        assert(std::string(lbl) == "PIGEON");
        FrostbiteWeaponBridge::FormatVehicleSlotLabel("GasShell", true, false, lbl);
        assert(std::string(lbl) == "GAS");
        FrostbiteWeaponBridge::FormatVehicleSlotLabel("AT_Mine_Drop", false, false, lbl);
        assert(std::string(lbl) == "MINE");
    }

    // 5. 4-Way Grip+Stick Chords, D2/D3/W4 Input Routing & Downward -35/-27 deg Bomb-Sight Hysteresis
    {
        // Pure 4-way chord classification (dominant axis wins)
        assert(VRInputMapper::ClassifyChordStickDirection({ 0.0f,  0.0f }) == 0u);
        assert(VRInputMapper::ClassifyChordStickDirection({ 0.2f,  0.75f }) == 1u); // Up
        assert(VRInputMapper::ClassifyChordStickDirection({ 0.80f, 0.20f }) == 2u); // Right
        assert(VRInputMapper::ClassifyChordStickDirection({-0.15f,-0.72f }) == 3u); // Down
        assert(VRInputMapper::ClassifyChordStickDirection({-0.82f, 0.10f }) == 4u); // Left

        // Pure HMD pitch extraction & -35/-27 deg bomb-sight hysteresis
        auto PitchQuatDeg = [](float deg) -> XrQuaternionf {
            const float half = (deg * DirectX::XM_PI / 180.0f) * 0.5f;
            return XrQuaternionf{ std::sin(half), 0.0f, 0.0f, std::cos(half) };
        };
        assert(FloatNear(VRInputMapper::ExtractPitchDegrees(PitchQuatDeg(0.0f)), 0.0f, 1e-3f));
        assert(FloatNear(VRInputMapper::ExtractPitchDegrees(PitchQuatDeg(-40.0f)), -40.0f, 1e-2f));
        assert(FloatNear(VRInputMapper::ExtractPitchDegrees(PitchQuatDeg(+25.0f)), +25.0f, 1e-2f));

        assert(!VRInputMapper::UpdateAirshipDownwardBombSightLatch(false, true, -34.0f));
        assert( VRInputMapper::UpdateAirshipDownwardBombSightLatch(false, true, -35.5f)); // engages <= -35 deg
        assert( VRInputMapper::UpdateAirshipDownwardBombSightLatch(true,  true, -30.0f)); // stays latched in hysteresis band (-35..-27)
        assert(!VRInputMapper::UpdateAirshipDownwardBombSightLatch(true,  true, -26.5f)); // releases > -27 deg
        assert(!VRInputMapper::UpdateAirshipDownwardBombSightLatch(true,  false, -50.0f)); // resets when ineligible

        // Stateful D2 Combat Driver test: Right Grip chord mutes turret aim & emits Slots 1..4; Left Grip chord mutes drive & emits Spot/Repair/Seat+/Seat-
        VRConfig cfg{};
        VRInputMapper mapper;
        mapper.CalibrateStandingHeight(1.68f, 1.56f);

        VRInputFrameInput d2{};
        d2.deltaTimeSeconds = 0.016f;
        d2.hmdPose = { YawQuat(0.9f), { 0.0f, 1.20f, 0.0f } }; // seated drop -> must NOT crouch!
        d2.hmdPoseValid = true;
        d2.inVehicleDriver = true;
        d2.inMountedWeapon = true;
        d2.isMountedWeaponDamped = true;
        d2.inVehicleOrTurret = true;
        d2.mountedWeaponHasOpticalScope = true;

        // Normal dual-stick driving: Left Stick drives seat-local (NOT rotated by HMD yaw), Right Stick aims turret
        d2.leftInput.thumbstick  = { 0.0f, 0.95f };
        d2.rightInput.thumbstick = { 0.80f, 0.0f };
        auto outDrive = mapper.Update(d2, cfg);
        assert(FloatNear(outDrive.vehicleDriveStick.y, 0.95f, 1e-3f));
        assert(FloatNear(outDrive.vehicleDriveStick.x, 0.0f, 1e-3f));
        assert(outDrive.turretAimStick.x > 0.60f);
        assert(!outDrive.autoSprintHeld && !outDrive.crouchHeld && !outDrive.isPhysicalCrouching);

        // Hold Right Grip + Right Stick Up/Down/Right/Left -> Slots 1/2/3/4 + mutes turretAimStick!
        d2.rightInput.grip = 0.90f;
        struct { XrVector2f s; uint8_t dir; GameplayAction act; } rTests[4] = {
            { { 0.0f, +0.85f }, 1u, GameplayAction::SelectVehicleSlot1 },
            { { 0.0f, -0.85f }, 3u, GameplayAction::SelectVehicleSlot2 },
            { { +0.85f, 0.0f }, 2u, GameplayAction::SelectVehicleSlot3 },
            { { -0.85f, 0.0f }, 4u, GameplayAction::SelectVehicleSlot4 },
        };
        for (const auto& t : rTests) {
            d2.rightInput.thumbstick = { 0.0f, 0.0f };
            mapper.Update(d2, cfg);
            d2.rightInput.thumbstick = t.s;
            auto o = mapper.Update(d2, cfg);
            assert(o.vehicleRightChordHeld && o.vehicleRightChordDir == t.dir);
            assert(FloatNear(o.turretAimStick.x, 0.0f, 1e-5f) && FloatNear(o.turretAimStick.y, 0.0f, 1e-5f));
            assert(o.HasAction(t.act));
        }
        d2.rightInput.grip = 0.0f;
        d2.rightInput.thumbstick = { 0.0f, 0.0f };
        mapper.Update(d2, cfg);

        // Hold Left Grip + Left Stick Up(Spot) / Down(continuous SelfRepair) / Right(NextSeat) / Left(PrevSeat) -> mutes vehicleDriveStick!
        d2.leftInput.grip = 0.90f;
        d2.leftInput.thumbstick = { 0.0f, +0.85f };
        auto oSpot = mapper.Update(d2, cfg);
        assert(oSpot.vehicleLeftChordHeld && oSpot.vehicleLeftChordDir == 1u);
        assert(FloatNear(oSpot.vehicleDriveStick.x, 0.0f, 1e-5f) && FloatNear(oSpot.vehicleDriveStick.y, 0.0f, 1e-5f));
        assert(oSpot.HasAction(GameplayAction::SpotTarget) && !oSpot.vehicleSelfRepairHeld);

        d2.leftInput.thumbstick = { 0.0f, 0.0f };
        mapper.Update(d2, cfg);
        d2.leftInput.thumbstick = { 0.0f, -0.75f };
        auto oRep1 = mapper.Update(d2, cfg);
        auto oRep2 = mapper.Update(d2, cfg);
        assert(oRep1.vehicleSelfRepairHeld && oRep2.vehicleSelfRepairHeld); // continuous hold!
        assert(FloatNear(oRep2.vehicleDriveStick.y, 0.0f, 1e-5f));

        d2.leftInput.thumbstick = { 0.0f, 0.0f };
        mapper.Update(d2, cfg);
        d2.leftInput.thumbstick = { -0.85f, 0.0f };
        auto oPrevSeat = mapper.Update(d2, cfg);
        assert(oPrevSeat.vehicleLeftChordDir == 4u && oPrevSeat.HasAction(GameplayAction::PrevOrDriverVehicleSeat));

        // Stateful D3 Airship Pilot: Right Stick Y -> airshipAltitudeAxis; downward pitch <= -35 deg -> bomb sight latch
        VRInputMapper airMapper;
        VRInputFrameInput d3{};
        d3.deltaTimeSeconds = 0.016f;
        d3.hmdPoseValid = true;
        d3.hmdPose = { PitchQuatDeg(0.0f), { 0.0f, 1.55f, 0.0f } };
        d3.inVehicleDriver = true;
        d3.inHoverAirshipPilot = true;
        d3.inVehicleOrTurret = true;
        d3.airshipBombSlotActive = true;
        d3.rightInput.thumbstick = { 0.0f, +0.80f };
        auto oAscend = airMapper.Update(d3, cfg);
        assert(oAscend.airshipAltitudeAxis > 0.65f);
        assert(!oAscend.airshipDownwardBombSightActive);

        // Look down -40 deg -> engages downward bomb sight & engineSecondaryUseHeld
        d3.hmdPose.orientation = PitchQuatDeg(-40.0f);
        auto oBombOn = airMapper.Update(d3, cfg);
        assert(oBombOn.airshipDownwardBombSightActive && oBombOn.engineSecondaryUseHeld);

        // Raise head to -30 deg (inside hysteresis) -> stays active; raise to -20 deg -> exits cleanly
        d3.hmdPose.orientation = PitchQuatDeg(-30.0f);
        assert(airMapper.Update(d3, cfg).airshipDownwardBombSightActive);
        d3.hmdPose.orientation = PitchQuatDeg(-20.0f);
        assert(!airMapper.Update(d3, cfg).airshipDownwardBombSightActive);

        // Stateful W4 Open Infantry Passenger: preserves 6DoF weapon, body-zone Gadget 1 (Repair Wrench), B-long Exit, & free Left Grip seat switch
        VRInputMapper w4Mapper;
        VRInputFrameInput w4{};
        w4.deltaTimeSeconds = 0.016f;
        w4.hmdPose = { YawQuat(0.0f), { 0.0f, 1.35f, 0.0f } };
        w4.hmdPoseValid = true;
        w4.inVehiclePassenger6DoF = true;
        w4.inVehicleOrTurret = true;
        w4.allowTwoHandedForegrip = true;
        w4.rightHandPose = { true, true, { {0,0,0,1}, BodyLocalToWorld(w4.hmdPose, 0.0f, -0.28f, +0.18f) } };
        w4.rightAimPose  = w4.rightHandPose;
        w4.leftHandPose  = { true, true, { {0,0,0,1}, { -0.45f, 1.20f, -0.30f } } }; // outside foregrip snap
        w4.rightInput.grip = 0.90f;
        w4.rightInput.thumbstick = { 0.0f, +0.85f }; // Chest + Up -> EquipGadget1 (Repair Wrench!)
        auto oW4Wrench = w4Mapper.Update(w4, cfg);
        assert(oW4Wrench.HasAction(GameplayAction::EquipGadget1));
        assert(!oW4Wrench.crouchHeld && !oW4Wrench.jumpVaultHeld);
        w4.rightInput.grip = 0.0f;
        w4.rightInput.thumbstick = { 0.0f, 0.0f };
        w4Mapper.Update(w4, cfg);

        // W4 free Left Grip + Left Stick Right -> NextVehicleSeat
        w4.leftInput.grip = 0.90f;
        w4.leftInput.thumbstick = { +0.85f, 0.0f };
        auto oW4Seat = w4Mapper.Update(w4, cfg);
        assert(oW4Seat.HasAction(GameplayAction::NextVehicleSeat));
    }

    // 6. 3D Smoothed Vehicle Attitude Quaternion SLERP, Downward Bomb-Sight Matrix & Dynamic Roll Comfort Vignette
    {
        SmoothedVehicleAttitudeState att{};
        XMFLOAT4X4 flatMat{};
        XMStoreFloat4x4(&flatMat, XMMatrixRotationY(0.4f));
        const XMFLOAT4X4 initOut = att.Update(flatMat, false, 0x1001, 1, 0.011f);
        assert(att.initialized);
        assert(FloatNear(SmoothedVehicleAttitudeState::ExtractRollRadians(initOut), 0.0f, 1e-4f));

        // Tilt vehicle hull to +22 deg roll & +15 deg pitch -> smooths gradually via 11 Hz SLERP (not 1-tick instant snap!)
        XMFLOAT4X4 slopedMat{};
        const float targetRoll  = 22.0f * DirectX::XM_PI / 180.0f;
        const float targetPitch = 15.0f * DirectX::XM_PI / 180.0f;
        XMStoreFloat4x4(&slopedMat, XMMatrixRotationZ(targetRoll) * XMMatrixRotationX(targetPitch) * XMMatrixRotationY(0.4f));

        const XMFLOAT4X4 step1 = att.Update(slopedMat, false, 0x1001, 1, 0.011f, 11.0f);
        const float rollAfter1 = SmoothedVehicleAttitudeState::ExtractRollRadians(step1);
        assert(rollAfter1 > 0.01f && rollAfter1 < targetRoll * 0.50f);

        // Converges cleanly after ~0.8s without gimbal lock
        XMFLOAT4X4 stepN = step1;
        for (int k = 0; k < 80; ++k) {
            stepN = att.Update(slopedMat, false, 0x1001, 1, 0.011f, 11.0f);
        }
        assert(FloatNear(SmoothedVehicleAttitudeState::ExtractRollRadians(stepN), targetRoll, 0.01f));

        // Entry change -> instant snap; stationary mount -> strictly horizon-flat (zero roll)
        const XMFLOAT4X4 snapStat = att.Update(slopedMat, /*isStationaryMount=*/true, 0x2002, 1, 0.011f, 11.0f);
        assert(FloatNear(SmoothedVehicleAttitudeState::ExtractRollRadians(snapStat), 0.0f, 1e-4f));

        // Dynamic Roll Comfort Vignette: 0 below 9 deg & low rate; smooth ramp to 1.0 by 23 deg or >= 0.75 rad/s jolt
        const float deg2rad = DirectX::XM_PI / 180.0f;
        assert(FloatNear(ComputeVehicleRollComfortVignette(0.0f, 0.0f), 0.0f, 1e-6f));
        assert(FloatNear(ComputeVehicleRollComfortVignette(8.5f * deg2rad, 0.20f), 0.0f, 1e-6f));
        const float vMid = ComputeVehicleRollComfortVignette(16.0f * deg2rad, 0.10f);
        assert(vMid > 0.35f && vMid < 0.65f);
        assert(FloatNear(ComputeVehicleRollComfortVignette(23.5f * deg2rad, 0.0f), 1.0f, 1e-5f));
        assert(FloatNear(ComputeVehicleRollComfortVignette(3.0f * deg2rad, 0.85f), 1.0f, 1e-5f));

        // Downward Bomb-Sight Camera Matrix: Forward=(0,-1,0) -> Back=(0,+1,0), Up=airship horizontal forward, det=+1
        const XMFLOAT4X4 bombCam = BuildDownwardBombSightCameraMatrix(
            XMFLOAT3(50.0f, 120.0f, -30.0f), XMFLOAT3(0.0f, 0.3f, -1.0f), 0.032f);
        assert(FloatNear(bombCam._31, 0.0f, 1e-5f) && FloatNear(bombCam._32, +1.0f, 1e-5f) && FloatNear(bombCam._33, 0.0f, 1e-5f));
        assert(FloatNear(bombCam._21, 0.0f, 1e-5f) && FloatNear(bombCam._22,  0.0f, 1e-5f) && FloatNear(bombCam._23, -1.0f, 1e-5f));
        assert(FloatNear(bombCam._11, +1.0f, 1e-5f)); // Right = cross((0,0,-1), (0,1,0)) = (+1, 0, 0)
        assert(FloatNear(bombCam._41, 50.032f, 1e-5f) && FloatNear(bombCam._42, 120.0f, 1e-5f) && FloatNear(bombCam._43, -30.0f, 1e-5f));
    }

    // 7. Presenter Pure Helpers: Wave 12.1 Room-Scale Seat Leash Radii (0.30m seats / 0.45m Support Mortar / 0.0m aerial shell cam) & A-Button Cycling
    {
        // All controlled vehicle seats (D1/D2/D3, W1/W2/W3 mobile & stationary) & W4 passengers -> 0.30m
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(true, false, false, false, false, false, false, false), 0.30f, 1e-5f));
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(false, true, true, false, false, false, false, false), 0.30f, 1e-5f));
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(false, true, true, true, false, false, false, false), 0.30f, 1e-5f));
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(false, true, false, false, false, false, false, false), 0.30f, 1e-5f));
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(false, false, false, false, true, false, false, false), 0.30f, 1e-5f));
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(false, true, false, false, false, true, false, false), 0.30f, 1e-5f));
        // Stationary Support Mortar kneeling -> 0.45m; Aerial mortar shell camera -> 0.0m; Pure infantry -> 0.0m
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(false, true, true, true, false, true, true, false), 0.45f, 1e-5f));
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(false, true, true, true, false, true, true, true), 0.0f, 1e-5f));
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(false, false, false, false, false, false, false, false), 0.0f, 1e-5f));

        // 2-weapon tank toggles 0 <-> 1; 3-shell BL 9.2 indirect artillery cycles 0 -> 1 -> 2 -> 0
        assert(VRGamePresenter::ComputeNextVehicleFireTypeSlot(0, 0, false, false, 4, true) == 1);
        assert(VRGamePresenter::ComputeNextVehicleFireTypeSlot(1, 1, false, false, 4, true) == 0);
        assert(VRGamePresenter::ComputeNextVehicleFireTypeSlot(0, 0, false, true, 3, true) == 1);
        assert(VRGamePresenter::ComputeNextVehicleFireTypeSlot(1, 1, false, true, 3, true) == 2);
        assert(VRGamePresenter::ComputeNextVehicleFireTypeSlot(2, 2, false, true, 3, true) == 0);
    }

    // 8. ComposeHullAttitudeWithTurretAzimuth: AA +60/+88 deg gun pitch decoupled from horizon, 3D hull slope+roll+90deg turret yaw, & Putilov flip
    {
        const float deg2rad = DirectX::XM_PI / 180.0f;
        auto MatDet = [](const XMFLOAT4X4& m) -> float {
            return m._11 * (m._22 * m._33 - m._23 * m._32) -
                   m._12 * (m._21 * m._33 - m._23 * m._31) +
                   m._13 * (m._21 * m._32 - m._22 * m._31);
        };

        // 8a. Flat hull + AA gun elevated +60 deg & +88 deg (near-zenith camRight fallback) -> strictly 0 deg rig pitch & 0 deg roll!
        XMFLOAT4X4 flatHull{};
        XMStoreFloat4x4(&flatHull, XMMatrixRotationY(0.35f) * XMMatrixTranslation(5.0f, 1.0f, -2.0f));
        for (float gunPitchDeg : { 60.0f, 88.0f }) {
            XMFLOAT4X4 aaCam{};
            // Turret yaw = 0.35 + 0.50 = 0.85 rad, gun elevated +gunPitchDeg around local +X
            XMStoreFloat4x4(
                &aaCam,
                XMMatrixRotationX(gunPitchDeg * deg2rad) * XMMatrixRotationY(0.85f) * XMMatrixTranslation(5.2f, 2.6f, -1.8f));
            const XMFLOAT4X4 outMat = FrostbiteWeaponBridge::ComposeHullAttitudeWithTurretAzimuth(flatHull, aaCam, false, false);
            float outPitch = 0.0f, outRoll = 0.0f;
            FrostbiteWeaponBridge::ExtractPitchRollFromCameraMatrix(outMat, outPitch, outRoll);
            assert(FloatNear(outPitch, 0.0f, 1e-4f));
            assert(FloatNear(outRoll,  0.0f, 1e-4f));
            assert(FloatNear(outMat._21, 0.0f, 1e-4f) && FloatNear(outMat._22, 1.0f, 1e-4f) && FloatNear(outMat._23, 0.0f, 1e-4f));
            assert(FloatNear(outMat._41, 5.2f, 1e-5f) && FloatNear(outMat._42, 2.6f, 1e-5f) && FloatNear(outMat._43, -1.8f, 1e-5f));
            assert(FloatNear(MatDet(outMat), 1.0f, 1e-4f));
            const float outYaw = FrostbiteRenderView::ExtractHorizontalYaw(XMLoadFloat4x4(&outMat));
            assert(FloatNear(outYaw, 0.85f, 1e-3f));
        }

        // 8b. 15 deg hull pitch slope + 12 deg hull roll + 90 deg turret yaw (with +35 deg gun pitch stripped):
        //     output Up MUST equal hullUp identically (exact 3D hull plane), and extracting hull pitch/roll from hullCam matches 15/12 deg!
        XMFLOAT4X4 slopedHull{};
        const XMMATRIX hullRotM = XMMatrixRotationZ(12.0f * deg2rad) * XMMatrixRotationX(15.0f * deg2rad);
        XMStoreFloat4x4(&slopedHull, hullRotM);
        XMFLOAT4X4 turret90Cam{};
        const XMMATRIX turretM = XMMatrixRotationX(35.0f * deg2rad) * XMMatrixRotationY(DirectX::XM_PIDIV2) * hullRotM;
        XMStoreFloat4x4(&turret90Cam, turretM * XMMatrixTranslation(12.0f, 4.0f, -9.0f));

        const XMFLOAT4X4 composed90 = FrostbiteWeaponBridge::ComposeHullAttitudeWithTurretAzimuth(slopedHull, turret90Cam, false, false);
        assert(FloatNear(MatDet(composed90), 1.0f, 1e-4f));
        // Rig +Up must stay 100% locked to the 3D hull normal (zero gun-elevation contamination)
        assert(FloatNear(composed90._21, slopedHull._21, 1e-4f));
        assert(FloatNear(composed90._22, slopedHull._22, 1e-4f));
        assert(FloatNear(composed90._23, slopedHull._23, 1e-4f));
        // Turret rotated +90 deg around hullUp -> rig row2 (+Back) aligns with +hullRight!
        assert(FloatNear(composed90._31, slopedHull._11, 1e-3f));
        assert(FloatNear(composed90._32, slopedHull._12, 1e-3f));
        assert(FloatNear(composed90._33, slopedHull._13, 1e-3f));
        // True hull pitch/roll extracted from hullCam match 15 deg & 12 deg
        float hullPitch = 0.0f, hullRoll = 0.0f;
        FrostbiteWeaponBridge::ExtractPitchRollFromCameraMatrix(slopedHull, hullPitch, hullRoll);
        assert(FloatNear(hullPitch, 15.0f * deg2rad, 1e-3f));
        assert(FloatNear(hullRoll,  12.0f * deg2rad, 1e-3f));

        // 8c. Putilov-Garford rear cannon flip: flips 180 deg when incomingCam still faces forward; does NOT double-flip when already facing rear!
        XMFLOAT4X4 putilovFwdCam{};
        XMStoreFloat4x4(&putilovFwdCam, XMMatrixRotationY(0.35f) * XMMatrixTranslation(5.0f, 2.2f, -2.0f));
        const XMFLOAT4X4 putilovFlipped = FrostbiteWeaponBridge::ComposeHullAttitudeWithTurretAzimuth(flatHull, putilovFwdCam, true, true);
        assert(FloatNear(putilovFlipped._31, -flatHull._31, 1e-4f) && FloatNear(putilovFlipped._33, -flatHull._33, 1e-4f));
        assert(FloatNear(MatDet(putilovFlipped), 1.0f, 1e-4f));

        XMFLOAT4X4 putilovAlreadyRearCam{};
        XMStoreFloat4x4(&putilovAlreadyRearCam, XMMatrixRotationY(0.35f + DirectX::XM_PI) * XMMatrixTranslation(5.0f, 2.2f, -2.0f));
        const XMFLOAT4X4 putilovNoDoubleFlip = FrostbiteWeaponBridge::ComposeHullAttitudeWithTurretAzimuth(flatHull, putilovAlreadyRearCam, true, true);
        assert(FloatNear(putilovNoDoubleFlip._31, -flatHull._31, 1e-4f) && FloatNear(putilovNoDoubleFlip._33, -flatHull._33, 1e-4f));
    }

    std::cout << "[PASS] TestWave12Phase1VehiclesChordsAttitudeOpticsAndSeats" << std::endl;
}

static void TestOpenXrRuntimeConfigAndSmartRouting() {
    // 1. VRConfig [OpenXR] openxrRuntime parsing, case-insensitivity, sanitization & INI round-trip
    {
        VRConfig defCfg{};
        assert(defCfg.openxrRuntime == "auto");
        assert(VRConfig::NormalizeOpenXrRuntime("  VDXR ") == "vdxr");
        assert(VRConfig::NormalizeOpenXrRuntime("SteamVR") == "steamvr");
        assert(VRConfig::NormalizeOpenXrRuntime("OCULUS") == "oculus");
        assert(VRConfig::NormalizeOpenXrRuntime("Pico") == "pico");
        assert(VRConfig::NormalizeOpenXrRuntime("AUTO") == "auto");
        assert(VRConfig::NormalizeOpenXrRuntime("unknown_runtime") == "auto");
        assert(VRConfig::NormalizeOpenXrRuntime("") == "auto");

        VRConfig cfg{};
        assert(cfg.SetKeyValue("openxrRuntime", "VDXR"));
        assert(cfg.openxrRuntime == "vdxr");
        assert(cfg.SetKeyValue("openxrRuntime", "invalid_xyz"));
        assert(cfg.openxrRuntime == "auto");

        const std::string iniText =
            "[OpenXR]\n"
            "openxrRuntime = Oculus # Quest Link\n";
        assert(cfg.ParseFromString(iniText));
        assert(cfg.openxrRuntime == "oculus");

        const std::string serialized = cfg.SerializeToString();
        assert(serialized.find("[OpenXR]") != std::string::npos);
        assert(serialized.find("openxrRuntime = oculus") != std::string::npos);

        VRConfig roundTrip{};
        assert(roundTrip.ParseFromString(serialized));
        assert(roundTrip.openxrRuntime == "oculus");
    }

    // 2. Runtime path classification
    assert(ClassifyOpenXrRuntimePath("C:\\Program Files\\Virtual Desktop Streamer\\OpenXR\\virtualdesktop-openxr.json") == OpenXrRuntimeKind::VDXR);
    assert(ClassifyOpenXrRuntimePath("C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\steamxr_win64.json") == OpenXrRuntimeKind::SteamVR);
    assert(ClassifyOpenXrRuntimePath("C:\\Program Files\\Oculus\\Support\\oculus-runtime\\oculus_openxr_64.json") == OpenXrRuntimeKind::Oculus);
    assert(ClassifyOpenXrRuntimePath("C:\\Program Files\\PICO Connect\\openxr\\picostreaming-openxr.json") == OpenXrRuntimeKind::Pico);
    assert(ClassifyOpenXrRuntimePath("C:\\Windows\\System32\\MixedRealityRuntime.json") == OpenXrRuntimeKind::WMR);

    // 3. Smart routing decision rules
    {
        ActiveCompositorSnapshot lingeringSteamVr{};
        lingeringSteamVr.steamVrRunning = true;
        lingeringSteamVr.virtualDesktopRunning = true;

        // CRITICAL: VDXR ActiveRuntime + lingering vrserver.exe MUST stay on native VDXR!
        const RuntimeRoutingDecision vdxrKeep = DecideInitialRuntimeRouting(
            "auto",
            "C:\\Program Files\\Virtual Desktop Streamer\\OpenXR\\virtualdesktop-openxr.json",
            lingeringSteamVr,
            false);
        assert(!vdxrKeep.shouldSetEnv);
        assert(vdxrKeep.targetRuntime == OpenXrRuntimeKind::VDXR);

        // CRITICAL: Oculus ActiveRuntime + lingering vrserver.exe MUST stay on native Oculus!
        const RuntimeRoutingDecision oculusKeep = DecideInitialRuntimeRouting(
            "auto",
            "C:\\Program Files\\Oculus\\Support\\oculus-runtime\\oculus_openxr_64.json",
            lingeringSteamVr,
            false);
        assert(!oculusKeep.shouldSetEnv);
        assert(oculusKeep.targetRuntime == OpenXrRuntimeKind::Oculus);

        // CRITICAL: WMR ActiveRuntime + lingering vrserver.exe MUST stay on WMR!
        const RuntimeRoutingDecision wmrKeep = DecideInitialRuntimeRouting(
            "auto",
            "C:\\Windows\\System32\\MixedRealityRuntime.json",
            lingeringSteamVr,
            false);
        assert(!wmrKeep.shouldSetEnv);
        assert(wmrKeep.targetRuntime == OpenXrRuntimeKind::WMR);

        // PICO Connect ActiveRuntime + active SteamVR MUST auto-route to SteamVR to prevent stream hijack!
        const RuntimeRoutingDecision picoReroute = DecideInitialRuntimeRouting(
            "auto",
            "C:\\Program Files\\PICO Connect\\openxr\\picostreaming-openxr.json",
            lingeringSteamVr,
            false);
        assert(picoReroute.shouldSetEnv);
        assert(picoReroute.targetRuntime == OpenXrRuntimeKind::SteamVR);

        // PICO Connect ActiveRuntime WITHOUT SteamVR running MUST stay on native PICO Connect!
        ActiveCompositorSnapshot picoOnly{};
        picoOnly.picoConnectRunning = true;
        const RuntimeRoutingDecision picoKeep = DecideInitialRuntimeRouting(
            "auto",
            "C:\\Program Files\\PICO Connect\\openxr\\picostreaming-openxr.json",
            picoOnly,
            false);
        assert(!picoKeep.shouldSetEnv);
        assert(picoKeep.targetRuntime == OpenXrRuntimeKind::Pico);

        // Explicit bf1vr.ini selection overrides ActiveRuntime
        const RuntimeRoutingDecision explicitVdxr = DecideInitialRuntimeRouting(
            "vdxr",
            "C:\\Program Files (x86)\\Steam\\steamapps\\common\\SteamVR\\steamxr_win64.json",
            lingeringSteamVr,
            false);
        assert(explicitVdxr.shouldSetEnv);
        assert(explicitVdxr.targetRuntime == OpenXrRuntimeKind::VDXR);

        // External user XR_RUNTIME_JSON is respected under auto mode
        const RuntimeRoutingDecision userEnv = DecideInitialRuntimeRouting(
            "auto",
            "C:\\Program Files\\PICO Connect\\openxr\\picostreaming-openxr.json",
            lingeringSteamVr,
            true);
        assert(!userEnv.shouldSetEnv);
    }

    // 4. Fallback retry eligibility & priority ordering (VD -> SteamVR -> Oculus -> PICO)
    {
        assert(ShouldRetryWithFallbackRuntime(XR_ERROR_FORM_FACTOR_UNAVAILABLE)); // -35
        assert(ShouldRetryWithFallbackRuntime(XR_ERROR_RUNTIME_FAILURE));         // -2
        assert(ShouldRetryWithFallbackRuntime(XR_ERROR_RUNTIME_UNAVAILABLE));     // -51
        assert(!ShouldRetryWithFallbackRuntime(XR_SUCCESS));
        assert(!ShouldRetryWithFallbackRuntime(XR_ERROR_VALIDATION_FAILURE));

        ActiveCompositorSnapshot allLive{ true, true, true, true };
        const auto candsAfterSteam = BuildFallbackRuntimeCandidates(OpenXrRuntimeKind::SteamVR, allLive);
        assert(candsAfterSteam.size() == 3);
        assert(candsAfterSteam[0] == OpenXrRuntimeKind::VDXR);
        assert(candsAfterSteam[1] == OpenXrRuntimeKind::Oculus);
        assert(candsAfterSteam[2] == OpenXrRuntimeKind::Pico);

        const auto candsAfterVdxr = BuildFallbackRuntimeCandidates(OpenXrRuntimeKind::VDXR, allLive);
        assert(candsAfterVdxr.size() == 3);
        assert(candsAfterVdxr[0] == OpenXrRuntimeKind::SteamVR);
        assert(candsAfterVdxr[1] == OpenXrRuntimeKind::Oculus);
        assert(candsAfterVdxr[2] == OpenXrRuntimeKind::Pico);
    }

    std::cout << "[PASS] TestOpenXrRuntimeConfigAndSmartRouting" << std::endl;
}

static void TestControllerPitchPresetsAndViveWandPartition() {
    // 1. Per-(Runtime + Controller Profile) natural barrel pitch preset table
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("SteamVR/OpenXR", "/interaction_profiles/oculus/touch_controller"), -45.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("SteamVR/OpenXR", "/interaction_profiles/bytedance/pico4_controller"), -45.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("VirtualDesktopXR", "/interaction_profiles/oculus/touch_controller"), -34.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("Oculus", "/interaction_profiles/oculus/touch_controller"), -34.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("PICO OpenXR", "/interaction_profiles/bytedance/pico4_controller"), -38.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("SteamVR/OpenXR", "/interaction_profiles/valve/index_controller"), -40.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("Windows Mixed Reality", "/interaction_profiles/microsoft/motion_controller"), -35.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("SteamVR/OpenXR", "/interaction_profiles/hp/mixed_reality_controller"), -35.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("SteamVR/OpenXR", "/interaction_profiles/htc/vive_controller"), -42.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("SteamVR/OpenXR", "/interaction_profiles/htc/vive_cosmos_controller"), -36.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("SteamVR/OpenXR", "/interaction_profiles/htc/vive_focus3_controller"), -36.0f, 1e-4f));
    assert(FloatNear(XrActions::ComputeNaturalBarrelPitchPresetDeg("", "<none>"), -45.0f, 1e-4f));

    // 2. Verify effective barrel pitch = presetBasePitchDeg + cfg.weaponAimPitchOffsetDeg
    {
        const float degToRad = DirectX::XM_PI / 180.0f;
        // VDXR Quest Touch natural grip points +34 deg upward; preset -34 deg must yield dead-level horizontal (0, 0, -1)
        const XrQuaternionf vdxrGripQuat = XMToXrQuaternion(XMQuaternionRotationAxis(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), 34.0f * degToRad));
        xr::HandPoseState vdxrGrip{};
        vdxrGrip.isActive = true;
        vdxrGrip.isPoseValid = true;
        vdxrGrip.pose = XrPosef{ vdxrGripQuat, XrVector3f{ 0.15f, 1.35f, -0.30f } };
        vdxrGrip.naturalBarrelPitchDeg = -34.0f;
        xr::HandPoseState emptyAim{};

        VRConfig cfg{};
        cfg.weaponAimPitchOffsetDeg = 0.0f;
        const XrPosef levelPose = VRInputMapper::BuildBaseRightWeaponPose(vdxrGrip, emptyAim, cfg);
        const XMVECTOR levelFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f),
            XMMatrixRotationQuaternion(XrQuaternionToXM(levelPose.orientation)));
        assert(FloatNear(XMVectorGetY(levelFwd), 0.0f, 1e-3f));
        assert(FloatNear(XMVectorGetZ(levelFwd), -1.0f, 1e-3f));

        // Adding user +6 deg ergonomic pitch offset produces +6 deg upward elevation from level
        cfg.weaponAimPitchOffsetDeg = 6.0f;
        const XrPosef tiltedPose = VRInputMapper::BuildBaseRightWeaponPose(vdxrGrip, emptyAim, cfg);
        const XMVECTOR tiltedFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f),
            XMMatrixRotationQuaternion(XrQuaternionToXM(tiltedPose.orientation)));
        assert(FloatNear(XMVectorGetY(tiltedFwd), std::sin(6.0f * degToRad), 1e-3f));

        // Left-hand pitch parity using HandPoseState::naturalBarrelPitchDeg (3/4-arg VRGamePresenter call signature)
        xr::HandPoseState picoLeftGrip = vdxrGrip;
        picoLeftGrip.pose.orientation = XMToXrQuaternion(XMQuaternionRotationAxis(XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f), 38.0f * degToRad));
        picoLeftGrip.naturalBarrelPitchDeg = -38.0f;
        cfg.weaponAimPitchOffsetDeg = 0.0f;
        const XrPosef leftLevel = VRInputMapper::BuildBaseLeftWeaponPose(picoLeftGrip, emptyAim, cfg);
        const XMVECTOR leftFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f),
            XMMatrixRotationQuaternion(XrQuaternionToXM(leftLevel.orientation)));
        assert(FloatNear(XMVectorGetY(leftFwd), 0.0f, 1e-3f));
        assert(FloatNear(XMVectorGetZ(leftFwd), -1.0f, 1e-3f));

        // End-to-end flow: ControllerInputState::naturalBarrelPitchDeg -> VRInputMapper::Update
        VRInputMapper mapper;
        VRInputFrameInput frameIn{};
        frameIn.deltaTimeSeconds = 1.0f / 120.0f;
        frameIn.hmdPoseValid = true;
        frameIn.isOneHandedWeapon = true;
        frameIn.rightHandPose = { true, true, XrPosef{ vdxrGripQuat, XrVector3f{ 0.15f, 1.35f, -0.30f } } }; // default -45 on pose
        frameIn.rightInput.naturalBarrelPitchDeg = -34.0f; // VDXR preset carried via ControllerInputState
        const VRInputFrameOutput frameOut = mapper.Update(frameIn, cfg);
        assert(frameOut.effectiveRightWeaponPoseValid);
        const XMVECTOR outFwd = XMVector3TransformNormal(
            XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f),
            XMMatrixRotationQuaternion(XrQuaternionToXM(frameOut.effectiveRightWeaponPose.orientation)));
        assert(FloatNear(XMVectorGetY(outFwd), 0.0f, 1e-3f));
        assert(FloatNear(XMVectorGetZ(outFwd), -1.0f, 1e-3f));
    }

    // 3. HTC Vive Wand trackpad bottom-quadrant click partitioning
    {
        xr::ControllerInputState bottomClick{};
        bottomClick.thumbstick = XrVector2f{ 0.10f, -0.75f };
        bottomClick.thumbstickClick = true;
        XrActions::ApplyViveWandTrackpadPartition(bottomClick);
        assert(bottomClick.primaryButton == true);
        assert(bottomClick.thumbstickClick == false);

        xr::ControllerInputState centerClick{};
        centerClick.thumbstick = XrVector2f{ 0.0f, 0.0f };
        centerClick.thumbstickClick = true;
        XrActions::ApplyViveWandTrackpadPartition(centerClick);
        assert(centerClick.primaryButton == false);
        assert(centerClick.thumbstickClick == true);

        xr::ControllerInputState sideClick{};
        sideClick.thumbstick = XrVector2f{ 0.70f, -0.60f };
        sideClick.thumbstickClick = true;
        XrActions::ApplyViveWandTrackpadPartition(sideClick);
        assert(sideClick.primaryButton == false);
        assert(sideClick.thumbstickClick == true);
    }

    std::cout << "[PASS] TestControllerPitchPresetsAndViveWandPartition" << std::endl;
}

static void TestWave12_1CabinClampLeashAndVehicleXInputRouting() {
    // 1. 0.22m Hard Spherical Cabin Clamp preserving exact stereo IPD vector (rightEye - leftEye) & 360-deg rotation
    {
        const XrVector3f recenterPos{ 1.0f, 1.50f, -2.0f };
        const XrQuaternionf headRot = YawQuat(1.23f);

        // 1a. Inside 0.22m sphere (0.15m offset) -> 100% untouched
        {
            const XrVector3f headInside{ 1.12f, 1.59f, -2.0f }; // dist = 0.15m <= 0.22m
            const XrPosef leftIn{  headRot, { headInside.x - 0.0315f, headInside.y, headInside.z + 0.005f } };
            const XrPosef rightIn{ headRot, { headInside.x + 0.0315f, headInside.y, headInside.z - 0.005f } };
            const XrPosef leftOut  = ClampEyeStagePoseToHeadSphere(leftIn,  headInside, recenterPos, 0.22f);
            const XrPosef rightOut = ClampEyeStagePoseToHeadSphere(rightIn, headInside, recenterPos, 0.22f);
            assert(FloatNear(leftOut.position.x,  leftIn.position.x,  1e-6f));
            assert(FloatNear(leftOut.position.y,  leftIn.position.y,  1e-6f));
            assert(FloatNear(leftOut.position.z,  leftIn.position.z,  1e-6f));
            assert(FloatNear(rightOut.position.x, rightIn.position.x, 1e-6f));
            assert(FloatNear(rightOut.position.y, rightIn.position.y, 1e-6f));
            assert(FloatNear(rightOut.position.z, rightIn.position.z, 1e-6f));
        }

        // 1b. Outside 0.22m sphere (0.50m lean out of tank) -> head center clamped to exact 0.22m, IPD preserved bit-for-bit!
        {
            const XrVector3f headFar{ 1.30f, 1.50f, -2.40f }; // offset = (+0.30, 0, -0.40), dist = 0.50m > 0.22m
            const XrVector3f ipdHalf{ 0.025f, 0.003f, -0.020f };
            const XrPosef leftIn{  headRot, { headFar.x - ipdHalf.x, headFar.y - ipdHalf.y, headFar.z - ipdHalf.z } };
            const XrPosef rightIn{ headRot, { headFar.x + ipdHalf.x, headFar.y + ipdHalf.y, headFar.z + ipdHalf.z } };

            const XrPosef leftOut  = ClampEyeStagePoseToHeadSphere(leftIn,  headFar, recenterPos, 0.22f);
            const XrPosef rightOut = ClampEyeStagePoseToHeadSphere(rightIn, headFar, recenterPos, 0.22f);

            const float midX = 0.5f * (leftOut.position.x + rightOut.position.x) - recenterPos.x;
            const float midY = 0.5f * (leftOut.position.y + rightOut.position.y) - recenterPos.y;
            const float midZ = 0.5f * (leftOut.position.z + rightOut.position.z) - recenterPos.z;
            const float clampedDist = std::sqrt(midX * midX + midY * midY + midZ * midZ);
            assert(FloatNear(clampedDist, 0.22f, 1e-5f));
            assert(FloatNear(midX,  0.22f * (0.30f / 0.50f), 1e-5f));
            assert(FloatNear(midY,  0.0f, 1e-5f));
            assert(FloatNear(midZ, -0.22f * (0.40f / 0.50f), 1e-5f));

            // Exact stereo IPD vector preserved
            assert(FloatNear(rightOut.position.x - leftOut.position.x, rightIn.position.x - leftIn.position.x, 1e-6f));
            assert(FloatNear(rightOut.position.y - leftOut.position.y, rightIn.position.y - leftIn.position.y, 1e-6f));
            assert(FloatNear(rightOut.position.z - leftOut.position.z, rightIn.position.z - leftIn.position.z, 1e-6f));
            // Rotation preserved untouched
            assert(FloatNear(leftOut.orientation.y, headRot.y, 1e-6f) && FloatNear(leftOut.orientation.w, headRot.w, 1e-6f));

            // Cross-check ComputeClampedStageRecenterOrigin produces identical eye-world positions as ClampEyeStagePoseToHeadSphere!
            const XrVector3f effOrigin = ComputeClampedStageRecenterOrigin(headFar, recenterPos, 0.22f);
            const XMFLOAT3 basePos{ 10.0f, 3.0f, -5.0f };
            const XMMATRIX mViaOriginL = FrostbiteRenderView::ComposeEyeWorldMatrix(leftIn,  effOrigin,   0.4f, 0.0f, basePos, 0.8f);
            const XMMATRIX mViaPoseL   = FrostbiteRenderView::ComposeEyeWorldMatrix(leftOut, recenterPos, 0.4f, 0.0f, basePos, 0.8f);
            const XMMATRIX mViaOriginR = FrostbiteRenderView::ComposeEyeWorldMatrix(rightIn, effOrigin,   0.4f, 0.0f, basePos, 0.8f);
            const XMMATRIX mViaPoseR   = FrostbiteRenderView::ComposeEyeWorldMatrix(rightOut,recenterPos, 0.4f, 0.0f, basePos, 0.8f);
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    assert(FloatNear(mViaOriginL.r[r].m128_f32[c], mViaPoseL.r[r].m128_f32[c], 1e-4f));
                    assert(FloatNear(mViaOriginR.r[r].m128_f32[c], mViaPoseR.r[r].m128_f32[c], 1e-4f));
                }
            }
            // Verify world-space binocular IPD distance == original physical IPD
            const XMVECTOR worldDelta = XMVectorSubtract(mViaOriginR.r[3], mViaOriginL.r[3]);
            const float origIpd = 2.0f * std::sqrt(ipdHalf.x * ipdHalf.x + ipdHalf.y * ipdHalf.y + ipdHalf.z * ipdHalf.z);
            assert(FloatNear(XMVectorGetX(XMVector3Length(worldDelta)), origIpd, 1e-4f));
        }
    }

    // 2. Vehicle XInput Trigger & Smooth Analog Driving Routing (D1_TransportDriver vs D2/D3/W1/W2/W3 vs W4 vs Infantry)
    {
        // Case A: D1_TransportDriver (InputConcepts_Car) forward gas + steer + fire -> RT=gas, LT=0, LX=antiDeadzone(steer), LY=0, LB=fire
        {
            VirtualGamepadFrameState pad{};
            VRGamePresenter::PopulateDirectHmdXInputDriveAndTriggers(
                VehicleSeatArchetype::D1_TransportDriver, true, false, /*xinputPolled=*/true,
                /*bodyMoveX=*/0.50f, /*bodyMoveY=*/0.80f, /*fireAllowed=*/true, /*zoom=*/false, pad);
            assert(pad.thumbLX > 0.50f && pad.thumbLX < 1.0f);
            assert(FloatNear(pad.thumbLY, 0.0f, 1e-6f));
            assert(FloatNear(pad.rightTrigger, 0.80f, 1e-5f));
            assert(FloatNear(pad.leftTrigger,  0.0f,  1e-5f));
            assert((pad.heldButtons & kXInputBtnLeftShoulder) != 0);
        }

        // Case A2: D1_TransportDriver reverse/brake without fire -> RT=0, LT=0.65, LB=0
        {
            VirtualGamepadFrameState pad{};
            VRGamePresenter::PopulateDirectHmdXInputDriveAndTriggers(
                VehicleSeatArchetype::D1_TransportDriver, true, false, /*xinputPolled=*/true,
                /*bodyMoveX=*/-0.40f, /*bodyMoveY=*/-0.65f, /*fireAllowed=*/false, /*zoom=*/true, pad);
            assert(pad.thumbLX < -0.40f);
            assert(FloatNear(pad.thumbLY, 0.0f, 1e-6f));
            assert(FloatNear(pad.rightTrigger, 0.0f,  1e-5f));
            assert(FloatNear(pad.leftTrigger,  0.65f, 1e-5f));
            assert((pad.heldButtons & kXInputBtnLeftShoulder) == 0);
        }

        // Case B: D2_CombatDriver, D3_HoverAirshipPilot, W1_OpenPintle, W2_DampedTurret, W3_IndirectArtillery -> RT=fire, LT=zoom, LX/LY=analog drive
        const VehicleSeatArchetype caseBArchetypes[] = {
            VehicleSeatArchetype::D2_CombatDriver,
            VehicleSeatArchetype::D3_HoverAirshipPilot,
            VehicleSeatArchetype::W1_OpenPintle,
            VehicleSeatArchetype::W2_DampedTurret,
            VehicleSeatArchetype::W3_IndirectArtillery,
        };
        for (VehicleSeatArchetype arch : caseBArchetypes) {
            VirtualGamepadFrameState pad{};
            VRGamePresenter::PopulateDirectHmdXInputDriveAndTriggers(
                arch, true, false, /*xinputPolled=*/true,
                /*bodyMoveX=*/-0.50f, /*bodyMoveY=*/0.75f, /*fireAllowed=*/true, /*zoom=*/true, pad);
            assert(FloatNear(pad.rightTrigger, 1.0f, 1e-5f));
            assert(FloatNear(pad.leftTrigger,  1.0f, 1e-5f));
            assert(pad.thumbLX < -0.50f);
            assert(pad.thumbLY >  0.75f);
            assert((pad.heldButtons & kXInputBtnLeftShoulder) == 0);
        }

        // Case C: Controlled vehicle seat when xinputPolled == false -> zeros XInput triggers & sticks (IKeyboard fallback owns drive)
        {
            VirtualGamepadFrameState pad{};
            VRGamePresenter::PopulateDirectHmdXInputDriveAndTriggers(
                VehicleSeatArchetype::D2_CombatDriver, true, false, /*xinputPolled=*/false,
                0.50f, 0.80f, true, true, pad);
            assert(FloatNear(pad.rightTrigger, 0.0f, 1e-6f));
            assert(FloatNear(pad.leftTrigger,  0.0f, 1e-6f));
            assert(FloatNear(pad.thumbLX,      0.0f, 1e-6f));
            assert(FloatNear(pad.thumbLY,      0.0f, 1e-6f));
        }

        // Case D: W4 passenger -> thumbLX/LY == 0, RT=fire, LT=zoom
        {
            VirtualGamepadFrameState pad{};
            VRGamePresenter::PopulateDirectHmdXInputDriveAndTriggers(
                VehicleSeatArchetype::W4_InfantryPassenger, false, true, /*xinputPolled=*/true,
                0.50f, 0.80f, true, true, pad);
            assert(FloatNear(pad.thumbLX, 0.0f, 1e-6f));
            assert(FloatNear(pad.thumbLY, 0.0f, 1e-6f));
            assert(FloatNear(pad.rightTrigger, 1.0f, 1e-5f));
            assert(FloatNear(pad.leftTrigger,  1.0f, 1e-5f));
        }
    }

    // 3. StaticCamera / !hasVisible1pGunAndHands Enclosed Vehicle MGs -> W2_DampedTurret vs AnimatedSoldierCamera Open Pintles -> W1_OpenPintle
    {
        // Enclosed / StaticCamera MGs (hasVisible1pGunAndHands = false) MUST classify as W2_DampedTurret even when raw isDamped == false!
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Tank", "Gameplay/Vehicles/MarkV/MarkV", "ID_P_VNAME_MARKV",
            false, 3, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 5, /*hasVisible1pGunAndHands=*/false)
            == VehicleSeatArchetype::W2_DampedTurret);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Tank", "Gameplay/Vehicles/A7V/A7V", "ID_P_VNAME_A7V",
            false, 2, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 6, /*hasVisible1pGunAndHands=*/false)
            == VehicleSeatArchetype::W2_DampedTurret);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "ArmoredCar", "Gameplay/Vehicles/RollsRoyce/ArmoredCar", "ID_P_VNAME_ARMOREDCAR",
            false, 1, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 4, /*hasVisible1pGunAndHands=*/false)
            == VehicleSeatArchetype::W2_DampedTurret);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "ArmoredCar", "Gameplay/Vehicles/Ehrhardt/ArmoredCar", "ID_P_VNAME_ARMOREDCAR",
            false, 3, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 4, /*hasVisible1pGunAndHands=*/false)
            == VehicleSeatArchetype::W2_DampedTurret);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Train", "Gameplay/Vehicles/ArmoredTrain/Train", "ID_P_VNAME_TRAIN",
            false, 2, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 6, /*hasVisible1pGunAndHands=*/false)
            == VehicleSeatArchetype::W2_DampedTurret);

        // Open pintles with visible 3D spade-grips & 1P hands (AnimatedSoldierCamera && Show1pSoldierInEntry -> hasVisible1pGunAndHands = true) stay W1_OpenPintle!
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Stationary", "Gameplay/Vehicles/VickersHMG/Vickers", "ID_P_VNAME_VICKERS",
            true, 0, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 1, /*hasVisible1pGunAndHands=*/true)
            == VehicleSeatArchetype::W1_OpenPintle);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Car", "Gameplay/Vehicles/ScoutCar/ScoutCar", "ID_P_VNAME_SCOUTCAR",
            false, 1, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 3, /*hasVisible1pGunAndHands=*/true)
            == VehicleSeatArchetype::W1_OpenPintle);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Boat", "Gameplay/Vehicles/MAS15/MAS15", "ID_P_VNAME_TORPEDOBOAT",
            false, 1, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 4, /*hasVisible1pGunAndHands=*/true)
            == VehicleSeatArchetype::W1_OpenPintle);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Airship", "Gameplay/Vehicles/ZeppelinL30/ger_zeppelin_l30", "ID_P_VNAME_AIRSHIP",
            false, 2, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 6, /*hasVisible1pGunAndHands=*/true)
            == VehicleSeatArchetype::W1_OpenPintle);
    }

    // 4. IsFull360RotatingTurretSeat + Fixed Observation-Window Yaw Lock (ComposeHullAttitudeWithFixedYawOffset)
    {
        // Fixed-window / casemate / port seats -> MUST return false!
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/A7V/A7V", "", 0));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/A7V/A7V", "", 2));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/MarkV/MarkV", "", 0));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/MarkV/MarkV", "", 1)); // left sponson
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/MarkV/MarkV", "", 3)); // hull port MG
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/StChamond/StChamond", "", 0));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/StChamond/StChamond", "", 2));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D1_TransportDriver, "Gameplay/Vehicles/RollsRoyce/ArmoredCar", "", 0));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/RollsRoyce/ArmoredCar", "", 2)); // hull port
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/Char2C/Char_2C", "", 3)); // hull MG
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/FT17/FT_17", "", 0, 0, "75mm Howitzer", true, false, false, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/PierceArrow/ArtilleryTruck", "", 0, /*slot=*/0, "Cab MG", false, false, false, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/PutilovGarford/Putilov", "", 0, /*slot=*/0, "Cab MG", false, false, false, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/PutilovGarford/Putilov", "", 1));

        // True 360-deg rotating turrets & stationary 360-deg mounts -> MUST return true!
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/FT17/FT_17", "", 0, 0, "37mm Cannon", true, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/RollsRoyce/ArmoredCar", "", 1)); // top turret
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/Char2C/Char_2C", "", 0)); // front turret
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/Char2C/Char_2C", "", 1)); // rear turret
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/PierceArrow/ArtilleryTruck", "", 0, /*slot=*/1, "Cannon", true, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::D2_CombatDriver, "Gameplay/Vehicles/PutilovGarford/Putilov", "", 0, /*slot=*/1, "76mm Cannon", true, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/ArmoredTrain/Train", "", 1));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(VehicleSeatArchetype::W2_DampedTurret, "Gameplay/Vehicles/FK96/FK96", "", 0, 0, nullptr, true, false, /*isStationaryMount=*/true, false));

        // Verify fixed port yaw composition locks cabin yaw to port normal (+90 deg) independent of gun aim swing
        XMFLOAT4X4 hullMat{};
        XMStoreFloat4x4(&hullMat, XMMatrixRotationY(0.40f) * XMMatrixTranslation(20.0f, 3.0f, -15.0f));
        const XMFLOAT3 eyePos(21.0f, 4.2f, -15.5f);
        const XMFLOAT4X4 fixedPortMat = FrostbiteWeaponBridge::ComposeHullAttitudeWithFixedYawOffset(
            hullMat, DirectX::XM_PIDIV2, &eyePos);
        const float relYaw = FrostbiteWeaponBridge::ExtractHullRelativeYawRad(hullMat, fixedPortMat);
        assert(FloatNear(relYaw, DirectX::XM_PIDIV2, 1e-4f));
        assert(FloatNear(fixedPortMat._41, eyePos.x, 1e-5f) &&
               FloatNear(fixedPortMat._42, eyePos.y, 1e-5f) &&
               FloatNear(fixedPortMat._43, eyePos.z, 1e-5f));
    }

    std::cout << "[PASS] TestWave12_1CabinClampLeashAndVehicleXInputRouting" << std::endl;
}

static void TestWave12_2HullYawDampingTurnVignetteAndVehicleMortarShellCam() {
    using namespace DirectX;
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform
    {
        const XMFLOAT3 refPos(220.0f, 65.0f, -140.0f);

        // Local (0,0,0) Identity MUST be rejected when refPos is away from world origin (>4m)
        const XMFLOAT4X4 localIdentity = MakeIdentityFloat4x4();
        assert(!FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(localIdentity, &refPos, 140.0f));

        // Near-origin (<0.5m) rotated matrix MUST also be rejected when refPos is far from origin
        XMFLOAT4X4 nearOriginRot{};
        XMStoreFloat4x4(&nearOriginRot, XMMatrixRotationY(0.8f) * XMMatrixTranslation(0.1f, 0.2f, -0.1f));
        assert(!FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(nearOriginRot, &refPos, 140.0f));

        // Bogus far origin (>140m away from refPos) MUST be rejected
        XMFLOAT4X4 farBogus{};
        XMStoreFloat4x4(&farBogus, XMMatrixRotationY(0.5f) * XMMatrixTranslation(520.0f, 65.0f, -140.0f));
        assert(!FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(farBogus, &refPos, 140.0f));

        // Left-handed / non-orthonormal 3x3 MUST be rejected even when near refPos
        XMFLOAT4X4 leftHanded{};
        XMStoreFloat4x4(&leftHanded, XMMatrixScaling(-1.0f, 1.0f, 1.0f) * XMMatrixTranslation(221.0f, 65.0f, -139.0f));
        assert(!FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(leftHanded, &refPos, 140.0f));

        // Valid nearby right-handed orthonormal hull transform MUST be accepted (including 95m Airship/Train hull offset <= 140m)
        XMFLOAT4X4 validNear{};
        XMStoreFloat4x4(&validNear, XMMatrixRotationZ(0.12f) * XMMatrixRotationX(0.08f) * XMMatrixRotationY(1.15f) * XMMatrixTranslation(222.5f, 64.8f, -138.2f));
        assert(FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(validNear, &refPos, 140.0f));

        XMFLOAT4X4 validAirship{};
        XMStoreFloat4x4(&validAirship, XMMatrixRotationY(-0.75f) * XMMatrixTranslation(310.0f, 85.0f, -140.0f)); // ~92.2m <= 140m
        assert(FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(validAirship, &refPos, 140.0f));
    }

    // 2. SmoothedVehicleAttitudeState: ~4.5 Hz (0.22s) yaw follow, <= 12 deg max lag clamp, 3D pitch/roll accuracy & 180 deg Putilov snap
    {
        SmoothedVehicleAttitudeState att{};
        const float dt = 1.0f / 90.0f;

        // Initialize facing 0.0 rad
        XMFLOAT4X4 m0{};
        XMStoreFloat4x4(&m0, XMMatrixRotationY(0.0f));
        const XMFLOAT4X4 outInit = att.Update(m0, false, 0x3001, 1, dt);
        assert(FloatNear(SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(XMLoadFloat4x4(&outInit)), 0.0f, 1e-4f));
        assert(FloatNear(att.lastYawRateRadPerSec, 0.0f, 1e-6f));

        // 2a. Step target yaw to +0.20 rad (~11.46 deg, inside 12 deg clamp): 1 tick at 4.5 Hz lags smoothly (~4.9% step, NOT 90%!)
        XMFLOAT4X4 mStep{};
        XMStoreFloat4x4(&mStep, XMMatrixRotationY(0.20f));
        const XMFLOAT4X4 outStep1 = att.Update(mStep, false, 0x3001, 1, dt);
        const float yaw1 = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(XMLoadFloat4x4(&outStep1));
        assert(yaw1 > 0.005f && yaw1 < 0.030f);

        // After ~0.22s (20 ticks total), yaw should be ~63% of 0.20 rad (~0.126 rad), smoothly approaching target
        XMFLOAT4X4 outMid = outStep1;
        for (int i = 1; i < 20; ++i) {
            outMid = att.Update(mStep, false, 0x3001, 1, dt);
        }
        const float yawMid = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(XMLoadFloat4x4(&outMid));
        assert(yawMid > 0.10f && yawMid < 0.16f);

        // 2b. Sustained 90 deg/s hard turn for 1.5s -> lag MUST stay clamped <= 12.1 deg on EVERY tick, and yawRate rises smoothly
        att.Reset();
        XMStoreFloat4x4(&m0, XMMatrixRotationY(0.0f));
        att.Update(m0, false, 0x3002, 1, dt);
        const float hardTurnRate = 90.0f * kDegToRad; // 1.5708 rad/s
        float curTargetYaw = 0.0f;
        float maxObservedLagDeg = 0.0f;
        for (int i = 0; i < 135; ++i) {
            curTargetYaw = SmoothedVehicleAttitudeState::WrapAngleSignedPi(curTargetYaw + hardTurnRate * dt);
            XMFLOAT4X4 mTurn{};
            XMStoreFloat4x4(&mTurn, XMMatrixRotationY(curTargetYaw));
            const XMFLOAT4X4 outTurn = att.Update(mTurn, false, 0x3002, 1, dt);
            const float outYaw = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(XMLoadFloat4x4(&outTurn));
            const float lagDeg = std::fabs(SmoothedVehicleAttitudeState::WrapAngleSignedPi(curTargetYaw - outYaw)) / kDegToRad;
            assert(lagDeg <= 12.1f);
            if (lagDeg > maxObservedLagDeg) {
                maxObservedLagDeg = lagDeg;
            }
        }
        assert(maxObservedLagDeg >= 11.5f && maxObservedLagDeg <= 12.1f); // actively engaged the 12 deg clamp
        assert(att.lastYawRateRadPerSec > 1.30f && att.lastYawRateRadPerSec < 1.75f);

        // 2c. 180-deg single-tick Putilov-Garford slot flip -> snaps immediately to rear yaw with lastYawRateRadPerSec == 0.0f!
        const float flippedYaw = SmoothedVehicleAttitudeState::WrapAngleSignedPi(curTargetYaw + XM_PI);
        XMFLOAT4X4 mFlip{};
        XMStoreFloat4x4(&mFlip, XMMatrixRotationY(flippedYaw));
        const XMFLOAT4X4 outFlip = att.Update(mFlip, false, 0x3002, 1, dt);
        const float yawAfterFlip = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(XMLoadFloat4x4(&outFlip));
        assert(std::fabs(SmoothedVehicleAttitudeState::WrapAngleSignedPi(flippedYaw - yawAfterFlip)) < 1e-3f);
        assert(FloatNear(att.lastYawRateRadPerSec, 0.0f, 1e-6f));

        // 2d. Combined 3D pitch (14 deg) + roll (18 deg) + yaw (1.10 rad) convergence accuracy without gimbal lock
        att.Reset();
        XMStoreFloat4x4(&m0, XMMatrixRotationY(0.20f));
        att.Update(m0, false, 0x3003, 1, dt);
        const float tgtPitch = 14.0f * kDegToRad;
        const float tgtRoll  = 18.0f * kDegToRad;
        const float tgtYaw   = 1.10f;
        XMFLOAT4X4 m3D{};
        XMStoreFloat4x4(&m3D, XMMatrixRotationZ(tgtRoll) * XMMatrixRotationX(tgtPitch) * XMMatrixRotationY(tgtYaw));
        XMFLOAT4X4 out3D{};
        for (int i = 0; i < 200; ++i) { // ~2.22s convergence
            out3D = att.Update(m3D, false, 0x3003, 1, dt);
        }
        float convPitch = 0.0f, convRoll = 0.0f;
        FrostbiteWeaponBridge::ExtractPitchRollFromCameraMatrix(out3D, convPitch, convRoll);
        const float convYaw = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(XMLoadFloat4x4(&out3D));
        assert(FloatNear(convYaw,   tgtYaw,   0.01f));
        assert(FloatNear(convPitch, tgtPitch, 0.01f));
        assert(FloatNear(convRoll,  tgtRoll,  0.01f));
    }

    // 3. ComputeVehicleRollComfortVignette: slow turn 0.0f, fast turn smooth ramp <= 0.82f, steep roll 1.0f
    {
        assert(FloatNear(ComputeVehicleRollComfortVignette(0.0f, 0.0f, 0.20f), 0.0f, 1e-6f));
        assert(FloatNear(ComputeVehicleRollComfortVignette(0.0f, 0.0f, 0.35f), 0.0f, 1e-6f));
        const float vFastTurn = ComputeVehicleRollComfortVignette(0.0f, 0.0f, 0.95f);
        assert(vFastTurn > 0.45f && vFastTurn <= 0.82f);
        const float vMaxTurn = ComputeVehicleRollComfortVignette(0.0f, 0.0f, 2.00f);
        assert(FloatNear(vMaxTurn, 0.82f, 1e-5f));
        assert(FloatNear(ComputeVehicleRollComfortVignette(25.0f * kDegToRad, 0.0f, 0.20f), 1.0f, 1e-5f));
    }

    // 4. StepMortarShellCameraAndBlinkState with isVehicleIndirectArtillery = true (Mortar Landship / Artillery Truck)
    {
        FrostbiteWeaponBridge::MortarRuntimeState st{};
        const uintptr_t entryPtr = 0x77001122ULL;
        const float dt = 1.0f / 60.0f;

        // 4a. Drive Mortar Landship 80m horizontally while climbing a +12m hill -> MUST NOT false-trigger inShellCamera!
        XMFLOAT3 hullPos(100.0f, 10.0f, -50.0f);
        XMFLOAT3 seatCamPos(100.0f, 12.1f, -50.0f);
        for (int i = 0; i <= 120; ++i) {
            const float frac = static_cast<float>(i) / 120.0f;
            hullPos    = XMFLOAT3(100.0f + 80.0f * frac, 10.0f + 12.0f * frac, -50.0f);
            seatCamPos = XMFLOAT3(hullPos.x, hullPos.y + 2.1f, hullPos.z);
            FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
                st, entryPtr, /*inDeployedMortar=*/true, /*firedShotThisTick=*/false,
                seatCamPos, hullPos, 0.4f, dt, /*isUavOrProjectileCamera=*/false, /*isVehicleIndirectArtillery=*/true);
            assert(!st.inShellCamera);
            assert(FloatNear(st.blinkFadeAlpha, 0.0f, 1e-5f));
        }

        // 4b. Fire a mortar round -> shell camera climbs > 3.5m above rest eye -> enters inShellCamera + blinkFadeAlpha == 1.0f!
        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            st, entryPtr, true, /*firedShotThisTick=*/true,
            seatCamPos, hullPos, 0.4f, dt, false, true);
        const XMFLOAT3 aerialCamPos(hullPos.x + 8.0f, seatCamPos.y + 6.5f, hullPos.z + 12.0f);
        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            st, entryPtr, true, false,
            aerialCamPos, hullPos, 0.4f, dt, /*isUavOrProjectileCamera=*/false, true);
        assert(st.inShellCamera);
        assert(FloatNear(st.blinkFadeAlpha, 1.0f, 1e-5f));

        // Step through 0.095s hold + 0.38s iris-open decay -> smooth monotonic decay to 0.0f while remaining inShellCamera
        float prevAlpha = st.blinkFadeAlpha;
        bool sawMidDecay = false;
        for (int i = 0; i < 40; ++i) { // ~0.67s > 0.095 + 0.38s
            FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
                st, entryPtr, true, false,
                XMFLOAT3(hullPos.x + 15.0f + i * 0.5f, seatCamPos.y + 18.0f, hullPos.z + 25.0f),
                hullPos, 0.4f, dt, /*isUavOrProjectileCamera=*/true, true);
            assert(st.inShellCamera);
            assert(st.blinkFadeAlpha <= prevAlpha + 1e-5f);
            if (st.blinkFadeAlpha > 0.15f && st.blinkFadeAlpha < 0.85f) {
                sawMidDecay = true;
            }
            prevAlpha = st.blinkFadeAlpha;
        }
        assert(sawMidDecay);
        assert(FloatNear(st.blinkFadeAlpha, 0.0f, 1e-5f));

        // 4c. Return to 1P cabin -> triggers exit blink cut (blinkFadeAlpha == 1.0f) and exits inShellCamera!
        FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
            st, entryPtr, true, false,
            seatCamPos, hullPos, 0.4f, dt, /*isUavOrProjectileCamera=*/false, true);
        assert(!st.inShellCamera);
        assert(FloatNear(st.blinkFadeAlpha, 1.0f, 1e-5f));

        // Exit iris decays cleanly back to 0.0f in cabin
        for (int i = 0; i < 40; ++i) {
            FrostbiteWeaponBridge::StepMortarShellCameraAndBlinkState(
                st, entryPtr, true, false,
                seatCamPos, hullPos, 0.4f, dt, false, true);
        }
        assert(!st.inShellCamera);
        assert(FloatNear(st.blinkFadeAlpha, 0.0f, 1e-5f));
    }

    std::cout << "[PASS] TestWave12_2HullYawDampingTurnVignetteAndVehicleMortarShellCam" << std::endl;
}

static void TestWave13FixedWingSquareGateAirframeLoopPigeonAndCavalry() {
    using namespace bf1vr;
    using namespace bf1vr::input;
    using namespace bf1vr::bf1;
    using namespace bf1vr::render;
    using namespace DirectX;
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. VRInputMapper::MapCircularStickToSquareGate (45 deg = 100% rudder + 100% throttle, zero cardinal bleed)
    {
        const XrVector2f c0 = VRInputMapper::MapCircularStickToSquareGate({ 0.0f, 0.0f });
        assert(FloatNear(c0.x, 0.0f, 1e-6f) && FloatNear(c0.y, 0.0f, 1e-6f));

        const XrVector2f north = VRInputMapper::MapCircularStickToSquareGate({ 0.0f, 1.0f });
        assert(FloatNear(north.x, 0.0f, 1e-5f) && FloatNear(north.y, 1.0f, 1e-5f));

        const XrVector2f east = VRInputMapper::MapCircularStickToSquareGate({ 1.0f, 0.0f });
        assert(FloatNear(east.x, 1.0f, 1e-5f) && FloatNear(east.y, 0.0f, 1e-5f));

        const XrVector2f diag45 = VRInputMapper::MapCircularStickToSquareGate({ 0.70710678f, 0.70710678f });
        assert(FloatNear(diag45.x, 1.0f, 1e-4f) && FloatNear(diag45.y, 1.0f, 1e-4f));

        const XrVector2f diag135 = VRInputMapper::MapCircularStickToSquareGate({ -0.70710678f, 0.70710678f });
        assert(FloatNear(diag135.x, -1.0f, 1e-4f) && FloatNear(diag135.y, 1.0f, 1e-4f));

        const XrVector2f diag225 = VRInputMapper::MapCircularStickToSquareGate({ -0.70710678f, -0.70710678f });
        assert(FloatNear(diag225.x, -1.0f, 1e-4f) && FloatNear(diag225.y, -1.0f, 1e-4f));

        // Verify D4 Fixed-Wing Pilot end-to-end mapper: 45-deg Left Stick -> (1, 1) AND Right Stick has zero 0.40x LT attenuation!
        VRConfig cfg{};
        VRInputMapper mapper;
        VRInputFrameInput in{};
        in.deltaTimeSeconds = 1.0f / 90.0f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.55f, 0.0f } };
        in.hmdPoseValid = true;
        in.inVehicleOrTurret = true;
        in.inVehicleDriver = true;
        in.inFixedWingPilot = true;
        in.mountedWeaponHasOpticalScope = true;
        in.leftInput.thumbstick = { 0.70710678f, 0.70710678f };
        in.rightInput.thumbstick = { 1.0f, 0.0f };
        in.leftInput.trigger = 0.0f;
        const auto outNoLt = mapper.Update(in, cfg);
        assert(FloatNear(outNoLt.vehicleDriveStick.x, 1.0f, 1e-4f));
        assert(FloatNear(outNoLt.vehicleDriveStick.y, 1.0f, 1e-4f));
        assert(FloatNear(outNoLt.turretAimStick.x, 1.0f, 1e-4f));

        in.leftInput.trigger = 0.95f; // holding LT gunsight must NOT attenuate flight stick by 0.40x
        const auto outWithLt = mapper.Update(in, cfg);
        assert(FloatNear(outWithLt.turretAimStick.x, 1.0f, 1e-4f));
        assert(outWithLt.opticalScopeActive == true);
        assert(outWithLt.aircraftDownwardBombSightActive == false);
    }

    // 2. VRInputMapper::UpdateAircraftDownwardBombSightLatch (Wave 13.1 pure-LT default + optional requireHeadLookDown hysteresis)
    {
        // Default (requireHeadLookDown == false): pure LT-gated, zero head-down pitch requirement!
        assert(VRInputMapper::UpdateAircraftDownwardBombSightLatch(false, true, /*lt=*/true, /*pitchDeg=*/0.0f));
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(false, true, /*lt=*/false, /*pitchDeg=*/-35.0f));
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(true, false, /*lt=*/true, /*pitchDeg=*/0.0f));

        // Optional requireHeadLookDown == true preserves legacy pitch hysteresis (-28 deg engage / -20 deg release)
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(false, true, /*lt=*/true, /*pitchDeg=*/0.0f, -28.0f, -20.0f, true));
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(false, true, /*lt=*/false, /*pitchDeg=*/-35.0f, -28.0f, -20.0f, true));
        assert(VRInputMapper::UpdateAircraftDownwardBombSightLatch(false, true, /*lt=*/true, /*pitchDeg=*/-35.0f, -28.0f, -20.0f, true));
        assert(VRInputMapper::UpdateAircraftDownwardBombSightLatch(true, true, /*lt=*/true, /*pitchDeg=*/-24.0f, -28.0f, -20.0f, true));
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(true, true, /*lt=*/true, /*pitchDeg=*/-19.0f, -28.0f, -20.0f, true));
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(true, true, /*lt=*/false, /*pitchDeg=*/-40.0f, -28.0f, -20.0f, true));
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(true, false, /*lt=*/true, /*pitchDeg=*/-40.0f, -28.0f, -20.0f, true));
    }

    // 3. FrostbiteWeaponBridge: Fixed-Wing D4, Airborne W1 Becker, Airship D3 exclusion, 3P War Pigeon, Cavalry D5 & Weapon Predicates
    {
        // Fixed-wing aircraft pilot seats -> D4_FixedWingPilot & IsFixedWingAircraftVehicle == true
        assert(FrostbiteWeaponBridge::IsFixedWingAircraftVehicle("Plane", "Gameplay/Vehicles/SPAD/SPAD_S_XIII", "ID_P_VNAME_FIGHTER", "InputConcepts_Airplane"));
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Plane", "Gameplay/Vehicles/SPAD/SPAD_S_XIII", "ID_P_VNAME_FIGHTER",
            false, 0, "InputConcepts_Airplane", 2, false, false, 1, true)
            == VehicleSeatArchetype::D4_FixedWingPilot);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Plane", "Gameplay/Vehicles/Rumpler/Rumpler_C_I", "ID_P_VNAME_ATTACKPLANE",
            false, 0, "InputConcepts_Airplane", 2, false, false, 2, true)
            == VehicleSeatArchetype::D4_FixedWingPilot);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Plane", "Gameplay/Vehicles/Gotha/Gotha_G_IV", "ID_P_VNAME_BOMBER",
            false, 0, "InputConcepts_Airplane", 2, false, false, 3, true)
            == VehicleSeatArchetype::D4_FixedWingPilot);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Plane", "Gameplay/Vehicles/IlyaMuromets/IlyaMuromets", "ID_P_VNAME_HEAVYBOMBER",
            false, 0, "InputConcepts_Airplane", 2, false, false, 4, true)
            == VehicleSeatArchetype::D4_FixedWingPilot);

        // Bomber open 20mm Becker pintle (hasVisible1pGunAndHands = true, isDamped = false) -> W1_OpenPintle!
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Plane", "Gameplay/Vehicles/Gotha/Gotha_G_IV", "ID_P_VNAME_BOMBER",
            false, 1, "VeniceGunnerInputConcepts", 1, /*isDamped=*/false, false, 3, /*hasVisible1pGunAndHands=*/true)
            == VehicleSeatArchetype::W1_OpenPintle);

        // C-Class Airship uses InputConcepts_Airplane -> MUST remain D3_HoverAirshipPilot (NOT D4!) & IsFixedWingAircraftVehicle == false!
        assert(!FrostbiteWeaponBridge::IsFixedWingAircraftVehicle("Airship", "Gameplay/Vehicles/CClassAirship/c_class_airship", "ID_P_VNAME_AIRSHIP", "InputConcepts_Airplane"));
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Airship", "Gameplay/Vehicles/CClassAirship/c_class_airship", "ID_P_VNAME_AIRSHIP",
            false, 0, "InputConcepts_Airplane", 2, false, false, 4, true)
            == VehicleSeatArchetype::D3_HoverAirshipPilot);

        // 3P War Pigeon (pigeon_sp & pigeon_camera) -> IsWarPigeonVehicle == true, IsFixedWingAircraftVehicle == false, optical sight == None!
        assert(FrostbiteWeaponBridge::IsWarPigeonVehicle("gameplay/vehicles/pigeon/pigeon_sp", "ID_P_VNAME_PIGEON"));
        assert(FrostbiteWeaponBridge::IsWarPigeonVehicle("xpack4/gameplay/gadgets/camerapigeon/pigeon_camera", ""));
        assert(!FrostbiteWeaponBridge::IsWarPigeonVehicle("Gameplay/Vehicles/StChamond/StChamond", "ID_P_VNAME_CHAMOND"));
        assert(!FrostbiteWeaponBridge::IsFixedWingAircraftVehicle("Plane", "gameplay/vehicles/pigeon/pigeon_sp", "ID_P_VNAME_PIGEON", "InputConcepts_Airplane"));
        assert(FrostbiteWeaponBridge::ClassifyVehicleOpticalSightShape(
            VehicleSeatArchetype::D4_FixedWingPilot, true, 32.0f, "gameplay/vehicles/pigeon/pigeon_sp", "pigeon", false)
            == VehicleOpticalSightShape::None);

        // Cavalry Horse (horse & horse_gasmask) -> D5_CavalryRider & optical sight == None!
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Horse", "Gameplay/Vehicles/Horse/horse", "ID_P_VNAME_HORSE",
            false, 0, "InputConcepts_HorseV2", 4, false, false, 1, true)
            == VehicleSeatArchetype::D5_CavalryRider);
        assert(FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
            "Horse", "Gameplay/Vehicles/Horse/horse_gasmask", "ID_P_VNAME_HORSE",
            false, 0, "InputConcepts_HorseV2", 4, false, false, 1, true)
            == VehicleSeatArchetype::D5_CavalryRider);
        assert(FrostbiteWeaponBridge::ClassifyVehicleOpticalSightShape(
            VehicleSeatArchetype::D5_CavalryRider, true, 35.0f, "Gameplay/Vehicles/Horse/horse", "winchester", false)
            == VehicleOpticalSightShape::None);

        // Aircraft downward bomb predicate vs forward weapons/gadgets
        assert(FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_50kg_bomb_firing"));
        assert(FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_cluster_bombs"));
        assert(FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_ranken_darts_firing"));
        assert(FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_navalmine_firing"));
        assert(!FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("bomber_torpedo_firing"));
        assert(!FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_prieur_rocket_firing"));
        assert(!FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_20mmbecker_firing_bomber"));
        assert(!FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_flare_spotting"));
        assert(!FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_quick_repair"));
        assert(!FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon("airplane_speed_boost"));

        // Cavalry melee weapon predicate
        assert(FrostbiteWeaponBridge::IsCavalryMeleeWeaponName("cavalry_saber"));
        assert(FrostbiteWeaponBridge::IsCavalryMeleeWeaponName("cavalry_lance_charge"));
        assert(FrostbiteWeaponBridge::IsCavalryMeleeWeaponName("ottoman_sword"));
        assert(!FrostbiteWeaponBridge::IsCavalryMeleeWeaponName("winchester_1895_cavalry"));
    }

    // 4. SmoothedVehicleAttitudeState with isFull3DAirframe = true: full 360-deg vertical pitch loop crossing +90 deg zenith with ZERO 180-deg yaw flip!
    {
        SmoothedVehicleAttitudeState airAtt{};
        const float dt = 1.0f / 90.0f;
        XMFLOAT4X4 mInit{};
        XMStoreFloat4x4(&mInit, XMMatrixRotationX(0.0f));
        XMFLOAT4X4 prevOut = airAtt.Update(
            mInit, false, 0x4100, 1, dt,
            SmoothedVehicleAttitudeState::kDefaultSmoothHz,
            SmoothedVehicleAttitudeState::kDefaultYawSmoothHz,
            /*isFull3DAirframe=*/true);
        XMVECTOR prevQ = XMQuaternionNormalize(XMLoadFloat4(&airAtt.smoothedQuat));
        XMVECTOR prevFwd = XMVectorSet(-prevOut._31, -prevOut._32, -prevOut._33, 0.0f);

        bool sawInvertedVignette = false;
        // Sweep 0 -> 360 deg pitch loop in 1-deg steps (explicitly crossing 60 -> 89 -> 90 -> 91 -> 180 -> 270 -> 360)
        for (int deg = 1; deg <= 360; ++deg) {
            const float pitchRad = static_cast<float>(deg) * kDegToRad;
            XMFLOAT4X4 mTarget{};
            XMStoreFloat4x4(&mTarget, XMMatrixRotationX(pitchRad));
            const XMFLOAT4X4 outMat = airAtt.Update(
                mTarget, false, 0x4100, 1, dt,
                SmoothedVehicleAttitudeState::kDefaultSmoothHz,
                SmoothedVehicleAttitudeState::kDefaultYawSmoothHz,
                /*isFull3DAirframe=*/true);

            // Verify right-handed orthonormal 3x3
            const XMVECTOR r0 = XMVectorSet(outMat._11, outMat._12, outMat._13, 0.0f);
            const XMVECTOR r1 = XMVectorSet(outMat._21, outMat._22, outMat._23, 0.0f);
            const XMVECTOR r2 = XMVectorSet(outMat._31, outMat._32, outMat._33, 0.0f);
            const float det = XMVectorGetX(XMVector3Dot(r0, XMVector3Cross(r1, r2)));
            assert(FloatNear(det, 1.0f, 1e-3f));

            // Right wing vector must remain +X (1, 0, 0) throughout the entire loop — ZERO 180-deg yaw flip across +-90 deg zenith!
            assert(FloatNear(outMat._11, 1.0f, 1e-3f));
            assert(std::fabs(outMat._12) < 1e-3f && std::fabs(outMat._13) < 1e-3f);

            // Quaternion geodesic & forward continuity on every tick
            const XMVECTOR curQ = XMQuaternionNormalize(XMLoadFloat4(&airAtt.smoothedQuat));
            const float qDotAbs = std::fabs(XMVectorGetX(XMVector4Dot(prevQ, curQ)));
            assert(qDotAbs > 0.995f);
            const XMVECTOR curFwd = XMVector3Normalize(XMVectorSet(-outMat._31, -outMat._32, -outMat._33, 0.0f));
            const float fwdDot = XMVectorGetX(XMVector3Dot(prevFwd, curFwd));
            assert(fwdDot > 0.99f);

            // Near top of loop (inverted: 170..190 deg), inverted bank + turn rate MUST engage comfort vignette
            if (deg >= 170 && deg <= 190) {
                const float vig = ComputeVehicleRollComfortVignette(
                    std::fabs(airAtt.lastRawRollRad),
                    airAtt.lastRollRateRadPerSec,
                    airAtt.lastYawRateRadPerSec);
                assert(vig > 0.80f);
                sawInvertedVignette = true;
            }

            prevQ = curQ;
            prevFwd = curFwd;
        }
        assert(sawInvertedVignette);
        assert(std::isfinite(airAtt.lastYawRateRadPerSec) && airAtt.lastYawRateRadPerSec > 0.5f);
        assert(std::isfinite(airAtt.lastRollRateRadPerSec) && airAtt.lastRollRateRadPerSec > 0.5f);
    }

    // 5. ComputeCavalrySaddleEyeWorldPos, EvaluateCavalryMeleeSwingTrigger, Leash & XInput D4/D5 Routing
    {
        // 5a. Cavalry anti-bobbing saddle vertical filter: strips 3 Hz +-0.20m gallop bounce while tracking XZ at +2.25m eye height
        float smoothedY = 0.0f;
        const float dt = 1.0f / 90.0f;
        const float horseYaw = 0.0f; // facing -Z
        XMFLOAT4X4 hullMat = MakeIdentityFloat4x4();
        hullMat._41 = 10.0f;
        hullMat._42 = 5.0f;
        hullMat._43 = -20.0f;
        XMFLOAT4X4 saddleMat = hullMat;

        const XMFLOAT3 initEye = FrostbiteWeaponBridge::ComputeCavalrySaddleEyeWorldPos(
            true, saddleMat, true, hullMat, horseYaw, dt, /*resetFilter=*/true, smoothedY);
        assert(FloatNear(initEye.x, 10.0f, 1e-4f));
        assert(FloatNear(initEye.y, 7.25f, 1e-4f));  // hoof Y=5.0 + 2.25m rider eye height
        assert(FloatNear(initEye.z, -20.18f, 1e-4f)); // +0.18m along horse fwd (0, 0, -1)

        float minY = 1e9f, maxY = -1e9f;
        for (int i = 1; i <= 180; ++i) { // 2.0 seconds of 3 Hz +-0.20m gallop bounce while galloping forward
            const float t = static_cast<float>(i) * dt;
            const float bounce = 0.20f * std::sin(XM_2PI * 3.0f * t);
            hullMat._41 = 10.0f;
            hullMat._42 = 5.0f + bounce;
            hullMat._43 = -20.0f - 8.0f * t;
            saddleMat = hullMat;
            const XMFLOAT3 eye = FrostbiteWeaponBridge::ComputeCavalrySaddleEyeWorldPos(
                true, saddleMat, true, hullMat, horseYaw, dt, /*resetFilter=*/false, smoothedY);
            assert(FloatNear(eye.x, hullMat._41, 1e-4f));
            assert(FloatNear(eye.z, hullMat._43 - 0.18f, 1e-4f));
            if (i >= 45) { // steady-state after initial 0.5s transient
                minY = (std::min)(minY, eye.y);
                maxY = (std::max)(maxY, eye.y);
            }
        }
        // Raw bounce is 0.40m peak-to-peak; 4.5 Hz LPF on 3 Hz sine must attenuate peak-to-peak well below 0.15m!
        const float filteredPeakToPeak = maxY - minY;
        assert(filteredPeakToPeak > 0.01f && filteredPeakToPeak < 0.15f);

        // 5b. Physical saber swing detector
        assert(VRInputMapper::EvaluateCavalryMeleeSwingTrigger(1.85f, 1.0f, /*melee=*/true, /*rGrip=*/false, 0.0f, true));
        assert(VRInputMapper::EvaluateCavalryMeleeSwingTrigger(1.30f, 5.0f, /*melee=*/true, /*rGrip=*/false, 0.0f, true));
        assert(!VRInputMapper::EvaluateCavalryMeleeSwingTrigger(1.10f, 2.0f, /*melee=*/true, /*rGrip=*/false, 0.0f, true));
        assert(!VRInputMapper::EvaluateCavalryMeleeSwingTrigger(2.50f, 6.0f, /*melee=*/false, /*rGrip=*/false, 0.0f, true));
        assert(!VRInputMapper::EvaluateCavalryMeleeSwingTrigger(2.50f, 6.0f, /*melee=*/true, /*rGrip=*/true, 0.0f, true));   // chord active
        assert(!VRInputMapper::EvaluateCavalryMeleeSwingTrigger(2.50f, 6.0f, /*melee=*/true, /*rGrip=*/false, 0.15f, true)); // cooldown active
        assert(!VRInputMapper::EvaluateCavalryMeleeSwingTrigger(2.50f, 6.0f, /*melee=*/true, /*rGrip=*/false, 0.0f, false)); // not re-armed

        // 5c. Seat leash radius: 0.0f on 3P War Pigeon, 0.30f on D4 aircraft & D5 cavalry
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(
            true, false, false, false, false, false, false, false, /*isWarPigeon3P=*/true), 0.0f, 1e-6f));
        assert(FloatNear(VRGamePresenter::ComputeVehicleSeatLeashRadiusMeters(
            true, false, false, false, false, false, false, false, /*isWarPigeon3P=*/false), 0.30f, 1e-6f));

        // 5d. XInput routing for D4_FixedWingPilot & D5_CavalryRider (including Gallop Sprint L3)
        {
            VirtualGamepadFrameState padD4{};
            VRGamePresenter::PopulateDirectHmdXInputDriveAndTriggers(
                VehicleSeatArchetype::D4_FixedWingPilot, true, false, /*xinputPolled=*/true,
                1.0f, 1.0f, /*fireAllowed=*/true, /*zoom=*/true, padD4, false);
            assert(FloatNear(padD4.thumbLX, 1.0f, 1e-5f));
            assert(FloatNear(padD4.thumbLY, 1.0f, 1e-5f));
            assert(FloatNear(padD4.rightTrigger, 1.0f, 1e-5f));
            assert(FloatNear(padD4.leftTrigger,  1.0f, 1e-5f));
            assert((padD4.heldButtons & kXInputBtnLeftThumb) == 0);

            VirtualGamepadFrameState padD5{};
            VRGamePresenter::PopulateDirectHmdXInputDriveAndTriggers(
                VehicleSeatArchetype::D5_CavalryRider, true, false, /*xinputPolled=*/true,
                0.25f, 0.95f, /*fireAllowed=*/true, /*zoom=*/true, padD5, /*cavalrySprintHeld=*/true);
            assert(padD5.thumbLX > 0.25f && padD5.thumbLY > 0.95f);
            assert(FloatNear(padD5.rightTrigger, 1.0f, 1e-5f));
            assert(FloatNear(padD5.leftTrigger,  1.0f, 1e-5f));
            assert((padD5.heldButtons & kXInputBtnLeftThumb) != 0);
        }
    }

    std::cout << "[PASS] TestWave13FixedWingSquareGateAirframeLoopPigeonAndCavalry" << std::endl;
}

static void TestWave13_1CavalrySaddleSteeringAircraftBombsightAndAirborneW1LocalLever() {
    using namespace bf1vr;
    using namespace bf1vr::input;
    using namespace bf1vr::bf1;
    using namespace bf1vr::render;
    using namespace DirectX;
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. Cavalry (D5) Saddle Height (+2.25m on hull AND hoof-level mountBase fallback) & camrelativecontrol_horse Counter-Rotation
    {
        XMFLOAT4X4 hoofMountBase = MakeIdentityFloat4x4();
        hoofMountBase._41 = 4.0f;
        hoofMountBase._42 = 10.0f;
        hoofMountBase._43 = -6.0f;

        XMFLOAT4X4 horseHull = MakeIdentityFloat4x4();
        horseHull._41 = 4.0f;
        horseHull._42 = 10.0f;
        horseHull._43 = -6.0f;

        float smoothedY = 0.0f;
        const XMFLOAT3 eyeWithHull = FrostbiteWeaponBridge::ComputeCavalrySaddleEyeWorldPos(
            /*hasMountBase=*/true, hoofMountBase,
            /*hasVehicleHull=*/true, horseHull,
            /*horseYawRad=*/0.0f, 1.0f / 90.0f, /*resetFilter=*/true, smoothedY);
        assert(FloatNear(eyeWithHull.y, 12.25f, 1e-4f)); // MUST be +2.25m, NOT 10.24m!
        assert(FloatNear(eyeWithHull.z, -6.18f, 1e-4f));

        // Fallback when hasVehicleHull == false, hasMountBase == true at hoof height MUST ALSO yield +2.25m!
        float smoothedFallbackY = 0.0f;
        const XMFLOAT3 eyeFallback = FrostbiteWeaponBridge::ComputeCavalrySaddleEyeWorldPos(
            /*hasMountBase=*/true, hoofMountBase,
            /*hasVehicleHull=*/false, MakeIdentityFloat4x4(),
            /*horseYawRad=*/0.0f, 1.0f / 90.0f, /*resetFilter=*/true, smoothedFallbackY);
        assert(FloatNear(eyeFallback.y, 12.25f, 1e-4f));
        assert(FloatNear(eyeFallback.z, -6.18f, 1e-4f));

        // Counter-rotation exactness across 0 deg, -90 deg (aiming East while horse faces North), +90 deg (West), and 180 deg (backward)
        const float horseYaw = 0.0f; // Horse faces North: horseRight=(+1,0,0), horseFwd=(0,0,-1)
        const float aimAnglesDeg[] = { 0.0f, -90.0f, +90.0f, 180.0f };
        const XrVector2f testSticks[] = {
            { 0.0f,  1.0f }, // forward
            { 1.0f,  0.0f }, // right
            {-0.6f,  0.8f }, // diagonal
        };
        for (float aimDeg : aimAnglesDeg) {
            const float aimYaw = aimDeg * kDegToRad;
            const float horseRightX = std::cos(horseYaw);
            const float horseRightZ = -std::sin(horseYaw);
            const float horseFwdX   = -std::sin(horseYaw);
            const float horseFwdZ   = -std::cos(horseYaw);

            const float aimRightX = std::cos(aimYaw);
            const float aimRightZ = -std::sin(aimYaw);
            const float aimFwdX   = -std::sin(aimYaw);
            const float aimFwdZ   = -std::cos(aimYaw);

            for (const XrVector2f& st : testSticks) {
                float outLR = 0.0f, outFB = 0.0f;
                FrostbiteWeaponBridge::TransformCavalryStickToAimRelative(
                    st.x, st.y, horseYaw, aimYaw, outLR, outFB);

                const float expectedWorldX = st.x * horseRightX + st.y * horseFwdX;
                const float expectedWorldZ = st.x * horseRightZ + st.y * horseFwdZ;
                const float reconWorldX    = outLR * aimRightX  + outFB * aimFwdX;
                const float reconWorldZ    = outLR * aimRightZ  + outFB * aimFwdZ;
                assert(FloatNear(reconWorldX, expectedWorldX, 1e-5f));
                assert(FloatNear(reconWorldZ, expectedWorldZ, 1e-5f));
            }
        }

        // Single-rotation invariant across XInput vs BorderInputNode paths:
        // RouteControlledVehicleDriveStick rotates XInput/IKB ONCE while keeping Native BorderInputNode raw
        // so FrostbiteWeaponBridge rotates cont.moveLR/FB ONCE -> identical output on both paths!
        float xinputX = 0.0f, xinputY = 0.0f, nativeX = 0.0f, nativeY = 0.0f;
        const float aimEastRad = -90.0f * kDegToRad;
        VRGamePresenter::RouteControlledVehicleDriveStick(
            XrVector2f{ 0.0f, 1.0f },
            /*inCavalryRider=*/true,
            /*hasMountHullTransform=*/true,
            /*hasCavalryAimYaw=*/true,
            /*mountHullYawRad=*/0.0f,
            /*cavalryAimYawRad=*/aimEastRad,
            xinputX, xinputY, nativeX, nativeY);
        // Aiming East (+X) while pushing horse forward (-Z = Left of East): XInput gets (-1, 0) ONCE
        assert(FloatNear(xinputX, -1.0f, 1e-5f) && FloatNear(xinputY, 0.0f, 1e-5f));
        // Native BorderInputNode stays raw (0, +1) until FrostbiteWeaponBridge applies TransformCavalryStickToAimRelative ONCE
        assert(FloatNear(nativeX, 0.0f, 1e-5f) && FloatNear(nativeY, 1.0f, 1e-5f));
        float bridgeBorderLR = 0.0f, bridgeBorderFB = 0.0f;
        FrostbiteWeaponBridge::TransformCavalryStickToAimRelative(
            nativeX, nativeY, 0.0f, aimEastRad, bridgeBorderLR, bridgeBorderFB);
        assert(FloatNear(bridgeBorderLR, xinputX, 1e-5f));
        assert(FloatNear(bridgeBorderFB, xinputY, 1e-5f));
    }

    // 2. StanceFilter & Passive Utility Demotion (Wing Repair / Flare Launcher / AmmoPouch NEVER hijack active weapons!)
    {
        assert(FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName("Wing Repair"));
        assert(FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName("Flare Launcher"));
        assert(FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName("AmmoPouch"));
        assert(FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName("Bandages"));
        assert(FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName("Emergency Repair"));
        assert(!FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName("50KG Bomb"));
        assert(!FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName("Winchester1895"));
        assert(!FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName("Cavalry_Saber"));

        FrostbiteWeaponBridge::MountedSeatLivenessState live{};
        FrostbiteWeaponBridge::MountedSeatSlotCandidate slots[4]{};
        // Passive utility gadgets with no StanceFilter but cwcActiveFlag=true at indices 0..2
        slots[0].cwc = 0xA001; slots[0].isPassiveUtility = true;  slots[0].hasStanceFilter = false; slots[0].cwcActiveFlag = true; slots[0].cwcEcActive = true; slots[0].hasShootSpace = true; slots[0].shootSpaceNearCam = true;
        slots[1].cwc = 0xA002; slots[1].isPassiveUtility = true;  slots[1].hasStanceFilter = false; slots[1].cwcActiveFlag = true; slots[1].cwcEcActive = true;
        slots[2].cwc = 0xA003; slots[2].isPassiveUtility = true;  slots[2].hasStanceFilter = false; slots[2].cwcActiveFlag = true;
        // Active stance weapon (50KG Bomb or Winchester1895) at index 3
        slots[3].cwc = 0xA004; slots[3].isPassiveUtility = false; slots[3].hasStanceFilter = true;  slots[3].stanceActive = true; slots[3].cwcActiveFlag = false;
        assert(FrostbiteWeaponBridge::SelectMountedWeaponSlotZeroLatency(0xB001, slots, 4, live) == 3u);
    }

    // 3. Aircraft (D4) Pure LT Bomb Sight & 1P Cockpit Preservation
    {
        // Pure LT bomb sight latch: LT off -> false even at -45 deg; LT on -> true even at 0 deg (looking straight ahead); LT release -> false
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(false, true, /*leftTriggerHeld=*/false, -45.0f));
        assert( VRInputMapper::UpdateAircraftDownwardBombSightLatch(false, true, /*leftTriggerHeld=*/true,   0.0f));
        assert(!VRInputMapper::UpdateAircraftDownwardBombSightLatch(true,  true, /*leftTriggerHeld=*/false,  0.0f));

        // End-to-end VRInputMapper on D4 in bomb slot with level HMD (0 deg pitch)
        VRConfig cfg{};
        VRInputMapper mapper;
        VRInputFrameInput d4{};
        d4.deltaTimeSeconds = 1.0f / 90.0f;
        d4.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.55f, 0.0f } };
        d4.hmdPoseValid = true;
        d4.inVehicleOrTurret = true;
        d4.inVehicleDriver = true;
        d4.inFixedWingPilot = true;
        d4.aircraftBombSlotActive = true;

        d4.leftInput.trigger = 0.0f;
        const auto oNoLt = mapper.Update(d4, cfg);
        assert(!oNoLt.aircraftDownwardBombSightActive);

        d4.leftInput.trigger = 0.95f;
        const auto oLt = mapper.Update(d4, cfg);
        assert(oLt.aircraftDownwardBombSightActive);
        assert(oLt.engineSecondaryUseHeld);

        d4.leftInput.trigger = 0.0f;
        const auto oRel = mapper.Update(d4, cfg);
        assert(!oRel.aircraftDownwardBombSightActive);

        // IsAircraftBellyBombCameraActive + ExtractVehicleLocalPoint / TransformVehicleLocalPointToWorld across 45 deg bank & 30 deg pitch
        const XMMATRIX hullM =
            XMMatrixRotationZ(45.0f * kDegToRad) *
            XMMatrixRotationX(30.0f * kDegToRad) *
            XMMatrixRotationY(25.0f * kDegToRad) *
            XMMatrixTranslation(120.0f, 240.0f, -80.0f);
        XMFLOAT4X4 hullCamMat{};
        XMStoreFloat4x4(&hullCamMat, hullM);

        // Forward 1P cockpit camera shares aircraft forward axis -> dot(camFwd, hullUp) == 0 -> NOT belly bomb cam!
        XMFLOAT4X4 cockpitCamMat = hullCamMat;
        const XMFLOAT3 expectedCockpitOffset(0.0f, 0.79f, 0.68f);
        const XMFLOAT3 cockpitWorldPos = FrostbiteWeaponBridge::TransformVehicleLocalPointToWorld(hullCamMat, expectedCockpitOffset);
        cockpitCamMat._41 = cockpitWorldPos.x;
        cockpitCamMat._42 = cockpitWorldPos.y;
        cockpitCamMat._43 = cockpitWorldPos.z;
        assert(!FrostbiteWeaponBridge::IsAircraftBellyBombCameraActive(false, hullCamMat, true, cockpitCamMat));

        // Belly bomb camera looks straight down relative to hull (-hullUp -> camRow2 = +hullUp) -> dot(camFwd, hullUp) == -1.0 < -0.60!
        const XMMATRIX bellyLocalM = XMMatrixRotationX(-90.0f * kDegToRad);
        XMFLOAT4X4 bellyCamMat{};
        XMStoreFloat4x4(&bellyCamMat, bellyLocalM * hullM);
        assert(FrostbiteWeaponBridge::IsAircraftBellyBombCameraActive(false, hullCamMat, true, bellyCamMat));
        assert(FrostbiteWeaponBridge::IsAircraftBellyBombCameraActive(true,  hullCamMat, true, cockpitCamMat));

        // Round-trip 1P cockpit local point extraction & world reconstruction across a new banked/pitched airframe pose
        const XMFLOAT3 extractedLocal = FrostbiteWeaponBridge::ExtractVehicleLocalPoint(hullCamMat, cockpitWorldPos);
        assert(FloatNear(extractedLocal.x, expectedCockpitOffset.x, 1e-4f));
        assert(FloatNear(extractedLocal.y, expectedCockpitOffset.y, 1e-4f));
        assert(FloatNear(extractedLocal.z, expectedCockpitOffset.z, 1e-4f));

        const XMMATRIX hullM2 =
            XMMatrixRotationZ(-35.0f * kDegToRad) *
            XMMatrixRotationX(-20.0f * kDegToRad) *
            XMMatrixRotationY(115.0f * kDegToRad) *
            XMMatrixTranslation(250.0f, 310.0f, -210.0f);
        XMFLOAT4X4 hullCamMat2{};
        XMStoreFloat4x4(&hullCamMat2, hullM2);
        const XMFLOAT3 reconWorld2 = FrostbiteWeaponBridge::TransformVehicleLocalPointToWorld(hullCamMat2, extractedLocal);
        const XMVECTOR exactWorld2 = XMVector4Transform(
            XMVectorSet(expectedCockpitOffset.x, expectedCockpitOffset.y, expectedCockpitOffset.z, 1.0f),
            hullM2);
        assert(FloatNear(reconWorld2.x, XMVectorGetX(exactWorld2), 1e-4f));
        assert(FloatNear(reconWorld2.y, XMVectorGetY(exactWorld2), 1e-4f));
        assert(FloatNear(reconWorld2.z, XMVectorGetZ(exactWorld2), 1e-4f));
    }

    // 4. Airborne W1 Mount-Local Pivot-Lever Aiming at 65 m/s + Right-Stick Seat View Snap Turn (360 deg & Clamped)
    {
        auto BuildFrostbiteAirframeMat = [](float yawRad, float rollRad, const XMFLOAT3& pos) -> XMFLOAT4X4 {
            // Camera basis (Right, Up, Back) -> Frostbite LinearTransform (L = -Right, U = +Up, F = -Back)
            const XMMATRIX camM = XMMatrixRotationZ(rollRad) * XMMatrixRotationY(yawRad);
            XMFLOAT4X4 c{};
            XMStoreFloat4x4(&c, camM);
            XMFLOAT4X4 fb{};
            fb._11 = -c._11; fb._12 = -c._12; fb._13 = -c._13; fb._14 = 0.0f;
            fb._21 =  c._21; fb._22 =  c._22; fb._23 =  c._23; fb._24 = 0.0f;
            fb._31 = -c._31; fb._32 = -c._32; fb._33 = -c._33; fb._34 = 0.0f;
            fb._41 = pos.x;  fb._42 = pos.y;  fb._43 = pos.z;  fb._44 = 1.0f;
            return fb;
        };
        auto LocalToWorldFb = [](const XMFLOAT4X4& fb, const XMFLOAT3& loc) -> XMFLOAT3 {
            return XMFLOAT3(
                fb._41 + loc.x * fb._11 + loc.y * fb._21 + loc.z * fb._31,
                fb._42 + loc.x * fb._12 + loc.y * fb._22 + loc.z * fb._32,
                fb._43 + loc.x * fb._13 + loc.y * fb._23 + loc.z * fb._33);
        };

        const float dt = 1.0f / 90.0f;
        XMFLOAT3 localParkedAim{ 0.0f, 0.0f, 1.0f }; // +F in mount-local space
        bool hasLocalParkedAim = true;
        XMFLOAT3 localVirtualPivot{ 0.0f, 0.0f, 0.0f };
        uint8_t prevGripMask = 0u;

        // Hand positioned 0.45m behind gun pivot along -F in cockpit
        const XMFLOAT3 handRestLocal{ 0.0f, 0.0f, -0.45f };

        // Simulate 2.0s (180 ticks) at 65 m/s (+130m world travel), banking 0 -> 40 deg, turning 0 -> 90 deg, hand held still in cockpit
        XMFLOAT4X4 finalFbMat{};
        XMFLOAT3 worldAim{ 0.0f, 0.0f, 1.0f };
        for (int i = 0; i <= 180; ++i) {
            const float t = static_cast<float>(i) * dt;
            const float frac = t / 2.0f;
            const float yawRad  = frac * (90.0f * kDegToRad);
            const float rollRad = frac * (40.0f * kDegToRad);
            const XMFLOAT3 planePos(0.0f, 180.0f, -65.0f * t); // +130m translation over 2.0s!
            finalFbMat = BuildFrostbiteAirframeMat(yawRad, rollRad, planePos);
            const XMFLOAT3 rHandW = LocalToWorldFb(finalFbMat, handRestLocal);
            worldAim = FrostbiteWeaponBridge::ComputeMountLocalTripodPivotLeverAimDirection(
                finalFbMat, rHandW, rHandW,
                /*rightGripHeld=*/true, /*leftGripHeld=*/false,
                dt, 8.5f, /*deltaRigSnapTurnYawRad=*/0.0f,
                localParkedAim, hasLocalParkedAim, localVirtualPivot, prevGripMask);
        }
        // Stationary hand in cockpit MUST produce 0.00 deg drift relative to live airframe +F!
        const float dotForward = worldAim.x * finalFbMat._31 + worldAim.y * finalFbMat._32 + worldAim.z * finalFbMat._33;
        assert(dotForward > 0.9999f);
        assert(FloatNear(localParkedAim.x, 0.0f, 1e-4f));
        assert(FloatNear(localParkedAim.y, 0.0f, 1e-4f));
        assert(FloatNear(localParkedAim.z, 1.0f, 1e-4f));

        // Now deflect rear spade-grip hand 0.15m right (-L in cockpit) -> muzzle lever swings ~18.43 deg Left (+L)!
        const XMFLOAT3 handDeflectedLocal{ -0.15f, 0.0f, -0.45f };
        for (int i = 0; i < 45; ++i) { // 0.5s at 28 Hz single-hand bandwidth -> converges completely
            const XMFLOAT3 rHandW = LocalToWorldFb(finalFbMat, handDeflectedLocal);
            worldAim = FrostbiteWeaponBridge::ComputeMountLocalTripodPivotLeverAimDirection(
                finalFbMat, rHandW, rHandW,
                /*rightGripHeld=*/true, /*leftGripHeld=*/false,
                dt, 8.5f, 0.0f,
                localParkedAim, hasLocalParkedAim, localVirtualPivot, prevGripMask);
        }
        const float aimInL = worldAim.x * finalFbMat._11 + worldAim.y * finalFbMat._12 + worldAim.z * finalFbMat._13;
        const float aimInF = worldAim.x * finalFbMat._31 + worldAim.y * finalFbMat._32 + worldAim.z * finalFbMat._33;
        const float deflectDeg = std::atan2(aimInL, aimInF) * (180.0f / XM_PI);
        assert(deflectDeg > 17.5f && deflectDeg < 19.5f); // atan2(0.15, 0.45) = 18.43 deg!

        // Verify deltaRigSnapTurnYawRad (+45 deg CCW/Left) rotates Mount-Local parked aim & virtual pivot in lockstep!
        XMFLOAT3 snapParked{ 0.0f, 0.0f, 1.0f };
        bool hasSnapParked = true;
        XMFLOAT3 snapPivot{ 0.0f, 0.0f, 0.45f };
        uint8_t snapGripMask = 0u;
        const XMFLOAT3 rHandW0 = LocalToWorldFb(finalFbMat, handRestLocal);
        const XMFLOAT3 snappedWorld = FrostbiteWeaponBridge::ComputeMountLocalTripodPivotLeverAimDirection(
            finalFbMat, rHandW0, rHandW0,
            /*rightGripHeld=*/false, /*leftGripHeld=*/false,
            dt, 8.5f, /*deltaRigSnapTurnYawRad=*/+45.0f * kDegToRad,
            snapParked, hasSnapParked, snapPivot, snapGripMask);
        assert(FloatNear(snapParked.x, std::sin(45.0f * kDegToRad), 1e-4f));
        assert(FloatNear(snapParked.z, std::cos(45.0f * kDegToRad), 1e-4f));
        assert(FloatNear(snapPivot.x,  0.45f * std::sin(45.0f * kDegToRad), 1e-4f));
        assert(FloatNear(snapPivot.z,  0.45f * std::cos(45.0f * kDegToRad), 1e-4f));
        const float snapInL = snappedWorld.x * finalFbMat._11 + snappedWorld.y * finalFbMat._12 + snappedWorld.z * finalFbMat._13;
        const float snapInF = snappedWorld.x * finalFbMat._31 + snappedWorld.y * finalFbMat._32 + snappedWorld.z * finalFbMat._33;
        assert(FloatNear(std::atan2(snapInL, snapInF) * (180.0f / XM_PI), 45.0f, 0.05f));

        // Regression test (Wave 13.1 QA): Held-grip (rightGripHeld == true) snap turn when rig basePos sits -0.45m behind pivotWorld!
        // Hand rotates around basePos (0, 0, -0.45) at +0.35m radius, so +45 deg and +180 deg snaps MUST re-index clutch cleanly with ZERO kickback!
        {
            auto RigSnappedHandWorld = [&](float totalSnapYawRad) -> XMFLOAT3 {
                const XMFLOAT3 handLoc(
                    0.35f * std::sin(totalSnapYawRad),
                    0.0f,
                    -0.45f + 0.35f * std::cos(totalSnapYawRad));
                return LocalToWorldFb(finalFbMat, handLoc);
            };

            XMFLOAT3 heldParked{ 0.0f, 0.0f, 1.0f };
            bool hasHeldParked = true;
            XMFLOAT3 heldPivot{ 0.0f, 0.0f, 0.0f };
            uint8_t heldGripMask = 0u;

            // Tick 0: press & hold Right Grip at 0 deg
            XMFLOAT3 aim = FrostbiteWeaponBridge::ComputeMountLocalTripodPivotLeverAimDirection(
                finalFbMat, RigSnappedHandWorld(0.0f), RigSnappedHandWorld(0.0f),
                /*rightGripHeld=*/true, /*leftGripHeld=*/false,
                dt, 8.5f, 0.0f,
                heldParked, hasHeldParked, heldPivot, heldGripMask);
            assert(heldGripMask == 1u);

            // Snap +45 deg Left WHILE holding Right Grip -> must point +45 deg Left (NOT kick back to -17 deg!)
            const float yaw45 = 45.0f * kDegToRad;
            aim = FrostbiteWeaponBridge::ComputeMountLocalTripodPivotLeverAimDirection(
                finalFbMat, RigSnappedHandWorld(yaw45), RigSnappedHandWorld(yaw45),
                /*rightGripHeld=*/true, /*leftGripHeld=*/false,
                dt, 8.5f, yaw45,
                heldParked, hasHeldParked, heldPivot, heldGripMask);
            {
                const float inL = aim.x * finalFbMat._11 + aim.y * finalFbMat._12 + aim.z * finalFbMat._13;
                const float inF = aim.x * finalFbMat._31 + aim.y * finalFbMat._32 + aim.z * finalFbMat._33;
                assert(FloatNear(std::atan2(inL, inF) * (180.0f / XM_PI), 45.0f, 0.1f));
            }
            // Subsequent held ticks at +45 deg -> zero kickback / drift!
            for (int k = 0; k < 15; ++k) {
                aim = FrostbiteWeaponBridge::ComputeMountLocalTripodPivotLeverAimDirection(
                    finalFbMat, RigSnappedHandWorld(yaw45), RigSnappedHandWorld(yaw45),
                    /*rightGripHeld=*/true, /*leftGripHeld=*/false,
                    dt, 8.5f, 0.0f,
                    heldParked, hasHeldParked, heldPivot, heldGripMask);
                const float inL = aim.x * finalFbMat._11 + aim.y * finalFbMat._12 + aim.z * finalFbMat._13;
                const float inF = aim.x * finalFbMat._31 + aim.y * finalFbMat._32 + aim.z * finalFbMat._33;
                assert(FloatNear(std::atan2(inL, inF) * (180.0f / XM_PI), 45.0f, 0.1f));
            }

            // Snap +135 deg further (to 180 deg total) WHILE holding Right Grip -> must face strictly backward (-F) with zero kickback!
            const float yaw180 = 180.0f * kDegToRad;
            aim = FrostbiteWeaponBridge::ComputeMountLocalTripodPivotLeverAimDirection(
                finalFbMat, RigSnappedHandWorld(yaw180), RigSnappedHandWorld(yaw180),
                /*rightGripHeld=*/true, /*leftGripHeld=*/false,
                dt, 8.5f, 135.0f * kDegToRad,
                heldParked, hasHeldParked, heldPivot, heldGripMask);
            for (int k = 0; k < 15; ++k) {
                aim = FrostbiteWeaponBridge::ComputeMountLocalTripodPivotLeverAimDirection(
                    finalFbMat, RigSnappedHandWorld(yaw180), RigSnappedHandWorld(yaw180),
                    /*rightGripHeld=*/true, /*leftGripHeld=*/false,
                    dt, 8.5f, 0.0f,
                    heldParked, hasHeldParked, heldPivot, heldGripMask);
                const float inF = aim.x * finalFbMat._31 + aim.y * finalFbMat._32 + aim.z * finalFbMat._33;
                assert(inF < -0.999f);
            }
        }

        // Verify VRInputMapper emits snapTurnDeltaRadians != 0 on W1_OpenPintle EVEN WHILE Right Grip is held (vehicleRightChordHeld == false)!
        VRConfig cfg{};
        VRInputMapper w1Mapper;
        VRInputFrameInput w1{};
        w1.deltaTimeSeconds = dt;
        w1.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.55f, 0.0f } };
        w1.hmdPoseValid = true;
        w1.inVehicleOrTurret = true;
        w1.inMountedWeapon = true;
        w1.isMountedWeaponDamped = false;
        w1.inVehicleDriver = false;
        w1.inIndirectArtillery = false;
        w1.inFixedWingPilot = false;
        w1.inCavalryRider = false;
        w1.rightHandPose = { true, true, XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.10f, 1.15f, -0.35f } } };
        w1.rightAimPose  = w1.rightHandPose;
        w1.rightInput.grip = 0.95f; // holding spade-grip clutch!
        w1.rightInput.thumbstick = { +0.90f, 0.0f }; // push right stick right
        const auto oW1Snap = w1Mapper.Update(w1, cfg);
        assert(!oW1Snap.vehicleRightChordHeld);
        assert(std::fabs(oW1Snap.snapTurnDeltaRadians) > 0.1f);

        // Verify ApplyVehicleAwareSnapTurnYaw: 360 deg wrap, sector clamp [-1.13, +1.13], reset on seat change, 0.0f on D2/D4/D5
        uintptr_t lastEntry = 0;
        // 360-deg ring gunner (seatSnapTurnWrap360 == true): enters seat -> resets to 0, then wraps cleanly across +-PI
        float yaw = ApplyVehicleAwareSnapTurnYaw(1.2f, 0.0f, true, true, true, -XM_PI, XM_PI, 0x1111, lastEntry);
        assert(FloatNear(yaw, 0.0f, 1e-6f));
        yaw = ApplyVehicleAwareSnapTurnYaw(yaw, 2.5f, true, true, true, -XM_PI, XM_PI, 0x1111, lastEntry);
        assert(FloatNear(yaw, 2.5f, 1e-5f));
        yaw = ApplyVehicleAwareSnapTurnYaw(yaw, 1.5f, true, true, true, -XM_PI, XM_PI, 0x1111, lastEntry);
        assert(FloatNear(yaw, 4.0f - XM_2PI, 1e-5f)); // wrapped cleanly into [-PI, +PI]!

        // Sector-limited W1 gunner (seatSnapTurnWrap360 == false, [-1.13, +1.13]): resets on seat switch & clamps strictly
        yaw = ApplyVehicleAwareSnapTurnYaw(yaw, 2.0f, true, true, false, -1.13f, +1.13f, 0x2222, lastEntry);
        assert(FloatNear(yaw, +1.13f, 1e-5f)); // entry changed (reset base=0) then +2.0 clamped to +1.13!
        yaw = ApplyVehicleAwareSnapTurnYaw(yaw, -3.5f, true, true, false, -1.13f, +1.13f, 0x2222, lastEntry);
        assert(FloatNear(yaw, -1.13f, 1e-5f)); // clamped to -1.13!

        // Enclosed/Driver/Pilot/Cavalry seats (allowSeatRigSnapTurn == false): strictly 0.0f!
        yaw = ApplyVehicleAwareSnapTurnYaw(yaw, +0.8f, true, false, true, -XM_PI, XM_PI, 0x3333, lastEntry);
        assert(FloatNear(yaw, 0.0f, 1e-6f));
    }

    std::cout << "[PASS] TestWave13_1CavalrySaddleSteeringAircraftBombsightAndAirborneW1LocalLever" << std::endl;
}

static void TestWave13_2ProneAboveGroundFloorAndAimAssistMovementUnlock() {
    // 1. Prone Head-Wall Raycast: NEVER originates underground, NEVER points downward, and ignores floor/slope normals!
    {
        const XMFLOAT3 feetPos(5.0f, 10.0f, -3.0f);
        XMFLOAT3 orig{}, dir{};
        float dist = 0.0f;

        // Prone in place on soldier centerline: zero horizontal lean -> no raycast at all (0% false floor blackout)
        assert(!FrostbiteWeaponBridge::ComputeHeadWallRaySegment(
            feetPos, XMFLOAT3(5.0f, 10.25f, -3.0f), 0.25f, orig, dir, dist));

        // Prone while leaning 0.35m sideways toward a trench wall (even if HMD dipped to 10.15m):
        // ray origin MUST stay >= feetY + 0.22m (10.22m, NEVER 10.15 - 0.35 = 9.80m underground!) and dir.y >= 0.0f!
        assert(FrostbiteWeaponBridge::ComputeHeadWallRaySegment(
            feetPos, XMFLOAT3(5.35f, 10.15f, -3.0f), 0.25f, orig, dir, dist));
        assert(orig.y >= feetPos.y + 0.22f - 1e-5f);
        assert(dir.y >= -1e-6f);
        assert(FloatNear(dist, 0.35f, 1e-4f));

        // Walkable ground (1.0) and 30-deg slope (0.866) normals MUST NOT trigger wall blackout;
        // vertical walls (0.0) and low ceilings (-1.0) MUST trigger wall blackout!
        assert(!FrostbiteWeaponBridge::IsHeadWallSurfaceNormalBlocking(1.0f));
        assert(!FrostbiteWeaponBridge::IsHeadWallSurfaceNormalBlocking(0.866f));
        assert(FrostbiteWeaponBridge::IsHeadWallSurfaceNormalBlocking(0.0f));
        assert(FrostbiteWeaponBridge::IsHeadWallSurfaceNormalBlocking(-0.95f));
    }

    // 2. Crawlspace-Safe Downward Ground Probe under HMD: starts <= feetY + 0.42m when prone, rejects truck/table tops!
    {
        const XMFLOAT3 feetPos(0.0f, 20.0f, 0.0f);
        XMFLOAT3 probeOrig{};
        float maxDown = 0.0f;
        assert(FrostbiteWeaponBridge::BuildProneGroundProbeRay(
            feetPos, XMFLOAT3(0.40f, 20.26f, 0.0f), 0.25f, probeOrig, maxDown));
        assert(probeOrig.y <= 20.42f + 1e-5f);
        assert(probeOrig.y >= 20.34f - 1e-5f);
        assert(maxDown >= 1.20f);

        float validGroundY = 0.0f;
        // Uphill crater slope (+0.22m above feet, cos(25 deg)=0.906) -> accepted!
        assert(FrostbiteWeaponBridge::EvaluateProneGroundProbeHit(20.0f, 0.25f, 20.22f, 0.906f, validGroundY));
        assert(FloatNear(validGroundY, 20.22f, 1e-5f));
        // Overhead table / truck bed (+0.55m above feet while prone) -> rejected!
        assert(!FrostbiteWeaponBridge::EvaluateProneGroundProbeHit(20.0f, 0.25f, 20.55f, 1.0f, validGroundY));
        // Vertical wall side graze (normalY = 0.10) -> rejected!
        assert(!FrostbiteWeaponBridge::EvaluateProneGroundProbeHit(20.0f, 0.25f, 20.10f, 0.10f, validGroundY));
    }

    // 3. Prone Physical Squat / Seated Anti-Double-Dip + Hard >= groundY + 0.28m Stereo Rig Lift + Sprint Prone Auto-Sync
    {
        const float feetY = 10.0f;
        const float standingEye = 1.56f;
        const float squatDrop = 0.48f; // player physically squatting / seated 48 cm below standing calibration!
        const float sampleEyes[] = { 1.10f, 1.00f, 0.80f, 0.60f, 0.42f, 0.25f, 0.18f };
        float prevWorldEyeY = 999.0f;
        for (float gameEye : sampleEyes) {
            const float comp = VRInputMapper::ComputeStanceHeightCompensation(
                /*isPhysicalCrouching=*/true,
                /*isButtonProne=*/true,
                standingEye,
                gameEye,
                squatDrop);
            const float baseEyeWorldY = feetY + gameEye;
            const float lift = FrostbiteWeaponBridge::ComputeInfantryAboveGroundBasePosLift(
                baseEyeWorldY,
                gameEye,
                comp,
                -squatDrop,
                /*hasLiveGroundUnderHmd=*/true,
                /*liveGroundUnderHmdY=*/feetY,
                0.28f);
            const float finalWorldEyeY = baseEyeWorldY + comp - squatDrop + lift;
            // Strictly >= ground (10.0) + 0.28m = 10.28m at every frame, and monotonically non-increasing!
            assert(finalWorldEyeY >= feetY + 0.28f - 1e-5f);
            assert(finalWorldEyeY <= prevWorldEyeY + 1e-4f);
            prevWorldEyeY = finalWorldEyeY;
        }

        // Leaning head over an uphill mound (liveGroundUnderHmdY = feetY + 0.24m) while prone:
        // rig MUST lift eye world Y to >= (10.0 + 0.24) + 0.28 = 10.52m!
        const float uphillLift = FrostbiteWeaponBridge::ComputeInfantryAboveGroundBasePosLift(
            10.25f, 0.25f, 0.0f, 0.0f, true, 10.24f, 0.28f);
        assert(FloatNear(10.25f + uphillLift, 10.52f, 1e-5f));

        // VRInputMapper: sprinting out of prone (gameEyeHeight: 0.25m -> 1.56m) auto-resets m_buttonProneActive,
        // and physical squatting while prone (gameEyeHeight == 0.25m) NEVER leaks crouchHeld (LeftCtrl)!
        VRConfig cfg{};
        VRInputMapper mapper;
        mapper.CalibrateStandingHeight(1.70f, 1.56f);

        VRInputFrameInput f{};
        f.deltaTimeSeconds = 0.02f;
        f.hmdPoseValid = true;
        f.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.25f, 0.0f } }; // squatting 0.45m!
        f.hasGameEyeHeight = true;
        f.gameEyeHeightMeters = 1.10f;
        f.rightInput.thumbstickClick = true; // hold R3 >= 0.45s for ToggleProne
        for (int i = 0; i < 26; ++i) {
            mapper.Update(f, cfg);
        }
        f.rightInput.thumbstickClick = false;
        f.gameEyeHeightMeters = 0.25f; // engine now prone!
        const auto proneOut = mapper.Update(f, cfg);
        assert(proneOut.proneHeld);
        assert(!proneOut.crouchHeld); // must NOT hold LeftCtrl while prone!
        assert(FloatNear(proneOut.stanceHeightCompensationMeters, 0.45f, 1e-4f));

        // Frostbite stands soldier up to 1.56m via sprint -> m_buttonProneActive auto-clears so next squat crouch works!
        f.hmdPose.position.y = 1.70f;
        f.gameEyeHeightMeters = 1.56f;
        const auto stoodOut = mapper.Update(f, cfg);
        assert(!stoodOut.proneHeld);
        f.hmdPose.position.y = 1.25f;
        f.gameEyeHeightMeters = 1.10f;
        const auto crouchAgainOut = mapper.Update(f, cfg);
        assert(crouchAgainOut.crouchHeld);
        assert(FloatNear(crouchAgainOut.stanceHeightCompensationMeters, 0.46f, 1e-4f));
    }

    // 4. Multi-Turn Unwrapped AimAssist Readback & 360-Deg HMD-Relative Movement Projection Under Frozen m_fpsAimer
    {
        // Unwrapped multi-turn yaw (+15.7 rad, -42.0 rad, +628.3 rad) MUST pass validation (no 10.0f cutoff!)
        assert(FrostbiteWeaponBridge::IsValidAimAssistSlotReadback(0.0f, 0.0f));
        assert(FrostbiteWeaponBridge::IsValidAimAssistSlotReadback(15.70796f, -0.35f));
        assert(FrostbiteWeaponBridge::IsValidAimAssistSlotReadback(-42.0f, 0.85f));
        assert(FrostbiteWeaponBridge::IsValidAimAssistSlotReadback(628.3185f, 0.0f));
        assert(!FrostbiteWeaponBridge::IsValidAimAssistSlotReadback(std::numeric_limits<float>::quiet_NaN(), 0.0f));
        assert(!FrostbiteWeaponBridge::IsValidAimAssistSlotReadback(1.0f, 5.5f));

        // Across any frozen/blending AimAssist yaw (including unwrapped > 10 rad) and any 360-deg HMD facing angle,
        // TransformHmdStickToSoldierBody pushing pure forward (0, +1) MUST produce a world vector matching HMD forward 1:1!
        const float frozenAimYaws[] = { 0.0f, 1.234f, 3.1415926f, 4.9959f, 14.85f, -21.3f };
        for (float aimYaw : frozenAimYaws) {
            XMFLOAT2 bodyRight{}, bodyFwd{};
            assert(FrostbiteWeaponBridge::ComputeFrostbiteAimSimBodyBasisXZ(aimYaw, bodyRight, bodyFwd));
            // Verify right-handed unit orthonormal XZ basis
            assert(FloatNear(bodyRight.x * bodyRight.x + bodyRight.y * bodyRight.y, 1.0f, 1e-5f));
            assert(FloatNear(bodyFwd.x * bodyFwd.x + bodyFwd.y * bodyFwd.y, 1.0f, 1e-5f));
            assert(FloatNear(bodyRight.x * bodyFwd.x + bodyRight.y * bodyFwd.y, 0.0f, 1e-5f));

            for (int deg = 0; deg < 360; deg += 15) {
                const float hmdRad = static_cast<float>(deg) * (XM_PI / 180.0f);
                const XMFLOAT2 hmdFwd(-std::sin(hmdRad), -std::cos(hmdRad));
                const XMFLOAT2 hmdRight(std::cos(hmdRad), -std::sin(hmdRad));

                WeaponBridgeState st{};
                st.validSoldier   = true;
                st.hasBodyBasisXZ = true;
                st.hmdRightXZ     = hmdRight;
                st.hmdFwdXZ       = hmdFwd;
                st.bodyRightXZ    = bodyRight;
                st.bodyFwdXZ      = bodyFwd;

                float moveX = 0.0f, moveY = 0.0f;
                FrostbiteWeaponBridge::TransformHmdStickToSoldierBody(0.0f, 1.0f, st, moveX, moveY);

                // Reconstruct resulting world movement vector in Frostbite character physics space:
                const float worldMoveX = moveX * bodyRight.x + moveY * bodyFwd.x;
                const float worldMoveZ = moveX * bodyRight.y + moveY * bodyFwd.y;
                const float dotWithHmd = worldMoveX * hmdFwd.x + worldMoveZ * hmdFwd.y;
                assert(FloatNear(dotWithHmd, 1.0f, 1e-4f));
            }
        }
    }

    std::cout << "[PASS] TestWave13_2ProneAboveGroundFloorAndAimAssistMovementUnlock" << std::endl;
}

static void TestWave14BombSightUnobstructedUnifiedTripodSensitivityAndSwcdCloneIsolation() {
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. VRConfig::tripodAimSensitivity parse / serialize / sanitize / SetKeyValue round-trip
    {
        VRConfig cfg{};
        assert(FloatNear(cfg.tripodAimSensitivity, 1.0f, 1e-6f));

        cfg.tripodAimSensitivity = 0.05f;
        cfg.Sanitize();
        assert(FloatNear(cfg.tripodAimSensitivity, 0.25f, 1e-6f));

        cfg.tripodAimSensitivity = 9.50f;
        cfg.Sanitize();
        assert(FloatNear(cfg.tripodAimSensitivity, 4.00f, 1e-6f));

        cfg.tripodAimSensitivity = std::numeric_limits<float>::quiet_NaN();
        cfg.Sanitize();
        assert(FloatNear(cfg.tripodAimSensitivity, 1.0f, 1e-6f));

        cfg.tripodAimSensitivity = std::numeric_limits<float>::infinity();
        cfg.Sanitize();
        assert(FloatNear(cfg.tripodAimSensitivity, 1.0f, 1e-6f));

        assert(cfg.SetKeyValue("tripod_aim_sensitivity", "2.35"));
        assert(FloatNear(cfg.tripodAimSensitivity, 2.35f, 1e-5f));
        assert(cfg.SetKeyValue("tripodAimSensitivity", "0.45"));
        assert(FloatNear(cfg.tripodAimSensitivity, 0.45f, 1e-5f));

        const std::string iniText = cfg.SerializeToString();
        assert(iniText.find("tripod_aim_sensitivity") != std::string::npos);

        VRConfig parsed{};
        assert(parsed.ParseFromString(iniText));
        assert(FloatNear(parsed.tripodAimSensitivity, 0.45f, 1e-4f));
    }

    // 2. Bug 1 (Updated Wave 17): Only suppress #56 belly CameraMesh in normal 1P cockpit (!LT);
    //    preserve vanilla 3D bombsight reticle mesh & foreground racks during LT downward bomb sight!
    {
        // CameraMesh (#56) suppressed ONLY in un-zoomed 1P cockpit (!LT), NEVER during LT downward bomb sight!
        assert(FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(true, false, true, false, false, false));
        assert(!FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(true, false, true, true,  false, false));
        assert(!FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(true, false, false, true, false, false));
        assert(!FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(true, false, false, false, false, false));
        // Airship D3 & War Pigeon NEVER suppress camera mesh
        assert(!FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(false, false, false, false, true, true));
        assert(!FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(false, false, false, false, true, false));
        assert(!FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(true, true, true, true, false, false));

        // Wave 17.1: 1P foreground cull applies to InfantryFirstPerson optics and VehicleOrTurret3D DownwardBombSight
        // (eliminates Salmson 2 / Rumpler C.I ForegroundRenderCockpitMesh occlusion while keeping main-world bomb racks & vanilla reticle).
        assert(ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::InfantryFirstPerson, true, VehicleOpticalSightShape::None));
        assert(!ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::InfantryFirstPerson, false, VehicleOpticalSightShape::None));
        assert(ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::VehicleOrTurret3D, true, VehicleOpticalSightShape::DownwardBombSight));
        assert(!ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::VehicleOrTurret3D, true, VehicleOpticalSightShape::CircularTelescopic));
        assert(!ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::VehicleOrTurret3D, true, VehicleOpticalSightShape::RectangularVisorSlit));
        assert(!ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::VehicleOrTurret3D, false, VehicleOpticalSightShape::DownwardBombSight));

        // Unobstructed belly clearance: -0.45m along -airframeUp for #56 belly cam, -1.25m for cockpit/airship, world-down when inverted
        const XMFLOAT3 rawPos(10.0f, 200.0f, -30.0f);
        XMFLOAT4X4 levelMat{};
        XMStoreFloat4x4(&levelMat, XMMatrixIdentity());
        const XMFLOAT3 bellyLevel = ComputeUnobstructedBombSightEyeWorldPos(rawPos, levelMat, true, true);
        assert(FloatNear(bellyLevel.x, 10.0f, 1e-5f));
        assert(FloatNear(bellyLevel.y, 199.55f, 1e-5f));
        assert(FloatNear(bellyLevel.z, -30.0f, 1e-5f));

        const XMFLOAT3 cockpitClear = ComputeUnobstructedBombSightEyeWorldPos(rawPos, levelMat, true, false);
        assert(FloatNear(cockpitClear.y, 198.75f, 1e-5f));

        // 30-deg right bank: row1 (airframeUp) = (+sin30, +cos30, 0) -> -airframeUp moves (-0.225, -0.3897, 0)
        XMFLOAT4X4 bank30{};
        XMStoreFloat4x4(&bank30, XMMatrixRotationZ(-30.0f * kDegToRad));
        const XMFLOAT3 bellyBanked = ComputeUnobstructedBombSightEyeWorldPos(rawPos, bank30, true, true);
        assert(FloatNear(bellyBanked.x, 10.0f - 0.45f * std::sin(30.0f * kDegToRad), 1e-4f));
        assert(FloatNear(bellyBanked.y, 200.0f - 0.45f * std::cos(30.0f * kDegToRad), 1e-4f));

        // Inverted aircraft (refUp.y = -1.0 < 0.25): MUST fall back to world (0, -1, 0), never push UP into canopy!
        XMFLOAT4X4 invertedMat{};
        XMStoreFloat4x4(&invertedMat, XMMatrixRotationZ(XM_PI));
        const XMFLOAT3 bellyInv = ComputeUnobstructedBombSightEyeWorldPos(rawPos, invertedMat, true, true);
        assert(FloatNear(bellyInv.x, 10.0f, 1e-5f));
        assert(FloatNear(bellyInv.y, 199.55f, 1e-5f));

        // Singularity-free DownwardBombSight roll lock across 0 deg forward gaze, +10 deg up + 15 deg yaw, 15 deg roll, -35 deg down, -90 deg down
        const XMFLOAT3 optUpNorth(0.0f, 0.0f, -1.0f);
        // 0 deg straight ahead (old code had uX=0, uY=0 singularity!):
        assert(FloatNear(ComputeDownwardBombSightEyepieceRollRad(XMFLOAT3(1, 0, 0), XMFLOAT3(0, 1, 0), optUpNorth), 0.0f, 1e-5f));
        // Looking slightly UP (+10 deg) and turned right (+15 deg yaw): must stay upright (~0 deg), NOT flip 180 deg!
        {
            const XMMATRIX mUpYaw = XMMatrixRotationX(10.0f * kDegToRad) * XMMatrixRotationY(-15.0f * kDegToRad);
            XMFLOAT3 rF{}, uF{};
            XMStoreFloat3(&rF, mUpYaw.r[0]);
            XMStoreFloat3(&uF, mUpYaw.r[1]);
            const float rollUp = ComputeDownwardBombSightEyepieceRollRad(rF, uF, optUpNorth);
            assert(std::isfinite(rollUp) && std::fabs(rollUp) < 2.0f * kDegToRad);
        }
        // Head tilted 15 deg right while looking straight ahead -> exact -15 deg counter-roll
        {
            const XMMATRIX mTiltR = XMMatrixRotationZ(-15.0f * kDegToRad);
            XMFLOAT3 rF{}, uF{};
            XMStoreFloat3(&rF, mTiltR.r[0]);
            XMStoreFloat3(&uF, mTiltR.r[1]);
            const float rollTilt = ComputeDownwardBombSightEyepieceRollRad(rF, uF, optUpNorth);
            assert(FloatNear(rollTilt, -15.0f * kDegToRad, 1e-4f));
        }
        // Looking straight down (-90 deg) -> smoothly hands off to optUpNorth with roll == 0 deg and zero NaN
        {
            const XMMATRIX mDown90 = XMMatrixRotationX(-90.0f * kDegToRad);
            XMFLOAT3 rF{}, uF{};
            XMStoreFloat3(&rF, mDown90.r[0]);
            XMStoreFloat3(&uF, mDown90.r[1]);
            const float rollDown = ComputeDownwardBombSightEyepieceRollRad(rF, uF, optUpNorth);
            assert(std::isfinite(rollDown) && FloatNear(rollDown, 0.0f, 1e-4f));
        }
    }

    // 3. Bug 2: Unified W1 tripod/pintle sensitivity scaling & widened [0.35, 6.00] online IMouse counts calibration
    {
        const float dt = 1.0f / 60.0f;
        auto RunDeflectionDeg = [&](const XMFLOAT3& pivotPos, float aimSens) -> float {
            XMFLOAT3 parked(0.0f, 0.0f, -1.0f);
            bool hasParked = true;
            XMFLOAT3 vPivot(0.0f, 0.0f, 0.0f);
            uint8_t prevMask = 0u;
            const XMFLOAT3 hand0(0.0f, 0.0f, 0.0f);
            const XMFLOAT3 handMoved(-0.12f, 0.0f, 0.0f); // 12 cm left sweep
            FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
                pivotPos, hand0, hand0, true, false, dt, 18.0f,
                parked, hasParked, vPivot, prevMask, aimSens);
            XMFLOAT3 aimDir{};
            for (int k = 0; k < 20; ++k) {
                aimDir = FrostbiteWeaponBridge::ComputeTripodPivotLeverAimDirection(
                    pivotPos, handMoved, handMoved, true, false, dt, 18.0f,
                    parked, hasParked, vPivot, prevMask, aimSens);
            }
            const float len = std::sqrt(aimDir.x * aimDir.x + aimDir.y * aimDir.y + aimDir.z * aimDir.z);
            assert(FloatNear(len, 1.0f, 1e-4f));
            return std::atan2(aimDir.x, -aimDir.z) * (180.0f / XM_PI);
        };

        // Unified lever: stationary tripod (0.30m pivot) and aircraft/tank bracket MG (0.75m pivot) MUST yield identical deflection!
        const float degTripod1x  = RunDeflectionDeg(XMFLOAT3(0.0f, 0.0f, -0.30f), 1.0f);
        const float degBracket1x = RunDeflectionDeg(XMFLOAT3(0.0f, 0.0f, -0.75f), 1.0f);
        assert(FloatNear(degTripod1x, degBracket1x, 0.25f));
        assert(degTripod1x > 25.0f && degTripod1x < 40.0f); // snappy ~31 deg on 12cm sweep (0.12 / 0.22 rad)

        // Sensitivity scaling: 2.0x > 1.0x > 0.5x, and extreme bounds clamp cleanly to [0.25, 4.00]
        const float degHalf = RunDeflectionDeg(XMFLOAT3(0.0f, 0.0f, -0.50f), 0.50f);
        const float degTwo  = RunDeflectionDeg(XMFLOAT3(0.0f, 0.0f, -0.50f), 2.00f);
        const float degMinA = RunDeflectionDeg(XMFLOAT3(0.0f, 0.0f, -0.50f), 0.01f);
        const float degMinB = RunDeflectionDeg(XMFLOAT3(0.0f, 0.0f, -0.50f), 0.25f);
        const float degMaxA = RunDeflectionDeg(XMFLOAT3(0.0f, 0.0f, -0.50f), 9.00f);
        const float degMaxB = RunDeflectionDeg(XMFLOAT3(0.0f, 0.0f, -0.50f), 4.00f);
        assert(degHalf > 10.0f && degHalf < degTripod1x - 8.0f);
        assert(degTwo > degTripod1x + 15.0f && degTwo < 85.0f);
        assert(FloatNear(degMinA, degMinB, 0.05f));
        assert(FloatNear(degMaxA, degMaxB, 0.05f));

        // Online IMouse counts calibration: sluggish Bristol F2B / DH10 rear MG (0.25x expected speed) adapts PAST old 1.55x cap up to ~4.0x!
        float scale = 1.0f;
        const float mouseSens = 0.20f;
        const int32_t cmdDx = 120;
        const float expectedYaw = static_cast<float>(cmdDx) * (mouseSens / 25.0f);
        const float sluggishActualYaw = expectedYaw * 0.25f; // engine moves 4x slower than baseCountsPerRad
        for (int i = 0; i < 12; ++i) {
            scale = FrostbiteWeaponBridge::UpdateMountedOnlineCountsScale(scale, cmdDx, mouseSens, sluggishActualYaw);
        }
        assert(scale > 3.5f && scale <= FrostbiteWeaponBridge::kMaxMountedOnlineCountsScale);

        // Mechanical-stop guard: actual movement < 12% expected (or wrong sign) must NOT inflate scale!
        const float frozenScale = FrostbiteWeaponBridge::UpdateMountedOnlineCountsScale(1.8f, cmdDx, mouseSens, expectedYaw * 0.05f);
        assert(FloatNear(frozenScale, 1.8f, 1e-6f));
        const float wrongSignScale = FrostbiteWeaponBridge::UpdateMountedOnlineCountsScale(1.8f, cmdDx, mouseSens, -expectedYaw * 0.50f);
        assert(FloatNear(wrongSignScale, 1.8f, 1e-6f));
    }

    // 4. Bug 3: Zero-Shared-.ebx Per-Instance SWCD/WCD Clone Isolation & Concurrent Pointer Unwrapping
    {
        // UnwrapClonedDataPtr resolves concurrent clone alias back to shared orig pointer
        constexpr uintptr_t kOrig  = 0x000001AA00001000ull;
        constexpr uintptr_t kClone = 0x00007FFF00002000ull;
        constexpr uintptr_t kOther = 0x000001BB00003000ull;
        assert(FrostbiteWeaponBridge::UnwrapClonedDataPtr(kClone, kClone, kOrig) == kOrig);
        assert(FrostbiteWeaponBridge::UnwrapClonedDataPtr(kOther, kClone, kOrig) == kOther);
        assert(FrostbiteWeaponBridge::UnwrapClonedDataPtr(kClone, kClone, kClone) == 0u);

        // SoldierWeaponsComponentData (0x900) clone isolation: 0 bytes written to srcOrigSwcd!
        alignas(16) uint8_t origSwcd[FrostbiteWeaponBridge::kSizeofSoldierWeaponsCompData]{};
        alignas(16) uint8_t origSwcdSnap[FrostbiteWeaponBridge::kSizeofSoldierWeaponsCompData]{};
        alignas(16) uint8_t cloneSwcd[FrostbiteWeaponBridge::kSizeofSoldierWeaponsCompData]{};
        for (size_t i = 0; i < sizeof(origSwcd); ++i) {
            origSwcd[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
        }
        const uint64_t fakeVtable = 0x0000000143E91EF8ull;
        const uint64_t fakeSkel   = 0x00000210DEADBEF0ull;
        std::memcpy(origSwcd + 0x0000, &fakeVtable, sizeof(fakeVtable));
        std::memcpy(origSwcd + 0x08C8, &fakeSkel, sizeof(fakeSkel));
        origSwcd[FrostbiteWeaponBridge::kOffSwcDataUseExtAimDirPublic] = 0u;
        std::memcpy(origSwcdSnap, origSwcd, sizeof(origSwcd));

        XMFLOAT4X4 muzzleFb{};
        XMStoreFloat4x4(&muzzleFb, XMMatrixTranslation(123.5f, 45.25f, -67.75f));
        muzzleFb._14 = 9.0f; muzzleFb._24 = 8.0f; muzzleFb._34 = 7.0f; muzzleFb._44 = 1.0f;

        assert(!FrostbiteWeaponBridge::PatchSwcdCloneForExternalAimDir(origSwcd, origSwcd, sizeof(origSwcd), muzzleFb));
        assert(!FrostbiteWeaponBridge::PatchSwcdCloneForExternalAimDir(origSwcd, cloneSwcd, 0x100, muzzleFb));
        assert(FrostbiteWeaponBridge::PatchSwcdCloneForExternalAimDir(origSwcd, cloneSwcd, sizeof(cloneSwcd), muzzleFb));

        // Shared origSwcd MUST be 100% bit-identical (0 bytes mutated!)
        assert(std::memcmp(origSwcd, origSwcdSnap, sizeof(origSwcd)) == 0);
        // Clone preserves vtable & WeaponSkeleton*, patches AimDir (+0x70) with zeroed w-lane and UseExternalAimDir (+0x8F0 = 1)
        uint64_t outVt = 0, outSkel = 0;
        std::memcpy(&outVt, cloneSwcd + 0x0000, sizeof(outVt));
        std::memcpy(&outSkel, cloneSwcd + 0x08C8, sizeof(outSkel));
        assert(outVt == fakeVtable);
        assert(outSkel == fakeSkel);
        XMFLOAT4X4 outAimDir{};
        std::memcpy(&outAimDir, cloneSwcd + FrostbiteWeaponBridge::kOffSwcDataAimDirPublic, sizeof(outAimDir));
        assert(FloatNear(outAimDir._41, 123.5f, 1e-5f));
        assert(FloatNear(outAimDir._42, 45.25f, 1e-5f));
        assert(FloatNear(outAimDir._43, -67.75f, 1e-5f));
        assert(FloatNear(outAimDir._14, 0.0f, 1e-6f));
        assert(FloatNear(outAimDir._44, 0.0f, 1e-6f));
        assert(cloneSwcd[FrostbiteWeaponBridge::kOffSwcDataUseExtAimDirPublic] == 1u);

        // WeaponComponentData (0x170) clone isolation: 0 bytes written to srcOrigWcd!
        alignas(16) uint8_t origWcd[FrostbiteWeaponBridge::kSizeofWeaponCompData]{};
        alignas(16) uint8_t origWcdSnap[FrostbiteWeaponBridge::kSizeofWeaponCompData]{};
        alignas(16) uint8_t cloneWcd[FrostbiteWeaponBridge::kSizeofWeaponCompData]{};
        for (size_t i = 0; i < sizeof(origWcd); ++i) {
            origWcd[i] = static_cast<uint8_t>((i * 53u + 7u) & 0xFFu);
        }
        const uint64_t fakeWcdVt = 0x0000000143F39BA8ull;
        std::memcpy(origWcd + 0x0000, &fakeWcdVt, sizeof(fakeWcdVt));
        origWcd[FrostbiteWeaponBridge::kOffWcdOverrideShootspacePub] = 0u;
        std::memcpy(origWcdSnap, origWcd, sizeof(origWcd));

        assert(!FrostbiteWeaponBridge::PatchWcdCloneForOverrideShootspace(origWcd, origWcd, sizeof(origWcd), muzzleFb));
        assert(FrostbiteWeaponBridge::PatchWcdCloneForOverrideShootspace(origWcd, cloneWcd, sizeof(cloneWcd), muzzleFb));
        assert(std::memcmp(origWcd, origWcdSnap, sizeof(origWcd)) == 0);
        uint64_t outWcdVt = 0;
        std::memcpy(&outWcdVt, cloneWcd + 0x0000, sizeof(outWcdVt));
        assert(outWcdVt == fakeWcdVt);
        XMFLOAT4X4 outShoot{};
        std::memcpy(&outShoot, cloneWcd + FrostbiteWeaponBridge::kOffWcdShootspacePublic, sizeof(outShoot));
        assert(FloatNear(outShoot._41, 123.5f, 1e-5f));
        assert(FloatNear(outShoot._42, 45.25f, 1e-5f));
        assert(FloatNear(outShoot._43, -67.75f, 1e-5f));
        assert(FloatNear(outShoot._44, 0.0f, 1e-6f));
        assert(cloneWcd[FrostbiteWeaponBridge::kOffWcdOverrideShootspacePub] == 1u);
    }

    std::cout << "[PASS] TestWave14BombSightUnobstructedUnifiedTripodSensitivityAndSwcdCloneIsolation" << std::endl;
}

static void TestWave15CavalryHeadAnchorForearm6DofMeleeCooldownBarAndLanceCharge() {
    using namespace bf1vr;
    using namespace bf1vr::input;
    using bf1::FrostbiteWeaponBridge;
    using namespace DirectX;
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. ComputeCavalryRiderHeadBoundEyeWorldPos: 0.000m uphill slope follow + >80% 3 Hz gallop bob attenuation
    {
        FrostbiteWeaponBridge::CavalryHeadLocalFilterState filterState{};

        // Build horse hull matrix pitched uphill +20 deg around Right axis (+X) with origin shifted +3.5m higher
        // (left = +X, up = rotated +Y, fwd = rotated +Z; wait Frostbite/right-handed column/row basis in helper uses row0=L, row1=U, row2=F, row3=O)
        const float pitchRad = 20.0f * kDegToRad;
        const float c = std::cos(pitchRad);
        const float s = std::sin(pitchRad);
        XMFLOAT4X4 flatHorseHull = MakeIdentityFloat4x4();
        flatHorseHull._41 = 10.0f;
        flatHorseHull._42 = 20.0f;
        flatHorseHull._43 = -5.0f;

        // Rider Head bone sits 2.25m above horse origin along horse Up (and 0.14m forward along +Z before helper's +0.08m / +0.06m)
        const XMFLOAT3 initialHeadWorld(10.0f, 20.0f + 2.17f, -5.0f + 0.08f);
        float outPitch = 0.0f;
        const XMFLOAT3 eye0 = FrostbiteWeaponBridge::ComputeCavalryRiderHeadBoundEyeWorldPos(
            /*hasHorseHull3D=*/true, flatHorseHull,
            /*hasLiveRiderHeadWorld=*/true, initialHeadWorld, /*headIsNeckFallback=*/false,
            /*dtSeconds=*/1.0f / 90.0f, /*resetFilter=*/true, filterState, &outPitch);
        assert(FloatNear(outPitch, 0.0f, 1e-4f));
        assert(FloatNear(eye0.x, 10.0f, 1e-4f));
        assert(FloatNear(eye0.y, 20.0f + 2.25f, 1e-4f));
        assert(FloatNear(eye0.z, -5.0f + 0.14f, 1e-4f));

        // Now jump the horse onto a +20 deg uphill slope (F = (0, sin20, cos20), U = (0, cos20, -sin20)) and +3.5m elevation on the VERY NEXT TICK!
        XMFLOAT4X4 uphillHorseHull = MakeIdentityFloat4x4();
        uphillHorseHull._11 = 1.0f; uphillHorseHull._12 = 0.0f; uphillHorseHull._13 = 0.0f;
        uphillHorseHull._21 = 0.0f; uphillHorseHull._22 = c;    uphillHorseHull._23 = -s;
        uphillHorseHull._31 = 0.0f; uphillHorseHull._32 = s;    uphillHorseHull._33 = c;
        uphillHorseHull._41 = 10.0f;
        uphillHorseHull._42 = 23.5f;
        uphillHorseHull._43 = -3.0f;

        // Live head sits at the same local saddle offset inside the uphill basis:
        const XMFLOAT3 uphillHeadWorld(
            uphillHorseHull._41 + 2.17f * uphillHorseHull._21 + 0.08f * uphillHorseHull._31,
            uphillHorseHull._42 + 2.17f * uphillHorseHull._22 + 0.08f * uphillHorseHull._32,
            uphillHorseHull._43 + 2.17f * uphillHorseHull._23 + 0.08f * uphillHorseHull._33);
        float uphillOutPitch = 0.0f;
        const XMFLOAT3 eyeUphill = FrostbiteWeaponBridge::ComputeCavalryRiderHeadBoundEyeWorldPos(
            /*hasHorseHull3D=*/true, uphillHorseHull,
            /*hasLiveRiderHeadWorld=*/true, uphillHeadWorld, /*headIsNeckFallback=*/false,
            /*dtSeconds=*/1.0f / 90.0f, /*resetFilter=*/false, filterState, &uphillOutPitch);
        const XMFLOAT3 expectedUphill(
            uphillHorseHull._41 + 2.25f * uphillHorseHull._21 + 0.14f * uphillHorseHull._31,
            uphillHorseHull._42 + 2.25f * uphillHorseHull._22 + 0.14f * uphillHorseHull._32,
            uphillHorseHull._43 + 2.25f * uphillHorseHull._23 + 0.14f * uphillHorseHull._33);
        assert(FloatNear(uphillOutPitch, pitchRad, 1e-4f));
        // 0.000m vertical or forward lag relative to unfiltered current-tick 3D horse hull!
        assert(FloatNear(eyeUphill.x, expectedUphill.x, 1e-4f));
        assert(FloatNear(eyeUphill.y, expectedUphill.y, 1e-4f));
        assert(FloatNear(eyeUphill.z, expectedUphill.z, 1e-4f));

        // 3.0 Hz vertical gallop bobbing (+/-0.25m, 0.50m peak-to-peak) over 3.0s at 90 Hz MUST attenuate by > 80% (steady p2p < 0.09m)
        float minY = +1e9f, maxY = -1e9f;
        for (int f = 0; f < 270; ++f) {
            const float t = static_cast<float>(f) / 90.0f;
            const float bobY = 0.25f * std::sin(2.0f * XM_PI * 3.0f * t);
            const XMFLOAT3 bobHeadWorld(10.0f, 20.0f + 2.17f + bobY, -5.0f + 0.08f);
            const XMFLOAT3 filteredEye = FrostbiteWeaponBridge::ComputeCavalryRiderHeadBoundEyeWorldPos(
                true, flatHorseHull, true, bobHeadWorld, false, 1.0f / 90.0f, false, filterState);
            if (f >= 90) { // steady-state after initial 1s settle
                if (filteredEye.y < minY) minY = filteredEye.y;
                if (filteredEye.y > maxY) maxY = filteredEye.y;
            }
        }
        const float steadyP2P = maxY - minY;
        assert(steadyP2P > 0.0f && steadyP2P < 0.09f); // 0.50m input -> <0.09m output (>82% attenuation)
    }

    // 2. bf1::ComputeCavalryMotionComfortVignette: 0.0f calm cruise vs sprint / slope jump / turn ramp & decay
    {
        float smoothed = 0.0f;
        for (int f = 0; f < 30; ++f) {
            const float v = bf1::ComputeCavalryMotionComfortVignette(
                /*sprintHeld=*/false, /*horizSpeedMps=*/5.5f, /*absVertSpeedMps=*/0.3f,
                /*absHorsePitchRad=*/0.05f, /*absYawRateRadPerSec=*/0.15f, 1.0f / 90.0f, smoothed);
            assert(FloatNear(v, 0.0f, 1e-6f));
        }

        // Full sprint + jump vertical velocity + sharp turn -> smooth ramp > 0.35f
        for (int f = 0; f < 45; ++f) {
            bf1::ComputeCavalryMotionComfortVignette(
                /*sprintHeld=*/true, /*horizSpeedMps=*/9.5f, /*absVertSpeedMps=*/3.8f,
                /*absHorsePitchRad=*/0.35f, /*absYawRateRadPerSec=*/1.10f, 1.0f / 90.0f, smoothed);
        }
        assert(smoothed > 0.35f && smoothed <= 0.85f);

        // Returning to calm cruise decays completely back to 0.0f within ~2.0s
        for (int f = 0; f < 180; ++f) {
            bf1::ComputeCavalryMotionComfortVignette(
                /*sprintHeld=*/false, /*horizSpeedMps=*/4.0f, /*absVertSpeedMps=*/0.1f,
                /*absHorsePitchRad=*/0.02f, /*absYawRateRadPerSec=*/0.05f, 1.0f / 90.0f, smoothed);
        }
        assert(FloatNear(smoothed, 0.0f, 1e-5f));
    }

    // 3. VRInputMapper Cavalry Rifle 2H Foregrip (Zero Left-Chord Leak), Graded Melee Damping,
    //    Dual Trigger (Swing + RT) Strict Cooldown (0.65s / 0.95s), Ready Haptic & MC Recharge Bar
    {
        VRConfig cfg{};
        VRInputMapper mapper;
        const float half45 = 0.39269908f;
        const XrQuaternionf levelGripRot{ std::sin(half45), 0.0f, 0.0f, std::cos(half45) };

        // 3a. Cavalry Rifle (Winchester 1895): Left Grip at foregrip latches 2H WITHOUT setting vehicleLeftChordHeld while steering!
        {
            VRInputFrameInput rifleIn{};
            rifleIn.deltaTimeSeconds = 1.0f / 90.0f;
            rifleIn.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
            rifleIn.hmdPoseValid = true;
            rifleIn.inVehicleOrTurret = true;
            rifleIn.inVehicleDriver = true;
            rifleIn.inCavalryRider = true;
            rifleIn.inCavalryMeleeWeapon = false;
            rifleIn.inCavalryRifleWeapon = true;
            rifleIn.allowTwoHandedForegrip = true;
            rifleIn.isFirearmEquipped = true;
            rifleIn.rightHandPose = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.10f, 1.35f, -0.25f } } };
            rifleIn.rightAimPose  = rifleIn.rightHandPose;
            rifleIn.leftHandPose  = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.10f, 1.35f, -0.53f } } };
            rifleIn.leftInput.grip = 0.90f;
            rifleIn.leftInput.thumbstick = XrVector2f{ -0.80f, 0.75f }; // Steering left & forward simultaneously!

            const VRInputFrameOutput oRifle = mapper.Update(rifleIn, cfg);
            assert(oRifle.foregrip.isTwoHandedGripping == true);
            assert(oRifle.vehicleLeftChordHeld == false);
            assert(std::fabs(oRifle.vehicleDriveStick.x) > 0.5f);
            assert(oRifle.vehicleDriveStick.y > 0.5f);
        }

        // 3b. Graded Inertia Damping: Lance rotates less per step than Saber under identical 45-deg controller snap
        {
            auto measureSingleStepYawDeg = [&](bool isMelee, bool isLance) -> float {
                VRInputMapper m;
                VRInputFrameInput fIn{};
                fIn.deltaTimeSeconds = 1.0f / 90.0f;
                fIn.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
                fIn.hmdPoseValid = true;
                fIn.inVehicleOrTurret = true;
                fIn.inVehicleDriver = true;
                fIn.inCavalryRider = true;
                fIn.inCavalryMeleeWeapon = isMelee;
                fIn.inCavalryLanceWeapon = isLance;
                fIn.inCavalryRifleWeapon = !isMelee;
                fIn.allowTwoHandedForegrip = false;
                fIn.rightHandPose = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.15f, 1.30f, -0.25f } } };
                fIn.rightAimPose  = fIn.rightHandPose;
                fIn.leftHandPose  = { true, true, XrPosef{ levelGripRot, XrVector3f{ -0.20f, 1.25f, -0.35f } } };
                (void)m.Update(fIn, cfg); // Initialize smoothed pose

                // Snap controller yaw +45 deg around Y
                const XMVECTOR qBase = XMVectorSet(levelGripRot.x, levelGripRot.y, levelGripRot.z, levelGripRot.w);
                const XMVECTOR qYaw  = XMQuaternionRotationAxis(XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), 45.0f * kDegToRad);
                const XMVECTOR qSnap = XMQuaternionNormalize(XMQuaternionMultiply(qBase, qYaw));
                XMStoreFloat4(reinterpret_cast<XMFLOAT4*>(&fIn.rightHandPose.pose.orientation), qSnap);
                fIn.rightAimPose = fIn.rightHandPose;
                const VRInputFrameOutput o = m.Update(fIn, cfg);
                const XMVECTOR qOut = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(&o.effectiveRightWeaponPose.orientation));
                const float dot = std::clamp(std::fabs(XMVectorGetX(XMQuaternionDot(qBase, qOut))), 0.0f, 1.0f);
                return (2.0f * std::acos(dot)) / kDegToRad;
            };
            const float lanceStepDeg = measureSingleStepYawDeg(true,  true);
            const float saberStepDeg = measureSingleStepYawDeg(true,  false);
            const float rifleStepDeg = measureSingleStepYawDeg(false, false);
            assert(lanceStepDeg > 0.1f && lanceStepDeg < saberStepDeg);
            assert(saberStepDeg < rifleStepDeg);
        }

        // 3c. Saber & Lance Dual Trigger (RT + Swing) Strict Cooldown Lock + Ready Haptic + MC Recharge Bar Fade
        {
            VRInputMapper mSaber;
            VRInputFrameInput sIn{};
            sIn.deltaTimeSeconds = 1.0f / 90.0f;
            sIn.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
            sIn.hmdPoseValid = true;
            sIn.inVehicleOrTurret = true;
            sIn.inVehicleDriver = true;
            sIn.inCavalryRider = true;
            sIn.inCavalryMeleeWeapon = true;
            sIn.inCavalryLanceWeapon = false;
            sIn.allowTwoHandedForegrip = false;
            sIn.rightHandPose = { true, true, XrPosef{ levelGripRot, XrVector3f{ +0.18f, 1.32f, -0.25f } } };
            sIn.rightAimPose  = sIn.rightHandPose;

            // Idle before any swing -> recharge bar hidden
            const auto oIdle = mSaber.Update(sIn, cfg);
            assert(!oIdle.showMeleeRechargeBar && FloatNear(oIdle.meleeRechargeBarAlpha, 0.0f, 1e-6f));

            // Frame 1: RT pressed -> immediate Saber attack + recharge bar starts at ~0.02
            sIn.rightInput.trigger = 0.95f;
            const auto oStrike = mSaber.Update(sIn, cfg);
            assert(oStrike.fireJustPressed == true);
            assert(oStrike.fireHeld == true);
            assert(oStrike.cavalrySwingFireActive == true);
            assert(oStrike.showMeleeRechargeBar == true);
            assert(oStrike.meleeRechargeProgress >= 0.0f && oStrike.meleeRechargeProgress < 0.05f);
            assert(FloatNear(oStrike.meleeRechargeBarAlpha, 1.0f, 1e-5f));

            // Rapid RT mash + 3.5 m/s physical swing during cooldown (<0.65s) MUST be strictly blocked!
            bool readyHapticSeen = false;
            for (int f = 1; f <= 30; ++f) {
                sIn.rightInput.trigger = (f % 3 == 0) ? 0.95f : 0.0f; // rapid mash
                sIn.rightHandPose.pose.position.x = (f % 2 == 0) ? +0.24f : +0.18f; // 5.4 m/s swing!
                sIn.rightAimPose = sIn.rightHandPose;
                const auto oMid = mSaber.Update(sIn, cfg);
                assert(oMid.fireJustPressed == false); // blocked by cooldown!
                if (f >= 12) {
                    assert(oMid.fireHeld == false);
                }
                assert(oMid.showMeleeRechargeBar == true);
                for (const auto h : oMid.hapticEvents) {
                    if (h == xr::WeaponHapticKind::ForegripSnap) readyHapticSeen = true;
                }
            }
            assert(!readyHapticSeen); // 30/90 = 0.33s < 0.65s Saber CD

            // Advance past 0.65s Saber cooldown (another ~35 frames at 90 Hz) with zero trigger/swing
            sIn.rightInput.trigger = 0.0f;
            for (int f = 0; f < 35; ++f) {
                const auto oCool = mSaber.Update(sIn, cfg);
                for (const auto h : oCool.hapticEvents) {
                    if (h == xr::WeaponHapticKind::ForegripSnap) readyHapticSeen = true;
                }
            }
            assert(readyHapticSeen); // Light haptic pulse emitted upon reaching 100%!

            // Subsequent ~0.45s (45 frames) smoothly fades recharge bar alpha down to 0.0f
            VRInputFrameOutput oFaded{};
            for (int f = 0; f < 45; ++f) {
                oFaded = mSaber.Update(sIn, cfg);
            }
            assert(!oFaded.showMeleeRechargeBar);
            assert(FloatNear(oFaded.meleeRechargeBarAlpha, 0.0f, 1e-5f));
        }
    }

    // 4. IsCavalryLanceCouchedForwardPose & Couched Sprint + Hold-LT Impale Charge
    {
        // Forward in OpenXR (-Z) matching horse forward (0, 0, -1)
        assert(FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            XMFLOAT3(0.0f, 0.0f, -1.0f), XMFLOAT3(0.0f, 0.0f, -1.0f)));
        // 28 deg yaw & -15 deg pitch -> inside sector -> true
        assert(FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            XMFLOAT3(std::sin(28.0f * kDegToRad) * std::cos(15.0f * kDegToRad),
                     -std::sin(15.0f * kDegToRad),
                     -std::cos(28.0f * kDegToRad) * std::cos(15.0f * kDegToRad)),
            XMFLOAT3(0.0f, 0.0f, -1.0f)));
        // Explicit 4-arg call stays symmetric: 60 deg sideways or +45 deg skyward -> false
        assert(!FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            XMFLOAT3(std::sin(60.0f * kDegToRad), 0.0f, -std::cos(60.0f * kDegToRad)),
            XMFLOAT3(0.0f, 0.0f, -1.0f), 35.0f, 25.0f));
        assert(!FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            XMFLOAT3(0.0f, std::sin(45.0f * kDegToRad), -std::cos(45.0f * kDegToRad)),
            XMFLOAT3(0.0f, 0.0f, -1.0f), 35.0f, 25.0f));

        VRConfig cfg{};
        VRInputMapper mLance;
        // Identity orientation points OpenXR -Z forward!
        const XrQuaternionf fwdOrient{ 0.0f, 0.0f, 0.0f, 1.0f };
        const float half60Yaw = 30.0f * kDegToRad;
        const XrQuaternionf sideOrient{ 0.0f, std::sin(half60Yaw), 0.0f, std::cos(half60Yaw) }; // rotated +60 deg around +Y

        VRInputFrameInput lIn{};
        lIn.deltaTimeSeconds = 1.0f / 90.0f;
        lIn.hmdPose = XrPosef{ fwdOrient, { 0.0f, 1.65f, 0.0f } };
        lIn.hmdPoseValid = true;
        lIn.inVehicleOrTurret = true;
        lIn.inVehicleDriver = true;
        lIn.inCavalryRider = true;
        lIn.inCavalryMeleeWeapon = true;
        lIn.inCavalryLanceWeapon = true;
        lIn.hasCavalryHorseForwardStage = true;
        lIn.cavalryHorseForwardStage = XrVector3f{ 0.0f, 0.0f, -1.0f };
        lIn.allowTwoHandedForegrip = false;

        // 4a. Non-sprinting or sideways lance + LT press MUST NOT trigger charge (protects cooldown!)
        lIn.rightHandPose = { true, true, XrPosef{ sideOrient, XrVector3f{ +0.18f, 1.32f, -0.25f } } };
        lIn.rightAimPose  = lIn.rightHandPose;
        lIn.leftInput.thumbstick = XrVector2f{ 0.0f, 0.85f };
        lIn.leftInput.thumbstickClick = true; // trigger L3 gallop sprint latch
        lIn.leftInput.trigger = 0.95f;
        const auto oSideways = mLance.Update(lIn, cfg);
        assert(!oSideways.cavalryLanceChargeActive);
        assert(!oSideways.engineSecondaryUseHeld);

        // Point lance straight forward (-Z) into couched position while settled at gallop sprint
        lIn.leftInput.trigger = 0.0f;
        lIn.leftInput.thumbstickClick = false;
        VRInputMapper mLance2;
        lIn.rightHandPose = { true, true, XrPosef{ fwdOrient, XrVector3f{ +0.18f, 1.32f, -0.25f } } };
        lIn.rightAimPose  = lIn.rightHandPose;
        lIn.leftInput.thumbstick = XrVector2f{ 0.0f, 0.85f };
        lIn.leftInput.thumbstickClick = true;
        auto oSprintWarm = mLance2.Update(lIn, cfg);
        assert(oSprintWarm.cavalrySprintHeld == true);
        assert(!oSprintWarm.cavalryLanceChargeActive);

        // 4b. Now hold LT while sprinting forward AND lance couched forward -> Impale Charge ENGAGES continuously!
        lIn.leftInput.thumbstickClick = false;
        lIn.leftInput.trigger = 0.95f;
        const auto oChargeStart = mLance2.Update(lIn, cfg);
        assert(oChargeStart.cavalryLanceChargeActive == true);
        assert(oChargeStart.engineSecondaryUseHeld == true);

        // Holding LT + pressing RT during active charge keeps Zoom held & suppresses normal melee!
        lIn.rightInput.trigger = 0.95f;
        const auto oDuringCharge = mLance2.Update(lIn, cfg);
        assert(oDuringCharge.cavalryLanceChargeActive == true);
        assert(oDuringCharge.engineSecondaryUseHeld == true);
        assert(oDuringCharge.fireHeld == false && oDuringCharge.fireJustPressed == false);

        // Releasing LT immediately ends Lance Charge & enters cooldown
        lIn.leftInput.trigger = 0.0f;
        lIn.rightInput.trigger = 0.0f;
        const auto oReleased = mLance2.Update(lIn, cfg);
        assert(!oReleased.cavalryLanceChargeActive);
        assert(!oReleased.engineSecondaryUseHeld);
    }

    std::cout << "[PASS] TestWave15CavalryHeadAnchorForearm6DofMeleeCooldownBarAndLanceCharge" << std::endl;
}

static void TestWave16LanceChargeHoldUiVignetteAndParabolicProjectiles() {
    using namespace bf1vr;
    using namespace bf1vr::input;
    using bf1::FrostbiteWeaponBridge;
    using namespace DirectX;
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. Live +25 deg (+0.436 rad) wrist pitch & 40 deg yaw accepted by forgiving Wave 16 couch cone [-35, +42] deg, +-45 deg yaw
    {
        const float pitch26 = 26.0f * kDegToRad;
        const float yaw40   = 40.0f * kDegToRad;
        const XMFLOAT3 lanceUp26(
            std::sin(yaw40) * std::cos(pitch26),
            std::sin(pitch26),
            -std::cos(yaw40) * std::cos(pitch26));
        assert(FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            lanceUp26, XMFLOAT3(0.0f, 0.0f, -1.0f), 45.0f, 42.0f, -35.0f));
        // Pointing downward -40 deg (< -35) or upward +55 deg (> +42) is NOT couched
        assert(!FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            XMFLOAT3(0.0f, -std::sin(40.0f * kDegToRad), -std::cos(40.0f * kDegToRad)),
            XMFLOAT3(0.0f, 0.0f, -1.0f), 45.0f, 42.0f, -35.0f));
        assert(!FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            XMFLOAT3(0.0f, std::sin(55.0f * kDegToRad), -std::cos(55.0f * kDegToRad)),
            XMFLOAT3(0.0f, 0.0f, -1.0f), 45.0f, 42.0f, -35.0f));
    }

    // 2. Hold-LT Lance Charge Ring Draining -> Cooldown Refill Ring -> Ready Haptic & Strong Tunnel Vignette
    {
        VRConfig cfg{};
        VRInputMapper mapper;
        // Aim lance forward (-Z) pitched up +25 deg (matching live log 0.436 rad)
        const float halfPitch25 = 12.5f * kDegToRad;
        const XrQuaternionf lanceUp25{ std::sin(halfPitch25), 0.0f, 0.0f, std::cos(halfPitch25) };

        VRInputFrameInput in{};
        in.deltaTimeSeconds = 1.0f / 90.0f;
        in.hmdPose = XrPosef{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
        in.hmdPoseValid = true;
        in.inVehicleOrTurret = true;
        in.inVehicleDriver = true;
        in.inCavalryRider = true;
        in.inCavalryMeleeWeapon = true;
        in.inCavalryLanceWeapon = true;
        in.hasCavalryHorseForwardStage = true;
        in.cavalryHorseForwardStage = XrVector3f{ 0.0f, 0.0f, -1.0f };
        in.allowTwoHandedForegrip = false;
        in.rightHandPose = { true, true, XrPosef{ lanceUp25, XrVector3f{ +0.18f, 1.32f, -0.25f } } };
        in.rightAimPose  = in.rightHandPose;
        in.leftInput.thumbstick = XrVector2f{ 0.0f, 0.90f }; // outer-ring gallop sprint

        // Hold LT over ~1.0s (90 frames): charge active continuously, Zoom held continuously, ring drains 1.0 -> ~0.72
        in.leftInput.trigger = 0.95f;
        VRInputFrameOutput oMidCharge{};
        for (int f = 0; f < 90; ++f) {
            oMidCharge = mapper.Update(in, cfg);
            assert(oMidCharge.cavalryLanceChargeActive == true);
            assert(oMidCharge.engineSecondaryUseHeld == true);
            assert(oMidCharge.showLanceChargeRing == true);
            assert(oMidCharge.lanceChargeRingIsCooldown == false);
            assert(FloatNear(oMidCharge.lanceChargeRingAlpha, 1.0f, 1e-4f));
        }
        assert(oMidCharge.lanceChargeRingProgress > 0.65f && oMidCharge.lanceChargeRingProgress < 0.80f);

        // Release LT -> immediately exits charge & displays gray-white cooldown refill arc (0.0 -> 1.0)
        in.leftInput.trigger = 0.0f;
        const auto oCdStart = mapper.Update(in, cfg);
        assert(oCdStart.cavalryLanceChargeActive == false);
        assert(oCdStart.engineSecondaryUseHeld == false);
        assert(oCdStart.showLanceChargeRing == true);
        assert(oCdStart.lanceChargeRingIsCooldown == true);
        assert(oCdStart.lanceChargeRingProgress < 0.05f);

        // Pressing LT again mid-cooldown CANNOT bypass cooldown!
        in.leftInput.trigger = 0.95f;
        const auto oBlockedRecharge = mapper.Update(in, cfg);
        assert(oBlockedRecharge.cavalryLanceChargeActive == false);
        assert(oBlockedRecharge.showLanceChargeRing == true);
        assert(oBlockedRecharge.lanceChargeRingIsCooldown == true);

        // Wait out cooldown -> emits ready haptic & hides ring cleanly
        in.leftInput.trigger = 0.0f;
        bool readyHaptic = false;
        VRInputFrameOutput oReady{};
        for (int f = 0; f < 140; ++f) {
            oReady = mapper.Update(in, cfg);
            for (const auto h : oReady.hapticEvents) {
                if (h == xr::WeaponHapticKind::ForegripSnap) readyHaptic = true;
            }
        }
        assert(readyHaptic);
        assert(!oReady.showLanceChargeRing && FloatNear(oReady.lanceChargeRingAlpha, 0.0f, 1e-5f));

        // Intense tunnel vignette >= 0.75 during active Lance Charge, decays to 0 after release
        float vig = 0.0f;
        for (int f = 0; f < 45; ++f) {
            bf1::ComputeCavalryMotionComfortVignette(
                true, 6.0f, 0.2f, 0.05f, 0.1f, 1.0f / 90.0f, vig, /*lanceChargeActive=*/true);
        }
        assert(vig >= 0.75f && vig <= 0.85f);
        for (int f = 0; f < 180; ++f) {
            bf1::ComputeCavalryMotionComfortVignette(
                false, 3.0f, 0.1f, 0.02f, 0.05f, 1.0f / 90.0f, vig, /*lanceChargeActive=*/false);
        }
        assert(FloatNear(vig, 0.0f, 1e-5f));
    }

    // 3. Parabolic Launchers & Throwables Policy (U_Crossbow_HE / U_ATGrenade / U_Grenade_AT vs Chest Quick-Throw vs Regular Guns)
    {
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(0, 21, "Xpack0/Gameplay/Weapons/Gadgets/Support/Crossbow/U_Crossbow_HE"));
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(2, 22, "Gameplay/Gadgets/Assault/ATGrenade/U_ATGrenade"));
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(2, 23, "Gameplay/Gadgets/Grenades/No2Grenade_AT/U_Grenade_AT"));
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(5, 19, "Gameplay/Weapons/LMG/Bergmann1915MG/U_Bergmann1915MG"));
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(1, 4,  "Gameplay/Weapons/SideArms/ColtM1911/U_M1911"));

        uint8_t fc = 1, afc = 1, sb = 1;
        bool useHmd = true, syncYaw = false;

        // 3a. Handheld parabolic (Crossbow / handheld AT Grenade): restores ForceSpawnToCamera=1 + AimFollowEye=1 for Local Server GhostedProjectile authority, aims along right hand!
        bool restoreAimEye = false;
        FrostbiteWeaponBridge::ResolveInfantryShotConfigPolicy(
            /*grenadeQuickThrowHmdActive=*/false,
            /*isParabolicThrowable=*/true,
            /*origSpawnVisualAtWeaponBone=*/0u,
            fc, afc, sb, useHmd, syncYaw, &restoreAimEye);
        assert(fc == 1u && afc == 1u && sb == 0u && !useHmd && syncYaw && restoreAimEye);

        // 3b. Chest quick-throw grenade window: HMD center aim + ForceSpawnToCamera=1
        FrostbiteWeaponBridge::ResolveInfantryShotConfigPolicy(
            /*grenadeQuickThrowHmdActive=*/true,
            /*isParabolicThrowable=*/true,
            /*origSpawnVisualAtWeaponBone=*/0u,
            fc, afc, sb, useHmd, syncYaw);
        assert(fc == 1u && afc == 1u && sb == 0u && useHmd && !syncYaw);

        // 3c. Normal infantry firearms (LMG/Pistol/Rifle): preserved unchanged (ForceCam=0, SpawnVisualAtBone=1, SyncAimYawToWeapon=false)
        FrostbiteWeaponBridge::ResolveInfantryShotConfigPolicy(
            /*grenadeQuickThrowHmdActive=*/false,
            /*isParabolicThrowable=*/false,
            /*origSpawnVisualAtWeaponBone=*/1u,
            fc, afc, sb, useHmd, syncYaw);
        assert(fc == 0u && afc == 0u && sb == 1u && !useHmd && !syncYaw);
    }

    std::cout << "[PASS] TestWave16LanceChargeHoldUiVignetteAndParabolicProjectiles" << std::endl;
}

static void TestWave16_1ParabolicServerAuthorityLanceHandleAxisAndMortarMesh() {
    using namespace bf1vr;
    using namespace bf1vr::input;
    using bf1::FrostbiteWeaponBridge;
    using namespace DirectX;
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. Parabolic GhostedProjectile classification & Server-authoritative ShotConfig / AimFollowEye policy
    {
        // U_Crossbow_HE in live log has anim=0, cls=31 (wcMortarStrike)
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            0, 31, "Xpack0/Gameplay/Weapons/Gadgets/Support/Crossbow/U_Crossbow_HE"));
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            2, 22, "Gameplay/Gadgets/Grenades/Incendiary/U_Incendiary"));
        // Wave 17.1: Medic Rifle Grenade variants use _RGL_ with anim=0 / cls=20 (wcRifle) and MUST use the native parabolic IMouse path!
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            0, 20, "Xpack2/Gameplay/Weapons/FedorovAvtomat/U_FedorovAvtomat_RGL_Frag"));
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            0, 20, "Gameplay/Weapons/Common/U_RGL_HE"));
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            0, 20, "Gameplay/Weapons/M1907/U_M1907_RGL_Smoke"));
        assert(FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            0, 20, "Gameplay/Gadgets/Medic/U_RifleGrenade_HE"));
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            0, 20, "Xpack2/Gameplay/Weapons/FedorovAvtomat/U_FedorovAvtomat_Wep_Range"));
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            6, 41, "Gameplay/Gadgets/Medic/Bandages/U_Bandages"));
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            2, 41, "Gameplay/Gadgets/Common/GasMask/U_GasMask"));
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            2, 27, "Gameplay/Gadgets/Melee/ScoutKnifeM1916/U_ScoutKnifeM1916"));
        // Exclusions: Trench Periscope, Support Mortar gadget, Signal Flare gun must NOT be flagged as parabolic throwables
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            0, 31, "Gameplay/Gadgets/Recon/TrenchPeriscope/U_TrPeriscope"));
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            0, 31, "Gameplay/Gadgets/Support/Mortar/U_Mortar_HE"));
        assert(!FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            1, 4, "Gameplay/Gadgets/Recon/FlareGun/U_FlareGun"));

        // Closed-loop pitch polarity auto-correction against unmodified VeniceFPSCamera (-incomingCamMat._32)
        uint32_t streak = 0;
        // Same sign (+0.35 desired, +0.32 camera): zero mismatch
        assert(!FrostbiteWeaponBridge::EvaluateAimPitchPolarityMismatch(+0.35f, +0.32f, streak, 3u));
        assert(streak == 0u);
        // Opposite sign (+0.35 desired, -0.30 camera) for 3 consecutive ticks -> triggers polarity flip on tick 3!
        assert(!FrostbiteWeaponBridge::EvaluateAimPitchPolarityMismatch(+0.35f, -0.30f, streak, 3u));
        assert(streak == 1u);
        assert(!FrostbiteWeaponBridge::EvaluateAimPitchPolarityMismatch(+0.35f, -0.30f, streak, 3u));
        assert(streak == 2u);
        assert(FrostbiteWeaponBridge::EvaluateAimPitchPolarityMismatch(+0.35f, -0.30f, streak, 3u));
        assert(streak == 0u);
    }

    // 2. Cavalry Lance Handle/Thumb-Axis (+38 deg) Matrix & Visual Spear-Tip Couch Detection
    {
        // Standard horizontal Frostbite weapon matrix: row0 = +Left(-1,0,0), row1 = +Up(0,1,0), row2 = +Forward(0,0,-1) (det = +1)
        XMFLOAT4X4 fbHoriz{};
        fbHoriz._11 = -1.0f; fbHoriz._12 = 0.0f; fbHoriz._13 =  0.0f; fbHoriz._14 = 0.0f;
        fbHoriz._21 =  0.0f; fbHoriz._22 = 1.0f; fbHoriz._23 =  0.0f; fbHoriz._24 = 0.0f;
        fbHoriz._31 =  0.0f; fbHoriz._32 = 0.0f; fbHoriz._33 = -1.0f; fbHoriz._34 = 0.0f;
        fbHoriz._41 =  1.5f; fbHoriz._42 = 2.1f; fbHoriz._43 = -3.2f; fbHoriz._44 = 0.0f;

        const XMFLOAT4X4 lanceCarryMat = FrostbiteWeaponBridge::BuildCavalryLanceFrostbiteWeaponMatrix(fbHoriz);
        // Orthonormality & det == +1 check
        const XMVECTOR r0 = XMVectorSet(lanceCarryMat._11, lanceCarryMat._12, lanceCarryMat._13, 0.0f);
        const XMVECTOR r1 = XMVectorSet(lanceCarryMat._21, lanceCarryMat._22, lanceCarryMat._23, 0.0f);
        const XMVECTOR r2 = XMVectorSet(lanceCarryMat._31, lanceCarryMat._32, lanceCarryMat._33, 0.0f);
        assert(FloatNear(XMVectorGetX(XMVector3Length(r0)), 1.0f, 1e-4f));
        assert(FloatNear(XMVectorGetX(XMVector3Length(r1)), 1.0f, 1e-4f));
        assert(FloatNear(XMVectorGetX(XMVector3Length(r2)), 1.0f, 1e-4f));
        assert(FloatNear(XMVectorGetX(XMVector3Dot(r0, r1)), 0.0f, 1e-4f));
        assert(FloatNear(XMVectorGetX(XMVector3Dot(r1, r2)), 0.0f, 1e-4f));
        const float det = XMVectorGetX(XMVector3Dot(XMVector3Cross(r0, r1), r2));
        assert(FloatNear(det, 1.0f, 1e-4f));

        // When controller pistol barrel is dead-level (0 deg), Lance tip (Wep_Root +Y = row1) points +38 deg diagonally up-forward (NOT +90 deg skyward!)
        const float expectSin38 = std::sin(38.0f * kDegToRad);
        const float expectCos38 = std::cos(38.0f * kDegToRad);
        assert(FloatNear(lanceCarryMat._21, 0.0f, 1e-4f));
        assert(FloatNear(lanceCarryMat._22, expectSin38, 1e-4f));
        assert(FloatNear(lanceCarryMat._23, -expectCos38, 1e-4f));

        // When player tilts wrist forward by 38 deg (barrel pitched -38 deg down), Lance tip points dead-level horizontally forward (0, 0, -1)!
        const float c38 = expectCos38;
        const float s38 = expectSin38;
        const XMFLOAT3 pitchedDownBarrelFwd(0.0f, -s38, -c38);
        const XMFLOAT3 pitchedDownBarrelUp(0.0f,  c38, -s38);
        const XMFLOAT3 couchedTip = FrostbiteWeaponBridge::ComputeCavalryLanceTipDirectionFromXrAxes(
            pitchedDownBarrelFwd, pitchedDownBarrelUp);
        assert(FloatNear(couchedTip.x, 0.0f, 1e-4f));
        assert(FloatNear(couchedTip.y, 0.0f, 1e-4f));
        assert(FloatNear(couchedTip.z, -1.0f, 1e-4f));
        assert(FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            couchedTip, XMFLOAT3(0.0f, 0.0f, -1.0f),
            VRInputMapper::kCavalryLanceCouchMaxYawDeg,
            VRInputMapper::kCavalryLanceCouchMaxPitchDeg,
            VRInputMapper::kCavalryLanceCouchMinPitchDeg));

        // Holding Lance high in carry posture (+38 deg > +32 deg max couch start pitch) does NOT accidentally start charge until wrist tilts forward
        const XMFLOAT3 highCarryTip(0.0f, expectSin38, -expectCos38);
        assert(!FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            highCarryTip, XMFLOAT3(0.0f, 0.0f, -1.0f),
            VRInputMapper::kCavalryLanceCouchMaxYawDeg,
            VRInputMapper::kCavalryLanceCouchMaxPitchDeg,
            VRInputMapper::kCavalryLanceCouchMinPitchDeg));
    }

    // 3. Support Mortar Upper Barrel / Bipod Skeleton Preservation (ShouldHideMountedBoneRole)
    {
        // Deployed Support Mortar (hideAllBonesIncludingArms = true):
        //   - Hides soldier torso/head (role 1) & soldier arms/hands (roles 2..6)
        //   - MUST preserve root/skip bones (role 0) AND Wep_* mortar barrel/bipod subtree (role 7)!
        assert(!FrostbiteWeaponBridge::ShouldHideMountedBoneRole(0u /*kMountedBoneSkip*/, true, true, 1.0f));
        assert(!FrostbiteWeaponBridge::ShouldHideMountedBoneRole(7u /*kMountedBoneWeaponSubtree*/, true, true, 1.0f));
        assert(FrostbiteWeaponBridge::ShouldHideMountedBoneRole(1u /*kMountedBoneHide*/, true, true, 1.0f));
        assert(FrostbiteWeaponBridge::ShouldHideMountedBoneRole(2u /*kMountedBoneUpperArm*/, true, true, 1.0f));
        assert(FrostbiteWeaponBridge::ShouldHideMountedBoneRole(5u /*kMountedBoneHand*/, true, true, 1.0f));
        assert(!FrostbiteWeaponBridge::ShouldHideMountedBoneRole(1u /*native zero-scale*/, true, true, 0.0f));

        // Regular stationary MG (hideAllBonesIncludingArms = false): preserves arms when near seat, hides arms when walked away, always preserves Wep_*
        assert(FrostbiteWeaponBridge::ShouldHideMountedBoneRole(1u, false, false, 1.0f));
        assert(!FrostbiteWeaponBridge::ShouldHideMountedBoneRole(2u, false, false, 1.0f));
        assert(FrostbiteWeaponBridge::ShouldHideMountedBoneRole(2u, false, true, 1.0f));
        assert(!FrostbiteWeaponBridge::ShouldHideMountedBoneRole(7u, false, true, 1.0f));
    }

    std::cout << "[PASS] TestWave16_1ParabolicServerAuthorityLanceHandleAxisAndMortarMesh" << std::endl;
}

static void TestWave16_2OpenPintle360HorizontalViewFollowAndStageDecoupledLever() {
    using namespace bf1vr;
    using bf1::FrostbiteWeaponBridge;
    using bf1::VehicleSeatArchetype;
    using namespace DirectX;
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. Authoritative 360-degree vs limited-arc W1_OpenPintle classification
    {
        // True 360-deg open-pintle mounts -> MUST return true
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/GBR_QF1/GBR_QF1", "ID_P_VNAME_QF1AA", 0, 0, "QF1 AA", false, false, true, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/GBR_VickersHMG_360/GBR_VickersHMG_360", "", 0, 0, "Vickers", false, false, true, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/Planes/GBR_Bristol_F2B", "", 1, 0, "LewisMG", false, false, false, false, /*isFixedWingAircraft=*/true, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/Planes/GER_Gotha_GIV", "", 1, 0, "ParabellumMG", false, false, false, false, /*isFixedWingAircraft=*/true, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Gameplay/Vehicles/M30ScoutCar/ScoutCar", "", 1, 0, "HMG", false, false, false, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Gameplay/Vehicles/RNAS/ArmoredCar", "", 1, 0, "HMG", false, false, false, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Gameplay/Vehicles/Zeppelin/GER_Zeppelin", "", 3, 0, "HMG", false, false, false, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Gameplay/Vehicles/Zeppelin/GER_Zeppelin_AA", "", 1, 0, "QF1_AA", false, false, false, false, false, false));
        assert(FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Gameplay/Vehicles/Destroyer/HMS_Lance", "", 2, 0, "QF1", false, false, false, false, false, false));

        // Limited-arc open-pintle mounts -> MUST return false (keep fixed tripod/hull view!)
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/GBR_VickersHMG_Trench/GBR_VickersHMG_Trench", "", 0, 0, "Vickers", false, false, true, false, false, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/GER_MG08_Shield/GER_MG08_Shield", "", 0, 0, "MG08", false, false, true, false, false, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/Planes/GER_Gotha_GIV", "", 2, 0, "Becker20mm", false, false, false, false, /*isFixedWingAircraft=*/true, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/Planes/RUS_Ilya_Muromets", "", 1, 0, "Becker20mm", false, false, false, false, /*isFixedWingAircraft=*/true, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Gameplay/Vehicles/MarkV/MarkV", "", 3, 0, "Hotchkiss", false, false, false, false, false, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Gameplay/Vehicles/MAS15/ITA_MAS15", "", 1, 0, "Becker20mm", false, false, false, false, false, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Gameplay/Vehicles/YLighter/YLighter", "", 1, 0, "HMG", false, false, false, false, false, false));
        assert(!FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
            VehicleSeatArchetype::W1_OpenPintle,
            "Vehicles/Planes/GBR_Bristol_F2B", "", 1, 0, "", false, false, false, false, true, /*isWarPigeon3P=*/true));
    }

    // 2. TransformStagePointToSeatedRigLocal exact matrix equivalence & invariance
    {
        const XMFLOAT3 recenterOrigin(0.35f, 1.18f, -0.42f);
        const float testYaws[3] = { 0.0f, XM_PIDIV2, -2.3561945f };
        const XMFLOAT3 stagePt(0.15f, 1.02f, -0.78f);
        for (float yaw : testYaws) {
            const XMFLOAT3 rigPt = FrostbiteWeaponBridge::TransformStagePointToSeatedRigLocal(
                stagePt, recenterOrigin, yaw);
            const XMMATRIX expectedM =
                XMMatrixTranslation(-recenterOrigin.x, -recenterOrigin.y, -recenterOrigin.z) *
                XMMatrixRotationY(-yaw);
            XMFLOAT3 refPt{};
            XMStoreFloat3(&refPt, XMVector3TransformCoord(XMLoadFloat3(&stagePt), expectedM));
            assert(FloatNear(rigPt.x, refPt.x, 1e-5f));
            assert(FloatNear(rigPt.y, refPt.y, 1e-5f));
            assert(FloatNear(rigPt.z, refPt.z, 1e-5f));
        }
    }

    // 3. Stage-Decoupled 360-deg Lever: zero feedback loop, continuous 360-deg horizontal wrap, and 0.000 deg vertical view movement
    {
        // Standard Frostbite pedestal basis: row0 = +Left (+X), row1 = +Up (+Y), row2 = +Forward (+Z)
        XMFLOAT4X4 mountBaseFb = bf1::MakeIdentityFloat4x4();
        mountBaseFb._41 = 10.0f;
        mountBaseFb._42 = 2.0f;
        mountBaseFb._43 = -5.0f;

        const XMFLOAT3 recenterStage(0.0f, 1.20f, 0.0f);
        const float recenterYaw = 0.65f; // arbitrary room orientation
        auto makeStageFromSeatedOffset = [&](float seatRight, float seatUp, float seatBack) -> XMFLOAT3 {
            const XMMATRIX rigToStage =
                XMMatrixRotationY(recenterYaw) *
                XMMatrixTranslation(recenterStage.x, recenterStage.y, recenterStage.z);
            XMFLOAT3 out{};
            XMStoreFloat3(&out, XMVector3TransformCoord(XMVectorSet(seatRight, seatUp, seatBack, 1.0f), rigToStage));
            return out;
        };

        XMFLOAT3 parkedLocal(0.0f, 0.0f, 1.0f);
        bool hasParked = true;
        XMFLOAT3 rigPivot{};
        uint8_t prevMask = 0u;
        uint64_t prevEpoch = 1u;

        // 3a. Latch grip, then hold physical hand 100% motionless in Stage space for 120 frames:
        // even as camera/turret rotates externally, aim direction exhibits 0.00000 rad feedback drift!
        const XMFLOAT3 handStage0 = makeStageFromSeatedOffset(0.10f, -0.15f, -0.35f);
        const XMFLOAT3 handRig0 = FrostbiteWeaponBridge::TransformStagePointToSeatedRigLocal(
            handStage0, recenterStage, recenterYaw);
        XMFLOAT3 dir0 = FrostbiteWeaponBridge::ComputeStageDecoupled360PintleAimDirection(
            mountBaseFb, handRig0, handRig0, true, false, 1.0f / 90.0f, 18.0f,
            -0.5236f, 1.4835f, 1u, parkedLocal, hasParked, rigPivot, prevMask, prevEpoch, 1.0f);
        for (int f = 0; f < 120; ++f) {
            const XMFLOAT3 dirHold = FrostbiteWeaponBridge::ComputeStageDecoupled360PintleAimDirection(
                mountBaseFb, handRig0, handRig0, true, false, 1.0f / 90.0f, 18.0f,
                -0.5236f, 1.4835f, 1u, parkedLocal, hasParked, rigPivot, prevMask, prevEpoch, 1.0f);
            assert(FloatNear(dirHold.x, dir0.x, 1e-6f));
            assert(FloatNear(dirHold.y, dir0.y, 1e-6f));
            assert(FloatNear(dirHold.z, dir0.z, 1e-6f));
        }

        // 3b. Sweep hand Left in two clutch strokes to rotate turret Right (CW) continuously across all 4 quadrants (> 360 deg total!)
        float curSeatRight = 0.10f;
        float prevSimYaw = 0.0f;
        float accumulatedCwRad = 0.0f;
        for (int stroke = 0; stroke < 4; ++stroke) {
            // Re-index clutch back to right side on release
            curSeatRight = 0.22f;
            XMFLOAT3 releaseRig = FrostbiteWeaponBridge::TransformStagePointToSeatedRigLocal(
                makeStageFromSeatedOffset(curSeatRight, -0.15f, -0.35f), recenterStage, recenterYaw);
            FrostbiteWeaponBridge::ComputeStageDecoupled360PintleAimDirection(
                mountBaseFb, releaseRig, releaseRig, false, false, 1.0f / 90.0f, 18.0f,
                -0.5236f, 1.4835f, 1u, parkedLocal, hasParked, rigPivot, prevMask, prevEpoch, 1.0f);
            // Grab at right side
            FrostbiteWeaponBridge::ComputeStageDecoupled360PintleAimDirection(
                mountBaseFb, releaseRig, releaseRig, true, false, 1.0f / 90.0f, 18.0f,
                -0.5236f, 1.4835f, 1u, parkedLocal, hasParked, rigPivot, prevMask, prevEpoch, 1.0f);

            // Pull hand 0.40m Left (-X in Seated Rig-Local -> ~104 deg CW per stroke -> ~416 deg > 360 deg over 4 strokes!)
            for (int step = 0; step < 30; ++step) {
                curSeatRight -= (0.40f / 30.0f);
                const XMFLOAT3 stepRig = FrostbiteWeaponBridge::TransformStagePointToSeatedRigLocal(
                    makeStageFromSeatedOffset(curSeatRight, -0.15f, -0.35f), recenterStage, recenterYaw);
                const XMFLOAT3 worldDir = FrostbiteWeaponBridge::ComputeStageDecoupled360PintleAimDirection(
                    mountBaseFb, stepRig, stepRig, true, false, 1.0f / 90.0f, 18.0f,
                    -0.5236f, 1.4835f, 1u, parkedLocal, hasParked, rigPivot, prevMask, prevEpoch, 1.0f);
                // Pure horizontal sweep -> 0.00000 vertical gun pitch crosstalk
                assert(FloatNear(worldDir.y, 0.0f, 1e-5f));
                float simYaw = 0.0f, simPitch = 0.0f;
                assert(FrostbiteWeaponBridge::ComputeClientAimEntityLocalYawPitch(
                    mountBaseFb, worldDir, -XM_PI, XM_PI, -0.5236f, 1.4835f, simYaw, simPitch));
                const float dCw = FrostbiteWeaponBridge::WrapAngleSignedPi(simYaw - prevSimYaw);
                assert(dCw > 0.0f); // strictly monotonic CW right rotation across +-180 deg seam!
                accumulatedCwRad += dCw;
                prevSimYaw = simYaw;
            }
        }
        assert(accumulatedCwRad > XM_2PI + 0.5f); // verified > 360 deg continuous rotation!

        // 3c. Now push hand purely vertically Down (-0.30m) & Up (+0.30m):
        //     - Gun barrel elevates up to > +65 deg;
        //     - Horizontal azimuth yaw changes by 0.00000 rad;
        //     - Both stationary flat camera and mobile banking hull camera (12 deg pitch, -18 deg roll) exhibit 0.00000 rad vertical camera shift!
        const float lockedHorizSimYaw = prevSimYaw;
        XMFLOAT4X4 bankedHullCam{};
        XMStoreFloat4x4(
            &bankedHullCam,
            XMMatrixRotationZ(-18.0f * kDegToRad) *
            XMMatrixRotationX(12.0f * kDegToRad) *
            XMMatrixRotationY(0.45f) *
            XMMatrixTranslation(10.0f, 25.0f, -5.0f));
        float refDeckPitch = 0.0f, refDeckRoll = 0.0f;

        XMFLOAT3 baseTurretCamPos(10.0f, 25.8f, -5.2f);
        const XMFLOAT4X4 refTurretShoot0 = FrostbiteWeaponBridge::ComposeMountedShootSpaceFromAngles(
            mountBaseFb, baseTurretCamPos, -lockedHorizSimYaw, 0.0f);
        const XMFLOAT4X4 refTurretCam0 = FrostbiteWeaponBridge::ConvertFrostbiteLinearToCameraMatrix(refTurretShoot0);
        const XMFLOAT4X4 refMobileBasis0 = FrostbiteWeaponBridge::ComposeHullAttitudeWithTurretAzimuth(
            bankedHullCam, refTurretCam0);
        FrostbiteWeaponBridge::ExtractPitchRollFromCameraMatrix(refMobileBasis0, refDeckPitch, refDeckRoll);

        float curSeatUp = -0.15f;
        float maxReachedPitch = 0.0f;
        for (int step = 0; step < 30; ++step) {
            curSeatUp -= (0.32f / 30.0f); // push hands down -> elevate barrel up
            const XMFLOAT3 stepRig = FrostbiteWeaponBridge::TransformStagePointToSeatedRigLocal(
                makeStageFromSeatedOffset(curSeatRight, curSeatUp, -0.35f), recenterStage, recenterYaw);
            const XMFLOAT3 worldDir = FrostbiteWeaponBridge::ComputeStageDecoupled360PintleAimDirection(
                mountBaseFb, stepRig, stepRig, true, false, 1.0f / 90.0f, 18.0f,
                -0.5236f, 1.4835f, 1u, parkedLocal, hasParked, rigPivot, prevMask, prevEpoch, 1.0f);
            float simYaw = 0.0f, simPitch = 0.0f;
            assert(FrostbiteWeaponBridge::ComputeClientAimEntityLocalYawPitch(
                mountBaseFb, worldDir, -XM_PI, XM_PI, -0.5236f, 1.4835f, simYaw, simPitch));
            assert(FloatNear(FrostbiteWeaponBridge::WrapAngleSignedPi(simYaw - lockedHorizSimYaw), 0.0f, 1e-4f));
            maxReachedPitch = (std::max)(maxReachedPitch, simPitch);

            // Verify mobile/airborne camera basis maintains identical pitch & roll even as gun barrel pitches up +75 deg!
            const XMFLOAT4X4 pitchedShoot = FrostbiteWeaponBridge::ComposeMountedShootSpaceFromAngles(
                mountBaseFb, baseTurretCamPos, -simYaw, simPitch);
            const XMFLOAT4X4 pitchedTurretCam = FrostbiteWeaponBridge::ConvertFrostbiteLinearToCameraMatrix(pitchedShoot);
            const XMFLOAT4X4 mobileBasis = FrostbiteWeaponBridge::ComposeHullAttitudeWithTurretAzimuth(
                bankedHullCam, pitchedTurretCam);
            float curDeckPitch = 0.0f, curDeckRoll = 0.0f;
            FrostbiteWeaponBridge::ExtractPitchRollFromCameraMatrix(mobileBasis, curDeckPitch, curDeckRoll);
            assert(FloatNear(curDeckPitch, refDeckPitch, 1e-4f));
            assert(FloatNear(curDeckRoll, refDeckRoll, 1e-4f));
        }
        assert(maxReachedPitch > 65.0f * kDegToRad);
    }

    std::cout << "[PASS] TestWave16_2OpenPintle360HorizontalViewFollowAndStageDecoupledLever" << std::endl;
}

static void TestWave17VanillaBombsightNoAircraftMortarMapAndNativeImouseParabolicServo() {
    using namespace bf1vr;
    using bf1::FrostbiteWeaponBridge;
    using namespace DirectX;
    constexpr float kDegToRad = XM_PI / 180.0f;

    // 1. GasMask exclusion from ClassifyInfantryWeaponOptics (fixes live dxgi_proxy.log PERISCOPE false positive)
    {
        const auto gasMaskOptics = FrostbiteWeaponBridge::ClassifyInfantryWeaponOptics(
            /*isFirearmWeapon=*/false,
            /*isOneHandedWeapon=*/false,
            /*isMultiPelletShotgun=*/false,
            /*rawWeaponClass=*/41,
            /*ammoMagCapacity=*/0,
            "Gameplay/Gadgets/Common/GasMask/U_GasMask",
            "GasMask",
            /*zoomSightType=*/0,
            /*effectiveZoomFovDeg=*/11.5f,
            /*enableBreathControl=*/false,
            /*fadeToBlackInZoomTransition=*/true,
            /*allowPeekOverCover=*/true,
            /*useDetailedRangeMeterQuery=*/false,
            /*maxRangeMeterDistance=*/0.0f,
            /*useWeaponMeshZoom1p=*/true);
        assert(!gasMaskOptics.isTrenchPeriscopeOrBinoculars);
        assert(!gasMaskOptics.hasMagnifiedRifleScope);
    }

    // 2. Wave 17.1 Vanilla Bombsight preservation: suppress #56 belly mesh ONLY when !LT;
    //    cull 1P foreground (+0x0FD0) on InfantryFirstPerson and VehicleOrTurret3D DownwardBombSight (Salmson 2 / Rumpler C.I cockpit),
    //    while keeping forward tank/MG optical sights unculled.
    {
        assert(FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(true, false, true, false, false, false));
        assert(!FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(true, false, true, true, false, false));
        assert(!FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(false, false, false, false, true, true));
        assert(ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::VehicleOrTurret3D, true, VehicleOpticalSightShape::DownwardBombSight));
        assert(!ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::VehicleOrTurret3D, true, VehicleOpticalSightShape::CircularTelescopic));
        assert(ShouldCull1pForegroundForOpticalPass(ActiveCameraKind::InfantryFirstPerson, true, VehicleOpticalSightShape::None));
    }

    // 3. Native IMouse::vt[3] -> EntryInputState Infantry/Parabolic Aim Servo convergence & Invert-Y auto-recovery
    {
        const float mouseSens = 0.07f;
        const float trueRadPerCount = mouseSens / (25.0f * 0.40f); // exact nominal zoomLevel[0] gain
        float curYaw = 0.05f;
        float curPitch = 0.0f;
        const float tgtYaw = -0.35f;   // 360 wrap test
        const float tgtPitch = 62.0f * kDegToRad; // high parabolic throw arc!
        float fracX = 0.0f, fracY = 0.0f;
        int32_t dx = 0, dy = 0;

        for (int tick = 0; tick < 2; ++tick) {
            FrostbiteWeaponBridge::ComputeInfantryAimServoMouseDelta(
                curYaw, curPitch, tgtYaw, tgtPitch,
                mouseSens, 0.40f, /*invertMouseY=*/false,
                fracX, fracY, dx, dy);
            curYaw = FrostbiteWeaponBridge::WrapAngleSignedPi(curYaw + static_cast<float>(dx) * trueRadPerCount);
            curPitch = std::clamp(curPitch - static_cast<float>(dy) * trueRadPerCount, -1.48f, 1.48f);
        }
        assert(std::fabs(FrostbiteWeaponBridge::WrapAngleSignedPi(tgtYaw - curYaw)) < 0.0015f);
        assert(std::fabs(tgtPitch - curPitch) < 0.0015f);

        // Low downward throw (-55 deg) across +PI/-PI seam
        curYaw = 3.10f;
        const float tgtYawSeam = -3.05f;
        const float tgtPitchDown = -55.0f * kDegToRad;
        for (int tick = 0; tick < 2; ++tick) {
            FrostbiteWeaponBridge::ComputeInfantryAimServoMouseDelta(
                curYaw, curPitch, tgtYawSeam, tgtPitchDown,
                mouseSens, 0.40f, false,
                fracX, fracY, dx, dy);
            curYaw = FrostbiteWeaponBridge::WrapAngleSignedPi(curYaw + static_cast<float>(dx) * trueRadPerCount);
            curPitch = std::clamp(curPitch - static_cast<float>(dy) * trueRadPerCount, -1.48f, 1.48f);
        }
        assert(std::fabs(FrostbiteWeaponBridge::WrapAngleSignedPi(tgtYawSeam - curYaw)) < 0.0015f);
        assert(std::fabs(tgtPitchDown - curPitch) < 0.0015f);

        // Automatic Invert-Y polarity flip detection after 3 consecutive opposite-sign pitch observations
        uint32_t streak = 0u;
        assert(!FrostbiteWeaponBridge::EvaluateInfantryMousePitchPolarityFlip(-40, mouseSens, 0.40f, -0.05f, false, streak, 3u));
        assert(!FrostbiteWeaponBridge::EvaluateInfantryMousePitchPolarityFlip(-40, mouseSens, 0.40f, -0.05f, false, streak, 3u));
        assert(FrostbiteWeaponBridge::EvaluateInfantryMousePitchPolarityFlip(-40, mouseSens, 0.40f, -0.05f, false, streak, 3u));
        assert(streak == 0u);
        // Matching polarity resets streak cleanly
        assert(!FrostbiteWeaponBridge::EvaluateInfantryMousePitchPolarityFlip(-40, mouseSens, 0.40f, +0.05f, false, streak, 3u));
        assert(streak == 0u);

        // Inverted Y servo converges accurately when invertMouseY == true
        curYaw = 0.0f;
        curPitch = 0.0f;
        fracX = 0.0f;
        fracY = 0.0f;
        for (int tick = 0; tick < 2; ++tick) {
            FrostbiteWeaponBridge::ComputeInfantryAimServoMouseDelta(
                curYaw, curPitch, 0.25f, 45.0f * kDegToRad,
                mouseSens, 0.40f, /*invertMouseY=*/true,
                fracX, fracY, dx, dy);
            curYaw = FrostbiteWeaponBridge::WrapAngleSignedPi(curYaw + static_cast<float>(dx) * trueRadPerCount);
            curPitch = std::clamp(curPitch + static_cast<float>(dy) * trueRadPerCount, -1.48f, 1.48f);
        }
        assert(std::fabs(0.25f - curYaw) < 0.0015f);
        assert(std::fabs(45.0f * kDegToRad - curPitch) < 0.0015f);
    }

    std::cout << "[PASS] TestWave17VanillaBombsightNoAircraftMortarMapAndNativeImouseParabolicServo" << std::endl;
}

int main() {
    std::cout << "=== Running BF1VR Math, Input, IK & Telemetry Unit Tests ===" << std::endl;
    TestIdentityPose();
    TestTranslationAndRotation();
    TestProjectionMatrix();
    TestRecenterAndSnapTurn();
    TestAsymmetricReverseZProjection();
    TestFrostbiteRenderViewAndStereoIPD();
    TestSymmetricEnvelopeAndAsymmetricSubfrustumUV();
    TestVRConfigParseSerializeSanitize();
    TestRightGripBodyZonesAndActions();
    TestTwoHandedForegripHysteresisAndBarrelMath();
    TestPhysicalSquatCrouchAndZeroDoubleDip();
    TestSingleHandedBarrelJitterAndWallSafety();
    TestCameraWhitelistAndMenuSafeHudPolicy();
    TestWave2ConfigRoundTripAndSetKeyValue();
    TestSolveTwoBoneArmIKAndVirtualShoulder();
    TestWeaponErgonomicOffsetAndWave2InputFeatures();
    TestDecoupledRigYawAndScanCodePulseQueue();
    TestTransformHmdStickToSoldierBody();
    TestWave3ConfigInertiaAndVirtualGunstock();
    TestWave3_1ZeroTwistHandBasisAndGripAnchoredDeltaWep();
    TestWave3_2Skin48ProtractionPistolAndAdsLock();
    TestWave3_3NaturalBarrelPitchAndRightHandedSnapTurn();
    TestWave3_4NonSingularTorsoMicroScaleHide();
    TestWave4MountedWeaponInputAndHaptics();
    TestWave4MountedWeaponBridgeMathAndClassification();
    TestWave4_1ClientAimEntitySignsAndIMouseTurretServo();
    TestWave4_2ZeroDampingUnwrapSpadeGripAndMountedBodyHide();
    TestWave4_3LeftPitchParityTankSponsonClassificationAndDirectBarrelServo();
    TestWave4_4VirtualXInputMountedPitchTurretCurveAndCannonHudState();
    TestWave5ChestGrenadePullIronSightAlignTripodLeverAndRecoilSpring();
    TestWave5_1ShotgunPelletConePickupHoldSwitchDebounceAndCinemaConfig();
    TestWave5_2PickupPreAlignHipZoneAndEmbeddedHudBinkGuard();
    TestWave6SteamVrExactResolutionCursorClipAndZeroLatencyTankSlot();
    TestWave8CinemaLaserRayQuadIntersection();
    TestWave9PerformanceConfigAndThreadBudget();
    TestWave10ChestGadgetAndCinemaUiPolish();
    TestWave11Mortar1pSingleEyeSniperScopeAndTrenchPeriscope();
    TestWave11_1MortarOrbitAllClassOpticsFlareExclusionAndFloatingPeriscope();
    TestWave11_2AllClassOpticsEdgePeriscopeLowLeftMortarMapAndStrictShaders();
    TestWave11_3FullMortarMapTriggerOpticsForegroundCullAndPeriscopeYaw180();
    TestOpenXrRuntimeConfigAndSmartRouting();
    TestControllerPitchPresetsAndViveWandPartition();
    TestWave12Phase1VehiclesChordsAttitudeOpticsAndSeats();
    TestWave12_1CabinClampLeashAndVehicleXInputRouting();
    TestWave12_2HullYawDampingTurnVignetteAndVehicleMortarShellCam();
    TestWave13FixedWingSquareGateAirframeLoopPigeonAndCavalry();
    TestWave13_1CavalrySaddleSteeringAircraftBombsightAndAirborneW1LocalLever();
    TestWave13_2ProneAboveGroundFloorAndAimAssistMovementUnlock();
    TestWave14BombSightUnobstructedUnifiedTripodSensitivityAndSwcdCloneIsolation();
    TestWave15CavalryHeadAnchorForearm6DofMeleeCooldownBarAndLanceCharge();
    TestWave16LanceChargeHoldUiVignetteAndParabolicProjectiles();
    TestWave16_1ParabolicServerAuthorityLanceHandleAxisAndMortarMesh();
    TestWave16_2OpenPintle360HorizontalViewFollowAndStageDecoupledLever();
    TestWave17VanillaBombsightNoAircraftMortarMapAndNativeImouseParabolicServo();
    std::cout << "=== All 54 Unit Tests Passed! ===" << std::endl;
    return 0;
}

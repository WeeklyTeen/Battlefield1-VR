#pragma once

#include <openxr/openxr.h>
#include <DirectXMath.h>
#include <cmath>

namespace bf1vr::math {

using namespace DirectX;

// 将 XrVector3f 转为 DirectX XMVECTOR
inline XMVECTOR XrVector3ToXM(const XrVector3f& v) {
    return XMVectorSet(v.x, v.y, v.z, 0.0f);
}

// 将 XrQuaternionf 转为 DirectX XMVECTOR
inline XMVECTOR XrQuaternionToXM(const XrQuaternionf& q) {
    return XMVectorSet(q.x, q.y, q.z, q.w);
}

// 将 XMVECTOR 转回 XrVector3f
inline XrVector3f XMToXrVector3(FXMVECTOR v) {
    XMFLOAT3 f;
    XMStoreFloat3(&f, v);
    return XrVector3f{ f.x, f.y, f.z };
}

// 将 XMVECTOR 转回 XrQuaternionf
inline XrQuaternionf XMToXrQuaternion(FXMVECTOR q) {
    XMFLOAT4 f;
    XMStoreFloat4(&f, q);
    return XrQuaternionf{ f.x, f.y, f.z, f.w };
}

// 根据 XrPosef 计算物体或参考系的世界矩阵 (Local to World)
// DirectXMath 采用行向量约定 (v * M):
// 局部坐标向量经过旋转 R，再加上平移 T: Transform = R * T
inline XMMATRIX PoseToMatrix(const XrPosef& pose) {
    XMVECTOR q = XrQuaternionToXM(pose.orientation);
    XMMATRIX rot = XMMatrixRotationQuaternion(q);
    XMMATRIX trans = XMMatrixTranslation(pose.position.x, pose.position.y, pose.position.z);
    return rot * trans;
}

// 根据相机的世界姿态计算观察矩阵 (World to View)
// View = Inverse(PoseToMatrix(pose))
inline XMMATRIX PoseToViewMatrix(const XrPosef& pose) {
    XMMATRIX world = PoseToMatrix(pose);
    XMVECTOR det;
    return XMMatrixInverse(&det, world);
}

// 为 OpenXR 视图创建非对称透视投影矩阵 (针对 Direct3D 深度范围 [0, 1])
// 采用行向量约定 (v * M):
// OpenXR 视角切线：tanLeft (通常为负数), tanRight, tanDown (通常为负数), tanUp
// nearZ, farZ 为正视距
inline XMMATRIX CreateProjectionMatrixD3D11(const XrFovf& fov, float nearZ = 0.05f, float farZ = 500.0f, bool reverseZ = false) {
    const float tanLeft = std::tan(fov.angleLeft);
    const float tanRight = std::tan(fov.angleRight);
    const float tanDown = std::tan(fov.angleDown);
    const float tanUp = std::tan(fov.angleUp);

    const float width = tanRight - tanLeft;
    const float height = tanUp - tanDown;

    // 行向量约定 (v_view * M)，相机看向 -Z (z_view < 0, w_clip = -z_view)：
    // 当 z_view = -1 时，x_clip = x_view * (2/width) - M[2][0]，
    // 代入右边界 x_view = tanRight => x_clip = +1，可得 M[2][0] = +(tanRight + tanLeft) / width
    XMMATRIX mat = XMMatrixSet(
        2.0f / width, 0.0f, 0.0f, 0.0f,
        0.0f, 2.0f / height, 0.0f, 0.0f,
        (tanRight + tanLeft) / width, (tanUp + tanDown) / height, 0.0f, -1.0f,
        0.0f, 0.0f, 0.0f, 0.0f
    );

    if (reverseZ) {
        // 反向 Z: 近平面映射为 1.0, 远平面映射为 0.0
        mat.r[2].m128_f32[2] = nearZ / (farZ - nearZ);
        mat.r[3].m128_f32[2] = (farZ * nearZ) / (farZ - nearZ);
    } else {
        // 标准 Z: 近平面映射为 0.0, 远平面映射为 1.0
        mat.r[2].m128_f32[2] = farZ / (nearZ - farZ);
        mat.r[3].m128_f32[2] = (nearZ * farZ) / (nearZ - farZ);
    }

    return mat;
}

// 构造完整覆盖 OpenXR 非对称单眼视场角的对称包络视场角 [-Hx, +Hx] x [-Hy, +Hy]：
// 寒霜 3 WorldRenderModule::vtable[2] (+0x0BF46C7) 强制对 [rsi+0x520] 置 dirtyFlags |= 3 并调用
// RenderView::updateMatrices 重算对称投影矩阵 (抹零 proj[2][0]/proj[2][1])。
// 使用对称包络视锥驱动寒霜渲染后，所有引擎通道 (WorldRenderer / GBuffer / Sky / Post / UI) 的投影中心
// 100% 严格对齐，且完整覆盖头显鼻侧与颞侧物理极限张角，无任何边缘黑边缺失。
inline XrFovf MakeSymmetricEnvelopeFov(const XrFovf& asymmetricFov) {
    const float tanLeft  = std::tan(asymmetricFov.angleLeft);
    const float tanRight = std::tan(asymmetricFov.angleRight);
    const float tanDown  = std::tan(asymmetricFov.angleDown);
    const float tanUp    = std::tan(asymmetricFov.angleUp);

    float hx = (std::fabs(tanLeft) > std::fabs(tanRight)) ? std::fabs(tanLeft) : std::fabs(tanRight);
    float hy = (std::fabs(tanDown) > std::fabs(tanUp))    ? std::fabs(tanDown)  : std::fabs(tanUp);
    if (!(hx > 1e-4f)) hx = 1.0f;
    if (!(hy > 1e-4f)) hy = 1.0f;

    const float halfAngleX = std::atan(hx);
    const float halfAngleY = std::atan(hy);
    return XrFovf{ -halfAngleX, halfAngleX, halfAngleY, -halfAngleY };
}

// 计算从寒霜对称包络渲染纹理 [-Hx, +Hx] x [-Hy, +Hy] 到 OpenXR 物理非对称子视锥 [l, r] x [b, t] 的精确 UV 变换
// (scaleU, scaleV, offsetU, offsetV)，使得 VSMain 中 uv_fb = uv_xr * xy + zw 满足：
//   1. OpenXR 左/右/上/下物理边缘 (uv_xr = 0 或 1) 精确采样包络纹理内对应视角射线 [l, r] x [b, t]；
//   2. 单眼正前方 0 度光轴射线 (x_view = 0, y_view = 0) 精确映射至 uv_fb = (0.5, 0.5)，彻底消除非对称透镜外扩分叉！
inline XMFLOAT4 ComputeSubfrustumUvScaleOffset(
    const XrFovf& targetSubFov,
    const XrFovf& renderedSymmetricEnvelopeFov)
{
    const float l = std::tan(targetSubFov.angleLeft);
    const float r = std::tan(targetSubFov.angleRight);
    const float b = std::tan(targetSubFov.angleDown);
    const float t = std::tan(targetSubFov.angleUp);

    float hx = std::fabs(std::tan(renderedSymmetricEnvelopeFov.angleRight));
    float hy = std::fabs(std::tan(renderedSymmetricEnvelopeFov.angleUp));
    if (!(hx > 1e-4f)) hx = 1.0f;
    if (!(hy > 1e-4f)) hy = 1.0f;

    const float scaleU  = (r - l) / (2.0f * hx);
    const float offsetU = (l + hx) / (2.0f * hx);
    const float scaleV  = (t - b) / (2.0f * hy);
    const float offsetV = (hy - t) / (2.0f * hy);
    return XMFLOAT4(scaleU, scaleV, offsetU, offsetV);
}

inline XMFLOAT4 ComputeAsymmetricSubfrustumUvScaleOffset(const XrFovf& eyeAsymmetricFov) {
    return ComputeSubfrustumUvScaleOffset(eyeAsymmetricFov, MakeSymmetricEnvelopeFov(eyeAsymmetricFov));
}

// 追踪空间到游戏世界空间的转换类 (支持重定位与水平快转)
struct TrackingOrigin {
    // 追踪空间的重定位原点偏移 (米)
    XrVector3f centerOffset{ 0.0f, 0.0f, 0.0f };
    // 水平快转角度 (弧度)
    float snapTurnYaw = 0.0f;

    // 获取 worldFromTracking 转换矩阵
    XMMATRIX GetWorldFromTracking() const {
        // 先减去重定位中心，再施加水平旋转
        XMMATRIX trans = XMMatrixTranslation(-centerOffset.x, -centerOffset.y, -centerOffset.z);
        XMMATRIX rot = XMMatrixRotationY(snapTurnYaw);
        return trans * rot;
    }

    // 重置重定位中心点 (将当前头部位置对齐至前方屏幕中心高度 1.5m)
    void Recenter(const XrVector3f& currentHeadPos, float currentHeadYaw = 0.0f) {
        centerOffset.x = currentHeadPos.x;
        centerOffset.z = currentHeadPos.z;
        centerOffset.y = currentHeadPos.y - 1.5f;
        snapTurnYaw = -currentHeadYaw;
    }

    // 执行快转偏移 (例如每次按下摇杆偏转 +/- 45 度)
    void AddSnapTurn(float radians) {
        snapTurnYaw += radians;
        // 保持在 [-PI, PI] 范围
        const float twoPi = DirectX::XM_2PI;
        while (snapTurnYaw > DirectX::XM_PI) snapTurnYaw -= twoPi;
        while (snapTurnYaw < -DirectX::XM_PI) snapTurnYaw += twoPi;
    }
};

} // namespace bf1vr::math

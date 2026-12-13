#pragma once

#include <openxr/openxr.h>
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "../math/XrMath.hpp"

namespace bf1vr::bf1 {

/**
 * 寒霜 3 (Battlefield 1 Build 3779779) fb::RenderView (0x520 B) 完整数学与内存同步器。
 *
 * 所有偏移与矩阵约定均已在《钢铁风暴》实机进程中针对 [*(bf1.exe + 0x39E6D08) + 0x60] 逐字节交叉验证：
 *   - 右手坐标系 (+X Right, +Y Up, -Z Forward / +Z Back)，与 OpenXR 完全同构；
 *   - 行向量右乘约定 (v_world * View * Proj = v_clip, w_clip = -z_view)；
 *   - D3D11 Reverse-Z 深度映射 (nearPlane -> 1.0, farPlane -> 0.0)；
 *   - dirtyFlags (+0x120) 置 0 后，RenderView::operator= 直接拷贝全部 10 个预计算矩阵，保留非对称 VR 视锥。
 */
struct FrostbiteRenderView {
    static constexpr size_t kRenderViewSize     = 0x520;
    static constexpr size_t kPrevRenderViewOff  = 0x520;
    static constexpr size_t kViewInfoStride     = 0x10F0;

    static constexpr size_t kOffTransform       = 0x040; // LinearTransform (4x Vec4, row3.w = 0)
    static constexpr size_t kOffFovY            = 0x0E4; // float (rad)
    static constexpr size_t kOffDefaultFovY     = 0x0E8; // float (rad)
    static constexpr size_t kOffNearPlane       = 0x0EC; // float
    static constexpr size_t kOffFarPlane        = 0x0F0; // float
    static constexpr size_t kOffAspect          = 0x0F4; // float
    static constexpr size_t kOffDirtyFlags      = 0x120; // uint32_t (0 = clean)

    static constexpr size_t kOffFrustumTrans    = 0x130; // LinearTransform
    static constexpr size_t kOffFrustumAabbMin  = 0x170; // Vec4
    static constexpr size_t kOffFrustumAabbMax  = 0x180; // Vec4
    static constexpr size_t kOffFrustumCorners  = 0x190; // Vec4[8] interleaved (Near z=1, Far z=0)
    static constexpr size_t kOffFrustumCenter   = 0x210; // Vec4
    static constexpr size_t kOffFrustumPlanes   = 0x220; // Vec4[6] outward unit normals [Far, Near, Right, Left, Top, Bottom]
    static constexpr size_t kOffFrustumRadius   = 0x280; // float R
    static constexpr size_t kOffFrustumRadiusSq = 0x284; // float R^2

    static constexpr size_t kOffFovX            = 0x290; // float (rad)
    static constexpr size_t kOffHeightToDist    = 0x294; // float (0.5f * proj[1][1])

    static constexpr size_t kOffView            = 0x2A0;
    static constexpr size_t kOffViewTranspose   = 0x2E0;
    static constexpr size_t kOffViewInverse     = 0x320;
    static constexpr size_t kOffProj            = 0x360;
    static constexpr size_t kOffViewAtOrigin    = 0x3A0;
    static constexpr size_t kOffProjTranspose   = 0x3E0;
    static constexpr size_t kOffProjInverse     = 0x420;
    static constexpr size_t kOffViewProj        = 0x460;
    static constexpr size_t kOffViewProjTrans   = 0x4A0;
    static constexpr size_t kOffViewProjInv     = 0x4E0;

    // 从寒霜 LinearTransform (或 OpenXR 旋转矩阵) 稳定提取绕世界 +Y 轴的水平偏航角 (避免 +/-90 度俯仰万向节死锁)
    static inline float ExtractHorizontalYaw(const DirectX::XMMATRIX& m) {
        DirectX::XMFLOAT4X4 f{};
        DirectX::XMStoreFloat4x4(&f, m);
        // XMMatrixRotationY(yaw): row0 = (cos, 0, -sin), row2 = (sin, 0, cos)
        float horizLenSq = f._31 * f._31 + f._33 * f._33;
        if (horizLenSq > 1e-4f) {
            return std::atan2(f._31, f._33);
        }
        return std::atan2(-f._13, f._11);
    }

    // 将 OpenXR STAGE 空间单眼位姿合成为寒霜世界空间相机矩阵：
    //   1. 扣除重定位基准点 (recenterPos.xyz) 与基准头显朝向 (recenterYaw)，附加快转角 (snapTurnYaw)；
    //   2. 叠加到游戏士兵当帧水平朝向 (gameBaseYaw) 与眼基准世界位置 (gameBasePos)，彻底剥离鼠标俯仰对地平线的干扰，
    //      同时完整保留真实物理 6DoF 位移与双眼 IPD 空间基线向量。
    static inline DirectX::XMMATRIX ComposeEyeWorldMatrix(
        const XrPosef& eyeStagePose,
        const XrVector3f& recenterStagePos,
        float recenterHeadYaw,
        float snapTurnYaw,
        const DirectX::XMFLOAT3& gameBasePos,
        float gameBaseYaw)
    {
        using namespace DirectX;
        XMMATRIX eyeStage = math::PoseToMatrix(eyeStagePose);
        XMMATRIX toRigLocal =
            XMMatrixTranslation(-recenterStagePos.x, -recenterStagePos.y, -recenterStagePos.z) *
            XMMatrixRotationY(-recenterHeadYaw + snapTurnYaw);
        XMMATRIX eyeRigLocal = eyeStage * toRigLocal;

        XMMATRIX rigToWorld =
            XMMatrixRotationY(gameBaseYaw) *
            XMMatrixTranslation(gameBasePos.x, gameBasePos.y, gameBasePos.z);

        return eyeRigLocal * rigToWorld;
    }

    // 根据世界空间相机矩阵 (row3.w = 1) 与 OpenXR 非对称视场角，完整覆写 fb::RenderView (0x520 B) 的全部矩阵与视锥数据
    static inline void WriteEyeToRenderView(
        uint8_t* rvBytes,
        const DirectX::XMMATRIX& eyeWorldMatrix,
        const XrFovf& fov,
        float overrideNearZ = 0.0f)
    {
        using namespace DirectX;
        if (!rvBytes) return;

        float nearZ = 0.06f;
        float farZ  = 36000.0f;
        std::memcpy(&nearZ, rvBytes + kOffNearPlane, sizeof(float));
        std::memcpy(&farZ,  rvBytes + kOffFarPlane,  sizeof(float));
        if (overrideNearZ > 0.005f) {
            nearZ = overrideNearZ;
        } else if (!(nearZ >= 0.01f && nearZ <= 1.0f)) {
            nearZ = 0.06f;
        }
        if (!(farZ >= 100.0f && farZ <= 200000.0f)) {
            farZ = 36000.0f;
        }

        // 1. 归一化正交基并构造 viewMatrixInverse (即相机世界矩阵，row3.w = 1) 与 LinearTransform (row3.w = 0)
        XMVECTOR right = XMVector3Normalize(eyeWorldMatrix.r[0]);
        XMVECTOR up    = XMVector3Normalize(eyeWorldMatrix.r[1]);
        XMVECTOR back  = XMVector3Normalize(XMVector3Cross(right, up));
        up = XMVector3Normalize(XMVector3Cross(back, right));

        XMVECTOR trans0 = XMVectorSetW(eyeWorldMatrix.r[3], 0.0f);
        XMVECTOR trans1 = XMVectorSetW(eyeWorldMatrix.r[3], 1.0f);

        XMMATRIX linearTrans(
            XMVectorSetW(right, 0.0f),
            XMVectorSetW(up,    0.0f),
            XMVectorSetW(back,  0.0f),
            trans0);

        XMMATRIX viewInv(
            XMVectorSetW(right, 0.0f),
            XMVectorSetW(up,    0.0f),
            XMVectorSetW(back,  0.0f),
            trans1);

        XMVECTOR det{};
        XMMATRIX view = XMMatrixInverse(&det, viewInv);
        XMMATRIX viewT = XMMatrixTranspose(view);

        XMMATRIX viewOrigin = view;
        viewOrigin.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);

        // 2. 非对称 Reverse-Z 右手透视投影矩阵及其转置/逆矩阵
        XMMATRIX proj  = math::CreateProjectionMatrixD3D11(fov, nearZ, farZ, true);
        XMMATRIX projT = XMMatrixTranspose(proj);
        XMMATRIX projI = XMMatrixInverse(&det, proj);

        XMMATRIX vp  = view * proj;
        XMMATRIX vpT = XMMatrixTranspose(vp);
        // 用 inv(P) * inv(V) 计算 inv(VP)，避免 farZ=36000 导致单精度直接求逆损失精度
        XMMATRIX vpI = projI * viewInv;

        // 3. 写回标量 FOV / Aspect / DirtyFlags
        const float tanLeft  = std::tan(fov.angleLeft);
        const float tanRight = std::tan(fov.angleRight);
        const float tanDown  = std::tan(fov.angleDown);
        const float tanUp    = std::tan(fov.angleUp);
        const float fovY     = fov.angleUp - fov.angleDown;
        const float fovX     = fov.angleRight - fov.angleLeft;
        const float width    = tanRight - tanLeft;
        const float height   = tanUp - tanDown;
        const float aspect   = (height > 1e-5f) ? (width / height) : 1.0f;
        const float hToDist  = (height > 1e-5f) ? (1.0f / height) : 1.0f; // 0.5f * (2.0f / height)
        const uint32_t cleanFlags = 0;

        std::memcpy(rvBytes + kOffFovY,         &fovY,       sizeof(float));
        std::memcpy(rvBytes + kOffNearPlane,    &nearZ,      sizeof(float));
        std::memcpy(rvBytes + kOffFarPlane,     &farZ,       sizeof(float));
        std::memcpy(rvBytes + kOffAspect,       &aspect,     sizeof(float));
        std::memcpy(rvBytes + kOffDirtyFlags,   &cleanFlags, sizeof(uint32_t));
        std::memcpy(rvBytes + kOffFovX,         &fovX,       sizeof(float));
        std::memcpy(rvBytes + kOffHeightToDist, &hToDist,    sizeof(float));

        auto storeMat = [&](size_t off, const XMMATRIX& mat) {
            XMFLOAT4X4 tmp{};
            XMStoreFloat4x4(&tmp, mat);
            std::memcpy(rvBytes + off, &tmp, sizeof(XMFLOAT4X4));
        };

        storeMat(kOffTransform,     linearTrans);
        storeMat(kOffFrustumTrans,  linearTrans);
        storeMat(kOffView,          view);
        storeMat(kOffViewTranspose, viewT);
        storeMat(kOffViewInverse,   viewInv);
        storeMat(kOffProj,          proj);
        storeMat(kOffViewAtOrigin,  viewOrigin);
        storeMat(kOffProjTranspose, projT);
        storeMat(kOffProjInverse,   projI);
        storeMat(kOffViewProj,      vp);
        storeMat(kOffViewProjTrans, vpT);
        storeMat(kOffViewProjInv,   vpI);

        // 4. 更新视锥 8 世界角点 (与实机 +0x190..+0x20F 交替 Near/Far 顺序严格一致)、AABB、中心与包围球
        // 顺序: (-1,-1,1), (-1,-1,0), (-1,+1,1), (-1,+1,0), (+1,-1,1), (+1,-1,0), (+1,+1,1), (+1,+1,0)
        const float xs[4] = { -1.0f, -1.0f,  1.0f,  1.0f };
        const float ys[4] = { -1.0f,  1.0f, -1.0f,  1.0f };
        const float zs[2] = {  1.0f,  0.0f }; // Reverse-Z: 1 = Near, 0 = Far

        XMVECTOR corners[8]{};
        XMVECTOR aabbMin = XMVectorSet( 1e30f,  1e30f,  1e30f, 0.0f);
        XMVECTOR aabbMax = XMVectorSet(-1e30f, -1e30f, -1e30f, 0.0f);
        XMVECTOR center  = XMVectorZero();

        int idx = 0;
        for (int q = 0; q < 4; ++q) {
            for (int zi = 0; zi < 2; ++zi) {
                XMVECTOR ndc = XMVectorSet(xs[q], ys[q], zs[zi], 1.0f);
                // 在视角空间直接精确反投，彻底避免 farZ=36000 的齐次除法误差:
                // z_view = -nearZ (zi==0) 或 -farZ (zi==1)
                float zv = (zi == 0) ? -nearZ : -farZ;
                float dist = -zv;
                float xv = ((xs[q] < 0.0f) ? tanLeft : tanRight) * dist;
                float yv = ((ys[q] < 0.0f) ? tanDown : tanUp)    * dist;
                XMVECTOR worldPt = XMVectorSetW(XMVector4Transform(XMVectorSet(xv, yv, zv, 1.0f), viewInv), 0.0f);

                corners[idx] = worldPt;
                aabbMin = XMVectorMin(aabbMin, worldPt);
                aabbMax = XMVectorMax(aabbMax, worldPt);
                center  = XMVectorAdd(center, worldPt);

                XMFLOAT4 cf{};
                XMStoreFloat4(&cf, worldPt);
                cf.w = 0.0f;
                std::memcpy(rvBytes + kOffFrustumCorners + idx * sizeof(XMFLOAT4), &cf, sizeof(XMFLOAT4));
                ++idx;
            }
        }

        center = XMVectorScale(center, 0.125f);
        float maxRadiusSq = 0.0f;
        for (int i = 0; i < 8; ++i) {
            XMVECTOR diff = XMVectorSubtract(corners[i], center);
            float d2 = XMVectorGetX(XMVector3LengthSq(diff));
            if (d2 > maxRadiusSq) maxRadiusSq = d2;
        }
        float maxRadius = std::sqrt(maxRadiusSq);

        auto storeVec4ZeroW = [&](size_t off, FXMVECTOR v) {
            XMFLOAT4 f{};
            XMStoreFloat4(&f, v);
            f.w = 0.0f;
            std::memcpy(rvBytes + off, &f, sizeof(XMFLOAT4));
        };
        storeVec4ZeroW(kOffFrustumAabbMin, aabbMin);
        storeVec4ZeroW(kOffFrustumAabbMax, aabbMax);
        storeVec4ZeroW(kOffFrustumCenter,  center);
        std::memcpy(rvBytes + kOffFrustumRadius,   &maxRadius,   sizeof(float));
        std::memcpy(rvBytes + kOffFrustumRadiusSq, &maxRadiusSq, sizeof(float));

        // 5. 更新 6 个单位外法线视锥剔除平面 (+0x220..+0x27F): [Far, Near, Right, Left, Top, Bottom]
        // vpT 的 4 行即 vp 的 4 列 col0, col1, col2, col3
        XMVECTOR col0 = vpT.r[0];
        XMVECTOR col1 = vpT.r[1];
        XMVECTOR col2 = vpT.r[2];
        XMVECTOR col3 = vpT.r[3];

        XMVECTOR rawPlanes[6] = {
            XMVectorNegate(col2),                       // [0] Far    (z_clip >= 0)
            XMVectorSubtract(col2, col3),               // [1] Near   (z_clip <= w_clip => -(col3 - col2))
            XMVectorSubtract(col0, col3),               // [2] Right  (x_clip <= w_clip => -(col3 - col0))
            XMVectorNegate(XMVectorAdd(col3, col0)),    // [3] Left   (x_clip >= -w_clip => -(col3 + col0))
            XMVectorSubtract(col1, col3),               // [4] Top    (y_clip <= w_clip => -(col3 - col1))
            XMVectorNegate(XMVectorAdd(col3, col1))     // [5] Bottom (y_clip >= -w_clip => -(col3 + col1))
        };

        for (int p = 0; p < 6; ++p) {
            float norm = XMVectorGetX(XMVector3Length(rawPlanes[p]));
            XMVECTOR np = (norm > 1e-8f) ? XMVectorScale(rawPlanes[p], 1.0f / norm) : rawPlanes[p];
            XMFLOAT4 pf{};
            XMStoreFloat4(&pf, np);
            std::memcpy(rvBytes + kOffFrustumPlanes + p * sizeof(XMFLOAT4), &pf, sizeof(XMFLOAT4));
        }
    }
};

} // namespace bf1vr::bf1

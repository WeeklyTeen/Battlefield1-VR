#pragma once

#include "../math/XrMath.hpp"
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>

namespace bf1vr::input {

struct PlanarQuadFrame {
    DirectX::XMFLOAT3 center{ 0.0f, 0.0f, -2.0f };
    DirectX::XMFLOAT3 right{ 1.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 up{ 0.0f, 1.0f, 0.0f };
    float halfWidth = 1.6f;
    float halfHeight = 0.9f;
};

struct LaserQuadHit {
    bool hit = false;
    float distanceMeters = 0.0f;
    float rawU = 0.0f;
    float rawV = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    DirectX::XMFLOAT3 hitPoint{ 0.0f, 0.0f, 0.0f };
};

struct ScreenPixelPoint {
    int x = 0;
    int y = 0;
};

// Build a PlanarQuadFrame from an OpenXR quad pose (local +X right, +Y up, +Z facing viewer).
inline PlanarQuadFrame MakePlanarQuadFromPose(
    const XrPosef& quadPose,
    float widthMeters,
    float heightMeters)
{
    using namespace DirectX;
    const XMMATRIX m = bf1vr::math::PoseToMatrix(quadPose);
    PlanarQuadFrame frame{};
    frame.center = XMFLOAT3(quadPose.position.x, quadPose.position.y, quadPose.position.z);
    XMStoreFloat3(&frame.right, XMVector3Normalize(XMVectorSetW(m.r[0], 0.0f)));
    XMStoreFloat3(&frame.up, XMVector3Normalize(XMVectorSetW(m.r[1], 0.0f)));
    frame.halfWidth = widthMeters * 0.5f;
    frame.halfHeight = heightMeters * 0.5f;
    return frame;
}

// Extract ray origin and unit forward (-Z) direction from an OpenXR aim/hand pose.
inline void ExtractControllerRay(
    const XrPosef& controllerPose,
    DirectX::XMFLOAT3& outOrigin,
    DirectX::XMFLOAT3& outDirection)
{
    using namespace DirectX;
    const XMMATRIX m = bf1vr::math::PoseToMatrix(controllerPose);
    outOrigin = XMFLOAT3(controllerPose.position.x, controllerPose.position.y, controllerPose.position.z);
    const XMVECTOR fwd = XMVector3Normalize(XMVectorNegate(XMVectorSetW(m.r[2], 0.0f)));
    XMStoreFloat3(&outDirection, fwd);
}

// Intersect a 3D controller ray against a CinemaFlat planar quad.
// Texture convention: (u=0, v=0) = top-left, (u=1, v=1) = bottom-right.
inline LaserQuadHit IntersectRayWithPlanarQuad(
    const DirectX::XMFLOAT3& rayOrigin,
    const DirectX::XMFLOAT3& rayDirection,
    const PlanarQuadFrame& quad,
    float edgeMargin = 0.04f,
    float minDistanceMeters = 0.05f)
{
    using namespace DirectX;
    LaserQuadHit result{};

    if (!(quad.halfWidth > 1e-5f) || !(quad.halfHeight > 1e-5f)) {
        return result;
    }

    const XMVECTOR dirRaw = XMLoadFloat3(&rayDirection);
    const float dirLen = XMVectorGetX(XMVector3Length(dirRaw));
    if (!(dirLen > 1e-5f)) {
        return result;
    }
    const XMVECTOR dir = XMVectorScale(dirRaw, 1.0f / dirLen);
    const XMVECTOR origin = XMLoadFloat3(&rayOrigin);
    const XMVECTOR center = XMLoadFloat3(&quad.center);
    const XMVECTOR right = XMVector3Normalize(XMLoadFloat3(&quad.right));
    const XMVECTOR up = XMVector3Normalize(XMLoadFloat3(&quad.up));

    const XMVECTOR normalRaw = XMVector3Cross(right, up);
    const float normalLen = XMVectorGetX(XMVector3Length(normalRaw));
    if (!(normalLen > 1e-5f)) {
        return result;
    }
    const XMVECTOR normal = XMVectorScale(normalRaw, 1.0f / normalLen);

    const float denom = XMVectorGetX(XMVector3Dot(dir, normal));
    if (std::fabs(denom) < 1e-5f) {
        return result;
    }

    const float t = XMVectorGetX(XMVector3Dot(XMVectorSubtract(center, origin), normal)) / denom;
    if (!(t > minDistanceMeters)) {
        return result;
    }

    const XMVECTOR hitPos = XMVectorAdd(origin, XMVectorScale(dir, t));
    const XMVECTOR rel = XMVectorSubtract(hitPos, center);
    const float localX = XMVectorGetX(XMVector3Dot(rel, right));
    const float localY = XMVectorGetX(XMVector3Dot(rel, up));

    const float rawU = 0.5f + localX / (2.0f * quad.halfWidth);
    const float rawV = 0.5f - localY / (2.0f * quad.halfHeight);

    const float clampedMargin = (std::max)(0.0f, edgeMargin);
    if (rawU < -clampedMargin || rawU > 1.0f + clampedMargin ||
        rawV < -clampedMargin || rawV > 1.0f + clampedMargin) {
        return result;
    }

    result.hit = true;
    result.distanceMeters = t;
    result.rawU = rawU;
    result.rawV = rawV;
    result.u = std::clamp(rawU, 0.0f, 1.0f);
    result.v = std::clamp(rawV, 0.0f, 1.0f);
    XMStoreFloat3(&result.hitPoint, hitPos);
    return result;
}

inline LaserQuadHit IntersectControllerPoseWithPlanarQuad(
    const XrPosef& controllerPose,
    const PlanarQuadFrame& quad,
    float edgeMargin = 0.04f,
    float minDistanceMeters = 0.05f)
{
    DirectX::XMFLOAT3 origin{};
    DirectX::XMFLOAT3 dir{};
    ExtractControllerRay(controllerPose, origin, dir);
    return IntersectRayWithPlanarQuad(origin, dir, quad, edgeMargin, minDistanceMeters);
}

// Hysteresis state update for CinemaFlat trigger click / grip edge inputs.
inline bool UpdateAnalogHysteresis(
    bool wasActive,
    float value,
    float pressThreshold = 0.55f,
    float releaseThreshold = 0.35f)
{
    if (!wasActive) {
        return value >= pressThreshold;
    }
    return value > releaseThreshold;
}

// Map normalized UV in [0, 1]^2 strictly inside a window's screen rect with edge inset.
inline ScreenPixelPoint ProjectUvToClampedWindowPixel(
    float u,
    float v,
    int rectLeft,
    int rectTop,
    int rectRight,
    int rectBottom,
    int insetPx = 2)
{
    const float cu = std::clamp(u, 0.0f, 1.0f);
    const float cv = std::clamp(v, 0.0f, 1.0f);

    const int width = (std::max)(1, rectRight - rectLeft);
    const int height = (std::max)(1, rectBottom - rectTop);
    const int rawX = rectLeft + static_cast<int>(std::lround(cu * static_cast<float>(width - 1)));
    const int rawY = rectTop + static_cast<int>(std::lround(cv * static_cast<float>(height - 1)));

    const int maxInsetX = (std::max)(0, (width - 1) / 2);
    const int maxInsetY = (std::max)(0, (height - 1) / 2);
    const int safeInsetX = std::clamp(insetPx, 0, maxInsetX);
    const int safeInsetY = std::clamp(insetPx, 0, maxInsetY);

    const int minX = rectLeft + safeInsetX;
    const int maxX = rectRight - 1 - safeInsetX;
    const int minY = rectTop + safeInsetY;
    const int maxY = rectBottom - 1 - safeInsetY;

    return ScreenPixelPoint{
        std::clamp(rawX, minX, maxX),
        std::clamp(rawY, minY, maxY)
    };
}

} // namespace bf1vr::input

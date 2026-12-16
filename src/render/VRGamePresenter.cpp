#include "VRGamePresenter.hpp"
#include <d3d11_4.h>
#include "../bf1/FrostbiteRenderView.hpp"
#include "../bf1/FrostbiteTypeProbe.hpp"
#include "../input/CinemaLaserMath.hpp"
#include "../module/Logger.hpp"

#include <d3dcompiler.h>
#include <imm.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <sstream>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "imm32.lib")

using namespace DirectX;
using Microsoft::WRL::ComPtr;

namespace bf1vr::render {

namespace {

const char* g_screenShaderHLSL = R"(
cbuffer ScreenConstantBuffer : register(b0)
{
    row_major matrix ModelViewProjection;
    float4 UvScaleOffset;   // (scaleU, scaleV, offsetU, offsetV)
    float4 BorderControl;   // x: 0=normal blit, 1=optical eyecup+reticle, 2=3D Circular Mortar Map; y=tanEyepieceHalf; z=reticleStyle (1=Sniper, 2=Periscope); w=mag
    float4 EyeFovTangents;  // (tanLeft, tanRight, tanUp, tanDown) of current OpenXR eyeView.fov
    float4 ScopeTransform;  // (centerTanX, centerTanY, cosRoll, sinRoll)
};

Texture2D g_texture : register(t0);
SamplerState g_sampler : register(s0);

struct VS_INPUT
{
    float3 pos : POSITION;
    float2 uv  : TEXCOORD0;
};

struct PS_INPUT
{
    float4 pos   : SV_POSITION;
    float2 uv    : TEXCOORD0;
    float2 rawUv : TEXCOORD1;
};

PS_INPUT VSMain(VS_INPUT input)
{
    PS_INPUT output;
    output.pos   = mul(float4(input.pos, 1.0f), ModelViewProjection);
    output.uv    = input.uv * UvScaleOffset.xy + UvScaleOffset.zw;
    output.rawUv = input.uv;
    return output;
}

float4 PSMain(PS_INPUT input) : SV_TARGET
{
    if (BorderControl.x < 0.5f)
    {
        return g_texture.Sample(g_sampler, input.uv);
    }

    // Mode 1: Horizon-Locked Floating Optical Eyepiece + 100% Light-Tight Black Eyecup + Etched Sniper / Dual-Tube Periscope Reticle
    if (BorderControl.x < 1.5f)
    {
        float tanX   = lerp(EyeFovTangents.x, EyeFovTangents.y, input.rawUv.x);
        float tanY   = lerp(EyeFovTangents.z, EyeFovTangents.w, input.rawUv.y);
        float tanR   = max(BorderControl.y, 0.05f);
        float dx     = tanX - ScopeTransform.x;
        float dy     = tanY - ScopeTransform.y;
        // Counter-rotate head roll so localY is 100% locked to real-world gravity Up (+Y) and localX is locked to the real horizon!
        float localX = dx * ScopeTransform.z - dy * ScopeTransform.w;
        float localY = dx * ScopeTransform.w + dy * ScopeTransform.z;
        float2 e     = float2(localX, localY) / tanR;

        float r        = 0.0f;
        float2 scopeUv = float2(0.5f, 0.5f);
        float rimMask  = 1.0f;
        float glassVig = 1.0f;

        if (BorderControl.z < 1.5f)
        {
            r = length(e);
            if (r > 1.0f)
            {
                return float4(0.0f, 0.0f, 0.0f, 1.0f);
            }
            scopeUv  = float2(0.5f + 0.5f * e.x, 0.5f - 0.5f * e.y);
            rimMask  = smoothstep(1.000f, 0.962f, r);
            glassVig = 0.88f + 0.12f * smoothstep(0.95f, 0.32f, r);
        }
        else
        {
            // Dual-Tube Binocular Figure-8 Aperture: overlapping left & right barrels at (-0.21, 0) and (+0.21, 0), radius 0.79
            // (0.21 + 0.79 == 1.00 so clear binocular field spans full e.x in [-1, +1] -> ~85-88% of HMD width
            //  with crisp black eyecup framing only at outer screen edges and zero saturate(scopeUv) edge smearing!)
            float rLeft  = length(e - float2(-0.21f, 0.0f)) / 0.79f;
            float rRight = length(e - float2( 0.21f, 0.0f)) / 0.79f;
            r = min(rLeft, rRight);
            if (r > 1.0f)
            {
                return float4(0.0f, 0.0f, 0.0f, 1.0f);
            }
            scopeUv  = float2(0.5f + 0.5f * e.x, 0.5f - 0.5f * e.y);
            rimMask  = smoothstep(1.000f, 0.960f, r);
            glassVig = 0.90f + 0.10f * smoothstep(0.95f, 0.30f, r);
        }

        float3 sceneCol = g_texture.Sample(g_sampler, saturate(scopeUv)).rgb;
        sceneCol *= (rimMask * glassVig);

        float ax = abs(e.x);
        float ay = abs(e.y);
        float coreMask = 0.0f;
        float haloMask = 0.0f;

        if (BorderControl.z < 1.5f)
        {
            // WWI German #4 + Mil-Dot Sniper Reticle (open upper hemisphere, bold outer 3-6-9 posts, fine center cross)
            float fineH = (1.0f - smoothstep(0.0014f, 0.0028f, ay)) * step(ax, 0.96f);
            float fineV = (1.0f - smoothstep(0.0014f, 0.0028f, ax)) * step(e.y, 0.42f) * step(-0.96f, e.y);
            float postH = (1.0f - smoothstep(0.0056f, 0.0076f, ay)) * smoothstep(0.33f, 0.35f, ax) * step(ax, 0.97f);
            float postV = (1.0f - smoothstep(0.0056f, 0.0076f, ax)) * smoothstep(0.33f, 0.35f, -e.y) * step(-0.97f, e.y);

            float ticks = 0.0f;
            [unroll]
            for (int k = 1; k <= 3; ++k)
            {
                float d = 0.085f * (float)k;
                float th = (1.0f - smoothstep(0.0015f, 0.0030f, abs(ax - d))) * (1.0f - smoothstep(0.013f, 0.016f, ay));
                float tv = (1.0f - smoothstep(0.0015f, 0.0030f, abs(e.y + d))) * (1.0f - smoothstep(0.013f, 0.016f, ax));
                ticks = max(ticks, max(th, tv));
            }

            coreMask = saturate(max(max(fineH, fineV), max(max(postH, postV), ticks)));
            float haloH = (1.0f - smoothstep(0.0028f, 0.0052f, ay)) * step(ax, 0.36f);
            float haloV = (1.0f - smoothstep(0.0028f, 0.0052f, ax)) * step(e.y, 0.42f) * step(-0.36f, e.y);
            haloMask = saturate(max(haloH, haloV)) * (1.0f - coreMask);
        }
        else
        {
            // WWI Trench Periscope / Artillery Binocular Stadia Graduation Reticle (ax <= 0.82f, e.y in [-0.26f, +0.48f])
            float fineH = (1.0f - smoothstep(0.0014f, 0.0028f, ay)) * step(ax, 0.82f);
            float fineV = (1.0f - smoothstep(0.0014f, 0.0028f, ax)) * step(e.y, 0.48f) * step(-0.26f, e.y);

            float stadia = 0.0f;
            [unroll]
            for (int k = 1; k <= 9; ++k)
            {
                float d = 0.085f * (float)k;
                float halfH = ((k & 1) == 0) ? 0.030f : 0.016f;
                float th = (1.0f - smoothstep(0.0014f, 0.0028f, abs(ax - d))) * (1.0f - smoothstep(halfH, halfH + 0.003f, ay));
                stadia = max(stadia, th);
            }
            [unroll]
            for (int m = 1; m <= 5; ++m)
            {
                float dv = 0.080f * (float)m;
                float tv = (1.0f - smoothstep(0.0014f, 0.0028f, abs(ay - dv))) *
                           step(-0.25f, e.y) *
                           step(e.y, 0.45f) *
                           (1.0f - smoothstep(0.016f, 0.019f, ax));
                stadia = max(stadia, tv);
            }

            coreMask = saturate(max(max(fineH, fineV), stadia));
            float haloH = (1.0f - smoothstep(0.0028f, 0.0052f, ay)) * step(ax, 0.82f);
            float haloV = (1.0f - smoothstep(0.0028f, 0.0052f, ax)) * step(e.y, 0.48f) * step(-0.26f, e.y);
            haloMask = saturate(max(haloH, haloV)) * (1.0f - coreMask);
        }

        sceneCol = lerp(sceneCol, float3(0.95f, 0.93f, 0.84f), haloMask * 0.28f * rimMask);
        sceneCol = lerp(sceneCol, float3(0.02f, 0.02f, 0.02f), coreMask * 0.94f * rimMask);
        return float4(sceneCol, 1.0f);
    }

    // Mode 2: Support Mortar 3D Spatial Circular Minimap Cutout
    float2 c = input.rawUv * 2.0f - 1.0f;
    float r  = length(c);
    clip(1.0f - r);
    if (r > 0.968f)
    {
        return float4(0.72f, 0.60f, 0.34f, 1.0f); // Thin circular WWI brass compass rim
    }
    if (r > 0.948f)
    {
        return float4(0.06f, 0.07f, 0.06f, 1.0f); // Dark slate inner ring
    }
    float3 mapCol = g_texture.Sample(g_sampler, saturate(input.uv)).rgb;
    return float4(mapCol, 1.0f);
}
)";

// Wave 6: Standard Win32 WM_GETMINMAXINFO subclass allowing BF1 windowed HWND to exceed desktop monitor
// dimensions (e.g. 4232x4232 on 3840x2160 or 1920x1080) without Win32 DefWindowProc SM_CXMAXTRACK clamping.
std::atomic<bool>    g_allowOversizedVrWindow{ false };
std::atomic<HWND>    g_subclassedHwnd{ nullptr };
std::atomic<WNDPROC> g_origVrWndProc{ nullptr };

LRESULT CALLBACK VrWindowSubclassProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WNDPROC origProc = g_origVrWndProc.load(std::memory_order_acquire);
    LRESULT res = origProc
        ? CallWindowProcW(origProc, hWnd, msg, wParam, lParam)
        : DefWindowProcW(hWnd, msg, wParam, lParam);

    if (msg == WM_GETMINMAXINFO && lParam != 0 &&
        g_allowOversizedVrWindow.load(std::memory_order_acquire))
    {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMaxSize.x      = (std::max)(mmi->ptMaxSize.x, 16384L);
        mmi->ptMaxSize.y      = (std::max)(mmi->ptMaxSize.y, 16384L);
        mmi->ptMaxTrackSize.x = (std::max)(mmi->ptMaxTrackSize.x, 16384L);
        mmi->ptMaxTrackSize.y = (std::max)(mmi->ptMaxTrackSize.y, 16384L);
        return 0;
    }
    return res;
}

const char* g_colorShaderHLSL = R"(
cbuffer ColorConstantBuffer : register(b0)
{
    row_major matrix ModelViewProjection;
};

struct VS_INPUT
{
    float3 pos : POSITION;
    float4 col : COLOR;
};

struct PS_INPUT
{
    float4 pos : SV_POSITION;
    float4 col : COLOR;
};

PS_INPUT VSMain(VS_INPUT input)
{
    PS_INPUT output;
    output.pos = mul(float4(input.pos, 1.0f), ModelViewProjection);
    output.col = input.col;
    return output;
}

float4 PSMain(PS_INPUT input) : SV_TARGET
{
    return input.col;
}
)";

void UpdateEdgeKey(bool currentDown, bool& prevState, BYTE vk) {
    if (currentDown != prevState) {
        uint16_t scan = 0;
        bool ext = false;
        if (ScanCodePulseQueue::ResolveScanCode(vk, scan, ext)) {
            ScanCodePulseQueue::EmitWin32ScanCode(scan, ext, !currentDown);
        }
    }
    prevState = currentDown;
}

uint32_t MapGameplayActionToNativeBit(input::GameplayAction action) noexcept {
    switch (action) {
    case input::GameplayAction::Reload:                  return bf1::kNativeActReload;
    case input::GameplayAction::ToggleFireMode:          return bf1::kNativeActToggleFireMode;
    case input::GameplayAction::SwitchPrimaryWeapon:     return bf1::kNativeActSwitchPrimary;
    case input::GameplayAction::SwitchSecondaryWeapon:   return bf1::kNativeActSwitchSecondary;
    case input::GameplayAction::EquipGadget1:            return bf1::kNativeActGadget1;
    case input::GameplayAction::EquipGadget2:            return bf1::kNativeActGadget2;
    case input::GameplayAction::EquipOrThrowGrenade:     return bf1::kNativeActGrenade;
    case input::GameplayAction::ToggleGasMask:           return bf1::kNativeActGasMask;
    case input::GameplayAction::InteractOrEnterVehicle:  return bf1::kNativeActInteract;
    case input::GameplayAction::ExitVehicle:             return bf1::kNativeActExitVehicle;
    case input::GameplayAction::MeleeAttack:             return bf1::kNativeActMelee;
    case input::GameplayAction::EquipMeleeWeapon:        return bf1::kNativeActEquipMelee;
    case input::GameplayAction::SpotTarget:              return bf1::kNativeActSpot;
    case input::GameplayAction::ToggleProne:             return bf1::kNativeActToggleProne;
    case input::GameplayAction::ToggleBigMap:            return bf1::kNativeActToggleBigMap;
    case input::GameplayAction::CycleVehicleSeat:        return bf1::kNativeActCycleVehicleSeat;
    default:                                             return bf1::kNativeActNone;
    }
}

const char* GameplayActionShortTag(input::GameplayAction action) noexcept {
    switch (action) {
    case input::GameplayAction::SwitchPrimaryWeapon:          return "PRI1";
    case input::GameplayAction::SwitchSecondaryWeapon:        return "SEC2";
    case input::GameplayAction::EquipGadget1:                 return "GDG1";
    case input::GameplayAction::EquipGadget2:                 return "GDG2";
    case input::GameplayAction::EquipOrThrowGrenade:          return "GREN";
    case input::GameplayAction::ToggleGasMask:                return "MASK";
    case input::GameplayAction::InteractOrEnterVehicle:       return "INT";
    case input::GameplayAction::ExitVehicle:                  return "EXIT";
    case input::GameplayAction::MeleeAttack:                  return "MELE";
    case input::GameplayAction::EquipMeleeWeapon:             return "KNIF";
    case input::GameplayAction::ToggleBigMap:                 return "MAP";
    case input::GameplayAction::PauseMenu:                    return "ESC";
    case input::GameplayAction::RecenterHmdAndStandingHeight: return "REC";
    case input::GameplayAction::JumpVault:                    return "JUMP";
    case input::GameplayAction::Reload:                       return "RLD";
    case input::GameplayAction::ToggleFireMode:               return "MODE";
    case input::GameplayAction::SpotTarget:                   return "SPOT";
    case input::GameplayAction::ToggleCrouch:                 return "CRCH";
    case input::GameplayAction::ToggleProne:                  return "PRN";
    case input::GameplayAction::ToggleDebugHud:               return "DBG";
    case input::GameplayAction::CycleVehicleSeat:             return "SEAT";
    case input::GameplayAction::SwitchVehicleFireType:        return "AMMO";
    default:                                                  return "---";
    }
}

const char* ShortProfileTag(const std::string& profilePath) noexcept {
    if (profilePath.find("pico4") != std::string::npos || profilePath.find("bytedance") != std::string::npos) {
        return "PICO4";
    }
    if (profilePath.find("touch") != std::string::npos || profilePath.find("oculus") != std::string::npos) {
        return "TOUCH";
    }
    if (profilePath.find("index") != std::string::npos || profilePath.find("knuckles") != std::string::npos) {
        return "INDEX";
    }
    if (profilePath.find("mixed_reality") != std::string::npos || profilePath.find("hp") != std::string::npos) {
        return "WMR";
    }
    if (profilePath.find("simple") != std::string::npos) {
        return "SIMPL";
    }
    return "XR";
}

uint32_t ComputeLiveButtonBits(
    const xr::ControllerInputState& leftIn,
    const xr::ControllerInputState& rightIn) noexcept
{
    uint32_t bits = 0;
    if (rightIn.primaryButton)    bits |= kHudBtnA;
    if (rightIn.secondaryButton)  bits |= kHudBtnB;
    if (leftIn.primaryButton)     bits |= kHudBtnX;
    if (leftIn.secondaryButton)   bits |= kHudBtnY;
    if (leftIn.thumbstickClick)   bits |= kHudBtnL3;
    if (rightIn.thumbstickClick)  bits |= kHudBtnR3;
    if (leftIn.trigger  > 0.45f)  bits |= kHudBtnLT;
    if (rightIn.trigger > 0.45f)  bits |= kHudBtnRT;
    if (leftIn.grip     > 0.55f)  bits |= kHudBtnLG;
    if (rightIn.grip    > 0.55f)  bits |= kHudBtnRG;
    return bits;
}

struct D3D11StateScope {
    ID3D11DeviceContext* ctx;
    UINT numViewports = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = { nullptr };
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11InputLayout* layout = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11Buffer* vb = nullptr;
    UINT stride = 0;
    UINT offset = 0;
    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
    UINT ibOffset = 0;
    ID3D11Buffer* vsCb = nullptr;
    ID3D11Buffer* psCb = nullptr;
    ID3D11ShaderResourceView* psSrv = nullptr;
    ID3D11SamplerState* psSampler = nullptr;
    ID3D11RasterizerState* rs = nullptr;
    ID3D11DepthStencilState* dss = nullptr;
    UINT stencilRef = 0;
    ID3D11BlendState* blendState = nullptr;
    FLOAT blendFactor[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
    UINT sampleMask = 0xFFFFFFFFu;

    explicit D3D11StateScope(ID3D11DeviceContext* context) : ctx(context) {
        ctx->RSGetViewports(&numViewports, viewports);
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->IAGetInputLayout(&layout);
        ctx->IAGetPrimitiveTopology(&topology);
        ctx->IAGetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx->IAGetIndexBuffer(&ib, &ibFormat, &ibOffset);
        ctx->VSGetConstantBuffers(0, 1, &vsCb);
        ctx->PSGetConstantBuffers(0, 1, &psCb);
        ctx->PSGetShaderResources(0, 1, &psSrv);
        ctx->PSGetSamplers(0, 1, &psSampler);
        ctx->RSGetState(&rs);
        ctx->OMGetDepthStencilState(&dss, &stencilRef);
        ctx->OMGetBlendState(&blendState, blendFactor, &sampleMask);
    }

    ~D3D11StateScope() {
        ctx->RSSetViewports(numViewports, viewports);
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        for (int i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
            if (rtvs[i]) rtvs[i]->Release();
        }
        if (dsv) dsv->Release();

        ctx->VSSetShader(vs, nullptr, 0);
        if (vs) vs->Release();

        ctx->PSSetShader(ps, nullptr, 0);
        if (ps) ps->Release();

        ctx->IASetInputLayout(layout);
        if (layout) layout->Release();

        ctx->IASetPrimitiveTopology(topology);

        ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        if (vb) vb->Release();

        ctx->IASetIndexBuffer(ib, ibFormat, ibOffset);
        if (ib) ib->Release();

        ctx->VSSetConstantBuffers(0, 1, &vsCb);
        if (vsCb) vsCb->Release();

        ctx->PSSetConstantBuffers(0, 1, &psCb);
        if (psCb) psCb->Release();

        ctx->PSSetShaderResources(0, 1, &psSrv);
        if (psSrv) psSrv->Release();

        ctx->PSSetSamplers(0, 1, &psSampler);
        if (psSampler) psSampler->Release();

        ctx->RSSetState(rs);
        if (rs) rs->Release();

        ctx->OMSetDepthStencilState(dss, stencilRef);
        if (dss) dss->Release();

        ctx->OMSetBlendState(blendState, blendFactor, sampleMask);
        if (blendState) blendState->Release();
    }
};

void AddWireframeBox(std::vector<ColorVertex>& verts, const XMMATRIX& transform, const XMFLOAT3& size, const XMFLOAT4& col) {
    float hx = size.x * 0.5f;
    float hy = size.y * 0.5f;
    float hz = size.z * 0.5f;

    XMFLOAT3 localPts[8] = {
        { -hx, -hy, -hz }, {  hx, -hy, -hz }, {  hx,  hy, -hz }, { -hx,  hy, -hz },
        { -hx, -hy,  hz }, {  hx, -hy,  hz }, {  hx,  hy,  hz }, { -hx,  hy,  hz }
    };

    XMFLOAT3 worldPts[8]{};
    for (int i = 0; i < 8; ++i) {
        XMVECTOR v = XMVector4Transform(XMVectorSet(localPts[i].x, localPts[i].y, localPts[i].z, 1.0f), transform);
        XMStoreFloat3(&worldPts[i], v);
    }

    const int edges[12][2] = {
        {0,1}, {1,2}, {2,3}, {3,0},
        {4,5}, {5,6}, {6,7}, {7,4},
        {0,4}, {1,5}, {2,6}, {3,7}
    };

    for (const auto& e : edges) {
        verts.push_back({ worldPts[e[0]], col });
        verts.push_back({ worldPts[e[1]], col });
    }
}

const char* StereoModeToString(bf1::VRStereoMode mode) {
    switch (mode) {
    case bf1::VRStereoMode::StereoDualPass: return "StereoDualPass (Same-Tick True Binocular 3D + 6DoF)";
    case bf1::VRStereoMode::Mono6DoF:       return "Mono6DoF (Single-Pass 6DoF Fallback)";
    case bf1::VRStereoMode::CinemaFlat:     return "CinemaFlat (Floating Screen + 3D Laser)";
    default:                                return "Unknown";
    }
}

xr::WeaponHapticKind MapWeaponClassToHapticKind(bf1::WeaponHapticClass cls) noexcept {
    switch (cls) {
    case bf1::WeaponHapticClass::Pistol:    return xr::WeaponHapticKind::Pistol;
    case bf1::WeaponHapticClass::BoltRifle: return xr::WeaponHapticKind::BoltRifle;
    case bf1::WeaponHapticClass::SMG:       return xr::WeaponHapticKind::SMG;
    case bf1::WeaponHapticClass::LMG:       return xr::WeaponHapticKind::LMG;
    case bf1::WeaponHapticClass::Shotgun:   return xr::WeaponHapticKind::Shotgun;
    default:                                return xr::WeaponHapticKind::BoltRifle;
    }
}

XrPosef ComputeCenterHmdPose(const std::vector<XrView>& views) noexcept {
    XrPosef center{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
    if (views.empty()) return center;
    center = views[0].pose;
    if (views.size() >= 2) {
        center.position.x = 0.5f * (views[0].pose.position.x + views[1].pose.position.x);
        center.position.y = 0.5f * (views[0].pose.position.y + views[1].pose.position.y);
        center.position.z = 0.5f * (views[0].pose.position.z + views[1].pose.position.z);
    }
    return center;
}

float WrapSignedPi(float angleRad) noexcept {
    while (angleRad > DirectX::XM_PI)  angleRad -= DirectX::XM_2PI;
    while (angleRad < -DirectX::XM_PI) angleRad += DirectX::XM_2PI;
    return angleRad;
}

} // namespace

VRGamePresenter::VRGamePresenter() {
    QueryPerformanceFrequency(&m_qpcFreq);
    m_configStore.Initialize();
    m_activeConfig = m_configStore.GetSnapshot();
    bf1::FrostbiteWeaponBridge::Instance().Initialize();
    m_telemetryServer.Start(&m_configStore);
}

VRGamePresenter::~VRGamePresenter() {
    Shutdown();
}

bool VRGamePresenter::IsOpenXRRunning() const {
    if (m_asyncXrPipelineActive) {
        return m_xrActive && m_xrSessionRunningAtomic.load(std::memory_order_acquire);
    }
    return m_xrActive && m_xrContext && m_xrContext->IsSessionRunning();
}

void VRGamePresenter::EnsureVrWindowSubclassInstalled() {
    if (!m_hWnd || !IsWindow(m_hWnd)) return;
    if (g_subclassedHwnd.load(std::memory_order_acquire) == m_hWnd) return;

    SetLastError(0);
    const LONG_PTR prev = SetWindowLongPtrW(
        m_hWnd,
        GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(&VrWindowSubclassProc));
    if (prev != 0 && prev != reinterpret_cast<LONG_PTR>(&VrWindowSubclassProc)) {
        g_origVrWndProc.store(reinterpret_cast<WNDPROC>(prev), std::memory_order_release);
        g_subclassedHwnd.store(m_hWnd, std::memory_order_release);
        bf1vr::Log("[VR Resolution] Installed WM_GETMINMAXINFO Win32 subclass on BF1 HWND (supports SteamVR native WxH beyond desktop monitor size).");
    }
}

void VRGamePresenter::UninstallVrWindowSubclass() {
    g_allowOversizedVrWindow.store(false, std::memory_order_release);
    HWND h = g_subclassedHwnd.load(std::memory_order_acquire);
    WNDPROC orig = g_origVrWndProc.load(std::memory_order_acquire);
    if (h && orig && IsWindow(h)) {
        if (GetWindowLongPtrW(h, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&VrWindowSubclassProc)) {
            SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
            bf1vr::Log("[VR Resolution] Restored original BF1 WndProc cleanly.");
        }
    }
    g_subclassedHwnd.store(nullptr, std::memory_order_release);
    g_origVrWndProc.store(nullptr, std::memory_order_release);
}

void VRGamePresenter::UpdateDesiredVrResolutionFromOpenXR() {
    if (!m_xrActive) {
        return;
    }
    uint32_t recW = m_xrEyeRecommendedW.load(std::memory_order_acquire);
    uint32_t recH = m_xrEyeRecommendedH.load(std::memory_order_acquire);
    if ((recW == 0 || recH == 0) && m_xrContext && m_xrContext->GetEyeCount() > 0) {
        const auto& eye0 = m_xrContext->GetEyeResources(0);
        recW = eye0.width;
        recH = eye0.height;
    }
    if (recW == 0 || recH == 0) return;

    // Wave 6: Strict 1:1 SteamVR authority — recommendedImageRectWidth x Height IS the exact render target,
    // and Frostbite GameRenderSettings::ResolutionScale (+0x14) is locked to 1.000f (zero double-scaling!).
    const UINT targetW = ComputeTargetEyeDimension(recW, 1.0f);
    const UINT targetH = ComputeTargetEyeDimension(recH, 1.0f);

    if (m_desiredVrWidth != targetW || m_desiredVrHeight != targetH) {
        m_desiredVrWidth = targetW;
        m_desiredVrHeight = targetH;
        m_resizeTriggerAttempts = 0;
        bf1vr::Log("[VR Resolution] Target SteamVR 1:1 per-eye resolution updated: " +
                   std::to_string(targetW) + "x" + std::to_string(targetH) +
                   " (OpenXR recommended=" + std::to_string(recW) + "x" + std::to_string(recH) +
                   ", engineResolutionScale=1.000)");
    }

    m_computedEngineResScale = 1.0f;
}

void VRGamePresenter::SyncWindowToSteamVrResolution(IDXGISwapChain* swapChain) {
    if (!swapChain || !m_hWnd || !IsOpenXRRunning()) return;
    if (IsIconic(m_hWnd)) return;

    m_lastTriggeredCinemaWidth = 0;
    m_lastTriggeredCinemaHeight = 0;
    m_cinemaResizeTriggerAttempts = 0;

    UpdateDesiredVrResolutionFromOpenXR();
    const UINT targetW = m_desiredVrWidth;
    const UINT targetH = m_desiredVrHeight;
    if (targetW < 512u || targetH < 512u) return;

    // Wave 6: Auto-exit Exclusive Fullscreen so BF1's windowed HWND can resize 1:1 to SteamVR native WxH
    BOOL isFullscreen = FALSE;
    if (SUCCEEDED(swapChain->GetFullscreenState(&isFullscreen, nullptr)) && isFullscreen) {
        if (!m_loggedFullscreenAutoExit) {
            m_loggedFullscreenAutoExit = true;
            bf1vr::Log("[VR Resolution] Exclusive fullscreen detected in DirectHMD -> calling SetFullscreenState(FALSE) to enable 1:1 SteamVR native window sizing.");
        }
        swapChain->SetFullscreenState(FALSE, nullptr);
        return;
    }
    m_loggedFullscreenAutoExit = false;

    EnsureVrWindowSubclassInstalled();
    g_allowOversizedVrWindow.store(true, std::memory_order_release);

    HMONITOR hMon = MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!hMon || !GetMonitorInfoW(hMon, &mi)) {
        return;
    }

    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;
    if (workW < 320 || workH < 240) return;

    // Already 1:1 SteamVR lockstep within 4px tolerance
    if (std::abs(static_cast<int>(m_screenWidth)  - static_cast<int>(targetW)) <= 4 &&
        std::abs(static_cast<int>(m_screenHeight) - static_cast<int>(targetH)) <= 4)
    {
        m_resizeTriggerAttempts = 0;
        return;
    }

    constexpr uint64_t kResizeRetryIntervalFrames = 120;
    constexpr uint32_t kMaxResizeTriggerAttempts = 3;

    if (m_lastTriggeredVrWidth != targetW || m_lastTriggeredVrHeight != targetH) {
        m_lastTriggeredVrWidth = targetW;
        m_lastTriggeredVrHeight = targetH;
        m_resizeTriggerAttempts = 0;
        m_lastResizeTriggerFrame = 0;
    }

    if (m_resizeTriggerAttempts < kMaxResizeTriggerAttempts &&
        (m_lastResizeTriggerFrame == 0 || (m_presentCount - m_lastResizeTriggerFrame) >= kResizeRetryIntervalFrames))
    {
        if (!m_hasSavedDesktopWindowRect) {
            if (GetWindowRect(m_hWnd, &m_savedDesktopWindowRect)) {
                m_hasSavedDesktopWindowRect = true;
            }
        }

        const DWORD style   = static_cast<DWORD>(GetWindowLongPtrW(m_hWnd, GWL_STYLE));
        const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(m_hWnd, GWL_EXSTYLE));
        RECT targetRc{ 0, 0, static_cast<LONG>(targetW), static_cast<LONG>(targetH) };
        AdjustWindowRectEx(&targetRc, style, FALSE, exStyle);
        const int outerW = targetRc.right - targetRc.left;
        const int outerH = targetRc.bottom - targetRc.top;

        // Anchor top-left cleanly at monitor work area origin when SteamVR target exceeds desktop dimensions;
        // otherwise center neatly inside the monitor work area.
        const bool exceedsDesktop = (outerW > workW) || (outerH > workH);
        const int posX = exceedsDesktop ? mi.rcWork.left : (mi.rcWork.left + (workW - outerW) / 2);
        const int posY = exceedsDesktop ? mi.rcWork.top  : (mi.rcWork.top  + (workH - outerH) / 2);

        ++m_resizeTriggerAttempts;
        m_lastResizeTriggerFrame = m_presentCount;

        // Asynchronous non-blocking SetWindowPos lets Frostbite's WindowWin32 WM_SIZE handler resize
        // SwapChain + G-Buffers + DSV + VP[0] together in 100% lockstep without cross-thread deadlock.
        SetWindowPos(
            m_hWnd, nullptr, posX, posY, outerW, outerH,
            SWP_ASYNCWINDOWPOS | SWP_NOZORDER);

        bf1vr::Log("[VR Resolution] Resizing windowed HWND to exact 1:1 SteamVR client " +
                   std::to_string(targetW) + "x" + std::to_string(targetH) +
                   " (outer=" + std::to_string(outerW) + "x" + std::to_string(outerH) +
                   ", desktopWork=" + std::to_string(workW) + "x" + std::to_string(workH) +
                   ", attempt " + std::to_string(m_resizeTriggerAttempts) + "/" +
                   std::to_string(kMaxResizeTriggerAttempts) + ").");
    }
}

void VRGamePresenter::SyncWindowToCinemaDesktopWorkArea(IDXGISwapChain* swapChain) {
    if (!swapChain || !m_hWnd || !IsWindow(m_hWnd) || !IsOpenXRRunning()) return;
    if (IsIconic(m_hWnd)) return;

    ReleaseVrCursorClip();
    m_lastTriggeredVrWidth = 0;
    m_lastTriggeredVrHeight = 0;
    m_resizeTriggerAttempts = 0;

    BOOL isFullscreen = FALSE;
    if (SUCCEEDED(swapChain->GetFullscreenState(&isFullscreen, nullptr)) && isFullscreen) {
        if (!m_loggedFullscreenAutoExit) {
            m_loggedFullscreenAutoExit = true;
            bf1vr::Log("[VR Resolution] Exclusive fullscreen detected in CinemaFlat -> calling SetFullscreenState(FALSE) for 1:1 DPI-safe laser cursor framing.");
        }
        swapChain->SetFullscreenState(FALSE, nullptr);
        return;
    }
    m_loggedFullscreenAutoExit = false;

    HMONITOR hMon = MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!hMon || !GetMonitorInfoW(hMon, &mi)) {
        return;
    }

    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;
    if (workW < 320 || workH < 240) return;

    if (!m_hasSavedDesktopWindowRect) {
        if (GetWindowRect(m_hWnd, &m_savedDesktopWindowRect)) {
            m_hasSavedDesktopWindowRect = true;
        }
    }

    const DWORD style   = static_cast<DWORD>(GetWindowLongPtrW(m_hWnd, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(m_hWnd, GWL_EXSTYLE));
    RECT zeroClientRc{ 0, 0, 0, 0 };
    AdjustWindowRectEx(&zeroClientRc, style, FALSE, exStyle);
    const int borderW = zeroClientRc.right - zeroClientRc.left;
    const int borderH = zeroClientRc.bottom - zeroClientRc.top;

    const int maxAvailClientW = (std::max)(320, workW - borderW - 4);
    const int maxAvailClientH = (std::max)(240, workH - borderH - 4);

    int prefClientW = 1920;
    int prefClientH = 1080;
    if (m_hasSavedDesktopWindowRect) {
        const int savedOuterW = m_savedDesktopWindowRect.right - m_savedDesktopWindowRect.left;
        const int savedOuterH = m_savedDesktopWindowRect.bottom - m_savedDesktopWindowRect.top;
        if (savedOuterW - borderW >= 320 && savedOuterH - borderH >= 240) {
            prefClientW = savedOuterW - borderW;
            prefClientH = savedOuterH - borderH;
        }
    }

    const input::FittedClientSize fit = input::ComputeFittedCinemaClientSize(
        maxAvailClientW, maxAvailClientH, prefClientW, prefClientH);
    const UINT targetW = static_cast<UINT>(fit.width);
    const UINT targetH = static_cast<UINT>(fit.height);

    RECT curClientRc{};
    POINT tl{ 0, 0 }, br{ 0, 0 };
    bool insideWorkArea = false;
    if (GetClientRect(m_hWnd, &curClientRc)) {
        tl = POINT{ curClientRc.left, curClientRc.top };
        br = POINT{ curClientRc.right, curClientRc.bottom };
        if (ClientToScreen(m_hWnd, &tl) && ClientToScreen(m_hWnd, &br)) {
            insideWorkArea =
                (tl.x >= mi.rcWork.left - 2) &&
                (tl.y >= mi.rcWork.top  - 2) &&
                (br.x <= mi.rcWork.right  + 2) &&
                (br.y <= mi.rcWork.bottom + 2);
        }
    }

    const int curW = curClientRc.right - curClientRc.left;
    const int curH = curClientRc.bottom - curClientRc.top;
    if (insideWorkArea &&
        std::abs(curW - static_cast<int>(targetW)) <= 8 &&
        std::abs(curH - static_cast<int>(targetH)) <= 8 &&
        std::abs(static_cast<int>(m_screenWidth)  - static_cast<int>(targetW)) <= 8 &&
        std::abs(static_cast<int>(m_screenHeight) - static_cast<int>(targetH)) <= 8)
    {
        m_cinemaResizeTriggerAttempts = 0;
        return;
    }

    constexpr uint64_t kCinemaResizeRetryIntervalFrames = 60;
    constexpr uint32_t kMaxCinemaResizeAttempts = 3;

    if (m_lastTriggeredCinemaWidth != targetW || m_lastTriggeredCinemaHeight != targetH) {
        m_lastTriggeredCinemaWidth = targetW;
        m_lastTriggeredCinemaHeight = targetH;
        m_cinemaResizeTriggerAttempts = 0;
        m_lastCinemaResizeTriggerFrame = 0;
    }

    if (m_cinemaResizeTriggerAttempts < kMaxCinemaResizeAttempts &&
        (m_lastCinemaResizeTriggerFrame == 0 ||
         (m_presentCount - m_lastCinemaResizeTriggerFrame) >= kCinemaResizeRetryIntervalFrames))
    {
        g_allowOversizedVrWindow.store(false, std::memory_order_release);

        RECT targetRc{ 0, 0, static_cast<LONG>(targetW), static_cast<LONG>(targetH) };
        AdjustWindowRectEx(&targetRc, style, FALSE, exStyle);
        const int outerW = targetRc.right - targetRc.left;
        const int outerH = targetRc.bottom - targetRc.top;
        const int posX = mi.rcWork.left + (std::max)(0, (workW - outerW) / 2);
        const int posY = mi.rcWork.top  + (std::max)(0, (workH - outerH) / 2);

        ++m_cinemaResizeTriggerAttempts;
        m_lastCinemaResizeTriggerFrame = m_presentCount;

        SetWindowPos(
            m_hWnd, nullptr, posX, posY, outerW, outerH,
            SWP_ASYNCWINDOWPOS | SWP_NOZORDER | SWP_NOACTIVATE);

        bf1vr::Log("[VR Resolution] Fitting CinemaFlat HWND strictly inside desktop work area: client " +
                   std::to_string(targetW) + "x" + std::to_string(targetH) +
                   " (work=" + std::to_string(workW) + "x" + std::to_string(workH) +
                   ", attempt " + std::to_string(m_cinemaResizeTriggerAttempts) + "/" +
                   std::to_string(kMaxCinemaResizeAttempts) + ").");
    }
}

void VRGamePresenter::RestoreDesktopWindowRect(const char* reason) {
    ReleaseVrCursorClip();
    g_allowOversizedVrWindow.store(false, std::memory_order_release);
    if (!m_hasSavedDesktopWindowRect || !m_hWnd || !IsWindow(m_hWnd)) {
        m_hasSavedDesktopWindowRect = false;
        return;
    }
    const RECT r = m_savedDesktopWindowRect;
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    m_hasSavedDesktopWindowRect = false;
    m_lastTriggeredVrWidth = 0;
    m_lastTriggeredVrHeight = 0;
    m_resizeTriggerAttempts = 0;
    m_lastTriggeredCinemaWidth = 0;
    m_lastTriggeredCinemaHeight = 0;
    m_cinemaResizeTriggerAttempts = 0;

    if (w >= 320 && h >= 240) {
        SetWindowPos(
            m_hWnd, nullptr, r.left, r.top, w, h,
            SWP_ASYNCWINDOWPOS | SWP_NOZORDER | SWP_NOACTIVATE);
        bf1vr::Log("[VR Resolution] Restored original desktop window rect " +
                   std::to_string(w) + "x" + std::to_string(h) +
                   " (" + (reason ? reason : "exit") + ").");
    }
}

bool VRGamePresenter::GetRawAndVisibleClientScreenRect(
    RECT& outRawRc,
    RECT& outVisibleRc,
    POINT& outCenter) const
{
    if (!m_hWnd || !IsWindow(m_hWnd) || IsIconic(m_hWnd)) {
        return false;
    }
    RECT clientRc{};
    if (!GetClientRect(m_hWnd, &clientRc)) {
        return false;
    }
    if ((clientRc.right - clientRc.left) < 32 || (clientRc.bottom - clientRc.top) < 32) {
        return false;
    }
    POINT tl{ clientRc.left, clientRc.top };
    POINT br{ clientRc.right, clientRc.bottom };
    if (!ClientToScreen(m_hWnd, &tl) || !ClientToScreen(m_hWnd, &br)) {
        return false;
    }
    const RECT rawScreenRc{ tl.x, tl.y, br.x, br.y };
    outRawRc = rawScreenRc;
    HMONITOR hMon = MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        return ComputeVisibleClipRectAndCenter(rawScreenRc, mi.rcWork, outVisibleRc, outCenter);
    }
    if ((br.x - tl.x) < 32 || (br.y - tl.y) < 32) {
        return false;
    }
    outVisibleRc = rawScreenRc;
    outCenter = POINT{ (tl.x + br.x) / 2, (tl.y + br.y) / 2 };
    return true;
}

bool VRGamePresenter::GetClientScreenRectAndCenter(RECT& outScreenRect, POINT& outCenter) const {
    RECT rawRc{};
    return GetRawAndVisibleClientScreenRect(rawRc, outScreenRect, outCenter);
}

void VRGamePresenter::ResetCinemaInteractionState(bool releaseMouseLeftUp) {
    if (releaseMouseLeftUp && m_prevTriggerDown) {
        INPUT upIn{};
        upIn.type = INPUT_MOUSE;
        upIn.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &upIn, sizeof(INPUT));
    }
    m_prevTriggerDown = false;
    m_laserHit = false;
    m_wasInCinemaMode = false;
    m_cinemaTriggerWaitRelease = false;
    m_hasCinemaAnchoredLaserUv = false;
    m_cinemaAnchoredLaserUv = { 0.5f, 0.5f };
    m_cinemaMinClickHoldFrames = 0;
    m_cinemaStickDir = 0;
    m_cinemaStickRepeatTimerSec = 0.0f;
    m_cinemaTabStickDir = 0;
    m_cinemaWheelAccum = 0.0f;
    m_prevCinemaWheelActive = false;
    m_prevCinemaLeftGrip = false;
    m_prevCinemaRightGrip = false;
    m_prevCinemaLeftX = false;
    m_cinemaLeftXHoldSec = 0.0f;
    m_cinemaLeftXSuppressed = false;
    m_prevAButton = false;
    m_prevBButton = false;
    m_prevStickUp = false;
    m_prevStickDown = false;
    m_prevStickLeft = false;
    m_prevStickRight = false;
}

void VRGamePresenter::ReleaseVrCursorClip() {
    if (m_cursorClippedByVr) {
        ClipCursor(nullptr);
        m_cursorClippedByVr = false;
    }
}

void VRGamePresenter::DisableWin32ImeOnGameWindow() {
    if (m_immDisabledByVr || !m_hWnd || !IsWindow(m_hWnd)) {
        return;
    }
    m_savedImmContext = ImmAssociateContext(m_hWnd, nullptr);
    m_immDisabledByVr = true;
    std::ostringstream oss;
    oss << "[VRGamePresenter] Disabled Win32 IME on BF1 HWND=0x"
        << std::hex << reinterpret_cast<uintptr_t>(m_hWnd)
        << " (prevHIMC=0x" << reinterpret_cast<uintptr_t>(m_savedImmContext) << ")";
    bf1vr::Log(oss.str());
}

void VRGamePresenter::ReclaimGameWindowForeground(bool forceImmediate) {
    if (!m_hWnd || !IsWindow(m_hWnd) || IsIconic(m_hWnd)) {
        return;
    }
    if (GetForegroundWindow() == m_hWnd) {
        return;
    }

    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);
    if (!forceImmediate && m_lastFocusReclaimQpc.QuadPart != 0 && m_qpcFreq.QuadPart != 0) {
        const double elapsedSec =
            static_cast<double>(nowQpc.QuadPart - m_lastFocusReclaimQpc.QuadPart) /
            static_cast<double>(m_qpcFreq.QuadPart);
        if (elapsedSec < 0.50) {
            return;
        }
    }
    m_lastFocusReclaimQpc = nowQpc;

    const HWND fgWnd = GetForegroundWindow();
    const DWORD fgTid = fgWnd ? GetWindowThreadProcessId(fgWnd, nullptr) : 0;
    const DWORD curTid = GetCurrentThreadId();
    const bool attached = (fgTid != 0 && fgTid != curTid) && (AttachThreadInput(curTid, fgTid, TRUE) != FALSE);

    BringWindowToTop(m_hWnd);
    SetForegroundWindow(m_hWnd);

    if (attached) {
        AttachThreadInput(curTid, fgTid, FALSE);
    }

    if (GetForegroundWindow() == m_hWnd) {
        bf1vr::Log("[VR Focus] Reclaimed foreground focus for BF1 window.");
    }
}

void VRGamePresenter::EnsureGameWindowFocusedAndCursorLocked() {
    if (!m_immDisabledByVr && m_hWnd && IsWindow(m_hWnd)) {
        DisableWin32ImeOnGameWindow();
    }

    const bool xrFocused = m_asyncXrPipelineActive
        ? m_xrSessionFocusedAtomic.load(std::memory_order_acquire)
        : (m_xrContext && m_xrContext->IsSessionFocused());
    if (m_viewMode != VRViewMode::DirectHMD || !xrFocused || !m_hWnd || !IsWindow(m_hWnd) || IsIconic(m_hWnd)) {
        ReleaseVrCursorClip();
        return;
    }

    ReclaimGameWindowForeground(false);

    if (GetForegroundWindow() != m_hWnd) {
        ReleaseVrCursorClip();
        return;
    }

    RECT screenRc{};
    POINT center{};
    if (!GetClientScreenRectAndCenter(screenRc, center)) {
        ReleaseVrCursorClip();
        return;
    }

    RECT insetRc{
        screenRc.left + 8,
        screenRc.top + 8,
        screenRc.right - 8,
        screenRc.bottom - 8
    };
    if (ClipCursor(&insetRc)) {
        m_cursorClippedByVr = true;
    }

    // Center the cursor only while hidden (active 3D gameplay, not ESC pause menu)
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) == 0) {
        SetCursorPos(center.x, center.y);
    }
}

void VRGamePresenter::UpdateCinemaQuadAspect() {
    ID3D11Device* vrDev = GetVrDevice();
    ID3D11DeviceContext* vrCtx = GetVrContext();
    if (!vrDev || !m_screenVB || m_screenWidth == 0 || m_screenHeight == 0) return;

    const float aspect = std::clamp(
        static_cast<float>(m_screenWidth) / static_cast<float>(m_screenHeight),
        0.90f, 2.20f);
    m_cinemaHalfH = 0.90f;
    m_cinemaHalfW = m_cinemaHalfH * aspect;
    // Wave 5.1: Local eye-centered screen space (centerY = 0.0f, distZ = -2.5f), positioned in Stage space via GetCinemaScreenToStageMatrix()
    const float centerY = 0.0f;
    const float distZ = -2.50f;

    ScreenVertex vertices[4] = {
        { XMFLOAT3(-m_cinemaHalfW, centerY + m_cinemaHalfH, distZ), XMFLOAT2(0.0f, 0.0f) },
        { XMFLOAT3( m_cinemaHalfW, centerY + m_cinemaHalfH, distZ), XMFLOAT2(1.0f, 0.0f) },
        { XMFLOAT3( m_cinemaHalfW, centerY - m_cinemaHalfH, distZ), XMFLOAT2(1.0f, 1.0f) },
        { XMFLOAT3(-m_cinemaHalfW, centerY - m_cinemaHalfH, distZ), XMFLOAT2(0.0f, 1.0f) }
    };

    if (vrCtx) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(vrCtx->Map(m_screenVB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, vertices, sizeof(vertices));
            vrCtx->Unmap(m_screenVB.Get(), 0);
        }
    }
}

XMMATRIX VRGamePresenter::GetCinemaScreenToStageMatrix() const noexcept {
    // Row-vector DirectXMath: RotX(pitch) * RotY(yaw) keeps screen horizontal right-axis strictly Y=0 (zero roll!),
    // with +yaw = CCW left and +pitch = upward tilt around local +X.
    return XMMatrixRotationX(m_cinemaPitchRad) *
           XMMatrixRotationY(m_cinemaYawRad) *
           XMMatrixTranslation(
               m_cinemaAnchorEyeStagePos.x,
               m_cinemaAnchorEyeStagePos.y,
               m_cinemaAnchorEyeStagePos.z);
}

void VRGamePresenter::UpdateCinemaLazyFollowPose(const std::vector<XrView>& views, float dtSeconds, const VRConfig& cfg) {
    if (views.empty()) return;

    const float dt = std::clamp(dtSeconds, 0.001f, 0.1f);
    const XrPosef centerHmd = ComputeCenterHmdPose(views);
    const XMMATRIX hmdRot = XMMatrixRotationQuaternion(math::XrQuaternionToXM(centerHmd.orientation));
    XMFLOAT3 fwd{};
    XMStoreFloat3(&fwd, XMVector3Normalize(XMVector4Transform(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), hmdRot)));

    const float targetYawRad   = std::atan2(-fwd.x, -fwd.z);
    const float targetPitchRad = std::clamp(std::asin(std::clamp(fwd.y, -0.95f, 0.95f)), -0.85f, 0.85f);

    const float dx = centerHmd.position.x - m_cinemaAnchorEyeStagePos.x;
    const float dy = centerHmd.position.y - m_cinemaAnchorEyeStagePos.y;
    const float dz = centerHmd.position.z - m_cinemaAnchorEyeStagePos.z;
    const float eyeDist = std::sqrt(dx * dx + dy * dy + dz * dz);

    if (!m_cinemaPoseInitialized || eyeDist > 1.8f) {
        m_cinemaAnchorEyeStagePos = centerHmd.position;
        m_cinemaYawRad = targetYawRad;
        m_cinemaPitchRad = targetPitchRad;
        m_cinemaPoseInitialized = true;
        m_cinemaFollowLatched = false;
        return;
    }

    // Smoothly track sit/stand/walk eye height & position
    const float alphaPos = 1.0f - std::exp(-6.0f * dt);
    m_cinemaAnchorEyeStagePos.x += dx * alphaPos;
    m_cinemaAnchorEyeStagePos.y += dy * alphaPos;
    m_cinemaAnchorEyeStagePos.z += dz * alphaPos;

    const float yawErr   = WrapSignedPi(targetYawRad - m_cinemaYawRad);
    const float pitchErr = targetPitchRad - m_cinemaPitchRad;
    const float yawThreshRad   = XMConvertToRadians(cfg.cinemaFollowYawThresholdDeg);
    const float pitchThreshRad = XMConvertToRadians(cfg.cinemaFollowPitchThresholdDeg);

    if (std::fabs(yawErr) > yawThreshRad || std::fabs(pitchErr) > pitchThreshRad) {
        m_cinemaFollowLatched = true;
    }

    if (m_cinemaFollowLatched) {
        const float alphaRot = 1.0f - std::exp(-5.5f * dt);
        m_cinemaYawRad = WrapSignedPi(m_cinemaYawRad + yawErr * alphaRot);
        m_cinemaPitchRad = std::clamp(m_cinemaPitchRad + pitchErr * alphaRot, -0.85f, 0.85f);

        const float stopThreshRad = XMConvertToRadians(1.2f);
        if (std::fabs(yawErr) < stopThreshRad && std::fabs(pitchErr) < stopThreshRad) {
            m_cinemaFollowLatched = false;
        }
    }
}

bool VRGamePresenter::InitializeSecondaryXrDevice() {
    ShutdownSecondaryXrDevice();
    if (!m_device || !m_context) return false;

    if (FAILED(m_device.As(&m_gameDevice5)) || !m_gameDevice5 ||
        FAILED(m_context.As(&m_gameContext4)) || !m_gameContext4)
    {
        bf1vr::Log("[VR AsyncXR] ID3D11Device5 / ID3D11DeviceContext4 unavailable on Frostbite device -> using synchronous fallback.");
        ShutdownSecondaryXrDevice();
        return false;
    }

    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(m_device.As(&dxgiDev)) || !dxgiDev ||
        FAILED(dxgiDev->GetAdapter(&adapter)) || !adapter)
    {
        bf1vr::Log("[VR AsyncXR] Failed to query IDXGIAdapter from Frostbite D3D11 device -> using synchronous fallback.");
        ShutdownSecondaryXrDevice();
        return false;
    }

    D3D_FEATURE_LEVEL reqFl = m_device->GetFeatureLevel();
    D3D_FEATURE_LEVEL createdFl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(
        adapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        &reqFl,
        1,
        D3D11_SDK_VERSION,
        &m_xrDevice,
        &createdFl,
        &m_xrImmediateContext);
    if (FAILED(hr) || !m_xrDevice || !m_xrImmediateContext) {
        bf1vr::Log("[VR AsyncXR] Secondary D3D11CreateDevice failed -> using synchronous fallback.");
        ShutdownSecondaryXrDevice();
        return false;
    }

    if (FAILED(m_xrDevice.As(&m_xrDevice5)) || !m_xrDevice5 ||
        FAILED(m_xrImmediateContext.As(&m_xrContext4)) || !m_xrContext4)
    {
        bf1vr::Log("[VR AsyncXR] Secondary ID3D11Device5 / ID3D11DeviceContext4 query failed -> using synchronous fallback.");
        ShutdownSecondaryXrDevice();
        return false;
    }

    if (FAILED(m_gameDevice5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m_gameFence))) || !m_gameFence) {
        bf1vr::Log("[VR AsyncXR] CreateFence(D3D11_FENCE_FLAG_SHARED) failed -> using synchronous fallback.");
        ShutdownSecondaryXrDevice();
        return false;
    }

    HANDLE fenceHandle = nullptr;
    if (FAILED(m_gameFence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fenceHandle)) || !fenceHandle) {
        bf1vr::Log("[VR AsyncXR] CreateSharedHandle on ID3D11Fence failed -> using synchronous fallback.");
        ShutdownSecondaryXrDevice();
        return false;
    }

    const HRESULT openFenceHr = m_xrDevice5->OpenSharedFence(fenceHandle, IID_PPV_ARGS(&m_xrFence));
    CloseHandle(fenceHandle);
    if (FAILED(openFenceHr) || !m_xrFence) {
        bf1vr::Log("[VR AsyncXR] OpenSharedFence on secondary device failed -> using synchronous fallback.");
        ShutdownSecondaryXrDevice();
        return false;
    }

    // Wave 9.2: Cap secondary XR D3D11 device frame latency to 1 so WDDM never starves PICO Connect / AMF encoder
    {
        ComPtr<IDXGIDevice1> xrDxgiDev1;
        if (SUCCEEDED(m_xrDevice.As(&xrDxgiDev1)) && xrDxgiDev1) {
            xrDxgiDev1->SetMaximumFrameLatency(1);
        }
    }

    m_gpuPaceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_sharedFenceValue = 0;
    m_lastPacedFenceTarget = 0;
    m_asyncXrPipelineActive = true;
    bf1vr::Log("[VR AsyncXR] Initialized secondary D3D11.4 device + shared GPU fence (maxFrameLatency=1, 1-frame GPU pace) for cross-core TID_XrSubmit pipeline.");
    return true;
}

void VRGamePresenter::ShutdownSecondaryXrDevice() {
    for (auto& slot : m_asyncSlots) {
        slot = AsyncSharedEyeSlot{};
    }
    if (m_gpuPaceEvent) {
        CloseHandle(m_gpuPaceEvent);
        m_gpuPaceEvent = nullptr;
    }
    m_xrFence.Reset();
    m_xrContext4.Reset();
    m_xrDevice5.Reset();
    m_xrImmediateContext.Reset();
    m_xrDevice.Reset();
    m_gameFence.Reset();
    m_gameContext4.Reset();
    m_gameDevice5.Reset();
    m_sharedFenceValue = 0;
    m_lastPacedFenceTarget = 0;
    m_asyncWriteSlot = 0;
    m_capturedLeftSlot = 0;
    m_asyncSlotInUse = { false, false };
    m_asyncXrPipelineActive = false;
}

void VRGamePresenter::PaceGpuInFlightDepth() {
    if (!m_asyncXrPipelineActive || !m_gameFence || !m_gpuPaceEvent) {
        return;
    }
    if (m_sharedFenceValue < 2) {
        return;
    }
    const uint64_t targetCompleted = m_sharedFenceValue - 1;
    if (targetCompleted <= m_lastPacedFenceTarget) {
        return;
    }
    m_lastPacedFenceTarget = targetCompleted;

    double waitMs = 0.0;
    if (m_gameFence->GetCompletedValue() < targetCompleted) {
        LARGE_INTEGER t0{}, t1{};
        QueryPerformanceCounter(&t0);
        if (SUCCEEDED(m_gameFence->SetEventOnCompletion(targetCompleted, m_gpuPaceEvent))) {
            WaitForSingleObject(m_gpuPaceEvent, 50);
        }
        QueryPerformanceCounter(&t1);
        if (m_qpcFreq.QuadPart > 0 && t1.QuadPart > t0.QuadPart) {
            waitMs = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 /
                     static_cast<double>(m_qpcFreq.QuadPart);
        }
    }

    std::lock_guard<std::mutex> perfLock(m_perfMutex);
    m_perfGpuPaceWaitSumMs += waitMs;
    ++m_perfGpuPaceWaitTicks;
}

bool VRGamePresenter::CreateSharedTexturePair(
    const D3D11_TEXTURE2D_DESC& baseDesc,
    DXGI_FORMAT unormFormat,
    DXGI_FORMAT srgbFormat,
    ComPtr<ID3D11Texture2D>& outGameTex,
    ComPtr<ID3D11Texture2D>& outXrTex,
    ComPtr<ID3D11ShaderResourceView>& outXrSrvUnorm,
    ComPtr<ID3D11ShaderResourceView>& outXrSrvSrgb)
{
    outGameTex.Reset();
    outXrTex.Reset();
    outXrSrvUnorm.Reset();
    outXrSrvSrgb.Reset();

    if (!m_device || !m_xrDevice) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvUnormDesc{};
    srvUnormDesc.Format = unormFormat;
    srvUnormDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvUnormDesc.Texture2D.MipLevels = 1;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvSrgbDesc{};
    srvSrgbDesc.Format = srgbFormat;
    srvSrgbDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvSrgbDesc.Texture2D.MipLevels = 1;

    // Path 1: Modern D3D11.1+ NT shared handle (recommended for D3D11.4 + ID3D11Fence)
    {
        D3D11_TEXTURE2D_DESC td = baseDesc;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
        ComPtr<ID3D11Texture2D> gameTex;
        if (SUCCEEDED(m_device->CreateTexture2D(&td, nullptr, &gameTex)) && gameTex) {
            ComPtr<IDXGIResource1> res1;
            HANDLE sharedHandle = nullptr;
            if (SUCCEEDED(gameTex.As(&res1)) && res1 &&
                SUCCEEDED(res1->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &sharedHandle)) &&
                sharedHandle)
            {
                ComPtr<ID3D11Texture2D> xrTex;
                HRESULT openHr = m_xrDevice5
                    ? m_xrDevice5->OpenSharedResource1(sharedHandle, IID_PPV_ARGS(&xrTex))
                    : E_NOINTERFACE;
                CloseHandle(sharedHandle);
                if (SUCCEEDED(openHr) && xrTex) {
                    ComPtr<ID3D11ShaderResourceView> srvU, srvS;
                    if (SUCCEEDED(m_xrDevice->CreateShaderResourceView(xrTex.Get(), &srvUnormDesc, &srvU)) &&
                        SUCCEEDED(m_xrDevice->CreateShaderResourceView(xrTex.Get(), &srvSrgbDesc, &srvS)))
                    {
                        outGameTex = gameTex;
                        outXrTex = xrTex;
                        outXrSrvUnorm = srvU;
                        outXrSrvSrgb = srvS;
                        return true;
                    }
                }
            }
        }
    }

    // Path 2: Legacy D3D11_RESOURCE_MISC_SHARED (KMT handle) fallback
    {
        D3D11_TEXTURE2D_DESC td = baseDesc;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
        ComPtr<ID3D11Texture2D> gameTex;
        if (SUCCEEDED(m_device->CreateTexture2D(&td, nullptr, &gameTex)) && gameTex) {
            ComPtr<IDXGIResource> res;
            HANDLE sharedHandle = nullptr;
            if (SUCCEEDED(gameTex.As(&res)) && res &&
                SUCCEEDED(res->GetSharedHandle(&sharedHandle)) && sharedHandle)
            {
                ComPtr<ID3D11Texture2D> xrTex;
                if (SUCCEEDED(m_xrDevice->OpenSharedResource(sharedHandle, IID_PPV_ARGS(&xrTex))) && xrTex) {
                    ComPtr<ID3D11ShaderResourceView> srvU, srvS;
                    if (SUCCEEDED(m_xrDevice->CreateShaderResourceView(xrTex.Get(), &srvUnormDesc, &srvU)) &&
                        SUCCEEDED(m_xrDevice->CreateShaderResourceView(xrTex.Get(), &srvSrgbDesc, &srvS)))
                    {
                        outGameTex = gameTex;
                        outXrTex = xrTex;
                        outXrSrvUnorm = srvU;
                        outXrSrvSrgb = srvS;
                        return true;
                    }
                }
            }
        }
    }

    return false;
}

bool VRGamePresenter::CreateScreenResources(UINT width, UINT height, DXGI_FORMAT backBufferFormat) {
    if (!m_device || width == 0 || height == 0) return false;

    DrainAsyncXrWorker();

    m_screenWidth = width;
    m_screenHeight = height;
    UpdateDesiredVrResolutionFromOpenXR();

    if (backBufferFormat != DXGI_FORMAT_UNKNOWN) {
        m_backBufferFormat = backBufferFormat;
    }

    DXGI_FORMAT texFormat = m_backBufferFormat;
    DXGI_FORMAT unormFormat = m_backBufferFormat;
    DXGI_FORMAT srgbFormat = m_backBufferFormat;

    if (m_backBufferFormat == DXGI_FORMAT_R8G8B8A8_UNORM ||
        m_backBufferFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
        m_backBufferFormat == DXGI_FORMAT_R8G8B8A8_TYPELESS)
    {
        texFormat = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        unormFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        srgbFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    } else if (m_backBufferFormat == DXGI_FORMAT_B8G8R8A8_UNORM ||
               m_backBufferFormat == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
               m_backBufferFormat == DXGI_FORMAT_B8G8R8A8_TYPELESS)
    {
        texFormat = DXGI_FORMAT_B8G8R8A8_TYPELESS;
        unormFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
        srgbFormat = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = texFormat;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    if (m_asyncXrPipelineActive) {
        // Wave 9.2: Free any unused single-device sync textures (saves ~215 MB VRAM at 4232x4232)
        // and allocate only 2 shared textures per slot (left + right; left doubles as CinemaFlat/Mono6DoF buffer, saving another ~143 MB VRAM).
        m_copySRV_sRGB.Reset();
        m_copySRV.Reset();
        m_copyTexture.Reset();
        m_leftSRV_sRGB.Reset();
        m_leftSRV.Reset();
        m_leftTexture.Reset();
        m_rightSRV_sRGB.Reset();
        m_rightSRV.Reset();
        m_rightTexture.Reset();

        for (uint32_t s = 0; s < kAsyncSlots; ++s) {
            auto& slot = m_asyncSlots[s];
            if (!CreateSharedTexturePair(td, unormFormat, srgbFormat, slot.gameLeftTex,  slot.xrLeftTex,  slot.xrLeftSRV,  slot.xrLeftSRV_sRGB) ||
                !CreateSharedTexturePair(td, unormFormat, srgbFormat, slot.gameRightTex, slot.xrRightTex, slot.xrRightSRV, slot.xrRightSRV_sRGB))
            {
                bf1vr::Log("[VR AsyncXR ERROR] Failed to create shared double-buffered eye textures for slot " + std::to_string(s) + ".");
                for (auto& sl : m_asyncSlots) sl = AsyncSharedEyeSlot{};
                return false;
            }
        }
        m_asyncWriteSlot = 0;
        m_capturedLeftSlot = 0;
        m_asyncSlotInUse = { false, false };

        UpdateCinemaQuadAspect();

        m_hasLeftEyeCapture = false;
        m_hasStereoEyeFrames = false;
        bf1vr::Log("[VR AsyncXR] Created deduplicated 2-slot shared per-eye textures (2/slot, zero unused sync VRAM): " +
                   std::to_string(width) + "x" + std::to_string(height) +
                   " (backBufferFmt=" + std::to_string(static_cast<int>(m_backBufferFormat)) + ")");
        return true;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvUnormDesc{};
    srvUnormDesc.Format = unormFormat;
    srvUnormDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvUnormDesc.Texture2D.MipLevels = 1;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvSrgbDesc{};
    srvSrgbDesc.Format = srgbFormat;
    srvSrgbDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvSrgbDesc.Texture2D.MipLevels = 1;

    m_copyTexture.Reset();
    m_copySRV.Reset();
    m_copySRV_sRGB.Reset();
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_copyTexture)) ||
        FAILED(m_device->CreateShaderResourceView(m_copyTexture.Get(), &srvUnormDesc, &m_copySRV)) ||
        FAILED(m_device->CreateShaderResourceView(m_copyTexture.Get(), &srvSrgbDesc, &m_copySRV_sRGB)))
    {
        bf1vr::Log("[VR Presenter ERROR] Failed to create copy texture/SRV.");
        return false;
    }

    m_leftTexture.Reset();
    m_leftSRV.Reset();
    m_leftSRV_sRGB.Reset();
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_leftTexture)) ||
        FAILED(m_device->CreateShaderResourceView(m_leftTexture.Get(), &srvUnormDesc, &m_leftSRV)) ||
        FAILED(m_device->CreateShaderResourceView(m_leftTexture.Get(), &srvSrgbDesc, &m_leftSRV_sRGB)))
    {
        bf1vr::Log("[VR Presenter ERROR] Failed to create left eye texture/SRV.");
        return false;
    }

    m_rightTexture.Reset();
    m_rightSRV.Reset();
    m_rightSRV_sRGB.Reset();
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_rightTexture)) ||
        FAILED(m_device->CreateShaderResourceView(m_rightTexture.Get(), &srvUnormDesc, &m_rightSRV)) ||
        FAILED(m_device->CreateShaderResourceView(m_rightTexture.Get(), &srvSrgbDesc, &m_rightSRV_sRGB)))
    {
        bf1vr::Log("[VR Presenter ERROR] Failed to create right eye texture/SRV.");
        return false;
    }

    UpdateCinemaQuadAspect();

    m_hasLeftEyeCapture = false;
    m_hasStereoEyeFrames = false;
    bf1vr::Log("[VR Presenter] Screen & per-eye staging textures created: " +
               std::to_string(width) + "x" + std::to_string(height) +
               " (backBufferFmt=" + std::to_string(static_cast<int>(m_backBufferFormat)) + ")");
    return true;
}

bool VRGamePresenter::InitializeD3D11Resources(IDXGISwapChain* swapChain) {
    if (m_d3d11Initialized) return true;
    if (!swapChain) return false;

    bf1vr::Log("[VR Presenter] Initializing D3D11 Presenter resources...");

    HRESULT hr = swapChain->GetDevice(IID_PPV_ARGS(&m_device));
    if (FAILED(hr) || !m_device) {
        bf1vr::Log("[VR Presenter ERROR] Failed to retrieve ID3D11Device from SwapChain.");
        return false;
    }

    m_device->GetImmediateContext(&m_context);

    // Wave 9.2: Cap Frostbite's DXGI device maximum frame latency to 1 (restored cleanly in Shutdown())
    // so the WDDM 3D/Compute queue never piles >1 4232x4232x2 frame ahead of PICO Connect's AMF encoder.
    {
        ComPtr<IDXGIDevice1> gameDxgiDev1;
        if (SUCCEEDED(m_device.As(&gameDxgiDev1)) && gameDxgiDev1) {
            UINT origLatency = 0;
            if (SUCCEEDED(gameDxgiDev1->GetMaximumFrameLatency(&origLatency))) {
                m_savedGameMaxFrameLatency = origLatency;
                m_hasSavedGameMaxFrameLatency = true;
            }
            if (SUCCEEDED(gameDxgiDev1->SetMaximumFrameLatency(1))) {
                bf1vr::Log("[VR Presenter] Set Frostbite IDXGIDevice1::SetMaximumFrameLatency(1) (saved orig=" +
                           std::to_string(m_savedGameMaxFrameLatency) + ").");
            }
        }
    }

    DXGI_SWAP_CHAIN_DESC scd{};
    swapChain->GetDesc(&scd);
    m_hWnd = scd.OutputWindow;
    DisableWin32ImeOnGameWindow();
    EnsureVrWindowSubclassInstalled();
    input::VirtualXInputHook::Instance().Initialize();

    // Wave 9: Attempt dedicated secondary D3D11.4 device + shared GPU fence + 2-slot shared textures
    // before compiling VR shaders/HUD so all VR submission resources live cleanly on m_xrDevice.
    bool screenResOk = false;
    if (m_activeConfig.enableAsyncXrSubmit && InitializeSecondaryXrDevice()) {
        screenResOk = CreateScreenResources(scd.BufferDesc.Width, scd.BufferDesc.Height, scd.BufferDesc.Format);
        if (!screenResOk) {
            bf1vr::Log("[VR AsyncXR WARN] Shared texture allocation failed -> cleanly falling back to single-device synchronous OpenXR submit.");
            ShutdownSecondaryXrDevice();
        }
    }
    if (!screenResOk) {
        if (!CreateScreenResources(scd.BufferDesc.Width, scd.BufferDesc.Height, scd.BufferDesc.Format)) {
            return false;
        }
    }

    ID3D11Device* vrDevice = GetVrDevice();

    UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_PACK_MATRIX_ROW_MAJOR;
    ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    hr = D3DCompile(g_screenShaderHLSL, std::strlen(g_screenShaderHLSL), nullptr, nullptr, nullptr,
                    "VSMain", "vs_5_0", compileFlags, 0, &vsBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) bf1vr::Log(std::string("[VR Presenter ERROR] VS compile error: ") + static_cast<char*>(errBlob->GetBufferPointer()));
        return false;
    }

    hr = D3DCompile(g_screenShaderHLSL, std::strlen(g_screenShaderHLSL), nullptr, nullptr, nullptr,
                    "PSMain", "ps_5_0", compileFlags, 0, &psBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) bf1vr::Log(std::string("[VR Presenter ERROR] PS compile error: ") + static_cast<char*>(errBlob->GetBufferPointer()));
        return false;
    }

    vrDevice->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs);
    vrDevice->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps);

    D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(ScreenVertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, offsetof(ScreenVertex, uv),  D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    vrDevice->CreateInputLayout(layoutDesc, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_layout);

    ComPtr<ID3DBlob> colorVsBlob, colorPsBlob;
    hr = D3DCompile(g_colorShaderHLSL, std::strlen(g_colorShaderHLSL), nullptr, nullptr, nullptr,
                    "VSMain", "vs_5_0", compileFlags, 0, &colorVsBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) bf1vr::Log(std::string("[VR Presenter ERROR] Color VS compile error: ") + static_cast<char*>(errBlob->GetBufferPointer()));
        return false;
    }
    hr = D3DCompile(g_colorShaderHLSL, std::strlen(g_colorShaderHLSL), nullptr, nullptr, nullptr,
                    "PSMain", "ps_5_0", compileFlags, 0, &colorPsBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) bf1vr::Log(std::string("[VR Presenter ERROR] Color PS compile error: ") + static_cast<char*>(errBlob->GetBufferPointer()));
        return false;
    }

    vrDevice->CreateVertexShader(colorVsBlob->GetBufferPointer(), colorVsBlob->GetBufferSize(), nullptr, &m_colorVS);
    vrDevice->CreatePixelShader(colorPsBlob->GetBufferPointer(), colorPsBlob->GetBufferSize(), nullptr, &m_colorPS);

    D3D11_INPUT_ELEMENT_DESC colorLayoutDesc[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, offsetof(ColorVertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ColorVertex, col), D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    vrDevice->CreateInputLayout(colorLayoutDesc, 2, colorVsBlob->GetBufferPointer(), colorVsBlob->GetBufferSize(), &m_colorLayout);

    D3D11_BUFFER_DESC dynVbDesc{};
    dynVbDesc.ByteWidth = sizeof(ColorVertex) * m_dynamicLinesCapacity;
    dynVbDesc.Usage = D3D11_USAGE_DYNAMIC;
    dynVbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    dynVbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    vrDevice->CreateBuffer(&dynVbDesc, nullptr, &m_dynamicLinesVB);

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(ScreenConstantBufferData);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    vrDevice->CreateBuffer(&cbd, nullptr, &m_constantBuffer);

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    vrDevice->CreateSamplerState(&sampDesc, &m_samplerState);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    vrDevice->CreateRasterizerState(&rd, &m_rasterizerState);

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    vrDevice->CreateDepthStencilState(&dsd, &m_depthStencilState);

    const float halfW = m_cinemaHalfW;
    const float halfH = m_cinemaHalfH;
    const float centerY = 0.0f;
    const float distZ = -2.5f;

    ScreenVertex vertices[4] = {
        { XMFLOAT3(-halfW, centerY + halfH, distZ), XMFLOAT2(0.0f, 0.0f) },
        { XMFLOAT3( halfW, centerY + halfH, distZ), XMFLOAT2(1.0f, 0.0f) },
        { XMFLOAT3( halfW, centerY - halfH, distZ), XMFLOAT2(1.0f, 1.0f) },
        { XMFLOAT3(-halfW, centerY - halfH, distZ), XMFLOAT2(0.0f, 1.0f) }
    };

    D3D11_BUFFER_DESC vbd{};
    vbd.ByteWidth = sizeof(vertices);
    vbd.Usage = D3D11_USAGE_DYNAMIC;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SUBRESOURCE_DATA vd{ vertices };
    vrDevice->CreateBuffer(&vbd, &vd, &m_screenVB);

    WORD indices[6] = { 0, 1, 2, 0, 2, 3 };
    D3D11_BUFFER_DESC ibd{};
    ibd.ByteWidth = sizeof(indices);
    ibd.Usage = D3D11_USAGE_IMMUTABLE;
    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA id{ indices };
    vrDevice->CreateBuffer(&ibd, &id, &m_screenIB);

    ScreenVertex fsVertices[4] = {
        { XMFLOAT3(-1.0f,  1.0f, 0.0f), XMFLOAT2(0.0f, 0.0f) },
        { XMFLOAT3( 1.0f,  1.0f, 0.0f), XMFLOAT2(1.0f, 0.0f) },
        { XMFLOAT3( 1.0f, -1.0f, 0.0f), XMFLOAT2(1.0f, 1.0f) },
        { XMFLOAT3(-1.0f, -1.0f, 0.0f), XMFLOAT2(0.0f, 1.0f) }
    };

    D3D11_BUFFER_DESC fsVbd{};
    fsVbd.ByteWidth = sizeof(fsVertices);
    fsVbd.Usage = D3D11_USAGE_IMMUTABLE;
    fsVbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA fsVd{ fsVertices };
    vrDevice->CreateBuffer(&fsVbd, &fsVd, &m_fullscreenVB);

    D3D11_BUFFER_DESC fsIbd{};
    fsIbd.ByteWidth = sizeof(indices);
    fsIbd.Usage = D3D11_USAGE_IMMUTABLE;
    fsIbd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA fsId{ indices };
    vrDevice->CreateBuffer(&fsIbd, &fsId, &m_fullscreenIB);

    // Wave 11: 0.44m x 0.44m 3D Floating Tactical Map Quad for 1st-Person Support Mortar
    constexpr float kMortarMapHalfM = kMortarMapHalfExtentMeters;
    ScreenVertex mortarMapVertices[4] = {
        { XMFLOAT3(-kMortarMapHalfM,  kMortarMapHalfM, 0.0f), XMFLOAT2(0.0f, 0.0f) },
        { XMFLOAT3( kMortarMapHalfM,  kMortarMapHalfM, 0.0f), XMFLOAT2(1.0f, 0.0f) },
        { XMFLOAT3( kMortarMapHalfM, -kMortarMapHalfM, 0.0f), XMFLOAT2(1.0f, 1.0f) },
        { XMFLOAT3(-kMortarMapHalfM, -kMortarMapHalfM, 0.0f), XMFLOAT2(0.0f, 1.0f) }
    };
    D3D11_BUFFER_DESC mmVbd{};
    mmVbd.ByteWidth = sizeof(mortarMapVertices);
    mmVbd.Usage = D3D11_USAGE_IMMUTABLE;
    mmVbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA mmVd{ mortarMapVertices };
    vrDevice->CreateBuffer(&mmVbd, &mmVd, &m_mortarMapVB);

    UpdateCinemaQuadAspect();
    m_hudOverlay.Initialize(vrDevice);

    m_d3d11Initialized = true;
    bf1vr::Log(std::string("[VR Presenter] D3D11 presenter resources & VRHudOverlay initialized successfully (pipeline=") +
               (m_asyncXrPipelineActive ? "AsyncD3D11.4_TID_XrSubmit" : "SyncSingleDevice") + ").");
    return true;
}

bool VRGamePresenter::InitializeOpenXR() {
    if (m_xrActive) return true;
    ID3D11Device* vrDevice = GetVrDevice();
    if (!vrDevice) return false;

    bf1vr::Log("[VR Presenter] Attempting to connect to OpenXR Runtime...");
    m_xrContext = std::make_unique<xr::XrContext>();
    if (!m_xrContext->InitializeInstanceAndSystem()) {
        bf1vr::Log("[VR Presenter] OpenXR Instance/System not ready yet (will retry with backoff).");
        m_xrContext.reset();
        return false;
    }

    bf1vr::Log(std::string("[VR Presenter] Binding OpenXR Session to ") +
               (m_asyncXrPipelineActive ? "Secondary D3D11.4 XR Device..." : "BF1 D3D11 Device..."));
    if (!m_xrContext->InitializeSessionAndSwapchains(vrDevice)) {
        bf1vr::Log("[VR Presenter ERROR] Failed to bind OpenXR session to D3D11 Device.");
        m_xrContext->Shutdown();
        m_xrContext.reset();
        return false;
    }

    if (m_xrContext->GetEyeCount() > 0) {
        const auto& eye0 = m_xrContext->GetEyeResources(0);
        m_xrEyeRecommendedW.store(eye0.width, std::memory_order_release);
        m_xrEyeRecommendedH.store(eye0.height, std::memory_order_release);
    }

    m_xrActions = std::make_unique<xr::XrActions>();
    m_xrActions->Initialize(m_xrContext->GetInstance(), m_xrContext->GetSession(), m_xrContext->GetAppSpace());
    m_xrActions->RefreshActiveInteractionProfiles();

    m_xrSessionRunningAtomic.store(m_xrContext->IsSessionRunning(), std::memory_order_release);
    m_xrSessionFocusedAtomic.store(m_xrContext->IsSessionFocused(), std::memory_order_release);
    m_asyncExitRequested.store(false, std::memory_order_release);
    m_xrActive = true;
    UpdateDesiredVrResolutionFromOpenXR();

    if (m_asyncXrPipelineActive) {
        StartAsyncXrWorker();
    }

    bf1vr::Log(std::string("[VR Presenter SUCCESS] OpenXR stereo session bound (") +
               (m_asyncXrPipelineActive ? "Async D3D11.4 TID_XrSubmit active" : "Sync single-device") + ").");
    return true;
}

void VRGamePresenter::PerformHmdRecenter(const std::vector<XrView>& views, const char* reason) {
    if (views.empty()) return;

    const XrPosef midPose = ComputeCenterHmdPose(views);
    const float headYaw = bf1::FrostbiteRenderView::ExtractHorizontalYaw(math::PoseToMatrix(views[0].pose));

    m_hmdRecenterStagePos = midPose.position;
    m_hmdRecenterHeadYaw  = headYaw;
    m_gameplaySnapTurnYaw = 0.0f;
    ++m_recenterEpoch;
    m_hasHmdRecenter      = true;
    m_pendingRecenter.store(false, std::memory_order_release);
    m_cinemaPoseInitialized = false;
    m_cinemaFollowLatched   = false;

    m_trackingOrigin.Recenter(midPose.position, headYaw);
    m_inputMapper.CalibrateStandingHeight(midPose.position.y, m_lastLiveLocalEyeHeight);
    m_cinemaPoseInitialized = false;
    m_cinemaFollowLatched = false;

    std::stringstream ss;
    ss << std::fixed << std::setprecision(3)
       << "[VR 6DoF] Recentered HMD origin & standing height (" << (reason ? reason : "manual")
       << ") pos=(" << midPose.position.x << ", " << midPose.position.y << ", " << midPose.position.z
       << ") headYaw=" << headYaw << " rad, gameEyeH=" << m_lastLiveLocalEyeHeight << "m";
    bf1vr::Log(ss.str());
}

void VRGamePresenter::SnapStagePositionToHmdPreservingYaw(const XrPosef& centerHmdPose, const char* reason) {
    // Position-only recenter: pull stage origin to current HMD position WITHOUT altering
    // m_hmdRecenterHeadYaw, m_gameplaySnapTurnYaw, m_trackingOrigin.snapTurnYaw, or m_recenterEpoch
    // so horizontal gaze direction never jumps when entering a vehicle seat or hitting the 0.18m leash!
    m_hmdRecenterStagePos = centerHmdPose.position;
    m_trackingOrigin.centerOffset.x = centerHmdPose.position.x;
    m_trackingOrigin.centerOffset.z = centerHmdPose.position.z;
    m_trackingOrigin.centerOffset.y = centerHmdPose.position.y - 1.5f;

    std::stringstream ss;
    ss << std::fixed << std::setprecision(3)
       << "[VR 6DoF] Position-only stage snap (" << (reason ? reason : "leash")
       << ") pos=(" << centerHmdPose.position.x << ", " << centerHmdPose.position.y << ", " << centerHmdPose.position.z << ")";
    bf1vr::Log(ss.str());
}

void VRGamePresenter::CyclePreferredStereoMode(const char* triggerSource) {
    DrainAsyncXrWorker();
    switch (m_preferredStereoMode) {
    case bf1::VRStereoMode::StereoDualPass:
        m_preferredStereoMode = bf1::VRStereoMode::Mono6DoF;
        break;
    case bf1::VRStereoMode::Mono6DoF:
        m_preferredStereoMode = bf1::VRStereoMode::CinemaFlat;
        break;
    case bf1::VRStereoMode::CinemaFlat:
    default:
        m_preferredStereoMode = bf1::VRStereoMode::StereoDualPass;
        break;
    }

    if (m_preferredStereoMode == bf1::VRStereoMode::CinemaFlat) {
        ReleaseHeldGameplayInputs();
        m_inputMapper.Reset();
    }

    {
        std::lock_guard<std::mutex> lock(m_syncMutex);
        m_sharedPreferredStereoMode = m_preferredStereoMode;
    }

    bf1vr::Log(std::string("[VR Mode] Cycled preferred gameplay mode via ") +
               (triggerSource ? triggerSource : "hotkey") + " -> " +
               StereoModeToString(m_preferredStereoMode));
    MessageBeep(MB_OK);
}

void VRGamePresenter::ReleaseHeldGameplayInputs() {
    bool zero = false;
    UpdateEdgeKey(zero, m_gpMoveW, 'W');
    UpdateEdgeKey(zero, m_gpMoveS, 'S');
    UpdateEdgeKey(zero, m_gpMoveA, 'A');
    UpdateEdgeKey(zero, m_gpMoveD, 'D');
    UpdateEdgeKey(zero, m_gpSprintDown, VK_LSHIFT);
    UpdateEdgeKey(zero, m_gpJumpDown, VK_SPACE);
    UpdateEdgeKey(zero, m_gpCrouchDown, VK_LCONTROL);

    if (m_gpFireDown) {
        mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
        m_gpFireDown = false;
    }
    if (m_gpAdsDown) {
        mouse_event(MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0);
        m_gpAdsDown = false;
    }
}

void VRGamePresenter::PollDesktopHotkeys() {
    // F6: 一键切换 3D 空间动态准星 vs 纯硬核无准星机械瞄具
    bool f6Down = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
    if (f6Down && !m_prevF6Key) {
        m_activeConfig.enableDynamic3DReticle = !m_activeConfig.enableDynamic3DReticle;
        m_configStore.Update(m_activeConfig, true);
        bf1vr::Log(std::string("[VR Config] Toggled Dynamic 3D Reticle via F6 -> ") +
                   (m_activeConfig.enableDynamic3DReticle ? "ENABLED" : "DISABLED (Hardcore Iron-Sights)"));
        MessageBeep(MB_OK);
    }
    m_prevF6Key = f6Down;

    // F7: 重新校准 6DoF 头显原点、正前方与基准身高
    bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (f7Down && !m_prevF7Key) {
        m_pendingRecenter.store(true, std::memory_order_release);
        MessageBeep(MB_OK);
    }
    m_prevF7Key = f7Down;

    // F8: 10ns 单例只读快照 + 双眼黑匣子抓拍包 (left_eye.png + right_eye.png + snapshot.json)
    bool f8Down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (f8Down && !m_prevF8Key) {
        bf1::FrostbiteTypeProbe::RunReadOnlySnapshot("desktop_F8_hotkey", true);
        m_telemetryServer.RequestBlackboxCapture("f8");
        MessageBeep(MB_OK);
    }
    m_prevF8Key = f8Down;

    // F9: 在 [同 Tick 真双目立体 + 6DoF] / [单遍 6DoF] / [影院巨幕] 之间实时切换对比
    bool f9Down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (f9Down && !m_prevF9Key) {
        CyclePreferredStereoMode("desktop_F9_hotkey");
    }
    m_prevF9Key = f9Down;
}

bool VRGamePresenter::LatchStereoTickOnMainThread(
    bf1::ActiveCameraKind activeCameraKind,
    bool allowRealtime3DStereo,
    float liveLocalEyeHeightMeters,
    bf1::StereoTickSnapshot& outSnapshot)
{
    std::lock_guard<std::mutex> lock(m_syncMutex);

    m_sharedActiveCameraKind = activeCameraKind;
    if (std::isfinite(liveLocalEyeHeightMeters) && liveLocalEyeHeightMeters > 0.10f && liveLocalEyeHeightMeters < 2.50f) {
        m_sharedLiveLocalEyeHeight = liveLocalEyeHeightMeters;
    }

    const bool effectiveDirectHmd =
        m_sharedXrRunning &&
        allowRealtime3DStereo &&
        bf1::FrostbiteWeaponBridge::IsRealtime3DCamera(activeCameraKind) &&
        m_sharedPosesValid &&
        (m_sharedPreferredStereoMode != bf1::VRStereoMode::CinemaFlat);

    if (effectiveDirectHmd && !m_sharedWasRealtime3DActive) {
        m_pendingEnter3DTransition = true;
    } else if (!effectiveDirectHmd && m_sharedWasRealtime3DActive) {
        m_pendingLeave3DTransition = true;
    }
    m_sharedWasRealtime3DActive = effectiveDirectHmd;

    outSnapshot = bf1::StereoTickSnapshot{};
    outSnapshot.pairId = ++m_nextStereoPairId;
    outSnapshot.cameraKind = activeCameraKind;
    outSnapshot.requiresComfortVignette = bf1::FrostbiteWeaponBridge::RequiresComfortVignette(activeCameraKind);
    outSnapshot.liveLocalEyeHeightMeters = m_sharedLiveLocalEyeHeight;

    if (!effectiveDirectHmd) {
        outSnapshot.activeMode = bf1::VRStereoMode::CinemaFlat;
        outSnapshot.hasValidPoses = false;
        return false;
    }

    outSnapshot.activeMode = m_sharedPreferredStereoMode;
    outSnapshot.hasValidPoses = true;
    outSnapshot.views[0] = m_sharedViews[0];
    outSnapshot.views[1] = m_sharedViews[1];

    outSnapshot.monoCenterView = m_sharedViews[0];
    outSnapshot.monoCenterView.pose.position.x = 0.5f * (m_sharedViews[0].pose.position.x + m_sharedViews[1].pose.position.x);
    outSnapshot.monoCenterView.pose.position.y = 0.5f * (m_sharedViews[0].pose.position.y + m_sharedViews[1].pose.position.y);
    outSnapshot.monoCenterView.pose.position.z = 0.5f * (m_sharedViews[0].pose.position.z + m_sharedViews[1].pose.position.z);
    outSnapshot.monoCenterView.fov.angleLeft   = (std::min)(m_sharedViews[0].fov.angleLeft,  m_sharedViews[1].fov.angleLeft);
    outSnapshot.monoCenterView.fov.angleRight  = (std::max)(m_sharedViews[0].fov.angleRight, m_sharedViews[1].fov.angleRight);
    outSnapshot.monoCenterView.fov.angleUp     = (std::max)(m_sharedViews[0].fov.angleUp,    m_sharedViews[1].fov.angleUp);
    outSnapshot.monoCenterView.fov.angleDown   = (std::min)(m_sharedViews[0].fov.angleDown,  m_sharedViews[1].fov.angleDown);

    outSnapshot.recenterStagePos               = m_sharedRecenterStagePos;
    outSnapshot.recenterHeadYaw                = m_sharedRecenterHeadYaw;
    outSnapshot.snapTurnYaw                    = m_sharedSnapTurnYaw;
    outSnapshot.recenterEpoch                  = m_sharedRecenterEpoch;
    outSnapshot.stanceHeightCompensationMeters = m_sharedStanceHeightComp;
    outSnapshot.desiredEngineResolutionScale   = m_sharedDesiredEngineResScale;

    outSnapshot.isFiring                       = m_sharedIsFiring;
    outSnapshot.isTwoHandedGripping            = m_sharedIsTwoHandedGripping;
    outSnapshot.isRightHandTracked             = m_sharedIsRightHandTracked;
    outSnapshot.isLeftHandTracked              = m_sharedIsLeftHandTracked;
    outSnapshot.allowVanillaHudPeek            = m_sharedAllowVanillaHudPeek;
    outSnapshot.isPhysicalCrouching            = m_sharedIsPhysicalCrouching;
    outSnapshot.hide1pTorsoMesh                = m_sharedHide1pTorsoMesh;
    outSnapshot.enable1pArmIk                  = m_sharedEnable1pArmIk;
    outSnapshot.nativeInput                    = m_sharedNativeInput;
    outSnapshot.nativeInput.discreteTriggerMask = m_sharedPendingNativeTriggerMask;
    m_sharedPendingNativeTriggerMask           = 0;
    outSnapshot.rightHandStagePose             = m_sharedRightHandStagePose;
    outSnapshot.leftHandStagePose              = m_sharedLeftHandStagePose;
    outSnapshot.hasPrecomputedTwoHandedPose    = m_sharedHasTwoHandedPose;
    outSnapshot.twoHandedWeaponStagePose       = m_sharedTwoHandedStagePose;
    outSnapshot.turretAimStick                 = m_sharedTurretAimStick;
    outSnapshot.stabilizeAimHeld               = m_sharedStabilizeAimHeld;
    outSnapshot.opticalScopeActive             = m_sharedOpticalScopeActive;
    outSnapshot.mountedLeftGripHeld            = m_sharedMountedLeftGripHeld;
    outSnapshot.mountedRightGripHeld           = m_sharedMountedRightGripHeld;
    outSnapshot.tripodTwoHandSmoothHz          = m_sharedTripodTwoHandSmoothHz;
    outSnapshot.grenadeQuickThrowTriggered     = m_sharedPendingGrenadeQuickThrow;
    m_sharedPendingGrenadeQuickThrow           = false;
    outSnapshot.worldPickupHoldActive          = m_sharedWorldPickupHoldActive;
    outSnapshot.worldPickupPreAlignHand        = m_sharedWorldPickupPreAlignHand;
    outSnapshot.unlockEngineMultithreading     = m_sharedUnlockEngineMultithreading;
    outSnapshot.reuseLeftEyeSunShadows         = m_sharedReuseLeftEyeSunShadows;
    outSnapshot.opticalScopeEyeMask            = m_sharedOpticalScopeEyeMask;
    outSnapshot.opticalEyepieceHalfAngleRad    = m_sharedOpticalScopeIsPeriscope
        ? bf1::kPeriscopeEyepieceHalfAngleRad
        : bf1::kRifleScopeEyepieceHalfAngleRad;
    outSnapshot.opticalMagnification           = m_sharedOpticalMagnification;
    outSnapshot.opticalScopeIsPeriscope        = m_sharedOpticalScopeIsPeriscope;
    outSnapshot.opticalScopeIsElevatedPeriscope = m_sharedOpticalScopeIsElevatedPeriscope;
    outSnapshot.elevatedPeriscopeLiftMeters    = 0.38f;
    return true;
}

void VRGamePresenter::EnqueueSubmittedEnginePass(
    bf1::EnginePassKind kind,
    const bf1::StereoTickSnapshot& snapshot)
{
    std::lock_guard<std::mutex> lock(m_syncMutex);

    // 防御性容量上限（成对淘汰，绝不拆散 StereoLeft/StereoRight 配对）
    while (m_passQueue.size() > 12) {
        if (m_passQueue.front().kind == bf1::EnginePassKind::StereoLeft && m_passQueue.size() >= 2) {
            m_passQueue.pop_front();
            m_passQueue.pop_front();
        } else {
            m_passQueue.pop_front();
        }
    }

    QueuedEnginePass item{};
    item.kind = kind;
    item.cameraKind = snapshot.cameraKind;
    item.requiresComfortVignette = snapshot.requiresComfortVignette;
    item.pairId = snapshot.pairId;
    item.leftView = snapshot.views[0];
    item.rightView = snapshot.views[1];
    item.monoCenterView = snapshot.monoCenterView;
    item.hasValidPoses = snapshot.hasValidPoses;
    item.stageToWorldMatrix = snapshot.stageToWorldMatrix;
    item.hasStageToWorldMatrix = snapshot.hasStageToWorldMatrix;
    item.opticalScopeEyeMask = snapshot.opticalScopeEyeMask;
    item.opticalEyepieceHalfAngleRad = snapshot.opticalEyepieceHalfAngleRad;
    item.opticalMagnification = snapshot.opticalMagnification;
    item.opticalScopeIsPeriscope = snapshot.opticalScopeIsPeriscope;
    item.hasOpticalCameraMatrices = snapshot.hasOpticalCameraMatrices;
    item.opticalCameraWorldMat[0] = snapshot.opticalCameraWorldMat[0];
    item.opticalCameraWorldMat[1] = snapshot.opticalCameraWorldMat[1];
    m_passQueue.push_back(item);
}

void VRGamePresenter::UpdateEnqueuedEnginePassKind(
    uint64_t pairId,
    bf1::EnginePassKind newKind)
{
    std::lock_guard<std::mutex> lock(m_syncMutex);
    for (auto it = m_passQueue.rbegin(); it != m_passQueue.rend(); ++it) {
        if (it->pairId == pairId) {
            it->kind = newKind;
            return;
        }
    }
}

void VRGamePresenter::CancelEnqueuedEnginePassIfUntouched(
    bf1::EnginePassKind kind,
    uint64_t pairId)
{
    std::lock_guard<std::mutex> lock(m_syncMutex);
    if (!m_passQueue.empty() &&
        m_passQueue.back().pairId == pairId)
    {
        (void)kind;
        m_passQueue.pop_back();
    }
}

VRGamePresenter::QueuedEnginePass VRGamePresenter::PopNextEnginePassForPresent() {
    std::lock_guard<std::mutex> lock(m_syncMutex);
    if (m_passQueue.empty()) {
        return QueuedEnginePass{};
    }
    QueuedEnginePass item = m_passQueue.front();
    m_passQueue.pop_front();
    return item;
}

void VRGamePresenter::PublishPoseSnapshotToMainThread(
    const std::vector<XrView>& nextTickViews,
    bool posesValid,
    const XrPosef& rightWeaponPose,
    bool rightWeaponTracked,
    const XrPosef& leftHandPose,
    bool leftHandTracked,
    VRViewMode activeViewMode,
    const VRConfig& cfg)
{
    std::lock_guard<std::mutex> lock(m_syncMutex);
    m_sharedXrRunning              = (m_xrActive && m_xrContext && m_xrContext->IsSessionRunning());
    m_sharedPreferredStereoMode    = m_preferredStereoMode;
    m_sharedRecenterStagePos       = m_hmdRecenterStagePos;
    m_sharedRecenterHeadYaw        = m_hmdRecenterHeadYaw;
    m_sharedSnapTurnYaw            = m_gameplaySnapTurnYaw;
    m_sharedRecenterEpoch          = m_recenterEpoch;

    m_sharedStanceHeightComp       = m_lastInputOutput.stanceHeightCompensationMeters;
    m_sharedDesiredEngineResScale  = (activeViewMode == VRViewMode::DirectHMD) ? m_computedEngineResScale : 0.0f;
    m_sharedIsFiring               = m_lastInputOutput.fireHeld || (m_remoteFirePulseFrames > 0);
    m_sharedIsTwoHandedGripping    = m_lastInputOutput.foregrip.isTwoHandedGripping;
    m_sharedIsRightHandTracked     = rightWeaponTracked;
    m_sharedIsLeftHandTracked      = leftHandTracked;
    m_sharedAllowVanillaHudPeek    = m_lastInputOutput.peekFullHudHeld ||
                                     m_lastInputOutput.opticalScopeActive ||
                                     (activeViewMode == VRViewMode::Cinema);
    m_sharedIsPhysicalCrouching    = m_lastInputOutput.isPhysicalCrouching;
    m_sharedHide1pTorsoMesh        = cfg.hide1pTorsoMesh;
    m_sharedEnable1pArmIk          = cfg.enable1pArmIk;
    m_sharedRightHandStagePose     = rightWeaponPose;
    m_sharedLeftHandStagePose      = leftHandPose;
    m_sharedTurretAimStick         = m_lastShapedTurretStick;
    m_sharedStabilizeAimHeld       = m_lastInputOutput.stabilizeAimHeld;
    m_sharedOpticalScopeActive     = m_lastInputOutput.opticalScopeActive;
    m_sharedMountedLeftGripHeld    = m_lastInputOutput.mountedLeftGripHeld;
    m_sharedMountedRightGripHeld   = m_lastInputOutput.mountedRightGripHeld;
    m_sharedTripodTwoHandSmoothHz  = cfg.tripodTwoHandSmoothHz;
    m_sharedWorldPickupHoldActive  = (activeViewMode == VRViewMode::DirectHMD) && m_lastInputOutput.worldPickupHoldActive;
    m_sharedWorldPickupPreAlignHand = (activeViewMode == VRViewMode::DirectHMD) ? m_lastInputOutput.worldPickupPreAlignHand : 0;
    m_sharedUnlockEngineMultithreading = cfg.unlockEngineMultithreading;
    m_sharedReuseLeftEyeSunShadows     = cfg.reuseLeftEyeSunShadows;
    m_sharedOpticalScopeEyeMask        = (activeViewMode == VRViewMode::DirectHMD) ? m_lastInputOutput.infantryOpticalEyeMask : 0u;
    m_sharedOpticalScopeIsPeriscope    = (m_sharedOpticalScopeEyeMask == 3u);
    m_sharedOpticalScopeIsElevatedPeriscope = (m_sharedOpticalScopeEyeMask == 3u);
    m_sharedOpticalMagnification       = m_sharedOpticalMagnification; // updated alongside weaponState in UpdateInteraction

    if (m_lastInputOutput.foregrip.isTwoHandedGripping && rightWeaponTracked) {
        m_sharedHasTwoHandedPose = true;
        m_sharedTwoHandedStagePose.position    = rightWeaponPose.position;
        m_sharedTwoHandedStagePose.orientation = m_lastInputOutput.foregrip.twoHandedWeaponOrientation;
    } else {
        m_sharedHasTwoHandedPose = false;
    }

    if (posesValid && nextTickViews.size() >= 2) {
        m_sharedViews[0] = nextTickViews[0];
        m_sharedViews[1] = nextTickViews[1];
        m_sharedPosesValid = true;
    } else if (!m_sharedXrRunning) {
        m_sharedPosesValid = false;
    }
}

void VRGamePresenter::DispatchWeaponAndWallHaptics(
    const bf1::WeaponBridgeState& weaponState,
    VRViewMode activeViewMode,
    const VRConfig& cfg)
{
    if (!m_xrActions || cfg.hapticsStrength <= 0.001f) return;

    const bool twoHanded = m_lastInputOutput.foregrip.isTwoHandedGripping;
    const float strength = cfg.hapticsStrength;

    // 1. Trigger mapper interaction haptics (ForegripSnap, ForegripRelease, BodyZoneSelect)
    for (const auto kind : m_lastInputOutput.hapticEvents) {
        m_xrActions->TriggerWeaponHaptic(kind, twoHanded, strength);
    }

    // 2. Trigger barrel-wall collision haptic on rising edge
    const bool wallBump = weaponState.wallBumpHapticTriggered;
    if (wallBump && !m_prevWallBumpHaptic) {
        m_xrActions->TriggerWeaponHaptic(xr::WeaponHapticKind::WallBump, twoHanded, strength);
    }
    m_prevWallBumpHaptic = wallBump;

    // 3. Mounted weapon vs infantry weapon firing recoil & thermal overheat warning haptics
    if (weaponState.inMountedWeapon) {
        const bool shouldFireMounted =
            weaponState.firedShotThisTick ||
            (!weaponState.validWeapon && m_lastInputOutput.fireJustPressed && activeViewMode == VRViewMode::DirectHMD);
        if (shouldFireMounted) {
            const bool isHeavyCannon = weaponState.isMountedWeaponDamped && !weaponState.mountedUsesOverheat;
            const xr::WeaponHapticKind mountedKind = isHeavyCannon
                ? xr::WeaponHapticKind::MountedCannonShot
                : xr::WeaponHapticKind::MountedMgShot;
            m_xrActions->TriggerWeaponHaptic(mountedKind, twoHanded, strength);
        }

        // Throttled (~9 Hz) high-frequency thermal rattle when firing hot or overheated mounted MG
        const bool firingOrOverheated = m_lastInputOutput.fireHeld || weaponState.mountedIsOverheated;
        if (weaponState.mountedUsesOverheat && firingOrOverheated &&
            (weaponState.mountedOverheat >= 0.78f || weaponState.mountedIsOverheated))
        {
            LARGE_INTEGER nowQpc{};
            QueryPerformanceCounter(&nowQpc);
            double elapsedSec = 1.0;
            if (m_lastOverheatHapticQpc.QuadPart != 0 && m_qpcFreq.QuadPart != 0) {
                elapsedSec = static_cast<double>(nowQpc.QuadPart - m_lastOverheatHapticQpc.QuadPart) /
                             static_cast<double>(m_qpcFreq.QuadPart);
            }
            if (elapsedSec >= 0.11) {
                m_lastOverheatHapticQpc = nowQpc;
                m_xrActions->TriggerWeaponHaptic(xr::WeaponHapticKind::MountedMgOverheatWarning, twoHanded, strength);
            }
        }
        return;
    }

    // 3b. Infantry weapon-class-specific firing recoil haptics (deduplicated per actual shot)
    bool shouldFireWeaponHaptic = false;
    if (weaponState.validWeapon) {
        if (weaponState.activeWeaponPtr != m_lastHapticWeaponPtr) {
            m_lastHapticWeaponPtr = weaponState.activeWeaponPtr;
            m_lastHapticAmmoInMag = weaponState.ammoInMag;
        } else if (weaponState.ammoInMag < m_lastHapticAmmoInMag) {
            shouldFireWeaponHaptic = true;
            m_lastHapticAmmoInMag = weaponState.ammoInMag;
        } else {
            m_lastHapticAmmoInMag = weaponState.ammoInMag;
        }
        if (weaponState.firedShotThisTick && !shouldFireWeaponHaptic) {
            shouldFireWeaponHaptic = true;
        }
    } else if (m_lastInputOutput.fireJustPressed && activeViewMode == VRViewMode::DirectHMD) {
        // Fallback pulse when fire is pressed before soldier/weapon pointer is resolved
        shouldFireWeaponHaptic = true;
    }

    if (shouldFireWeaponHaptic) {
        const xr::WeaponHapticKind kind = MapWeaponClassToHapticKind(weaponState.weaponClass);
        m_xrActions->TriggerWeaponHaptic(kind, twoHanded, strength);
    }
}

void VRGamePresenter::DispatchDiscreteAction(
    input::GameplayAction action,
    bool nativeInputActive,
    uint32_t& ioNativeTriggerMask,
    const std::vector<XrView>& views,
    const bf1::WeaponBridgeState& weaponState,
    VRConfig& cfg)
{
    if (action == input::GameplayAction::None) return;

    m_lastTriggeredActionName = GameplayActionShortTag(action);

    if (action == input::GameplayAction::RecenterHmdAndStandingHeight) {
        PerformHmdRecenter(views, "vr_recenter_action");
        return;
    }
    if (action == input::GameplayAction::ToggleDebugHud) {
        cfg.showInHmdDebugPanel = !cfg.showInHmdDebugPanel;
        m_configStore.Update(cfg, false);
        bf1vr::Log(std::string("[VR DebugHUD] Toggled In-HMD Micro Debug Panel -> ") +
                   (cfg.showInHmdDebugPanel ? "ON" : "OFF"));
        return;
    }
    auto& xinput = input::VirtualXInputHook::Instance();
    auto& bridge = bf1::FrostbiteWeaponBridge::Instance();
    const bool xinputPolled = xinput.IsInstalled() && xinput.IsActivelyPolledByEngine();
    const bool ikbActive = bridge.IsInProcessKeyboardActive();

    const bool xrFocused = m_asyncXrPipelineActive
        ? m_xrSessionFocusedAtomic.load(std::memory_order_acquire)
        : (m_xrContext && m_xrContext->IsSessionFocused());
    auto allowWin32KeyDown = [&](bool reclaimFirst) -> bool {
        if (!xrFocused || !m_hWnd || !IsWindow(m_hWnd)) return false;
        if (reclaimFirst && GetForegroundWindow() != m_hWnd) {
            ReclaimGameWindowForeground(true);
        }
        return GetForegroundWindow() == m_hWnd;
    };

    // Wave 4.4: Single-Authority Discrete Routing (VirtualXInputHook + IKeyboard::vt[3] -> legacy ScanCode fallback)
    if (action == input::GameplayAction::PauseMenu) {
        if (xinputPolled) {
            xinput.QueueButtonPulse(input::kXInputBtnStart, 4, 0.075f);
        } else if (ikbActive) {
            bridge.QueueInProcessKeyPulse(bf1::IdkKey::Escape, 4, 0.075f);
        } else if (allowWin32KeyDown(true)) {
            m_scanCodeQueue.Enqueue(VK_ESCAPE);
        }
        return;
    }

    if (action == input::GameplayAction::JumpVault || action == input::GameplayAction::ToggleCrouch) {
        if (!nativeInputActive && !xinputPolled && !ikbActive && allowWin32KeyDown(false)) {
            const uint16_t vk = input::VRInputMapper::GetDefaultVirtualKey(action);
            if (vk != 0) m_scanCodeQueue.Enqueue(vk);
        }
        return;
    }

    // Wave 4.3 / 4.4: Reliable 0.65s disembark hold for BF1 tanks & stationary emplacements
    if (action == input::GameplayAction::ExitVehicle) {
        bridge.QueueNativeActionPulse(bf1::kNativeActInteract, 45);
        bridge.QueueNativeActionPulse(bf1::kNativeActExitVehicle, 45);
        if (xinputPolled) {
            xinput.QueueButtonPulse(input::kXInputBtnX, 12, 0.65f);
        }
        if (ikbActive) {
            bridge.QueueInProcessKeyPulse(bf1::IdkKey::E, 36, 0.65f);
        }
        if (!xinputPolled && !ikbActive && allowWin32KeyDown(false)) {
            m_scanCodeQueue.Enqueue('E', 54, 0.60f);
        }
        return;
    }

    // Wave 5.1 / 5.2: Single-Authority Idempotent Direct Slot Switch ('1' / '2' ONLY — zero toggle keys,
    // with anti-stuck alternation if the reported slot did not change since the previous A press on this exact seat!)
    if (action == input::GameplayAction::SwitchVehicleFireType) {
        int32_t nextSlot = 0;
        if (weaponState.mountedHasMultipleWeapons) {
            const bool stuckOnSameObservedSlot =
                (weaponState.mountedEntryPtr != 0) &&
                (weaponState.mountedEntryPtr == m_lastSwitchVehicleEntryPtr) &&
                (weaponState.mountedActiveWeaponSlot == m_lastSwitchObservedSlot);
            if (stuckOnSameObservedSlot) {
                nextSlot = (m_lastMountedSeatToggleSlot == 0) ? 1 : 0;
            } else {
                nextSlot = (weaponState.mountedActiveWeaponSlot == 0) ? 1 : 0;
            }
            m_lastSwitchVehicleEntryPtr = weaponState.mountedEntryPtr;
            m_lastSwitchObservedSlot = weaponState.mountedActiveWeaponSlot;
        } else {
            nextSlot = (m_lastMountedSeatToggleSlot == 0) ? 1 : 0;
            m_lastSwitchVehicleEntryPtr = weaponState.mountedEntryPtr;
            m_lastSwitchObservedSlot = -1;
        }
        m_lastMountedSeatToggleSlot = nextSlot;

        if (ikbActive) {
            bridge.QueueInProcessKeyPulse(nextSlot == 1 ? bf1::IdkKey::Num2 : bf1::IdkKey::Num1, 4, 0.075f);
        } else if (allowWin32KeyDown(false)) {
            const uint16_t targetVk = (nextSlot == 1) ? static_cast<uint16_t>('2') : static_cast<uint16_t>('1');
            m_scanCodeQueue.Enqueue(targetVk, 4, 0.075f);
        }
        return;
    }

    // Queue engine-native BorderInputNode 4-tick pulse bit (always fed to WeaponBridgeInput)
    const uint32_t nativeBit = MapGameplayActionToNativeBit(action);
    if (nativeBit != bf1::kNativeActNone) {
        ioNativeTriggerMask |= nativeBit;
    }

    // Wave 4 / 4.3 / 4.4: CycleVehicleSeat (Xbox A -> IKeyboard F2..F6,F1 -> ScanCode fallback) + HMD position snap
    if (action == input::GameplayAction::CycleVehicleSeat) {
        m_pendingSeatSwitchSnapPos = true;
        if (!views.empty()) {
            SnapStagePositionToHmdPreservingYaw(ComputeCenterHmdPose(views), "cycle_vehicle_seat");
        }
        if (xinputPolled) {
            xinput.QueueButtonPulse(input::kXInputBtnA, 4, 0.075f);
        } else if (ikbActive) {
            static constexpr uint8_t kSeatIdks[6] = {
                bf1::IdkKey::F2, bf1::IdkKey::F3, bf1::IdkKey::F4,
                bf1::IdkKey::F5, bf1::IdkKey::F6, bf1::IdkKey::F1
            };
            const uint8_t seatIdk = kSeatIdks[m_nextFallbackSeatIndex % 6u];
            m_nextFallbackSeatIndex = (m_nextFallbackSeatIndex + 1u) % 6u;
            bridge.QueueInProcessKeyPulse(seatIdk, 4, 0.075f);
        } else if (!nativeInputActive && allowWin32KeyDown(false)) {
            static constexpr uint16_t kSeatFKeys[6] = { VK_F2, VK_F3, VK_F4, VK_F5, VK_F6, VK_F1 };
            const uint16_t seatVk = kSeatFKeys[m_nextFallbackSeatIndex % 6u];
            m_nextFallbackSeatIndex = (m_nextFallbackSeatIndex + 1u) % 6u;
            m_scanCodeQueue.Enqueue(seatVk);
        }
        return;
    }

    // XInput-Primary Combat Actions (Single Authority: XInput -> IKeyboard::vt[3] -> ScanCode)
    auto dispatchXInputOrIdk = [&](uint16_t xBtn, uint32_t xPolls, float xDur, uint8_t idk, uint32_t kTicks, float kDur) {
        if (xinputPolled) {
            xinput.QueueButtonPulse(xBtn, xPolls, xDur);
        } else if (ikbActive) {
            bridge.QueueInProcessKeyPulse(idk, kTicks, kDur);
        } else if (!nativeInputActive && allowWin32KeyDown(false)) {
            const uint16_t vk = input::VRInputMapper::GetDefaultVirtualKey(action);
            if (vk != 0) m_scanCodeQueue.Enqueue(vk, kTicks, kDur);
        }
    };

    switch (action) {
    case input::GameplayAction::Reload:
        dispatchXInputOrIdk(input::kXInputBtnX, 4, 0.075f, bf1::IdkKey::R, 4, 0.075f);
        return;
    case input::GameplayAction::SpotTarget:
        dispatchXInputOrIdk(input::kXInputBtnRightShoulder, 4, 0.075f, bf1::IdkKey::Q, 4, 0.075f);
        return;
    case input::GameplayAction::EquipOrThrowGrenade:
        {
            std::lock_guard<std::mutex> lock(m_syncMutex);
            m_sharedPendingGrenadeQuickThrow = true;
        }
        dispatchXInputOrIdk(input::kXInputBtnLeftShoulder, 4, 0.075f, bf1::IdkKey::G, 4, 0.075f);
        return;
    case input::GameplayAction::MeleeAttack:
        dispatchXInputOrIdk(input::kXInputBtnRightThumb, 4, 0.075f, bf1::IdkKey::F, 4, 0.075f);
        return;
    case input::GameplayAction::EquipMeleeWeapon:
        dispatchXInputOrIdk(input::kXInputBtnRightThumb, 20, 0.50f, bf1::IdkKey::F, 25, 0.50f);
        return;
    default:
        break;
    }

    // Direct Non-Toggle Keyboard-Superior Actions (IKeyboard::vt[3] primary; ScanCode fallback only if !ikbActive)
    uint8_t directIdk = 0;
    switch (action) {
    case input::GameplayAction::SwitchPrimaryWeapon:    directIdk = bf1::IdkKey::Num1; break;
    case input::GameplayAction::SwitchSecondaryWeapon:  directIdk = bf1::IdkKey::Num2; break;
    case input::GameplayAction::EquipGadget1:           directIdk = bf1::IdkKey::Num3; break;
    case input::GameplayAction::EquipGadget2:           directIdk = bf1::IdkKey::Num4; break;
    case input::GameplayAction::ToggleGasMask:          directIdk = bf1::IdkKey::T;    break;
    case input::GameplayAction::ToggleFireMode:         directIdk = bf1::IdkKey::V;    break;
    case input::GameplayAction::ToggleProne:            directIdk = bf1::IdkKey::Z;    break;
    case input::GameplayAction::ToggleBigMap:           directIdk = bf1::IdkKey::M;    break;
    case input::GameplayAction::InteractOrEnterVehicle: directIdk = bf1::IdkKey::E;    break;
    default: break;
    }

    if (directIdk != 0) {
        const bool isGadgetSwitch =
            (action == input::GameplayAction::EquipGadget1 || action == input::GameplayAction::EquipGadget2);
        const uint32_t idkTicks = isGadgetSwitch ? 5u : 4u;
        const float idkDur = isGadgetSwitch ? 0.085f : 0.075f;
        if (ikbActive) {
            bridge.QueueInProcessKeyPulse(directIdk, idkTicks, idkDur);
        } else if (action == input::GameplayAction::EquipGadget1 && xinputPolled) {
            xinput.QueueButtonPulse(input::kXInputBtnDpadLeft, 5, 0.085f);
        } else if (action == input::GameplayAction::EquipGadget2 && xinputPolled) {
            xinput.QueueButtonPulse(input::kXInputBtnDpadRight, 5, 0.085f);
        } else if (action == input::GameplayAction::InteractOrEnterVehicle && xinputPolled) {
            xinput.QueueButtonPulse(input::kXInputBtnX, 6, 0.12f);
        } else if ((action == input::GameplayAction::ToggleBigMap || !nativeInputActive || nativeBit == bf1::kNativeActNone) &&
                   allowWin32KeyDown(false))
        {
            const uint16_t vk = input::VRInputMapper::GetDefaultVirtualKey(action);
            if (vk != 0) m_scanCodeQueue.Enqueue(vk);
        }
        return;
    }

    // Final safety fallback for any unhandled action
    if (!nativeInputActive && !xinputPolled && !ikbActive && allowWin32KeyDown(false)) {
        const uint16_t vk = input::VRInputMapper::GetDefaultVirtualKey(action);
        if (vk != 0) {
            m_scanCodeQueue.Enqueue(vk);
        }
    }
}

void VRGamePresenter::UpdateInteraction(
    const XMMATRIX& worldFromTracking,
    const std::vector<XrView>& views,
    float dtSeconds,
    const bf1::WeaponBridgeState& weaponState,
    VRViewMode activeViewMode,
    VRConfig& cfg)
{
    if (!m_xrActions) return;

    // Advance active 4-frame (>=65ms) ScanCode pulses on every frame
    m_scanCodeQueue.Tick(dtSeconds);

    if (m_xrContext && m_xrContext->ConsumeInteractionProfileChanged()) {
        m_xrActions->RefreshActiveInteractionProfiles();
    }

    const auto& rightAim   = m_xrActions->GetAimPose(xr::HandIndex::Right);
    const auto& rightGrip  = m_xrActions->GetGripPose(xr::HandIndex::Right);
    const auto& leftGrip   = m_xrActions->GetGripPose(xr::HandIndex::Left);
    const auto& rightInput = m_xrActions->GetInputState(xr::HandIndex::Right);
    const auto& leftInput  = m_xrActions->GetInputState(xr::HandIndex::Left);

    m_lastLiveButtonBits = ComputeLiveButtonBits(leftInput, rightInput);

    // L3 + R3 simultaneous press chord -> trigger instant blackbox capture bundle
    const bool l3r3Down = leftInput.thumbstickClick && rightInput.thumbstickClick;
    if (l3r3Down && !m_prevL3R3Chord) {
        m_telemetryServer.RequestBlackboxCapture("l3r3");
        if (cfg.hapticsStrength > 0.001f) {
            m_xrActions->TriggerWeaponHaptic(xr::WeaponHapticKind::BodyZoneSelect, true, cfg.hapticsStrength);
        }
    }
    m_prevL3R3Chord = l3r3Down;

    const XrPosef hmdPose = ComputeCenterHmdPose(views);

    // Build VRInputMapper frame input (Wave 2: passes AimPose + GripPose)
    input::VRInputFrameInput mapperIn{};
    mapperIn.deltaTimeSeconds = dtSeconds;
    mapperIn.hmdPose          = hmdPose;
    mapperIn.hmdPoseValid     = !views.empty();
    mapperIn.leftHandPose     = leftGrip;
    mapperIn.rightHandPose    = rightGrip;
    mapperIn.rightAimPose     = rightAim;
    mapperIn.leftInput        = leftInput;
    mapperIn.rightInput       = rightInput;

    // Transform vanilla weapon foregrip local offset into stage space using palm-centered BuildBaseRightWeaponPose
    // (matches rawRightWeaponPose 1:1 with zero 6-8 cm AimPose tracking-ring offset discrepancy)
    const bool rightGripValid = rightGrip.isActive && rightGrip.isPoseValid;
    const bool rightAimValid  = rightAim.isActive && rightAim.isPoseValid;
    if ((rightGripValid || rightAimValid) && weaponState.hasForegripAnchor) {
        const XrPosef ergPose = input::VRInputMapper::BuildBaseRightWeaponPose(rightGrip, rightAim, cfg);
        const XMMATRIX rightMat = math::PoseToMatrix(ergPose);
        const XMVECTOR localOff = XMVectorSet(
            weaponState.foregripOffsetLocal.x,
            weaponState.foregripOffsetLocal.y,
            weaponState.foregripOffsetLocal.z,
            1.0f);
        const XMVECTOR stageAnchor = XMVector4Transform(localOff, rightMat);
        mapperIn.foregripAnchorPos = math::XMToXrVector3(stageAnchor);
        mapperIn.hasForegripAnchor = true;
    }

    mapperIn.allowTwoHandedForegrip =
        (activeViewMode == VRViewMode::DirectHMD) &&
        ((m_activeCameraKind == bf1::ActiveCameraKind::InfantryFirstPerson && !weaponState.isOneHandedWeapon) ||
         (weaponState.inMountedWeapon && !weaponState.isMountedWeaponDamped));
    mapperIn.isOneHandedWeapon            = weaponState.isOneHandedWeapon;
    mapperIn.activeWeaponClass            = weaponState.rawWeaponClass;
    mapperIn.isFirearmEquipped            = weaponState.isFirearmWeapon;
    mapperIn.inMountedWeapon              = weaponState.inMountedWeapon;
    mapperIn.isMountedWeaponDamped        = weaponState.isMountedWeaponDamped;
    mapperIn.mountedWeaponHasOpticalScope = weaponState.mountedWeaponHasOpticalScope;

    // Detect physical iron-sight aiming using true palm-to-HMD distance (GripPose preferred, AimPose fallback)
    bool raisedToEye = false;
    if (rightGripValid || rightAimValid) {
        const XrVector3f& palmPos = rightGripValid ? rightGrip.pose.position : rightAim.pose.position;
        const float dx = palmPos.x - hmdPose.position.x;
        const float dy = palmPos.y - hmdPose.position.y;
        const float dz = palmPos.z - hmdPose.position.z;
        const float distSq = dx * dx + dy * dy + dz * dz;
        raisedToEye = (distSq < 0.36f * 0.36f) && (dy > -0.18f);
    }
    mapperIn.isIronSightAiming   = raisedToEye || (leftInput.trigger > 0.45f);
    mapperIn.inVehicleOrTurret   = (m_activeCameraKind == bf1::ActiveCameraKind::VehicleOrTurret3D) || weaponState.inMountedWeapon;
    mapperIn.inPauseMenu         = (activeViewMode == VRViewMode::Cinema);
    mapperIn.hasGameEyeHeight    = true;
    mapperIn.gameEyeHeightMeters = m_lastLiveLocalEyeHeight;
    mapperIn.hasMagnifiedRifleScope        = weaponState.hasMagnifiedRifleScope;
    mapperIn.isTrenchPeriscopeOrBinoculars = weaponState.isTrenchPeriscopeOrBinoculars;
    mapperIn.isElevatedTrenchPeriscope     = weaponState.isElevatedTrenchPeriscope;
    mapperIn.opticalMagnification          = weaponState.opticalMagnification;
    mapperIn.isWeaponReloading             = weaponState.isReloadingOrForcedAnim;
    if (views.size() >= 2) {
        mapperIn.hasStereoEyePoses = true;
        mapperIn.leftEyeStagePos   = views[0].pose.position;
        mapperIn.rightEyeStagePos  = views[1].pose.position;
    }

    m_lastInputOutput = m_inputMapper.Update(mapperIn, cfg);
    {
        std::lock_guard<std::mutex> lock(m_syncMutex);
        m_sharedOpticalMagnification = weaponState.opticalMagnification;
        m_sharedOpticalScopeIsElevatedPeriscope =
            weaponState.isElevatedTrenchPeriscope && (m_lastInputOutput.infantryOpticalEyeMask == 3u);
    }

    const bool xrFocused = (m_xrContext && m_xrContext->IsSessionFocused());
    auto& xinput = input::VirtualXInputHook::Instance();
    auto& bridge = bf1::FrostbiteWeaponBridge::Instance();
    const bool vrSessionRunning = m_xrActive && m_xrContext && m_xrContext->IsSessionRunning();
    const bool xinputPolled = xinput.IsInstalled() && xinput.IsActivelyPolledByEngine();
    const bool ikbActive = bridge.IsInProcessKeyboardActive();
    const bool nativeInputActive = bridge.IsNativeInputHookActive();

    // Left menu button -> PauseMenu (Single Authority: XInput START -> IKeyboard Escape -> Win32 VK_ESCAPE)
    bool menuBtn = leftInput.menuButton;
    if (menuBtn && !m_prevMenuButton && vrSessionRunning) {
        if (m_hWnd && IsWindow(m_hWnd) && GetForegroundWindow() != m_hWnd) {
            ReclaimGameWindowForeground(true);
        }
        if (xinputPolled) {
            xinput.QueueButtonPulse(input::kXInputBtnStart, 4, 0.075f);
        } else if (ikbActive) {
            bridge.QueueInProcessKeyPulse(bf1::IdkKey::Escape, 4, 0.075f);
        } else if (m_hWnd && IsWindow(m_hWnd) && GetForegroundWindow() == m_hWnd) {
            m_scanCodeQueue.Enqueue(VK_ESCAPE);
        }
    }
    m_prevMenuButton = menuBtn;

    // Snap Turn (DirectHMD 3D gameplay ONLY — never twist 3D yaw while navigating CinemaFlat menus!)
    if (activeViewMode == VRViewMode::DirectHMD && std::fabs(m_lastInputOutput.snapTurnDeltaRadians) > 1e-4f) {
        m_trackingOrigin.AddSnapTurn(m_lastInputOutput.snapTurnDeltaRadians);
        m_gameplaySnapTurnYaw += m_lastInputOutput.snapTurnDeltaRadians;
        while (m_gameplaySnapTurnYaw > DirectX::XM_PI)  m_gameplaySnapTurnYaw -= DirectX::XM_2PI;
        while (m_gameplaySnapTurnYaw < -DirectX::XM_PI) m_gameplaySnapTurnYaw += DirectX::XM_2PI;
    }

    uint32_t frameNativeTriggerMask = 0;

    // Consume remote test actions queued via Named Pipe (`bf1vr_probe.py action <name>`)
    const auto remoteActions = m_telemetryServer.ConsumeRemoteActions();
    for (const auto& ra : remoteActions) {
        if (ra.triggerFirePulse) {
            m_remoteFirePulseFrames = 4;
            m_lastTriggeredActionName = "FIRE";
        } else if (ra.action != input::GameplayAction::None) {
            DispatchDiscreteAction(ra.action, nativeInputActive, frameNativeTriggerMask, views, weaponState, cfg);
        }
    }
    if (m_remoteFirePulseFrames > 0) {
        --m_remoteFirePulseFrames;
    }

    // Handle ToggleDebugHud & Recenter in both Cinema and DirectHMD
    if (m_lastInputOutput.HasAction(input::GameplayAction::ToggleDebugHud)) {
        DispatchDiscreteAction(input::GameplayAction::ToggleDebugHud, nativeInputActive, frameNativeTriggerMask, views, weaponState, cfg);
    }
    if (m_lastInputOutput.HasAction(input::GameplayAction::RecenterHmdAndStandingHeight)) {
        PerformHmdRecenter(views, "vr_recenter_action");
        m_lastTriggeredActionName = "REC";
    }

    if (activeViewMode == VRViewMode::Cinema) {
        ReleaseHeldGameplayInputs();
        {
            std::lock_guard<std::mutex> lock(m_syncMutex);
            m_sharedNativeInput = bf1::NativeActionInput{};
            m_sharedPendingNativeTriggerMask = 0;
            m_sharedPendingGrenadeQuickThrow = false;
            m_sharedWorldPickupHoldActive = false;
            m_sharedWorldPickupPreAlignHand = 0;
            m_sharedOpticalScopeEyeMask = 0;
        }
        m_hasSmoothedScopeCenter[0] = false;
        m_hasSmoothedScopeCenter[1] = false;
        m_smoothedScopeCenterTan[0] = XMFLOAT2(0.0f, 0.0f);
        m_smoothedScopeCenterTan[1] = XMFLOAT2(0.0f, 0.0f);

        // Wave 8 / 10: On the very first frame entering CinemaFlat, latch held states so combat inputs
        // (e.g. holding fire/grip/stick right as the soldier dies into Deploy Screen) never misfire in UI.
        if (!m_wasInCinemaMode) {
            m_wasInCinemaMode = true;
            m_cinemaTriggerWaitRelease = (rightInput.trigger > 0.35f);
            m_hasCinemaAnchoredLaserUv = false;
            m_cinemaMinClickHoldFrames = 0;
            m_cinemaStickDir = input::ClassifyDominantCardinalStick(
                leftInput.thumbstick.x, leftInput.thumbstick.y, 0, 0.55f, 0.35f);
            m_cinemaStickRepeatTimerSec = 0.45f;
            m_cinemaTabStickDir = (std::fabs(rightInput.thumbstick.x) > 0.55f)
                ? ((rightInput.thumbstick.x > 0.0f) ? 1 : -1)
                : 0;
            m_cinemaWheelAccum = 0.0f;
            m_prevCinemaWheelActive = false;
            m_prevCinemaLeftGrip = (leftInput.grip >= 0.60f);
            m_prevCinemaRightGrip = (rightInput.grip >= 0.60f);
            m_prevCinemaLeftX = leftInput.primaryButton;
            m_cinemaLeftXHoldSec = 0.0f;
            m_cinemaLeftXSuppressed = leftInput.primaryButton;
            m_prevAButton = rightInput.primaryButton;
            m_prevBButton = rightInput.secondaryButton;
        }

        // Wave 5.1 / 8: Smooth lazy-follow Cinema screen pose in OpenXR Stage space (updated before 1:1 laser raycast!)
        (void)worldFromTracking;
        UpdateCinemaLazyFollowPose(views, dtSeconds, cfg);
        const XMMATRIX cinemaScreenToStage = GetCinemaScreenToStageMatrix();
        XMVECTOR detCinema{};
        const XMMATRIX stageToCinemaScreen = XMMatrixInverse(&detCinema, cinemaScreenToStage);

        auto sendMouseLeftButton = [](bool down, bool withHoverWakeNudge) {
            if (down && withHoverWakeNudge) {
                INPUT seq[2]{};
                seq[0].type = INPUT_MOUSE;
                seq[0].mi.dwFlags = MOUSEEVENTF_MOVE;
                seq[0].mi.dx = 1;
                seq[0].mi.dy = 0;
                seq[1].type = INPUT_MOUSE;
                seq[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
                SendInput(2, seq, sizeof(INPUT));
            } else {
                INPUT ev{};
                ev.type = INPUT_MOUSE;
                ev.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
                SendInput(1, &ev, sizeof(INPUT));
            }
        };

        if (m_cinemaMinClickHoldFrames > 0) {
            --m_cinemaMinClickHoldFrames;
        }

        // Wave 8 / 10: Right-Hand Laser Pointer -> 1:1 work-area-fitted window pixel mapping, anti-jitter focus guard & drag click
        m_laserHit = false;
        const bool laserPoseValid = rightAimValid || rightGripValid;
        if (laserPoseValid) {
            const XrPosef laserPose = rightAimValid ? rightAim.pose : rightGrip.pose;
            const XMMATRIX stageAim = math::PoseToMatrix(laserPose);

            const XMVECTOR rayOrigStage = XMVector4Transform(XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f), stageAim);
            const XMVECTOR rayDirStage  = XMVector3Normalize(XMVector4Transform(XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f), stageAim));

            XMStoreFloat3(&m_laserOrigin, rayOrigStage);
            XMStoreFloat3(&m_laserDir, rayDirStage);

            const XMVECTOR rayOrigLocalV = XMVector4Transform(rayOrigStage, stageToCinemaScreen);
            const XMVECTOR rayDirLocalV  = XMVector3Normalize(XMVector4Transform(XMVectorSetW(rayDirStage, 0.0f), stageToCinemaScreen));
            XMFLOAT3 origLocal{}, dirLocal{};
            XMStoreFloat3(&origLocal, rayOrigLocalV);
            XMStoreFloat3(&dirLocal, rayDirLocalV);

            if (m_cinemaHalfW > 1e-4f && m_cinemaHalfH > 1e-4f && dirLocal.z < -1e-4f) {
                const float t = (-2.50f - origLocal.z) / dirLocal.z;
                if (t > 0.05f) {
                    const float hx = origLocal.x + t * dirLocal.x;
                    const float hy = origLocal.y + t * dirLocal.y;
                    const float rawU = (hx + m_cinemaHalfW) / (2.0f * m_cinemaHalfW);
                    const float rawV = (m_cinemaHalfH - hy) / (2.0f * m_cinemaHalfH);

                    if (rawU >= -0.04f && rawU <= 1.04f && rawV >= -0.04f && rawV <= 1.04f) {
                        const float u = std::clamp(rawU, 0.0f, 1.0f);
                        const float v = std::clamp(rawV, 0.0f, 1.0f);
                        const float clampedHx = -m_cinemaHalfW + u * (2.0f * m_cinemaHalfW);
                        const float clampedHy =  m_cinemaHalfH - v * (2.0f * m_cinemaHalfH);

                        m_laserHit = true;
                        m_laserUV.x = u;
                        m_laserUV.y = v;
                        const XMVECTOR hitStage = XMVector4Transform(
                            XMVectorSet(clampedHx, clampedHy, -2.494f, 1.0f),
                            cinemaScreenToStage);
                        XMStoreFloat3(&m_laserHitPoint, hitStage);
                    }
                }
            }

            if (m_cinemaTriggerWaitRelease && rightInput.trigger <= 0.35f) {
                m_cinemaTriggerWaitRelease = false;
            }
            const bool triggerDown = m_cinemaTriggerWaitRelease
                ? false
                : input::UpdateAnalogHysteresis(m_prevTriggerDown, rightInput.trigger, 0.55f, 0.35f);

            RECT rawClientScreenRc{};
            RECT visibleClientScreenRc{};
            POINT clientCenter{};
            const bool hasValidWindowRect =
                vrSessionRunning && GetRawAndVisibleClientScreenRect(rawClientScreenRc, visibleClientScreenRc, clientCenter);

            if (m_laserHit && hasValidWindowRect) {
                const input::ScreenPixelPoint rawPt = input::ProjectUvToClampedWindowPixel(
                    m_laserUV.x, m_laserUV.y,
                    rawClientScreenRc.left, rawClientScreenRc.top,
                    rawClientScreenRc.right, rawClientScreenRc.bottom,
                    2);
                const LONG clampedX = std::clamp<LONG>(rawPt.x, visibleClientScreenRc.left + 2, visibleClientScreenRc.right - 2);
                const LONG clampedY = std::clamp<LONG>(rawPt.y, visibleClientScreenRc.top  + 2, visibleClientScreenRc.bottom - 2);

                if (triggerDown && !m_prevTriggerDown) {
                    if (GetForegroundWindow() != m_hWnd) {
                        ReclaimGameWindowForeground(true);
                    }
                    if (GetForegroundWindow() == m_hWnd) {
                        SetCursorPos(clampedX, clampedY);
                        sendMouseLeftButton(true, true);
                        SetCursorPos(clampedX, clampedY);
                        m_prevTriggerDown = true;
                        m_cinemaMinClickHoldFrames = 2;
                        m_cinemaAnchoredLaserUv = m_laserUV;
                        m_hasCinemaAnchoredLaserUv = true;
                    }
                } else if (!triggerDown && m_prevTriggerDown && m_cinemaMinClickHoldFrames == 0) {
                    if (GetForegroundWindow() == m_hWnd) {
                        SetCursorPos(clampedX, clampedY);
                    }
                    sendMouseLeftButton(false, false);
                    m_prevTriggerDown = false;
                    m_cinemaAnchoredLaserUv = m_laserUV;
                    m_hasCinemaAnchoredLaserUv = true;
                } else if (m_prevTriggerDown) {
                    if (GetForegroundWindow() == m_hWnd) {
                        // Dragging scrollbar / deploy map while trigger stays held (with tiny 0.0012 UV jitter filter)
                        if (input::ShouldUpdateLaserMouseCursor(
                                m_hasCinemaAnchoredLaserUv,
                                m_cinemaAnchoredLaserUv.x, m_cinemaAnchoredLaserUv.y,
                                m_laserUV.x, m_laserUV.y, false, 0.0012f))
                        {
                            SetCursorPos(clampedX, clampedY);
                            m_cinemaAnchoredLaserUv = m_laserUV;
                            m_hasCinemaAnchoredLaserUv = true;
                        }
                    } else if (m_cinemaMinClickHoldFrames == 0) {
                        sendMouseLeftButton(false, false);
                        m_prevTriggerDown = false;
                    }
                } else if (GetForegroundWindow() == m_hWnd) {
                    if (!m_hasCinemaAnchoredLaserUv) {
                        // Anchor silently on entry / after button press so stationary hand tremor never steals gamepad UI focus!
                        m_cinemaAnchoredLaserUv = m_laserUV;
                        m_hasCinemaAnchoredLaserUv = true;
                    } else if (input::ShouldUpdateLaserMouseCursor(
                                   true,
                                   m_cinemaAnchoredLaserUv.x, m_cinemaAnchoredLaserUv.y,
                                   m_laserUV.x, m_laserUV.y, false, 0.0038f))
                    {
                        SetCursorPos(clampedX, clampedY);
                        m_cinemaAnchoredLaserUv = m_laserUV;
                    }
                }
            } else if (m_prevTriggerDown && m_cinemaMinClickHoldFrames == 0) {
                if (!triggerDown || !vrSessionRunning || !m_hWnd || !IsWindow(m_hWnd) || GetForegroundWindow() != m_hWnd) {
                    sendMouseLeftButton(false, false);
                    m_prevTriggerDown = false;
                }
            }
        } else if (m_prevTriggerDown && m_cinemaMinClickHoldFrames == 0) {
            sendMouseLeftButton(false, false);
            m_prevTriggerDown = false;
        }

        // Wave 8 / 10: Right Thumbstick in CinemaFlat -> Vertical = Wheel Scroll, Horizontal = LB/RB Tab & Class Switch
        const float rCinemaX = rightInput.thumbstick.x;
        const float rCinemaY = rightInput.thumbstick.y;
        const bool canScrollWindow =
            vrSessionRunning && m_hWnd && IsWindow(m_hWnd) && !IsIconic(m_hWnd) && (GetForegroundWindow() == m_hWnd);
        if (canScrollWindow && std::fabs(rCinemaY) > 0.32f && std::fabs(rCinemaY) >= std::fabs(rCinemaX)) {
            const float sign = (rCinemaY > 0.0f) ? 1.0f : -1.0f;
            const float mag = std::clamp((std::fabs(rCinemaY) - 0.32f) / 0.68f, 0.0f, 1.0f);
            const float dtClamped = std::clamp(dtSeconds, 0.001f, 0.1f);
            const float notchesPerSec = 3.0f + 13.0f * mag * mag;

            if (!m_prevCinemaWheelActive || (m_cinemaWheelAccum * sign < 0.0f)) {
                m_cinemaWheelAccum = 0.85f * sign;
            }
            m_prevCinemaWheelActive = true;
            m_cinemaWheelAccum += sign * notchesPerSec * dtClamped;

            const int rawNotches = static_cast<int>(std::trunc(m_cinemaWheelAccum));
            if (rawNotches != 0) {
                m_cinemaWheelAccum -= static_cast<float>(rawNotches);
                const int clampedNotches = std::clamp(rawNotches, -4, 4);
                INPUT wheelInput{};
                wheelInput.type = INPUT_MOUSE;
                wheelInput.mi.dwFlags = MOUSEEVENTF_WHEEL;
                wheelInput.mi.mouseData = static_cast<DWORD>(clampedNotches * WHEEL_DELTA);
                SendInput(1, &wheelInput, sizeof(INPUT));
            }
        } else {
            m_cinemaWheelAccum = 0.0f;
            m_prevCinemaWheelActive = false;
        }

        // 菜单与多人部署界面导航（Wave 10：模拟轴严格清零防底噪锁死手柄模式 & 防双步跳格；左右握持键取消翻页防误触）
        input::VirtualGamepadFrameState cinemaPad{};
        cinemaPad.enabled = vrSessionRunning;
        cinemaPad.thumbLX = 0.0f;
        cinemaPad.thumbLY = 0.0f;
        cinemaPad.thumbRX = 0.0f;
        cinemaPad.thumbRY = 0.0f;
        cinemaPad.leftTrigger  = 0.0f;
        cinemaPad.rightTrigger = 0.0f;

        auto ensureCinemaWindowFocus = [&]() {
            if (vrSessionRunning && m_hWnd && IsWindow(m_hWnd) && !IsIconic(m_hWnd) && GetForegroundWindow() != m_hWnd) {
                ReclaimGameWindowForeground(true);
            }
        };

        auto enqueueCinemaKey = [&](uint16_t vk) {
            if (!vrSessionRunning || !m_hWnd || !IsWindow(m_hWnd)) return;
            ensureCinemaWindowFocus();
            if (GetForegroundWindow() == m_hWnd) {
                m_scanCodeQueue.Enqueue(vk);
            }
        };

        auto emitCinemaDpadDir = [&](int dir) {
            if (dir == 0) return;
            ensureCinemaWindowFocus();
            m_hasCinemaAnchoredLaserUv = false;
            if (xinputPolled) {
                switch (dir) {
                case 1: xinput.QueueButtonPulse(input::kXInputBtnDpadUp,    4, 0.075f); break;
                case 2: xinput.QueueButtonPulse(input::kXInputBtnDpadDown,  4, 0.075f); break;
                case 3: xinput.QueueButtonPulse(input::kXInputBtnDpadLeft,  4, 0.075f); break;
                case 4: xinput.QueueButtonPulse(input::kXInputBtnDpadRight, 4, 0.075f); break;
                default: break;
                }
            } else {
                switch (dir) {
                case 1: enqueueCinemaKey(VK_UP);    break;
                case 2: enqueueCinemaKey(VK_DOWN);  break;
                case 3: enqueueCinemaKey(VK_LEFT);  break;
                case 4: enqueueCinemaKey(VK_RIGHT); break;
                default: break;
                }
            }
        };

        const int curStickDir = input::ClassifyDominantCardinalStick(
            leftInput.thumbstick.x, leftInput.thumbstick.y, m_cinemaStickDir, 0.55f, 0.35f);
        const float dtNav = std::clamp(dtSeconds, 0.001f, 0.1f);
        if (curStickDir == 0) {
            m_cinemaStickDir = 0;
            m_cinemaStickRepeatTimerSec = 0.0f;
        } else if (curStickDir != m_cinemaStickDir) {
            m_cinemaStickDir = curStickDir;
            m_cinemaStickRepeatTimerSec = 0.36f;
            emitCinemaDpadDir(curStickDir);
        } else {
            m_cinemaStickRepeatTimerSec -= dtNav;
            if (m_cinemaStickRepeatTimerSec <= 0.0f) {
                m_cinemaStickRepeatTimerSec = 0.17f;
                emitCinemaDpadDir(curStickDir);
            }
        }

        // Right Stick Horizontal -> LB / RB (Switch Top UI Tab / Soldier Class, replacing accidental Left/Right Grip)
        if (m_cinemaTabStickDir != 0) {
            if (std::fabs(rCinemaX) < 0.35f) {
                m_cinemaTabStickDir = 0;
            }
        } else if (std::fabs(rCinemaX) > 0.62f && std::fabs(rCinemaX) > std::fabs(rCinemaY) * 1.25f) {
            ensureCinemaWindowFocus();
            m_hasCinemaAnchoredLaserUv = false;
            if (rCinemaX < 0.0f) {
                m_cinemaTabStickDir = -1;
                if (xinputPolled)    xinput.QueueButtonPulse(input::kXInputBtnLeftShoulder, 4, 0.075f);
                else if (ikbActive)  bridge.QueueInProcessKeyPulse(bf1::IdkKey::Q, 4, 0.075f);
                else                 enqueueCinemaKey('Q');
            } else {
                m_cinemaTabStickDir = 1;
                if (xinputPolled)    xinput.QueueButtonPulse(input::kXInputBtnRightShoulder, 4, 0.075f);
                else if (ikbActive)  bridge.QueueInProcessKeyPulse(bf1::IdkKey::E, 4, 0.075f);
                else                 enqueueCinemaKey('E');
            }
        }

        if (rightInput.primaryButton && !m_prevAButton) {
            ensureCinemaWindowFocus();
            m_hasCinemaAnchoredLaserUv = false;
            if (xinputPolled)    xinput.QueueButtonPulse(input::kXInputBtnA, 4, 0.075f);
            else if (ikbActive)  bridge.QueueInProcessKeyPulse(bf1::IdkKey::Enter, 4, 0.075f);
            else                 enqueueCinemaKey(VK_RETURN);
        }
        if (rightInput.secondaryButton && !m_prevBButton) {
            ensureCinemaWindowFocus();
            m_hasCinemaAnchoredLaserUv = false;
            if (xinputPolled)    xinput.QueueButtonPulse(input::kXInputBtnB, 4, 0.075f);
            else if (ikbActive)  bridge.QueueInProcessKeyPulse(bf1::IdkKey::Escape, 4, 0.075f);
            else                 enqueueCinemaKey(VK_ESCAPE);
        }
        m_prevAButton = rightInput.primaryButton;
        m_prevBButton = rightInput.secondaryButton;

        // Wave 8 / 10: Left X short-press -> XInput X (Customize Loadout on Deploy Screen),
        // strictly suppressed whenever Left Grip is held for ToggleDebugHud chord!
        const bool leftXNow = leftInput.primaryButton;
        if (leftXNow && !m_prevCinemaLeftX) {
            m_cinemaLeftXHoldSec = 0.0f;
            m_cinemaLeftXSuppressed = (leftInput.grip > 0.55f);
        } else if (leftXNow) {
            m_cinemaLeftXHoldSec += std::clamp(dtSeconds, 0.0f, 0.1f);
            if (leftInput.grip > 0.55f) {
                m_cinemaLeftXSuppressed = true;
            }
        } else if (m_prevCinemaLeftX) {
            const bool debugHudToggled = m_lastInputOutput.HasAction(input::GameplayAction::ToggleDebugHud);
            if (!m_cinemaLeftXSuppressed && !debugHudToggled && m_cinemaLeftXHoldSec < 0.55f) {
                ensureCinemaWindowFocus();
                m_hasCinemaAnchoredLaserUv = false;
                if (xinputPolled) {
                    xinput.QueueButtonPulse(input::kXInputBtnX, 4, 0.075f);
                }
            }
            m_cinemaLeftXHoldSec = 0.0f;
            m_cinemaLeftXSuppressed = false;
        }
        m_prevCinemaLeftX = leftXNow;

        if (m_lastInputOutput.HasAction(input::GameplayAction::PauseMenu)) {
            ensureCinemaWindowFocus();
            m_hasCinemaAnchoredLaserUv = false;
            if (xinputPolled)    xinput.QueueButtonPulse(input::kXInputBtnStart, 4, 0.075f);
            else if (ikbActive)  bridge.QueueInProcessKeyPulse(bf1::IdkKey::Escape, 4, 0.075f);
            else                 enqueueCinemaKey(VK_ESCAPE);
        }

        m_lastShapedTurretStick = { 0.0f, 0.0f };
        bridge.SetXInputTurretAuthorityActive(false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::W, false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::S, false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::A, false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::D, false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::LeftShift, false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::Space, false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::LeftCtrl, false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::E, false);
        bridge.SetInProcessKeyHold(bf1::IdkKey::R, false);
        xinput.UpdateFrameState(cinemaPad, dtSeconds);
    } else {
        // DirectHMD 实机输入（Wave 4.4 / 5.1 / 8）：重置 Cinema 惰性跟随与激光/按钮边沿状态，防止部署进场瞬间残留点击或切页
        m_cinemaPoseInitialized = false;
        m_cinemaFollowLatched = false;
        ResetCinemaInteractionState(true);

        const bool fireWanted = m_lastInputOutput.fireHeld || (m_remoteFirePulseFrames > 0);
        const bool fireAllowed = fireWanted && !weaponState.barrelBlockedByWall;

        for (const auto action : m_lastInputOutput.triggeredActions) {
            if (action == input::GameplayAction::RecenterHmdAndStandingHeight ||
                action == input::GameplayAction::ToggleDebugHud ||
                action == input::GameplayAction::JumpVault ||
                action == input::GameplayAction::ToggleCrouch)
            {
                continue;
            }
            DispatchDiscreteAction(action, nativeInputActive, frameNativeTriggerMask, views, weaponState, cfg);
        }

        // Project HMD-facing left stick into live soldier body axes for infantry; keep raw seat-local
        // axes (with moveInBodySpace = true so BorderInputNode never re-rotates!) when mounted on
        // a stationary weapon / Field Gun carriage / vehicle gunner seat!
        float bodyMoveX = std::clamp(m_lastInputOutput.moveHmdLocal.x, -1.0f, 1.0f);
        float bodyMoveY = std::clamp(m_lastInputOutput.moveHmdLocal.y, -1.0f, 1.0f);
        bool moveInBodySpace = weaponState.inMountedWeapon;
        if (!weaponState.inMountedWeapon && weaponState.validSoldier && weaponState.hasBodyBasisXZ) {
            bf1::FrostbiteWeaponBridge::TransformHmdStickToSoldierBody(
                m_lastInputOutput.moveHmdLocal.x,
                m_lastInputOutput.moveHmdLocal.y,
                weaponState,
                bodyMoveX,
                bodyMoveY);
            moveInBodySpace = true;
        }

        // Build Virtual XInput Gamepad 0 continuous frame state
        input::VirtualGamepadFrameState pad{};
        pad.enabled = vrSessionRunning;

        const XrVector2f compMove = input::VRInputMapper::ApplyBf1GamepadAntiDeadzone(
            { bodyMoveX, bodyMoveY }, 0.225f);
        pad.thumbLX = compMove.x;
        pad.thumbLY = compMove.y;

        if (!weaponState.inMountedWeapon && (m_lastInputOutput.autoSprintHeld || m_lastInputOutput.sniperBreathHoldActive)) {
            pad.heldButtons |= input::kXInputBtnLeftThumb;
        }

        m_lastShapedTurretStick = { 0.0f, 0.0f };
        if (weaponState.inMountedWeapon && weaponState.isMountedWeaponDamped) {
            const XrVector2f shapedAim = input::VRInputMapper::ShapeDampedTurretStick(
                m_lastInputOutput.turretAimStick, cfg.turretStickSensitivity);
            m_lastShapedTurretStick = shapedAim;
            const XrVector2f compAim = input::VRInputMapper::ApplyBf1GamepadAntiDeadzone(shapedAim, 0.225f);
            pad.thumbRX = compAim.x;
            pad.thumbRY = compAim.y;
            bridge.SetXInputTurretAuthorityActive(xinputPolled);
        } else {
            bridge.SetXInputTurretAuthorityActive(false);
        }

        pad.rightTrigger = fireAllowed ? 1.0f : 0.0f;
        pad.leftTrigger  = m_lastInputOutput.engineSecondaryUseHeld ? 1.0f : 0.0f;
        if (!weaponState.inMountedWeapon && m_lastInputOutput.jumpVaultHeld) {
            pad.heldButtons |= input::kXInputBtnA;
        }

        // Crouch (LeftCtrl) via in-process IKeyboard::vt[3] (keeps physical crouch from ever triggering Xbox B prone!)
        bridge.SetInProcessKeyHold(
            bf1::IdkKey::LeftCtrl,
            !weaponState.inMountedWeapon && m_lastInputOutput.crouchHeld);

        // Wave 5.1: Dropped ground weapon pickup hold (Free Left Grip or Right Grip >= 0.25s in WorldPointing):
        // Hold Xbox X (handles BOTH ConceptReload weapon pickup AND ConceptInteract) + in-process E (and R if !xinputPolled)
        const bool pickupHold =
            !weaponState.inMountedWeapon &&
            (m_activeCameraKind == bf1::ActiveCameraKind::InfantryFirstPerson) &&
            m_lastInputOutput.worldPickupHoldActive;
        if (pickupHold) {
            pad.heldButtons |= input::kXInputBtnX;
            bridge.SetInProcessKeyHold(bf1::IdkKey::R, !xinputPolled && ikbActive);
            bridge.SetInProcessKeyHold(bf1::IdkKey::E, true);
        } else {
            bridge.SetInProcessKeyHold(bf1::IdkKey::R, false);
            bridge.SetInProcessKeyHold(bf1::IdkKey::E, false);
        }

        xinput.UpdateFrameState(pad, dtSeconds);

        // Publish continuous + discrete NativeActionInput to TID_Client every frame
        bf1::NativeActionInput nativeIn{};
        nativeIn.active = true;
        nativeIn.moveFB = bodyMoveY;
        nativeIn.moveLR = bodyMoveX;
        nativeIn.moveAlreadyInBodySpace = moveInBodySpace;
        nativeIn.fire   = fireAllowed;
        nativeIn.zoom   = m_lastInputOutput.engineSecondaryUseHeld;
        nativeIn.sprint = m_lastInputOutput.autoSprintHeld;
        nativeIn.crouch = m_lastInputOutput.crouchHeld;
        nativeIn.jump   = m_lastInputOutput.jumpVaultHeld;
        {
            std::lock_guard<std::mutex> lock(m_syncMutex);
            m_sharedNativeInput = nativeIn;
            m_sharedPendingNativeTriggerMask |= frameNativeTriggerMask;
        }

        if (nativeInputActive || xinputPolled) {
            // Native BorderInputNode or Virtual XInput handles continuous gameplay inputs;
            // keep legacy Win32 and IKeyboard movement fallback holds cleanly released!
            ReleaseHeldGameplayInputs();
            m_dampedMouseAccumX = 0.0f;
            m_dampedMouseAccumY = 0.0f;
            bridge.SetInProcessKeyHold(bf1::IdkKey::W, false);
            bridge.SetInProcessKeyHold(bf1::IdkKey::S, false);
            bridge.SetInProcessKeyHold(bf1::IdkKey::A, false);
            bridge.SetInProcessKeyHold(bf1::IdkKey::D, false);
            bridge.SetInProcessKeyHold(bf1::IdkKey::LeftShift, !weaponState.inMountedWeapon && m_lastInputOutput.sniperBreathHoldActive);
            bridge.SetInProcessKeyHold(bf1::IdkKey::Space, false);
        } else if (ikbActive) {
            // Fallback #1 (zero Win32 SendInput): in-process IKeyboard::vt[3] continuous holds
            ReleaseHeldGameplayInputs();
            m_dampedMouseAccumX = 0.0f;
            m_dampedMouseAccumY = 0.0f;
            const bool effMoveW = moveInBodySpace ? (bodyMoveY >  0.35f) : m_lastInputOutput.moveW;
            const bool effMoveS = moveInBodySpace ? (bodyMoveY < -0.35f) : m_lastInputOutput.moveS;
            const bool effMoveA = moveInBodySpace ? (bodyMoveX < -0.35f) : m_lastInputOutput.moveA;
            const bool effMoveD = moveInBodySpace ? (bodyMoveX >  0.35f) : m_lastInputOutput.moveD;
            bridge.SetInProcessKeyHold(bf1::IdkKey::W, effMoveW);
            bridge.SetInProcessKeyHold(bf1::IdkKey::S, effMoveS);
            bridge.SetInProcessKeyHold(bf1::IdkKey::A, effMoveA);
            bridge.SetInProcessKeyHold(bf1::IdkKey::D, effMoveD);
            bridge.SetInProcessKeyHold(
                bf1::IdkKey::LeftShift,
                !weaponState.inMountedWeapon && (m_lastInputOutput.autoSprintHeld || m_lastInputOutput.sniperBreathHoldActive));
            bridge.SetInProcessKeyHold(bf1::IdkKey::Space,     !weaponState.inMountedWeapon && m_lastInputOutput.jumpVaultHeld);
        } else {
            // Fallback #2 (ONLY if neither BorderInputNode nor XInput nor IKeyboard is active):
            // Strict Win32 Input Firewall: never emit synthetic keyboard/mouse downs unless
            // OpenXR is focused AND the BF1 window is the active foreground window.
            const bool canSendWin32Direct = xrFocused && m_hWnd && (GetForegroundWindow() == m_hWnd);
            if (!canSendWin32Direct) {
                ReleaseHeldGameplayInputs();
                m_dampedMouseAccumX = 0.0f;
                m_dampedMouseAccumY = 0.0f;
            } else {
                // Automatic fallback via SendInput(KEYEVENTF_SCANCODE) + center-locked mouse_event
                const bool effMoveW = moveInBodySpace ? (bodyMoveY >  0.35f) : m_lastInputOutput.moveW;
                const bool effMoveS = moveInBodySpace ? (bodyMoveY < -0.35f) : m_lastInputOutput.moveS;
                const bool effMoveA = moveInBodySpace ? (bodyMoveX < -0.35f) : m_lastInputOutput.moveA;
                const bool effMoveD = moveInBodySpace ? (bodyMoveX >  0.35f) : m_lastInputOutput.moveD;

                UpdateEdgeKey(effMoveW,                          m_gpMoveW,      'W');
                UpdateEdgeKey(effMoveS,                          m_gpMoveS,      'S');
                UpdateEdgeKey(effMoveA,                          m_gpMoveA,      'A');
                UpdateEdgeKey(effMoveD,                          m_gpMoveD,      'D');
                UpdateEdgeKey(m_lastInputOutput.autoSprintHeld,  m_gpSprintDown, VK_LSHIFT);
                UpdateEdgeKey(m_lastInputOutput.jumpVaultHeld,   m_gpJumpDown,   VK_SPACE);
                UpdateEdgeKey(m_lastInputOutput.crouchHeld,      m_gpCrouchDown, VK_LCONTROL);

                // Wave 4 / 4.2: Win32 relative mouse-delta fallback for physics-damped heavy turrets (Field Gun FK96 / Cannons)
                // Strictly gated on mountedMouseHookTicks == 0 so IMouse::vt[3] Shadow VTable #6 never gets duplicate deltas.
                if (weaponState.inMountedWeapon &&
                    weaponState.isMountedWeaponDamped &&
                    weaponState.mountedMouseHookTicks == 0)
                {
                    const float sx = m_lastInputOutput.turretAimStick.x;
                    const float sy = m_lastInputOutput.turretAimStick.y;
                    if (std::hypot(sx, sy) > 0.02f) {
                        constexpr float kDampedAimPixelsPerSec = 650.0f;
                        m_dampedMouseAccumX += sx * kDampedAimPixelsPerSec * dtSeconds;
                        m_dampedMouseAccumY += -sy * kDampedAimPixelsPerSec * dtSeconds;
                        const LONG dx = static_cast<LONG>(std::trunc(m_dampedMouseAccumX));
                        const LONG dy = static_cast<LONG>(std::trunc(m_dampedMouseAccumY));
                        if (dx != 0 || dy != 0) {
                            m_dampedMouseAccumX -= static_cast<float>(dx);
                            m_dampedMouseAccumY -= static_cast<float>(dy);
                            INPUT mi{};
                            mi.type = INPUT_MOUSE;
                            mi.mi.dx = dx;
                            mi.mi.dy = dy;
                            mi.mi.dwFlags = MOUSEEVENTF_MOVE;
                            SendInput(1, &mi, sizeof(INPUT));
                        }
                    } else {
                        m_dampedMouseAccumX = 0.0f;
                        m_dampedMouseAccumY = 0.0f;
                    }
                } else {
                    m_dampedMouseAccumX = 0.0f;
                    m_dampedMouseAccumY = 0.0f;
                }

                if (fireAllowed && !m_gpFireDown) {
                    RECT screenRc{};
                    POINT center{};
                    if (GetClientScreenRectAndCenter(screenRc, center)) {
                        SetCursorPos(center.x, center.y);
                        mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
                        m_gpFireDown = true;
                    }
                } else if (!fireAllowed && m_gpFireDown) {
                    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
                    m_gpFireDown = false;
                }

                const bool adsNow = m_lastInputOutput.engineSecondaryUseHeld;
                if (adsNow && !m_gpAdsDown) {
                    RECT screenRc{};
                    POINT center{};
                    if (GetClientScreenRectAndCenter(screenRc, center)) {
                        SetCursorPos(center.x, center.y);
                        mouse_event(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0);
                        m_gpAdsDown = true;
                    }
                } else if (!adsNow && m_gpAdsDown) {
                    mouse_event(MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0);
                    m_gpAdsDown = false;
                }
            }
        }

        DispatchWeaponAndWallHaptics(weaponState, activeViewMode, cfg);
    }
}

void VRGamePresenter::BuildControllerGeometry(
    std::vector<ColorVertex>& verts,
    const XMMATRIX& worldFromTracking,
    VRViewMode activeViewMode)
{
    verts.clear();
    if (!m_xrActions) return;

    const auto& leftGrip = m_xrActions->GetGripPose(xr::HandIndex::Left);
    if (leftGrip.isActive && leftGrip.isPoseValid) {
        XMMATRIX local = math::PoseToMatrix(leftGrip.pose);
        AddWireframeBox(verts, local * worldFromTracking, XMFLOAT3(0.06f, 0.05f, 0.12f), XMFLOAT4(0.1f, 0.7f, 1.0f, 1.0f));
    }

    const auto& rightGrip = m_xrActions->GetGripPose(xr::HandIndex::Right);
    const auto& rightAim  = m_xrActions->GetAimPose(xr::HandIndex::Right);
    const bool rightGripValid = rightGrip.isActive && rightGrip.isPoseValid;
    const bool rightAimValid  = rightAim.isActive && rightAim.isPoseValid;
    if (rightGripValid || rightAimValid) {
        const XrPosef rightPose = rightAimValid ? rightAim.pose : rightGrip.pose;
        XMMATRIX local = math::PoseToMatrix(rightPose);
        AddWireframeBox(verts, local * worldFromTracking, XMFLOAT3(0.055f, 0.045f, 0.11f), XMFLOAT4(0.85f, 0.85f, 0.85f, 1.0f));

        if (activeViewMode == VRViewMode::Cinema) {
            const XMFLOAT3 laserEnd = m_laserHit
                ? m_laserHitPoint
                : XMFLOAT3(
                      m_laserOrigin.x + m_laserDir.x * 3.0f,
                      m_laserOrigin.y + m_laserDir.y * 3.0f,
                      m_laserOrigin.z + m_laserDir.z * 3.0f);
            const XMFLOAT4 laserColor = m_laserHit
                ? (m_prevTriggerDown ? XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f) : XMFLOAT4(0.88f, 0.88f, 0.88f, 1.0f))
                : XMFLOAT4(0.45f, 0.45f, 0.45f, 1.0f);
            verts.push_back({ m_laserOrigin, laserColor });
            verts.push_back({ laserEnd, laserColor });

            if (m_laserHit) {
                // Wave 8: Minimalist dotless pure-white circular cursor ring on CinemaFlat
                // (paired with a thin dark contrast ring 1mm behind for visibility over snow/sky deploy maps)
                const XMMATRIX screenMat   = GetCinemaScreenToStageMatrix();
                const XMVECTOR screenRight = XMVector3Normalize(XMVectorSetW(screenMat.r[0], 0.0f));
                const XMVECTOR screenUp    = XMVector3Normalize(XMVectorSetW(screenMat.r[1], 0.0f));
                const XMVECTOR screenFwd   = XMVector3Normalize(XMVectorSetW(screenMat.r[2], 0.0f)); // +Z toward viewer
                const XMVECTOR hitV        = XMLoadFloat3(&m_laserHitPoint);

                const float ringRadius = m_prevTriggerDown ? 0.017f : 0.022f;
                const float outlineRadius = ringRadius + 0.0025f;
                const XMVECTOR backCenter = XMVectorSubtract(hitV, XMVectorScale(screenFwd, 0.001f));
                const XMFLOAT4 outlineCol(0.10f, 0.10f, 0.10f, 1.0f);
                const XMFLOAT4 ringCol(1.0f, 1.0f, 1.0f, 1.0f);

                constexpr int kRingSegs = 32;
                auto appendRing = [&](const XMVECTOR& center, float radius, const XMFLOAT4& col) {
                    for (int s = 0; s < kRingSegs; ++s) {
                        const float a0 = XM_2PI * static_cast<float>(s) / static_cast<float>(kRingSegs);
                        const float a1 = XM_2PI * static_cast<float>(s + 1) / static_cast<float>(kRingSegs);
                        const XMVECTOR v0 = XMVectorAdd(
                            center,
                            XMVectorAdd(
                                XMVectorScale(screenRight, std::cos(a0) * radius),
                                XMVectorScale(screenUp,    std::sin(a0) * radius)));
                        const XMVECTOR v1 = XMVectorAdd(
                            center,
                            XMVectorAdd(
                                XMVectorScale(screenRight, std::cos(a1) * radius),
                                XMVectorScale(screenUp,    std::sin(a1) * radius)));
                        XMFLOAT3 p0{}, p1{};
                        XMStoreFloat3(&p0, v0);
                        XMStoreFloat3(&p1, v1);
                        verts.push_back({ p0, col });
                        verts.push_back({ p1, col });
                    }
                };

                appendRing(backCenter, outlineRadius, outlineCol);
                appendRing(hitV, ringRadius, ringCol);
            }
        }
    }
}

void VRGamePresenter::RecordFrameTimingStats() {
    static LARGE_INTEGER s_freq = { 0 };
    static LARGE_INTEGER s_last = { 0 };
    static float s_hist[512] = { 0 };
    static uint32_t s_histCount = 0;
    static uint32_t s_histPos = 0;
    static float s_ema = 0.0f;
    static uint32_t s_reportCountdown = 256;
    static float s_windowMax = 0.0f;
    static uint64_t s_windowMaxFrame = 0;
    static uint32_t s_spikes = 0;

    if (s_freq.QuadPart == 0) QueryPerformanceFrequency(&s_freq);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);

    if (s_last.QuadPart != 0 && s_freq.QuadPart != 0) {
        float ms = static_cast<float>(
            static_cast<double>(now.QuadPart - s_last.QuadPart) * 1000.0 / static_cast<double>(s_freq.QuadPart));
        if (ms > 0.0f && ms < 5000.0f) {
            s_hist[s_histPos] = ms;
            s_histPos = (s_histPos + 1) % 512;
            if (s_histCount < 512) ++s_histCount;

            s_ema = (s_ema <= 0.0f) ? ms : (s_ema * 0.95f + ms * 0.05f);
            if (ms > s_windowMax) {
                s_windowMax = ms;
                s_windowMaxFrame = m_presentCount;
            }
            if (s_ema > 0.0f && ms > 20.0f && ms > s_ema * 2.5f) {
                ++s_spikes;
            }
        }
    }
    s_last = now;

    if (--s_reportCountdown == 0) {
        s_reportCountdown = 256;
        if (s_histCount > 1) {
            float sorted[512]{};
            std::memcpy(sorted, s_hist, sizeof(float) * s_histCount);
            std::sort(sorted, sorted + s_histCount);
            auto pct = [&](float p) {
                uint32_t idx = static_cast<uint32_t>(p * (s_histCount - 1));
                return sorted[idx];
            };

            std::stringstream pf;
            pf << std::fixed << std::setprecision(2)
               << "[Perf VRFrameStats] ticks=" << std::dec << s_histCount
               << " ema=" << s_ema << "ms"
               << " p50=" << pct(0.50f) << "ms"
               << " p95=" << pct(0.95f) << "ms"
               << " p99=" << pct(0.99f) << "ms"
               << " max=" << s_windowMax << "ms@" << s_windowMaxFrame
               << " spikes=" << s_spikes
               << " res=" << m_screenWidth << "x" << m_screenHeight;
            bf1vr::Log(pf.str());

            bf1::StereoPerfSubStageStats sub{};
            bf1::FrostbiteGameRendererHook::ConsumePerfSubStageStats(sub);
            double eye0CapSum = 0.0, dxWaitSum = 0.0, gpuPaceSum = 0.0, xrWaitSum = 0.0, xrSubmitSum = 0.0;
            uint32_t eye0CapTicks = 0, dxWaitTicks = 0, gpuPaceTicks = 0, xrWaitTicks = 0, xrSubmitTicks = 0;
            {
                std::lock_guard<std::mutex> perfLock(m_perfMutex);
                eye0CapSum    = m_perfEye0CapSumMs;        eye0CapTicks  = m_perfEye0CapTicks;
                dxWaitSum     = m_perfDxDispatchWaitSumMs; dxWaitTicks   = m_perfDxDispatchWaitTicks;
                gpuPaceSum    = m_perfGpuPaceWaitSumMs;    gpuPaceTicks  = m_perfGpuPaceWaitTicks;
                xrWaitSum     = m_perfXrWaitFrameSumMs;    xrWaitTicks   = m_perfXrWaitFrameTicks;
                xrSubmitSum   = m_perfXrSubmitEndSumMs;    xrSubmitTicks = m_perfXrSubmitEndTicks;
                m_perfEye0CapSumMs = 0.0;        m_perfEye0CapTicks = 0;
                m_perfDxDispatchWaitSumMs = 0.0; m_perfDxDispatchWaitTicks = 0;
                m_perfGpuPaceWaitSumMs = 0.0;    m_perfGpuPaceWaitTicks = 0;
                m_perfXrWaitFrameSumMs = 0.0;    m_perfXrWaitFrameTicks = 0;
                m_perfXrSubmitEndSumMs = 0.0;    m_perfXrSubmitEndTicks = 0;
            }
            const uint32_t subTicks = sub.stereoTicks;
            const double simGapAvg       = (sub.simGapTicks > 0) ? (sub.simGapSumMs / sub.simGapTicks) : 0.0;
            const double eye0PrepAvg     = (subTicks > 0)        ? (sub.eye0PrepSumMs / subTicks) : 0.0;
            const double eye0RenderAvg   = (subTicks > 0)        ? (sub.eye0RenderSumMs / subTicks) : 0.0;
            const double eye0SyncWaitAvg = (subTicks > 0)        ? (sub.eye0SyncWaitSumMs / subTicks) : 0.0;
            const double eye1PrepAvg     = (subTicks > 0)        ? (sub.eye1PrepSumMs / subTicks) : 0.0;
            const double eye1RenderAvg   = (subTicks > 0)        ? (sub.eye1RenderSumMs / subTicks) : 0.0;
            const double eye0CapAvg      = (eye0CapTicks > 0)    ? (eye0CapSum / eye0CapTicks) : 0.0;
            const double dxWaitAvg       = (dxWaitTicks > 0)     ? (dxWaitSum / dxWaitTicks) : 0.0;
            const double gpuPaceAvg      = (gpuPaceTicks > 0)    ? (gpuPaceSum / gpuPaceTicks) : 0.0;
            const double xrWaitAvg       = (xrWaitTicks > 0)     ? (xrWaitSum / xrWaitTicks) : 0.0;
            const double xrSubmitAvg     = (xrSubmitTicks > 0)   ? (xrSubmitSum / xrSubmitTicks) : 0.0;

            const uint32_t dxTid = static_cast<uint32_t>(GetCurrentThreadId());
            const bool sameThread = (!m_asyncXrPipelineActive) && (sub.renderTid != 0 && sub.renderTid == dxTid);
            const double eye0RenderNet = sameThread ? (std::max)(0.0, eye0RenderAvg - eye0CapAvg) : eye0RenderAvg;
            const double eye1RenderNet = sameThread ? (std::max)(0.0, eye1RenderAvg - (xrWaitAvg + xrSubmitAvg)) : eye1RenderAvg;
            const uint32_t reportedTicks = (subTicks > 0)
                ? subTicks
                : ((xrWaitTicks > 0) ? xrWaitTicks : s_histCount);

            std::stringstream subSs;
            subSs << std::fixed << std::setprecision(2)
                  << "[Perf SubStage] ticks=" << std::dec << reportedTicks
                  << " simGap=" << simGapAvg << "ms"
                  << " | eye0(prep=" << eye0PrepAvg << "ms"
                  << " renderNet=" << eye0RenderNet << "ms"
                  << " cap=" << eye0CapAvg << "ms"
                  << " syncWait=" << eye0SyncWaitAvg << "ms)"
                  << " | eye1(prep=" << eye1PrepAvg << "ms"
                  << " renderNet=" << eye1RenderNet << "ms)"
                  << " | xr(waitFrame=" << xrWaitAvg << "ms"
                  << " submitEnd=" << xrSubmitAvg << "ms)"
                  << " | renderTid=" << sub.renderTid
                  << " | dxDispatchWait=" << dxWaitAvg << "ms"
                  << " gpuPaceWait=" << gpuPaceAvg << "ms"
                  << " asyncXr=" << (m_asyncXrPipelineActive ? 1 : 0);
            bf1vr::Log(subSs.str());
        } else {
            std::lock_guard<std::mutex> perfLock(m_perfMutex);
            m_perfEye0CapSumMs = 0.0;        m_perfEye0CapTicks = 0;
            m_perfDxDispatchWaitSumMs = 0.0; m_perfDxDispatchWaitTicks = 0;
            m_perfGpuPaceWaitSumMs = 0.0;    m_perfGpuPaceWaitTicks = 0;
            m_perfXrWaitFrameSumMs = 0.0;    m_perfXrWaitFrameTicks = 0;
            m_perfXrSubmitEndSumMs = 0.0;    m_perfXrSubmitEndTicks = 0;
        }
        s_spikes = 0;
        s_windowMax = 0.0f;
    }
}

void VRGamePresenter::OnResizeBuffersPre() {
    DrainAsyncXrWorker();
    {
        std::lock_guard<std::mutex> lock(m_syncMutex);
        m_passQueue.clear();
    }
    for (auto& slot : m_asyncSlots) {
        slot = AsyncSharedEyeSlot{};
    }
    m_asyncWriteSlot = 0;
    m_capturedLeftSlot = 0;
    m_asyncSlotInUse = { false, false };
    m_copySRV_sRGB.Reset();
    m_copySRV.Reset();
    m_copyTexture.Reset();
    m_leftSRV_sRGB.Reset();
    m_leftSRV.Reset();
    m_leftTexture.Reset();
    m_rightSRV_sRGB.Reset();
    m_rightSRV.Reset();
    m_rightTexture.Reset();
    m_hasLeftEyeCapture = false;
    m_hasStereoEyeFrames = false;
    m_capturedLeftPairId = 0;
}

void VRGamePresenter::OnResizeBuffersPost(IDXGISwapChain* swapChain, UINT width, UINT height) {
    DXGI_FORMAT fmt = m_backBufferFormat;
    if (swapChain) {
        DXGI_SWAP_CHAIN_DESC scd{};
        if (SUCCEEDED(swapChain->GetDesc(&scd))) {
            if (scd.BufferDesc.Format != DXGI_FORMAT_UNKNOWN) {
                fmt = scd.BufferDesc.Format;
            }
            if (width == 0 || height == 0) {
                width = scd.BufferDesc.Width;
                height = scd.BufferDesc.Height;
            }
        }
    }
    CreateScreenResources(width, height, fmt);
}

void VRGamePresenter::CompositeAndSubmitOpenXRFrame(
    const XrFrameState& frameState,
    const std::vector<XrView>& views,
    bool viewsLocated,
    VRViewMode activeViewMode,
    bool useSeparateStereoTextures,
    const QueuedEnginePass& currentPass,
    const bf1::WeaponBridgeState& weaponState,
    float dtSeconds,
    ID3D11ShaderResourceView* copySrvUnorm,
    ID3D11ShaderResourceView* copySrvSrgb,
    ID3D11ShaderResourceView* leftSrvUnorm,
    ID3D11ShaderResourceView* leftSrvSrgb,
    ID3D11ShaderResourceView* rightSrvUnorm,
    ID3D11ShaderResourceView* rightSrvSrgb,
    const VRConfig& cfg)
{
    ID3D11DeviceContext* vrCtx = GetVrContext();
    if (!m_xrContext || !vrCtx) return;

    const bf1::EnginePassKind passKind = currentPass.kind;

    // Prepare 3D Diegetic HUD, 3D Hit-Depth Reticle, Comfort Vignette & Head-in-Wall Fade once per frame
    HudOverlayFrameData hudData{};
    hudData.deltaTimeSeconds           = dtSeconds;
    hudData.isDirectHmdMode            = (activeViewMode == VRViewMode::DirectHMD);
    hudData.isInfantryFirstPerson      = (currentPass.cameraKind == bf1::ActiveCameraKind::InfantryFirstPerson);
    hudData.enableDynamic3DReticle     = cfg.enableDynamic3DReticle;
    hudData.enableComfortVignette      = cfg.enableComfortVignette;
    hudData.comfortVignetteInnerRadius = cfg.comfortVignetteInnerRadius;
    hudData.comfortVignetteOuterRadius = cfg.comfortVignetteOuterRadius;
    hudData.comfortVignetteRequested   = currentPass.requiresComfortVignette;
    hudData.headWallFadeAlpha          = weaponState.headWallFadeAlpha;

    hudData.hmdStagePose = ComputeCenterHmdPose(views);
    if (m_xrActions) {
        const auto& lg = m_xrActions->GetGripPose(xr::HandIndex::Left);
        const auto& rg = m_xrActions->GetGripPose(xr::HandIndex::Right);
        hudData.leftHandTracked    = lg.isActive && lg.isPoseValid;
        hudData.leftHandStagePose  = lg.pose;
        hudData.rightHandTracked   = m_lastInputOutput.effectiveRightWeaponPoseValid || (rg.isActive && rg.isPoseValid);
        hudData.rightHandStagePose = m_lastInputOutput.effectiveRightWeaponPoseValid
            ? m_lastInputOutput.effectiveRightWeaponPose
            : rg.pose;

        if (hudData.rightHandTracked) {
            hudData.hasWeaponStagePose = true;
            hudData.weaponStagePose.position = hudData.rightHandStagePose.position;
            hudData.weaponStagePose.orientation = m_lastInputOutput.foregrip.isTwoHandedGripping
                ? m_lastInputOutput.foregrip.twoHandedWeaponOrientation
                : hudData.rightHandStagePose.orientation;

            // Wave 5: Evaluate iron-sight eye alignment from pre-recoil/pre-jitter controller weapon pose
            // so ADS recoil climb never causes the white circle reticle to pulse wide during sustained ADS fire!
            if (!weaponState.inMountedWeapon) {
                const XMMATRIX weapMat = math::PoseToMatrix(hudData.weaponStagePose);
                const XrVector3f weapFwd = math::XMToXrVector3(
                    XMVector3Normalize(XMVectorNegate(XMVectorSetW(weapMat.r[2], 0.0f))));
                const XrVector3f weapUp  = math::XMToXrVector3(
                    XMVector3Normalize(XMVectorSetW(weapMat.r[1], 0.0f)));
                hudData.ironSightEyeAlignment = input::VRInputMapper::ComputeIronSightEyeAlignment(
                    hudData.hmdStagePose, hudData.weaponStagePose.position, weapFwd, weapUp);
            }

            // Apply single-handed barrel jitter visually to the 3D reticle ray when firing one-handed long guns
            if (std::fabs(weaponState.appliedJitterPitchRad) > 1e-5f ||
                std::fabs(weaponState.appliedJitterYawRad) > 1e-5f)
            {
                XMVECTOR qBase = math::XrQuaternionToXM(hudData.weaponStagePose.orientation);
                XMVECTOR qJit  = XMQuaternionRotationRollPitchYaw(
                    weaponState.appliedJitterPitchRad,
                    weaponState.appliedJitterYawRad,
                    0.0f);
                hudData.weaponStagePose.orientation = math::XMToXrQuaternion(
                    XMQuaternionNormalize(XMQuaternionMultiply(qJit, qBase)));
            }
        }

        const auto& leftIn  = m_xrActions->GetInputState(xr::HandIndex::Left);
        const auto& rightIn = m_xrActions->GetInputState(xr::HandIndex::Right);
        hudData.leftStick  = leftIn.thumbstick;
        hudData.rightStick = rightIn.thumbstick;

        const std::string rightProf = m_xrActions->GetActiveInteractionProfile(xr::HandIndex::Right);
        const char* shortProf = ShortProfileTag(rightProf);
        const size_t profLen = (std::min)(std::strlen(shortProf), sizeof(hudData.xrProfileTag) - 1);
        std::memcpy(hudData.xrProfileTag, shortProf, profLen);
        hudData.xrProfileTag[profLen] = '\0';
    }

    hudData.showForegripProximityRing = m_lastInputOutput.foregrip.showProximityHintRing;
    hudData.foregripAnchorStagePos    = m_lastInputOutput.foregrip.foregripAnchorStagePos;

    hudData.validSoldier        = weaponState.validSoldier;
    hudData.validWeapon         = weaponState.validWeapon;
    hudData.health              = weaponState.health;
    hudData.maxHealth           = weaponState.maxHealth;
    hudData.ammoInMag           = weaponState.ammoInMag;
    hudData.ammoMagCapacity     = weaponState.ammoMagCapacity;
    hudData.ammoReserve         = weaponState.ammoReserve;
    hudData.isTwoHandedGripping = m_lastInputOutput.foregrip.isTwoHandedGripping;
    hudData.isOneHandedWeapon   = weaponState.isOneHandedWeapon;
    hudData.isFirearmWeapon     = weaponState.isFirearmWeapon;
    hudData.isReloading         = weaponState.isReloadingOrForcedAnim;
    hudData.isCrouching         = m_lastInputOutput.crouchHeld;
    hudData.isProne             = m_lastInputOutput.proneHeld;
    hudData.barrelBlockedByWall = weaponState.barrelBlockedByWall;
    hudData.hasReticleHit       = weaponState.hasReticleHit;
    hudData.reticleHitDistance  = weaponState.reticleHitDistance;
    hudData.activeBodyZone      = static_cast<uint8_t>(m_lastInputOutput.currentRightHandZone);

    const bool xinputPolledHud = input::VirtualXInputHook::Instance().IsInstalled() &&
                                 input::VirtualXInputHook::Instance().IsActivelyPolledByEngine();
    const bool ikbActiveHud = weaponState.inProcessKeyboardActive ||
                              bf1::FrostbiteWeaponBridge::Instance().IsInProcessKeyboardActive();

    hudData.showInHmdDebugPanel = cfg.showInHmdDebugPanel;
    hudData.xrFocused           = m_xrContext->IsSessionFocused();
    hudData.nativeInputActive   = xinputPolledHud || ikbActiveHud || weaponState.nativeBorderInputActive;
    hudData.armIkActive         = weaponState.armIkActive;
    hudData.torsoHiddenActive   = weaponState.torsoHiddenActive;
    hudData.rayCasterActive     = weaponState.rayCasterActive;
    hudData.liveButtonBits      = m_lastLiveButtonBits;
    const char* actSrc = m_lastTriggeredActionName.empty() ? "---" : m_lastTriggeredActionName.c_str();
    const size_t actLen = (std::min)(std::strlen(actSrc), sizeof(hudData.lastActionTag) - 1);
    std::memcpy(hudData.lastActionTag, actSrc, actLen);
    hudData.lastActionTag[actLen] = '\0';

    // Wave 4 / 4.4: Mounted weapon HUD, Fire-Type Badge, Circular Optical Scope Vignette & exact World -> Stage 3D mapping
    hudData.isMountedWeapon               = weaponState.inMountedWeapon;
    hudData.isMountedWeaponDamped         = weaponState.isMountedWeaponDamped;
    hudData.mountedUsesOverheat           = weaponState.mountedUsesOverheat;
    hudData.mountedOverheat               = weaponState.mountedOverheat;
    hudData.mountedIsOverheated           = weaponState.mountedIsOverheated;
    hudData.mountedWeaponVisible          = weaponState.mountedWeaponMeshVisible;
    hudData.mountedHasMultipleWeapons     = weaponState.mountedHasMultipleWeapons;
    {
        const size_t lblLen = (std::min)(std::strlen(weaponState.mountedFireTypeLabel), sizeof(hudData.mountedFireTypeLabel) - 1);
        std::memcpy(hudData.mountedFireTypeLabel, weaponState.mountedFireTypeLabel, lblLen);
        hudData.mountedFireTypeLabel[lblLen] = '\0';
    }
    hudData.opticalScopeVignetteRequested = weaponState.inMountedWeapon &&
                                            (weaponState.mountedOpticalScopeActive || m_lastInputOutput.opticalScopeActive);
    hudData.liveDispersionAngleRad        = weaponState.liveDispersionAngleRad;
    hudData.isMultiPelletShotgun          = weaponState.isMultiPelletShotgun;
    hudData.shotgunPelletConeRad          = weaponState.shotgunPelletConeRad;
    hudData.mountedHasRealOpticalMask     = weaponState.mountedHasRealOpticalMask;
    hudData.inDeployedMortar              = weaponState.inDeployedMortar;
    hudData.inMortarShellCamera           = weaponState.inMortarShellCamera;
    hudData.mortarIrisFadeAlpha           = weaponState.mortarBlinkFadeAlpha;
    hudData.opticalScopeEyeMask           = (activeViewMode == VRViewMode::DirectHMD) ? currentPass.opticalScopeEyeMask : 0u;
    hudData.opticalScopeIsPeriscope       = currentPass.opticalScopeIsPeriscope;
    hudData.opticalMagnification          = currentPass.opticalMagnification;

    bool hasMortarFloatingMap = false;
    XMMATRIX mortarMapToStage = XMMatrixIdentity();
    XMFLOAT4 mortarMapUvScaleOffset = ComputeMortarMapUvScaleOffset(1920u, 1080u);
    if (activeViewMode == VRViewMode::DirectHMD &&
        weaponState.inDeployedMortar &&
        !weaponState.inMortarShellCamera &&
        weaponState.hasMortar1pAnchor &&
        currentPass.hasStageToWorldMatrix &&
        m_mortarMapVB)
    {
        XMVECTOR detMap{};
        const XMMATRIX stageToWorldM = XMLoadFloat4x4(&currentPass.stageToWorldMatrix);
        const XMMATRIX worldToStageM = XMMatrixInverse(&detMap, stageToWorldM);
        if (std::fabs(XMVectorGetX(detMap)) > 1e-6f) {
            const XMFLOAT2 targetFwdXZ(
                -std::sin(weaponState.mortar1pBaseYawRad),
                -std::cos(weaponState.mortar1pBaseYawRad));
            if (!m_hasSmoothedMortarMapFwd) {
                m_smoothedMortarMapFwdXZ = targetFwdXZ;
                m_hasSmoothedMortarMapFwd = true;
            } else {
                const float alphaMap = 1.0f - std::exp(-12.0f * std::clamp(dtSeconds, 0.001f, 0.1f));
                m_smoothedMortarMapFwdXZ.x += (targetFwdXZ.x - m_smoothedMortarMapFwdXZ.x) * alphaMap;
                m_smoothedMortarMapFwdXZ.y += (targetFwdXZ.y - m_smoothedMortarMapFwdXZ.y) * alphaMap;
                const float sLen = std::sqrt(
                    m_smoothedMortarMapFwdXZ.x * m_smoothedMortarMapFwdXZ.x +
                    m_smoothedMortarMapFwdXZ.y * m_smoothedMortarMapFwdXZ.y);
                if (sLen > 1e-4f) {
                    m_smoothedMortarMapFwdXZ.x /= sLen;
                    m_smoothedMortarMapFwdXZ.y /= sLen;
                }
            }

            const XMFLOAT2 fwdXZ = m_smoothedMortarMapFwdXZ;
            const XMFLOAT3& eyeW = weaponState.mortar1pEyeWorldPos;

            // Wave 11.2: Low-left slanted side tactical map (+0.485m fwd, -0.285m left, -0.420m down -> ~36.8 deg downward pitch,
            // tilted upward 55 deg around local X toward the player's downward gaze, matching shell-impact viewing pitch)
            const XMMATRIX boardToWorld = ComputeMortarMapBoardToWorld(eyeW, fwdXZ);
            mortarMapToStage = boardToWorld * worldToStageM;

            // Anchor Mortar HE/SMOKE ammo & reload plaque cleanly outside & above the outer top brass edge of the map disc
            const XMVECTOR mortarHudLocal = XMVectorSet(0.0f, kMortarHudCardLocalOffsetY, kMortarHudCardLocalOffsetZ, 1.0f);
            XMStoreFloat3(&hudData.mortarHudAnchorStagePos, XMVector4Transform(mortarHudLocal, mortarMapToStage));
            hudData.hasMortarHudAnchor = true;

            // Pixel-exact aspect-independent circular BFUI (1920x1080 virtual canvas) minimap inner cutout
            mortarMapUvScaleOffset = ComputeMortarMapUvScaleOffset(m_screenWidth, m_screenHeight);
            hasMortarFloatingMap = true;
        }
    } else {
        m_hasSmoothedMortarMapFwd = false;
    }

    if (currentPass.hasStageToWorldMatrix &&
        (weaponState.inMountedWeapon || weaponState.validWeapon))
    {
        XMVECTOR det{};
        const XMMATRIX stageToWorld = XMLoadFloat4x4(&currentPass.stageToWorldMatrix);
        const XMMATRIX worldToStage = XMMatrixInverse(&det, stageToWorld);
        if (std::fabs(XMVectorGetX(det)) > 1e-6f) {
            if (weaponState.inMountedWeapon) {
                if (weaponState.hasMountedSightAnchor &&
                    std::isfinite(weaponState.mountedSightWorldPos.x) &&
                    std::isfinite(weaponState.mountedSightWorldPos.y) &&
                    std::isfinite(weaponState.mountedSightWorldPos.z))
                {
                    const XMVECTOR sightW = XMVectorSet(
                        weaponState.mountedSightWorldPos.x,
                        weaponState.mountedSightWorldPos.y,
                        weaponState.mountedSightWorldPos.z,
                        1.0f);
                    XMStoreFloat3(&hudData.mountedSightStagePos, XMVector4Transform(sightW, worldToStage));
                    hudData.hasMountedSightAnchor = true;
                }
                if (std::isfinite(weaponState.reticleWorldPoint.x) &&
                    std::isfinite(weaponState.reticleWorldPoint.y) &&
                    std::isfinite(weaponState.reticleWorldPoint.z))
                {
                    const XMVECTOR retW = XMVectorSet(
                        weaponState.reticleWorldPoint.x,
                        weaponState.reticleWorldPoint.y,
                        weaponState.reticleWorldPoint.z,
                        1.0f);
                    XMStoreFloat3(&hudData.mountedReticleStagePos, XMVector4Transform(retW, worldToStage));
                    hudData.hasMountedReticleStagePos = true;
                }
            } else if (weaponState.validWeapon &&
                       std::isfinite(weaponState.reticleWorldPoint.x) &&
                       std::isfinite(weaponState.reticleWorldPoint.y) &&
                       std::isfinite(weaponState.reticleWorldPoint.z))
            {
                // Wave 5: Transform recoil-adjusted Frostbite world reticle point back into OpenXR Stage space
                const XMVECTOR retW = XMVectorSet(
                    weaponState.reticleWorldPoint.x,
                    weaponState.reticleWorldPoint.y,
                    weaponState.reticleWorldPoint.z,
                    1.0f);
                XMStoreFloat3(&hudData.infantryReticleStagePos, XMVector4Transform(retW, worldToStage));
                hudData.hasInfantryReticleStagePos = true;
            }
        }
    }

    // Wave 11.1: Per-Eye Horizon Roll Lock + Large-Range Weapon/Gadget-Anchored Smooth Floating Eyepiece Center
    XMFLOAT4 eyeScopeTransforms[2]{
        XMFLOAT4(0.0f, 0.0f, 1.0f, 0.0f),
        XMFLOAT4(0.0f, 0.0f, 1.0f, 0.0f)
    };
    {
        bool hasWorldToStageOpt = false;
        XMMATRIX worldToStageOpt = XMMatrixIdentity();
        if (currentPass.hasOpticalCameraMatrices && currentPass.hasStageToWorldMatrix) {
            XMVECTOR detOpt{};
            const XMMATRIX stageToWorldOpt = XMLoadFloat4x4(&currentPass.stageToWorldMatrix);
            worldToStageOpt = XMMatrixInverse(&detOpt, stageToWorldOpt);
            hasWorldToStageOpt = (std::fabs(XMVectorGetX(detOpt)) > 1e-6f);
        }

        for (size_t i = 0; i < 2u; ++i) {
            const bool thisEyeScoped =
                (activeViewMode == VRViewMode::DirectHMD) &&
                viewsLocated &&
                (i < views.size()) &&
                ((currentPass.opticalScopeEyeMask & static_cast<uint8_t>(1u << i)) != 0u);
            if (!thisEyeScoped) {
                m_hasSmoothedScopeCenter[i] = false;
                m_smoothedScopeCenterTan[i] = XMFLOAT2(0.0f, 0.0f);
                hudData.eyepieceCenterTan[i] = XMFLOAT2(0.0f, 0.0f);
                hudData.eyepieceRollRad[i] = 0.0f;
                continue;
            }

            const XMMATRIX eyeMat   = math::PoseToMatrix(views[i].pose);
            const XMVECTOR eyeRight = XMVector3Normalize(XMVectorSetW(eyeMat.r[0], 0.0f));
            const XMVECTOR eyeUp    = XMVector3Normalize(XMVectorSetW(eyeMat.r[1], 0.0f));
            const XMVECTOR eyeFwd   = XMVectorNegate(XMVector3Normalize(XMVectorSetW(eyeMat.r[2], 0.0f)));
            const XMVECTOR eyePos   = XMVectorSetW(eyeMat.r[3], 0.0f);

            XMVECTOR optUp      = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
            XMVECTOR optFwd     = eyeFwd;
            XMVECTOR optLensPos = eyePos;
            if (hasWorldToStageOpt) {
                const XMMATRIX optStage = XMLoadFloat4x4(&currentPass.opticalCameraWorldMat[i]) * worldToStageOpt;
                const XMVECTOR candUp  = XMVectorSetW(optStage.r[1], 0.0f);
                const XMVECTOR candFwd = XMVectorNegate(XMVectorSetW(optStage.r[2], 0.0f));
                if (XMVectorGetX(XMVector3LengthSq(candUp)) > 1e-6f &&
                    XMVectorGetX(XMVector3LengthSq(candFwd)) > 1e-6f)
                {
                    optUp      = XMVector3Normalize(candUp);
                    optFwd     = XMVector3Normalize(candFwd);
                    optLensPos = XMVectorSetW(optStage.r[3], 0.0f);
                }
            }

            // Horizon Roll Lock: project horizon-leveled optical Up onto HMD eye (Right, Up) screen plane
            const float uX = XMVectorGetX(XMVector3Dot(optUp, eyeRight));
            const float uY = XMVectorGetX(XMVector3Dot(optUp, eyeUp));
            const float uLen = std::sqrt(uX * uX + uY * uY);
            const float cosRoll = (uLen > 1e-4f) ? (uY / uLen) : 1.0f;
            const float sinRoll = (uLen > 1e-4f) ? (uX / uLen) : 0.0f;
            const float rollRad = std::atan2(sinRoll, cosRoll);

            // Weapon/Gadget-Anchored Large-Range Smooth Floating Eyepiece Center:
            // Holding trigger while the rifle or periscope is lowered shifts the scope window down toward the bottom edge;
            // raising the weapon/periscope to eye height smoothly centers the scope window in front of the eyes.
            const XMVECTOR relPos    = XMVectorSubtract(optLensPos, eyePos);
            const XMVECTOR latOffset = XMVectorSubtract(
                relPos,
                XMVectorScale(optFwd, XMVectorGetX(XMVector3Dot(relPos, optFwd))));
            const float latScale     = currentPass.opticalScopeIsPeriscope ? 1.25f : 1.65f;
            XMVECTOR targetRay       = XMVectorAdd(optFwd, XMVectorScale(latOffset, latScale));
            targetRay = (XMVectorGetX(XMVector3LengthSq(targetRay)) > 1e-6f)
                ? XMVector3Normalize(targetRay)
                : eyeFwd;

            const float zFwd = (std::max)(XMVectorGetX(XMVector3Dot(targetRay, eyeFwd)), 0.22f);
            float rawTanX = XMVectorGetX(XMVector3Dot(targetRay, eyeRight)) / zFwd;
            float rawTanY = XMVectorGetX(XMVector3Dot(targetRay, eyeUp))    / zFwd;

            const float tL = std::tan(views[i].fov.angleLeft);
            const float tR = std::tan(views[i].fov.angleRight);
            const float tU = std::tan(views[i].fov.angleUp);
            const float tD = std::tan(views[i].fov.angleDown);
            const float tanEyeR = std::tan(std::clamp(
                currentPass.opticalEyepieceHalfAngleRad,
                kOpticalEyepieceMinHalfAngleRad,
                kOpticalEyepieceMaxHalfAngleRad));
            if (currentPass.opticalScopeIsPeriscope) {
                // Symmetric stereo-vergence-safe floating clamp for dual-tube periscope:
                // keeps both eyes strictly parallel while letting the binocular window drop toward the lower FOV edge
                // when trigger is held with hands lowered, and center cleanly when raised to eye height!
                const float symHalfX  = (std::min)(-tL, tR);
                const float symHalfY  = (std::min)(-tD, tU);
                const float maxFloatX = std::clamp(symHalfX - 0.22f * tanEyeR, 0.32f, 0.62f);
                const float maxFloatY = std::clamp(symHalfY - 0.14f * tanEyeR, 0.48f, 0.80f);
                rawTanX = std::clamp(rawTanX, -maxFloatX, maxFloatX);
                rawTanY = std::clamp(rawTanY, -maxFloatY, maxFloatY);
            } else {
                const float minX = tL + 0.14f * tanEyeR;
                const float maxX = tR - 0.14f * tanEyeR;
                const float minY = tD + 0.14f * tanEyeR;
                const float maxY = tU - 0.14f * tanEyeR;
                if (minX < maxX) rawTanX = std::clamp(rawTanX, minX, maxX);
                if (minY < maxY) rawTanY = std::clamp(rawTanY, minY, maxY);
            }
            if (!std::isfinite(rawTanX)) rawTanX = 0.0f;
            if (!std::isfinite(rawTanY)) rawTanY = 0.0f;

            if (!m_hasSmoothedScopeCenter[i]) {
                m_smoothedScopeCenterTan[i] = XMFLOAT2(rawTanX, rawTanY);
                m_hasSmoothedScopeCenter[i] = true;
            } else {
                const float alpha = 1.0f - std::exp(-22.0f * std::clamp(dtSeconds, 0.001f, 0.1f));
                m_smoothedScopeCenterTan[i].x += (rawTanX - m_smoothedScopeCenterTan[i].x) * alpha;
                m_smoothedScopeCenterTan[i].y += (rawTanY - m_smoothedScopeCenterTan[i].y) * alpha;
            }

            hudData.eyepieceCenterTan[i] = m_smoothedScopeCenterTan[i];
            hudData.eyepieceRollRad[i]   = rollRad;
            eyeScopeTransforms[i]        = XMFLOAT4(
                m_smoothedScopeCenterTan[i].x,
                m_smoothedScopeCenterTan[i].y,
                cosRoll,
                sinRoll);
        }
    }

    m_hudOverlay.BeginFrame(vrCtx, hudData);

    std::vector<ColorVertex> lineVerts;
    const XMMATRIX cinemaScreenToStage = GetCinemaScreenToStageMatrix();
    if (activeViewMode == VRViewMode::Cinema) {
        // Wave 5.1: Render controller wireframes & 3D laser directly in OpenXR Stage space to match lazy-follow Cinema screen 1:1
        BuildControllerGeometry(lineVerts, XMMatrixIdentity(), activeViewMode);
        if (!lineVerts.empty() && m_dynamicLinesVB) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(vrCtx->Map(m_dynamicLinesVB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                UINT count = (std::min)(static_cast<UINT>(lineVerts.size()), m_dynamicLinesCapacity);
                std::memcpy(mapped.pData, lineVerts.data(), sizeof(ColorVertex) * count);
                vrCtx->Unmap(m_dynamicLinesVB.Get(), 0);
            }
        }
    }

    std::vector<XrCompositionLayerProjectionView> projectionViews;
    if (frameState.shouldRender && viewsLocated) {
        projectionViews.resize(views.size());

        for (size_t i = 0; i < views.size(); ++i) {
            auto& eyeRes = m_xrContext->GetEyeResources(i);

            uint32_t imageIndex = 0;
            XrSwapchainImageAcquireInfo acq{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            xrAcquireSwapchainImage(eyeRes.swapchain, &acq, &imageIndex);

            XrSwapchainImageWaitInfo waitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
            waitInfo.timeout = XR_INFINITE_DURATION;
            xrWaitSwapchainImage(eyeRes.swapchain, &waitInfo);

            D3D11_VIEWPORT vp{};
            vp.Width = static_cast<float>(eyeRes.width);
            vp.Height = static_cast<float>(eyeRes.height);
            vp.MinDepth = 0.0f;
            vp.MaxDepth = 1.0f;
            vrCtx->RSSetViewports(1, &vp);

            ID3D11RenderTargetView* rtv = eyeRes.rtvList[imageIndex].Get();
            ID3D11DepthStencilView* dsv = eyeRes.dsv.Get();
            vrCtx->OMSetRenderTargets(1, &rtv, dsv);
            vrCtx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);

            const bool thisEyeScoped =
                (activeViewMode == VRViewMode::DirectHMD) &&
                (i < 2u) &&
                ((currentPass.opticalScopeEyeMask & static_cast<uint8_t>(1u << i)) != 0u);
            const float darkClear[4] = {
                thisEyeScoped ? 0.0f : 0.01f,
                thisEyeScoped ? 0.0f : 0.01f,
                thisEyeScoped ? 0.0f : 0.015f,
                1.0f
            };
            vrCtx->ClearRenderTargetView(rtv, darkClear);
            vrCtx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

            UINT stride = sizeof(ScreenVertex);
            UINT offset = 0;
            vrCtx->IASetInputLayout(m_layout.Get());
            vrCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            vrCtx->VSSetShader(m_vs.Get(), nullptr, 0);
            vrCtx->VSSetConstantBuffers(0, 1, m_constantBuffer.GetAddressOf());
            vrCtx->PSSetShader(m_ps.Get(), nullptr, 0);
            vrCtx->PSSetConstantBuffers(0, 1, m_constantBuffer.GetAddressOf());
            vrCtx->PSSetSamplers(0, 1, m_samplerState.GetAddressOf());
            vrCtx->RSSetState(m_rasterizerState.Get());
            vrCtx->OMSetDepthStencilState(m_depthStencilState.Get(), 0);

            ScreenConstantBufferData cbData{};
            cbData.uvScaleOffset = XMFLOAT4(1.0f, 1.0f, 0.0f, 0.0f);
            cbData.eyeFovTangents = XMFLOAT4(
                std::tan(views[i].fov.angleLeft),
                std::tan(views[i].fov.angleRight),
                std::tan(views[i].fov.angleUp),
                std::tan(views[i].fov.angleDown));
            cbData.scopeTransform = XMFLOAT4(0.0f, 0.0f, 1.0f, 0.0f);

            const bool useSrgbSrv = m_xrContext->IsSwapchainSRGB();
            ID3D11ShaderResourceView* copySrv  = (useSrgbSrv && copySrvSrgb)  ? copySrvSrgb  : copySrvUnorm;
            ID3D11ShaderResourceView* leftSrv  = (useSrgbSrv && leftSrvSrgb)  ? leftSrvSrgb  : leftSrvUnorm;
            ID3D11ShaderResourceView* rightSrv = (useSrgbSrv && rightSrvSrgb) ? rightSrvSrgb : rightSrvUnorm;

            if (activeViewMode == VRViewMode::DirectHMD) {
                cbData.modelViewProjection = XMMatrixIdentity();
                if (thisEyeScoped) {
                    const float tanEyepiece = std::tan(std::clamp(
                        currentPass.opticalEyepieceHalfAngleRad,
                        kOpticalEyepieceMinHalfAngleRad,
                        kOpticalEyepieceMaxHalfAngleRad));
                    cbData.uvScaleOffset = XMFLOAT4(1.0f, 1.0f, 0.0f, 0.0f);
                    cbData.borderControl = XMFLOAT4(
                        1.0f,
                        tanEyepiece,
                        currentPass.opticalScopeIsPeriscope ? 2.0f : 1.0f,
                        currentPass.opticalMagnification);
                    cbData.scopeTransform = eyeScopeTransforms[i];
                } else {
                    cbData.borderControl = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
                    if (passKind == bf1::EnginePassKind::StereoSplitSBS) {
                        cbData.uvScaleOffset = XMFLOAT4(0.5f, 1.0f, (i == 0) ? 0.0f : 0.5f, 0.0f);
                    } else if (passKind == bf1::EnginePassKind::StereoSplitTB) {
                        cbData.uvScaleOffset = XMFLOAT4(1.0f, 0.5f, 0.0f, (i == 0) ? 0.0f : 0.5f);
                    } else if (useSeparateStereoTextures) {
                        // 双遍同 Tick 真立体：按 OpenXR 物理非对称子视锥精确裁切，使左右眼 0 度光轴 100% 重合于无穷远平行视线
                        cbData.uvScaleOffset = math::ComputeAsymmetricSubfrustumUvScaleOffset(views[i].fov);
                    } else if (passKind == bf1::EnginePassKind::Mono6DoF && views.size() >= 2) {
                        XrFovf monoUnionFov{};
                        monoUnionFov.angleLeft  = (std::min)(views[0].fov.angleLeft,  views[1].fov.angleLeft);
                        monoUnionFov.angleRight = (std::max)(views[0].fov.angleRight, views[1].fov.angleRight);
                        monoUnionFov.angleUp    = (std::max)(views[0].fov.angleUp,    views[1].fov.angleUp);
                        monoUnionFov.angleDown  = (std::min)(views[0].fov.angleDown,  views[1].fov.angleDown);
                        cbData.uvScaleOffset = math::ComputeSubfrustumUvScaleOffset(
                            views[i].fov,
                            math::MakeSymmetricEnvelopeFov(monoUnionFov));
                    }
                }

                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(vrCtx->Map(m_constantBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    *reinterpret_cast<ScreenConstantBufferData*>(mapped.pData) = cbData;
                    vrCtx->Unmap(m_constantBuffer.Get(), 0);
                }

                ID3D11ShaderResourceView* eyeSrv = copySrv;
                if (useSeparateStereoTextures) {
                    eyeSrv = (i == 0) ? leftSrv : rightSrv;
                }

                vrCtx->IASetVertexBuffers(0, 1, m_fullscreenVB.GetAddressOf(), &stride, &offset);
                vrCtx->IASetIndexBuffer(m_fullscreenIB.Get(), DXGI_FORMAT_R16_UINT, 0);
                vrCtx->PSSetShaderResources(0, 1, &eyeSrv);
                vrCtx->DrawIndexed(6, 0, 0);

                // Wave 11: Render 3D Stage-Space Floating Mortar Tactical Map Board (samples Eye-0 leftSrv for BOTH eyes -> zero binocular disparity!)
                if (!thisEyeScoped && hasMortarFloatingMap) {
                    ID3D11ShaderResourceView* mapSrv = (leftSrv != nullptr) ? leftSrv : copySrv;
                    if (mapSrv != nullptr) {
                        const XMMATRIX stageFromEye = math::PoseToMatrix(views[i].pose);
                        XMVECTOR detEye{};
                        const XMMATRIX viewStage  = XMMatrixInverse(&detEye, stageFromEye);
                        const XMMATRIX projMatrix = math::CreateProjectionMatrixD3D11(views[i].fov, 0.05f, 500.0f, false);
                        const XMMATRIX vpStage    = viewStage * projMatrix;

                        ScreenConstantBufferData mapCb{};
                        mapCb.modelViewProjection = mortarMapToStage * vpStage;
                        mapCb.uvScaleOffset       = mortarMapUvScaleOffset;
                        mapCb.borderControl       = XMFLOAT4(2.0f, 0.0f, 0.0f, 0.0f);
                        mapCb.eyeFovTangents      = cbData.eyeFovTangents;
                        mapCb.scopeTransform      = XMFLOAT4(0.0f, 0.0f, 1.0f, 0.0f);
                        if (SUCCEEDED(vrCtx->Map(m_constantBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                            *reinterpret_cast<ScreenConstantBufferData*>(mapped.pData) = mapCb;
                            vrCtx->Unmap(m_constantBuffer.Get(), 0);
                        }
                        vrCtx->IASetVertexBuffers(0, 1, m_mortarMapVB.GetAddressOf(), &stride, &offset);
                        vrCtx->IASetIndexBuffer(m_screenIB.Get(), DXGI_FORMAT_R16_UINT, 0);
                        vrCtx->PSSetShaderResources(0, 1, &mapSrv);
                        vrCtx->DrawIndexed(6, 0, 0);
                    }
                }

                // Overlay 3D Diegetic HUD, 3D Hit-Depth Reticle, Comfort Vignette & Head-in-Wall / Mortar Blink Fade
                ID3D11ShaderResourceView* nullSrvPre = nullptr;
                vrCtx->PSSetShaderResources(0, 1, &nullSrvPre);
                m_hudOverlay.RenderForEye(vrCtx, i, views[i], hudData);
            } else {
                // Wave 5.1: Borderless lazy-follow Cinema screen rendered directly in OpenXR Stage space
                const XMMATRIX stageFromEye = math::PoseToMatrix(views[i].pose);
                XMVECTOR det{};
                const XMMATRIX viewStage  = XMMatrixInverse(&det, stageFromEye);
                const XMMATRIX projMatrix = math::CreateProjectionMatrixD3D11(views[i].fov, 0.05f, 500.0f, false);
                const XMMATRIX vpStage    = viewStage * projMatrix;

                cbData.modelViewProjection = cinemaScreenToStage * vpStage;
                cbData.borderControl = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f); // Borderless!

                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(vrCtx->Map(m_constantBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    *reinterpret_cast<ScreenConstantBufferData*>(mapped.pData) = cbData;
                    vrCtx->Unmap(m_constantBuffer.Get(), 0);
                }

                vrCtx->IASetVertexBuffers(0, 1, m_screenVB.GetAddressOf(), &stride, &offset);
                vrCtx->IASetIndexBuffer(m_screenIB.Get(), DXGI_FORMAT_R16_UINT, 0);
                vrCtx->PSSetShaderResources(0, 1, &copySrv);
                vrCtx->DrawIndexed(6, 0, 0);

                if (!lineVerts.empty() && m_dynamicLinesVB) {
                    ScreenConstantBufferData lineCb{};
                    lineCb.modelViewProjection = vpStage;
                    if (SUCCEEDED(vrCtx->Map(m_constantBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                        *reinterpret_cast<ScreenConstantBufferData*>(mapped.pData) = lineCb;
                        vrCtx->Unmap(m_constantBuffer.Get(), 0);
                    }

                    UINT lineStride = sizeof(ColorVertex);
                    vrCtx->IASetInputLayout(m_colorLayout.Get());
                    vrCtx->IASetVertexBuffers(0, 1, m_dynamicLinesVB.GetAddressOf(), &lineStride, &offset);
                    vrCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
                    vrCtx->VSSetShader(m_colorVS.Get(), nullptr, 0);
                    vrCtx->PSSetShader(m_colorPS.Get(), nullptr, 0);

                    UINT count = (std::min)(static_cast<UINT>(lineVerts.size()), m_dynamicLinesCapacity);
                    vrCtx->Draw(count, 0);
                }

                if (hudData.showInHmdDebugPanel) {
                    ID3D11ShaderResourceView* nullSrvCin = nullptr;
                    vrCtx->PSSetShaderResources(0, 1, &nullSrvCin);
                    m_hudOverlay.RenderForEye(vrCtx, i, views[i], hudData);
                }
            }

            ID3D11ShaderResourceView* nullSrv = nullptr;
            vrCtx->PSSetShaderResources(0, 1, &nullSrv);

            XrSwapchainImageReleaseInfo rel{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            xrReleaseSwapchainImage(eyeRes.swapchain, &rel);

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

    m_xrContext->EndFrame(frameState.predictedDisplayTime, projectionViews, frameState.shouldRender && viewsLocated);
    ++m_vrFrameCount;
    if (m_vrFrameCount == 1 || (m_vrFrameCount % 300 == 0)) {
        const char* modeTag = " [SingleBuffer]";
        if (passKind == bf1::EnginePassKind::StereoSplitSBS) {
            modeTag = " [TrueStereoDualEye-NativeSplitSBS]";
        } else if (passKind == bf1::EnginePassKind::StereoSplitTB) {
            modeTag = " [TrueStereoDualEye-NativeSplitTB]";
        } else if (useSeparateStereoTextures) {
            modeTag = currentPass.requiresComfortVignette
                ? " [TrueStereoDualEye+ComfortVignette]"
                : " [TrueStereoDualEye]";
        }
        bf1vr::Log("[VR Presenter] Submitted VR frame: " + std::to_string(m_vrFrameCount) + modeTag);
    }
}

void VRGamePresenter::StartAsyncXrWorker() {
    if (!m_asyncXrPipelineActive || m_asyncXrThread.joinable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_asyncMutex);
        m_asyncStopRequested = false;
        m_asyncPacketQueue.clear();
        m_asyncSlotInUse = { false, false };
        m_asyncInFlightCount = 0;
    }
    m_asyncXrThread = std::thread(&VRGamePresenter::AsyncXrWorkerLoop, this);
    bf1vr::Log("[VR AsyncXR] Spawned cross-core submission thread TID_XrSubmit (BF1VR_XrSubmit).");
}

void VRGamePresenter::DrainAsyncXrWorker() {
    if (!m_asyncXrThread.joinable()) {
        return;
    }
    std::unique_lock<std::mutex> lock(m_asyncMutex);
    m_asyncSlotFreeCv.wait(lock, [&]() {
        return (m_asyncPacketQueue.empty() && m_asyncInFlightCount == 0) || m_asyncStopRequested;
    });
}

void VRGamePresenter::StopAsyncXrWorker() {
    if (!m_asyncXrThread.joinable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_asyncMutex);
        m_asyncStopRequested = true;
    }
    m_asyncQueueCv.notify_all();
    m_asyncSlotFreeCv.notify_all();
    m_asyncXrThread.join();
    {
        std::lock_guard<std::mutex> lock(m_asyncMutex);
        m_asyncPacketQueue.clear();
        m_asyncSlotInUse = { false, false };
        m_asyncInFlightCount = 0;
        m_asyncStopRequested = false;
    }
    bf1vr::Log("[VR AsyncXR] Stopped and joined TID_XrSubmit cleanly.");
}

void VRGamePresenter::AsyncXrWorkerLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    using PFN_SetThreadDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    if (HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll")) {
        auto pfnSetDesc = reinterpret_cast<PFN_SetThreadDescription>(
            GetProcAddress(hKernel32, "SetThreadDescription"));
        if (pfnSetDesc) {
            pfnSetDesc(GetCurrentThread(), L"BF1VR_XrSubmit");
        }
    }

    while (true) {
        AsyncXrFramePacket pkt{};
        {
            std::unique_lock<std::mutex> lock(m_asyncMutex);
            m_asyncQueueCv.wait(lock, [&]() {
                return m_asyncStopRequested || !m_asyncPacketQueue.empty();
            });
            if (m_asyncStopRequested && m_asyncPacketQueue.empty()) {
                break;
            }
            pkt = m_asyncPacketQueue.front();
            m_asyncPacketQueue.pop_front();
            ++m_asyncInFlightCount;
        }

        ProcessOpenXrFrame(pkt, true);

        {
            std::lock_guard<std::mutex> lock(m_asyncMutex);
            if (pkt.slotIdx < kAsyncSlots) {
                m_asyncSlotInUse[pkt.slotIdx] = false;
            }
            if (m_asyncInFlightCount > 0) {
                --m_asyncInFlightCount;
            }
        }
        m_asyncSlotFreeCv.notify_all();
    }
}

void VRGamePresenter::ProcessOpenXrFrame(const AsyncXrFramePacket& pkt, bool onAsyncWorker) {
    if (!m_xrContext) return;

    m_activeCameraKind = pkt.activeCameraKind;
    m_lastLiveLocalEyeHeight = pkt.liveLocalEyeHeight;
    VRConfig workCfg = pkt.activeConfig;

    bool exitRequested = false;
    m_xrContext->PollEvents(exitRequested);
    m_xrSessionRunningAtomic.store(m_xrContext->IsSessionRunning(), std::memory_order_release);
    m_xrSessionFocusedAtomic.store(m_xrContext->IsSessionFocused(), std::memory_order_release);

    if (exitRequested) {
        bf1vr::Log("[VR Presenter] Exit requested by OpenXR runtime. Reverting to 2D.");
        if (onAsyncWorker) {
            m_asyncExitRequested.store(true, std::memory_order_release);
        } else {
            Shutdown();
        }
        return;
    }

    if (!m_xrContext->IsSessionRunning()) {
        input::VirtualXInputHook::Instance().ClearAllInputs(false);
        bf1::FrostbiteWeaponBridge::Instance().ReleaseAllInProcessKeys();
        bf1::FrostbiteWeaponBridge::Instance().SetXInputTurretAuthorityActive(false);
        std::vector<XrView> emptyViews;
        const XrPosef idPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
        PublishPoseSnapshotToMainThread(emptyViews, false, idPose, false, idPose, false, pkt.activeViewMode, workCfg);
        return;
    }

    if (pkt.leave3DTransition) {
        ReleaseHeldGameplayInputs();
        m_inputMapper.Reset();
    }

    // 执行本显示周期唯一一次 xrWaitFrame + xrBeginFrame（在 Async 模式下运行于独立核 TID_XrSubmit，0ms 阻塞 TID_Dx!）
    XrFrameState frameState{ XR_TYPE_FRAME_STATE };
    LARGE_INTEGER tWaitStart{};
    QueryPerformanceCounter(&tWaitStart);
    const bool beginFrameOk = m_xrContext->BeginFrame(frameState);
    LARGE_INTEGER tWaitEnd{};
    QueryPerformanceCounter(&tWaitEnd);
    if (m_qpcFreq.QuadPart > 0 && tWaitEnd.QuadPart > tWaitStart.QuadPart) {
        const double waitMs =
            static_cast<double>(tWaitEnd.QuadPart - tWaitStart.QuadPart) * 1000.0 /
            static_cast<double>(m_qpcFreq.QuadPart);
        std::lock_guard<std::mutex> perfLock(m_perfMutex);
        m_perfXrWaitFrameSumMs += waitMs;
        ++m_perfXrWaitFrameTicks;
    }
    if (!beginFrameOk) return;

    m_xrActions->Sync(m_xrContext->GetSession(), m_xrContext->GetAppSpace(), frameState.predictedDisplayTime);

    std::vector<XrView> liveViews;
    const bool liveViewsLocated = m_xrContext->LocateViews(frameState.predictedDisplayTime, liveViews);

    if (liveViewsLocated && !liveViews.empty()) {
        const bool recenterReq = m_pendingRecenter.exchange(false, std::memory_order_acq_rel);
        if (!m_hasHmdRecenter || recenterReq) {
            PerformHmdRecenter(liveViews, m_hasHmdRecenter ? "requested_recenter" : "initial_auto_recenter");
        }

        // Wave 4.3: Position-only auto pull-back on vehicle gunner entry / seat switch & continuous 0.18m physical leash
        const XrPosef centerHmdPose = ComputeCenterHmdPose(liveViews);
        const bool inLeashedVehicleSeat =
            (pkt.activeViewMode == VRViewMode::DirectHMD) &&
            pkt.weaponState.inMountedWeapon &&
            (!pkt.weaponState.isStationaryMount || pkt.weaponState.isMountedWeaponDamped);

        if (!pkt.weaponState.inMountedWeapon) {
            m_pendingSeatSwitchSnapPos = false;
            m_lastMountedSeatToggleSlot = 0;
            m_lastSwitchVehicleEntryPtr = 0;
            m_lastSwitchObservedSlot = -1;
        } else {
            if ((inLeashedVehicleSeat && !m_prevInLeashedVehicleSeat) || m_pendingSeatSwitchSnapPos) {
                SnapStagePositionToHmdPreservingYaw(
                    centerHmdPose,
                    m_pendingSeatSwitchSnapPos ? "seat_switch_snap" : "vehicle_gunner_entry");
                m_pendingSeatSwitchSnapPos = false;
            }
            if (pkt.activeViewMode == VRViewMode::DirectHMD && pkt.weaponState.isMountedWeaponDamped) {
                const float dx = centerHmdPose.position.x - m_hmdRecenterStagePos.x;
                const float dy = centerHmdPose.position.y - m_hmdRecenterStagePos.y;
                const float dz = centerHmdPose.position.z - m_hmdRecenterStagePos.z;
                const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                const float leashMeters =
                    (pkt.weaponState.inDeployedMortar && !pkt.weaponState.inMortarShellCamera)
                        ? 0.65f
                        : 0.18f;
                if (dist > leashMeters) {
                    SnapStagePositionToHmdPreservingYaw(centerHmdPose, "gunner_leash");
                }
            }
        }
        m_prevInLeashedVehicleSeat = inLeashedVehicleSeat;

        UpdateInteraction(
            m_trackingOrigin.GetWorldFromTracking(),
            liveViews,
            pkt.dtSeconds,
            pkt.weaponState,
            pkt.activeViewMode,
            workCfg);
    }

    // 预测下一显示周期的 HMD 双眼姿态并连同手部/武器输入快照发布给 TID_Client
    std::vector<XrView> nextTickViews;
    const XrDuration period = (frameState.predictedDisplayPeriod > 0) ? frameState.predictedDisplayPeriod : 11111111;
    bool nextLocated = m_xrContext->LocateViews(frameState.predictedDisplayTime + period, nextTickViews);
    if (!nextLocated && liveViewsLocated) {
        nextTickViews = liveViews;
        nextLocated = true;
    }

    XrPosef rightWeaponPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    XrPosef leftHandPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    bool rightWeaponTracked = false;
    bool leftHandTracked = false;
    if (m_xrActions) {
        const auto& rg = m_xrActions->GetGripPose(xr::HandIndex::Right);
        const auto& lg = m_xrActions->GetGripPose(xr::HandIndex::Left);
        const auto& la = m_xrActions->GetAimPose(xr::HandIndex::Left);
        if (pkt.weaponState.inMountedWeapon) {
            const bool lgValid = lg.isActive && lg.isPoseValid;
            const bool laValid = la.isActive && la.isPoseValid;
            leftHandTracked = lgValid || laValid;
            if (leftHandTracked) {
                const float mountedExtraPitchDeg = (!pkt.weaponState.isMountedWeaponDamped)
                    ? workCfg.mountedWeaponPitchOffsetDeg
                    : 0.0f;
                leftHandPose = input::VRInputMapper::BuildBaseLeftWeaponPose(
                    lg, la, workCfg, mountedExtraPitchDeg);
            }
        } else {
            leftHandTracked = lg.isActive && lg.isPoseValid;
            leftHandPose    = lg.pose;
        }
        if (m_lastInputOutput.effectiveRightWeaponPoseValid) {
            rightWeaponTracked = true;
            rightWeaponPose    = m_lastInputOutput.effectiveRightWeaponPose;
        } else {
            rightWeaponTracked = rg.isActive && rg.isPoseValid;
            rightWeaponPose    = rg.pose;
        }
    }
    PublishPoseSnapshotToMainThread(
        nextTickViews, nextLocated,
        rightWeaponPose, rightWeaponTracked,
        leftHandPose, leftHandTracked,
        pkt.activeViewMode, workCfg);

    // 选择与被渲染纹理严格对齐的提交投影视图
    std::vector<XrView> submitViews;
    bool submitViewsValid = false;
    if (pkt.activeViewMode == VRViewMode::DirectHMD && pkt.currentPass.hasValidPoses) {
        submitViews.resize(2, { XR_TYPE_VIEW });
        if (pkt.useStereoViews) {
            submitViews[0] = pkt.currentPass.leftView;
            submitViews[1] = pkt.currentPass.rightView;
        } else {
            submitViews[0] = pkt.currentPass.monoCenterView;
            submitViews[0].fov = pkt.currentPass.leftView.fov;
            submitViews[1] = pkt.currentPass.monoCenterView;
            submitViews[1].fov = pkt.currentPass.rightView.fov;
        }
        submitViewsValid = true;
    } else {
        submitViews = liveViews;
        submitViewsValid = liveViewsLocated;
    }

    ID3D11ShaderResourceView* copySrvU  = m_copySRV.Get();
    ID3D11ShaderResourceView* copySrvS  = m_copySRV_sRGB.Get();
    ID3D11ShaderResourceView* leftSrvU  = m_leftSRV.Get();
    ID3D11ShaderResourceView* leftSrvS  = m_leftSRV_sRGB.Get();
    ID3D11ShaderResourceView* rightSrvU = m_rightSRV.Get();
    ID3D11ShaderResourceView* rightSrvS = m_rightSRV_sRGB.Get();
    ID3D11Texture2D* capLeftTex  = m_leftTexture.Get();
    ID3D11Texture2D* capRightTex = m_rightTexture.Get();
    ID3D11Texture2D* capCopyTex  = m_copyTexture.Get();

    if (onAsyncWorker && pkt.slotIdx < kAsyncSlots) {
        const auto& slot = m_asyncSlots[pkt.slotIdx];
        copySrvU  = pkt.singleBufferInRightTex ? slot.xrRightSRV.Get()      : slot.xrLeftSRV.Get();
        copySrvS  = pkt.singleBufferInRightTex ? slot.xrRightSRV_sRGB.Get() : slot.xrLeftSRV_sRGB.Get();
        leftSrvU  = slot.xrLeftSRV.Get();
        leftSrvS  = slot.xrLeftSRV_sRGB.Get();
        rightSrvU = slot.xrRightSRV.Get();
        rightSrvS = slot.xrRightSRV_sRGB.Get();
        capLeftTex  = slot.xrLeftTex.Get();
        capRightTex = slot.xrRightTex.Get();
        capCopyTex  = pkt.singleBufferInRightTex ? slot.xrRightTex.Get() : slot.xrLeftTex.Get();

        // Pure GPU-queue wait on Frostbite's CopyResource completion (0ms CPU stall!)
        if (m_xrContext4 && m_xrFence && pkt.fenceValue > 0) {
            m_xrContext4->Wait(m_xrFence.Get(), pkt.fenceValue);
        }
    }

    LARGE_INTEGER tSubmitStart{};
    QueryPerformanceCounter(&tSubmitStart);
    CompositeAndSubmitOpenXRFrame(
        frameState,
        submitViews,
        submitViewsValid,
        pkt.activeViewMode,
        pkt.useSeparateStereoTextures,
        pkt.currentPass,
        pkt.weaponState,
        pkt.dtSeconds,
        copySrvU, copySrvS,
        leftSrvU, leftSrvS,
        rightSrvU, rightSrvS,
        workCfg);
    LARGE_INTEGER tSubmitEnd{};
    QueryPerformanceCounter(&tSubmitEnd);
    if (m_qpcFreq.QuadPart > 0 && tSubmitEnd.QuadPart > tSubmitStart.QuadPart) {
        const double submitMs =
            static_cast<double>(tSubmitEnd.QuadPart - tSubmitStart.QuadPart) * 1000.0 /
            static_cast<double>(m_qpcFreq.QuadPart);
        std::lock_guard<std::mutex> perfLock(m_perfMutex);
        m_perfXrSubmitEndSumMs += submitMs;
        ++m_perfXrSubmitEndTicks;
    }

    // 发布双向遥测快照（共享内存 + 450 帧环形缓冲）并处理待执行的双眼黑匣子抓拍
    {
        telemetry::TelemetryFrameSample tel{};
        tel.frameIndex             = pkt.presentCount;
        tel.dtSeconds              = pkt.dtSeconds;
        tel.renderWidth            = pkt.screenWidth;
        tel.renderHeight           = pkt.screenHeight;
        tel.xrSessionState         = static_cast<uint32_t>(m_xrContext->GetSessionState());
        tel.xrRunning              = m_xrContext->IsSessionRunning();
        tel.xrFocused              = m_xrContext->IsSessionFocused();
        tel.viewMode               = (pkt.activeViewMode == VRViewMode::DirectHMD) ? 1u : 0u;
        tel.enabledXrExtensions    = m_xrContext->GetEnabledExtensions();
        tel.liveButtonBits         = m_lastLiveButtonBits;
        tel.hmdPose                = ComputeCenterHmdPose(liveViews);
        tel.leftHandPose           = leftHandPose;
        tel.rightHandPose          = rightWeaponPose;
        tel.inputOutput            = m_lastInputOutput;
        tel.weaponState            = pkt.weaponState;
        {
            const bool xinputPolledTel = input::VirtualXInputHook::Instance().IsInstalled() &&
                                         input::VirtualXInputHook::Instance().IsActivelyPolledByEngine();
            const bool ikbActiveTel = pkt.weaponState.inProcessKeyboardActive ||
                                      bf1::FrostbiteWeaponBridge::Instance().IsInProcessKeyboardActive();
            tel.weaponState.nativeBorderInputActive =
                tel.weaponState.nativeBorderInputActive || xinputPolledTel || ikbActiveTel;
        }
        tel.config                 = workCfg;
        tel.lastActionName         = m_lastTriggeredActionName;
        tel.scancodePulsesEmitted  = m_scanCodeQueue.TotalPulsesEmitted();
        if (m_xrActions) {
            tel.leftInteractionProfile  = m_xrActions->GetActiveInteractionProfile(xr::HandIndex::Left);
            tel.rightInteractionProfile = m_xrActions->GetActiveInteractionProfile(xr::HandIndex::Right);
            const auto& li = m_xrActions->GetInputState(xr::HandIndex::Left);
            const auto& ri = m_xrActions->GetInputState(xr::HandIndex::Right);
            tel.leftStick    = li.thumbstick;
            tel.rightStick   = ri.thumbstick;
            tel.leftTrigger  = li.trigger;
            tel.leftGrip     = li.grip;
            tel.rightTrigger = ri.trigger;
            tel.rightGrip    = ri.grip;
        }
        m_telemetryServer.PublishFrameSample(tel);
        m_telemetryServer.ServicePendingCaptureOnDxThread(
            GetVrDevice(), GetVrContext(),
            capLeftTex, capRightTex, capCopyTex);
    }
}

bool VRGamePresenter::OnPresent(IDXGISwapChain* swapChain) {
    ++m_presentCount;

    const QueuedEnginePass currentPass = PopNextEnginePassForPresent();

    // ==== 分支 A：同 Tick 双遍真立体渲染的左眼首遍 (StereoLeft, Pass 0 / 2) ====
    if (currentPass.kind == bf1::EnginePassKind::StereoLeft && IsOpenXRRunning()) {
        LARGE_INTEGER tCapStart{};
        QueryPerformanceCounter(&tCapStart);
        if (m_context) {
            ComPtr<ID3D11Texture2D> backBuffer;
            if (SUCCEEDED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer) {
                D3D11_TEXTURE2D_DESC bbDesc{};
                backBuffer->GetDesc(&bbDesc);
                if (m_asyncXrPipelineActive) {
                    // Wave 9.2: Strictly bound WDDM GPU queue depth to <= 1 dual-eye frame before starting Eye 0
                    PaceGpuInFlightDepth();

                    const uint32_t writeSlot = m_asyncWriteSlot;
                    // Wait ONLY if this exact double-buffered slot is still being blitted by TID_XrSubmit
                    {
                        LARGE_INTEGER tWaitS{};
                        QueryPerformanceCounter(&tWaitS);
                        std::unique_lock<std::mutex> lock(m_asyncMutex);
                        m_asyncSlotFreeCv.wait(lock, [&]() {
                            return !m_asyncSlotInUse[writeSlot] || m_asyncStopRequested;
                        });
                        LARGE_INTEGER tWaitE{};
                        QueryPerformanceCounter(&tWaitE);
                        if (m_qpcFreq.QuadPart > 0 && tWaitE.QuadPart > tWaitS.QuadPart) {
                            const double wMs =
                                static_cast<double>(tWaitE.QuadPart - tWaitS.QuadPart) * 1000.0 /
                                static_cast<double>(m_qpcFreq.QuadPart);
                            std::lock_guard<std::mutex> perfLock(m_perfMutex);
                            m_perfDxDispatchWaitSumMs += wMs;
                        }
                    }
                    if (!m_asyncSlots[writeSlot].gameLeftTex ||
                        bbDesc.Width != m_screenWidth || bbDesc.Height != m_screenHeight)
                    {
                        CreateScreenResources(bbDesc.Width, bbDesc.Height, bbDesc.Format);
                    }
                    const uint32_t activeSlot = m_asyncWriteSlot;
                    if (m_asyncSlots[activeSlot].gameLeftTex) {
                        m_context->CopyResource(m_asyncSlots[activeSlot].gameLeftTex.Get(), backBuffer.Get());
                        m_hasLeftEyeCapture = true;
                        m_capturedLeftPairId = currentPass.pairId;
                        m_capturedLeftSlot = activeSlot;
                    }
                } else {
                    if (!m_leftTexture || bbDesc.Width != m_screenWidth || bbDesc.Height != m_screenHeight) {
                        CreateScreenResources(bbDesc.Width, bbDesc.Height, bbDesc.Format);
                    }
                    if (m_leftTexture) {
                        m_context->CopyResource(m_leftTexture.Get(), backBuffer.Get());
                        m_hasLeftEyeCapture = true;
                        m_capturedLeftPairId = currentPass.pairId;
                    }
                }
            }
        }
        LARGE_INTEGER tCapEnd{};
        QueryPerformanceCounter(&tCapEnd);
        if (m_qpcFreq.QuadPart > 0 && tCapEnd.QuadPart > tCapStart.QuadPart) {
            const double capMs =
                static_cast<double>(tCapEnd.QuadPart - tCapStart.QuadPart) * 1000.0 /
                static_cast<double>(m_qpcFreq.QuadPart);
            std::lock_guard<std::mutex> perfLock(m_perfMutex);
            m_perfEye0CapSumMs += capMs;
            ++m_perfEye0CapTicks;
        }
        return false;
    }

    // 以下路径每个 VR 显示周期仅在 TID_Dx 上执行一次
    RecordFrameTimingStats();

    // 热重载 bf1vr.ini（最多每秒轮询一次文件时间戳）
    if (m_configStore.PollHotReload(1.0)) {
        m_activeConfig = m_configStore.GetSnapshot();
        bf1vr::Log("[VR Config] Hot-reloaded bf1vr.ini.");
    } else {
        m_activeConfig = m_configStore.GetSnapshot();
    }

    if (m_presentCount == 180 || m_presentCount == 181) {
        static bool s_autoSnapDone = false;
        if (!s_autoSnapDone) {
            s_autoSnapDone = true;
            bf1::FrostbiteTypeProbe::RunReadOnlySnapshot("auto_startup_frame_180", false);
        }
    }

    // 幂等维护零代码补丁 GameRenderer 堆 Shadow VTable 钩子
    if (m_presentCount >= 60) {
        bf1::FrostbiteGameRendererHook::EnsureInstalled(this);
    }

    PollDesktopHotkeys();
    m_pipelineProbe.OnFrameBegin();

    if (!m_d3d11Initialized) {
        if (!InitializeD3D11Resources(swapChain)) {
            return true;
        }
    }

    if (!m_xrActive) {
        static uint32_t s_xrFailures = 0;
        static uint64_t s_nextXrAttemptFrame = 0;
        constexpr uint32_t kMaxXrAttempts = 4;
        constexpr uint64_t kXrBackoffFrames = 900;

        if (s_xrFailures < kMaxXrAttempts && m_presentCount >= s_nextXrAttemptFrame) {
            bf1vr::Log("[VR Presenter] OpenXR connect attempt #" + std::to_string(s_xrFailures + 1));
            InitializeOpenXR();
            if (!m_xrActive) {
                ++s_xrFailures;
                s_nextXrAttemptFrame = m_presentCount + kXrBackoffFrames;
                if (s_xrFailures >= kMaxXrAttempts) {
                    bf1vr::Log("[VR Presenter] OpenXR runtime not connected after " +
                               std::to_string(kMaxXrAttempts) + " attempts. Running clean 2D desktop passthrough.");
                }
            }
        }
        if (!m_xrActive) {
            return true;
        }
    }

    if (!m_xrContext || !m_context) return true;

    if (m_asyncExitRequested.exchange(false, std::memory_order_acq_rel)) {
        Shutdown();
        return true;
    }

    m_pipelineProbe.OnPresentCaptured(swapChain, m_context.Get());

    // 处理来自 TID_Main 实时 3D 相机切换的事件通知
    bool enter3D = false;
    bool leave3D = false;
    bf1::ActiveCameraKind sharedCamKind = bf1::ActiveCameraKind::NoneOrMenu;
    float sharedEyeHeight = 1.56f;
    {
        std::lock_guard<std::mutex> lock(m_syncMutex);
        enter3D = m_pendingEnter3DTransition;
        leave3D = m_pendingLeave3DTransition;
        m_pendingEnter3DTransition = false;
        m_pendingLeave3DTransition = false;
        sharedCamKind = m_sharedActiveCameraKind;
        sharedEyeHeight = m_sharedLiveLocalEyeHeight;
    }
    if (enter3D) {
        m_pendingRecenter.store(true, std::memory_order_release);
        ReclaimGameWindowForeground(true);
        bf1vr::Log("[VR Mode] Real-time 3D camera active -> Engaging DirectHMD True Stereo (" +
                   std::string(StereoModeToString(m_preferredStereoMode)) + ").");
    }
    if (leave3D) {
        ReleaseVrCursorClip();
        bf1vr::Log("[VR Mode] Menu / Bink movie active -> Auto-switching to Cinema floating screen.");
    }

    // 计算本帧交互 dt
    float dtSeconds = 1.0f / 90.0f;
    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);
    if (m_lastInteractionQpc.QuadPart != 0 && m_qpcFreq.QuadPart != 0) {
        dtSeconds = static_cast<float>(
            static_cast<double>(nowQpc.QuadPart - m_lastInteractionQpc.QuadPart) /
            static_cast<double>(m_qpcFreq.QuadPart));
        dtSeconds = std::clamp(dtSeconds, 0.001f, 0.05f);
    }
    m_lastInteractionQpc = nowQpc;

    const bf1::WeaponBridgeState weaponState = bf1::FrostbiteWeaponBridge::Instance().GetLastState();

    // ==== Wave 9: Cross-Core Pipelined Async OpenXR Submission (TID_Dx -> GPU Fence -> TID_XrSubmit) ====
    if (m_asyncXrPipelineActive && m_asyncXrThread.joinable()) {
        // Wave 9.2: Enforce 1-frame-in-flight GPU cap for single-pass frames (no-op if StereoLeft already paced this frame)
        PaceGpuInFlightDepth();

        LARGE_INTEGER tDxWaitStart{};
        QueryPerformanceCounter(&tDxWaitStart);

        uint32_t writeSlot = m_asyncWriteSlot;
        {
            std::unique_lock<std::mutex> lock(m_asyncMutex);
            m_asyncSlotFreeCv.wait(lock, [&]() {
                return !m_asyncSlotInUse[writeSlot] || m_asyncStopRequested;
            });
        }

        VRViewMode activeViewMode = VRViewMode::Cinema;
        bool useSeparateStereoTextures = false;
        bool useStereoViews = false;
        bool singleBufferInRightTex = false;

        ComPtr<ID3D11Texture2D> backBuffer;
        if (SUCCEEDED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer) {
            D3D11_TEXTURE2D_DESC bbDesc{};
            backBuffer->GetDesc(&bbDesc);
            if (!m_asyncSlots[writeSlot].gameLeftTex ||
                bbDesc.Width != m_screenWidth || bbDesc.Height != m_screenHeight)
            {
                CreateScreenResources(bbDesc.Width, bbDesc.Height, bbDesc.Format);
                writeSlot = m_asyncWriteSlot;
            }

            auto& slot = m_asyncSlots[writeSlot];
            if (currentPass.kind == bf1::EnginePassKind::StereoSplitSBS ||
                currentPass.kind == bf1::EnginePassKind::StereoSplitTB)
            {
                activeViewMode = VRViewMode::DirectHMD;
                if (slot.gameLeftTex) m_context->CopyResource(slot.gameLeftTex.Get(), backBuffer.Get());
                useSeparateStereoTextures = false;
                useStereoViews = true;
                m_hasStereoEyeFrames = true;
                m_hasLeftEyeCapture = false;
            } else if (currentPass.kind == bf1::EnginePassKind::StereoRight) {
                activeViewMode = VRViewMode::DirectHMD;
                // Wave 9.2: Single right-eye copy (zero redundant second 71.6 MB CopyResource!)
                if (slot.gameRightTex) m_context->CopyResource(slot.gameRightTex.Get(), backBuffer.Get());
                useSeparateStereoTextures =
                    m_hasLeftEyeCapture &&
                    (m_capturedLeftPairId == currentPass.pairId) &&
                    (m_capturedLeftSlot == writeSlot);
                singleBufferInRightTex = !useSeparateStereoTextures;
                useStereoViews = useSeparateStereoTextures;
                m_hasStereoEyeFrames = useSeparateStereoTextures;
                m_hasLeftEyeCapture = false;
            } else if (currentPass.kind == bf1::EnginePassKind::Mono6DoF) {
                activeViewMode = VRViewMode::DirectHMD;
                if (slot.gameLeftTex) m_context->CopyResource(slot.gameLeftTex.Get(), backBuffer.Get());
                useSeparateStereoTextures = false;
                useStereoViews = false;
                m_hasStereoEyeFrames = false;
                m_hasLeftEyeCapture = false;
            } else {
                activeViewMode = VRViewMode::Cinema;
                if (slot.gameLeftTex) m_context->CopyResource(slot.gameLeftTex.Get(), backBuffer.Get());
                useSeparateStereoTextures = false;
                useStereoViews = false;
                m_hasStereoEyeFrames = false;
                m_hasLeftEyeCapture = false;
            }
        }

        // Pure GPU-side fence signal + Flush so WDDM immediately schedules TID_XrSubmit's GPU wait!
        const uint64_t fenceVal = ++m_sharedFenceValue;
        if (m_gameContext4 && m_gameFence) {
            m_gameContext4->Signal(m_gameFence.Get(), fenceVal);
            m_context->Flush();
        }

        m_viewMode = activeViewMode;
        if (activeViewMode == VRViewMode::DirectHMD) {
            m_continuousCinemaFrames = 0;
            SyncWindowToSteamVrResolution(swapChain);
        } else {
            if (m_continuousCinemaFrames < 1000) {
                ++m_continuousCinemaFrames;
            }
            constexpr uint32_t kCinemaFitWindowFrames = 6;
            if (m_continuousCinemaFrames >= kCinemaFitWindowFrames) {
                SyncWindowToCinemaDesktopWorkArea(swapChain);
            }
        }
        EnsureGameWindowFocusedAndCursorLocked();

        AsyncXrFramePacket pkt{};
        pkt.slotIdx                   = writeSlot;
        pkt.fenceValue                = fenceVal;
        pkt.activeViewMode            = activeViewMode;
        pkt.useSeparateStereoTextures = useSeparateStereoTextures;
        pkt.useStereoViews            = useStereoViews;
        pkt.singleBufferInRightTex    = singleBufferInRightTex;
        pkt.currentPass               = currentPass;
        pkt.weaponState               = weaponState;
        pkt.activeConfig              = m_activeConfig;
        pkt.dtSeconds                 = dtSeconds;
        pkt.presentCount              = m_presentCount;
        pkt.screenWidth               = m_screenWidth;
        pkt.screenHeight              = m_screenHeight;
        pkt.enter3DTransition         = enter3D;
        pkt.leave3DTransition         = leave3D;
        pkt.activeCameraKind          = sharedCamKind;
        pkt.liveLocalEyeHeight        = sharedEyeHeight;

        {
            std::lock_guard<std::mutex> lock(m_asyncMutex);
            m_asyncSlotInUse[writeSlot] = true;
            m_asyncPacketQueue.push_back(std::move(pkt));
        }
        m_asyncWriteSlot = (writeSlot + 1u) % kAsyncSlots;
        m_asyncQueueCv.notify_one();

        LARGE_INTEGER tDxWaitEnd{};
        QueryPerformanceCounter(&tDxWaitEnd);
        if (m_qpcFreq.QuadPart > 0 && tDxWaitEnd.QuadPart > tDxWaitStart.QuadPart) {
            const double dxDispatchMs =
                static_cast<double>(tDxWaitEnd.QuadPart - tDxWaitStart.QuadPart) * 1000.0 /
                static_cast<double>(m_qpcFreq.QuadPart);
            std::lock_guard<std::mutex> perfLock(m_perfMutex);
            m_perfDxDispatchWaitSumMs += dxDispatchMs;
            ++m_perfDxDispatchWaitTicks;
        }
        return true;
    }

    // ==== Synchronous Single-Device Fallback Path ====
    D3D11StateScope stateScope(m_context.Get());

    VRViewMode activeViewMode = VRViewMode::Cinema;
    bool useSeparateStereoTextures = false;
    bool useStereoViews = false;

    ComPtr<ID3D11Texture2D> backBuffer;
    if (SUCCEEDED(swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer) {
        D3D11_TEXTURE2D_DESC bbDesc{};
        backBuffer->GetDesc(&bbDesc);
        if (!m_copyTexture || bbDesc.Width != m_screenWidth || bbDesc.Height != m_screenHeight) {
            CreateScreenResources(bbDesc.Width, bbDesc.Height, bbDesc.Format);
        }

        if (currentPass.kind == bf1::EnginePassKind::StereoSplitSBS ||
            currentPass.kind == bf1::EnginePassKind::StereoSplitTB)
        {
            activeViewMode = VRViewMode::DirectHMD;
            if (m_copyTexture) {
                m_context->CopyResource(m_copyTexture.Get(), backBuffer.Get());
            }
            useSeparateStereoTextures = false;
            useStereoViews = true;
            m_hasStereoEyeFrames = true;
            m_hasLeftEyeCapture = false;
        } else if (currentPass.kind == bf1::EnginePassKind::StereoRight) {
            activeViewMode = VRViewMode::DirectHMD;
            if (m_rightTexture) {
                m_context->CopyResource(m_rightTexture.Get(), backBuffer.Get());
            }
            if (m_copyTexture) {
                m_context->CopyResource(m_copyTexture.Get(), backBuffer.Get());
            }
            useSeparateStereoTextures = m_hasLeftEyeCapture && (m_capturedLeftPairId == currentPass.pairId);
            useStereoViews = useSeparateStereoTextures;
            m_hasStereoEyeFrames = useSeparateStereoTextures;
            m_hasLeftEyeCapture = false;
        } else if (currentPass.kind == bf1::EnginePassKind::Mono6DoF) {
            activeViewMode = VRViewMode::DirectHMD;
            if (m_copyTexture) {
                m_context->CopyResource(m_copyTexture.Get(), backBuffer.Get());
            }
            useSeparateStereoTextures = false;
            useStereoViews = false;
            m_hasStereoEyeFrames = false;
            m_hasLeftEyeCapture = false;
        } else {
            activeViewMode = VRViewMode::Cinema;
            if (m_copyTexture) {
                m_context->CopyResource(m_copyTexture.Get(), backBuffer.Get());
            }
            useSeparateStereoTextures = false;
            useStereoViews = false;
            m_hasStereoEyeFrames = false;
            m_hasLeftEyeCapture = false;
        }
    }

    m_viewMode = activeViewMode;
    if (activeViewMode == VRViewMode::DirectHMD) {
        m_continuousCinemaFrames = 0;
        SyncWindowToSteamVrResolution(swapChain);
    } else {
        if (m_continuousCinemaFrames < 1000) {
            ++m_continuousCinemaFrames;
        }
        constexpr uint32_t kCinemaRestoreWindowFrames = 90;
        if (m_hasSavedDesktopWindowRect && m_continuousCinemaFrames >= kCinemaRestoreWindowFrames) {
            RestoreDesktopWindowRect("continuous_cinema_90_frames");
        }
    }
    EnsureGameWindowFocusedAndCursorLocked();

    AsyncXrFramePacket syncPkt{};
    syncPkt.slotIdx                   = 0;
    syncPkt.fenceValue                = 0;
    syncPkt.activeViewMode            = activeViewMode;
    syncPkt.useSeparateStereoTextures = useSeparateStereoTextures;
    syncPkt.useStereoViews            = useStereoViews;
    syncPkt.currentPass               = currentPass;
    syncPkt.weaponState               = weaponState;
    syncPkt.activeConfig              = m_activeConfig;
    syncPkt.dtSeconds                 = dtSeconds;
    syncPkt.presentCount              = m_presentCount;
    syncPkt.screenWidth               = m_screenWidth;
    syncPkt.screenHeight              = m_screenHeight;
    syncPkt.enter3DTransition         = enter3D;
    syncPkt.leave3DTransition         = leave3D;
    syncPkt.activeCameraKind          = sharedCamKind;
    syncPkt.liveLocalEyeHeight        = sharedEyeHeight;

    ProcessOpenXrFrame(syncPkt, false);
    return true;
}

void VRGamePresenter::Shutdown() {
    StopAsyncXrWorker();
    m_telemetryServer.Stop();
    bf1::FrostbiteGameRendererHook::Uninstall();
    bf1::FrostbiteWeaponBridge::Instance().SetXInputTurretAuthorityActive(false);
    bf1::FrostbiteWeaponBridge::Instance().ReleaseAllInProcessKeys();
    bf1::FrostbiteWeaponBridge::Instance().Shutdown();
    input::VirtualXInputHook::Instance().Shutdown();
    ReleaseHeldGameplayInputs();
    ResetCinemaInteractionState(true);
    ReleaseVrCursorClip();
    if (m_immDisabledByVr && m_hWnd && IsWindow(m_hWnd)) {
        ImmAssociateContext(m_hWnd, m_savedImmContext);
        m_savedImmContext = nullptr;
        m_immDisabledByVr = false;
    }
    m_scanCodeQueue.ReleaseAll();
    m_inputMapper.Reset();
    RestoreDesktopWindowRect("shutdown");
    UninstallVrWindowSubclass();
    m_loggedFullscreenAutoExit = false;

    {
        std::lock_guard<std::mutex> lock(m_syncMutex);
        m_passQueue.clear();
        m_sharedXrRunning = false;
        m_sharedPosesValid = false;
        m_sharedWasRealtime3DActive = false;
        m_pendingEnter3DTransition = false;
        m_pendingLeave3DTransition = false;
        m_sharedDesiredEngineResScale = 0.0f;
        m_sharedTurretAimStick = { 0.0f, 0.0f };
        m_sharedStabilizeAimHeld = false;
        m_sharedOpticalScopeActive = false;
        m_sharedMountedLeftGripHeld = false;
        m_sharedMountedRightGripHeld = false;
        m_sharedTripodTwoHandSmoothHz = 8.5f;
        m_sharedPendingGrenadeQuickThrow = false;
        m_sharedWorldPickupHoldActive = false;
        m_sharedWorldPickupPreAlignHand = 0;
        m_sharedUnlockEngineMultithreading = true;
        m_sharedReuseLeftEyeSunShadows = true;
        m_sharedOpticalScopeEyeMask = 0;
        m_sharedOpticalScopeIsPeriscope = false;
        m_sharedOpticalScopeIsElevatedPeriscope = false;
        m_sharedOpticalMagnification = 1.0f;
    }

    m_hasSmoothedMortarMapFwd = false;
    m_hasSmoothedScopeCenter[0] = false;
    m_hasSmoothedScopeCenter[1] = false;
    m_smoothedScopeCenterTan[0] = XMFLOAT2(0.0f, 0.0f);
    m_smoothedScopeCenterTan[1] = XMFLOAT2(0.0f, 0.0f);
    m_cinemaPoseInitialized = false;
    m_cinemaFollowLatched = false;

    m_dampedMouseAccumX = 0.0f;
    m_dampedMouseAccumY = 0.0f;
    m_nextFallbackSeatIndex = 0;
    m_prevInLeashedVehicleSeat = false;
    m_pendingSeatSwitchSnapPos = false;
    m_lastMountedSeatToggleSlot = 0;
    m_lastSwitchVehicleEntryPtr = 0;
    m_lastSwitchObservedSlot = -1;

    m_desiredVrWidth = 0;
    m_desiredVrHeight = 0;
    m_computedEngineResScale = 1.0f;
    m_continuousCinemaFrames = 0;
    {
        std::lock_guard<std::mutex> perfLock(m_perfMutex);
        m_perfEye0CapSumMs = 0.0;
        m_perfEye0CapTicks = 0;
        m_perfDxDispatchWaitSumMs = 0.0;
        m_perfDxDispatchWaitTicks = 0;
        m_perfGpuPaceWaitSumMs = 0.0;
        m_perfGpuPaceWaitTicks = 0;
        m_perfXrWaitFrameSumMs = 0.0;
        m_perfXrWaitFrameTicks = 0;
        m_perfXrSubmitEndSumMs = 0.0;
        m_perfXrSubmitEndTicks = 0;
    }

    m_hudOverlay.Shutdown();

    if (m_xrActions) {
        m_xrActions->Shutdown();
        m_xrActions.reset();
    }
    if (m_xrContext) {
        m_xrContext->Shutdown();
        m_xrContext.reset();
    }
    m_xrEyeRecommendedW.store(0, std::memory_order_release);
    m_xrEyeRecommendedH.store(0, std::memory_order_release);
    m_xrSessionRunningAtomic.store(false, std::memory_order_release);
    m_xrSessionFocusedAtomic.store(false, std::memory_order_release);
    m_asyncExitRequested.store(false, std::memory_order_release);

    m_copySRV_sRGB.Reset();
    m_copySRV.Reset();
    m_copyTexture.Reset();
    m_leftSRV_sRGB.Reset();
    m_leftSRV.Reset();
    m_leftTexture.Reset();
    m_rightSRV_sRGB.Reset();
    m_rightSRV.Reset();
    m_rightTexture.Reset();
    m_vs.Reset();
    m_ps.Reset();
    m_layout.Reset();
    m_screenVB.Reset();
    m_screenIB.Reset();
    m_fullscreenVB.Reset();
    m_fullscreenIB.Reset();
    m_mortarMapVB.Reset();
    m_colorVS.Reset();
    m_colorPS.Reset();
    m_colorLayout.Reset();
    m_dynamicLinesVB.Reset();
    m_constantBuffer.Reset();
    m_samplerState.Reset();
    m_rasterizerState.Reset();
    m_depthStencilState.Reset();
    ShutdownSecondaryXrDevice();
    if (m_hasSavedGameMaxFrameLatency && m_device) {
        ComPtr<IDXGIDevice1> gameDxgiDev1;
        if (SUCCEEDED(m_device.As(&gameDxgiDev1)) && gameDxgiDev1) {
            gameDxgiDev1->SetMaximumFrameLatency(m_savedGameMaxFrameLatency);
        }
        m_hasSavedGameMaxFrameLatency = false;
        m_savedGameMaxFrameLatency = 0;
    }
    m_context.Reset();
    m_device.Reset();
    m_d3d11Initialized = false;
    m_xrActive = false;
    m_hasLeftEyeCapture = false;
    m_hasStereoEyeFrames = false;
    m_capturedLeftPairId = 0;
}

} // namespace bf1vr::render

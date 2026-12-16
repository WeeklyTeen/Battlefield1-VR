#include "VRHudOverlay.hpp"
#include "../bf1/FrostbiteWeaponBridge.hpp"
#include "../math/XrMath.hpp"
#include "../module/Logger.hpp"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

using namespace DirectX;
using Microsoft::WRL::ComPtr;

namespace bf1vr::render {

namespace {

const char* g_hud3DShaderHLSL = R"(
cbuffer Hud3DCB : register(b0)
{
    row_major matrix ViewProjection;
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
    output.pos = mul(float4(input.pos, 1.0f), ViewProjection);
    output.col = input.col;
    return output;
}

float4 PSMain(PS_INPUT input) : SV_TARGET
{
    return input.col;
}
)";

const char* g_vignetteShaderHLSL = R"(
cbuffer VignetteCB : register(b0)
{
    float4 Params;        // x = vignetteStrength, y = innerRadius, z = outerRadius, w = headWallFadeAlpha
    float4 Center;        // xy = optical axis (0.5, 0.5), z = opticalShapeMode (0..4), w = opticalShapeAlpha
    float4 EyeFovTan;     // (tanLeft, tanRight, tanUp, tanDown)
    float4 ScopeXform;    // (centerTanX, centerTanY, cosRoll, sinRoll)
    float4 OpticalParams; // x = tanEyepieceHalf, y = magnification, z = unused, w = pulsePhase
};

struct VS_INPUT
{
    float2 pos : POSITION;
    float2 uv  : TEXCOORD0;
};

struct PS_INPUT
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

PS_INPUT VSMain(VS_INPUT input)
{
    PS_INPUT output;
    output.pos = float4(input.pos, 0.0f, 1.0f);
    output.uv  = input.uv;
    return output;
}

float4 PSMain(PS_INPUT input) : SV_TARGET
{
    float2 delta = input.uv - Center.xy;
    float dist = length(delta);
    float outerR = max(Params.y + 0.003f, Params.z);
    float vig = smoothstep(Params.y, outerR, dist) * saturate(Params.x);
    float baseAlpha = saturate(max(vig, saturate(Params.w)));

    if (Center.z < 0.5f || Center.w <= 0.002f)
    {
        return float4(0.0f, 0.0f, 0.0f, baseAlpha);
    }

    // Horizon-stabilized eyepiece coordinates (zero head-roll reticle tilt)
    float tanX = lerp(EyeFovTan.x, EyeFovTan.y, input.uv.x);
    float tanY = lerp(EyeFovTan.z, EyeFovTan.w, input.uv.y);
    float dx = tanX - ScopeXform.x;
    float dy = tanY - ScopeXform.y;
    float localX = dx * ScopeXform.z - dy * ScopeXform.w;
    float localY = dx * ScopeXform.w + dy * ScopeXform.z;
    float tanR = max(OpticalParams.x, 0.08f);
    float2 e = float2(localX, localY) / tanR;
    float ax = abs(e.x);
    float ay = abs(e.y);
    float shapeAlpha = saturate(Center.w);

    float3 optCol = float3(0.0f, 0.0f, 0.0f);
    float optAlpha = 0.0f;

    if (Center.z < 1.5f)
    {
        // Shape 1: CircularTelescopic (BF1 Artillery / Tank Optical Scope + Windage Ticks + Ballistic Drop Stadia)
        float r = length(e);
        float outside = smoothstep(0.955f, 1.000f, r);
        float glassVig = smoothstep(0.68f, 0.96f, r) * 0.28f;
        float inGlass = 1.0f - outside;

        float fineH = (1.0f - smoothstep(0.0016f, 0.0032f, ay)) * step(0.018f, ax) * step(ax, 0.95f);
        float fineV = (1.0f - smoothstep(0.0016f, 0.0032f, ax)) * step(0.018f, ay) * step(e.y, 0.56f) * step(-0.95f, e.y);
        float postH = (1.0f - smoothstep(0.0058f, 0.0080f, ay)) * smoothstep(0.40f, 0.42f, ax) * step(ax, 0.96f);
        float postV = (1.0f - smoothstep(0.0056f, 0.0076f, ax)) * smoothstep(0.66f, 0.68f, -e.y) * step(-0.96f, e.y);

        float ticks = 0.0f;
        [unroll]
        for (int k = 1; k <= 4; ++k)
        {
            float d = 0.095f * (float)k;
            float tickH = ((k & 1) == 0) ? 0.026f : 0.015f;
            float th = (1.0f - smoothstep(0.0016f, 0.0032f, abs(ax - d))) * (1.0f - smoothstep(tickH, tickH + 0.003f, ay));
            ticks = max(ticks, th);
        }
        [unroll]
        for (int m = 1; m <= 5; ++m)
        {
            float yd = -0.095f * (float)m;
            float halfW = 0.072f - 0.009f * (float)m;
            float dropBar = (1.0f - smoothstep(0.0016f, 0.0032f, abs(e.y - yd))) * (1.0f - smoothstep(halfW, halfW + 0.003f, ax));
            ticks = max(ticks, dropBar);
        }

        float coreMask = saturate(max(max(fineH, fineV), max(max(postH, postV), ticks))) * inGlass;
        float haloH = (1.0f - smoothstep(0.0032f, 0.0060f, ay)) * step(0.018f, ax) * step(ax, 0.44f);
        float haloV = (1.0f - smoothstep(0.0032f, 0.0060f, ax)) * step(0.018f, ay) * step(e.y, 0.56f) * step(-0.68f, e.y);
        float haloMask = saturate(max(haloH, haloV)) * (1.0f - coreMask) * inGlass;

        float bezel = (1.0f - smoothstep(0.010f, 0.024f, abs(r - 0.965f))) * 0.45f;
        float maskA = max(outside, glassVig);
        float retA = saturate(coreMask * 0.94f + haloMask * 0.24f);
        optAlpha = saturate(max(maskA, max(retA, bezel)));
        float3 retCol = lerp(float3(0.94f, 0.90f, 0.78f), float3(0.02f, 0.02f, 0.02f), saturate(coreMask * 1.15f));
        float3 bezelCol = float3(0.10f, 0.09f, 0.06f);
        optCol = lerp(float3(0.0f, 0.0f, 0.0f), bezelCol, bezel * (1.0f - outside));
        optCol = lerp(optCol, retCol, saturate(retA / max(optAlpha, 0.001f)));
    }
    else if (Center.z < 2.5f)
    {
        // Shape 2: RectangularVisorSlit (Armored WWI Tank Horizontal Visor Slit + Subtle Tank Stadia Ticks)
        float2 halfExt = float2(0.96f, 0.34f);
        float cornerR = 0.055f;
        float2 q = abs(e) - (halfExt - cornerR);
        float sdf = length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - cornerR;

        float outside = smoothstep(-0.008f, 0.012f, sdf);
        float bevelBand = (1.0f - smoothstep(0.000f, 0.024f, abs(sdf + 0.010f))) * (1.0f - outside);
        float innerEdgeShadow = smoothstep(-0.085f, -0.006f, sdf) * (1.0f - outside) * 0.26f;
        float inSlit = 1.0f - outside;

        // Subtle vanilla tank center stadia & range ticks
        float fineH = (1.0f - smoothstep(0.0018f, 0.0036f, ay)) * step(0.024f, ax) * step(ax, 0.36f);
        float fineV = (1.0f - smoothstep(0.0018f, 0.0036f, ax)) * step(-0.23f, e.y) * step(e.y, -0.024f);
        float ticks = 0.0f;
        [unroll]
        for (int k = 1; k <= 3; ++k)
        {
            float dxT = 0.10f * (float)k;
            float th = (1.0f - smoothstep(0.0018f, 0.0036f, abs(ax - dxT))) * (1.0f - smoothstep(0.014f, 0.018f, ay));
            ticks = max(ticks, th);
        }
        float drop1 = (1.0f - smoothstep(0.0018f, 0.0036f, abs(e.y + 0.10f))) * (1.0f - smoothstep(0.032f, 0.036f, ax));
        float drop2 = (1.0f - smoothstep(0.0018f, 0.0036f, abs(e.y + 0.18f))) * (1.0f - smoothstep(0.022f, 0.026f, ax));
        ticks = max(ticks, max(drop1, drop2));

        float coreMask = saturate(max(max(fineH, fineV), ticks)) * inSlit;
        float haloMask = saturate(
            (1.0f - smoothstep(0.0034f, 0.0062f, ay)) * step(0.024f, ax) * step(ax, 0.36f) +
            (1.0f - smoothstep(0.0034f, 0.0062f, ax)) * step(-0.23f, e.y) * step(e.y, -0.024f)) * (1.0f - coreMask) * inSlit;

        float plateA = max(outside, max(innerEdgeShadow, bevelBand * 0.85f));
        float retA = saturate(coreMask * 0.90f + haloMask * 0.25f);
        optAlpha = saturate(max(plateA, retA));
        float3 steelCol = lerp(float3(0.012f, 0.014f, 0.015f), float3(0.075f, 0.078f, 0.072f), bevelBand);
        float3 retCol = lerp(float3(0.95f, 0.92f, 0.82f), float3(0.02f, 0.02f, 0.02f), saturate(coreMask * 1.15f));
        optCol = lerp(steelCol, retCol, saturate(retA / max(optAlpha, 0.001f)));
    }
    else if (Center.z < 3.5f)
    {
        // Shape 3: DualTubeBinocular (Dual Overlapping Figure-8 Binoculars + Rangefinder Graduation Ticks)
        float rLeft  = length(e - float2(-0.21f, 0.0f)) / 0.79f;
        float rRight = length(e - float2( 0.21f, 0.0f)) / 0.79f;
        float r = min(rLeft, rRight);
        float outside = smoothstep(0.955f, 1.000f, r);
        float glassVig = smoothstep(0.72f, 0.96f, r) * 0.24f;
        float inGlass = 1.0f - outside;

        float fineH = (1.0f - smoothstep(0.0015f, 0.0030f, ay)) * step(ax, 0.82f);
        float fineV = (1.0f - smoothstep(0.0015f, 0.0030f, ax)) * step(e.y, 0.48f) * step(-0.26f, e.y);

        float stadia = 0.0f;
        [unroll]
        for (int k = 1; k <= 9; ++k)
        {
            float d = 0.085f * (float)k;
            float halfH = ((k & 1) == 0) ? 0.030f : 0.016f;
            float th = (1.0f - smoothstep(0.0015f, 0.0030f, abs(ax - d))) * (1.0f - smoothstep(halfH, halfH + 0.003f, ay));
            stadia = max(stadia, th);
        }
        [unroll]
        for (int m = 1; m <= 5; ++m)
        {
            float dv = 0.080f * (float)m;
            float tv = (1.0f - smoothstep(0.0015f, 0.0030f, abs(ay - dv))) *
                       step(-0.25f, e.y) * step(e.y, 0.45f) *
                       (1.0f - smoothstep(0.016f, 0.020f, ax));
            stadia = max(stadia, tv);
        }

        float coreMask = saturate(max(max(fineH, fineV), stadia)) * inGlass;
        float haloMask = saturate(
            (1.0f - smoothstep(0.0030f, 0.0056f, ay)) * step(ax, 0.82f) +
            (1.0f - smoothstep(0.0030f, 0.0056f, ax)) * step(e.y, 0.48f) * step(-0.26f, e.y)) * (1.0f - coreMask) * inGlass;

        float maskA = max(outside, glassVig);
        float retA = saturate(coreMask * 0.94f + haloMask * 0.26f);
        optAlpha = saturate(max(maskA, retA));
        float3 retCol = lerp(float3(0.95f, 0.93f, 0.84f), float3(0.02f, 0.02f, 0.02f), saturate(coreMask * 1.15f));
        optCol = lerp(float3(0.0f, 0.0f, 0.0f), retCol, saturate(retA / max(optAlpha, 0.001f)));
    }
    else
    {
        // Shape 4: DownwardBombSight (Zeppelin / Airship Circular Downward Bomb-Sight Ring, Cross-Wires & Drift Ladder)
        float r = length(e);
        float outside = smoothstep(0.960f, 1.000f, r);
        float glassVig = smoothstep(0.74f, 0.96f, r) * 0.22f;
        float inGlass = 1.0f - outside;
        float brassRim = (1.0f - smoothstep(0.008f, 0.020f, abs(r - 0.968f))) * 0.85f;

        float ringCenter = 1.0f - smoothstep(0.0020f, 0.0040f, abs(r - 0.042f));
        float ringInner  = 1.0f - smoothstep(0.0022f, 0.0044f, abs(r - 0.280f));
        float ringOuter  = 1.0f - smoothstep(0.0024f, 0.0046f, abs(r - 0.620f));
        float crossH     = (1.0f - smoothstep(0.0018f, 0.0036f, ay)) * step(ax, 0.94f);
        float crossV     = (1.0f - smoothstep(0.0018f, 0.0036f, ax)) * step(ay, 0.94f);
        float driftRails = (1.0f - smoothstep(0.0016f, 0.0032f, abs(ax - 0.095f))) * step(ay, 0.56f);

        float ladder = 0.0f;
        [unroll]
        for (int n = 1; n <= 3; ++n)
        {
            float yRung = 0.18f * (float)n;
            float halfW = 0.175f - 0.022f * (float)n;
            float rung = (1.0f - smoothstep(0.0018f, 0.0036f, abs(ay - yRung))) * (1.0f - smoothstep(halfW, halfW + 0.004f, ax));
            ladder = max(ladder, rung);
        }

        float coreMask = saturate(max(max(max(ringCenter, ringInner), ringOuter), max(max(crossH, crossV), max(driftRails, ladder)))) * inGlass;
        float haloMask = saturate(
            (1.0f - smoothstep(0.0036f, 0.0068f, ay)) * step(ax, 0.94f) +
            (1.0f - smoothstep(0.0036f, 0.0068f, ax)) * step(ay, 0.94f) +
            (1.0f - smoothstep(0.0044f, 0.0076f, abs(r - 0.280f)))) * (1.0f - coreMask) * inGlass;

        float maskA = max(outside, max(glassVig, brassRim));
        float retA = saturate(coreMask * 0.92f + haloMask * 0.30f);
        optAlpha = saturate(max(maskA, retA));
        float3 housingCol = lerp(float3(0.0f, 0.0f, 0.0f), float3(0.32f, 0.25f, 0.12f), brassRim * (1.0f - outside));
        float3 wireCol = lerp(float3(0.96f, 0.90f, 0.72f), float3(0.04f, 0.04f, 0.03f), saturate(coreMask * 1.10f));
        optCol = lerp(housingCol, wireCol, saturate(retA / max(optAlpha, 0.001f)));
    }

    float effOptAlpha = saturate(optAlpha * shapeAlpha);
    float finalAlpha = saturate(max(baseAlpha, effOptAlpha));
    float3 finalCol = (finalAlpha > 0.001f)
        ? lerp(float3(0.0f, 0.0f, 0.0f), optCol, saturate(effOptAlpha / finalAlpha))
        : float3(0.0f, 0.0f, 0.0f);
    return float4(finalCol, finalAlpha);
}
)";

float SmoothStep(float edge0, float edge1, float x) noexcept {
    if (edge1 <= edge0) return (x >= edge1) ? 1.0f : 0.0f;
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 7-segment bitmask: bit0=a(top), bit1=b(top-right), bit2=c(bot-right), bit3=d(bot),
//                    bit4=e(bot-left), bit5=f(top-left), bit6=g(mid)
uint8_t GetSevenSegMask(char ch) noexcept {
    switch (ch) {
    case '0': return 0b0111111;
    case '1': return 0b0000110;
    case '2': return 0b1011011;
    case '3': return 0b1001111;
    case '4': return 0b1100110;
    case '5': return 0b1101101;
    case '6': return 0b1111101;
    case '7': return 0b0000111;
    case '8': return 0b1111111;
    case '9': return 0b1101111;
    case '-': return 0b1000000;
    default:  return 0;
    }
}

// Compact 3x5 bitmap glyph (15 bits, row 0 = top -> row 4 = bottom, bit 2 = left -> bit 0 = right)
uint16_t GetMiniGlyph3x5(char ch) noexcept {
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    switch (ch) {
    case '0': return 0b111'101'101'101'111;
    case '1': return 0b010'110'010'010'111;
    case '2': return 0b111'001'111'100'111;
    case '3': return 0b111'001'111'001'111;
    case '4': return 0b101'101'111'001'001;
    case '5': return 0b111'100'111'001'111;
    case '6': return 0b111'100'111'101'111;
    case '7': return 0b111'001'001'010'010;
    case '8': return 0b111'101'111'101'111;
    case '9': return 0b111'101'111'001'111;
    case 'A': return 0b010'101'111'101'101;
    case 'B': return 0b110'101'110'101'110;
    case 'C': return 0b011'100'100'100'011;
    case 'D': return 0b110'101'101'101'110;
    case 'E': return 0b111'100'110'100'111;
    case 'F': return 0b111'100'110'100'100;
    case 'G': return 0b011'100'101'101'011;
    case 'H': return 0b101'101'111'101'101;
    case 'I': return 0b111'010'010'010'111;
    case 'J': return 0b001'001'001'101'010;
    case 'K': return 0b101'101'110'101'101;
    case 'L': return 0b100'100'100'100'111;
    case 'M': return 0b101'111'111'101'101;
    case 'N': return 0b111'101'101'101'101;
    case 'O': return 0b010'101'101'101'010;
    case 'P': return 0b110'101'110'100'100;
    case 'Q': return 0b010'101'101'111'011;
    case 'R': return 0b110'101'110'101'101;
    case 'S': return 0b011'100'010'001'110;
    case 'T': return 0b111'010'010'010'010;
    case 'U': return 0b101'101'101'101'111;
    case 'V': return 0b101'101'101'101'010;
    case 'W': return 0b101'101'111'111'101;
    case 'X': return 0b101'101'010'101'101;
    case 'Y': return 0b101'101'010'010'010;
    case 'Z': return 0b111'001'010'100'111;
    case '-': return 0b000'000'111'000'000;
    case '+': return 0b000'010'111'010'000;
    case '.': return 0b000'000'000'000'010;
    case ':': return 0b000'010'000'010'000;
    case '/': return 0b001'001'010'100'100;
    case '%': return 0b101'001'010'100'101;
    case '_': return 0b000'000'000'000'111;
    default:  return 0;
    }
}

XMFLOAT4 ScaleAlpha(const XMFLOAT4& c, float alphaMul) noexcept {
    return XMFLOAT4(c.x, c.y, c.z, std::clamp(c.w * alphaMul, 0.0f, 1.0f));
}

} // namespace

VRHudOverlay::~VRHudOverlay() {
    Shutdown();
}

bool VRHudOverlay::Initialize(ID3D11Device* device) {
    if (m_initialized) return true;
    if (!device) return false;

    const UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_PACK_MATRIX_ROW_MAJOR;
    ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;

    HRESULT hr = D3DCompile(
        g_hud3DShaderHLSL, std::strlen(g_hud3DShaderHLSL), nullptr, nullptr, nullptr,
        "VSMain", "vs_5_0", compileFlags, 0, &vsBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) {
            bf1vr::Log(std::string("[VRHudOverlay ERROR] 3D VS compile: ") +
                       static_cast<const char*>(errBlob->GetBufferPointer()));
        }
        return false;
    }

    hr = D3DCompile(
        g_hud3DShaderHLSL, std::strlen(g_hud3DShaderHLSL), nullptr, nullptr, nullptr,
        "PSMain", "ps_5_0", compileFlags, 0, &psBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) {
            bf1vr::Log(std::string("[VRHudOverlay ERROR] 3D PS compile: ") +
                       static_cast<const char*>(errBlob->GetBufferPointer()));
        }
        return false;
    }

    if (FAILED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_triVS)) ||
        FAILED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_triPS)))
    {
        bf1vr::Log("[VRHudOverlay ERROR] Failed to create 3D overlay shaders.");
        return false;
    }

    D3D11_INPUT_ELEMENT_DESC triLayoutDesc[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, offsetof(HudColorVertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(HudColorVertex, col), D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    if (FAILED(device->CreateInputLayout(triLayoutDesc, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_triLayout))) {
        return false;
    }

    ComPtr<ID3DBlob> vigVsBlob, vigPsBlob;
    hr = D3DCompile(
        g_vignetteShaderHLSL, std::strlen(g_vignetteShaderHLSL), nullptr, nullptr, nullptr,
        "VSMain", "vs_5_0", compileFlags, 0, &vigVsBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) {
            bf1vr::Log(std::string("[VRHudOverlay ERROR] Vignette VS compile: ") +
                       static_cast<const char*>(errBlob->GetBufferPointer()));
        }
        return false;
    }

    hr = D3DCompile(
        g_vignetteShaderHLSL, std::strlen(g_vignetteShaderHLSL), nullptr, nullptr, nullptr,
        "PSMain", "ps_5_0", compileFlags, 0, &vigPsBlob, &errBlob);
    if (FAILED(hr)) {
        if (errBlob) {
            bf1vr::Log(std::string("[VRHudOverlay ERROR] Vignette PS compile: ") +
                       static_cast<const char*>(errBlob->GetBufferPointer()));
        }
        return false;
    }

    if (FAILED(device->CreateVertexShader(vigVsBlob->GetBufferPointer(), vigVsBlob->GetBufferSize(), nullptr, &m_vignetteVS)) ||
        FAILED(device->CreatePixelShader(vigPsBlob->GetBufferPointer(), vigPsBlob->GetBufferSize(), nullptr, &m_vignettePS)))
    {
        bf1vr::Log("[VRHudOverlay ERROR] Failed to create Vignette shaders.");
        return false;
    }

    D3D11_INPUT_ELEMENT_DESC vigLayoutDesc[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(VignetteVertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(VignetteVertex, uv),  D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    if (FAILED(device->CreateInputLayout(vigLayoutDesc, 2, vigVsBlob->GetBufferPointer(), vigVsBlob->GetBufferSize(), &m_vignetteLayout))) {
        return false;
    }

    D3D11_BUFFER_DESC dynVbDesc{};
    dynVbDesc.ByteWidth = sizeof(HudColorVertex) * m_vertexCapacity;
    dynVbDesc.Usage = D3D11_USAGE_DYNAMIC;
    dynVbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    dynVbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&dynVbDesc, nullptr, &m_dynamicTriVB))) {
        return false;
    }

    D3D11_BUFFER_DESC cb3dDesc{};
    cb3dDesc.ByteWidth = sizeof(Hud3DConstantBuffer);
    cb3dDesc.Usage = D3D11_USAGE_DYNAMIC;
    cb3dDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb3dDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cb3dDesc, nullptr, &m_cb3D))) {
        return false;
    }

    D3D11_BUFFER_DESC cbVigDesc{};
    cbVigDesc.ByteWidth = sizeof(VignetteConstantBuffer);
    cbVigDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbVigDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbVigDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cbVigDesc, nullptr, &m_cbVignette))) {
        return false;
    }

    const VignetteVertex quadVerts[4] = {
        { XMFLOAT2(-1.0f,  1.0f), XMFLOAT2(0.0f, 0.0f) },
        { XMFLOAT2( 1.0f,  1.0f), XMFLOAT2(1.0f, 0.0f) },
        { XMFLOAT2( 1.0f, -1.0f), XMFLOAT2(1.0f, 1.0f) },
        { XMFLOAT2(-1.0f, -1.0f), XMFLOAT2(0.0f, 1.0f) }
    };
    D3D11_BUFFER_DESC qvbDesc{};
    qvbDesc.ByteWidth = sizeof(quadVerts);
    qvbDesc.Usage = D3D11_USAGE_IMMUTABLE;
    qvbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA qvbInit{ quadVerts };
    if (FAILED(device->CreateBuffer(&qvbDesc, &qvbInit, &m_quadVB))) {
        return false;
    }

    const WORD quadIdx[6] = { 0, 1, 2, 0, 2, 3 };
    D3D11_BUFFER_DESC qibDesc{};
    qibDesc.ByteWidth = sizeof(quadIdx);
    qibDesc.Usage = D3D11_USAGE_IMMUTABLE;
    qibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA qibInit{ quadIdx };
    if (FAILED(device->CreateBuffer(&qibDesc, &qibInit, &m_quadIB))) {
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device->CreateBlendState(&bd, &m_blendState))) {
        return false;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    if (FAILED(device->CreateRasterizerState(&rd, &m_rasterizerState))) {
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(device->CreateDepthStencilState(&dsd, &m_depthStencilState))) {
        return false;
    }

    m_triVerts.reserve(2048);
    m_initialized = true;
    bf1vr::Log("[VRHudOverlay] Procedural 3D diegetic HUD, 3D reticle, and Comfort Vignette initialized.");
    return true;
}

void VRHudOverlay::Shutdown() {
    m_triVS.Reset();
    m_triPS.Reset();
    m_triLayout.Reset();
    m_dynamicTriVB.Reset();
    m_cb3D.Reset();
    m_vignetteVS.Reset();
    m_vignettePS.Reset();
    m_vignetteLayout.Reset();
    m_quadVB.Reset();
    m_quadIB.Reset();
    m_cbVignette.Reset();
    m_blendState.Reset();
    m_rasterizerState.Reset();
    m_depthStencilState.Reset();
    m_triVerts.clear();
    m_vertexCount = 0;
    m_vignetteCurrentAlpha = 0.0f;
    m_rollVignetteCurrentAlpha = 0.0f;
    m_opticalScopeVignetteAlpha = 0.0f;
    m_wristVisibilityAlpha = 0.22f;
    m_initialized = false;
}

void VRHudOverlay::AppendPanelQuad(
    const XMMATRIX& panelToStage,
    float x0, float y0, float x1, float y1, float zOff,
    const XMFLOAT4& col)
{
    if (m_triVerts.size() + 6 > m_vertexCapacity) return;

    auto xform = [&](float x, float y) -> XMFLOAT3 {
        XMFLOAT3 out{};
        XMStoreFloat3(&out, XMVector4Transform(XMVectorSet(x, y, zOff, 1.0f), panelToStage));
        return out;
    };

    const XMFLOAT3 p0 = xform(x0, y1); // top-left
    const XMFLOAT3 p1 = xform(x1, y1); // top-right
    const XMFLOAT3 p2 = xform(x1, y0); // bottom-right
    const XMFLOAT3 p3 = xform(x0, y0); // bottom-left

    m_triVerts.push_back({ p0, col });
    m_triVerts.push_back({ p1, col });
    m_triVerts.push_back({ p2, col });
    m_triVerts.push_back({ p0, col });
    m_triVerts.push_back({ p2, col });
    m_triVerts.push_back({ p3, col });
}

void VRHudOverlay::AppendPanelBorder(
    const XMMATRIX& panelToStage,
    float x0, float y0, float x1, float y1, float t, float zOff,
    const XMFLOAT4& col)
{
    AppendPanelQuad(panelToStage, x0, y1 - t, x1, y1, zOff, col); // top
    AppendPanelQuad(panelToStage, x0, y0, x1, y0 + t, zOff, col); // bottom
    AppendPanelQuad(panelToStage, x0, y0 + t, x0 + t, y1 - t, zOff, col); // left
    AppendPanelQuad(panelToStage, x1 - t, y0 + t, x1, y1 - t, zOff, col); // right
}

void VRHudOverlay::AppendSevenSegDigit(
    const XMMATRIX& panelToStage,
    char ch,
    float x, float y, float w, float h, float t, float zOff,
    const XMFLOAT4& col)
{
    const uint8_t mask = GetSevenSegMask(ch);
    if (mask == 0) return;

    const float halfH = h * 0.5f;
    const float halfT = t * 0.5f;
    const float gap = t * 0.25f;

    // a: top horizontal
    if (mask & (1u << 0)) AppendPanelQuad(panelToStage, x + gap, y + h - t, x + w - gap, y + h, zOff, col);
    // b: upper-right vertical
    if (mask & (1u << 1)) AppendPanelQuad(panelToStage, x + w - t, y + halfH + gap, x + w, y + h - gap, zOff, col);
    // c: lower-right vertical
    if (mask & (1u << 2)) AppendPanelQuad(panelToStage, x + w - t, y + gap, x + w, y + halfH - gap, zOff, col);
    // d: bottom horizontal
    if (mask & (1u << 3)) AppendPanelQuad(panelToStage, x + gap, y, x + w - gap, y + t, zOff, col);
    // e: lower-left vertical
    if (mask & (1u << 4)) AppendPanelQuad(panelToStage, x, y + gap, x + t, y + halfH - gap, zOff, col);
    // f: upper-left vertical
    if (mask & (1u << 5)) AppendPanelQuad(panelToStage, x, y + halfH + gap, x + t, y + h - gap, zOff, col);
    // g: middle horizontal
    if (mask & (1u << 6)) AppendPanelQuad(panelToStage, x + gap, y + halfH - halfT, x + w - gap, y + halfH + halfT, zOff, col);
}

void VRHudOverlay::AppendSevenSegText(
    const XMMATRIX& panelToStage,
    const char* text,
    float rightX, float bottomY, float digitW, float digitH, float spacing, float thickness, float zOff,
    const XMFLOAT4& col)
{
    if (!text) return;
    const size_t len = std::strlen(text);
    if (len == 0) return;

    float curX = rightX - digitW;
    for (int i = static_cast<int>(len) - 1; i >= 0; --i) {
        AppendSevenSegDigit(panelToStage, text[static_cast<size_t>(i)], curX, bottomY, digitW, digitH, thickness, zOff, col);
        curX -= (digitW + spacing);
    }
}

void VRHudOverlay::AppendSevenSegNumber(
    const XMMATRIX& panelToStage,
    int32_t value,
    int minDigits,
    float rightX, float bottomY, float digitW, float digitH, float spacing, float thickness, float zOff,
    const XMFLOAT4& col)
{
    int32_t clamped = std::clamp(value, -999, 9999);
    std::string text = std::to_string(clamped);
    while (static_cast<int>(text.size()) < minDigits) {
        text.insert(text.begin(), '0');
    }

    AppendSevenSegText(panelToStage, text.c_str(), rightX, bottomY, digitW, digitH, spacing, thickness, zOff, col);
}

void VRHudOverlay::AppendMiniText(
    const XMMATRIX& panelToStage,
    const char* text,
    float startX, float bottomY, float pixelSize, float zOff,
    const XMFLOAT4& col)
{
    if (!text || !(pixelSize > 0.0f)) return;
    float curX = startX;
    for (const char* p = text; *p != '\0'; ++p) {
        const uint16_t bits = GetMiniGlyph3x5(*p);
        if (bits != 0) {
            for (int row = 0; row < 5; ++row) {
                const float y0 = bottomY + static_cast<float>(4 - row) * pixelSize;
                const float y1 = y0 + pixelSize;
                for (int c = 0; c < 3; ++c) {
                    const int bitIdx = (4 - row) * 3 + (2 - c);
                    if (bits & (1u << bitIdx)) {
                        const float x0 = curX + static_cast<float>(c) * pixelSize;
                        AppendPanelQuad(panelToStage, x0, y0, x0 + pixelSize, y1, zOff, col);
                    }
                }
            }
        }
        curX += pixelSize * 4.0f;
    }
}

void VRHudOverlay::BuildInHmdDebugPanel(
    const HudOverlayFrameData& data,
    const XMMATRIX& wristPanelToStage)
{
    if (!data.showInHmdDebugPanel) return;

    // Mount cleanly right above the Left-Wrist Tactical HUD (+0.062m Y)
    const XMMATRIX dbgToStage = XMMatrixTranslation(0.0f, 0.062f, 0.002f) * wristPanelToStage;

    const float hw = 0.058f; // 11.6cm wide
    const float hh = 0.027f; // 5.4cm tall
    const float px = 0.00125f; // crisp 3x5 bitmap pixel size (1.25mm)

    const XMFLOAT4 bgCol     = XMFLOAT4(0.02f, 0.04f, 0.06f, 0.88f);
    const XMFLOAT4 borderCol = XMFLOAT4(0.18f, 0.85f, 0.98f, 0.94f);
    const XMFLOAT4 okCol     = XMFLOAT4(0.20f, 0.95f, 0.45f, 0.96f);
    const XMFLOAT4 warnCol   = XMFLOAT4(0.98f, 0.72f, 0.16f, 0.96f);
    const XMFLOAT4 dimCol    = XMFLOAT4(0.22f, 0.26f, 0.30f, 0.82f);
    const XMFLOAT4 litBtnCol = XMFLOAT4(0.18f, 0.95f, 0.98f, 0.98f);
    const XMFLOAT4 textCol   = XMFLOAT4(0.92f, 0.96f, 1.00f, 0.98f);

    AppendPanelQuad(dbgToStage, -hw, -hh, hw, hh, 0.0f, bgCol);
    AppendPanelBorder(dbgToStage, -hw, -hh, hw, hh, 0.0012f, 0.0003f, borderCol);

    // Row 1 (top): XR Profile | Focus (FOC/VIS) | Input (NATV/SCAN) | Arm (IK/ANIM)
    const float r1Y = hh - 0.0095f;
    AppendMiniText(dbgToStage, data.xrProfileTag[0] ? data.xrProfileTag : "XR", -hw + 0.004f, r1Y, px, 0.0008f, borderCol);
    AppendMiniText(dbgToStage, data.xrFocused ? "FOC" : "VIS", -hw + 0.036f, r1Y, px, 0.0008f, data.xrFocused ? okCol : warnCol);
    AppendMiniText(dbgToStage, data.nativeInputActive ? "NATV" : "SCAN", -hw + 0.056f, r1Y, px, 0.0008f, data.nativeInputActive ? okCol : warnCol);
    AppendMiniText(dbgToStage, data.armIkActive ? "IK" : "ANM", hw - 0.020f, r1Y, px, 0.0008f, data.armIkActive ? okCol : warnCol);

    // Row 2: Live Lit Button Matrix (10 buttons: A B X Y L3 R3 LT RT LG RG)
    struct BtnBadge { const char* label; uint32_t bit; };
    const BtnBadge badges[10] = {
        { "A",  kHudBtnA  }, { "B",  kHudBtnB  }, { "X",  kHudBtnX  }, { "Y",  kHudBtnY  }, { "L3", kHudBtnL3 },
        { "R3", kHudBtnR3 }, { "LT", kHudBtnLT }, { "RT", kHudBtnRT }, { "LG", kHudBtnLG }, { "RG", kHudBtnRG }
    };
    const float btnW = 0.0145f;
    const float btnH = 0.0085f;
    const float btnGap = 0.0018f;
    const float gridX0 = -hw + 0.004f;
    for (int i = 0; i < 10; ++i) {
        const int row = i / 5;
        const int col = i % 5;
        const float x0 = gridX0 + col * (btnW + btnGap);
        const float y0 = (row == 0) ? 0.0045f : -0.0060f;
        const bool down = (data.liveButtonBits & badges[i].bit) != 0;
        AppendPanelQuad(dbgToStage, x0, y0, x0 + btnW, y0 + btnH, 0.0005f, down ? litBtnCol : dimCol);
        AppendMiniText(
            dbgToStage, badges[i].label,
            x0 + 0.0022f, y0 + 0.0014f, px * 0.88f, 0.0009f,
            down ? XMFLOAT4(0.02f, 0.04f, 0.05f, 1.0f) : textCol);
    }

    // Right side of Row 2: Left & Right 2D Thumbstick boxes
    auto drawStickBox = [&](float cx, float cy, float halfS, const XrVector2f& stick, const XMFLOAT4& dotCol) {
        AppendPanelQuad(dbgToStage, cx - halfS, cy - halfS, cx + halfS, cy + halfS, 0.0004f, XMFLOAT4(0.08f, 0.11f, 0.14f, 0.90f));
        AppendPanelBorder(dbgToStage, cx - halfS, cy - halfS, cx + halfS, cy + halfS, 0.0007f, 0.0006f, borderCol);
        const float dx = std::clamp(stick.x, -1.0f, 1.0f) * (halfS - 0.0016f);
        const float dy = std::clamp(stick.y, -1.0f, 1.0f) * (halfS - 0.0016f);
        const float dr = 0.0018f;
        AppendPanelQuad(dbgToStage, cx + dx - dr, cy + dy - dr, cx + dx + dr, cy + dy + dr, 0.0009f, dotCol);
    };
    drawStickBox(hw - 0.024f, 0.0030f, 0.0085f, data.leftStick,  okCol);
    drawStickBox(hw - 0.0085f, 0.0030f, 0.0085f, data.rightStick, warnCol);

    // Row 3 (bottom): Subsystem Pips (TORSO / RAY) + Last Triggered Action
    const float r3Y = -hh + 0.0040f;
    AppendMiniText(dbgToStage, "T", -hw + 0.004f, r3Y, px, 0.0008f, data.torsoHiddenActive ? okCol : dimCol);
    AppendMiniText(dbgToStage, "R", -hw + 0.012f, r3Y, px, 0.0008f, data.rayCasterActive ? okCol : warnCol);
    AppendMiniText(dbgToStage, "ACT:", -hw + 0.024f, r3Y, px, 0.0008f, borderCol);
    AppendMiniText(dbgToStage, data.lastActionTag[0] ? data.lastActionTag : "---", -hw + 0.045f, r3Y, px, 0.0008f, textCol);
}

void VRHudOverlay::BuildFloatingDebugPanel(const HudOverlayFrameData& data) {
    if (!data.showInHmdDebugPanel) return;

    // Float cleanly in front-left of HMD while mounted (no wrist HUD shown)
    const XMMATRIX hmdToStage = math::PoseToMatrix(data.hmdStagePose);
    const XMMATRIX virtualWrist =
        XMMatrixScaling(2.15f, 2.15f, 1.0f) *
        XMMatrixRotationY(0.18f) *
        XMMatrixTranslation(-0.22f, -0.175f, -0.82f) *
        hmdToStage;
    BuildInHmdDebugPanel(data, virtualWrist);
}

void VRHudOverlay::BuildVehicleChordCrossOverlay(
    const HudOverlayFrameData& data,
    const XMMATRIX& panelToStage,
    bool placeOnRightSide)
{
    if (!data.vehicleRightChordHeld && !data.vehicleLeftChordHeld) return;

    auto formatSlotCard = [&](int slotIdx, const char* fallback) -> std::string {
        std::string s = std::to_string(slotIdx + 1) + ":";
        const char* raw = (slotIdx >= 0 && slotIdx < 4) ? data.vehicleSlotLabels[slotIdx] : "";
        const char* src = (raw != nullptr && raw[0] != '\0') ? raw : fallback;
        size_t count = 0;
        while (src[count] != '\0' && count < 5) {
            s.push_back(src[count]);
            ++count;
        }
        return s;
    };

    auto drawCross = [&](
        const XMMATRIX& crossToStage,
        const char* hubTag,
        uint8_t activeDir,
        const std::string& upLabel,
        const std::string& rightLabel,
        const std::string& downLabel,
        const std::string& leftLabel,
        bool downDimmed,
        bool downPulsingAmber)
    {
        const XMFLOAT4 hubBg      = XMFLOAT4(0.045f, 0.050f, 0.048f, 0.92f);
        const XMFLOAT4 brassRim   = XMFLOAT4(0.84f, 0.68f, 0.30f, 0.95f);
        const XMFLOAT4 dimBorder  = XMFLOAT4(0.54f, 0.46f, 0.26f, 0.84f);
        const XMFLOAT4 cardBg     = XMFLOAT4(0.032f, 0.038f, 0.040f, 0.90f);
        const XMFLOAT4 litBg      = XMFLOAT4(0.88f, 0.68f, 0.22f, 0.96f);
        const XMFLOAT4 litBorder  = XMFLOAT4(1.00f, 0.95f, 0.80f, 1.00f);
        const XMFLOAT4 ivoryText  = XMFLOAT4(0.93f, 0.90f, 0.81f, 0.96f);
        const XMFLOAT4 dimText    = XMFLOAT4(0.46f, 0.46f, 0.44f, 0.72f);
        const XMFLOAT4 darkText   = XMFLOAT4(0.03f, 0.03f, 0.03f, 1.00f);
        const XMFLOAT4 arrowDim   = XMFLOAT4(0.68f, 0.56f, 0.28f, 0.82f);
        const XMFLOAT4 arrowLit   = XMFLOAT4(1.00f, 0.86f, 0.34f, 1.00f);

        // Center hub medallion ("RG" or "LG")
        const float hubH = 0.0105f;
        AppendPanelQuad(crossToStage, -hubH, -hubH, hubH, hubH, 0.0002f, hubBg);
        AppendPanelBorder(crossToStage, -hubH, -hubH, hubH, hubH, 0.0012f, 0.0005f, brassRim);
        const float hubPx = 0.00145f;
        const float hubTxtW = static_cast<float>(std::strlen(hubTag)) * (hubPx * 4.0f) - hubPx;
        AppendMiniText(crossToStage, hubTag, -hubTxtW * 0.5f, -hubPx * 2.5f, hubPx, 0.0009f, ivoryText);

        // Tiny directional pointer bars connecting hub -> 4 cards
        AppendPanelQuad(crossToStage, -0.0014f,  hubH + 0.0015f,  0.0014f,  hubH + 0.0068f, 0.0005f, (activeDir == 1u) ? arrowLit : arrowDim); // Up
        AppendPanelQuad(crossToStage, -0.0014f, -hubH - 0.0068f,  0.0014f, -hubH - 0.0015f, 0.0005f, (activeDir == 3u) ? arrowLit : arrowDim); // Down
        AppendPanelQuad(crossToStage,  hubH + 0.0015f, -0.0014f,  hubH + 0.0068f,  0.0014f, 0.0005f, (activeDir == 2u) ? arrowLit : arrowDim); // Right
        AppendPanelQuad(crossToStage, -hubH - 0.0068f, -0.0014f, -hubH - 0.0015f,  0.0014f, 0.0005f, (activeDir == 4u) ? arrowLit : arrowDim); // Left

        const float cardHW = 0.0285f;
        const float cardHH = 0.0092f;
        const float txtPx  = 0.00135f;

        auto drawDirCard = [&](float cx, float cy, uint8_t dirCode, const std::string& lbl, bool dimmed, bool pulsing) {
            const bool isLit = (activeDir == dirCode);
            XMFLOAT4 bg = isLit ? litBg : cardBg;
            XMFLOAT4 bd = isLit ? litBorder : dimBorder;
            XMFLOAT4 tc = isLit ? darkText : (dimmed ? dimText : ivoryText);
            if (pulsing) {
                const float p = 0.72f + 0.28f * std::sin(m_pulseClockSeconds * 11.0f);
                bg = XMFLOAT4(0.96f, 0.68f, 0.16f, p);
                bd = litBorder;
                tc = darkText;
            }

            AppendPanelQuad(crossToStage, cx - cardHW, cy - cardHH, cx + cardHW, cy + cardHH, 0.0002f, bg);
            AppendPanelBorder(crossToStage, cx - cardHW, cy - cardHH, cx + cardHW, cy + cardHH, 0.0011f, 0.0005f, bd);

            const float textW = static_cast<float>(lbl.size()) * (txtPx * 4.0f) - txtPx;
            AppendMiniText(crossToStage, lbl.c_str(), cx - textW * 0.5f, cy - txtPx * 2.5f, txtPx, 0.0009f, tc);
        };

        drawDirCard( 0.0f,    0.0280f, 1u, upLabel,    false,      false);
        drawDirCard( 0.0470f, 0.0f,    2u, rightLabel, false,      false);
        drawDirCard( 0.0f,   -0.0280f, 3u, downLabel,  downDimmed, downPulsingAmber);
        drawDirCard(-0.0470f, 0.0f,    4u, leftLabel,  false,      false);
    };

    const float sideX = placeOnRightSide ? 0.132f : -0.132f;
    float curY = 0.004f;

    if (data.vehicleRightChordHeld) {
        const XMMATRIX rightCross = XMMatrixTranslation(sideX, curY, 0.002f) * panelToStage;
        drawCross(
            rightCross,
            "RG",
            data.vehicleRightChordDir,
            formatSlotCard(0, "PRI"),
            formatSlotCard(2, "GDG"),
            formatSlotCard(1, "SEC"),
            formatSlotCard(3, "UTL"),
            false,
            false);
        curY -= 0.088f;
    }

    if (data.vehicleLeftChordHeld) {
        const XMMATRIX leftCross = XMMatrixTranslation(sideX, curY, 0.002f) * panelToStage;
        drawCross(
            leftCross,
            "LG",
            data.vehicleLeftChordDir,
            "SPOT",
            "SEAT+",
            "REPAIR",
            "SEAT-",
            !data.vehicleCanSelfRepair,
            data.vehicleSelfRepairHeld);
    }
}

void VRHudOverlay::BuildMountedWeaponHud(const HudOverlayFrameData& data) {
    // Mode M (Support Mortar & Indirect Artillery): 3D Stage-Space anchor outside & above the outer top brass edge of the low-left map
    //                                               (never overlaps the circular tactical map disc!).
    // Mode A (Open-Sight Mounted Turret): 3D Weapon Sight-Side HUD anchored directly at mountedSightStagePos, billboarded toward HMD.
    // Mode B (Vehicle Driver / Cannon): HMD Lower-Right VR Sweet-Spot HUD (+0.20m right, -0.15m down, -1.05m forward, scale 1.25x).
    const bool isArtilleryMapMode = data.inDeployedMortar || data.inIndirectArtillery;
    const bool useMortarOuterTopAnchor =
        isArtilleryMapMode &&
        data.hasMortarHudAnchor &&
        std::isfinite(data.mortarHudAnchorStagePos.x) &&
        std::isfinite(data.mortarHudAnchorStagePos.y) &&
        std::isfinite(data.mortarHudAnchorStagePos.z);
    const bool useMountedSightAnchor =
        !isArtilleryMapMode &&
        !data.inVehicleDriver &&
        data.mountedWeaponVisible &&
        data.hasMountedSightAnchor;
    const bool isSweetSpotMode = !useMortarOuterTopAnchor && !useMountedSightAnchor;
    XMMATRIX panelToStage = XMMatrixIdentity();
    if (!isSweetSpotMode) {
        const XMFLOAT3& stageAnchor = useMortarOuterTopAnchor
            ? data.mortarHudAnchorStagePos
            : data.mountedSightStagePos;
        const XMVECTOR anchorPos = XMVectorSet(
            stageAnchor.x,
            stageAnchor.y,
            stageAnchor.z,
            0.0f);
        const XMVECTOR hmdPos = XMVectorSet(
            data.hmdStagePose.position.x,
            data.hmdStagePose.position.y,
            data.hmdStagePose.position.z,
            0.0f);
        XMVECTOR toEye = XMVectorSubtract(hmdPos, anchorPos);
        const float eyeDist = (std::max)(0.20f, XMVectorGetX(XMVector3Length(toEye)));
        toEye = XMVectorScale(toEye, 1.0f / eyeDist);

        XMVECTOR worldUp = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        if (std::fabs(XMVectorGetX(XMVector3Dot(toEye, worldUp))) > 0.98f) {
            worldUp = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
        }
        const XMVECTOR rightAxis = XMVector3Normalize(XMVector3Cross(worldUp, toEye));
        const XMVECTOR upAxis    = XMVector3Normalize(XMVector3Cross(toEye, rightAxis));

        const XMMATRIX billboard(
            XMVectorSetW(rightAxis, 0.0f),
            XMVectorSetW(upAxis,    0.0f),
            XMVectorSetW(toEye,     0.0f),
            XMVectorSetW(anchorPos, 1.0f));
        const float distScale = useMortarOuterTopAnchor
            ? std::clamp(eyeDist / 0.65f, 0.85f, 1.35f)
            : std::clamp(eyeDist / 0.55f, 0.72f, 1.85f);
        panelToStage = XMMatrixScaling(distScale, distScale, 1.0f) * billboard;
    } else if (isArtilleryMapMode) {
        // Fallback during 1-frame mortar/artillery anchor warm-up: keep high-left above any low-left map gaze
        const XMMATRIX hmdToStage = math::PoseToMatrix(data.hmdStagePose);
        panelToStage =
            XMMatrixScaling(1.15f, 1.15f, 1.15f) *
            XMMatrixRotationX(0.06f) *
            XMMatrixRotationY(0.18f) *
            XMMatrixTranslation(-0.26f, -0.06f, -0.95f) *
            hmdToStage;
    } else {
        const XMMATRIX hmdToStage = math::PoseToMatrix(data.hmdStagePose);
        panelToStage =
            XMMatrixScaling(1.25f, 1.25f, 1.25f) *
            XMMatrixRotationX(0.08f) *
            XMMatrixRotationY(-0.14f) *
            XMMatrixTranslation(0.20f, -0.15f, -1.05f) *
            hmdToStage;
    }

    auto xformPt = [&](float x, float y, float zOff) -> XMFLOAT3 {
        XMFLOAT3 out{};
        XMStoreFloat3(&out, XMVector4Transform(XMVectorSet(x, y, zOff, 1.0f), panelToStage));
        return out;
    };

    const XMFLOAT4 hpColGreen  = XMFLOAT4(0.24f, 0.85f, 0.44f, 0.94f);
    const XMFLOAT4 hpColBrass  = XMFLOAT4(0.88f, 0.72f, 0.32f, 0.96f); // WWI vehicle armor hull brass
    const XMFLOAT4 hpColAmber  = XMFLOAT4(0.96f, 0.66f, 0.16f, 0.95f);
    const XMFLOAT4 hpColRed    = XMFLOAT4(0.98f, 0.18f, 0.16f, 0.96f);

    const char* activeSlotLabel =
        (data.activeVehicleSlot >= 0 && data.activeVehicleSlot < 4 && data.vehicleSlotLabels[data.activeVehicleSlot][0] != '\0')
            ? data.vehicleSlotLabels[data.activeVehicleSlot]
            : nullptr;
    const char* fireLabel = (data.mountedFireTypeLabel[0] != '\0')
        ? data.mountedFireTypeLabel
        : (activeSlotLabel != nullptr
            ? activeSlotLabel
            : ((data.inVehicleDriver && !data.validWeapon) ? "DRV" : (data.mountedUsesOverheat ? "MG" : "HE")));

    const bool showSeatBadge =
        (data.totalVehicleHumanSeats > 1) ||
        data.inVehicleDriver ||
        data.hasVehicleHealth;
    const int32_t seatNum = std::clamp(data.currentVehicleSeatIndex + 1, 1, 8);
    const int32_t seatMax = std::clamp(data.totalVehicleHumanSeats, seatNum, 8);
    const std::string seatBadgeStr = "S" + std::to_string(seatNum) + "/" + std::to_string(seatMax);

    auto drawFireTypeHeaderBadge = [&](float halfW, float baseY, float alphaMul) {
        const float badgeH = 0.0135f;
        const float y0 = baseY;
        const float y1 = baseY + badgeH;
        const XMFLOAT4 badgeBg     = ScaleAlpha(XMFLOAT4(0.08f, 0.072f, 0.042f, 0.92f), alphaMul);
        const XMFLOAT4 badgeBorder = ScaleAlpha(XMFLOAT4(0.90f, 0.72f, 0.30f, 0.96f), alphaMul);
        const XMFLOAT4 labelCol    = ScaleAlpha(XMFLOAT4(1.00f, 0.84f, 0.36f, 0.99f), alphaMul);
        const XMFLOAT4 hintCol     = ScaleAlpha(XMFLOAT4(0.90f, 0.91f, 0.84f, 0.92f), alphaMul);

        AppendPanelQuad(panelToStage, -halfW, y0, halfW, y1, 0.0002f, badgeBg);
        AppendPanelBorder(panelToStage, -halfW, y0, halfW, y1, 0.0011f, 0.0005f, badgeBorder);

        const float px = 0.00165f;
        const float textY = y0 + (badgeH - px * 5.0f) * 0.5f;
        if (showSeatBadge) {
            AppendMiniText(panelToStage, fireLabel, -halfW + 0.0040f, textY, px, 0.0010f, labelCol);
            const float seatPx = 0.00145f;
            const float seatW = static_cast<float>(seatBadgeStr.size()) * (seatPx * 4.0f) - seatPx;
            AppendMiniText(panelToStage, seatBadgeStr.c_str(), halfW - 0.0038f - seatW, y0 + (badgeH - seatPx * 5.0f) * 0.5f, seatPx, 0.0010f, hintCol);
        } else if (data.mountedHasMultipleWeapons) {
            AppendMiniText(panelToStage, fireLabel, -halfW + 0.0040f, textY, px, 0.0010f, labelCol);
            const float hintPx = 0.0014f;
            const float hintW = 4.0f * (hintPx * 4.0f) - hintPx;
            AppendMiniText(panelToStage, "A:SW", halfW - 0.0038f - hintW, y0 + (badgeH - hintPx * 5.0f) * 0.5f, hintPx, 0.0010f, hintCol);
        } else {
            const float lblW = static_cast<float>(std::strlen(fireLabel)) * (px * 4.0f) - px;
            AppendMiniText(panelToStage, fireLabel, -lblW * 0.5f, textY, px, 0.0010f, labelCol);
        }
    };

    // Helper: draw compact 1..4 vehicle slot strip & optional pulsing amber REPAIR bar cleanly beneath the main HUD
    auto drawVehicleLowerStrips = [&](float halfW, float topY, float alphaMul) {
        float curTopY = topY;

        // 1. Active Self-Repair pulsing amber bar
        if (data.vehicleSelfRepairHeld) {
            const float repH = 0.0110f;
            const float ry0 = curTopY - repH;
            const float ry1 = curTopY;
            const float pulse = 0.68f + 0.32f * std::sin(m_pulseClockSeconds * 11.0f);
            const XMFLOAT4 repTrack  = ScaleAlpha(XMFLOAT4(0.10f, 0.08f, 0.04f, 0.90f), alphaMul);
            const XMFLOAT4 repBorder = ScaleAlpha(XMFLOAT4(1.00f, 0.74f, 0.18f, pulse), alphaMul);
            const XMFLOAT4 repFill   = ScaleAlpha(XMFLOAT4(0.98f, 0.68f, 0.14f, pulse * 0.92f), alphaMul);
            const XMFLOAT4 repText   = ScaleAlpha(XMFLOAT4(1.00f, 0.88f, 0.42f, 0.99f), alphaMul);

            AppendPanelQuad(panelToStage, -halfW, ry0, halfW, ry1, 0.0003f, repTrack);
            AppendPanelBorder(panelToStage, -halfW, ry0, halfW, ry1, 0.0010f, 0.0005f, repBorder);

            const float lblPx = 0.00125f;
            AppendMiniText(panelToStage, "REPAIR", -halfW + 0.0035f, ry0 + (repH - lblPx * 5.0f) * 0.5f, lblPx, 0.0010f, repText);

            const float barX0 = -halfW + 0.0365f;
            const float barX1 =  halfW - 0.0038f;
            if (barX1 > barX0 + 0.005f) {
                const float sweep = 0.20f + 0.80f * std::fmod(m_pulseClockSeconds * 0.85f, 1.0f);
                AppendPanelQuad(panelToStage, barX0, ry0 + 0.0024f, barX1, ry1 - 0.0024f, 0.0006f, ScaleAlpha(XMFLOAT4(0.18f, 0.15f, 0.09f, 0.80f), alphaMul));
                AppendPanelQuad(panelToStage, barX0, ry0 + 0.0024f, barX0 + (barX1 - barX0) * sweep, ry1 - 0.0024f, 0.0009f, repFill);
            }
            curTopY = ry0 - 0.0024f;
        }

        // 2. Compact 1..4 vehicle slot strip
        const int32_t slotCount = std::clamp(data.vehicleSlotCount, 0, 4);
        if (slotCount > 0) {
            const float stripH = 0.0112f;
            const float sy0 = curTopY - stripH;
            const float sy1 = curTopY;
            const float gap = 0.0020f;
            const float totalW = 2.0f * halfW;
            const float cellW = (totalW - gap * static_cast<float>(slotCount - 1)) / static_cast<float>(slotCount);
            const float px = (slotCount >= 4) ? 0.00100f : 0.00118f;
            const size_t maxLblChars = (slotCount >= 4) ? 3u : 4u;

            for (int32_t s = 0; s < slotCount; ++s) {
                const float cx0 = -halfW + static_cast<float>(s) * (cellW + gap);
                const float cx1 = cx0 + cellW;
                const bool isActive = (s == data.activeVehicleSlot);

                const XMFLOAT4 cBg  = ScaleAlpha(isActive ? XMFLOAT4(0.24f, 0.19f, 0.07f, 0.94f) : XMFLOAT4(0.045f, 0.052f, 0.052f, 0.84f), alphaMul);
                const XMFLOAT4 cBd  = ScaleAlpha(isActive ? XMFLOAT4(0.96f, 0.78f, 0.30f, 0.98f) : XMFLOAT4(0.42f, 0.38f, 0.24f, 0.75f), alphaMul);
                const XMFLOAT4 cTxt = ScaleAlpha(isActive ? XMFLOAT4(1.00f, 0.88f, 0.42f, 1.00f) : XMFLOAT4(0.76f, 0.76f, 0.72f, 0.88f), alphaMul);

                AppendPanelQuad(panelToStage, cx0, sy0, cx1, sy1, 0.0003f, cBg);
                AppendPanelBorder(panelToStage, cx0, sy0, cx1, sy1, 0.0009f, 0.0005f, cBd);

                std::string tag = std::to_string(s + 1);
                if (data.vehicleSlotLabels[s][0] != '\0') {
                    tag.push_back(':');
                    for (size_t k = 0; k < maxLblChars && data.vehicleSlotLabels[s][k] != '\0'; ++k) {
                        tag.push_back(data.vehicleSlotLabels[s][k]);
                    }
                }
                const float textW = static_cast<float>(tag.size()) * (px * 4.0f) - px;
                const float textX = cx0 + (std::max)(0.0015f, (cellW - textW) * 0.5f);
                const float textY = sy0 + (stripH - px * 5.0f) * 0.5f;
                AppendMiniText(panelToStage, tag.c_str(), textX, textY, px, 0.0009f, cTxt);
            }
        }
    };

    // Helper: draw vehicle HULL brass armor bar OR soldier HP bar
    auto drawHealthStrip = [&](float x0, float y0, float x1, float y1, float alphaMul, bool showHullLabel) {
        const XMFLOAT4 trackCol = ScaleAlpha(XMFLOAT4(0.14f, 0.16f, 0.16f, 0.84f), alphaMul);
        const bool useHull = data.hasVehicleHealth;
        const bool hasHp = useHull || data.validSoldier;
        float barX0 = x0;
        if (useHull && showHullLabel) {
            const float lblPx = 0.00118f;
            const XMFLOAT4 lblCol = ScaleAlpha(XMFLOAT4(0.92f, 0.78f, 0.38f, 0.95f), alphaMul);
            AppendMiniText(panelToStage, "HULL", x0, y0 + (y1 - y0 - lblPx * 5.0f) * 0.5f, lblPx, 0.0009f, lblCol);
            barX0 = x0 + 0.0225f;
        }
        AppendPanelQuad(panelToStage, barX0, y0, x1, y1, 0.0006f, trackCol);
        if (hasHp) {
            const float rawHp = useHull ? data.vehicleHealth : data.health;
            const float rawMax = useHull ? data.vehicleMaxHealth : data.maxHealth;
            const float maxHp = (rawMax > 1.0f) ? rawMax : 100.0f;
            const float hpFrac = std::clamp(rawHp / maxHp, 0.0f, 1.0f);
            XMFLOAT4 baseCol = useHull ? hpColBrass : hpColGreen;
            if (hpFrac < 0.28f) {
                const float pulse = 0.65f + 0.35f * std::sin(m_pulseClockSeconds * 9.5f);
                baseCol = XMFLOAT4(hpColRed.x, hpColRed.y, hpColRed.z, pulse);
            } else if (hpFrac < 0.58f) {
                baseCol = hpColAmber;
            }
            const XMFLOAT4 hpCol = ScaleAlpha(baseCol, alphaMul);
            if (hpFrac > 0.005f) {
                AppendPanelQuad(panelToStage, barX0, y0, barX0 + (x1 - barX0) * hpFrac, y1, 0.0009f, hpCol);
            }
            if (useHull) {
                AppendPanelBorder(panelToStage, barX0, y0, x1, y1, 0.0006f, 0.0008f, ScaleAlpha(XMFLOAT4(0.76f, 0.64f, 0.34f, 0.72f), alphaMul));
            }
        }
    };

    if (data.mountedUsesOverheat) {
        // ---- BF1-Style 270 deg Horseshoe Segmented Overheat Medallion (Vickers/Maxim HMG, AA MG, Tank Coax/Hull MG) ----
        const float heat = std::clamp(data.mountedOverheat, 0.0f, 1.0f);
        const bool isOver = data.mountedIsOverheated;
        const bool isCrit = isOver || (heat > 0.85f);
        const float minAlpha = isSweetSpotMode ? 0.86f : 0.38f;
        const float masterAlpha = (isOver || data.vehicleSelfRepairHeld || data.vehicleLeftChordHeld || data.vehicleRightChordHeld)
            ? 0.98f
            : (minAlpha + (0.98f - minAlpha) * SmoothStep(0.01f, 0.08f, heat));

        // 0. Prominent WWI Brass/Amber Header Badge ("MG" + "S1/5" or "A:SW") above medallion
        const float headerHalfW = 0.050f;
        if (isSweetSpotMode || data.mountedHasMultipleWeapons || showSeatBadge) {
            drawFireTypeHeaderBadge(headerHalfW, 0.0390f, masterAlpha);
        }

        // 1. Dark translucent circular medallion disc + WWI brass hairline rim
        constexpr int kDiscSegs = 24;
        const float discR = 0.0360f;
        const float rimIn = 0.0350f;
        const float rimOut = 0.0366f;
        const XMFLOAT4 discCol = ScaleAlpha(XMFLOAT4(0.03f, 0.035f, 0.038f, 0.72f), masterAlpha);
        const XMFLOAT4 rimCol  = ScaleAlpha(
            isCrit ? XMFLOAT4(0.98f, 0.24f, 0.16f, 0.85f) : XMFLOAT4(0.76f, 0.64f, 0.38f, 0.65f),
            masterAlpha);
        const XMFLOAT3 centerPt = xformPt(0.0f, 0.0f, 0.0f);

        for (int s = 0; s < kDiscSegs; ++s) {
            if (m_triVerts.size() + 9 > m_vertexCapacity) break;
            const float a0 = (XM_2PI * s) / kDiscSegs;
            const float a1 = (XM_2PI * (s + 1)) / kDiscSegs;
            const float c0 = std::cos(a0), s0 = std::sin(a0);
            const float c1 = std::cos(a1), s1 = std::sin(a1);

            const XMFLOAT3 d0 = xformPt(c0 * discR, s0 * discR, 0.0f);
            const XMFLOAT3 d1 = xformPt(c1 * discR, s1 * discR, 0.0f);
            m_triVerts.push_back({ centerPt, discCol });
            m_triVerts.push_back({ d0, discCol });
            m_triVerts.push_back({ d1, discCol });

            const XMFLOAT3 ri0 = xformPt(c0 * rimIn,  s0 * rimIn,  0.0003f);
            const XMFLOAT3 ro0 = xformPt(c0 * rimOut, s0 * rimOut, 0.0003f);
            const XMFLOAT3 ro1 = xformPt(c1 * rimOut, s1 * rimOut, 0.0003f);
            const XMFLOAT3 ri1 = xformPt(c1 * rimIn,  s1 * rimIn,  0.0003f);
            m_triVerts.push_back({ ri0, rimCol });
            m_triVerts.push_back({ ro0, rimCol });
            m_triVerts.push_back({ ro1, rimCol });
            m_triVerts.push_back({ ri0, rimCol });
            m_triVerts.push_back({ ro1, rimCol });
            m_triVerts.push_back({ ri1, rimCol });
        }

        // 2. 270 deg clockwise horseshoe arc (24 segments)
        constexpr int kArcSegs = 24;
        const float startRad = XMConvertToRadians(225.0f);
        const float totalSweepRad = XMConvertToRadians(270.0f);
        const float segStep = totalSweepRad / static_cast<float>(kArcSegs);
        const float gapRad = segStep * 0.14f;
        const float arcIn = 0.0242f;
        const float arcOut = 0.0324f;

        const float pulse = 0.68f + 0.32f * std::sin(m_pulseClockSeconds * 13.0f);
        XMFLOAT4 litCol = XMFLOAT4(0.95f, 0.93f, 0.86f, 0.96f);
        if (isCrit) {
            litCol = XMFLOAT4(1.00f, 0.18f, 0.12f, pulse);
        } else if (heat > 0.55f) {
            litCol = XMFLOAT4(1.00f, 0.62f, 0.14f, 0.98f);
        }
        litCol = ScaleAlpha(litCol, masterAlpha);
        const XMFLOAT4 trackCol = ScaleAlpha(XMFLOAT4(0.20f, 0.22f, 0.22f, 0.56f), masterAlpha);

        for (int s = 0; s < kArcSegs; ++s) {
            if (m_triVerts.size() + 6 > m_vertexCapacity) break;
            const float segFrac = (static_cast<float>(s) + 0.5f) / static_cast<float>(kArcSegs);
            const bool lit = isOver || (heat >= segFrac && heat >= 0.015f);
            const XMFLOAT4 segCol = lit ? litCol : trackCol;

            const float a0 = startRad - (static_cast<float>(s) * segStep + gapRad);
            const float a1 = startRad - (static_cast<float>(s + 1) * segStep - gapRad);
            const float c0 = std::cos(a0), s0 = std::sin(a0);
            const float c1 = std::cos(a1), s1 = std::sin(a1);

            const XMFLOAT3 i0 = xformPt(c0 * arcIn,  s0 * arcIn,  0.0006f);
            const XMFLOAT3 o0 = xformPt(c0 * arcOut, s0 * arcOut, 0.0006f);
            const XMFLOAT3 o1 = xformPt(c1 * arcOut, s1 * arcOut, 0.0006f);
            const XMFLOAT3 i1 = xformPt(c1 * arcIn,  s1 * arcIn,  0.0006f);

            m_triVerts.push_back({ i0, segCol });
            m_triVerts.push_back({ o0, segCol });
            m_triVerts.push_back({ o1, segCol });
            m_triVerts.push_back({ i0, segCol });
            m_triVerts.push_back({ o1, segCol });
            m_triVerts.push_back({ i1, segCol });
        }

        // 3. Center label / percentage readout
        if (isOver) {
            AppendMiniText(panelToStage, "OVER", -0.0155f, -0.0045f, 0.0020f, 0.0010f, litCol);
        } else if (heat > 0.85f) {
            AppendMiniText(panelToStage, "HEAT", -0.0135f, 0.0035f, 0.0017f, 0.0010f, litCol);
            const int32_t pct = std::clamp(static_cast<int32_t>(std::lround(heat * 99.0f)), 0, 99);
            AppendSevenSegNumber(panelToStage, pct, 2, 0.0105f, -0.0125f, 0.0092f, 0.0135f, 0.0024f, 0.0016f, 0.0010f, litCol);
        } else if (heat >= 0.02f) {
            const int32_t pct = std::clamp(static_cast<int32_t>(std::lround(heat * 99.0f)), 1, 99);
            const float rightX = (pct >= 10) ? 0.0115f : 0.0052f;
            AppendSevenSegNumber(panelToStage, pct, 1, rightX, -0.0085f, 0.0102f, 0.0170f, 0.0026f, 0.0018f, 0.0010f, litCol);
        } else {
            AppendMiniText(panelToStage, "MG", -0.0072f, -0.0040f, 0.0019f, 0.0010f, ScaleAlpha(XMFLOAT4(0.95f, 0.93f, 0.86f, 0.72f), masterAlpha));
        }

        // 4. Vehicle HULL Armor / Gunner HP strip + optional REPAIR & 1..4 slot strip
        const float bx0 = isSweetSpotMode ? -headerHalfW : -0.022f;
        const float bx1 = isSweetSpotMode ?  headerHalfW :  0.022f;
        const float by0 = isSweetSpotMode ? -0.0460f : -0.0320f;
        const float by1 = isSweetSpotMode ? -0.0390f : -0.0260f;
        drawHealthStrip(bx0, by0, bx1, by1, masterAlpha, isSweetSpotMode);
        if (isSweetSpotMode || data.vehicleSelfRepairHeld || data.vehicleSlotCount > 0) {
            drawVehicleLowerStrips(headerHalfW, by0 - 0.0028f, masterAlpha);
        }
    } else {
        // ---- BF1-Style Bold Shell Counter & Reload / Vehicle Hull Armor Plaque ----
        const float hw = 0.052f;
        const float hh = 0.026f;
        const XMFLOAT4 bgCol     = XMFLOAT4(0.03f, 0.035f, 0.038f, 0.88f);
        const XMFLOAT4 borderCol = XMFLOAT4(0.76f, 0.64f, 0.38f, 0.92f);
        const XMFLOAT4 trackCol  = XMFLOAT4(0.16f, 0.18f, 0.18f, 0.86f);
        const XMFLOAT4 ivoryCol  = XMFLOAT4(0.95f, 0.93f, 0.86f, 0.98f);
        const XMFLOAT4 dimCol    = XMFLOAT4(0.58f, 0.58f, 0.54f, 0.88f);

        // Prominent WWI Brass/Amber Header Badge ("HE" / "AT" / "DRV" + "S1/5" Seat Badge)
        drawFireTypeHeaderBadge(hw, hh + 0.0018f, 0.96f);

        AppendPanelQuad(panelToStage, -hw, -hh, hw, hh, 0.0f, bgCol);
        AppendPanelBorder(panelToStage, -hw, -hh, hw, hh, 0.0014f, 0.0003f, borderCol);

        // Top row: bold ammoInMag / ammoReserve (or clean "DRIVE" indicator for unarmed D1 transport drivers)
        const float numY = 0.0018f;
        if (data.validWeapon) {
            const XMFLOAT4 magCol = (data.ammoInMag <= 0)
                ? XMFLOAT4(0.98f, 0.24f, 0.16f, 0.70f + 0.30f * std::sin(m_pulseClockSeconds * 11.0f))
                : ivoryCol;
            AppendSevenSegNumber(panelToStage, (std::max)(0, data.ammoInMag), 1, -0.004f, numY, 0.0095f, 0.0170f, 0.0024f, 0.0018f, 0.0009f, magCol);
            AppendMiniText(panelToStage, "/", 0.0005f, numY + 0.0035f, 0.0020f, 0.0009f, borderCol);
            AppendSevenSegNumber(panelToStage, (std::max)(0, data.ammoReserve), 1, hw - 0.005f, numY + 0.0010f, 0.0074f, 0.0130f, 0.0020f, 0.0014f, 0.0009f, dimCol);
        } else if (data.inVehicleDriver && data.vehicleSlotCount == 0) {
            const float drvPx = 0.0024f;
            const float drvW = 5.0f * (drvPx * 4.0f) - drvPx;
            AppendMiniText(panelToStage, "DRIVE", -drvW * 0.5f, numY + 0.0025f, drvPx, 0.0009f, ivoryCol);
        } else {
            AppendSevenSegText(panelToStage, "--", -0.004f, numY, 0.0095f, 0.0170f, 0.0024f, 0.0018f, 0.0009f, dimCol);
            AppendMiniText(panelToStage, "/", 0.0005f, numY + 0.0035f, 0.0020f, 0.0009f, borderCol);
            AppendSevenSegText(panelToStage, "--", hw - 0.005f, numY + 0.0010f, 0.0074f, 0.0130f, 0.0020f, 0.0014f, 0.0009f, dimCol);
        }

        // Mid row: Reloading indicator ("LOAD" + animated sweep bar)
        const float barX0 = -hw + 0.005f;
        const float barX1 =  hw - 0.005f;
        if (data.isReloading) {
            const float pulse = 0.65f + 0.35f * std::sin(m_pulseClockSeconds * 10.0f);
            const XMFLOAT4 loadCol = XMFLOAT4(1.00f, 0.68f, 0.16f, pulse);
            AppendMiniText(panelToStage, "LOAD", barX0, -0.0102f, 0.00145f, 0.0009f, loadCol);
            const float progX0 = barX0 + 0.028f;
            const float progY0 = -0.0098f;
            const float progY1 = -0.0038f;
            AppendPanelQuad(panelToStage, progX0, progY0, barX1, progY1, 0.0006f, trackCol);
            const float sweep = std::fmod(m_pulseClockSeconds * 0.85f, 1.0f);
            AppendPanelQuad(panelToStage, progX0, progY0, progX0 + (barX1 - progX0) * sweep, progY1, 0.0009f, loadCol);
        }

        // Bottom strip: Vehicle HULL brass armor bar (when hasVehicleHealth) or Soldier HP bar
        const float hpY0 = -hh + 0.0040f;
        const float hpY1 = -hh + 0.0102f;
        drawHealthStrip(barX0, hpY0, barX1, hpY1, 0.96f, true);

        // Below plaque: active REPAIR pulsing amber bar + 1..4 vehicle slot strip
        drawVehicleLowerStrips(hw, -hh - 0.0026f, 0.96f);
    }

    // Live 4-Way Grip-Chord Cross Overlay right next to Sweet-Spot HUD whenever Left or Right Grip Chord is held
    if (data.vehicleRightChordHeld || data.vehicleLeftChordHeld) {
        BuildVehicleChordCrossOverlay(data, panelToStage, isArtilleryMapMode);
    }
}

void VRHudOverlay::BuildForegripProximityRing(const HudOverlayFrameData& data) {
    if (!data.showForegripProximityRing) return;

    const XMVECTOR anchorPos = XMVectorSet(
        data.foregripAnchorStagePos.x,
        data.foregripAnchorStagePos.y,
        data.foregripAnchorStagePos.z,
        0.0f);
    const XMVECTOR hmdPos = XMVectorSet(
        data.hmdStagePose.position.x,
        data.hmdStagePose.position.y,
        data.hmdStagePose.position.z,
        0.0f);
    XMVECTOR toEye = XMVectorSubtract(hmdPos, anchorPos);
    const float eyeDist = (std::max)(0.10f, XMVectorGetX(XMVector3Length(toEye)));
    toEye = XMVectorScale(toEye, 1.0f / eyeDist);

    XMVECTOR worldUp = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
    if (std::fabs(XMVectorGetX(XMVector3Dot(toEye, worldUp))) > 0.98f) {
        worldUp = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
    }
    const XMVECTOR rightAxis = XMVector3Normalize(XMVector3Cross(worldUp, toEye));
    const XMVECTOR upAxis    = XMVector3Normalize(XMVector3Cross(toEye, rightAxis));

    const XMMATRIX ringToStage(
        XMVectorSetW(rightAxis, 0.0f),
        XMVectorSetW(upAxis,    0.0f),
        XMVectorSetW(toEye,     0.0f),
        XMVectorSetW(anchorPos, 1.0f));

    const float pulse = 0.78f + 0.22f * std::sin(m_pulseClockSeconds * 7.0f);
    const float rOuter = 0.038f * (0.94f + 0.06f * pulse);
    const float rInner = rOuter * 0.82f;
    const XMFLOAT4 ringCol = XMFLOAT4(0.18f, 0.94f, 0.86f, 0.48f * pulse);

    constexpr int kSegments = 24;
    for (int s = 0; s < kSegments; ++s) {
        if (m_triVerts.size() + 6 > m_vertexCapacity) break;
        const float a0 = (XM_2PI * s) / kSegments;
        const float a1 = (XM_2PI * (s + 1)) / kSegments;
        const float c0 = std::cos(a0), s0 = std::sin(a0);
        const float c1 = std::cos(a1), s1 = std::sin(a1);

        auto pt = [&](float x, float y) -> XMFLOAT3 {
            XMFLOAT3 out{};
            XMStoreFloat3(&out, XMVector4Transform(XMVectorSet(x, y, 0.0f, 1.0f), ringToStage));
            return out;
        };

        const XMFLOAT3 i0 = pt(c0 * rInner, s0 * rInner);
        const XMFLOAT3 o0 = pt(c0 * rOuter, s0 * rOuter);
        const XMFLOAT3 o1 = pt(c1 * rOuter, s1 * rOuter);
        const XMFLOAT3 i1 = pt(c1 * rInner, s1 * rInner);

        m_triVerts.push_back({ i0, ringCol });
        m_triVerts.push_back({ o0, ringCol });
        m_triVerts.push_back({ o1, ringCol });
        m_triVerts.push_back({ i0, ringCol });
        m_triVerts.push_back({ o1, ringCol });
        m_triVerts.push_back({ i1, ringCol });
    }
}

void VRHudOverlay::BuildLeftWristHud(const HudOverlayFrameData& data) {
    if (!data.leftHandTracked) return;

    // Attach to the back/top of the left wrist (angled like a WWI trench wristwatch toward player's face)
    const XMMATRIX handToStage = math::PoseToMatrix(data.leftHandStagePose);
    const XMMATRIX panelLocal =
        XMMatrixRotationX(-0.55f) *
        XMMatrixRotationY(0.28f) *
        XMMatrixRotationZ(-0.12f) *
        XMMatrixTranslation(-0.022f, 0.036f, 0.068f);
    const XMMATRIX panelToStage = panelLocal * handToStage;

    // Smoothly brighten panel when the player looks toward the left wrist
    const XMVECTOR panelPos = XMVectorSetW(panelToStage.r[3], 0.0f);
    const XMVECTOR panelNormal = XMVector3Normalize(XMVectorSetW(panelToStage.r[2], 0.0f));
    const XMMATRIX hmdMat = math::PoseToMatrix(data.hmdStagePose);
    const XMVECTOR hmdPos = XMVectorSetW(hmdMat.r[3], 0.0f);
    const XMVECTOR hmdForward = XMVector3Normalize(XMVectorNegate(XMVectorSetW(hmdMat.r[2], 0.0f)));
    const XMVECTOR toHmd = XMVector3Normalize(XMVectorSubtract(hmdPos, panelPos));
    const XMVECTOR toPanel = XMVectorNegate(toHmd);

    const float faceDot = XMVectorGetX(XMVector3Dot(panelNormal, toHmd));
    const float gazeDot = XMVectorGetX(XMVector3Dot(hmdForward, toPanel));
    const float targetAlpha = 0.28f + 0.68f * SmoothStep(-0.05f, 0.58f, faceDot) * SmoothStep(0.32f, 0.84f, gazeDot);

    const float dt = std::clamp(data.deltaTimeSeconds, 0.001f, 0.1f);
    const float blend = 1.0f - std::exp(-10.0f * dt);
    m_wristVisibilityAlpha += (targetAlpha - m_wristVisibilityAlpha) * blend;

    const float a = m_wristVisibilityAlpha;
    if (a <= 0.02f) return;

    // Panel bounds in meters: 9.6cm wide x 6.0cm tall
    const float hw = 0.048f;
    const float hh = 0.030f;

    const XMFLOAT4 bgCol      = ScaleAlpha(XMFLOAT4(0.04f, 0.05f, 0.045f, 0.80f), a);
    const XMFLOAT4 borderCol  = ScaleAlpha(XMFLOAT4(0.76f, 0.63f, 0.34f, 0.90f), a); // WWI brass
    const XMFLOAT4 trackCol   = ScaleAlpha(XMFLOAT4(0.14f, 0.16f, 0.15f, 0.85f), a);
    const XMFLOAT4 textCol    = ScaleAlpha(XMFLOAT4(0.94f, 0.91f, 0.82f, 0.98f), a);
    const XMFLOAT4 dimTextCol = ScaleAlpha(XMFLOAT4(0.55f, 0.56f, 0.52f, 0.82f), a);

    // Backing plate & hairline frame
    AppendPanelQuad(panelToStage, -hw, -hh, hw, hh, 0.0f, bgCol);
    AppendPanelBorder(panelToStage, -hw, -hh, hw, hh, 0.0014f, 0.0004f, borderCol);

    // ---- Row 1: Health Bar + Numeric HP ("--" when soldier disconnected) ----
    const float barX0 = -hw + 0.005f;
    const float barX1 =  hw - 0.034f;
    const float hpY0  =  0.009f;
    const float hpY1  =  0.022f;
    AppendPanelQuad(panelToStage, barX0, hpY0, barX1, hpY1, 0.0005f, trackCol);

    if (data.validSoldier) {
        const float maxHp = (data.maxHealth > 1.0f) ? data.maxHealth : 100.0f;
        const float hpFrac = std::clamp(data.health / maxHp, 0.0f, 1.0f);
        XMFLOAT4 hpCol = XMFLOAT4(0.24f, 0.85f, 0.44f, 0.96f);
        if (hpFrac < 0.28f) {
            const float pulse = 0.65f + 0.35f * std::sin(m_pulseClockSeconds * 9.0f);
            hpCol = XMFLOAT4(0.98f, 0.18f, 0.16f, pulse);
        } else if (hpFrac < 0.58f) {
            hpCol = XMFLOAT4(0.96f, 0.72f, 0.18f, 0.96f);
        }
        hpCol = ScaleAlpha(hpCol, a);

        if (hpFrac > 0.005f) {
            AppendPanelQuad(panelToStage, barX0, hpY0, barX0 + (barX1 - barX0) * hpFrac, hpY1, 0.0008f, hpCol);
        }
        AppendSevenSegNumber(
            panelToStage,
            static_cast<int32_t>(std::lround(std::clamp(data.health, 0.0f, 999.0f))),
            1,
            hw - 0.005f, hpY0 + 0.0005f, 0.0072f, 0.0125f, 0.0022f, 0.0014f, 0.0009f,
            hpCol);
    } else {
        AppendSevenSegText(
            panelToStage, "--",
            hw - 0.005f, hpY0 + 0.0005f, 0.0072f, 0.0125f, 0.0022f, 0.0014f, 0.0009f,
            dimTextCol);
    }

    // ---- Row 2: Reserve Ammo Bar + Numeric Reserve ("--" when weapon disconnected) ----
    const float resY0 = -0.008f;
    const float resY1 =  0.003f;
    AppendPanelQuad(panelToStage, barX0, resY0, barX1, resY1, 0.0005f, trackCol);

    if (data.validWeapon) {
        const float resFrac = std::clamp(static_cast<float>(data.ammoReserve) / 180.0f, 0.0f, 1.0f);
        const XMFLOAT4 resCol = ScaleAlpha(
            (data.ammoReserve <= 0)
                ? XMFLOAT4(0.95f, 0.25f, 0.20f, 0.95f)
                : XMFLOAT4(0.92f, 0.78f, 0.42f, 0.95f),
            a);
        if (resFrac > 0.005f) {
            AppendPanelQuad(panelToStage, barX0, resY0, barX0 + (barX1 - barX0) * resFrac, resY1, 0.0008f, resCol);
        }
        AppendSevenSegNumber(
            panelToStage,
            (std::max)(0, data.ammoReserve),
            1,
            hw - 0.005f, resY0 - 0.0005f, 0.0072f, 0.0115f, 0.0022f, 0.0013f, 0.0009f,
            textCol);
    } else {
        AppendSevenSegText(
            panelToStage, "--",
            hw - 0.005f, resY0 - 0.0005f, 0.0072f, 0.0115f, 0.0022f, 0.0013f, 0.0009f,
            dimTextCol);
    }

    // ---- Row 3: Diegetic Status Strip (2H Grip | Stance | Reload/Wall | Gear Zone) ----
    const float rowY0 = -hh + 0.0045f;
    const float rowY1 = -hh + 0.0155f;
    const float cellW = (2.0f * hw - 0.016f) * 0.25f;

    // Cell 0: Two-handed foregrip / 1H weapon badge
    const float c0x0 = -hw + 0.005f;
    XMFLOAT4 gripCol = ScaleAlpha(XMFLOAT4(0.28f, 0.30f, 0.30f, 0.75f), a);
    if (data.isTwoHandedGripping) {
        gripCol = ScaleAlpha(XMFLOAT4(0.18f, 0.92f, 0.85f, 0.96f), a); // Cyan-emerald 2H lock
    } else if (data.isOneHandedWeapon) {
        gripCol = ScaleAlpha(XMFLOAT4(0.84f, 0.72f, 0.38f, 0.92f), a); // Brass 1H pistol
    }
    AppendPanelQuad(panelToStage, c0x0, rowY0, c0x0 + cellW - 0.002f, rowY1, 0.0006f, gripCol);

    // Cell 1: Stance icon (3 bars = stand, 2 = crouch, 1 = prone)
    const float c1x0 = c0x0 + cellW;
    const int litBars = data.isProne ? 1 : (data.isCrouching ? 2 : 3);
    const XMFLOAT4 stanceOn  = ScaleAlpha(XMFLOAT4(0.86f, 0.92f, 0.82f, 0.95f), a);
    const XMFLOAT4 stanceOff = ScaleAlpha(XMFLOAT4(0.18f, 0.20f, 0.19f, 0.70f), a);
    for (int b = 0; b < 3; ++b) {
        const float bx0 = c1x0 + 0.001f + b * 0.0055f;
        const float bh  = (rowY1 - rowY0) * (0.36f + 0.32f * b);
        AppendPanelQuad(panelToStage, bx0, rowY0, bx0 + 0.0040f, rowY0 + bh, 0.0007f, (b < litBars) ? stanceOn : stanceOff);
    }

    // Cell 2: Reload / Wall-Blocked Warning Pip
    const float c2x0 = c1x0 + cellW;
    XMFLOAT4 warnCol = ScaleAlpha(XMFLOAT4(0.16f, 0.18f, 0.17f, 0.70f), a);
    if (data.barrelBlockedByWall) {
        warnCol = ScaleAlpha(XMFLOAT4(0.98f, 0.26f, 0.14f, 0.96f), a);
    } else if (data.isReloading) {
        const float blink = 0.55f + 0.45f * std::sin(m_pulseClockSeconds * 10.0f);
        warnCol = ScaleAlpha(XMFLOAT4(0.98f, 0.74f, 0.16f, blink), a);
    }
    AppendPanelQuad(panelToStage, c2x0, rowY0, c2x0 + cellW - 0.002f, rowY1, 0.0006f, warnCol);

    // Cell 3: Right-Grip Body-Zone Active Indicator (lights up when hand hovers over Shoulder/Hip/Chest/Face)
    const float c3x0 = c2x0 + cellW;
    XMFLOAT4 zoneCol = ScaleAlpha(XMFLOAT4(0.16f, 0.18f, 0.17f, 0.70f), a);
    if (data.activeBodyZone != 0) {
        zoneCol = ScaleAlpha(XMFLOAT4(0.40f, 0.82f, 1.0f, 0.95f), a);
    }
    AppendPanelQuad(panelToStage, c3x0, rowY0, c3x0 + cellW - 0.002f, rowY1, 0.0006f, zoneCol);

    // Optional toggleable In-HMD Micro Debug Card mounted directly above the Left-Wrist HUD
    BuildInHmdDebugPanel(data, panelToStage);
}

void VRHudOverlay::BuildGunSideHud(const HudOverlayFrameData& data) {
    if (!data.rightHandTracked && !data.hasWeaponStagePose) return;
    // Skip floating [0] magazine card on non-firearm 0-ammo gadgets (e.g. Trench Periscope / Binoculars / Melee)
    if (!data.isFirearmWeapon && data.ammoMagCapacity <= 0 && data.ammoInMag <= 0) return;

    const XrPosef basePose = data.hasWeaponStagePose ? data.weaponStagePose : data.rightHandStagePose;
    const XMMATRIX weaponToStage = math::PoseToMatrix(basePose);

    // Compact micro-display floating cleanly on the left flank of the weapon receiver (never occluding iron sights)
    const XMMATRIX panelLocal =
        XMMatrixRotationY(0.26f) *
        XMMatrixTranslation(-0.044f, 0.032f, -0.095f);
    const XMMATRIX panelToStage = panelLocal * weaponToStage;

    const float hw = 0.028f;
    const float hh = 0.013f;

    const XMFLOAT4 bgCol     = XMFLOAT4(0.04f, 0.045f, 0.045f, 0.74f);
    const XMFLOAT4 borderCol = data.barrelBlockedByWall
        ? XMFLOAT4(0.98f, 0.30f, 0.16f, 0.92f)
        : (data.isTwoHandedGripping
            ? XMFLOAT4(0.24f, 0.88f, 0.82f, 0.86f)
            : XMFLOAT4(0.76f, 0.63f, 0.34f, 0.84f));
    const XMFLOAT4 trackCol  = XMFLOAT4(0.14f, 0.16f, 0.15f, 0.82f);

    AppendPanelQuad(panelToStage, -hw, -hh, hw, hh, 0.0f, bgCol);
    AppendPanelBorder(panelToStage, -hw, -hh, hw, hh, 0.0010f, 0.0003f, borderCol);

    // Magazine bar along bottom strip ("--" when weapon disconnected)
    const float bx0 = -hw + 0.0035f;
    const float bx1 =  hw - 0.0035f;
    const float by0 = -hh + 0.0025f;
    const float by1 = -hh + 0.0062f;
    AppendPanelQuad(panelToStage, bx0, by0, bx1, by1, 0.0005f, trackCol);

    if (data.validWeapon) {
        const int32_t magCap = (data.ammoMagCapacity > 0) ? data.ammoMagCapacity : (std::max)(data.ammoInMag, 1);
        const float magFrac = std::clamp(static_cast<float>(data.ammoInMag) / static_cast<float>(magCap), 0.0f, 1.0f);

        XMFLOAT4 ammoCol = XMFLOAT4(0.95f, 0.90f, 0.72f, 0.98f);
        if (data.ammoInMag <= 0) {
            const float pulse = 0.55f + 0.45f * std::sin(m_pulseClockSeconds * 11.0f);
            ammoCol = XMFLOAT4(0.98f, 0.20f, 0.16f, pulse);
        } else if (magFrac <= 0.25f) {
            ammoCol = XMFLOAT4(0.98f, 0.62f, 0.16f, 0.98f);
        }

        if (magFrac > 0.005f) {
            AppendPanelQuad(panelToStage, bx0, by0, bx0 + (bx1 - bx0) * magFrac, by1, 0.0008f, ammoCol);
        }

        AppendSevenSegNumber(
            panelToStage,
            (std::max)(0, data.ammoInMag),
            1,
            hw - 0.0040f, by1 + 0.0022f, 0.0078f, 0.0130f, 0.0022f, 0.0014f, 0.0009f,
            ammoCol);
    } else {
        const XMFLOAT4 dimCol = XMFLOAT4(0.55f, 0.56f, 0.52f, 0.84f);
        AppendSevenSegText(
            panelToStage, "--",
            hw - 0.0040f, by1 + 0.0022f, 0.0078f, 0.0130f, 0.0022f, 0.0014f, 0.0009f,
            dimCol);
    }

    // Compact 2H stability / wall-blocked status indicator pip on left top corner
    const XMFLOAT4 pipCol = data.barrelBlockedByWall
        ? XMFLOAT4(0.98f, 0.22f, 0.14f, 0.96f)
        : (data.isTwoHandedGripping
            ? XMFLOAT4(0.18f, 0.94f, 0.86f, 0.96f)
            : XMFLOAT4(0.45f, 0.48f, 0.46f, 0.60f));
    AppendPanelQuad(panelToStage, bx0, by1 + 0.0030f, bx0 + 0.0045f, hh - 0.0030f, 0.0008f, pipCol);
}

void VRHudOverlay::BuildDynamic3DReticle(const HudOverlayFrameData& data) {
    // Wave 5.1: Never hide our 3D reticle on mounted/tank zoom (vanilla 2D crosshairs are hidden!)
    // Wave 11 / 12: Suppress 500m direct-fire white circle on Support Mortar / Indirect Artillery (curved fire uses 3D Tactical Map)
    //               and while looking through Magnified Sniper Scope / Trench Periscope / Vehicle Optical Sights.
    if (!data.enableDynamic3DReticle ||
        data.inDeployedMortar ||
        data.inIndirectArtillery ||
        data.inMortarShellCamera ||
        data.opticalScopeEyeMask != 0u)
    {
        return;
    }

    const bool useVehicleReticle = data.isMountedWeapon || data.inVehicleDriver;
    XMVECTOR hitPos{};
    if (useVehicleReticle) {
        if (data.hasMountedReticleStagePos) {
            // Mounted weapon / combat driver: place reticle directly at exact clamped turret barrel 500m raycast hit point
            hitPos = XMVectorSet(
                data.mountedReticleStagePos.x,
                data.mountedReticleStagePos.y,
                data.mountedReticleStagePos.z,
                0.0f);
        } else if (data.isMountedWeaponDamped || data.inVehicleDriver) {
            // Wave 4.3 / 12: Never fall back to controller ray on Right-Stick-aimed cannons or unarmed transport drivers
            return;
        } else {
            if (!data.rightHandTracked && !data.hasWeaponStagePose) {
                return;
            }
            const XrPosef weapPose = data.hasWeaponStagePose ? data.weaponStagePose : data.rightHandStagePose;
            const XMMATRIX weapMat = math::PoseToMatrix(weapPose);
            const XMVECTOR origin  = XMVectorSetW(weapMat.r[3], 0.0f);
            const XMVECTOR forward = XMVector3Normalize(XMVectorNegate(XMVectorSetW(weapMat.r[2], 0.0f)));
            const float hitDist = std::clamp(data.reticleHitDistance, 0.40f, 180.0f);
            hitPos = XMVectorAdd(origin, XMVectorScale(forward, hitDist));
        }
    } else if (data.hasInfantryReticleStagePos) {
        // Wave 5: Recoil-synced infantry 3D reticle transformed directly from Frostbite world -> OpenXR stage
        hitPos = XMVectorSet(
            data.infantryReticleStagePos.x,
            data.infantryReticleStagePos.y,
            data.infantryReticleStagePos.z,
            0.0f);
    } else {
        if (!data.rightHandTracked && !data.hasWeaponStagePose) {
            return;
        }
        const XrPosef weapPose = data.hasWeaponStagePose ? data.weaponStagePose : data.rightHandStagePose;
        const XMMATRIX weapMat = math::PoseToMatrix(weapPose);
        const XMVECTOR origin  = XMVectorSetW(weapMat.r[3], 0.0f);
        // OpenXR right-handed: local -Z is forward along the weapon barrel
        const XMVECTOR forward = XMVector3Normalize(XMVectorNegate(XMVectorSetW(weapMat.r[2], 0.0f)));

        const float hitDist = std::clamp(data.reticleHitDistance, 0.40f, 180.0f);
        hitPos = XMVectorAdd(origin, XMVectorScale(forward, hitDist));
    }

    // Billboard reticle plane facing the HMD midpoint so both eyes converge cleanly at hitDist
    const XMVECTOR hmdPos = XMVectorSet(
        data.hmdStagePose.position.x,
        data.hmdStagePose.position.y,
        data.hmdStagePose.position.z,
        0.0f);
    XMVECTOR toEye = XMVectorSubtract(hmdPos, hitPos);
    const float eyeDist = (std::max)(0.25f, XMVectorGetX(XMVector3Length(toEye)));
    toEye = XMVectorScale(toEye, 1.0f / eyeDist);

    XMVECTOR worldUp = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
    if (std::fabs(XMVectorGetX(XMVector3Dot(toEye, worldUp))) > 0.98f) {
        worldUp = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
    }
    const XMVECTOR rightAxis = XMVector3Normalize(XMVector3Cross(worldUp, toEye));
    const XMVECTOR upAxis    = XMVector3Normalize(XMVector3Cross(toEye, rightAxis));

    const XMMATRIX reticleToStage(
        XMVectorSetW(rightAxis, 0.0f),
        XMVectorSetW(upAxis,    0.0f),
        XMVectorSetW(toEye,     0.0f),
        XMVectorSetW(hitPos,    1.0f));

    auto appendWhiteRing = [&](float rInner, float rOuter, const XMFLOAT4& col) {
        constexpr int kSegments = 36;
        for (int s = 0; s < kSegments; ++s) {
            if (m_triVerts.size() + 6 > m_vertexCapacity) break;
            const float a0 = (XM_2PI * s) / kSegments;
            const float a1 = (XM_2PI * (s + 1)) / kSegments;
            const float c0 = std::cos(a0), s0 = std::sin(a0);
            const float c1 = std::cos(a1), s1 = std::sin(a1);

            auto pt = [&](float x, float y) -> XMFLOAT3 {
                XMFLOAT3 out{};
                XMStoreFloat3(&out, XMVector4Transform(XMVectorSet(x, y, 0.0f, 1.0f), reticleToStage));
                return out;
            };

            const XMFLOAT3 i0 = pt(c0 * rInner, s0 * rInner);
            const XMFLOAT3 o0 = pt(c0 * rOuter, s0 * rOuter);
            const XMFLOAT3 o1 = pt(c1 * rOuter, s1 * rOuter);
            const XMFLOAT3 i1 = pt(c1 * rInner, s1 * rInner);

            m_triVerts.push_back({ i0, col });
            m_triVerts.push_back({ o0, col });
            m_triVerts.push_back({ o1, col });
            m_triVerts.push_back({ i0, col });
            m_triVerts.push_back({ o1, col });
            m_triVerts.push_back({ i1, col });
        }
    };

    if (!useVehicleReticle) {
        // Wave 5 / 5.1 Infantry Reticle: pure vanilla white hollow 36-segment circle (zero dot, zero cross ticks),
        // driven by live dispersion & iron-sight eye alignment (preserving physical buckshot spread cone on shotguns!)
        constexpr float kMinIronSightHalfAngleRad = 0.0072f; // ~0.41 deg half-angle (~0.82 deg diameter)
        const float tAlign = std::clamp(data.ironSightEyeAlignment, 0.0f, 1.0f);
        const float smoothAlign = tAlign * tAlign * (3.0f - 2.0f * tAlign);
        const float effectiveHalfAngleRad = bf1::FrostbiteWeaponBridge::ComputeEffectiveReticleHalfAngleRad(
            data.isMultiPelletShotgun,
            data.shotgunPelletConeRad,
            data.liveDispersionAngleRad,
            data.ironSightEyeAlignment,
            kMinIronSightHalfAngleRad);

        const float rOuter = std::clamp(eyeDist * std::tan(effectiveHalfAngleRad), 0.0025f, 18.0f);
        const float stroke = std::clamp(eyeDist * 0.00115f, 0.0004f, rOuter * 0.32f);
        const float rInner = (std::max)(0.0f, rOuter - stroke);
        const float alpha  = 0.86f - 0.14f * smoothAlign;

        appendWhiteRing(rInner, rOuter, XMFLOAT4(1.0f, 1.0f, 1.0f, alpha));
    } else {
        // Wave 5.1 Mounted / Tank Reticle: clean high-visibility pure white hollow 36-segment circle (ZERO center dot!)
        const float rOuter = std::clamp(eyeDist * 0.0095f, 0.0055f, 1.65f);
        const float stroke = std::clamp(eyeDist * 0.00145f, 0.0006f, rOuter * 0.24f);
        const float rInner = (std::max)(0.0f, rOuter - stroke);

        appendWhiteRing(rInner, rOuter, XMFLOAT4(1.0f, 1.0f, 1.0f, 0.90f));
    }
}

void VRHudOverlay::BuildFrameGenWarningBanner(const HudOverlayFrameData& data) {
    if (!data.showFrameGenWarningBanner) return;
    const float alpha = std::clamp(data.frameGenWarningAlpha, 0.0f, 1.0f);
    if (alpha <= 0.005f) return;

    // Gentle non-blocking WWI amber/slate banner anchored high in top-center HMD FOV (+14 deg elevation, 1.10m)
    // so it never blocks the aiming reticle or iron sights.
    const XMMATRIX hmdToStage = math::PoseToMatrix(data.hmdStagePose);
    const XMMATRIX bannerToStage =
        XMMatrixRotationX(0.16f) *
        XMMatrixTranslation(0.0f, 0.27f, -1.10f) *
        hmdToStage;

    const float hw = 0.245f;
    const float hh = 0.042f;

    const XMFLOAT4 bgCol     = ScaleAlpha(XMFLOAT4(0.03f, 0.035f, 0.042f, 0.84f), alpha);
    const XMFLOAT4 borderCol = ScaleAlpha(XMFLOAT4(0.95f, 0.72f, 0.22f, 0.94f), alpha);
    const XMFLOAT4 accentCol = ScaleAlpha(XMFLOAT4(0.98f, 0.76f, 0.24f, 0.96f), alpha);
    const XMFLOAT4 bodyCol   = ScaleAlpha(XMFLOAT4(0.94f, 0.92f, 0.86f, 0.95f), alpha);

    AppendPanelQuad(bannerToStage, -hw, -hh, hw, hh, 0.0f, bgCol);
    AppendPanelBorder(bannerToStage, -hw, -hh, hw, hh, 0.0024f, 0.0004f, borderCol);
    // Subtle top amber accent bar
    AppendPanelQuad(bannerToStage, -hw + 0.004f, hh - 0.0055f, hw - 0.004f, hh - 0.0024f, 0.0006f, accentCol);

    const char* line1 = "FRAMEGEN DETECTED - FILTER ACTIVE";
    const float px1 = 0.0030f;
    const float w1 = static_cast<float>(std::strlen(line1)) * (px1 * 4.0f) - px1;
    AppendMiniText(bannerToStage, line1, -w1 * 0.5f, 0.0075f, px1, 0.0010f, accentCol);

    const char* line2 = "DISABLE SMOOTH MOTION/AFMF FOR BF1.EXE";
    const float px2 = 0.0026f;
    const float w2 = static_cast<float>(std::strlen(line2)) * (px2 * 4.0f) - px2;
    AppendMiniText(bannerToStage, line2, -w2 * 0.5f, -0.0215f, px2, 0.0010f, bodyCol);
}

void VRHudOverlay::BuildCollimatedPeriscopeRangefinderHud(const HudOverlayFrameData& data) {
    const bool isBinocularSight = data.opticalScopeIsPeriscope || (data.vehicleOpticalSightShape == 3u);
    if (!data.isDirectHmdMode || !isBinocularSight || data.opticalScopeEyeMask == 0u) {
        return;
    }

    // Collimated reference plane at z = -1.0f, centerY = -0.280f so RenderForEye's
    // RotZ(-roll) * Translate(cTan.x, cTan.y, 0) * projMat shifts tangent (x/-z, y/-z) 1:1
    // and seats the compact "4X | 142 M" badge neatly near the lower rim of the enlarged binocular view.
    const XMMATRIX panelToEye = XMMatrixTranslation(0.0f, kPeriscopeRangefinderCenterTanY, -1.0f);
    const float hw = 0.076f;
    const float hh = 0.022f;

    const XMFLOAT4 bgCol(0.03f, 0.04f, 0.035f, 0.56f);
    const XMFLOAT4 borderCol(0.76f, 0.64f, 0.34f, 0.78f);
    const XMFLOAT4 textCol(0.96f, 0.92f, 0.80f, 0.96f);
    const XMFLOAT4 dimCol(0.68f, 0.66f, 0.58f, 0.86f);

    AppendPanelQuad(panelToEye, -hw, -hh, hw, hh, 0.0f, bgCol);
    AppendPanelBorder(panelToEye, -hw, -hh, hw, hh, 0.0020f, 0.0f, borderCol);

    // Left badge: Optical magnification (e.g. "6X")
    const int32_t magInt = std::clamp(static_cast<int32_t>(std::lround(data.opticalMagnification)), 2, 12);
    AppendSevenSegNumber(
        panelToEye, magInt, 1,
        -hw + 0.034f, -0.0100f,
        0.0110f, 0.0200f, 0.0032f, 0.0022f, 0.0f,
        dimCol);
    AppendMiniText(panelToEye, "X", -0.0385f, -0.0080f, 0.0032f, 0.0f, borderCol);

    // Thin WWI brass vertical divider ("|")
    AppendPanelQuad(panelToEye, -0.0145f, -0.0125f, -0.0130f, 0.0125f, 0.0f, borderCol);

    // Right readout: Live 500m physics-raycast distance in meters ("142 M" or "--- M" on sky)
    const bool validRange = data.hasReticleHit && std::isfinite(data.reticleHitDistance) && data.reticleHitDistance < 495.0f;
    if (validRange) {
        const int32_t meters = std::clamp(static_cast<int32_t>(std::lround(data.reticleHitDistance)), 1, 999);
        AppendSevenSegNumber(
            panelToEye, meters, 1,
            hw - 0.0250f, -0.0118f,
            0.0130f, 0.0235f, 0.0036f, 0.0025f, 0.0f,
            textCol);
    } else {
        AppendSevenSegText(
            panelToEye, "---",
            hw - 0.0250f, -0.0118f,
            0.0130f, 0.0235f, 0.0036f, 0.0025f, 0.0f,
            dimCol);
    }
    AppendMiniText(panelToEye, "M", hw - 0.0190f, -0.0088f, 0.0035f, 0.0f, borderCol);
}

void VRHudOverlay::BeginFrame(ID3D11DeviceContext* context, const HudOverlayFrameData& data) {
    if (!m_initialized || !context) return;

    const float dt = std::clamp(data.deltaTimeSeconds, 0.001f, 0.1f);
    m_pulseClockSeconds += dt;
    if (m_pulseClockSeconds > 1000.0f) m_pulseClockSeconds -= 1000.0f;

    // Smoothly damp Comfort Vignette strength during ForcedCutsceneOrDeath3D
    const float targetVig = (data.isDirectHmdMode && data.enableComfortVignette && data.comfortVignetteRequested)
        ? 1.0f
        : 0.0f;
    const float vigRate = (targetVig > m_vignetteCurrentAlpha) ? 6.0f : 4.0f;
    const float step = 1.0f - std::exp(-vigRate * dt);
    m_vignetteCurrentAlpha += (targetVig - m_vignetteCurrentAlpha) * step;
    if (std::fabs(targetVig - m_vignetteCurrentAlpha) < 0.002f) {
        m_vignetteCurrentAlpha = targetVig;
    }

    // Wave 12: Smoothly damp dynamic vehicle lateral roll comfort vignette (fast attack on steep roll/jolt, gentle release)
    const float targetRollVig = (data.isDirectHmdMode && data.enableComfortVignette)
        ? std::clamp(data.vehicleDynamicRollVignette, 0.0f, 1.0f)
        : 0.0f;
    const float rollVigRate = (targetRollVig > m_rollVignetteCurrentAlpha) ? 12.0f : 5.5f;
    m_rollVignetteCurrentAlpha += (targetRollVig - m_rollVignetteCurrentAlpha) * (1.0f - std::exp(-rollVigRate * dt));
    if (std::fabs(targetRollVig - m_rollVignetteCurrentAlpha) < 0.002f) {
        m_rollVignetteCurrentAlpha = targetRollVig;
    }

    // Smoothly tighten into crisp circular periscope optical tube during mounted optical scope zoom
    // (independent of standard comfort vignette toggle so optical sights always frame cleanly without peripheral nausea)
    const float targetOptScope = (data.isDirectHmdMode && data.opticalScopeVignetteRequested) ? 1.0f : 0.0f;
    const float optRate = (targetOptScope > m_opticalScopeVignetteAlpha) ? 14.0f : 10.0f;
    m_opticalScopeVignetteAlpha += (targetOptScope - m_opticalScopeVignetteAlpha) * (1.0f - std::exp(-optRate * dt));
    if (std::fabs(targetOptScope - m_opticalScopeVignetteAlpha) < 0.002f) {
        m_opticalScopeVignetteAlpha = targetOptScope;
    }

    m_triVerts.clear();
    m_vertexCount = 0;
    m_stageVertexCount = 0;
    m_eyepieceVertexStart = 0;
    m_eyepieceVertexCount = 0;

    const bool showVehicleOrMountHud =
        data.isDirectHmdMode &&
        (data.isMountedWeapon || data.inVehicleDriver || data.inIndirectArtillery);

    if (showVehicleOrMountHud) {
        // Wave 4 / 11 / 12: Suppress infantry Left-Wrist & Gun-Side HUD while mounted/driving/artillery; show BF1-styled
        // Sight-Side / VR Sweet-Spot HUD with Vehicle HULL bar, Seat Badge, 1..4 Slots & 4-Way Grip-Chord Cross
        if (!data.inMortarShellCamera) {
            BuildMountedWeaponHud(data);
        }
        BuildDynamic3DReticle(data);
        if (data.showInHmdDebugPanel) {
            BuildFloatingDebugPanel(data);
        }
    } else if (data.isDirectHmdMode && data.isInfantryFirstPerson) {
        BuildLeftWristHud(data);
        BuildGunSideHud(data);
        BuildForegripProximityRing(data);
        BuildDynamic3DReticle(data);
    } else if (data.showInHmdDebugPanel && data.leftHandTracked) {
        // Allow checking the toggleable In-HMD Debug Card even in Vehicle/Menu/Cutscene
        BuildLeftWristHud(data);
    }

    // Wave 12: Render 4-way Grip-Chord Cross for W4 open infantry passengers (where showVehicleOrMountHud == false)
    if (data.isDirectHmdMode &&
        !showVehicleOrMountHud &&
        !data.inMortarShellCamera &&
        (data.vehicleLeftChordHeld || data.vehicleRightChordHeld))
    {
        const XMMATRIX hmdToStage = math::PoseToMatrix(data.hmdStagePose);
        const XMMATRIX w4AnchorToStage =
            XMMatrixScaling(1.20f, 1.20f, 1.20f) *
            XMMatrixRotationX(0.08f) *
            XMMatrixRotationY(0.14f) *
            XMMatrixTranslation(-0.30f, -0.15f, -1.00f) *
            hmdToStage;
        BuildVehicleChordCrossOverlay(data, w4AnchorToStage, true);
    }

    // Branch 1: One-time 8s gentle non-blocking warning banner at top of FOV when driver FrameGen is detected
    if (data.showFrameGenWarningBanner && data.frameGenWarningAlpha > 0.005f) {
        BuildFrameGenWarningBanner(data);
    }

    m_stageVertexCount = (std::min)(static_cast<UINT>(m_triVerts.size()), m_vertexCapacity);
    m_eyepieceVertexStart = m_stageVertexCount;
    if (data.isDirectHmdMode &&
        data.opticalScopeEyeMask != 0u &&
        (data.opticalScopeIsPeriscope || data.vehicleOpticalSightShape == 3u))
    {
        BuildCollimatedPeriscopeRangefinderHud(data);
    }
    const UINT totalUploaded = (std::min)(static_cast<UINT>(m_triVerts.size()), m_vertexCapacity);
    m_eyepieceVertexCount = (totalUploaded > m_eyepieceVertexStart) ? (totalUploaded - m_eyepieceVertexStart) : 0u;

    if (!m_triVerts.empty() && m_dynamicTriVB) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(m_dynamicTriVB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, m_triVerts.data(), sizeof(HudColorVertex) * totalUploaded);
            context->Unmap(m_dynamicTriVB.Get(), 0);
            m_vertexCount = totalUploaded;
        }
    }
}

void VRHudOverlay::RenderForEye(
    ID3D11DeviceContext* context,
    size_t eyeIndex,
    const XrView& eyeView,
    const HudOverlayFrameData& data)
{
    if (!m_initialized || !context) return;

    const bool thisEyeScoped =
        data.isDirectHmdMode &&
        (eyeIndex < 2u) &&
        ((data.opticalScopeEyeMask & static_cast<uint8_t>(1u << eyeIndex)) != 0u);

    const float wallFade = data.isDirectHmdMode ? std::clamp(data.headWallFadeAlpha, 0.0f, 1.0f) : 0.0f;

    // Wave 12: Authentic vanilla-matched vehicle optical sight shapes & horizon-stabilized reticles
    uint8_t opticalShapeMode = 0u;
    float opticalShapeAlpha = 0.0f;
    if (data.isDirectHmdMode && data.vehicleOpticalSightShape != 0u) {
        if (thisEyeScoped) {
            opticalShapeMode = data.vehicleOpticalSightShape;
            opticalShapeAlpha = 1.0f;
        } else if (m_opticalScopeVignetteAlpha > 0.002f) {
            opticalShapeMode = data.vehicleOpticalSightShape;
            opticalShapeAlpha = std::clamp(m_opticalScopeVignetteAlpha, 0.0f, 1.0f);
        }
    }

    const float optAlpha = (thisEyeScoped || opticalShapeMode != 0u)
        ? 0.0f
        : std::clamp(m_opticalScopeVignetteAlpha, 0.0f, 1.0f);
    const float safeCfgInner = std::clamp(data.comfortVignetteInnerRadius, 0.12f, 0.21f);
    const float safeCfgOuter = std::clamp(data.comfortVignetteOuterRadius, safeCfgInner + 0.06f, 0.31f);

    float effVigStrength = thisEyeScoped ? 0.0f : (std::max)(m_vignetteCurrentAlpha, optAlpha * 0.97f);
    float effInnerR = safeCfgInner + (0.24f - safeCfgInner) * optAlpha;
    float effOuterR = safeCfgOuter + (0.33f - safeCfgOuter) * optAlpha;
    float effFullBlackFade = wallFade;

    // Wave 12: Large Dynamic Roll Comfort Vignette (innerRadius -> 0.21f, outerRadius -> 0.35f, alpha -> 0.96f on steep lateral roll/jolt)
    const float rollVig = thisEyeScoped ? 0.0f : std::clamp(m_rollVignetteCurrentAlpha, 0.0f, 1.0f);
    if (rollVig > 0.002f) {
        const float rollAlpha  = rollVig * 0.96f;
        const float rollInnerR = 0.44f + (0.21f - 0.44f) * rollVig;
        const float rollOuterR = 0.58f + (0.35f - 0.58f) * rollVig;
        if (effVigStrength <= 0.002f) {
            effVigStrength = rollAlpha;
            effInnerR = rollInnerR;
            effOuterR = rollOuterR;
        } else {
            effVigStrength = (std::max)(effVigStrength, rollAlpha);
            effInnerR = (std::min)(effInnerR, rollInnerR);
            effOuterR = (std::min)(effOuterR, rollOuterR);
        }
    }

    // Wave 11.1: Mortar Shell-Camera Center-Outward Iris-Open Tunnel + Generous Anti-Nausea Peripheral Black Border
    if (!thisEyeScoped && data.isDirectHmdMode && (data.inMortarShellCamera || data.mortarIrisFadeAlpha > 0.002f)) {
        const float clampedIrisFade = std::clamp(data.mortarIrisFadeAlpha, 0.0f, 1.0f);
        const float irisT = 1.0f - clampedIrisFade;
        const float iris  = SmoothStep(0.0f, 1.0f, irisT);
        if (data.inMortarShellCamera) {
            constexpr float kMortarShellInnerR = kMortarShellCamInnerRadius;
            constexpr float kMortarShellOuterR = kMortarShellCamOuterRadius;
            effVigStrength = 1.0f;
            effInnerR = kMortarShellInnerR * iris;
            effOuterR = (std::max)(effInnerR + 0.004f, kMortarShellOuterR * iris);
        } else {
            effVigStrength = 1.0f;
            effInnerR = 0.60f * iris;
            effOuterR = (std::max)(effInnerR + 0.004f, 0.72f * iris);
        }
        if (clampedIrisFade > 0.92f) {
            effFullBlackFade = (std::max)(effFullBlackFade, SmoothStep(0.92f, 1.0f, clampedIrisFade));
        }
    }

    const UINT drawVertStart = thisEyeScoped ? m_eyepieceVertexStart : 0u;
    const UINT drawVertCount = thisEyeScoped ? m_eyepieceVertexCount : m_stageVertexCount;
    const bool draw3D = (drawVertCount > 0u) && (drawVertStart + drawVertCount <= m_vertexCount);
    const bool drawVignette =
        (effVigStrength > 0.002f) ||
        (effFullBlackFade > 0.002f) ||
        (opticalShapeMode != 0u && opticalShapeAlpha > 0.002f);
    if (!draw3D && !drawVignette) return;

    const float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    context->OMSetBlendState(m_blendState.Get(), blendFactor, 0xFFFFFFFFu);
    context->RSSetState(m_rasterizerState.Get());
    context->OMSetDepthStencilState(m_depthStencilState.Get(), 0);

    // ---- Pass 1: Stage-space 3D Diegetic HUD (non-scoped eye) OR Collimated Eyepiece Rangefinder (scoped periscope eye) ----
    if (draw3D) {
        const XMMATRIX projMat = math::CreateProjectionMatrixD3D11(eyeView.fov, 0.02f, 500.0f, false);
        XMMATRIX vpMat = projMat;
        if (!thisEyeScoped) {
            const XMMATRIX eyeWorld = math::PoseToMatrix(eyeView.pose);
            XMVECTOR det{};
            const XMMATRIX viewMat = XMMatrixInverse(&det, eyeWorld);
            vpMat = viewMat * projMat;
        } else if (eyeIndex < 2u) {
            const float roll = data.eyepieceRollRad[eyeIndex];
            const XMFLOAT2 cTan = data.eyepieceCenterTan[eyeIndex];
            // Row-vector transform on view-space vertices at z = -1.0f:
            //   1) RotZ(-roll) maps local +Y (0,1,-1) -> (sinRoll, cosRoll, -1) = world-horizon Up in eye space;
            //   2) Translate(cTan.x, cTan.y, 0) shifts tangent (x/-z, y/-z) at z=-1 by (cTan.x, cTan.y).
            vpMat = XMMatrixRotationZ(-roll) * XMMatrixTranslation(cTan.x, cTan.y, 0.0f) * projMat;
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(m_cb3D.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = reinterpret_cast<Hud3DConstantBuffer*>(mapped.pData);
            cb->viewProjection = vpMat;
            context->Unmap(m_cb3D.Get(), 0);
        }

        const UINT stride = sizeof(HudColorVertex);
        const UINT offset = 0;
        context->IASetInputLayout(m_triLayout.Get());
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->IASetVertexBuffers(0, 1, m_dynamicTriVB.GetAddressOf(), &stride, &offset);
        context->VSSetShader(m_triVS.Get(), nullptr, 0);
        context->VSSetConstantBuffers(0, 1, m_cb3D.GetAddressOf());
        context->PSSetShader(m_triPS.Get(), nullptr, 0);
        context->Draw(drawVertCount, drawVertStart);
    }

    // ---- Pass 2: Smooth Radial Comfort Vignette / Vehicle Roll Tunnel / Authentic Optical Sight Mask & Reticle / Mortar Iris ----
    if (drawVignette) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(m_cbVignette.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = reinterpret_cast<VignetteConstantBuffer*>(mapped.pData);
            cb->params = XMFLOAT4(
                effVigStrength,
                effInnerR,
                effOuterR,
                effFullBlackFade);
            cb->center = XMFLOAT4(
                0.5f,
                0.5f,
                static_cast<float>(opticalShapeMode),
                opticalShapeAlpha);
            cb->eyeFovTan = XMFLOAT4(
                std::tan(eyeView.fov.angleLeft),
                std::tan(eyeView.fov.angleRight),
                std::tan(eyeView.fov.angleUp),
                std::tan(eyeView.fov.angleDown));
            if (thisEyeScoped && eyeIndex < 2u) {
                const float roll = data.eyepieceRollRad[eyeIndex];
                const XMFLOAT2 cTan = data.eyepieceCenterTan[eyeIndex];
                cb->scopeXform = XMFLOAT4(cTan.x, cTan.y, std::cos(roll), std::sin(roll));
            } else {
                cb->scopeXform = XMFLOAT4(0.0f, 0.0f, 1.0f, 0.0f);
            }
            float halfAngleRad = 0.46f;
            switch (opticalShapeMode) {
            case 2u: halfAngleRad = 0.68f; break; // RectangularVisorSlit
            case 3u: halfAngleRad = 0.72f; break; // DualTubeBinocular
            case 4u: halfAngleRad = 0.54f; break; // DownwardBombSight
            case 1u:
            default: halfAngleRad = 0.46f; break; // CircularTelescopic
            }
            cb->opticalParams = XMFLOAT4(
                std::tan(halfAngleRad),
                (std::max)(1.0f, data.opticalMagnification),
                0.0f,
                m_pulseClockSeconds);
            context->Unmap(m_cbVignette.Get(), 0);
        }

        const UINT stride = sizeof(VignetteVertex);
        const UINT offset = 0;
        context->IASetInputLayout(m_vignetteLayout.Get());
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
        context->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
        context->VSSetShader(m_vignetteVS.Get(), nullptr, 0);
        context->PSSetShader(m_vignettePS.Get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, m_cbVignette.GetAddressOf());
        context->DrawIndexed(6, 0, 0);
    }
}

} // namespace bf1vr::render

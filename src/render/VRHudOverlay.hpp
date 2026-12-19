#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <DirectXMath.h>
#include <openxr/openxr.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace bf1vr::render {

// Compact button bitmask for In-HMD Micro Debug Panel
enum HudDebugButtonBits : uint32_t {
    kHudBtnA     = 1u << 0,
    kHudBtnB     = 1u << 1,
    kHudBtnX     = 1u << 2,
    kHudBtnY     = 1u << 3,
    kHudBtnL3    = 1u << 4,
    kHudBtnR3    = 1u << 5,
    kHudBtnLT    = 1u << 6,
    kHudBtnRT    = 1u << 7,
    kHudBtnLG    = 1u << 8,
    kHudBtnRG    = 1u << 9,
};

struct HudOverlayFrameData {
    float deltaTimeSeconds = 0.0111f;
    bool isDirectHmdMode = false;
    bool isInfantryFirstPerson = false;

    // ---- Config & Comfort ----
    bool enableDynamic3DReticle = true;
    bool immersiveMode = false;
    bool enableComfortVignette = true;
    float comfortVignetteInnerRadius = 0.36f;
    float comfortVignetteOuterRadius = 0.54f;
    bool comfortVignetteRequested = false; // true during ForcedCutsceneOrDeath3D
    float headWallFadeAlpha = 0.0f;        // [0.0 .. 1.0] (A11 head-in-wall blackout)

    // ---- Stage-space poses ----
    XrPosef hmdStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.6f, 0.0f } };
    bool leftHandTracked = false;
    XrPosef leftHandStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.2f, -0.3f } };
    bool rightHandTracked = false;
    XrPosef rightHandStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.2f, -0.3f } };
    bool hasWeaponStagePose = false;
    XrPosef weaponStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.2f, -0.3f } };

    // ---- Foregrip Proximity Hint Ring (<25cm) ----
    bool showForegripProximityRing = false;
    XrVector3f foregripAnchorStagePos{ 0.0f, 0.0f, 0.0f };

    // ---- Diegetic Tactical HUD & Reticle State ----
    bool validSoldier = false;
    bool validWeapon = false;
    float health = 100.0f;
    float maxHealth = 100.0f;
    int32_t ammoInMag = 0;
    int32_t ammoMagCapacity = 0;
    int32_t ammoReserve = 0;

    bool isTwoHandedGripping = false;
    bool isOneHandedWeapon = false;
    bool isFirearmWeapon = true;
    bool isReloading = false;
    bool isCrouching = false;
    bool isProne = false;
    bool barrelBlockedByWall = false;
    bool hasReticleHit = false;
    float reticleHitDistance = 50.0f;
    uint8_t activeBodyZone = 0; // Matches bf1vr::input::BodyZone

    // ---- Toggleable In-HMD Micro Debug Card (Left Grip + X) ----
    bool showInHmdDebugPanel = false;
    bool xrFocused = false;               // true when XR_SESSION_STATE_FOCUSED
    bool nativeInputActive = false;       // true = NATIVE BorderInputNode, false = SCAN 4-frame queue
    bool armIkActive = false;             // true = IK active, false = ANIM vanilla
    bool torsoHiddenActive = false;
    bool rayCasterActive = false;
    uint32_t liveButtonBits = 0;          // HudDebugButtonBits
    XrVector2f leftStick{ 0.0f, 0.0f };
    XrVector2f rightStick{ 0.0f, 0.0f };
    char xrProfileTag[16]{ "NONE" };      // e.g. "PICO4", "TOUCH", "INDEX", "SIMPL"
    char lastActionTag[16]{ "---" };      // e.g. "RELOAD", "PRI", "SEC", "GREN"

    // ---- Wave 4: Mounted Weapon / Gunner Seat HUD, Optical Scope & 3D Barrel Reticle ----
    bool isMountedWeapon = false;
    bool isMountedWeaponDamped = false;
    bool mountedUsesOverheat = false;
    float mountedOverheat = 0.0f;          // [0.0 .. 1.0]
    bool mountedIsOverheated = false;
    bool mountedWeaponVisible = false;
    bool hasMountedSightAnchor = false;
    DirectX::XMFLOAT3 mountedSightStagePos{ 0.0f, 0.0f, 0.0f };
    bool hasMountedReticleStagePos = false;
    DirectX::XMFLOAT3 mountedReticleStagePos{ 0.0f, 0.0f, 0.0f };
    bool opticalScopeVignetteRequested = false; // true during mounted optical/periscope zoom
    bool mountedHasMultipleWeapons = false;
    char mountedFireTypeLabel[12]{ "" };

    // ---- Wave 5 / 5.1: Plain White Dispersion/ADS/Shotgun Circle Reticle & Tank Optical Mask Guard ----
    float liveDispersionAngleRad = 0.030f;      // Live weapon dispersion half-angle (radians, hipfire + sustained fire bloom)
    float ironSightEyeAlignment = 0.0f;         // [0.0 = hipfire .. 1.0 = weapon raised to aiming eye]
    bool isMultiPelletShotgun = false;          // Wave 5.1: True when ShotConfigData::NumberOfBulletsPerShell > 1
    float shotgunPelletConeRad = 0.0f;          // Wave 5.1: Physical buckshot pellet spread cone half-angle (radians)
    bool mountedHasRealOpticalMask = false;     // True only when mounted zoom has a real optical mesh/reticle
    bool hasInfantryReticleStagePos = false;    // Recoil-synced infantry 3D reticle stage position (world->stage)
    DirectX::XMFLOAT3 infantryReticleStagePos{ 0.0f, 0.0f, 0.0f };

    // ---- Wave 11 / 11.2: Support Mortar Iris-Open Vignette, Low-Left Map Outer-Top HUD Anchor, Single-Eye Sniper Scope & Dual-Tube Periscope ----
    bool inDeployedMortar = false;
    bool inMortarShellCamera = false;
    float mortarIrisFadeAlpha = 0.0f;           // [0.0 = iris open .. 1.0 = full black cut], expands outward from center!
    bool hasMortarHudAnchor = false;            // 3D Stage-space anchor outside & above the outer top rim of the low-left mortar map
    DirectX::XMFLOAT3 mortarHudAnchorStagePos{ 0.0f, 0.0f, 0.0f };
    uint8_t opticalScopeEyeMask = 0;            // 0=None, 1=Left Eye, 2=Right Eye, 3=Both Eyes (Periscope/Binoculars)
    bool opticalScopeIsPeriscope = false;
    float opticalMagnification = 1.0f;
    DirectX::XMFLOAT2 eyepieceCenterTan[2]{ { 0.0f, 0.0f }, { 0.0f, 0.0f } };
    float eyepieceRollRad[2]{ 0.0f, 0.0f };

    // ---- Wave 12: Phase 1 Vehicle Hull HP, Seat Badge, 1..4 Slots, 4-Way Grip Chords, Authentic Optical Sights & Roll Vignette ----
    bool inVehicleDriver = false;
    bool inIndirectArtillery = false;
    bool hasVehicleHealth = false;
    float vehicleHealth = 100.0f;
    float vehicleMaxHealth = 100.0f;
    int32_t currentVehicleSeatIndex = 0;
    int32_t totalVehicleHumanSeats = 1;
    int32_t activeVehicleSlot = 0;
    int32_t vehicleSlotCount = 0;
    char vehicleSlotLabels[4][12]{ {""}, {""}, {""}, {""} };
    bool vehicleSelfRepairHeld = false;
    bool vehicleCanSelfRepair = false;
    bool vehicleLeftChordHeld = false;
    bool vehicleRightChordHeld = false;
    uint8_t vehicleLeftChordDir = 0;
    uint8_t vehicleRightChordDir = 0;
    uint8_t vehicleOpticalSightShape = 0;
    float vehicleDynamicRollVignette = 0.0f;

    // ---- Branch 1: One-time 8s non-blocking driver FrameGen warning banner (top of HMD FOV) ----
    bool showFrameGenWarningBanner = false;
    float frameGenWarningAlpha = 0.0f; // [0.0 .. 1.0] smooth fade-in/out

    // ---- Wave 15 / 16: MC-style Cavalry Melee Recharge Bar & Couched Lance Charge Circular Arc Ring ----
    bool showMeleeRechargeBar = false;
    float meleeRechargeProgress = 1.0f;
    float meleeRechargeBarAlpha = 0.0f;
    bool showLanceChargeRing = false;
    float lanceChargeRingProgress = 1.0f;
    bool lanceChargeRingIsCooldown = false;
    float lanceChargeRingAlpha = 0.0f;
};

/**
 * Pure D3D11 procedural 3D diegetic VR overlay rendered directly into each OpenXR eye RTV
 * after the scene blit, using each eye's exact OpenXR view * asymmetricProj matrix for
 * physically accurate binocular stereo parallax:
 *   1. 3D Hit-Depth Dynamic Reticle at exact muzzle ray hit distance (toggleable);
 *   2. Foregrip <25cm 3D proximity snap hint ring at foregripAnchorStagePos;
 *   3. Diegetic 3D Left-Wrist Tactical HUD & Right-Hand Gun-Side Micro Magazine Counter;
 *   4. Toggleable In-HMD Micro Debug Card above Left-Wrist HUD (OpenXR profile, focus,
 *      NATIVE/SCAN input mode, IK/ANIM status, live lit button matrix, stick crossbars, last action);
 *   5. Smooth Comfort Vignette around optical center (0.5, 0.5) & Head-in-Wall blackout fade (A11).
 *
 * Strictly executes on TID_Dx (D3D11 immediate context thread).
 */
class VRHudOverlay {
public:
    static constexpr float kMortarShellCamInnerRadius     = 0.265f;
    static constexpr float kMortarShellCamOuterRadius     = 0.365f;
    static constexpr float kPeriscopeRangefinderCenterTanY = -0.280f;

    VRHudOverlay() = default;
    ~VRHudOverlay();

    bool Initialize(ID3D11Device* device);
    void Shutdown();
    bool IsInitialized() const { return m_initialized; }

    // Call once per OpenXR frame on TID_Dx before the per-eye loop to update smooth damping
    // and build the shared stage-space 3D geometry vertex buffer.
    void BeginFrame(ID3D11DeviceContext* context, const HudOverlayFrameData& data);

    // Call inside the per-eye loop after the scene blit (with eye RTV already bound).
    void RenderForEye(
        ID3D11DeviceContext* context,
        size_t eyeIndex,
        const XrView& eyeView,
        const HudOverlayFrameData& data);

private:
    struct HudColorVertex {
        DirectX::XMFLOAT3 pos;
        DirectX::XMFLOAT4 col;
    };

    struct VignetteVertex {
        DirectX::XMFLOAT2 pos;
        DirectX::XMFLOAT2 uv;
    };

    struct alignas(16) Hud3DConstantBuffer {
        DirectX::XMMATRIX viewProjection;
    };

    struct alignas(16) VignetteConstantBuffer {
        DirectX::XMFLOAT4 params;        // x = vignetteStrength, y = innerRadius, z = outerRadius, w = headWallFadeAlpha
        DirectX::XMFLOAT4 center;        // xy = (0.5, 0.5), z = opticalShapeMode (0..4), w = opticalShapeAlpha
        DirectX::XMFLOAT4 eyeFovTan;     // (tanLeft, tanRight, tanUp, tanDown)
        DirectX::XMFLOAT4 scopeXform;    // (centerTanX, centerTanY, cosRoll, sinRoll)
        DirectX::XMFLOAT4 opticalParams; // x = tanEyepieceHalf, y = magnification, z = unused, w = pulsePhase
    };

    void AppendPanelQuad(
        const DirectX::XMMATRIX& panelToStage,
        float x0, float y0, float x1, float y1, float zOff,
        const DirectX::XMFLOAT4& col);

    void AppendPanelBorder(
        const DirectX::XMMATRIX& panelToStage,
        float x0, float y0, float x1, float y1, float thickness, float zOff,
        const DirectX::XMFLOAT4& col);

    void AppendSevenSegDigit(
        const DirectX::XMMATRIX& panelToStage,
        char ch,
        float x, float y, float w, float h, float t, float zOff,
        const DirectX::XMFLOAT4& col);

    void AppendSevenSegText(
        const DirectX::XMMATRIX& panelToStage,
        const char* text,
        float rightX, float bottomY, float digitW, float digitH, float spacing, float thickness, float zOff,
        const DirectX::XMFLOAT4& col);

    void AppendSevenSegNumber(
        const DirectX::XMMATRIX& panelToStage,
        int32_t value,
        int minDigits,
        float rightX, float bottomY, float digitW, float digitH, float spacing, float thickness, float zOff,
        const DirectX::XMFLOAT4& col);

    // Compact 3x5 procedural bitmap font rendered as crisp quads for short uppercase debug tags
    void AppendMiniText(
        const DirectX::XMMATRIX& panelToStage,
        const char* text,
        float startX, float bottomY, float pixelSize, float zOff,
        const DirectX::XMFLOAT4& col);

    void BuildLeftWristHud(const HudOverlayFrameData& data);
    void BuildInHmdDebugPanel(const HudOverlayFrameData& data, const DirectX::XMMATRIX& wristPanelToStage);
    void BuildFloatingDebugPanel(const HudOverlayFrameData& data);
    void BuildMountedWeaponHud(const HudOverlayFrameData& data);
    void BuildVehicleChordCrossOverlay(
        const HudOverlayFrameData& data,
        const DirectX::XMMATRIX& panelToStage,
        bool placeOnRightSide);
    void BuildGunSideHud(const HudOverlayFrameData& data);
    void BuildForegripProximityRing(const HudOverlayFrameData& data);
    void BuildDynamic3DReticle(const HudOverlayFrameData& data);
    void BuildFrameGenWarningBanner(const HudOverlayFrameData& data);
    void BuildCollimatedPeriscopeRangefinderHud(const HudOverlayFrameData& data);

    bool m_initialized = false;
    UINT m_vertexCapacity = 32768;
    UINT m_vertexCount = 0;
    UINT m_stageVertexCount = 0;
    UINT m_eyepieceVertexStart = 0;
    UINT m_eyepieceVertexCount = 0;

    float m_vignetteCurrentAlpha = 0.0f;
    float m_rollVignetteCurrentAlpha = 0.0f;
    float m_opticalScopeVignetteAlpha = 0.0f;
    float m_wristVisibilityAlpha = 0.28f;
    float m_pulseClockSeconds = 0.0f;

    std::vector<HudColorVertex> m_triVerts;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_triVS;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_triPS;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> m_triLayout;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_dynamicTriVB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb3D;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vignetteVS;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_vignettePS;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> m_vignetteLayout;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_quadVB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_quadIB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cbVignette;

    Microsoft::WRL::ComPtr<ID3D11BlendState> m_blendState;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_rasterizerState;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_depthStencilState;
};

} // namespace bf1vr::render

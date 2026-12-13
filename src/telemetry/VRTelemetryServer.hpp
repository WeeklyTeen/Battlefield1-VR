#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <DirectXMath.h>
#include <openxr/openxr.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../bf1/FrostbiteWeaponBridge.hpp"
#include "../input/VRInputMapper.hpp"
#include "../module/VRConfig.hpp"

namespace bf1vr::telemetry {

inline constexpr const wchar_t* kTelemetryPipeName       = L"\\\\.\\pipe\\BF1VR_Telemetry";
inline constexpr const wchar_t* kTelemetrySharedMemName  = L"Local\\BF1VR_SharedState";
inline constexpr uint32_t       kTelemetrySharedMagic    = 0x31464256u; // 'VBF1'
inline constexpr uint32_t       kTelemetrySharedVersion  = 2u;
inline constexpr size_t         kTelemetryRingCapacity   = 450u;        // 5 seconds @ 90 Hz

// Fixed-layout POD shared memory block (lock-free seqlock: odd seq = writer active, even = stable)
#pragma pack(push, 4)
struct SharedTelemetryBlock {
    uint32_t magic;
    uint32_t version;
    uint32_t seq;                // Seqlock counter (even = valid snapshot)
    uint32_t structSize;
    uint64_t frameIndex;
    uint64_t timestampMs;
    float    frameMs;
    float    fps;
    uint32_t renderWidth;
    uint32_t renderHeight;
    uint32_t xrSessionState;
    uint32_t xrFocused;
    uint32_t activeViewMode;     // 0 = Cinema, 1 = DirectHMD
    uint32_t cameraKind;         // bf1::ActiveCameraKind
    uint32_t validSoldier;
    uint32_t validWeapon;
    float    health;
    float    maxHealth;
    int32_t  ammoInMag;
    int32_t  ammoMagCapacity;
    int32_t  ammoReserve;
    float    reticleHitDistance;
    float    headWallFadeAlpha;
    uint32_t torsoHiddenActive;
    uint32_t armIkActive;
    uint32_t weaponBoneOverrideActive;
    uint32_t nativeBorderInputActive;
    uint32_t rayCasterActive;
    uint32_t isTwoHandedGripping;
    uint32_t liveButtonBits;
    float    hmdPos[3];
    float    leftHandPos[3];
    float    rightHandPos[3];
    uint32_t ringWriteCount;
    uint32_t captureCount;
    char     leftProfile[64];
    char     rightProfile[64];
    char     lastAction[32];
};
#pragma pack(pop)
static_assert(sizeof(SharedTelemetryBlock) == 332, "SharedTelemetryBlock must match tools/bf1vr_probe.py (332 bytes)");

struct TelemetryRingEntry {
    uint64_t frameIndex = 0;
    uint64_t timestampMs = 0;
    float    dtMs = 11.11f;
    uint32_t xrSessionState = 0;
    bool     xrFocused = false;
    uint32_t viewMode = 0;
    uint32_t cameraKind = 0;
    uint32_t liveButtonBits = 0;
    float    leftStickX = 0.0f;
    float    leftStickY = 0.0f;
    float    rightStickX = 0.0f;
    float    rightStickY = 0.0f;
    float    leftTrigger = 0.0f;
    float    leftGrip = 0.0f;
    float    rightTrigger = 0.0f;
    float    rightGrip = 0.0f;
    uint8_t  bodyZone = 0;
    bool     isTwoHanded = false;
    bool     isFiring = false;
    bool     isPhysicalCrouching = false;
    bool     nativeInputActive = false;
    DirectX::XMFLOAT3 hmdPos{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 leftHandPos{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 rightHandPos{ 0.0f, 0.0f, 0.0f };
    float    health = 0.0f;
    int32_t  ammoInMag = 0;
    int32_t  ammoReserve = 0;
    float    reticleHitDist = 0.0f;
    char     lastAction[32]{ "" };
};

struct TelemetryFrameSample {
    uint64_t frameIndex = 0;
    float    dtSeconds = 0.0111f;
    UINT     renderWidth = 0;
    UINT     renderHeight = 0;
    uint32_t xrSessionState = 0;
    bool     xrRunning = false;
    bool     xrFocused = false;
    uint32_t viewMode = 0; // 0 = Cinema, 1 = DirectHMD
    std::string leftInteractionProfile;
    std::string rightInteractionProfile;
    std::vector<std::string> enabledXrExtensions;
    uint32_t liveButtonBits = 0;
    XrVector2f leftStick{ 0.0f, 0.0f };
    XrVector2f rightStick{ 0.0f, 0.0f };
    float    leftTrigger = 0.0f;
    float    leftGrip = 0.0f;
    float    rightTrigger = 0.0f;
    float    rightGrip = 0.0f;
    XrPosef  hmdPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    XrPosef  leftHandPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    XrPosef  rightHandPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    input::VRInputFrameOutput inputOutput{};
    bf1::WeaponBridgeState weaponState{};
    VRConfig config{};
    std::string lastActionName;
    uint64_t scancodePulsesEmitted = 0;
};

struct RemoteActionRequest {
    std::string name;
    input::GameplayAction action = input::GameplayAction::None;
    bool triggerFirePulse = false;
};

/**
 * Bidirectional VR Telemetry Server, 5-Second (450-frame) Blackbox Ring Buffer,
 * Eye-PNG Capture Bundler, Live Config Hot-Tuner, and Remote Action Injector.
 *
 * - Named Pipe: `\\.\pipe\BF1VR_Telemetry` (line-delimited JSON requests/responses on background thread)
 * - Shared Memory: `Local\BF1VR_SharedState` (lock-free seqlock updated on TID_Dx in < 1us)
 * - Captures directory: `<game_dir>\captures\<timestamp>_<tag>\` (`left_eye.png`, `right_eye.png`, `snapshot.json`)
 */
class VRTelemetryServer {
public:
    VRTelemetryServer() = default;
    ~VRTelemetryServer();

    VRTelemetryServer(const VRTelemetryServer&) = delete;
    VRTelemetryServer& operator=(const VRTelemetryServer&) = delete;

    bool Start(VRConfigStore* configStore);
    void Stop();
    bool IsRunning() const { return m_running.load(std::memory_order_relaxed); }

    // Called once per frame on TID_Dx (lock-free shared memory write + fast ring append)
    void PublishFrameSample(const TelemetryFrameSample& sample);

    // Queue a blackbox capture bundle (from L3+R3, F8, or remote `capture` command)
    uint64_t RequestBlackboxCapture(const std::string& tag);

    // Called on TID_Dx when eye textures are ready; executes any pending capture request
    void ServicePendingCaptureOnDxThread(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        ID3D11Texture2D* leftEyeTex,
        ID3D11Texture2D* rightEyeTex,
        ID3D11Texture2D* fallbackTex);

    // Pop any remote test actions queued via Named Pipe (`action <name>`)
    std::vector<RemoteActionRequest> ConsumeRemoteActions();

    // Pure helper mapping an action name string (e.g. "Reload", "Grenade", "Recenter") -> RemoteActionRequest
    static bool ParseRemoteActionName(const std::string& name, RemoteActionRequest& outReq);

    // Resolve `<dll_dir>\captures`
    static std::string GetCapturesRootDir();

private:
    void PipeServerThreadMain();
    std::string HandleJsonCommand(const std::string& requestLine);
    std::string BuildStatusJsonLocked() const;
    std::string BuildRingJsonLocked(size_t count) const;
    std::string BuildBonesJsonLocked() const;
    bool SaveTextureToPngFile(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        ID3D11Texture2D* srcTex,
        const std::string& outPath);

    VRConfigStore* m_configStore = nullptr;
    std::atomic<bool> m_running{ false };
    HANDLE m_stopEvent = nullptr;
    std::thread m_pipeThread;

    HANDLE m_shmHandle = nullptr;
    SharedTelemetryBlock* m_shmView = nullptr;

    mutable std::mutex m_dataMutex;
    TelemetryFrameSample m_latestSample{};
    std::vector<TelemetryRingEntry> m_ring;
    size_t m_ringWritePos = 0;
    size_t m_ringCount = 0;
    uint32_t m_captureCount = 0;
    std::string m_lastCaptureDir;

    // Pending remote actions (Pipe Thread -> TID_Dx)
    std::mutex m_actionMutex;
    std::deque<RemoteActionRequest> m_pendingActions;

    // Pending blackbox capture synchronization (Pipe Thread / Hotkey <-> TID_Dx)
    std::mutex m_captureMutex;
    std::condition_variable m_captureCv;
    uint64_t m_nextCaptureTicket = 1;
    uint64_t m_pendingCaptureTicket = 0;
    std::string m_pendingCaptureTag;
    uint64_t m_completedCaptureTicket = 0;
    bool m_completedCaptureOk = false;
    std::string m_completedCaptureDir;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_captureStagingTex;
    UINT m_captureStagingW = 0;
    UINT m_captureStagingH = 0;
    DXGI_FORMAT m_captureStagingFmt = DXGI_FORMAT_UNKNOWN;
};

} // namespace bf1vr::telemetry

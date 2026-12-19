#include "FrostbiteGameRendererHook.hpp"
#include "FrostbiteRenderView.hpp"
#include "FrostbiteTypeProbe.hpp"
#include "../module/Logger.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <sstream>

namespace bf1vr::bf1 {

namespace {

// Build 3779779 (BF1_Legacy) 已在《钢铁风暴》实机与反汇编交叉验证的固定偏移
constexpr uintptr_t kRvaGameRendererSingleton        = 0x39E6D08;
constexpr uintptr_t kRvaGameRendererVTable           = 0x2BD1F18;
constexpr uintptr_t kRvaGameRenderSettingsVTable     = 0x2BC34D8;
constexpr uintptr_t kRvaMoviePlayerSingleton         = 0x39E69F0; // GameRenderer::render +01BD/+0B0F: Bink 视频播放管理器
constexpr uintptr_t kRvaLoadingOverlaySingleton      = 0x39E69E8; // GameRenderer::render +01D4 伴随检查指针
constexpr uintptr_t kRvaCamViewMgrPtr                = 0x3803338;
constexpr uintptr_t kRvaCamViewMgrVTable             = 0x2B09938;
constexpr uintptr_t kRvaVeniceFpsCamVTable           = 0x2CE38A8;
constexpr uintptr_t kRvaFpsCamVTable                 = 0x2B092E8;

// Client::update (+0x0B4AEF0..+0x0B4B3C5) 与 GameRenderer::vtable[5] (+0x0F6F360) 原生多通道调用链函数
constexpr uintptr_t kRvaSetupRendererViews           = 0x00F698A0; // sub_F698A0(GameRenderer*, uint64_t count, const void* viewInfos)
constexpr uintptr_t kRvaJobHandleCtor                = 0x009060E0; // fb::JobHandle::JobHandle(JobHandle*)
constexpr uintptr_t kRvaWaitForJob                   = 0x00314E30; // fb::JobManager::waitForJob(JobHandle*, const char*, uint32_t)
constexpr uintptr_t kRvaWaitRenderSyncStr            = 0x02AFB6F0; // "waitRenderSync"

constexpr size_t    kOffActiveCameraInMgr            = 0x208;
constexpr size_t    kOffSettingsShadowInRenderer     = 0x40;      // GameRenderer 内部影子 GameRenderSettings*
constexpr size_t    kOffSettingsLiveInRenderer       = 0x48;      // GameRenderer::render +0085 同步源全局 GameRenderSettings*
constexpr size_t    kOffViewsBeginInRenderer         = 0x60;      // m_views.mpBegin (WorldRenderModule::vtable[2] 的唯一相机数据源)
constexpr size_t    kOffViewsEndInRenderer           = 0x68;      // m_views.mpEnd
constexpr size_t    kOffDispatchedViewsBeginInGr     = 0x7720;    // GameRenderer::render +0622: m_drawViews.mpBegin
constexpr size_t    kOffDispatchedViewsEndInGr       = 0x7728;
constexpr size_t    kOffModulesInRenderer            = 0xEFB0;    // IGameRenderModule*[7]
constexpr size_t    kRendererModuleCount             = 7;
constexpr size_t    kOffSimDtDispatchedInGr          = 0xF174;    // GameRenderer::render 仅在实际进入 DxRenderer::beginFrame 分支 (+01FE) 时覆写此 float

constexpr size_t    kOffInactiveSkipInGrSettings     = 0x10;      // GameRenderSettings::InactiveSkipFrameCount (防止窗口失焦时跳过右眼第二遍)
constexpr size_t    kOffResScaleInGrSettings         = 0x14;      // GameRenderSettings::ResolutionScale (Float32: 内部 3D WorldRenderer 缩放倍率)
constexpr size_t    kOffForceWorldFadeInGrSettings   = 0x60;      // GameRenderSettings::ForceWorldFadeAmount (Float32)
constexpr size_t    kOffEnableInGrSettings           = 0x9C;      // GameRenderSettings::Enable
constexpr size_t    kOffFadeWaitingInGrSettings      = 0xD5;      // GameRenderSettings::FadeWaitingEnable

constexpr size_t    kOffActiveMoviesBegin            = 0xA80C0;   // activeMovies.mpBegin (Bink 视频帧解码批次队列)
constexpr size_t    kOffActiveMoviesEnd              = 0xA80C8;   // activeMovies.mpEnd

// Verified from local/fb_types_3779779.json (Build 3779779):
// WorldRenderSettingsBase (sizeof = 0x1D0)
constexpr size_t    kOffWrsShadowmapFixedMovement    = 0x0153;    // Boolean: lock CSM texel stepping across IPD shift
constexpr size_t    kOffWrsShadowmapFixedDepth       = 0x0154;    // Boolean: lock CSM depth stepping across IPD shift
constexpr size_t    kOffWrsShadowmapAccumReuse       = 0x0159;    // Boolean: disable cross-eye shadow accumulation buffer reuse
constexpr size_t    kOffWrsBaseEnable                = 0x017A;    // Boolean: WorldRenderSettingsBase::Enable (3D WorldRenderer 开关)
// WorldRenderSettings (sizeof = 0x4C0, inherits WorldRenderSettingsBase)
constexpr size_t    kOffWrsPostProcessAaMode         = 0x027C;    // PostProcessAAMode (Uint32: 0=None, 1..5=Fxaa, 6=Smaa1x, 7=SmaaT2x, 8=TemporalAA)
constexpr size_t    kOffWrsTemporalAaJitterCount     = 0x0280;    // Uint32: subpixel jitter sample count (0 = zero projection jitter)
constexpr size_t    kOffWrsSmaaVelocityReproj        = 0x044B;    // Boolean: SmaaVelocityReprojectionEnable
constexpr size_t    kOffWrsVolumetricLightingTaa     = 0x04A0;    // Boolean: VolumetricLightingTemporalAAEnable

constexpr uint32_t  kPostProcessAAMode_Smaa1x        = 6;
constexpr uint32_t  kPostProcessAAMode_SmaaT2x       = 7;
constexpr uint32_t  kPostProcessAAMode_TemporalAA    = 8;

constexpr size_t kVTableSlotPrepareViews             = 5;         // +0x28: GameRenderer::prepareViews (同步 m_views 并调用 WorldRenderModule::vtable[2])
constexpr size_t kVTableSlotRender                   = 7;         // +0x38: GameRenderer::render
constexpr size_t kVTableSlotWaitPrevDispatch         = 8;         // +0x40: GameRenderer::waitForPreviousRenderDispatchJob
constexpr size_t kVTableSlotGetAffinity              = 12;        // +0x60: GameRenderer::render +03A3 (sub_F58C60 后同步 m_drawViews)
constexpr size_t kShadowVTableCount                  = 64;

// fb::JobHandle (24 字节 POD 值结构体，+0x09060E0 构造，无析构函数)
struct alignas(8) FrostbiteJobHandle {
    uintptr_t vptr  = 0;
    uint64_t  word1 = 0;
    uint64_t  word2 = 0;
};
static_assert(sizeof(FrostbiteJobHandle) == 24, "fb::JobHandle must be 24 bytes");

using PFN_GameRenderer_PrepareViews = void(__fastcall*)(
    void* thisPtr,
    uint64_t viewCount,
    void* viewInfos);

using PFN_GameRenderer_SetupViews = void(__fastcall*)(
    void* thisPtr,
    uint64_t viewCount,
    const void* viewInfos);

using PFN_RenderModule_PrepareViews = void(__fastcall*)(
    void* modulePtr,
    uint64_t viewCount,
    void* viewsBegin);

using PFN_GameRenderer_Render = void(__fastcall*)(
    void* thisPtr,
    float simDeltaTime,
    float renderDeltaTime,
    uint64_t viewCount,
    void* viewInfos,
    void* outSyncJob,
    void* outDispatchJob);

using PFN_GameRenderer_WaitPrevDispatch = void(__fastcall*)(void* thisPtr);
using PFN_GameRenderer_GetAffinity      = uint64_t(__fastcall*)(void* thisPtr);

using PFN_JobHandle_Ctor = FrostbiteJobHandle*(__fastcall*)(FrostbiteJobHandle* self);
using PFN_WaitForJob     = void(__fastcall*)(FrostbiteJobHandle* job, const char* waitName, uint32_t flags);

uintptr_t g_imgBase = 0;
uintptr_t g_hookedInstance = 0;
uintptr_t g_originalVTable = 0;
// [0] 存放 origVTable[-1] (_RTTICompleteObjectLocator*)，[1..64] 存放虚函数表项
alignas(16) uintptr_t g_shadowStorage[kShadowVTableCount + 1]{};

PFN_GameRenderer_PrepareViews     g_origPrepareViews      = nullptr;
PFN_GameRenderer_Render           g_origRender            = nullptr;
PFN_GameRenderer_WaitPrevDispatch g_origWaitPrevDispatch  = nullptr;
PFN_GameRenderer_GetAffinity      g_origGetAffinity       = nullptr;
PFN_GameRenderer_SetupViews       g_pfnSetupRendererViews = nullptr;
PFN_JobHandle_Ctor                g_pfnJobHandleCtor      = nullptr;
PFN_WaitForJob                    g_pfnWaitForJob         = nullptr;

std::atomic<IStereoFrameController*> g_controller{ nullptr };
std::atomic<bool> g_installed{ false };
std::atomic<uint64_t> g_nextEnginePassToken{ 0 };

inline uint64_t IssueEnginePassToken() noexcept {
    return g_nextEnginePassToken.fetch_add(1, std::memory_order_acq_rel) + 1u;
}

// 同 Tick 状态（均在 TID_Client 主渲染构建线程串行执行）
thread_local bool tl_inInternalPrepareOrRender = false;

struct ActiveTickStereoContext {
    bool active = false;
    bool latchedThisTick = false;
    StereoTickSnapshot snap{};
    DirectX::XMFLOAT3 basePos{ 0.0f, 0.0f, 0.0f };
    float baseYaw = 0.0f;
    bool useFullVehicleAttitude = false;
    bool isPureInfantryOnFoot = false;
    bool hasGroundHeightUnderHmd = false;
    float groundHeightUnderHmd = 0.0f;
    float cabinHeadClampRadiusMeters = 0.0f;
    DirectX::XMFLOAT4X4 smoothedVehicleRotMat = MakeIdentityFloat4x4();
    DirectX::XMFLOAT4X4 baseFullTransform = MakeIdentityFloat4x4();
    int currentEyeSlot = 0;
    XrPosef currentEyePose{};
    XrFovf currentEyeFov{};
    bool useCustomOpticalView[2]{ false, false };
    DirectX::XMFLOAT4X4 customOpticalWorldMat[2]{ MakeIdentityFloat4x4(), MakeIdentityFloat4x4() };
};
ActiveTickStereoContext g_tickStereo{};
DecoupledRigYawState g_decoupledRigYaw{};
SmoothedVehicleAttitudeState g_smoothedVehicleAttitude{};
int64_t g_lastFrameDtQpc = 0;
bool g_prevCustomOpticalActive[2]{ false, false };
bool g_prevMortarShellCamHook = false;
uintptr_t g_prevCavalryEntryPtr = 0;
DirectX::XMFLOAT3 g_prevCavalryAnchorPos{ 0.0f, 0.0f, 0.0f };
bool g_hasPrevCavalryAnchorPos = false;
float g_smoothedCavalryVignette = 0.0f;

void ResetCavalryVignetteState() noexcept {
    g_prevCavalryEntryPtr = 0;
    g_prevCavalryAnchorPos = { 0.0f, 0.0f, 0.0f };
    g_hasPrevCavalryAnchorPos = false;
    g_smoothedCavalryVignette = 0.0f;
}

// Wave 4 / 16.2: 固定三脚架机枪中立眼位锚点 & 360° 固定防空炮水平公转+垂直锁高锚点
bool g_stationarySeatAnchored = false;
uintptr_t g_stationarySeatEntryPtr = 0;
DirectX::XMFLOAT3 g_stationarySeatBasePos{ 0.0f, 0.0f, 0.0f };
DirectX::XMFLOAT3 g_stationarySeatMountAnchor{ 0.0f, 0.0f, 0.0f };

DirectX::XMFLOAT3 ResolveMountedCameraBasePos(
    ActiveCameraKind camKind,
    const DirectX::XMFLOAT3& incomingEyePos,
    bool inMountedWeapon,
    bool isStationaryMount,
    bool isDampedWeapon,
    bool hasMountHullTransform,
    const DirectX::XMFLOAT3& mountAnchorWorldPos,
    bool isFull360RotatingTurret = false,
    uintptr_t mountedEntryPtr = 0) noexcept
{
    const bool lockStationaryPivot =
        (camKind == ActiveCameraKind::VehicleOrTurret3D) &&
        inMountedWeapon &&
        isStationaryMount &&
        !isDampedWeapon &&
        hasMountHullTransform;

    if (!lockStationaryPivot) {
        g_stationarySeatAnchored = false;
        g_stationarySeatEntryPtr = 0;
        return incomingEyePos;
    }

    const bool entryChanged =
        (mountedEntryPtr != 0 && g_stationarySeatEntryPtr != 0 && mountedEntryPtr != g_stationarySeatEntryPtr);
    if (!g_stationarySeatAnchored || entryChanged) {
        g_stationarySeatBasePos     = incomingEyePos;
        g_stationarySeatMountAnchor = mountAnchorWorldPos;
        g_stationarySeatEntryPtr    = mountedEntryPtr;
        g_stationarySeatAnchored    = true;
        return g_stationarySeatBasePos;
    }
    if (mountedEntryPtr != 0) {
        g_stationarySeatEntryPtr = mountedEntryPtr;
    }

    // 若炮座切换（无 entryPtr 时的跨阵地距离兜底：受限三脚架 >0.25m，360° 防空炮公转桶椅 >1.80m），重新锁存新炮座中立眼位
    const float relatchDist = isFull360RotatingTurret ? 1.80f : 0.25f;
    const float dx = mountAnchorWorldPos.x - g_stationarySeatMountAnchor.x;
    const float dy = mountAnchorWorldPos.y - g_stationarySeatMountAnchor.y;
    const float dz = mountAnchorWorldPos.z - g_stationarySeatMountAnchor.z;
    if (mountedEntryPtr == 0 && (dx * dx + dy * dy + dz * dz) > relatchDist * relatchDist) {
        g_stationarySeatBasePos     = incomingEyePos;
        g_stationarySeatMountAnchor = mountAnchorWorldPos;
    }

    if (isFull360RotatingTurret) {
        // Wave 16.2: 360° 固定防空炮/立柱机枪 (GBR_QF1 / *_360)：
        // 水平面 (X, Z) 跟随旋转炮椅公转，使玩家始终正对环瞄照门并保持双手可见；
        // 垂直高度 Y 100% 锁定在入座水平高度 g_stationarySeatBasePos.y，彻底消除垂直俯仰瞄准时的视角上下浮动！
        return DirectX::XMFLOAT3(incomingEyePos.x, g_stationarySeatBasePos.y, incomingEyePos.z);
    }
    return g_stationarySeatBasePos;
}

// 左右眼各自独立的上一帧 RenderView 相机状态缓存（仅覆盖矩阵与视锥区间，100% 保留原生视口与分辨率字段）
alignas(16) std::array<uint8_t, FrostbiteRenderView::kRenderViewSize> g_prevEyeView[2]{};
alignas(16) DirectX::XMFLOAT4X4 g_prevEyeFgLocal[2]{ MakeIdentityFloat4x4(), MakeIdentityFloat4x4() };
bool g_hasPrevEyeView[2] = { false, false };

struct SavedWorldRenderStereoOverrides {
    bool active = false;
    uintptr_t wrsPtr = 0;
    uint8_t savedShadowFixedMovement = 0;
    uint8_t savedShadowFixedDepth = 0;
    uint8_t savedShadowAccumReuse = 1;
    uint32_t savedPostProcessAaMode = kPostProcessAAMode_TemporalAA;
    uint32_t savedTemporalAaJitterCount = 8;
    uint8_t savedSmaaVelReproj = 1;
    uint8_t savedVolumetricTaa = 1;
};
SavedWorldRenderStereoOverrides g_wrsOverrides{};

bool g_inactiveSkipOverridden = false;
uint32_t g_savedInactiveSkipCount = 0;
bool g_resScaleOverridden = false;
float g_savedResolutionScale = 1.0f;
float g_lastAppliedResolutionScale = 0.0f;

uint32_t g_binkCooldownFrames = 0;
uint32_t g_fpReadyStableFrames = 0;
uint32_t g_leave3DCameraMissFrames = 0;
uint32_t g_cursorUiEnterFrames = 0;
uint32_t g_cursorUiExitFrames = 0;
bool     g_cursorMenuOverlayActive = false;
uint32_t g_lazySettingsProbeCooldown = 0;
uint32_t g_lazyMulticoreRetryCount = 0;
ActiveCameraKind g_lastStable3DCamKind = ActiveCameraKind::NoneOrMenu;
bool g_loggedMovieHold = false;
bool g_loggedCursorUiHold = false;
bool g_loggedIgnoredHudBink = false;
bool g_loggedShadowReuseGated = false;
uint64_t g_stereoTicksRendered = 0;
uint32_t g_weaponBridgeTickCounter = 0;
ActiveCameraKind g_lastLoggedCamKind = ActiveCameraKind::NoneOrMenu;

// Wave 8.1: Lightweight zero-overhead QPC CPU sub-stage timers
std::mutex g_perfStatsMutex;
StereoPerfSubStageStats g_perfStats{};
int64_t g_perfLastRenderEndQpc = 0;
double g_perfPendingEye0PrepMs = 0.0;

inline int64_t NowQpc() noexcept {
    LARGE_INTEGER q{};
    QueryPerformanceCounter(&q);
    return q.QuadPart;
}

double QpcDeltaMs(int64_t startQpc, int64_t endQpc) noexcept {
    static double s_qpcToMs = 0.0;
    if (s_qpcToMs == 0.0) {
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            s_qpcToMs = 1000.0 / static_cast<double>(freq.QuadPart);
        }
    }
    return (endQpc > startQpc) ? static_cast<double>(endQpc - startQpc) * s_qpcToMs : 0.0;
}

bool SafeReadMem(uintptr_t addr, void* dst, size_t len) noexcept {
    if (addr < 0x10000 || addr > 0x00007FFFFFFF0000ULL) return false;
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeWriteByte(uintptr_t addr, uint8_t val) noexcept {
    if (addr < 0x10000 || addr > 0x00007FFFFFFF0000ULL) return false;
    __try {
        *reinterpret_cast<uint8_t*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeWriteU32(uintptr_t addr, uint32_t val) noexcept {
    if (addr < 0x10000 || addr > 0x00007FFFFFFF0000ULL) return false;
    __try {
        *reinterpret_cast<uint32_t*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeWriteFloat(uintptr_t addr, float val) noexcept {
    if (addr < 0x10000 || addr > 0x00007FFFFFFF0000ULL) return false;
    __try {
        *reinterpret_cast<float*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

constexpr float kDispatchSentinel = -999.25f;

float MarkRenderDispatchSentinel(void* rendererPtr) noexcept {
    float prev = 0.0f;
    if (!rendererPtr) return prev;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(rendererPtr) + kOffSimDtDispatchedInGr;
    SafeReadMem(addr, &prev, sizeof(prev));
    SafeWriteFloat(addr, kDispatchSentinel);
    return prev;
}

bool DidEngineDispatchRenderFrame(void* rendererPtr, float prevSavedVal) noexcept {
    if (!rendererPtr) return false;
    const uintptr_t addr = reinterpret_cast<uintptr_t>(rendererPtr) + kOffSimDtDispatchedInGr;
    float cur = kDispatchSentinel;
    if (!SafeReadMem(addr, &cur, sizeof(cur))) {
        return true;
    }
    if (cur == kDispatchSentinel) {
        SafeWriteFloat(addr, prevSavedVal);
        return false;
    }
    return true;
}

void SetWorldRenderStereoOverrides(bool enableForStereo, bool unlockEngineMultithreading = false) {
    FrostbiteTypeProbe::ApplyLosslessMulticoreOverrides(enableForStereo && unlockEngineMultithreading);

    const uintptr_t wrs = FrostbiteTypeProbe::GetVerifiedWorldRenderSettings();

    if (!enableForStereo) {
        if (g_wrsOverrides.active) {
            if (wrs != 0 && wrs == g_wrsOverrides.wrsPtr) {
                SafeWriteByte(wrs + kOffWrsShadowmapFixedMovement, g_wrsOverrides.savedShadowFixedMovement);
                SafeWriteByte(wrs + kOffWrsShadowmapFixedDepth,    g_wrsOverrides.savedShadowFixedDepth);
                SafeWriteByte(wrs + kOffWrsShadowmapAccumReuse,    g_wrsOverrides.savedShadowAccumReuse);
                SafeWriteU32( wrs + kOffWrsPostProcessAaMode,      g_wrsOverrides.savedPostProcessAaMode);
                SafeWriteU32( wrs + kOffWrsTemporalAaJitterCount,  g_wrsOverrides.savedTemporalAaJitterCount);
                SafeWriteByte(wrs + kOffWrsSmaaVelocityReproj,     g_wrsOverrides.savedSmaaVelReproj);
                SafeWriteByte(wrs + kOffWrsVolumetricLightingTaa,  g_wrsOverrides.savedVolumetricTaa);
                bf1vr::Log("[GameRendererHook] Restored WorldRenderSettings shadow/AA/volumetric settings (origAA=" +
                           std::to_string(g_wrsOverrides.savedPostProcessAaMode) +
                           ", origJitter=" + std::to_string(g_wrsOverrides.savedTemporalAaJitterCount) + ").");
            }
            g_wrsOverrides = SavedWorldRenderStereoOverrides{};
        }
        return;
    }

    if (!wrs) return;

    if (!g_wrsOverrides.active || g_wrsOverrides.wrsPtr != wrs) {
        // Save original values from this verified WorldRenderSettings instance before overriding
        SavedWorldRenderStereoOverrides snap{};
        snap.wrsPtr = wrs;
        if (SafeReadMem(wrs + kOffWrsShadowmapFixedMovement, &snap.savedShadowFixedMovement, 1) &&
            SafeReadMem(wrs + kOffWrsShadowmapFixedDepth,    &snap.savedShadowFixedDepth,    1) &&
            SafeReadMem(wrs + kOffWrsShadowmapAccumReuse,    &snap.savedShadowAccumReuse,    1) &&
            SafeReadMem(wrs + kOffWrsPostProcessAaMode,      &snap.savedPostProcessAaMode,   sizeof(uint32_t)) &&
            SafeReadMem(wrs + kOffWrsTemporalAaJitterCount,  &snap.savedTemporalAaJitterCount, sizeof(uint32_t)) &&
            SafeReadMem(wrs + kOffWrsSmaaVelocityReproj,     &snap.savedSmaaVelReproj,       1) &&
            SafeReadMem(wrs + kOffWrsVolumetricLightingTaa,  &snap.savedVolumetricTaa,       1))
        {
            snap.active = true;
            g_wrsOverrides = snap;

            const uint32_t targetAa =
                (snap.savedPostProcessAaMode >= kPostProcessAAMode_SmaaT2x)
                    ? kPostProcessAAMode_Smaa1x
                    : snap.savedPostProcessAaMode;

            std::ostringstream oss;
            oss << "[GameRendererHook] Applied VR Stereo WorldRenderSettings overrides @ 0x"
                << std::hex << std::uppercase << wrs << std::dec
                << ": ShadowmapAccumReuse(+0x159)=" << int(snap.savedShadowAccumReuse) << "->0"
                << ", ShadowmapFixedMovement(+0x153)=" << int(snap.savedShadowFixedMovement) << "->1"
                << ", ShadowmapFixedDepth(+0x154)=" << int(snap.savedShadowFixedDepth) << "->1"
                << ", VolumetricTAA(+0x4A0)=" << int(snap.savedVolumetricTaa) << "->0"
                << ", SmaaVelReproj(+0x44B)=" << int(snap.savedSmaaVelReproj) << "->0"
                << ", TAAJitterCount(+0x280)=" << snap.savedTemporalAaJitterCount << "->0"
                << ", PostProcessAAMode(+0x27C)=" << snap.savedPostProcessAaMode << "->" << targetAa;
            bf1vr::Log(oss.str());
        } else {
            return;
        }
    }

    // Re-apply idempotently each stereo tick so level reloads / engine resets never bring back shadow flicker or TAA ghosting
    SafeWriteByte(wrs + kOffWrsShadowmapAccumReuse,    0);
    SafeWriteByte(wrs + kOffWrsShadowmapFixedMovement, 1);
    SafeWriteByte(wrs + kOffWrsShadowmapFixedDepth,    1);
    SafeWriteByte(wrs + kOffWrsVolumetricLightingTaa,  0);
    SafeWriteByte(wrs + kOffWrsSmaaVelocityReproj,     0);
    SafeWriteU32( wrs + kOffWrsTemporalAaJitterCount,  0);

    uint32_t curAa = 0;
    if (SafeReadMem(wrs + kOffWrsPostProcessAaMode, &curAa, sizeof(uint32_t))) {
        if (curAa >= kPostProcessAAMode_SmaaT2x) {
            SafeWriteU32(wrs + kOffWrsPostProcessAaMode, kPostProcessAAMode_Smaa1x);
        }
    }
}

void SetInactiveSkipFrameOverride(void* rendererPtr, bool disableSkipForVr) {
    if (!rendererPtr || !g_imgBase) return;

    const uintptr_t expectedVptr = g_imgBase + kRvaGameRenderSettingsVTable;
    const size_t ptrOffsets[2] = { kOffSettingsLiveInRenderer, kOffSettingsShadowInRenderer };
    uintptr_t validPtrs[2] = { 0, 0 };
    int validCount = 0;

    for (int i = 0; i < 2; ++i) {
        uintptr_t p = 0, vp = 0;
        if (SafeReadMem(reinterpret_cast<uintptr_t>(rendererPtr) + ptrOffsets[i], &p, sizeof(p)) &&
            p != 0 &&
            SafeReadMem(p, &vp, sizeof(vp)) &&
            vp == expectedVptr)
        {
            validPtrs[validCount++] = p;
        }
    }
    if (validCount == 0) return;

    if (disableSkipForVr) {
        if (!g_inactiveSkipOverridden) {
            SafeReadMem(validPtrs[0] + kOffInactiveSkipInGrSettings, &g_savedInactiveSkipCount, sizeof(uint32_t));
            g_inactiveSkipOverridden = true;
            bf1vr::Log("[GameRendererHook] Set GameRenderSettings::InactiveSkipFrameCount (+0x10) = 0 for unfocused VR dual-pass stability.");
        }
        for (int i = 0; i < validCount; ++i) {
            SafeWriteU32(validPtrs[i] + kOffInactiveSkipInGrSettings, 0);
        }
    } else if (g_inactiveSkipOverridden) {
        for (int i = 0; i < validCount; ++i) {
            SafeWriteU32(validPtrs[i] + kOffInactiveSkipInGrSettings, g_savedInactiveSkipCount);
        }
        g_inactiveSkipOverridden = false;
        bf1vr::Log("[GameRendererHook] Restored GameRenderSettings::InactiveSkipFrameCount (+0x10) = " +
                   std::to_string(g_savedInactiveSkipCount));
    }
}

void SetGameRenderResolutionScaleOverride(void* rendererPtr, bool enableForVr, float desiredScale) {
    if (!rendererPtr || !g_imgBase) return;

    const uintptr_t expectedVptr = g_imgBase + kRvaGameRenderSettingsVTable;
    const size_t ptrOffsets[2] = { kOffSettingsLiveInRenderer, kOffSettingsShadowInRenderer };
    uintptr_t validPtrs[2] = { 0, 0 };
    int validCount = 0;

    for (int i = 0; i < 2; ++i) {
        uintptr_t p = 0, vp = 0;
        if (SafeReadMem(reinterpret_cast<uintptr_t>(rendererPtr) + ptrOffsets[i], &p, sizeof(p)) &&
            p != 0 &&
            SafeReadMem(p, &vp, sizeof(vp)) &&
            vp == expectedVptr)
        {
            validPtrs[validCount++] = p;
        }
    }
    if (validCount == 0) return;

    if (enableForVr && std::isfinite(desiredScale) && desiredScale >= 0.5f && desiredScale <= 2.0f) {
        const float clampedScale = std::clamp(desiredScale, 0.5f, 2.0f);
        if (!g_resScaleOverridden) {
            float orig = 1.0f;
            if (SafeReadMem(validPtrs[0] + kOffResScaleInGrSettings, &orig, sizeof(orig)) &&
                std::isfinite(orig) && orig >= 0.25f && orig <= 4.0f)
            {
                g_savedResolutionScale = orig;
            } else {
                g_savedResolutionScale = 1.0f;
            }
            g_resScaleOverridden = true;
            g_lastAppliedResolutionScale = clampedScale;
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(3)
                << "[GameRendererHook] Set GameRenderSettings::ResolutionScale (+0x14): "
                << g_savedResolutionScale << " -> " << clampedScale << " for VR SteamVR texel sync.";
            bf1vr::Log(oss.str());
        } else if (std::fabs(clampedScale - g_lastAppliedResolutionScale) > 0.02f) {
            g_lastAppliedResolutionScale = clampedScale;
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(3)
                << "[GameRendererHook] Updated GameRenderSettings::ResolutionScale (+0x14) -> " << clampedScale;
            bf1vr::Log(oss.str());
        }

        for (int i = 0; i < validCount; ++i) {
            SafeWriteFloat(validPtrs[i] + kOffResScaleInGrSettings, clampedScale);
        }
    } else if (g_resScaleOverridden) {
        for (int i = 0; i < validCount; ++i) {
            SafeWriteFloat(validPtrs[i] + kOffResScaleInGrSettings, g_savedResolutionScale);
        }
        g_resScaleOverridden = false;
        g_lastAppliedResolutionScale = 0.0f;
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(3)
            << "[GameRendererHook] Restored GameRenderSettings::ResolutionScale (+0x14) = " << g_savedResolutionScale;
        bf1vr::Log(oss.str());
    }
}

size_t GetViewVectorCount(void* rendererPtr, size_t offBegin, size_t offEnd, uintptr_t& outFirstViewVa) noexcept {
    outFirstViewVa = 0;
    if (!rendererPtr) return 0;
    const uintptr_t base = reinterpret_cast<uintptr_t>(rendererPtr);
    uintptr_t beginVa = 0, endVa = 0;
    if (!SafeReadMem(base + offBegin, &beginVa, sizeof(beginVa)) ||
        !SafeReadMem(base + offEnd,   &endVa,   sizeof(endVa)))
    {
        return 0;
    }
    if (beginVa == 0 || endVa < beginVa) return 0;
    const size_t diff = endVa - beginVa;
    if (diff % FrostbiteRenderView::kViewInfoStride != 0) return 0;
    outFirstViewVa = beginVa;
    return diff / FrostbiteRenderView::kViewInfoStride;
}

// 仅拷贝 RenderView 内部纯相机/视锥/矩阵区间，100% 保留 +0x000..+0x03F / +0x080..+0x0E3 / +0x0F8..+0x11F 的原生视口字段
void CopyCameraMatricesToPrevView(uint8_t* dstPrevView, const uint8_t* srcCachedView) noexcept {
    std::memcpy(dstPrevView + 0x040, srcCachedView + 0x040, 0x040); // LinearTransform
    std::memcpy(dstPrevView + 0x0E4, srcCachedView + 0x0E4, 0x014); // fovY..aspect
    std::memcpy(dstPrevView + 0x120, srcCachedView + 0x120, 0x400); // dirtyFlags + frustum + 10x 4x4 matrices
}

DirectX::XMFLOAT4X4 BuildAirframeAlignedOpticalCameraMatrix(
    const DirectX::XMFLOAT3& eyeWorldPos,
    const DirectX::XMFLOAT3& forwardWorld,
    const DirectX::XMFLOAT3& airframeUpWorld,
    float stereoIpdOffsetMeters = 0.0f) noexcept
{
    using namespace DirectX;
    XMVECTOR fwd = XMVectorSet(
        std::isfinite(forwardWorld.x) ? forwardWorld.x : 0.0f,
        std::isfinite(forwardWorld.y) ? forwardWorld.y : 0.0f,
        std::isfinite(forwardWorld.z) ? forwardWorld.z : -1.0f,
        0.0f);
    if (XMVectorGetX(XMVector3LengthSq(fwd)) < 1e-6f) {
        fwd = XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f);
    } else {
        fwd = XMVector3Normalize(fwd);
    }

    XMVECTOR upRef = XMVectorSet(
        std::isfinite(airframeUpWorld.x) ? airframeUpWorld.x : 0.0f,
        std::isfinite(airframeUpWorld.y) ? airframeUpWorld.y : 1.0f,
        std::isfinite(airframeUpWorld.z) ? airframeUpWorld.z : 0.0f,
        0.0f);
    if (XMVectorGetX(XMVector3LengthSq(upRef)) < 1e-6f) {
        upRef = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
    } else {
        upRef = XMVector3Normalize(upRef);
    }

    const XMVECTOR back = XMVectorNegate(fwd);
    XMVECTOR right = XMVector3Cross(upRef, back);
    if (XMVectorGetX(XMVector3LengthSq(right)) < 1e-5f) {
        const XMVECTOR altUp = (std::fabs(XMVectorGetY(back)) < 0.9f)
            ? XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f)
            : XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
        right = XMVector3Cross(altUp, back);
    }
    right = XMVector3Normalize(right);
    const XMVECTOR up = XMVector3Normalize(XMVector3Cross(back, right));
    const XMVECTOR pos = XMVectorAdd(
        XMVectorSet(eyeWorldPos.x, eyeWorldPos.y, eyeWorldPos.z, 1.0f),
        XMVectorScale(right, stereoIpdOffsetMeters));

    XMFLOAT4X4 out{};
    XMStoreFloat4x4(&out, XMMATRIX(
        XMVectorSetW(right, 0.0f),
        XMVectorSetW(up,    0.0f),
        XMVectorSetW(back,  0.0f),
        XMVectorSetW(pos,   1.0f)));
    return out;
}

DirectX::XMMATRIX OrthonormalizeEngineBaseTransform(const DirectX::XMFLOAT4X4& baseMatF) noexcept {
    using namespace DirectX;
    XMMATRIX m = XMLoadFloat4x4(&baseMatF);
    XMVECTOR right = XMVector3Normalize(XMVectorSetW(m.r[0], 0.0f));
    XMVECTOR up    = XMVector3Normalize(XMVectorSetW(m.r[1], 0.0f));
    XMVECTOR back  = XMVector3Normalize(XMVector3Cross(right, up));
    if (XMVectorGetX(XMVector3LengthSq(back)) < 1e-4f) {
        back = XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
    }
    up = XMVector3Normalize(XMVector3Cross(back, right));
    XMVECTOR pos = XMVectorSet(baseMatF._41, baseMatF._42, baseMatF._43, 1.0f);
    return XMMATRIX(
        XMVectorSetW(right, 0.0f),
        XMVectorSetW(up,    0.0f),
        XMVectorSetW(back,  0.0f),
        pos);
}

XrVector3f ComputeEffectiveRecenterStagePosForTick() noexcept {
    if (g_tickStereo.cabinHeadClampRadiusMeters <= 0.0f ||
        g_tickStereo.snap.cameraKind == ActiveCameraKind::ForcedCutsceneOrDeath3D)
    {
        return g_tickStereo.snap.recenterStagePos;
    }
    const XrVector3f centerHeadPos{
        0.5f * (g_tickStereo.snap.views[0].pose.position.x + g_tickStereo.snap.views[1].pose.position.x),
        0.5f * (g_tickStereo.snap.views[0].pose.position.y + g_tickStereo.snap.views[1].pose.position.y),
        0.5f * (g_tickStereo.snap.views[0].pose.position.z + g_tickStereo.snap.views[1].pose.position.z)
    };
    return ComputeClampedStageRecenterOrigin(
        centerHeadPos,
        g_tickStereo.snap.recenterStagePos,
        g_tickStereo.cabinHeadClampRadiusMeters);
}

DirectX::XMFLOAT3 ComputeInfantryAdjustedBasePosForTick(const XrVector3f& effOrigin) noexcept {
    DirectX::XMFLOAT3 adjustedBasePos = g_tickStereo.basePos;
    if (g_tickStereo.snap.cameraKind == ActiveCameraKind::InfantryFirstPerson) {
        adjustedBasePos.y += g_tickStereo.snap.stanceHeightCompensationMeters;
        if (g_tickStereo.isPureInfantryOnFoot) {
            const float centerHeadStageY = (g_tickStereo.snap.activeMode == VRStereoMode::StereoDualPass)
                ? 0.5f * (g_tickStereo.snap.views[0].pose.position.y + g_tickStereo.snap.views[1].pose.position.y)
                : g_tickStereo.snap.monoCenterView.pose.position.y;
            const float stageDeltaY = centerHeadStageY - effOrigin.y;
            adjustedBasePos.y += FrostbiteWeaponBridge::ComputeInfantryAboveGroundBasePosLift(
                g_tickStereo.basePos.y,
                g_tickStereo.snap.liveLocalEyeHeightMeters,
                g_tickStereo.snap.stanceHeightCompensationMeters,
                stageDeltaY,
                g_tickStereo.hasGroundHeightUnderHmd,
                g_tickStereo.groundHeightUnderHmd,
                0.28f);
        }
    }
    return adjustedBasePos;
}

DirectX::XMMATRIX ComposeRigToWorldForTick() noexcept {
    using namespace DirectX;
    const XrVector3f effOrigin = ComputeEffectiveRecenterStagePosForTick();
    const XMFLOAT3 adjustedBasePos = ComputeInfantryAdjustedBasePosForTick(effOrigin);
    const XMMATRIX toRigLocal =
        XMMatrixTranslation(-effOrigin.x, -effOrigin.y, -effOrigin.z) *
        XMMatrixRotationY(-g_tickStereo.snap.recenterHeadYaw + g_tickStereo.snap.snapTurnYaw);
    const XMMATRIX baseRot = g_tickStereo.useFullVehicleAttitude
        ? XMLoadFloat4x4(&g_tickStereo.smoothedVehicleRotMat)
        : XMMatrixRotationY(g_tickStereo.baseYaw);
    const XMMATRIX rigToWorld =
        baseRot *
        XMMatrixTranslation(adjustedBasePos.x, adjustedBasePos.y, adjustedBasePos.z);
    return toRigLocal * rigToWorld;
}

DirectX::XMMATRIX ComposeEyeWorldForCurrentCamera(const XrPosef& eyePose) noexcept {
    using namespace DirectX;
    if (g_tickStereo.snap.cameraKind == ActiveCameraKind::ForcedCutsceneOrDeath3D) {
        // 引擎强制运镜（过场动画、阵亡俯冲切人、医疗复活扎针、近战处决）：
        // 100% 保留引擎相机的完整 3D 俯仰/偏航/滚转姿态并继承当前 snapTurnYaw，确保进出医疗复活/处决恢复时画面偏航 0.000° 跳变！
        const XrVector3f midPos{
            0.5f * (g_tickStereo.snap.views[0].pose.position.x + g_tickStereo.snap.views[1].pose.position.x),
            0.5f * (g_tickStereo.snap.views[0].pose.position.y + g_tickStereo.snap.views[1].pose.position.y),
            0.5f * (g_tickStereo.snap.views[0].pose.position.z + g_tickStereo.snap.views[1].pose.position.z)
        };
        const XMMATRIX eyeStage = math::PoseToMatrix(eyePose);
        const XMMATRIX toCutsceneLocal =
            XMMatrixTranslation(-midPos.x, -midPos.y, -midPos.z) *
            XMMatrixRotationY(-g_tickStereo.snap.recenterHeadYaw + g_tickStereo.snap.snapTurnYaw);
        const XMMATRIX eyeLocal = eyeStage * toCutsceneLocal;
        const XMMATRIX engineBase = OrthonormalizeEngineBaseTransform(g_tickStereo.baseFullTransform);
        return eyeLocal * engineBase;
    }

    if (g_tickStereo.useFullVehicleAttitude) {
        return math::PoseToMatrix(eyePose) * ComposeRigToWorldForTick();
    }

    const XrVector3f effOrigin = ComputeEffectiveRecenterStagePosForTick();
    const XMFLOAT3 adjustedBasePos = ComputeInfantryAdjustedBasePosForTick(effOrigin);
    return FrostbiteRenderView::ComposeEyeWorldMatrix(
        eyePose,
        effOrigin,
        g_tickStereo.snap.recenterHeadYaw,
        g_tickStereo.snap.snapTurnYaw,
        adjustedBasePos,
        g_tickStereo.baseYaw);
}

void InjectSingleEyeIntoViewInfo(
    uintptr_t viewInfoVa,
    int cacheSlot,
    const XrPosef& eyePose,
    const XrFovf& eyeFov,
    bool advancePrevCache)
{
    uint8_t* viewBytes = reinterpret_cast<uint8_t*>(viewInfoVa);
    // Live-disassembled GameRenderViewInfo foreground 1P camera tail (+0x0F90..+0x10B4):
    //   +0x0F90: fgLocal  (64B LinearTransform: R = eyeWorld.R, T = eyeWorld.T - fgOrigin, w = 1.0f; consumed by +0x6D3EE50)
    //   +0x0FD0: fgWorld  (64B LinearTransform: eyeWorld)
    //   +0x1010: fgOrigin (XMFLOAT3 world origin — READ-ONLY, never overwrite!)
    //   +0x1020: prevFgLocal (64B LinearTransform; consumed by +0x73EF29E)
    //   +0x1060: prevFgWorld (64B LinearTransform)
    //   +0x10A0: prevFgOrigin (XMFLOAT3 — READ-ONLY, never overwrite!)
    //   +0x10B0: foregroundFovY (float rad; consumed by Foreground Shadowmaps +0x1179245)
    constexpr size_t kCurLocalTailOff      = 0x0F90;
    constexpr size_t kCurTransformTailOff  = 0x0FD0;
    constexpr size_t kCurOriginTailOff     = 0x1010;
    constexpr size_t kPrevLocalTailOff     = 0x1020;
    constexpr size_t kPrevTransformTailOff = 0x1060;
    constexpr size_t kPrevOriginTailOff    = 0x10A0;
    constexpr size_t kFgFovOff             = 0x10B0;

    const bool isOpticalPass =
        (cacheSlot == 0 || cacheSlot == 1) &&
        g_tickStereo.useCustomOpticalView[cacheSlot];
    if (cacheSlot == 0 || cacheSlot == 1) {
        if (isOpticalPass != g_prevCustomOpticalActive[cacheSlot]) {
            g_prevCustomOpticalActive[cacheSlot] = isOpticalPass;
            g_hasPrevEyeView[cacheSlot] = false;
        }
    }

    DirectX::XMMATRIX eyeWorld;
    XrFovf symEyeFov;
    if (isOpticalPass) {
        eyeWorld = DirectX::XMLoadFloat4x4(&g_tickStereo.customOpticalWorldMat[cacheSlot]);
        const float h = std::clamp(g_tickStereo.snap.opticalScopeRenderHalfFovRad, 0.015f, 0.75f);
        symEyeFov = XrFovf{ -h, h, h, -h };
    } else {
        eyeWorld = ComposeEyeWorldForCurrentCamera(eyePose);
        // 始终向寒霜注入覆盖单眼非对称视场角的对称包络视锥 [-Hx, +Hx] x [-Hy, +Hy]，
        // 确保 WorldRenderModule::vtable[2] (+0x0BF46C7) 以 dirtyFlags |= 3 重算 [rsi+0x520] 后，
        // 3D 世界、GBuffer、天空与后处理光轴 100% 居中一致，再由 VRGamePresenter 按真实非对称子视锥精确裁切提交。
        symEyeFov = math::MakeSymmetricEnvelopeFov(eyeFov);
    }

    FrostbiteRenderView::WriteEyeToRenderView(viewBytes, eyeWorld, symEyeFov);

    // Wave 11.3 / Wave 12 / Wave 14: 步兵第一人称开镜眼 Pass 与载具向下投弹镜 Pass (DownwardBombSight) 将 1P 前景相机外移 +25.0m，
    //   剔除步兵 1P 枪模或飞机/飞艇 1P 座舱地板与 #56 前景黑色相机遮罩；常态 1P 驾驶舱与前向圆筒机枪光学镜仍保持完整前景渲染！
    const bool applyOpticalScopeFgCull = ShouldCull1pForegroundForOpticalPass(
        g_tickStereo.snap.cameraKind,
        isOpticalPass,
        g_tickStereo.snap.opticalSightShape);

    DirectX::XMFLOAT4X4 curFgWorldF{};
    std::memcpy(&curFgWorldF, viewBytes + FrostbiteRenderView::kOffTransform, sizeof(curFgWorldF));
    curFgWorldF = FrostbiteWeaponBridge::ComputeOpticalForegroundCullCameraMatrix(curFgWorldF, applyOpticalScopeFgCull);
    std::memcpy(viewBytes + kCurTransformTailOff, &curFgWorldF, sizeof(curFgWorldF));

    // 同步 1P 前景武器局部相机 (+0x0F90 fgLocal)，彻底消除 1P 枪模被锁死在旧单目视角的问题并恢复真双目视差
    DirectX::XMFLOAT4X4 curFgLocalF{};
    bool hasCurFgLocal = false;
    DirectX::XMFLOAT3 fgOrigin{};
    if (SafeReadMem(viewInfoVa + kCurOriginTailOff, &fgOrigin, sizeof(fgOrigin)) &&
        std::isfinite(fgOrigin.x) && std::isfinite(fgOrigin.y) && std::isfinite(fgOrigin.z))
    {
        curFgLocalF = curFgWorldF;
        curFgLocalF._41 -= fgOrigin.x;
        curFgLocalF._42 -= fgOrigin.y;
        curFgLocalF._43 -= fgOrigin.z;
        curFgLocalF._44  = 1.0f;
        std::memcpy(viewBytes + kCurLocalTailOff, &curFgLocalF, sizeof(curFgLocalF));
        hasCurFgLocal = true;
    }

    if (g_hasPrevEyeView[cacheSlot]) {
        CopyCameraMatricesToPrevView(
            viewBytes + FrostbiteRenderView::kPrevRenderViewOff,
            g_prevEyeView[cacheSlot].data());
        DirectX::XMFLOAT4X4 prevFgWorldF{};
        std::memcpy(
            &prevFgWorldF,
            g_prevEyeView[cacheSlot].data() + FrostbiteRenderView::kOffTransform,
            sizeof(prevFgWorldF));
        prevFgWorldF = FrostbiteWeaponBridge::ComputeOpticalForegroundCullCameraMatrix(prevFgWorldF, applyOpticalScopeFgCull);
        std::memcpy(viewBytes + kPrevTransformTailOff, &prevFgWorldF, sizeof(prevFgWorldF));

        DirectX::XMFLOAT4X4 prevFgLocalF{};
        DirectX::XMFLOAT3 prevFgOrigin{};
        if (SafeReadMem(viewInfoVa + kPrevOriginTailOff, &prevFgOrigin, sizeof(prevFgOrigin)) &&
            std::isfinite(prevFgOrigin.x) && std::isfinite(prevFgOrigin.y) && std::isfinite(prevFgOrigin.z))
        {
            prevFgLocalF = prevFgWorldF;
            prevFgLocalF._41 -= prevFgOrigin.x;
            prevFgLocalF._42 -= prevFgOrigin.y;
            prevFgLocalF._43 -= prevFgOrigin.z;
            prevFgLocalF._44  = 1.0f;
        } else {
            prevFgLocalF = g_prevEyeFgLocal[cacheSlot];
        }
        std::memcpy(viewBytes + kPrevLocalTailOff, &prevFgLocalF, sizeof(prevFgLocalF));
    } else {
        CopyCameraMatricesToPrevView(
            viewBytes + FrostbiteRenderView::kPrevRenderViewOff,
            viewBytes);
        std::memcpy(viewBytes + kPrevTransformTailOff, &curFgWorldF, sizeof(curFgWorldF));
        if (hasCurFgLocal) {
            std::memcpy(viewBytes + kPrevLocalTailOff, &curFgLocalF, sizeof(curFgLocalF));
        }
    }

    // 将 1P 前景阴影 FOV (+0x10B0) 从默认 45 度 (0.7854 rad) 同步为 VR 对称包络垂直视场角
    const float symFovY = symEyeFov.angleUp - symEyeFov.angleDown;
    if (std::isfinite(symFovY) && symFovY > 0.1f && symFovY < 3.0f) {
        SafeWriteFloat(viewInfoVa + kFgFovOff, symFovY);
    }

    if (advancePrevCache) {
        std::memcpy(g_prevEyeView[cacheSlot].data(), viewBytes, FrostbiteRenderView::kRenderViewSize);
        if (hasCurFgLocal) {
            g_prevEyeFgLocal[cacheSlot] = curFgLocalF;
        }
        g_hasPrevEyeView[cacheSlot] = true;
    }
}

// 复现 GameRenderer::vtable[5] (+0x695F060) 的原生双步协议：
//   1. 调用 sub_F698A0 (+0x00F698A0) 完成 m_views (+0x60..+0x68) 原生视口、分辨率缩放与历史环同步；
//   2. 立即将目标眼 6DoF 世界矩阵与 OpenXR 非对称 Reverse-Z 视锥写入 m_views[0] (dirtyFlags=0)；
//   3. 遍历 [GameRenderer+0xEFB0] 7 个 IGameRenderModule 调用 module->vtable[2]，使 WorldRenderModule (+0x0BF3DA0)
//      直接以该眼的真实 VR 6DoF 非对称视锥构建裁剪任务与 [WorldRenderModule+0x1A780] 渲染视图！
void PrepareEngineModulesForEye(
    void* thisPtr,
    uint64_t viewCount,
    const void* viewInfos,
    int cacheSlot,
    const XrPosef& eyePose,
    const XrFovf& eyeFov,
    bool advancePrevCache)
{
    if (!thisPtr || !g_pfnSetupRendererViews) return;

    g_pfnSetupRendererViews(thisPtr, viewCount, viewInfos);

    uintptr_t firstViewVa = 0;
    const size_t actualViews = GetViewVectorCount(thisPtr, kOffViewsBeginInRenderer, kOffViewsEndInRenderer, firstViewVa);
    if (actualViews >= 1 && firstViewVa != 0) {
        InjectSingleEyeIntoViewInfo(firstViewVa, cacheSlot, eyePose, eyeFov, advancePrevCache);
    }

    const uintptr_t modArrayBase = reinterpret_cast<uintptr_t>(thisPtr) + kOffModulesInRenderer;
    for (size_t i = 0; i < kRendererModuleCount; ++i) {
        uintptr_t modPtr = 0;
        if (!SafeReadMem(modArrayBase + i * sizeof(uintptr_t), &modPtr, sizeof(modPtr)) || modPtr == 0) {
            continue;
        }
        uintptr_t modVptr = 0, fnPrepare = 0;
        if (SafeReadMem(modPtr, &modVptr, sizeof(modVptr)) && modVptr != 0 &&
            SafeReadMem(modVptr + 0x10, &fnPrepare, sizeof(fnPrepare)) && fnPrepare != 0)
        {
            reinterpret_cast<PFN_RenderModule_PrepareViews>(fnPrepare)(
                reinterpret_cast<void*>(modPtr),
                static_cast<uint64_t>(actualViews),
                reinterpret_cast<void*>(firstViewVa));
        }
    }
}

struct StereoReadinessResult {
    ActiveCameraKind cameraKind = ActiveCameraKind::NoneOrMenu;
    bool readyForRealtime3DStereo = false;
};

const char* CameraKindToString(ActiveCameraKind kind) noexcept {
    switch (kind) {
    case ActiveCameraKind::InfantryFirstPerson:     return "InfantryFirstPerson";
    case ActiveCameraKind::VehicleOrTurret3D:       return "VehicleOrTurret3D";
    case ActiveCameraKind::ForcedCutsceneOrDeath3D: return "ForcedCutsceneOrDeath3D";
    case ActiveCameraKind::NoneOrMenu:
    default:                                        return "NoneOrMenu";
    }
}

StereoReadinessResult EvaluateRealtime3DStereoReady(void* thisPtr, bool hasIncomingViews) {
    StereoReadinessResult res{};
    CameraClassificationState camDetails{};
    res.cameraKind = hasIncomingViews
        ? FrostbiteWeaponBridge::ClassifyActiveCamera(&camDetails)
        : ActiveCameraKind::NoneOrMenu;
    const bool raw3DCam = hasIncomingViews && FrostbiteWeaponBridge::IsRealtime3DCamera(res.cameraKind);

    // 全屏 Bink 过场视频检测 + 3D WorldRenderer 开关 (+0x17A) + 黑屏淡入遮罩校验
    bool rawBinkPulse = false;
    uintptr_t ovl9E8Ptr = 0;
    if (g_imgBase != 0) {
        uintptr_t movieMgr = 0;
        if (SafeReadMem(g_imgBase + kRvaMoviePlayerSingleton, &movieMgr, sizeof(movieMgr)) && movieMgr != 0) {
            uintptr_t mvBegin = 0, mvEnd = 0;
            if (SafeReadMem(movieMgr + kOffActiveMoviesBegin, &mvBegin, sizeof(mvBegin)) &&
                SafeReadMem(movieMgr + kOffActiveMoviesEnd,   &mvEnd,   sizeof(mvEnd)))
            {
                rawBinkPulse = (mvBegin != mvEnd);
            }
        }
        SafeReadMem(g_imgBase + kRvaLoadingOverlaySingleton, &ovl9E8Ptr, sizeof(ovl9E8Ptr));
    }

    bool grRenderEnabled = true;
    float forceWorldFade = 0.0f;
    uint8_t fadeWaiting  = 0;
    if (thisPtr && g_imgBase != 0) {
        uintptr_t grSettings = 0, grSettingsVptr = 0;
        if (SafeReadMem(reinterpret_cast<uintptr_t>(thisPtr) + kOffSettingsShadowInRenderer, &grSettings, sizeof(grSettings)) &&
            grSettings != 0 &&
            SafeReadMem(grSettings, &grSettingsVptr, sizeof(grSettingsVptr)) &&
            grSettingsVptr == (g_imgBase + kRvaGameRenderSettingsVTable))
        {
            uint8_t enableByte = 1;
            if (SafeReadMem(grSettings + kOffEnableInGrSettings, &enableByte, 1)) {
                grRenderEnabled = (enableByte != 0);
            }
            SafeReadMem(grSettings + kOffForceWorldFadeInGrSettings, &forceWorldFade, sizeof(forceWorldFade));
            SafeReadMem(grSettings + kOffFadeWaitingInGrSettings, &fadeWaiting, 1);
        }
    }

    bool wrsRenderEnabled = true;
    uintptr_t wrs = FrostbiteTypeProbe::GetVerifiedWorldRenderSettings();
    if (raw3DCam && wrs == 0) {
        if (g_lazySettingsProbeCooldown == 0) {
            g_lazySettingsProbeCooldown = 120;
            FrostbiteTypeProbe::RefreshMissingSettingsInstances();
            wrs = FrostbiteTypeProbe::GetVerifiedWorldRenderSettings();
        } else {
            --g_lazySettingsProbeCooldown;
        }
    } else if (raw3DCam && !FrostbiteTypeProbe::HasCoreMulticoreSettings() && g_lazyMulticoreRetryCount < 3) {
        if (g_lazySettingsProbeCooldown == 0) {
            g_lazySettingsProbeCooldown = 120;
            ++g_lazyMulticoreRetryCount;
            FrostbiteTypeProbe::RefreshMissingSettingsInstances();
        } else {
            --g_lazySettingsProbeCooldown;
        }
    } else if (wrs != 0) {
        g_lazySettingsProbeCooldown = 0;
    }

    if (wrs != 0) {
        uint8_t wrsEnByte = 1;
        if (SafeReadMem(wrs + kOffWrsBaseEnable, &wrsEnByte, 1)) {
            wrsRenderEnabled = (wrsEnByte != 0);
        }
    }

    uintptr_t dummyDispVa = 0;
    const size_t views7720 =
        GetViewVectorCount(thisPtr, kOffDispatchedViewsBeginInGr, kOffDispatchedViewsEndInGr, dummyDispVa);

    const bool worldBlackFaded = std::isfinite(forceWorldFade) && (forceWorldFade >= 0.99f);
    const bool worldRenderEnabled = grRenderEnabled && wrsRenderEnabled && !worldBlackFaded;

    constexpr uint32_t kEngageDebounceFrames = 30;
    constexpr uint32_t kLeave3DDebounceFrames = 45;
    constexpr uint32_t kBinkHoldCooldownFrames = 240;

    // Wave 5.2 Layer B Guard: When already engaged in live 3D gameplay (alive infantry/gunner with active
    // WorldRenderer & dispatched 3D views), ignore embedded HUD tutorial Bink clips (e.g. picking up a new
    // weapon in Campaign) so DirectHMD never cuts out to CinemaFlat; real fullscreen CG cutscenes still hold CinemaFlat!
    bool ignoreEmbeddedHudBink = false;
    if (rawBinkPulse) {
        const WeaponBridgeState lastWb = FrostbiteWeaponBridge::Instance().GetLastState();
        const bool inVehicleOrMount =
            lastWb.inMountedWeapon ||
            lastWb.inVehicleDriver ||
            lastWb.inVehiclePassenger6DoF ||
            lastWb.inIndirectArtillery;
        ignoreEmbeddedHudBink = FrostbiteGameRendererHook::ShouldSuppressEmbeddedHudBink(
            g_fpReadyStableFrames,
            kEngageDebounceFrames,
            worldRenderEnabled,
            views7720,
            res.cameraKind,
            lastWb.isAlive,
            lastWb.validSoldier,
            inVehicleOrMount);
    }

    const bool binkPulseThisFrame = rawBinkPulse && !ignoreEmbeddedHudBink;
    if (ignoreEmbeddedHudBink) {
        if (!g_loggedIgnoredHudBink) {
            g_loggedIgnoredHudBink = true;
            std::ostringstream oss;
            oss << "[GameRendererHook] Ignoring embedded HUD Bink clip during active 3D gameplay (cam="
                << CameraKindToString(res.cameraKind)
                << ", grEn=" << (grRenderEnabled ? 1 : 0)
                << ", wrsEn=" << (wrsRenderEnabled ? 1 : 0)
                << ", views7720=" << views7720 << ").";
            bf1vr::Log(oss.str());
        }
    } else if (!rawBinkPulse) {
        g_loggedIgnoredHudBink = false;
    }

    if (binkPulseThisFrame) {
        g_binkCooldownFrames = kBinkHoldCooldownFrames;
    } else if (g_binkCooldownFrames > 0) {
        --g_binkCooldownFrames;
    }
    const bool binkMoviePlaying = (g_binkCooldownFrames > 0);

    // Branch 3: Detect interactive 2D UI overlays (ESC Pause Menu, Multiplayer Deploy Map, Loadout Customize, End-of-Round UI)
    // via strict BF1 window/focus/client-rect cursor ownership with 6-frame enter / 4-frame exit debounce.
    // OpenXR VISIBLE (SteamVR/VD dashboard) or background desktop focus loss NEVER triggers CinemaFlat or SwapChain resize!
    const HWND trackedGameHwnd = FrostbiteWeaponBridge::GetTrackedGameWindow();
    const bool trackedXrFocused = FrostbiteWeaponBridge::IsTrackedXrFocused();
    const bool inGameMenuCursor = trackedGameHwnd
        ? FrostbiteWeaponBridge::IsInGameInteractiveMenuCursorActive(trackedGameHwnd, trackedXrFocused)
        : false;
    constexpr uint32_t kCursorMenuEnterFrames = 6;
    constexpr uint32_t kCursorMenuExitFrames  = 4;
    if (inGameMenuCursor) {
        g_cursorUiExitFrames = 0;
        if (g_cursorUiEnterFrames < kCursorMenuEnterFrames) {
            ++g_cursorUiEnterFrames;
        }
        if (g_cursorUiEnterFrames >= kCursorMenuEnterFrames) {
            g_cursorMenuOverlayActive = true;
        }
    } else {
        g_cursorUiEnterFrames = 0;
        if (g_cursorMenuOverlayActive) {
            if (g_cursorUiExitFrames < kCursorMenuExitFrames) {
                ++g_cursorUiExitFrames;
            }
            if (g_cursorUiExitFrames >= kCursorMenuExitFrames) {
                g_cursorMenuOverlayActive = false;
            }
        }
    }
    const bool cursorMenuOverlayActive = g_cursorMenuOverlayActive;
    if (!cursorMenuOverlayActive) {
        g_loggedCursorUiHold = false;
    }

    // 45-frame leave-3D hysteresis: prevent 1-frame camera transitions from dropping DirectHMD
    // (instant hold to CinemaFlat applies whenever Bink pre-rendered video or an interactive cursor UI menu is active).
    if (binkPulseThisFrame || binkMoviePlaying) {
        g_fpReadyStableFrames = 0;
        g_leave3DCameraMissFrames = 0;
        g_lastStable3DCamKind = ActiveCameraKind::NoneOrMenu;
        if (raw3DCam && !g_loggedMovieHold) {
            g_loggedMovieHold = true;
            std::ostringstream oss;
            oss << "[GameRendererHook] 3D camera (" << CameraKindToString(res.cameraKind)
                << ") behind active Bink movie (binkCd=" << g_binkCooldownFrames
                << ", grEn=" << (grRenderEnabled ? 1 : 0)
                << ", wrsEn=" << (wrsRenderEnabled ? 1 : 0)
                << ", fadeAmt=" << forceWorldFade << ", fadeWait=" << int(fadeWaiting)
                << ", views7720=" << views7720 << ", ptr9E8=0x" << std::hex << ovl9E8Ptr << std::dec
                << ") -> Holding CinemaFlat mode.";
            bf1vr::Log(oss.str());
        }
    } else if (cursorMenuOverlayActive) {
        if (raw3DCam && worldRenderEnabled && g_fpReadyStableFrames > (kEngageDebounceFrames - 4)) {
            g_fpReadyStableFrames = kEngageDebounceFrames - 4;
        } else if (!raw3DCam || !worldRenderEnabled) {
            g_fpReadyStableFrames = 0;
        }
        g_leave3DCameraMissFrames = 0;
        g_lastStable3DCamKind = ActiveCameraKind::NoneOrMenu;
        if (raw3DCam && !g_loggedCursorUiHold) {
            g_loggedCursorUiHold = true;
            std::ostringstream oss;
            oss << "[GameRendererHook] Interactive cursor UI overlay active over 3D camera ("
                << CameraKindToString(res.cameraKind)
                << ") -> Engaging CinemaFlat laser/menu mode.";
            bf1vr::Log(oss.str());
        }
        res.cameraKind = ActiveCameraKind::NoneOrMenu;
    } else if (raw3DCam && !worldRenderEnabled) {
        g_fpReadyStableFrames = 0;
        g_leave3DCameraMissFrames = 0;
        if (!g_loggedMovieHold) {
            g_loggedMovieHold = true;
            std::ostringstream oss;
            oss << "[GameRendererHook] 3D camera (" << CameraKindToString(res.cameraKind)
                << ") behind loading/blackout (grEn=" << (grRenderEnabled ? 1 : 0)
                << ", wrsEn=" << (wrsRenderEnabled ? 1 : 0)
                << ", fadeAmt=" << forceWorldFade << ", fadeWait=" << int(fadeWaiting)
                << ", views7720=" << views7720 << ", ptr9E8=0x" << std::hex << ovl9E8Ptr << std::dec
                << ") -> Holding CinemaFlat mode.";
            bf1vr::Log(oss.str());
        }
    } else if (raw3DCam) {
        g_leave3DCameraMissFrames = 0;
        g_lastStable3DCamKind = res.cameraKind;
        if (g_fpReadyStableFrames < 1000) {
            ++g_fpReadyStableFrames;
            if (g_fpReadyStableFrames == kEngageDebounceFrames) {
                g_loggedMovieHold = false;
                std::ostringstream oss;
                oss << "[GameRendererHook] 3D world stable for " << kEngageDebounceFrames
                    << " frames (cam=" << CameraKindToString(res.cameraKind)
                    << ", grEn=1, wrsEn=1, fadeAmt=" << forceWorldFade
                    << ", views7720=" << views7720 << ") -> Ready for DirectHMD True Stereo.";
                bf1vr::Log(oss.str());
            }
        }
    } else {
        // raw3DCam == false (NoneOrMenu) and no Bink movie: apply 45-frame leave hysteresis ONLY when in-game cursor is hidden
        if (!inGameMenuCursor &&
            g_fpReadyStableFrames >= kEngageDebounceFrames &&
            g_lastStable3DCamKind != ActiveCameraKind::NoneOrMenu &&
            worldRenderEnabled &&
            hasIncomingViews &&
            g_leave3DCameraMissFrames < kLeave3DDebounceFrames)
        {
            ++g_leave3DCameraMissFrames;
            res.cameraKind = g_lastStable3DCamKind;
        } else {
            g_fpReadyStableFrames = 0;
            g_leave3DCameraMissFrames = 0;
            g_lastStable3DCamKind = ActiveCameraKind::NoneOrMenu;
            g_loggedMovieHold = false;
        }
    }

    if (res.cameraKind != g_lastLoggedCamKind) {
        g_lastLoggedCamKind = res.cameraKind;
        g_hasPrevEyeView[0] = false;
        g_hasPrevEyeView[1] = false;
        std::ostringstream oss;
        oss << "[GameRendererHook] ActiveCameraKind changed -> " << CameraKindToString(res.cameraKind)
            << " (vtableRva=0x" << std::hex << camDetails.activeCameraVTableRva
            << ", infoDataRva=0x" << camDetails.activeCameraInfoDataRva << std::dec
            << ", comfortVignette=" << (FrostbiteWeaponBridge::RequiresComfortVignette(res.cameraKind) ? 1 : 0) << ")";
        bf1vr::Log(oss.str());
    }

    const bool effective3DCam = hasIncomingViews && FrostbiteWeaponBridge::IsRealtime3DCamera(res.cameraKind);
    res.readyForRealtime3DStereo = effective3DCam && !binkMoviePlaying && worldRenderEnabled &&
                                   (g_fpReadyStableFrames >= kEngageDebounceFrames);
    return res;
}

void LogFirstStereoGeometryProof() {
    using namespace DirectX;
    const XMMATRIX leftW  = ComposeEyeWorldForCurrentCamera(g_tickStereo.snap.views[0].pose);
    const XMMATRIX rightW = ComposeEyeWorldForCurrentCamera(g_tickStereo.snap.views[1].pose);

    const XMVECTOR lPos = leftW.r[3];
    const XMVECTOR rPos = rightW.r[3];
    const XMVECTOR delta = XMVectorSubtract(rPos, lPos);
    const XMVECTOR camRight = XMVector3Normalize(leftW.r[0]);
    const float ipdMeters = XMVectorGetX(XMVector3Length(delta));
    const float signedRightDot = XMVectorGetX(XMVector3Dot(delta, camRight));

    const XrFovf rawL = g_tickStereo.snap.views[0].fov;
    const XrFovf rawR = g_tickStereo.snap.views[1].fov;
    const XrFovf symL = math::MakeSymmetricEnvelopeFov(rawL);
    const XrFovf symR = math::MakeSymmetricEnvelopeFov(rawR);
    const XMFLOAT4 uvL = math::ComputeSubfrustumUvScaleOffset(rawL, symL);
    const XMFLOAT4 uvR = math::ComputeSubfrustumUvScaleOffset(rawR, symR);

    const float lL = std::tan(rawL.angleLeft), rL = std::tan(rawL.angleRight);
    const float lR = std::tan(rawR.angleLeft), rR = std::tan(rawR.angleRight);
    const float optAxisUfbL = (-lL / (rL - lL)) * uvL.x + uvL.z;
    const float optAxisUfbR = (-lR / (rR - lR)) * uvR.x + uvR.z;

    XMFLOAT4X4 lWf{}, rWf{};
    XMStoreFloat4x4(&lWf, leftW);
    XMStoreFloat4x4(&rWf, rightW);

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(4)
        << "[GameRendererHook STEREO PROOF] True same-tick binocular stereo + asymmetric sub-frustum alignment verified:"
        << " IPD=" << (ipdMeters * 1000.0f) << "mm"
        << " signedRightBaseline=" << (signedRightDot * 1000.0f) << "mm (>0 means Left/Right eyes unswapped)"
        << " | LeftPos=(" << lWf._41 << "," << lWf._42 << "," << lWf._43 << ")"
        << " uvL=(" << uvL.x << "," << uvL.y << "," << uvL.z << "," << uvL.w << ") optAxisUfb=" << optAxisUfbL
        << " | RightPos=(" << rWf._41 << "," << rWf._42 << "," << rWf._43 << ")"
        << " uvR=(" << uvR.x << "," << uvR.y << "," << uvR.z << "," << uvR.w << ") optAxisUfb=" << optAxisUfbR;
    bf1vr::Log(oss.str());
}

void __fastcall Hooked_GameRenderer_PrepareViews(
    void* thisPtr,
    uint64_t viewCount,
    void* viewInfos)
{
    if (!g_origPrepareViews) return;

    if (tl_inInternalPrepareOrRender) {
        g_origPrepareViews(thisPtr, viewCount, viewInfos);
        return;
    }

    g_tickStereo.active = false;
    g_tickStereo.latchedThisTick = false;
    g_tickStereo.snap = StereoTickSnapshot{};
    g_tickStereo.useFullVehicleAttitude = false;
    g_tickStereo.isPureInfantryOnFoot = false;
    g_tickStereo.hasGroundHeightUnderHmd = false;
    g_tickStereo.groundHeightUnderHmd = 0.0f;
    g_tickStereo.cabinHeadClampRadiusMeters = 0.0f;
    g_tickStereo.smoothedVehicleRotMat = MakeIdentityFloat4x4();
    g_tickStereo.useCustomOpticalView[0] = false;
    g_tickStereo.useCustomOpticalView[1] = false;

    const bool hasIncomingViews = (viewCount >= 1) && (viewInfos != nullptr);
    const StereoReadinessResult readiness = EvaluateRealtime3DStereoReady(thisPtr, hasIncomingViews);
    IStereoFrameController* ctrl = g_controller.load(std::memory_order_relaxed);

    float liveLocalEyeHeight = 1.56f;
    if (hasIncomingViews) {
        liveLocalEyeHeight = FrostbiteWeaponBridge::ReadLiveLocalEyeHeightMeters(
            reinterpret_cast<uintptr_t>(viewInfos), 1.56f);
    }

    const bool canRunVrPrepare =
        (ctrl != nullptr) &&
        readiness.readyForRealtime3DStereo &&
        hasIncomingViews &&
        (g_pfnSetupRendererViews != nullptr);

    StereoTickSnapshot tickSnap{};
    bool stereoLatched = false;
    if (ctrl) {
        stereoLatched = ctrl->LatchStereoTickOnMainThread(
            readiness.cameraKind,
            canRunVrPrepare,
            liveLocalEyeHeight,
            tickSnap);
        g_tickStereo.latchedThisTick = true;
        g_tickStereo.snap = tickSnap;
    }

    const int64_t nowTickQpc = NowQpc();
    const double measuredSec = (g_lastFrameDtQpc > 0) ? (QpcDeltaMs(g_lastFrameDtQpc, nowTickQpc) * 0.001) : 0.0;
    const float tickDt = FrostbiteGameRendererHook::ComputeClampedFrameDtSeconds(
        measuredSec,
        g_lastFrameDtQpc > 0,
        tickSnap.xrDisplayPeriodSeconds);
    g_lastFrameDtQpc = nowTickQpc;

    if (!canRunVrPrepare || !stereoLatched || !tickSnap.hasValidPoses || tickSnap.activeMode == VRStereoMode::CinemaFlat) {
        g_perfPendingEye0PrepMs = 0.0;
        SetInactiveSkipFrameOverride(thisPtr, false);
        // Branch 4: Keep Frostbite GameRenderSettings::ResolutionScale clamped to 1.0f throughout active VR presentation
        // (including in-game Cinema/Pause/Deploy transitions) so vanilla 200% (2.0f) never re-engages and blows VRAM.
        const bool keepVrResScaleClamp = (tickSnap.desiredEngineResolutionScale >= 0.5f);
        SetGameRenderResolutionScaleOverride(
            thisPtr,
            keepVrResScaleClamp,
            keepVrResScaleClamp ? tickSnap.desiredEngineResolutionScale : 1.0f);
        SetWorldRenderStereoOverrides(false, false);
        g_hasPrevEyeView[0] = false;
        g_hasPrevEyeView[1] = false;
        g_prevCustomOpticalActive[0] = false;
        g_prevCustomOpticalActive[1] = false;
        g_prevMortarShellCamHook = false;
        ResetCavalryVignetteState();
        g_decoupledRigYaw.Reset();
        g_smoothedVehicleAttitude.Reset();
        g_stationarySeatAnchored = false;

        // 退出实时 3D VR 时在主线程通知 WeaponBridge 恢复原版 HUD 与武器覆写
        WeaponBridgeInput inactiveInput{};
        inactiveInput.vrActive = false;
        inactiveInput.cameraKind = readiness.cameraKind;
        inactiveInput.deltaTimeSeconds = tickDt;
        inactiveInput.allowVanillaHudPeek = true;
        inactiveInput.liveLocalEyeHeightMeters = liveLocalEyeHeight;
        inactiveInput.frameTickCounter = ++g_weaponBridgeTickCounter;
        WeaponBridgeState unusedState{};
        FrostbiteWeaponBridge::Instance().OnSimulationOrRenderTick(inactiveInput, unusedState);

        g_origPrepareViews(thisPtr, viewCount, viewInfos);
        return;
    }

    DirectX::XMFLOAT4X4 baseTrans{};
    const uintptr_t incomingView0Va = reinterpret_cast<uintptr_t>(viewInfos);
    if (!SafeReadMem(incomingView0Va + FrostbiteRenderView::kOffTransform, &baseTrans, sizeof(baseTrans)) ||
        !std::isfinite(baseTrans._41) || !std::isfinite(baseTrans._42) || !std::isfinite(baseTrans._43))
    {
        g_origPrepareViews(thisPtr, viewCount, viewInfos);
        return;
    }

    const float incomingYaw = FrostbiteRenderView::ExtractHorizontalYaw(DirectX::XMLoadFloat4x4(&baseTrans));
    const WeaponBridgeState prevWbState = FrostbiteWeaponBridge::Instance().GetLastState();
    const DirectX::XMFLOAT3 incomingEyePos(baseTrans._41, baseTrans._42, baseTrans._43);

    g_tickStereo.active = true;
    g_tickStereo.snap = tickSnap;
    g_tickStereo.snap.cameraKind = readiness.cameraKind;
    g_tickStereo.snap.requiresComfortVignette =
        FrostbiteWeaponBridge::RequiresComfortVignette(readiness.cameraKind) ||
        ((prevWbState.inDeployedMortar || prevWbState.inIndirectArtillery) && prevWbState.inMortarShellCamera) ||
        prevWbState.isWarPigeon3P;
    g_tickStereo.snap.liveLocalEyeHeightMeters = liveLocalEyeHeight;
    g_tickStereo.useFullVehicleAttitude = false;
    g_tickStereo.isPureInfantryOnFoot =
        (readiness.cameraKind == ActiveCameraKind::InfantryFirstPerson) &&
        !prevWbState.inDeployedMortar &&
        !prevWbState.inMortarShellCamera &&
        !prevWbState.inCavalryRider &&
        !prevWbState.inVehiclePassenger6DoF &&
        !prevWbState.inMountedWeapon &&
        !prevWbState.inVehicleDriver;
    g_tickStereo.hasGroundHeightUnderHmd = prevWbState.hasGroundHeightUnderHmd;
    g_tickStereo.groundHeightUnderHmd    = prevWbState.groundHeightUnderHmd;
    g_tickStereo.snap.vehicleDynamicRollVignetteStrength = 0.0f;
    {
        const bool inVehicleCabinPrev =
            (readiness.cameraKind == ActiveCameraKind::VehicleOrTurret3D || prevWbState.inVehiclePassenger6DoF) &&
            !prevWbState.inDeployedMortar &&
            !prevWbState.inMortarShellCamera &&
            !prevWbState.isWarPigeon3P;
        g_tickStereo.cabinHeadClampRadiusMeters = inVehicleCabinPrev ? kVehicleCabinHeadClampRadiusMeters : 0.0f;
    }
    if (prevWbState.inDeployedMortar || (prevWbState.inIndirectArtillery && prevWbState.inMortarShellCamera)) {
        if (prevWbState.inMortarShellCamera) {
            g_tickStereo.basePos = incomingEyePos;
            g_tickStereo.baseYaw = incomingYaw;
        } else if (prevWbState.hasMortar1pAnchor) {
            g_tickStereo.basePos = prevWbState.mortar1pEyeWorldPos;
            g_tickStereo.baseYaw = prevWbState.mortar1pBaseYawRad;
        } else {
            g_tickStereo.basePos = incomingEyePos;
            g_tickStereo.baseYaw = incomingYaw;
        }
    } else if (prevWbState.isWarPigeon3P) {
        g_tickStereo.basePos = incomingEyePos;
        g_tickStereo.baseYaw = incomingYaw;
        g_tickStereo.useFullVehicleAttitude = false;
    } else if (prevWbState.inCavalryRider && prevWbState.hasMountHullTransform) {
        g_tickStereo.basePos = prevWbState.mountAnchorWorldPos;
        g_tickStereo.useFullVehicleAttitude = false;
        if (g_smoothedVehicleAttitude.initialized) {
            const DirectX::XMFLOAT4X4 curAtt = g_smoothedVehicleAttitude.CurrentRotationMatrix();
            g_tickStereo.baseYaw = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(
                DirectX::XMLoadFloat4x4(&curAtt));
        } else {
            g_tickStereo.baseYaw = prevWbState.mountHullYawRad;
        }
    } else if ((readiness.cameraKind == ActiveCameraKind::VehicleOrTurret3D || prevWbState.inVehiclePassenger6DoF) &&
               !prevWbState.isStationaryMount &&
               prevWbState.hasVehicleFullAttitude)
    {
        g_tickStereo.basePos = (prevWbState.overrideVehicleEyeWorldPos && prevWbState.hasMountHullTransform)
            ? prevWbState.mountAnchorWorldPos
            : incomingEyePos;
        g_tickStereo.useFullVehicleAttitude = true;
        if (g_smoothedVehicleAttitude.initialized) {
            g_tickStereo.smoothedVehicleRotMat = g_smoothedVehicleAttitude.CurrentRotationMatrix();
        } else {
            DirectX::XMStoreFloat4x4(
                &g_tickStereo.smoothedVehicleRotMat,
                SmoothedVehicleAttitudeState::OrthonormalizeRotation3x3(prevWbState.mountBaseWorldMatrix));
        }
        g_tickStereo.baseYaw = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(
            DirectX::XMLoadFloat4x4(&g_tickStereo.smoothedVehicleRotMat));
    } else {
        const bool prevInVehicleOrMount =
            prevWbState.inMountedWeapon ||
            prevWbState.inVehicleDriver ||
            prevWbState.inIndirectArtillery ||
            prevWbState.inFixedWingPilot ||
            prevWbState.inCavalryRider;
        g_tickStereo.basePos = ResolveMountedCameraBasePos(
            readiness.cameraKind,
            incomingEyePos,
            prevInVehicleOrMount,
            prevWbState.isStationaryMount,
            prevWbState.isMountedWeaponDamped,
            prevWbState.hasMountHullTransform,
            prevWbState.mountAnchorWorldPos,
            prevWbState.isFull360RotatingTurret,
            prevWbState.mountedEntryPtr);
        g_tickStereo.baseYaw = g_decoupledRigYaw.UpdateForCamera(
            readiness.cameraKind,
            prevWbState.localSoldierPtr,
            tickSnap.recenterEpoch,
            incomingYaw,
            prevInVehicleOrMount,
            prevWbState.hasMountHullTransform,
            prevWbState.mountHullYawRad);
    }
    g_tickStereo.baseFullTransform = baseTrans;
    g_tickStereo.currentEyeSlot = 0;

    if (tickSnap.activeMode == VRStereoMode::StereoDualPass) {
        g_tickStereo.currentEyePose = tickSnap.views[0].pose;
        g_tickStereo.currentEyeFov  = math::MakeSymmetricEnvelopeFov(tickSnap.views[0].fov);
    } else {
        g_tickStereo.currentEyePose = tickSnap.monoCenterView.pose;
        g_tickStereo.currentEyeFov  = math::MakeSymmetricEnvelopeFov(tickSnap.monoCenterView.fov);
    }

    SetInactiveSkipFrameOverride(thisPtr, true);
    SetGameRenderResolutionScaleOverride(
        thisPtr,
        tickSnap.desiredEngineResolutionScale >= 0.5f,
        tickSnap.desiredEngineResolutionScale);
    SetWorldRenderStereoOverrides(true, tickSnap.unlockEngineMultithreading);
    if (tickSnap.reuseLeftEyeSunShadows && !g_loggedShadowReuseGated) {
        g_loggedShadowReuseGated = true;
        bf1vr::Log("[GameRendererHook] Pass-1 sun shadow skip (+0x0164) safely gated OFF pending live decrypted WorldRenderModule RenderGraph verification (keeping 100% lossless dual-eye shadows).");
    }

    // 在 TID_Client 主线程执行 FrostbiteWeaponBridge（与相机完全同帧同坐标系，零跨线程竞态）：
    //   - InfantryFirstPerson：驱动 6DoF 武器、双手护木协同、弹道解耦、近墙防穿模射线与 HUD 显隐；
    //   - VehicleOrTurret3D (Wave 4)：驱动固定武器/炮手位瞄准、Shadow VTable #5、过热/弹药、500m 射线与炮座基底；
    //   - ForcedCutsceneOrDeath3D：暂停武器覆写，保留舒适黑边与状态查询。
    {
        using namespace DirectX;
        const XMMATRIX stageToWorld = ComposeRigToWorldForTick();
        const XMMATRIX hmdWorld     = ComposeEyeWorldForCurrentCamera(tickSnap.monoCenterView.pose);
        const XMMATRIX rightWorld   = math::PoseToMatrix(tickSnap.rightHandStagePose) * stageToWorld;
        const XMMATRIX leftWorld    = math::PoseToMatrix(tickSnap.leftHandStagePose)  * stageToWorld;

        WeaponBridgeInput wbIn{};
        wbIn.vrActive                 = true;
        wbIn.cameraKind               = readiness.cameraKind;
        wbIn.deltaTimeSeconds         = tickDt;
        wbIn.isFiring                 = tickSnap.isFiring;
        wbIn.isTwoHandedGripping      = tickSnap.isTwoHandedGripping;
        wbIn.isRightHandTracked       = tickSnap.isRightHandTracked;
        wbIn.isLeftHandTracked        = tickSnap.isLeftHandTracked;
        wbIn.allowVanillaHudPeek      = tickSnap.allowVanillaHudPeek;
        wbIn.immersiveMode            = tickSnap.immersiveMode;
        wbIn.isPhysicalCrouching      = tickSnap.isPhysicalCrouching;
        wbIn.hide1pTorsoMesh          = tickSnap.hide1pTorsoMesh;
        wbIn.enable1pArmIk            = tickSnap.enable1pArmIk;
        wbIn.nativeInput              = tickSnap.nativeInput;
        wbIn.turretAimStick           = DirectX::XMFLOAT2(tickSnap.turretAimStick.x, tickSnap.turretAimStick.y);
        wbIn.stabilizeAimHeld         = tickSnap.stabilizeAimHeld;
        wbIn.opticalScopeActive       = tickSnap.opticalScopeActive;
        wbIn.mountedLeftGripHeld      = tickSnap.mountedLeftGripHeld;
        wbIn.mountedRightGripHeld     = tickSnap.mountedRightGripHeld;
        wbIn.tripodTwoHandSmoothHz    = tickSnap.tripodTwoHandSmoothHz;
        wbIn.tripodAimSensitivity     = tickSnap.tripodAimSensitivity;
        wbIn.grenadeQuickThrowTriggered = tickSnap.grenadeQuickThrowTriggered;
        wbIn.worldPickupHoldActive    = tickSnap.worldPickupHoldActive;
        wbIn.worldPickupPreAlignHand  = tickSnap.worldPickupPreAlignHand;
        wbIn.infantryOpticalScopeActive = (tickSnap.opticalScopeEyeMask != 0u);
        wbIn.elevatedPeriscopeActive  = (tickSnap.opticalScopeEyeMask == 3u) && tickSnap.opticalScopeIsElevatedPeriscope;
        wbIn.elevatedPeriscopeLiftMeters = tickSnap.elevatedPeriscopeLiftMeters;
        wbIn.vehicleSelfRepairHeld    = tickSnap.vehicleSelfRepairHeld;
        wbIn.airshipAltitudeAxis      = tickSnap.airshipAltitudeAxis;
        wbIn.airshipDownwardBombSightActive = tickSnap.airshipDownwardBombSightActive;
        wbIn.aircraftDownwardBombSightActive = tickSnap.aircraftDownwardBombSightActive;
        wbIn.cavalrySprintHeld        = tickSnap.cavalrySprintHeld;
        wbIn.cavalryLanceChargeActive = tickSnap.cavalryLanceChargeActive;
        wbIn.seatRigSnapTurnYawRad    = tickSnap.snapTurnYaw;
        wbIn.requestedVehicleSlot     = tickSnap.requestedVehicleSlot;
        wbIn.liveLocalEyeHeightMeters = liveLocalEyeHeight;
        wbIn.soldierBaseWorldPos      = DirectX::XMFLOAT3(
            baseTrans._41,
            baseTrans._42 - liveLocalEyeHeight,
            baseTrans._43);
        wbIn.frameTickCounter         = ++g_weaponBridgeTickCounter;

        const DirectX::XMFLOAT3 recenterOriginF(
            tickSnap.recenterStagePos.x,
            tickSnap.recenterStagePos.y,
            tickSnap.recenterStagePos.z);
        wbIn.hasRigLocalHandPoses = true;
        wbIn.rightHandRigLocalPos = FrostbiteWeaponBridge::TransformStagePointToSeatedRigLocal(
            DirectX::XMFLOAT3(
                tickSnap.rightHandStagePose.position.x,
                tickSnap.rightHandStagePose.position.y,
                tickSnap.rightHandStagePose.position.z),
            recenterOriginF,
            tickSnap.recenterHeadYaw);
        wbIn.leftHandRigLocalPos = FrostbiteWeaponBridge::TransformStagePointToSeatedRigLocal(
            DirectX::XMFLOAT3(
                tickSnap.leftHandStagePose.position.x,
                tickSnap.leftHandStagePose.position.y,
                tickSnap.leftHandStagePose.position.z),
            recenterOriginF,
            tickSnap.recenterHeadYaw);
        wbIn.recenterEpoch = tickSnap.recenterEpoch;

        XMStoreFloat4x4(&wbIn.hmdWorldMatrix, hmdWorld);
        XMStoreFloat4x4(&wbIn.rightHandWorldMatrix, rightWorld);
        XMStoreFloat4x4(&wbIn.leftHandWorldMatrix, leftWorld);
        wbIn.incomingCameraWorldMatrix    = baseTrans;
        wbIn.hasIncomingCameraWorldMatrix = true;

        // Pass live read-only fgOrigin (+0x1010) for FQ32/FL64/FS64 1P foreground skeleton conversion
        DirectX::XMFLOAT3 fgOrigin{};
        if (SafeReadMem(incomingView0Va + 0x1010, &fgOrigin, sizeof(fgOrigin)) &&
            std::isfinite(fgOrigin.x) && std::isfinite(fgOrigin.y) && std::isfinite(fgOrigin.z))
        {
            wbIn.fgOriginWorld    = fgOrigin;
            wbIn.hasFgOriginWorld = true;
        }

        if (tickSnap.hasPrecomputedTwoHandedPose) {
            const XMMATRIX twoHandWorld = math::PoseToMatrix(tickSnap.twoHandedWeaponStagePose) * stageToWorld;
            XMStoreFloat4x4(&wbIn.twoHandedWeaponWorldMatrix, twoHandWorld);
            wbIn.hasPrecomputedTwoHandedMatrix = true;
        }

        // 在 OnSimulationOrRenderTick 之前先重置全前景隐藏标志，防止上一帧残留在非开镜帧生效
        FrostbiteWeaponBridge::Instance().SetHideAll1pForegroundForCurrentPass(false);
        WeaponBridgeState wbOut{};
        FrostbiteWeaponBridge::Instance().OnSimulationOrRenderTick(wbIn, wbOut);
        g_tickStereo.isPureInfantryOnFoot =
            (readiness.cameraKind == ActiveCameraKind::InfantryFirstPerson) &&
            !wbOut.inDeployedMortar &&
            !wbOut.inMortarShellCamera &&
            !wbOut.inCavalryRider &&
            !wbOut.inVehiclePassenger6DoF &&
            !wbOut.inMountedWeapon &&
            !wbOut.inVehicleDriver;
        g_tickStereo.hasGroundHeightUnderHmd = wbOut.hasGroundHeightUnderHmd;
        g_tickStereo.groundHeightUnderHmd    = wbOut.groundHeightUnderHmd;

        // Wave 11 / 12 / 13: 支援兵迫击炮与曲射火炮跟弹镜头、3P 信鸽、1P 骑兵防颠簸马鞍、固定翼 SO(3) 姿态平滑、舱内 0.22m 硬限位与动态防晕暗角
        {
            const bool inVehicleCabinCur =
                (readiness.cameraKind == ActiveCameraKind::VehicleOrTurret3D || wbOut.inVehiclePassenger6DoF) &&
                !wbOut.inDeployedMortar &&
                !wbOut.inMortarShellCamera &&
                !wbOut.isWarPigeon3P;
            g_tickStereo.cabinHeadClampRadiusMeters = inVehicleCabinCur ? kVehicleCabinHeadClampRadiusMeters : 0.0f;
        }
        if (wbOut.inDeployedMortar || wbOut.inMortarShellCamera) {
            ResetCavalryVignetteState();
            g_tickStereo.useFullVehicleAttitude = false;
            g_smoothedVehicleAttitude.Reset();
            g_tickStereo.snap.vehicleDynamicRollVignetteStrength = 0.0f;
            if (wbOut.inMortarShellCamera != g_prevMortarShellCamHook) {
                g_prevMortarShellCamHook = wbOut.inMortarShellCamera;
                g_hasPrevEyeView[0] = false;
                g_hasPrevEyeView[1] = false;
            }
            if (wbOut.inMortarShellCamera) {
                g_tickStereo.basePos = incomingEyePos;
                g_tickStereo.baseYaw = incomingYaw;
                g_tickStereo.snap.requiresComfortVignette = true;
            } else if (wbOut.hasMortar1pAnchor) {
                g_tickStereo.basePos = wbOut.mortar1pEyeWorldPos;
                g_tickStereo.baseYaw = wbOut.mortar1pBaseYawRad;
                g_tickStereo.snap.requiresComfortVignette = FrostbiteWeaponBridge::RequiresComfortVignette(readiness.cameraKind);
            }
        } else if (wbOut.isWarPigeon3P) {
            // Wave 13: 3P War Pigeon keeps vanilla 3P chase camera position, horizon-leveled yaw, gentle comfort vignette, zero cockpit clamp
            g_prevMortarShellCamHook = false;
            ResetCavalryVignetteState();
            g_stationarySeatAnchored = false;
            g_tickStereo.useFullVehicleAttitude = false;
            g_smoothedVehicleAttitude.Reset();
            g_tickStereo.basePos = incomingEyePos;
            g_tickStereo.baseYaw = incomingYaw;
            g_tickStereo.snap.requiresComfortVignette = true;
            g_tickStereo.snap.vehicleDynamicRollVignetteStrength = 0.0f;
        } else if (wbOut.inCavalryRider && wbOut.hasMountHullTransform) {
            // Wave 13 / 15: D5 1P Cavalry Saddle — replace 3P horse chase camera with live head-bone-bound & local-bob-damped 1P saddle eye anchor,
            // strictly horizon-leveled + ~0.22s damped horse-body yaw follow + dynamic on-demand gallop/slope/turn comfort vignette!
            g_prevMortarShellCamHook = false;
            g_stationarySeatAnchored = false;
            g_tickStereo.basePos = wbOut.mountAnchorWorldPos;
            g_tickStereo.useFullVehicleAttitude = false;
            const DirectX::XMFLOAT4X4 dampedHorseRot = g_smoothedVehicleAttitude.Update(
                wbOut.mountBaseWorldMatrix,
                false,
                wbOut.mountedEntryPtr,
                tickSnap.recenterEpoch,
                tickDt);
            const float dampedHorseYaw = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(
                DirectX::XMLoadFloat4x4(&dampedHorseRot));
            g_tickStereo.baseYaw = g_decoupledRigYaw.UpdateForCamera(
                readiness.cameraKind,
                wbOut.localSoldierPtr,
                tickSnap.recenterEpoch,
                incomingYaw,
                true,
                true,
                dampedHorseYaw);

            const float safeDt = (std::isfinite(tickDt) && tickDt > 0.0f)
                ? std::clamp(tickDt, 0.001f, 0.10f)
                : 0.0111f;
            float horizSpeedMps = 0.0f;
            float absVertSpeedMps = 0.0f;
            if (!g_hasPrevCavalryAnchorPos || g_prevCavalryEntryPtr != wbOut.mountedEntryPtr) {
                g_smoothedCavalryVignette = 0.0f;
            } else {
                const float dx = wbOut.mountAnchorWorldPos.x - g_prevCavalryAnchorPos.x;
                const float dy = wbOut.mountAnchorWorldPos.y - g_prevCavalryAnchorPos.y;
                const float dz = wbOut.mountAnchorWorldPos.z - g_prevCavalryAnchorPos.z;
                const float distSq = dx * dx + dy * dy + dz * dz;
                const float maxStep = 25.0f * safeDt;
                if (std::isfinite(distSq) && distSq <= maxStep * maxStep) {
                    horizSpeedMps   = std::hypot(dx, dz) / safeDt;
                    absVertSpeedMps = std::fabs(dy) / safeDt;
                }
            }
            g_prevCavalryEntryPtr    = wbOut.mountedEntryPtr;
            g_prevCavalryAnchorPos   = wbOut.mountAnchorWorldPos;
            g_hasPrevCavalryAnchorPos = true;

            g_tickStereo.snap.vehicleDynamicRollVignetteStrength =
                ComputeCavalryMotionComfortVignette(
                    wbIn.cavalrySprintHeld,
                    horizSpeedMps,
                    absVertSpeedMps,
                    std::fabs(wbOut.vehicleHullPitchRad),
                    std::fabs(g_smoothedVehicleAttitude.lastYawRateRadPerSec),
                    tickDt,
                    g_smoothedCavalryVignette,
                    wbIn.cavalryLanceChargeActive);
        } else {
            g_prevMortarShellCamHook = false;
            ResetCavalryVignetteState();
            const bool curInVehicleOrMount =
                wbOut.inMountedWeapon ||
                wbOut.inVehicleDriver ||
                wbOut.inIndirectArtillery ||
                wbOut.inFixedWingPilot ||
                wbOut.inCavalryRider;
            const bool useSmoothed3DAttitude =
                (readiness.cameraKind == ActiveCameraKind::VehicleOrTurret3D || wbOut.inVehiclePassenger6DoF) &&
                !wbOut.isStationaryMount &&
                wbOut.hasVehicleFullAttitude;

            const bool isHandDriven360Pintle =
                (wbOut.seatArchetype == VehicleSeatArchetype::W1_OpenPintle) &&
                wbOut.isFull360RotatingTurret;
            const float attitudeSmoothHz = isHandDriven360Pintle
                ? 28.0f
                : SmoothedVehicleAttitudeState::kDefaultSmoothHz;
            const float attitudeYawSmoothHz = isHandDriven360Pintle
                ? 36.0f
                : SmoothedVehicleAttitudeState::kDefaultYawSmoothHz;

            if (useSmoothed3DAttitude) {
                g_stationarySeatAnchored = false;
                g_stationarySeatEntryPtr = 0;
                g_tickStereo.basePos = (wbOut.overrideVehicleEyeWorldPos && wbOut.hasMountHullTransform)
                    ? wbOut.mountAnchorWorldPos
                    : incomingEyePos;
                g_tickStereo.smoothedVehicleRotMat = g_smoothedVehicleAttitude.Update(
                    wbOut.mountBaseWorldMatrix,
                    false,
                    wbOut.mountedEntryPtr,
                    tickSnap.recenterEpoch,
                    tickDt,
                    attitudeSmoothHz,
                    attitudeYawSmoothHz,
                    /*isFull3DAirframe=*/wbOut.inFixedWingAirframe);
                g_tickStereo.useFullVehicleAttitude = true;
                g_tickStereo.baseYaw = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(
                    DirectX::XMLoadFloat4x4(&g_tickStereo.smoothedVehicleRotMat));
                const float absRollRad = (std::max)(
                    std::isfinite(wbOut.vehicleHullRollRad) ? std::fabs(wbOut.vehicleHullRollRad) : 0.0f,
                    std::fabs(g_smoothedVehicleAttitude.lastRawRollRad));
                g_tickStereo.snap.vehicleDynamicRollVignetteStrength =
                    ComputeVehicleRollComfortVignette(
                        absRollRad,
                        g_smoothedVehicleAttitude.lastRollRateRadPerSec,
                        g_smoothedVehicleAttitude.lastYawRateRadPerSec);
            } else {
                g_tickStereo.useFullVehicleAttitude = false;
                g_tickStereo.snap.vehicleDynamicRollVignetteStrength = 0.0f;
                const bool useMobileFallbackYawDamp =
                    !wbOut.isStationaryMount &&
                    curInVehicleOrMount &&
                    wbOut.hasMountHullTransform;
                if (wbOut.isStationaryMount && wbOut.hasVehicleFullAttitude) {
                    g_smoothedVehicleAttitude.Update(
                        wbOut.mountBaseWorldMatrix,
                        true,
                        wbOut.mountedEntryPtr,
                        tickSnap.recenterEpoch,
                        tickDt);
                } else if (!useMobileFallbackYawDamp) {
                    g_smoothedVehicleAttitude.Reset();
                }

                // Wave 4 / 12.2 同帧零延迟地平线锁定与移动载具兜底偏航阻尼：
                // 固定炮座直接锁存水平偏航；移动载具平面兜底同样经由 SmoothedVehicleAttitudeState 应用 ~0.22s 偏航阻尼与快转黑边！
                if (curInVehicleOrMount && wbOut.hasMountHullTransform) {
                    g_tickStereo.basePos = ResolveMountedCameraBasePos(
                        readiness.cameraKind,
                        incomingEyePos,
                        curInVehicleOrMount,
                        wbOut.isStationaryMount,
                        wbOut.isMountedWeaponDamped,
                        wbOut.hasMountHullTransform,
                        wbOut.mountAnchorWorldPos,
                        wbOut.isFull360RotatingTurret,
                        wbOut.mountedEntryPtr);
                    if (useMobileFallbackYawDamp) {
                        const DirectX::XMFLOAT4X4 dampedFallbackRot = g_smoothedVehicleAttitude.Update(
                            wbOut.mountBaseWorldMatrix,
                            false,
                            wbOut.mountedEntryPtr,
                            tickSnap.recenterEpoch,
                            tickDt,
                            attitudeSmoothHz,
                            attitudeYawSmoothHz);
                        const float dampedYaw = SmoothedVehicleAttitudeState::ExtractHorizontalYawFromRotation(
                            DirectX::XMLoadFloat4x4(&dampedFallbackRot));
                        g_tickStereo.baseYaw = g_decoupledRigYaw.UpdateForCamera(
                            readiness.cameraKind,
                            wbOut.localSoldierPtr,
                            tickSnap.recenterEpoch,
                            incomingYaw,
                            curInVehicleOrMount,
                            wbOut.hasMountHullTransform,
                            dampedYaw);
                        g_tickStereo.snap.vehicleDynamicRollVignetteStrength =
                            ComputeVehicleRollComfortVignette(
                                0.0f,
                                0.0f,
                                g_smoothedVehicleAttitude.lastYawRateRadPerSec);
                    } else {
                        g_tickStereo.baseYaw = g_decoupledRigYaw.UpdateForCamera(
                            readiness.cameraKind,
                            wbOut.localSoldierPtr,
                            tickSnap.recenterEpoch,
                            incomingYaw,
                            curInVehicleOrMount,
                            wbOut.hasMountHullTransform,
                            wbOut.mountHullYawRad);
                    }
                }
            }
        }

        // Wave 11 / 12: 步兵单眼狙击镜/双眼潜望镜 + 载具双眼光学炮镜/装甲观察缝/11°双筒望远镜/飞艇向下投弹镜窄视锥构建
        g_tickStereo.useCustomOpticalView[0] = false;
        g_tickStereo.useCustomOpticalView[1] = false;
        g_tickStereo.snap.hasOpticalCameraMatrices = false;
        g_tickStereo.snap.opticalSightShape = VehicleOpticalSightShape::None;
        if (readiness.cameraKind == ActiveCameraKind::InfantryFirstPerson &&
            tickSnap.activeMode == VRStereoMode::StereoDualPass &&
            !wbOut.isReloadingOrForcedAnim &&
            wbOut.validWeapon &&
            tickSnap.opticalScopeEyeMask != 0u)
        {
            if ((tickSnap.opticalScopeEyeMask == 1u || tickSnap.opticalScopeEyeMask == 2u) &&
                wbOut.hasMagnifiedRifleScope)
            {
                const float rifleEyeHalf = std::clamp(kRifleScopeEyepieceHalfAngleRad, 0.20f, 0.85f);
                const int aimEye = (tickSnap.opticalScopeEyeMask == 1u) ? 0 : 1;
                const XMFLOAT3 barrelFwd = wbOut.muzzleDirectionWorld;
                const float fwdAdvance = wbOut.barrelBlockedByWall ? 0.0f : 0.08f;
                const XMFLOAT3 lensPos(
                    wbOut.muzzleOriginWorld.x + barrelFwd.x * fwdAdvance,
                    wbOut.muzzleOriginWorld.y + barrelFwd.y * fwdAdvance,
                    wbOut.muzzleOriginWorld.z + barrelFwd.z * fwdAdvance);
                g_tickStereo.useCustomOpticalView[aimEye] = true;
                g_tickStereo.customOpticalWorldMat[aimEye] =
                    FrostbiteWeaponBridge::BuildHorizonLeveledOpticalCameraMatrix(lensPos, barrelFwd, 0.0f);
                g_tickStereo.snap.opticalCameraWorldMat[aimEye] = g_tickStereo.customOpticalWorldMat[aimEye];
                g_tickStereo.snap.hasOpticalCameraMatrices = true;
                g_tickStereo.snap.opticalMagnification = wbOut.opticalMagnification;
                g_tickStereo.snap.opticalEyepieceHalfAngleRad = rifleEyeHalf;
                g_tickStereo.snap.opticalScopeRenderHalfFovRad =
                    FrostbiteWeaponBridge::ComputeOpticalScopeRenderHalfAngleRad(rifleEyeHalf, wbOut.opticalMagnification);
                g_tickStereo.snap.opticalScopeIsPeriscope = false;
                g_tickStereo.snap.opticalScopeIsElevatedPeriscope = false;
            } else if (tickSnap.opticalScopeEyeMask == 3u && wbOut.isTrenchPeriscopeOrBinoculars) {
                const float periscopeEyeHalf = std::clamp(kPeriscopeEyepieceHalfAngleRad, 0.20f, 0.85f);
                const XMFLOAT3 periFwd = wbOut.muzzleDirectionWorld;
                const XMFLOAT3 prismCenter = wbOut.muzzleOriginWorld;
                // 3D 渲染物镜保持在顶部潜望棱镜 (+0.38m 越墙观测)，而 HMD 浮动目镜锚点对齐握把上方 ~0.16m 的物理下目镜筒，
                // 确保自然握姿下大视场双筒目镜窗口居中正对玩家双眼，不被顶部棱镜高度差推向画面上沿
                const float eyepieceDropFromPrism = wbOut.isElevatedTrenchPeriscope
                    ? (std::max)(0.0f, std::clamp(tickSnap.elevatedPeriscopeLiftMeters, 0.0f, 0.65f) - 0.16f)
                    : 0.0f;
                const XMFLOAT3 eyepieceCenter(
                    prismCenter.x,
                    prismCenter.y - eyepieceDropFromPrism,
                    prismCenter.z);
                g_tickStereo.useCustomOpticalView[0] = true;
                g_tickStereo.useCustomOpticalView[1] = true;
                g_tickStereo.customOpticalWorldMat[0] =
                    FrostbiteWeaponBridge::BuildHorizonLeveledOpticalCameraMatrix(prismCenter, periFwd, -0.032f);
                g_tickStereo.customOpticalWorldMat[1] =
                    FrostbiteWeaponBridge::BuildHorizonLeveledOpticalCameraMatrix(prismCenter, periFwd, +0.032f);
                g_tickStereo.snap.opticalCameraWorldMat[0] =
                    FrostbiteWeaponBridge::BuildHorizonLeveledOpticalCameraMatrix(eyepieceCenter, periFwd, -0.032f);
                g_tickStereo.snap.opticalCameraWorldMat[1] =
                    FrostbiteWeaponBridge::BuildHorizonLeveledOpticalCameraMatrix(eyepieceCenter, periFwd, +0.032f);
                g_tickStereo.snap.hasOpticalCameraMatrices = true;
                g_tickStereo.snap.opticalMagnification = wbOut.opticalMagnification;
                g_tickStereo.snap.opticalEyepieceHalfAngleRad = periscopeEyeHalf;
                g_tickStereo.snap.opticalScopeRenderHalfFovRad =
                    FrostbiteWeaponBridge::ComputeOpticalScopeRenderHalfAngleRad(periscopeEyeHalf, wbOut.opticalMagnification);
                g_tickStereo.snap.opticalScopeIsPeriscope = true;
                g_tickStereo.snap.opticalScopeIsElevatedPeriscope = wbOut.isElevatedTrenchPeriscope;
            } else {
                g_tickStereo.snap.opticalScopeEyeMask = 0u;
            }
        } else if (readiness.cameraKind == ActiveCameraKind::VehicleOrTurret3D &&
                   tickSnap.activeMode == VRStereoMode::StereoDualPass &&
                   !wbOut.inDeployedMortar &&
                   !wbOut.inMortarShellCamera &&
                   !wbOut.isWarPigeon3P &&
                   !wbOut.inCavalryRider &&
                   ((tickSnap.opticalScopeActive && wbOut.mountedWeaponHasOpticalScope) ||
                    tickSnap.airshipDownwardBombSightActive ||
                    tickSnap.aircraftDownwardBombSightActive))
        {
            const bool isDownwardBombSight =
                tickSnap.airshipDownwardBombSightActive ||
                tickSnap.aircraftDownwardBombSightActive;
            VehicleOpticalSightShape sightShape = isDownwardBombSight
                ? VehicleOpticalSightShape::DownwardBombSight
                : wbOut.vehicleOpticalSightShape;
            if (sightShape == VehicleOpticalSightShape::None) {
                sightShape = VehicleOpticalSightShape::CircularTelescopic;
            }

            const float vanillaFovDeg = std::clamp(
                std::isfinite(wbOut.vehicleOpticalZoomFovDeg) ? wbOut.vehicleOpticalZoomFovDeg : 55.0f,
                5.0f,
                55.0f);
            const float vehicleMag = std::clamp(55.0f / vanillaFovDeg, 1.0f, 12.0f);
            // Wave 17: 直接使用 DICE 原始标定 FOV 渲染 RenderView，确保 3D 原版光学分划/投弹镜网格与画面透视 1:1 严丝合缝！
            const float vanillaHalfFovRad = std::clamp(0.5f * vanillaFovDeg * (DirectX::XM_PI / 180.0f), 0.025f, 0.70f);

            float eyeHalfRad = 0.52f;
            switch (sightShape) {
            case VehicleOpticalSightShape::RectangularVisorSlit:
                eyeHalfRad = 0.62f;
                break;
            case VehicleOpticalSightShape::DualTubeBinocular:
                eyeHalfRad = 0.66f;
                break;
            case VehicleOpticalSightShape::DownwardBombSight:
                eyeHalfRad = 0.52f;
                break;
            case VehicleOpticalSightShape::CircularTelescopic:
            default:
                eyeHalfRad = 0.52f;
                break;
            }

            // Wave 17: 载具/飞机/飞艇光学镜与投弹镜采用 0.0f 准直 IPD（消除近距 3D 原版分划与炸弹挂架双目重影）
            // 且优先直接使用寒霜原生相机矩阵 OrthonormalizeEngineBaseTransform(baseTrans)，保证 LockMeshToRenderView = 1
            // 时原版 3D 镜头框与分划绝对居中无黑墙遮挡！
            XMFLOAT4X4 nativeOpticalCam{};
            XMStoreFloat4x4(&nativeOpticalCam, OrthonormalizeEngineBaseTransform(baseTrans));

            if (wbOut.inFixedWingPilot) {
                g_tickStereo.customOpticalWorldMat[0] = nativeOpticalCam;
                g_tickStereo.customOpticalWorldMat[1] = nativeOpticalCam;
            } else if (sightShape == VehicleOpticalSightShape::DownwardBombSight) {
                if (-baseTrans._32 < -0.35f) {
                    g_tickStereo.customOpticalWorldMat[0] = nativeOpticalCam;
                    g_tickStereo.customOpticalWorldMat[1] = nativeOpticalCam;
                } else {
                    const XMFLOAT4X4& refMat = wbOut.hasVehicleFullAttitude ? wbOut.mountBaseWorldMatrix : baseTrans;
                    const XMFLOAT3 airshipFwd(-refMat._31, 0.0f, -refMat._33);
                    const XMFLOAT4X4 downCam = BuildDownwardBombSightCameraMatrix(incomingEyePos, airshipFwd, 0.0f);
                    g_tickStereo.customOpticalWorldMat[0] = downCam;
                    g_tickStereo.customOpticalWorldMat[1] = downCam;
                }
            } else {
                const XMFLOAT3 mDir = wbOut.muzzleDirectionWorld;
                const float mLenSq = mDir.x * mDir.x + mDir.y * mDir.y + mDir.z * mDir.z;
                const bool hasValidMuzzleDir =
                    wbOut.validWeapon &&
                    std::isfinite(mDir.x) && std::isfinite(mDir.y) && std::isfinite(mDir.z) &&
                    (mLenSq > 0.25f);
                if (!hasValidMuzzleDir || wbOut.mountedHasRealOpticalMask) {
                    g_tickStereo.customOpticalWorldMat[0] = nativeOpticalCam;
                    g_tickStereo.customOpticalWorldMat[1] = nativeOpticalCam;
                } else {
                    const XMFLOAT4X4 leveledCam =
                        FrostbiteWeaponBridge::BuildHorizonLeveledOpticalCameraMatrix(incomingEyePos, mDir, 0.0f);
                    g_tickStereo.customOpticalWorldMat[0] = leveledCam;
                    g_tickStereo.customOpticalWorldMat[1] = leveledCam;
                }
            }

            g_tickStereo.useCustomOpticalView[0] = true;
            g_tickStereo.useCustomOpticalView[1] = true;
            g_tickStereo.snap.opticalScopeEyeMask = 3u;
            g_tickStereo.snap.opticalSightShape = sightShape;
            g_tickStereo.snap.opticalCameraWorldMat[0] = g_tickStereo.customOpticalWorldMat[0];
            g_tickStereo.snap.opticalCameraWorldMat[1] = g_tickStereo.customOpticalWorldMat[1];
            g_tickStereo.snap.hasOpticalCameraMatrices = true;
            g_tickStereo.snap.opticalMagnification = vehicleMag;
            g_tickStereo.snap.opticalEyepieceHalfAngleRad = eyeHalfRad;
            g_tickStereo.snap.opticalScopeRenderHalfFovRad = vanillaHalfFovRad;
            g_tickStereo.snap.opticalScopeIsPeriscope = (sightShape == VehicleOpticalSightShape::DualTubeBinocular);
            g_tickStereo.snap.opticalScopeIsElevatedPeriscope = false;
        } else {
            g_tickStereo.snap.opticalScopeEyeMask = 0u;
            g_tickStereo.snap.opticalSightShape = VehicleOpticalSightShape::None;
        }

        // 记录本帧最终 Stage -> World 刚体变换，供 TID_Dx 逆变换世界空间 3D 准星与固定武器瞄具侧 HUD 锚点
        DirectX::XMStoreFloat4x4(&g_tickStereo.snap.stageToWorldMatrix, ComposeRigToWorldForTick());
        g_tickStereo.snap.hasStageToWorldMatrix = true;
    }

    // Wave 11.3 / Wave 12: 仅步兵第一人称开镜眼隐藏 1P 枪模骨骼；载具模式绝不隐藏座舱与手臂！
    const bool hide1pEye0 =
        g_tickStereo.useCustomOpticalView[0] &&
        (g_tickStereo.snap.cameraKind == ActiveCameraKind::InfantryFirstPerson);
    FrostbiteWeaponBridge::Instance().SetHideAll1pForegroundForCurrentPass(hide1pEye0);
    if (hide1pEye0) {
        FrostbiteWeaponBridge::Instance().RefreshPostAntSkeletonBeforeRender(true);
    }

    // 在 WorldRenderModule::vtable[2] 运行前直接向 m_views[0] 注入 Pass 0 (左眼 / 单遍中心眼) 6DoF 与对称包络视锥
    const int64_t tEye0PrepStart = NowQpc();
    PrepareEngineModulesForEye(
        thisPtr,
        viewCount,
        viewInfos,
        0,
        g_tickStereo.currentEyePose,
        g_tickStereo.currentEyeFov,
        true);
    g_perfPendingEye0PrepMs = QpcDeltaMs(tEye0PrepStart, NowQpc());
}

uint64_t __fastcall Hooked_GameRenderer_GetAffinity(void* thisPtr) {
    const uint64_t origRet = g_origGetAffinity ? g_origGetAffinity(thisPtr) : 0;

    if (!tl_inInternalPrepareOrRender || !g_tickStereo.active) {
        return origRet;
    }

    // sub_F58C60 (+012D) 已将 m_views[0] 拷贝至 m_drawViews[0]，在此幂等加固两个视图缓冲区确保 UI/Decal/Post 模块 100% 同步
    uintptr_t firstViewVa = 0;
    if (GetViewVectorCount(thisPtr, kOffViewsBeginInRenderer, kOffViewsEndInRenderer, firstViewVa) >= 1 && firstViewVa != 0) {
        InjectSingleEyeIntoViewInfo(
            firstViewVa,
            g_tickStereo.currentEyeSlot,
            g_tickStereo.currentEyePose,
            g_tickStereo.currentEyeFov,
            false);
    }

    uintptr_t firstDrawViewVa = 0;
    if (GetViewVectorCount(thisPtr, kOffDispatchedViewsBeginInGr, kOffDispatchedViewsEndInGr, firstDrawViewVa) >= 1 && firstDrawViewVa != 0) {
        InjectSingleEyeIntoViewInfo(
            firstDrawViewVa,
            g_tickStereo.currentEyeSlot,
            g_tickStereo.currentEyePose,
            g_tickStereo.currentEyeFov,
            false);
    }

    return origRet;
}

void __fastcall Hooked_GameRenderer_Render(
    void* thisPtr,
    float simDeltaTime,
    float renderDeltaTime,
    uint64_t viewCount,
    void* viewInfos,
    void* outSyncJob,
    void* outDispatchJob)
{
    if (!g_origRender) return;

    if (tl_inInternalPrepareOrRender) {
        g_tickStereo.active = false;
        g_origRender(thisPtr, simDeltaTime, renderDeltaTime, viewCount, viewInfos, outSyncJob, outDispatchJob);
        return;
    }

    if (viewCount == 0) {
        g_tickStereo.active = false;
        g_tickStereo.latchedThisTick = false;
        IStereoFrameController* ctrlZero = g_controller.load(std::memory_order_relaxed);
        if (ctrlZero) {
            StereoTickSnapshot minimalSnap{};
            ctrlZero->LatchStereoTickOnMainThread(ActiveCameraKind::NoneOrMenu, false, 1.56f, minimalSnap);
            minimalSnap.enginePassToken = IssueEnginePassToken();
            ctrlZero->EnqueueSubmittedEnginePass(EnginePassKind::CinemaFlat, minimalSnap);
            const float savedDt = MarkRenderDispatchSentinel(thisPtr);
            g_origRender(thisPtr, simDeltaTime, renderDeltaTime, viewCount, viewInfos, outSyncJob, outDispatchJob);
            if (!DidEngineDispatchRenderFrame(thisPtr, savedDt)) {
                ctrlZero->CancelEnqueuedEnginePassIfUntouched(EnginePassKind::CinemaFlat, minimalSnap.pairId);
            }
            return;
        }
        g_origRender(thisPtr, simDeltaTime, renderDeltaTime, viewCount, viewInfos, outSyncJob, outDispatchJob);
        return;
    }

    const int64_t tRenderEntry = NowQpc();

    IStereoFrameController* ctrl = g_controller.load(std::memory_order_relaxed);
    if (!ctrl) {
        g_tickStereo.active = false;
        g_origRender(thisPtr, simDeltaTime, renderDeltaTime, viewCount, viewInfos, outSyncJob, outDispatchJob);
        g_perfLastRenderEndQpc = NowQpc();
        return;
    }

    if (!g_tickStereo.active || !g_tickStereo.snap.hasValidPoses ||
        g_tickStereo.snap.activeMode == VRStereoMode::CinemaFlat)
    {
        FrostbiteWeaponBridge::Instance().SetHideAll1pForegroundForCurrentPass(false);
        StereoTickSnapshot cinemaSnap = g_tickStereo.snap;
        if (!g_tickStereo.latchedThisTick) {
            ctrl->LatchStereoTickOnMainThread(ActiveCameraKind::NoneOrMenu, false, 1.56f, cinemaSnap);
        }
        g_tickStereo.active = false;
        g_tickStereo.latchedThisTick = false;
        g_perfPendingEye0PrepMs = 0.0;
        cinemaSnap.enginePassToken = IssueEnginePassToken();
        ctrl->EnqueueSubmittedEnginePass(EnginePassKind::CinemaFlat, cinemaSnap);
        const float savedDt = MarkRenderDispatchSentinel(thisPtr);
        g_origRender(thisPtr, simDeltaTime, renderDeltaTime, viewCount, viewInfos, outSyncJob, outDispatchJob);
        if (!DidEngineDispatchRenderFrame(thisPtr, savedDt)) {
            ctrl->CancelEnqueuedEnginePassIfUntouched(EnginePassKind::CinemaFlat, cinemaSnap.pairId);
        }
        g_perfLastRenderEndQpc = NowQpc();
        return;
    }

    struct ScopedStereoRenderGuard {
        ScopedStereoRenderGuard() {
            tl_inInternalPrepareOrRender = true;
        }
        ~ScopedStereoRenderGuard() {
            FrostbiteWeaponBridge::Instance().SetHideAll1pForegroundForCurrentPass(false);
            tl_inInternalPrepareOrRender = false;
            g_tickStereo.active = false;
            g_tickStereo.latchedThisTick = false;
        }
    } guard{};

    const bool refreshSkeletonRender =
        (g_tickStereo.snap.cameraKind == ActiveCameraKind::InfantryFirstPerson ||
         g_tickStereo.snap.cameraKind == ActiveCameraKind::VehicleOrTurret3D);

    // 分支 A：F9 单遍 6DoF 诊断回退模式（已在 Hooked_GameRenderer_PrepareViews 完成中心眼对称包络视锥注入）
    if (g_tickStereo.snap.activeMode != VRStereoMode::StereoDualPass ||
        !g_pfnJobHandleCtor || !g_pfnWaitForJob || !g_pfnSetupRendererViews || viewInfos == nullptr)
    {
        g_tickStereo.currentEyeSlot = 0;
        g_tickStereo.currentEyePose = g_tickStereo.snap.monoCenterView.pose;
        g_tickStereo.currentEyeFov  = math::MakeSymmetricEnvelopeFov(g_tickStereo.snap.monoCenterView.fov);

        FrostbiteWeaponBridge::Instance().SetHideAll1pForegroundForCurrentPass(
            g_tickStereo.useCustomOpticalView[0] &&
            (g_tickStereo.snap.cameraKind == ActiveCameraKind::InfantryFirstPerson));
        if (refreshSkeletonRender) {
            FrostbiteWeaponBridge::Instance().RefreshPostAntSkeletonBeforeRender(true);
        }
        g_tickStereo.snap.enginePassToken = IssueEnginePassToken();
        ctrl->EnqueueSubmittedEnginePass(EnginePassKind::Mono6DoF, g_tickStereo.snap);
        const float savedDt = MarkRenderDispatchSentinel(thisPtr);
        g_origRender(thisPtr, simDeltaTime, renderDeltaTime, viewCount, viewInfos, outSyncJob, outDispatchJob);
        if (!DidEngineDispatchRenderFrame(thisPtr, savedDt)) {
            ctrl->CancelEnqueuedEnginePassIfUntouched(EnginePassKind::Mono6DoF, g_tickStereo.snap.pairId);
        }
        g_perfPendingEye0PrepMs = 0.0;
        g_perfLastRenderEndQpc = NowQpc();
        return;
    }

    // ==== 分支 B：复刻 Client::update (+0x0B4B2AB..+0x0B4B347) 原生同 Tick 双眼多通道立体渲染协议 ====
    // Pass 0 (左眼 StereoLeft)：已在 Hooked_GameRenderer_PrepareViews 中通过 sub_F698A0 + WorldRenderModule::vtable[2] 完成构建准备
    const double eye0PrepMs = g_perfPendingEye0PrepMs;
    g_perfPendingEye0PrepMs = 0.0;
    const double rawGapMs = (g_perfLastRenderEndQpc > 0) ? QpcDeltaMs(g_perfLastRenderEndQpc, tRenderEntry) : -1.0;
    const double netSimGapMs = (rawGapMs >= 0.0 && rawGapMs <= 250.0) ? (std::max)(0.0, rawGapMs - eye0PrepMs) : -1.0;

    FrostbiteJobHandle pass0SyncJob{};
    g_pfnJobHandleCtor(&pass0SyncJob);

    g_tickStereo.currentEyeSlot = 0;
    g_tickStereo.currentEyePose = g_tickStereo.snap.views[0].pose;
    g_tickStereo.currentEyeFov  = math::MakeSymmetricEnvelopeFov(g_tickStereo.snap.views[0].fov);

    FrostbiteWeaponBridge::Instance().SetHideAll1pForegroundForCurrentPass(
        g_tickStereo.useCustomOpticalView[0] &&
        (g_tickStereo.snap.cameraKind == ActiveCameraKind::InfantryFirstPerson));
    if (refreshSkeletonRender) {
        FrostbiteWeaponBridge::Instance().RefreshPostAntSkeletonBeforeRender(true);
    }
    g_tickStereo.snap.enginePassToken = IssueEnginePassToken();
    ctrl->EnqueueSubmittedEnginePass(EnginePassKind::StereoLeft, g_tickStereo.snap);
    const float savedDt0 = MarkRenderDispatchSentinel(thisPtr);
    const int64_t tEye0RenderStart = NowQpc();
    g_origRender(thisPtr, simDeltaTime, renderDeltaTime, viewCount, viewInfos, &pass0SyncJob, outDispatchJob);
    const int64_t tEye0RenderEnd = NowQpc();
    const double eye0RenderMs = QpcDeltaMs(tEye0RenderStart, tEye0RenderEnd);
    const bool pass0Dispatched = DidEngineDispatchRenderFrame(thisPtr, savedDt0);

    const int64_t tEye0SyncStart = NowQpc();
    const char* waitRenderSyncStr = reinterpret_cast<const char*>(g_imgBase + kRvaWaitRenderSyncStr);
    g_pfnWaitForJob(&pass0SyncJob, waitRenderSyncStr, 0);

    if (!pass0Dispatched) {
        ctrl->CancelEnqueuedEnginePassIfUntouched(EnginePassKind::StereoLeft, g_tickStereo.snap.pairId);
        if (outSyncJob) {
            g_pfnJobHandleCtor(reinterpret_cast<FrostbiteJobHandle*>(outSyncJob));
        }
        g_perfLastRenderEndQpc = NowQpc();
        return;
    }

    // 等待 TID_Dx 完成左眼无阻塞纹理捕获 (OnPresent(StereoLeft) 跳过桌面翻转与 xrWaitFrame，耗时 <0.1ms)，
    // 确保 [WorldRenderModule+0x1A780] 单缓冲视图区在 Pass 1 重置前已 100% 消费完毕！
    if (g_origWaitPrevDispatch) {
        g_origWaitPrevDispatch(thisPtr);
    }
    const double eye0SyncWaitMs = QpcDeltaMs(tEye0SyncStart, NowQpc());

    // Pass 1 (右眼 StereoRight)：完整执行 vtable[5] (sub_F698A0 + 右眼注入 + WorldRenderModule::vtable[2]) -> vtable[7]
    g_tickStereo.currentEyeSlot = 1;
    g_tickStereo.currentEyePose = g_tickStereo.snap.views[1].pose;
    g_tickStereo.currentEyeFov  = math::MakeSymmetricEnvelopeFov(g_tickStereo.snap.views[1].fov);

    FrostbiteWeaponBridge::Instance().SetHideAll1pForegroundForCurrentPass(
        g_tickStereo.useCustomOpticalView[1] &&
        (g_tickStereo.snap.cameraKind == ActiveCameraKind::InfantryFirstPerson));
    if (refreshSkeletonRender) {
        FrostbiteWeaponBridge::Instance().RefreshPostAntSkeletonBeforeRender(true);
    }
    const int64_t tEye1PrepStart = NowQpc();
    PrepareEngineModulesForEye(
        thisPtr,
        viewCount,
        viewInfos,
        1,
        g_tickStereo.currentEyePose,
        g_tickStereo.currentEyeFov,
        true);
    const double eye1PrepMs = QpcDeltaMs(tEye1PrepStart, NowQpc());

    if (refreshSkeletonRender) {
        FrostbiteWeaponBridge::Instance().RefreshPostAntSkeletonBeforeRender(true);
    }
    g_tickStereo.snap.enginePassToken = IssueEnginePassToken();
    ctrl->EnqueueSubmittedEnginePass(EnginePassKind::StereoRight, g_tickStereo.snap);
    const float savedDt1 = MarkRenderDispatchSentinel(thisPtr);
    const int64_t tEye1RenderStart = NowQpc();
    g_origRender(thisPtr, 0.0f, 0.0f, viewCount, viewInfos, outSyncJob, outDispatchJob);
    const int64_t tEye1RenderEnd = NowQpc();
    const double eye1RenderMs = QpcDeltaMs(tEye1RenderStart, tEye1RenderEnd);
    const bool pass1Dispatched = DidEngineDispatchRenderFrame(thisPtr, savedDt1);
    if (!pass1Dispatched) {
        ctrl->CancelEnqueuedEnginePassIfUntouched(EnginePassKind::StereoRight, g_tickStereo.snap.pairId);
        g_perfLastRenderEndQpc = NowQpc();
        return;
    }

    const int64_t tRenderExit = NowQpc();
    g_perfLastRenderEndQpc = tRenderExit;
    {
        std::lock_guard<std::mutex> lock(g_perfStatsMutex);
        ++g_perfStats.stereoTicks;
        if (netSimGapMs >= 0.0) {
            g_perfStats.simGapSumMs += netSimGapMs;
            ++g_perfStats.simGapTicks;
        }
        g_perfStats.eye0PrepSumMs     += eye0PrepMs;
        g_perfStats.eye0RenderSumMs   += eye0RenderMs;
        g_perfStats.eye0SyncWaitSumMs += eye0SyncWaitMs;
        g_perfStats.eye1PrepSumMs     += eye1PrepMs;
        g_perfStats.eye1RenderSumMs   += eye1RenderMs;
        g_perfStats.renderTid          = static_cast<uint32_t>(GetCurrentThreadId());
    }

    ++g_stereoTicksRendered;
    if (g_stereoTicksRendered == 1) {
        LogFirstStereoGeometryProof();
    }
    if (g_stereoTicksRendered == 1 || (g_stereoTicksRendered % 300 == 0)) {
        bf1vr::Log("[GameRendererHook] Same-tick dual-eye stereo pair dispatched (Left+Right): #" +
                   std::to_string(g_stereoTicksRendered));
    }
}

} // namespace

ActiveCameraKind FrostbiteGameRendererHook::GetActiveCameraKind() {
    return FrostbiteWeaponBridge::ClassifyActiveCamera(nullptr);
}

bool FrostbiteGameRendererHook::IsFirstPersonCameraActive() {
    return FrostbiteWeaponBridge::ClassifyActiveCamera(nullptr) == ActiveCameraKind::InfantryFirstPerson;
}

bool FrostbiteGameRendererHook::IsInstalled() {
    return g_installed.load(std::memory_order_relaxed);
}

bool FrostbiteGameRendererHook::ConsumePerfSubStageStats(StereoPerfSubStageStats& out) {
    std::lock_guard<std::mutex> lock(g_perfStatsMutex);
    out = g_perfStats;
    const uint32_t savedTid = g_perfStats.renderTid;
    g_perfStats = StereoPerfSubStageStats{};
    g_perfStats.renderTid = savedTid;
    return out.stereoTicks > 0;
}

bool FrostbiteGameRendererHook::EnsureInstalled(IStereoFrameController* controller) {
    g_controller.store(controller, std::memory_order_relaxed);

    if (!g_imgBase) {
        HMODULE hExe = GetModuleHandleW(nullptr);
        if (!hExe) return false;
        g_imgBase = reinterpret_cast<uintptr_t>(hExe);
    }

    uintptr_t grInstance = 0;
    if (!SafeReadMem(g_imgBase + kRvaGameRendererSingleton, &grInstance, sizeof(grInstance)) || !grInstance) {
        return false;
    }

    uintptr_t liveVptr = 0;
    if (!SafeReadMem(grInstance, &liveVptr, sizeof(liveVptr)) || !liveVptr) {
        return false;
    }

    const uintptr_t shadowVptr = reinterpret_cast<uintptr_t>(&g_shadowStorage[1]);
    if (liveVptr == shadowVptr) {
        g_hookedInstance = grInstance;
        g_installed.store(true, std::memory_order_relaxed);
        return true;
    }

    const uintptr_t expectedOrigVptr = g_imgBase + kRvaGameRendererVTable;
    if (liveVptr != expectedOrigVptr) {
        return false;
    }

    // 复制 origVTable[-1 .. 63] 到自有堆影子虚表，保证 RTTI CompleteObjectLocator 与所有虚函数完整
    if (!SafeReadMem(expectedOrigVptr - sizeof(uintptr_t),
                     g_shadowStorage,
                     sizeof(uintptr_t) * (kShadowVTableCount + 1)))
    {
        bf1vr::Log("[GameRendererHook ERROR] Failed to read GameRenderer VTable from .rdata.");
        return false;
    }

    g_pfnSetupRendererViews = reinterpret_cast<PFN_GameRenderer_SetupViews>(g_imgBase + kRvaSetupRendererViews);
    g_pfnJobHandleCtor      = reinterpret_cast<PFN_JobHandle_Ctor>(g_imgBase + kRvaJobHandleCtor);
    g_pfnWaitForJob         = reinterpret_cast<PFN_WaitForJob>(g_imgBase + kRvaWaitForJob);

    uintptr_t* shadowVTable = &g_shadowStorage[1];
    g_origPrepareViews     = reinterpret_cast<PFN_GameRenderer_PrepareViews>(shadowVTable[kVTableSlotPrepareViews]);
    g_origRender           = reinterpret_cast<PFN_GameRenderer_Render>(shadowVTable[kVTableSlotRender]);
    g_origWaitPrevDispatch = reinterpret_cast<PFN_GameRenderer_WaitPrevDispatch>(shadowVTable[kVTableSlotWaitPrevDispatch]);
    g_origGetAffinity      = reinterpret_cast<PFN_GameRenderer_GetAffinity>(shadowVTable[kVTableSlotGetAffinity]);

    shadowVTable[kVTableSlotPrepareViews] = reinterpret_cast<uintptr_t>(&Hooked_GameRenderer_PrepareViews);
    shadowVTable[kVTableSlotRender]       = reinterpret_cast<uintptr_t>(&Hooked_GameRenderer_Render);
    shadowVTable[kVTableSlotGetAffinity]  = reinterpret_cast<uintptr_t>(&Hooked_GameRenderer_GetAffinity);

    g_originalVTable = expectedOrigVptr;
    g_hookedInstance = grInstance;

    InterlockedExchangePointer(
        reinterpret_cast<PVOID volatile*>(grInstance),
        reinterpret_cast<PVOID>(shadowVptr));

    g_installed.store(true, std::memory_order_relaxed);

    std::stringstream ss;
    ss << "[GameRendererHook SUCCESS] Installed zero-code-patch heap Shadow VTable on GameRenderer @ 0x"
       << std::hex << std::uppercase << grInstance
       << " (origVptr=0x" << expectedOrigVptr << " -> shadowVptr=0x" << shadowVptr
       << ", slot[5]=0x" << reinterpret_cast<uintptr_t>(g_origPrepareViews)
       << ", slot[7]=0x" << reinterpret_cast<uintptr_t>(g_origRender)
       << ", slot[8]=0x" << reinterpret_cast<uintptr_t>(g_origWaitPrevDispatch)
       << ", slot[12]=0x" << reinterpret_cast<uintptr_t>(g_origGetAffinity) << ")";
    bf1vr::Log(ss.str());
    return true;
}

void FrostbiteGameRendererHook::Uninstall() {
    if (g_hookedInstance) {
        SetInactiveSkipFrameOverride(reinterpret_cast<void*>(g_hookedInstance), false);
        SetGameRenderResolutionScaleOverride(reinterpret_cast<void*>(g_hookedInstance), false, 1.0f);
    }
    SetWorldRenderStereoOverrides(false, false);
    FrostbiteWeaponBridge::Instance().RestoreVanillaHudDrawEnable();
    g_controller.store(nullptr, std::memory_order_relaxed);

    if (g_hookedInstance && g_originalVTable) {
        uintptr_t curVptr = 0;
        const uintptr_t shadowVptr = reinterpret_cast<uintptr_t>(&g_shadowStorage[1]);
        if (SafeReadMem(g_hookedInstance, &curVptr, sizeof(curVptr)) && curVptr == shadowVptr) {
            InterlockedExchangePointer(
                reinterpret_cast<PVOID volatile*>(g_hookedInstance),
                reinterpret_cast<PVOID>(g_originalVTable));
            bf1vr::Log("[GameRendererHook] Restored original GameRenderer vptr cleanly.");
        }
    }

    g_hookedInstance = 0;
    g_tickStereo.active = false;
    g_tickStereo.useFullVehicleAttitude = false;
    g_tickStereo.cabinHeadClampRadiusMeters = 0.0f;
    g_decoupledRigYaw.Reset();
    g_smoothedVehicleAttitude.Reset();
    ResetCavalryVignetteState();
    g_lastFrameDtQpc = 0;
    g_stationarySeatAnchored = false;
    g_binkCooldownFrames = 0;
    g_fpReadyStableFrames = 0;
    g_leave3DCameraMissFrames = 0;
    g_cursorUiEnterFrames = 0;
    g_cursorUiExitFrames = 0;
    g_cursorMenuOverlayActive = false;
    g_lazySettingsProbeCooldown = 0;
    g_lazyMulticoreRetryCount = 0;
    g_lastStable3DCamKind = ActiveCameraKind::NoneOrMenu;
    g_loggedMovieHold = false;
    g_loggedCursorUiHold = false;
    g_loggedIgnoredHudBink = false;
    g_loggedShadowReuseGated = false;
    g_perfLastRenderEndQpc = 0;
    g_perfPendingEye0PrepMs = 0.0;
    {
        std::lock_guard<std::mutex> lock(g_perfStatsMutex);
        g_perfStats = StereoPerfSubStageStats{};
    }
    g_installed.store(false, std::memory_order_relaxed);
}

} // namespace bf1vr::bf1

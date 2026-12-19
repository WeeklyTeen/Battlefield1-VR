#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <DirectXMath.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

namespace bf1vr::bf1 {

// Wave 4.4 实机验证 (bf1.exe +0x3F724C8 InputDeviceKeys 枚举): 寒霜 RawKeyboard (+0xB8 + idk) 扫描码常量
namespace IdkKey {
    inline constexpr uint8_t Escape    = 0x01;
    inline constexpr uint8_t Num1      = 0x02;
    inline constexpr uint8_t Num2      = 0x03;
    inline constexpr uint8_t Num3      = 0x04;
    inline constexpr uint8_t Num4      = 0x05;
    inline constexpr uint8_t Q         = 0x10;
    inline constexpr uint8_t W         = 0x11;
    inline constexpr uint8_t E         = 0x12;
    inline constexpr uint8_t R         = 0x13;
    inline constexpr uint8_t T         = 0x14;
    inline constexpr uint8_t Enter     = 0x1C;
    inline constexpr uint8_t LeftCtrl  = 0x1D;
    inline constexpr uint8_t A         = 0x1E;
    inline constexpr uint8_t S         = 0x1F;
    inline constexpr uint8_t D         = 0x20;
    inline constexpr uint8_t F         = 0x21;
    inline constexpr uint8_t G         = 0x22;
    inline constexpr uint8_t LeftShift = 0x2A;
    inline constexpr uint8_t Z         = 0x2C;
    inline constexpr uint8_t X         = 0x2D;
    inline constexpr uint8_t C         = 0x2E;
    inline constexpr uint8_t V         = 0x2F;
    inline constexpr uint8_t M         = 0x32;
    inline constexpr uint8_t Space     = 0x39;
    inline constexpr uint8_t F1        = 0x3B;
    inline constexpr uint8_t F2        = 0x3C;
    inline constexpr uint8_t F3        = 0x3D;
    inline constexpr uint8_t F4        = 0x3E;
    inline constexpr uint8_t F5        = 0x3F;
    inline constexpr uint8_t F6        = 0x40;
    inline constexpr uint8_t F7        = 0x41;
    inline constexpr uint8_t F8        = 0x42;
    inline constexpr uint8_t ArrowUp   = 0xC8;
    inline constexpr uint8_t ArrowLeft = 0xCB;
    inline constexpr uint8_t ArrowRight = 0xCD;
    inline constexpr uint8_t ArrowDown = 0xD0;
} // namespace IdkKey

/**
 * 实时寒霜 3 活动相机分类（对齐 docs/phase1-vr-design-spec.md §5.2）：
 *   - 仅 NoneOrMenu（及活动 Bink 全屏预渲染视频）使用 CinemaFlat 悬浮巨幕；
 *   - InfantryFirstPerson / VehicleOrTurret3D / ForcedCutsceneOrDeath3D 全部保留同 Tick 真双目 3D 立体渲染；
 *   - ForcedCutsceneOrDeath3D 自动激活外围防晕黑边（Comfort Vignette）并暂停手部 6DoF 武器覆盖。
 */
enum class ActiveCameraKind : uint8_t {
    NoneOrMenu              = 0, // activeCam == 0（主菜单 / 加载）
    InfantryFirstPerson     = 1, // VeniceFPSCamera / FPSCamera
    VehicleOrTurret3D       = 2, // VehicleCamera / StaticCamera / ChaseCamera 等载具/固定武器 3D 镜头
    ForcedCutsceneOrDeath3D = 3, // AnimatedSoldierCamera / CameraTrackCamera / SoldierCameraTrackCamera / 其他引擎强制运镜 Camera 子类
};

enum class WeaponHapticClass : uint8_t {
    Unknown       = 0,
    Pistol        = 1,
    BoltRifle     = 2,
    SMG           = 3,
    LMG           = 4,
    Shotgun       = 5,
    MeleeOrGadget = 6,
};

// Wave 12 / 13: 全量载具与武器席位 9 大统一 VR 操控原型（W1-W4 武器/乘员位 + D1-D3 陆海空悬停驾驶位 + D4 固定翼飞机/信鸽 + D5 战马骑兵）
enum class VehicleSeatArchetype : uint8_t {
    None                   = 0,
    W1_OpenPintle          = 1,
    W2_DampedTurret        = 2,
    W3_IndirectArtillery   = 3,
    W4_InfantryPassenger   = 4,
    D1_TransportDriver     = 5,
    D2_CombatDriver        = 6,
    D3_HoverAirshipPilot   = 7,
    D4_FixedWingPilot      = 8,
    D4_FixedWingPilot_Stub = D4_FixedWingPilot,
    D5_CavalryRider        = 9,
    D5_CavalryRider_Stub   = D5_CavalryRider,
};

// Wave 12: 载具原生光学瞄具 / 观察缝 / 望远镜 / 向下投弹镜几何形态分类
enum class VehicleOpticalSightShape : uint8_t {
    None                 = 0,
    CircularTelescopic   = 1,
    RectangularVisorSlit = 2,
    DualTubeBinocular    = 3,
    DownwardBombSight    = 4,
};

struct CameraClassificationState {
    ActiveCameraKind kind = ActiveCameraKind::NoneOrMenu;
    uintptr_t activeCameraPtr = 0;
    uintptr_t activeCameraVTableRva = 0;
    uintptr_t activeCameraInfoDataRva = 0;
    bool requiresComfortVignette = false;
    float localEyeHeightMeters = 1.56f;
    bool hasLocalEyeHeight = false;
};

struct BarrelJitterResult {
    float pitchRad = 0.0f;             // 围绕手柄指向中心的零均值俯仰扰动（弧度，绝无单向向上爬升）
    float yawRad = 0.0f;               // 围绕手柄指向中心的零均值偏航扰动（弧度）
    float dispersionMultiplier = 1.0f; // 1.0 = 原版散布；>1.0 = 双手长枪单手握持增大散布
    bool appliedPenalty = false;       // true = 处于双手长枪单手开火惩罚态
};

// 寒霜引擎原生 BorderInputNode / InputCache 离散动作位掩码（每次触发默认排队 4 个仿真帧脉冲）
enum NativeActionBit : uint32_t {
    kNativeActNone            = 0u,
    kNativeActReload          = 1u << 0,
    kNativeActToggleFireMode  = 1u << 1,
    kNativeActSwitchPrimary   = 1u << 2,
    kNativeActSwitchSecondary = 1u << 3,
    kNativeActGadget1         = 1u << 4,
    kNativeActGadget2         = 1u << 5,
    kNativeActGrenade         = 1u << 6,
    kNativeActGasMask         = 1u << 7,
    kNativeActInteract        = 1u << 8,
    kNativeActExitVehicle     = 1u << 9,
    kNativeActMelee           = 1u << 10,
    kNativeActEquipMelee      = 1u << 11,
    kNativeActSpot            = 1u << 12,
    kNativeActToggleProne     = 1u << 13,
    kNativeActToggleBigMap    = 1u << 14,
    kNativeActCycleVehicleSeat = 1u << 15,
    kNativeActSelfRepair      = 1u << 16,
    kNativeActVehicleSlot1    = 1u << 17,
    kNativeActVehicleSlot2    = 1u << 18,
    kNativeActVehicleSlot3    = 1u << 19,
    kNativeActVehicleSlot4    = 1u << 20,
};

struct NativeActionInput {
    bool active = false;               // true 时由 BorderInputNode 影子虚表直接注入 InputCache::flValues
    float moveFB = 0.0f;               // [-1..1] +1 前进, -1 后退
    float moveLR = 0.0f;               // [-1..1] +1 右移, -1 左移
    bool moveAlreadyInBodySpace = false; // true = 调用方已做 TransformHmdStickToSoldierBody，防止 BorderInputNode 二次旋转
    bool fire = false;
    bool zoom = false;
    bool sprint = false;
    bool crouch = false;
    bool jump = false;
    bool selfRepairHeld = false;       // Wave 12: 载具长按自修 (ConceptFireCountermeasure 12 + IdkKey::X)
    float airshipAltitudeAxis = 0.0f;  // Wave 12: D3 飞艇垂直升降轴 [-1..+1] (+Space / -LeftCtrl)
    uint32_t discreteTriggerMask = 0;  // 本帧边沿触发的 NativeActionBit 位掩码（自动维持 4 仿真 Tick）
};

struct TwoBoneArmIKResult {
    DirectX::XMFLOAT3 shoulderPos{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 elbowPos{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 wristPos{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 upperArmDir{ 0.0f, -1.0f, 0.0f };
    DirectX::XMFLOAT3 forearmDir{ 0.0f, 0.0f, -1.0f };
    float targetDistance = 0.0f;
    float clampedDistance = 0.0f;
    bool reachedFullExtension = false;
    bool valid = false;
};

struct BoneTelemetrySnapshot {
    bool valid = false;
    uint32_t skeletonBoneCount = 0;
    uint32_t hiddenTorsoBoneCount = 0;
    uint32_t overriddenWeaponBoneCount = 0;
    DirectX::XMFLOAT3 head{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 leftShoulder{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 leftElbow{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 leftHand{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 rightShoulder{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 rightElbow{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 rightHand{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 weaponRoot{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 muzzle{ 0.0f, 0.0f, 0.0f };
};

inline DirectX::XMFLOAT4X4 MakeIdentityFloat4x4() noexcept {
    DirectX::XMFLOAT4X4 m{};
    DirectX::XMStoreFloat4x4(&m, DirectX::XMMatrixIdentity());
    return m;
}

struct WeaponBridgeInput {
    bool vrActive = false;
    ActiveCameraKind cameraKind = ActiveCameraKind::NoneOrMenu;
    float deltaTimeSeconds = 0.0111f;

    bool isFiring = false;
    bool isTwoHandedGripping = false;
    bool isRightHandTracked = false;
    bool isLeftHandTracked = false;

    // true 时允许显示原版 2D HUD（如按住左手 X 键临时查看、暂停菜单、或非战斗界面）
    bool allowVanillaHudPeek = false;
    bool immersiveMode = false;
    bool isPhysicalCrouching = false;

    // Wave 2: 1P 躯干领口隐藏、解析双骨手臂 IK、以及寒霜原生 BorderInputNode 动作注入
    bool hide1pTorsoMesh = true;
    bool enable1pArmIk = true;
    NativeActionInput nativeInput{};

    // 寒霜右手世界空间矩阵（row0=Right, row1=Up, row2=Back/-Forward, row3=WorldPos）
    DirectX::XMFLOAT4X4 hmdWorldMatrix = MakeIdentityFloat4x4();
    DirectX::XMFLOAT4X4 rightHandWorldMatrix = MakeIdentityFloat4x4();
    DirectX::XMFLOAT4X4 leftHandWorldMatrix = MakeIdentityFloat4x4();

    // Wave 2.3: 引擎原生未覆写相机世界矩阵（供 AimAssist 首次无损校准与 HMD->士兵本体移动投影）
    DirectX::XMFLOAT4X4 incomingCameraWorldMatrix = MakeIdentityFloat4x4();
    bool hasIncomingCameraWorldMatrix = false;

    // Wave 3: 1P 前景相机世界原点（供 FgQuat32 / FgLinear64 / FgSkin64 骨骼空间与世界空间无损互转）
    DirectX::XMFLOAT3 fgOriginWorld{ 0.0f, 0.0f, 0.0f };
    bool hasFgOriginWorld = false;

    // 若 VRInputMapper 已计算好双手协同武器基矩阵，可置 true 直接传入；否则由 Bridge 自动从左右手位置计算
    bool hasPrecomputedTwoHandedMatrix = false;
    DirectX::XMFLOAT4X4 twoHandedWeaponWorldMatrix = MakeIdentityFloat4x4();

    DirectX::XMFLOAT3 soldierBaseWorldPos{ 0.0f, 0.0f, 0.0f };
    float liveLocalEyeHeightMeters = 1.56f;
    float barrelLengthMeters = 0.65f; // 双手长枪默认枪管检测长度（单手手枪自动缩减至 0.26m）
    uint32_t frameTickCounter = 0;

    // Wave 4: 固定武器与载具非驾驶炮手位输入
    DirectX::XMFLOAT2 turretAimStick{ 0.0f, 0.0f }; // 阻尼重炮（野战炮/重型炮塔）右摇杆持续瞄准输入 [-1..1]
    bool stabilizeAimHeld = false;                  // 左扳机精细瞄准平滑开关
    bool opticalScopeActive = false;                // 光学瞄具/潜望镜开镜状态

    // Wave 5 / 14: 固定三脚架与载具支架机枪 (W1_OpenPintle) 统一杠杆瞄准输入 + 胸口投雷视线同步请求
    bool mountedLeftGripHeld = false;
    bool mountedRightGripHeld = false;
    float tripodTwoHandSmoothHz = 8.5f;
    float tripodAimSensitivity = 1.0f;       // Wave 14: [0.25 .. 4.00] 全部 W1 支架/三脚架/载具机枪统一跟手灵敏度倍率
    bool grenadeQuickThrowTriggered = false; // 本帧触发胸口拉雷：开启 ~0.65s 视线中心投掷方向锁定窗口

    // Wave 5.1: 伸手/低头长按握持键 (>=0.25s) 拾取地面掉落武器时置 true，临时将士兵瞄准俯仰同步至头显视线以确保寒霜拾取射线命中地面武器
    bool worldPickupHoldActive = false;
    // Wave 5.2: 0.00s 立即预对准地面拾取手 (0=None, 1=Right, 2=Left)，在按下握持键首帧即锁定 AimingSimulation 偏航与俯仰！
    uint8_t worldPickupPreAlignHand = 0;

    // Wave 11: 步兵高倍光学狙击镜 / 战壕潜望镜与望远镜开镜输入（潜望镜抬高 +0.38m 越墙测距与索敌射线起点）
    bool infantryOpticalScopeActive = false;
    bool elevatedPeriscopeActive = false;
    float elevatedPeriscopeLiftMeters = 0.38f;

    // Wave 12: Phase 1 载具自修、D3 飞艇垂直升降、向下投弹镜与 1..4 槽位直选输入
    bool vehicleSelfRepairHeld = false;
    float airshipAltitudeAxis = 0.0f;
    bool airshipDownwardBombSightActive = false;
    int8_t requestedVehicleSlot = -1;

    // Wave 13 / 16: D4 固定翼向下投弹镜（低头 + 左扳机）与 D5 骑兵策马/端枪冲刺输入
    bool aircraftDownwardBombSightActive = false;
    bool cavalrySprintHeld = false;
    bool cavalryLanceChargeActive = false;
    float seatRigSnapTurnYawRad = 0.0f;

    // Wave 16.2: OpenXR 座席解耦局部手部位置 (+X=SeatedRight, +Y=SeatedUp, +Z=SeatedBack)
    // 专供 360° 旋转支架/防空炮/机载环架 (W1_OpenPintle + isFull360RotatingTurret) 彻底切断相机水平跟随与手部世界坐标之间的正/负反馈环！
    bool hasRigLocalHandPoses = false;
    DirectX::XMFLOAT3 rightHandRigLocalPos{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 leftHandRigLocalPos{ 0.0f, 0.0f, 0.0f };
    uint64_t recenterEpoch = 0;
};

struct WeaponBridgeState {
    bool validSoldier = false;
    bool validWeapon = false;
    bool isAlive = false;
    bool isReloadingOrForcedAnim = false; // 换弹/拉栓/切枪/近战期间为 true，临时交还手臂给原版动画
    bool isOneHandedWeapon = false;       // SoldierWeaponData::IsOneHanded (+0x0216)
    WeaponHapticClass weaponClass = WeaponHapticClass::Unknown;
    int32_t rawWeaponClass = -1;          // WeaponEntityData::WeaponClass (+0x0080): 17=Shotgun, 18=SMG, 19=LMG, 20=Sniper...
    int32_t animBaseSet = -1;             // SoldierWeaponData::AnimBaseSet (+0x01B8): 2=Hgr(Grenade), 6=Bag/Gadget...
    bool isFirearmWeapon = true;          // true = 枪械（左扳机走 VR 虚拟枪托并抑制原版 RMB ADS）；false = 手雷/道具包/炸药/近战

    float health = 100.0f;
    float maxHealth = 100.0f;
    int32_t ammoInMag = 0;
    int32_t ammoMagCapacity = 0;
    int32_t ammoReserve = 0;
    bool firedShotThisTick = false;       // 实弹发射边沿脉冲（供 VRGamePresenter 驱动 OpenXR 分类震动）

    // 原版武器护木握点（供左手护木吸附）
    bool hasForegripAnchor = false;
    DirectX::XMFLOAT3 foregripAnchorWorld{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 foregripOffsetLocal{ 0.0f, 0.02f, -0.28f };

    // 真实 6DoF 枪口射线与 3D 深度动态准星落点
    DirectX::XMFLOAT3 muzzleOriginWorld{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 muzzleDirectionWorld{ 0.0f, 0.0f, -1.0f };
    bool hasReticleHit = false;
    float reticleHitDistance = 50.0f;
    DirectX::XMFLOAT3 reticleWorldPoint{ 0.0f, 0.0f, -50.0f };

    // 战壕近墙防穿模（A08 枪管刚体阻挡 + A11 头部探身入墙渐黑遮罩）
    bool barrelBlockedByWall = false;
    float barrelWallPushbackMeters = 0.0f;
    bool wallBumpHapticTriggered = false;
    float headWallFadeAlpha = 0.0f; // [0.0 .. 1.0]

    // 叠加防穿模后缩与单手散布抖动后的最终武器世界矩阵
    DirectX::XMFLOAT4X4 effectiveWeaponWorldMatrix = MakeIdentityFloat4x4();
    float currentDispersionMultiplier = 1.0f;
    float appliedJitterPitchRad = 0.0f;
    float appliedJitterYawRad = 0.0f;

    // 相机与 HUD 状态镜像
    ActiveCameraKind cameraKind = ActiveCameraKind::NoneOrMenu;
    float localEyeHeightMeters = 1.56f;
    bool vanillaHudHidden = false;

    // Wave 2.3: HMD 与士兵原生本体水平基底（供 TransformHmdStickToSoldierBody 做精确 2D 点积投影，彻底消除移动偏航错位）
    DirectX::XMFLOAT2 hmdRightXZ{ 1.0f, 0.0f };
    DirectX::XMFLOAT2 hmdFwdXZ{ 0.0f, -1.0f };
    DirectX::XMFLOAT2 bodyRightXZ{ 1.0f, 0.0f };
    DirectX::XMFLOAT2 bodyFwdXZ{ 0.0f, -1.0f };
    DirectX::XMFLOAT2 hmdToBodyForwardXZ{ 0.0f, 1.0f };
    float bodyToHmdYawDeltaRad = 0.0f;
    bool hasBodyBasisXZ = false;

    // 仅用于诊断日志，外部禁止直接解引用
    uintptr_t localSoldierPtr = 0;
    uintptr_t activeWeaponPtr = 0;

    // Wave 2: 子系统实时运行状态、原生输入遥测与 1P 骨骼世界坐标快照
    bool torsoHiddenActive = false;
    bool armIkActive = false;
    bool weaponBoneOverrideActive = false;
    bool nativeBorderInputActive = false;
    bool rayCasterActive = false;
    float ikCrossfadeAlpha = 0.0f;      // [0.0=原版Ant动画 .. 1.0=完全6DoF+双骨IK]
    uint64_t nativeInputTicks = 0;
    uint64_t nativePulseCount = 0;
    uint64_t skeletonHookTicks = 0;
    uint64_t ant1Sub50HookHits = 0;
    uint64_t skin48WriteTicks = 0;
    uint64_t solFovHookHits = 0;
    uint64_t swcHookTicks = 0;
    BoneTelemetrySnapshot boneTelemetry{};

    // Wave 4: 固定武器与载具非驾驶炮手位状态（零代码补丁）
    bool inMountedWeapon = false;
    bool isMountedWeaponDamped = false;
    bool mountedWeaponHasOpticalScope = false;
    bool mountedOpticalScopeActive = false;
    bool mountedUsesOverheat = false;
    float mountedOverheat = 0.0f;                   // [0.0 .. 1.0] 实时过热进度 (WeaponFiring +0x230)
    bool mountedIsOverheated = false;               // true=过热锁枪 (WeaponFiring +0x22E)
    bool mountedWeaponMeshVisible = false;
    bool hasMountedSightAnchor = false;
    DirectX::XMFLOAT3 mountedSightWorldPos{ 0.0f, 0.0f, 0.0f };

    // Wave 4: 炮座/载具车体水平参考基底（供 FrostbiteGameRendererHook 实现地平线锁定+不随枪管晃动的炮手相机）
    bool hasMountHullTransform = false;
    bool isStationaryMount = false;
    float mountHullYawRad = 0.0f;
    DirectX::XMFLOAT3 mountAnchorWorldPos{ 0.0f, 0.0f, 0.0f };
    uint64_t mountedCwcHookTicks = 0;
    uint64_t mountedMouseHookTicks = 0;             // Wave 4.1: Shadow VTable #6 (IMouse::vt[3]) 闭环伺服心跳计数
    bool mountedBodyHiddenActive = false;           // Wave 4.2: 固定武器炮手躯干/头/腿隐藏激活态
    bool mountedArmsWalkedAwayHidden = false;       // Wave 4.2: 真人走离炮位 (>0.48m / <0.40m) 自动隐藏手臂态
    bool mountedHasMultipleWeapons = false;         // Wave 4.3: 当前炮手位是否含多武器（如 Mark V 侧炮 HE Shell + LMG）
    int32_t mountedActiveWeaponSlot = 0;            // Wave 4.3: 当前激活武器槽位 (0 = slot '1', 1 = slot '2')
    uintptr_t mountedEntryPtr = 0;                  // Wave 5.2: 当前炮手席位 EntryComponent 地址（供 VRGamePresenter 判定换座与防切枪卡死）
    uint64_t inProcessKeyboardTicks = 0;            // Wave 4.4: Shadow VTable #8 (IKeyboard::vt[3]) 心跳计数
    bool inProcessKeyboardActive = false;           // Wave 4.4: Shadow VTable #8 就绪且已执行至少 1 次 preFrameUpdate
    char mountedFireTypeLabel[12]{ "" };            // Wave 4.4: 当前激活载具/固定武器火力简标 ("HE", "CASE", "AT", "FLAK", "SHELL", "HMG", "MG")

    // Wave 5: 步兵武器实时散布角（弧度，含姿态/移动/连发扩散，供纯白圆圈准星实时缩放）与原版后坐力偏移
    float liveDispersionAngleRad = 0.030f;          // 当前实时散布半角（弧度，腰射约 1.5°..5°，双手/开镜约 0.25°..1.5°，连发实时增大）
    float liveHipMinDispersionRad = 0.025f;         // 当前武器静态基础散布半角（弧度）
    float appliedRecoilPitchRad = 0.0f;             // 原版自然后坐力上跳俯仰角（弧度，停火平滑回弹归零）
    float appliedRecoilYawRad = 0.0f;               // 原版自然后坐力横向微摆角（弧度，停火平滑回弹归零）
    float appliedRecoilKickBackMeters = 0.0f;       // 原版自然后坐力枪身后缩位移（米，停火平滑回弹归零）
    bool mountedHasRealOpticalMask = false;         // Wave 5: 仅当载具瞄具拥有真实 Mesh/Mask 分划板时为 true

    // Wave 5.1: 多弹丸霰弹枪独立物理弹丸散布锥（ShotConfigData::NumberOfBulletsPerShell > 1）
    bool isMultiPelletShotgun = false;              // true = 多弹丸鹿弹霰弹枪 (NumberOfBulletsPerShell > 1)；false = 步枪/冲锋枪/手枪/独头弹
    uint32_t bulletsPerShell = 1;                   // ShotConfigData::NumberOfBulletsPerShell (FiringFunctionData + 0x104)
    float shotgunPelletConeRad = 0.0f;              // 物理弹丸散布锥半角（弧度，来自 FiringFunctionData::WeaponDispersion，上眼瞄准不收缩此物理底值）

    // Wave 11: 支援兵迫击炮（第一人称跪姿操炮锚点 + 选择性小地图恢复 + 眨眼黑场过渡 3D 防晕跟弹视角）
    bool inDeployedMortar = false;
    bool inMortarShellCamera = false;
    bool hasMortar1pAnchor = false;
    DirectX::XMFLOAT3 mortar1pEyeWorldPos{ 0.0f, 0.0f, 0.0f };
    float mortar1pBaseYawRad = 0.0f;
    DirectX::XMFLOAT3 mortarTubeBaseWorldPos{ 0.0f, 0.0f, 0.0f };
    float mortarBlinkFadeAlpha = 0.0f;

    // Wave 11: 侦察兵高倍光学狙击镜（单眼纯黑眼罩开镜 + 另一只眼 1:1 真实世界）与战壕潜望镜/望远镜（双眼纯黑眼罩 + 潜望抬高越墙测距索敌）
    bool hasMagnifiedRifleScope = false;
    bool isTrenchPeriscopeOrBinoculars = false;
    bool isElevatedTrenchPeriscope = false;
    int32_t opticalSightType = 0;                   // WeaponZoomLevelData::SightType (+0x2C): 2=Magnifier, 3=Iron, 4=Short, 5=Medium, 6=Long
    float opticalZoomFovDeg = 55.0f;                // ZoomLevelData::FieldOfView (+0x10)
    float opticalMagnification = 1.0f;              // 55.0 / opticalZoomFovDeg, clamped [2.0 .. 12.0]

    // Wave 12: Phase 1 载具全量席位分类、三维姿态、真实载具血量、1..4 槽位与人类可进席位掩码
    VehicleSeatArchetype seatArchetype = VehicleSeatArchetype::None;
    bool inVehicleDriver = false;
    bool inHoverAirshipPilot = false;
    bool inVehiclePassenger6DoF = false;
    bool inIndirectArtillery = false;
    bool airshipBombSlotActive = false;
    bool hasVehicleFullAttitude = false;
    DirectX::XMFLOAT4X4 mountBaseWorldMatrix = MakeIdentityFloat4x4();
    float vehicleHullPitchRad = 0.0f;
    float vehicleHullRollRad = 0.0f;
    bool hasVehicleHealth = false;
    float vehicleHealth = 100.0f;
    float vehicleMaxHealth = 100.0f;
    int32_t vehicleSlotCount = 0;
    int32_t currentEntryOrder = 0;
    int32_t humanEnterableSeatCount = 1;
    uint8_t humanEnterableSeatMask = 0x01;
    bool vehicleCanSelfRepair = false;
    VehicleOpticalSightShape vehicleOpticalSightShape = VehicleOpticalSightShape::None;
    float vehicleOpticalZoomFovDeg = 55.0f;
    char vehicleSlotLabels[4][12]{ {""}, {""}, {""}, {""} };
    bool isFull360RotatingTurret = false;

    // Wave 13: D4 固定翼飞机/空中 W1-W4 机身三维态、原版 3P 信鸽保护与 D5 骑兵 1P 马鞍态
    bool inFixedWingPilot = false;
    bool inFixedWingAirframe = false;
    bool isWarPigeon3P = false;
    bool aircraftBombSlotActive = false;
    bool isAircraftBellyBombCamActive = false;      // Wave 14: D4 固定翼腹部向下投弹镜相机 (#56) 激活态，供渲染侧计算精确机身离地偏移
    bool inCavalryRider = false;
    bool inCavalryMeleeWeapon = false;
    bool inCavalryLanceWeapon = false;
    bool inCavalryRifleWeapon = false;
    bool hasCavalryLiveHeadBone = false;
    bool overrideVehicleEyeWorldPos = false;
    bool hasBombSightEyeWorldPos = false;
    DirectX::XMFLOAT3 bombSightEyeWorldPos{ 0.0f, 0.0f, 0.0f };
    bool allowSeatRigSnapTurn = false;
    bool seatSnapTurnWrap360 = false;
    float seatSnapTurnMinYawRad = -DirectX::XM_PI;
    float seatSnapTurnMaxYawRad = DirectX::XM_PI;
    bool hasCavalryAimYaw = false;
    float cavalryAimYawRad = 0.0f;

    // Wave 13.2: 头显正下方实时物理地形高度探测（供卧倒/斜坡/弹坑防穿地硬托底）
    bool hasGroundHeightUnderHmd = false;
    float groundHeightUnderHmd = 0.0f;
};

struct WeaponBridgeDiagnostics {
    uintptr_t clientGameContextPtr = 0;
    uintptr_t clientPlayerManagerPtr = 0;
    uintptr_t localPlayerPtr = 0;
    uintptr_t localSoldierPtr = 0;
    uintptr_t healthComponentPtr = 0;
    uintptr_t weaponsComponentPtr = 0;
    uintptr_t activeWeaponPtr = 0;
    uintptr_t weaponFiringPtr = 0;
    uintptr_t weaponFiringDataPtr = 0;
    uintptr_t firingFunctionDataPtr = 0;
    uintptr_t soldierWeaponDataPtr = 0;
    uintptr_t aimingSimulationPtr = 0;
    uintptr_t aimingSimulationDataPtr = 0;
    uintptr_t ikComponentPtr = 0;
    uintptr_t physicsRayCasterPtr = 0;
    uintptr_t uiSettingsPtr = 0;
    uint8_t uiDrawEnableByte = 1;
    float health = 0.0f;
    float maxHealth = 0.0f;
    int32_t ammoInMag = 0;
    int32_t ammoReserve = 0;
    bool isOneHanded = false;
    CameraClassificationState camera{};
};

/**
 * 寒霜 3 (Battlefield 1 Build 3779779) 零代码补丁武器/士兵/HUD/相机桥接器。
 *
 * 严格约束：
 *   - 绝不修改 bf1.exe 任何 .link / .xcode / .rdata 字节；
 *   - 每帧通过 SEH 保护的 SafeReadMem + vtable[0] getType() TypeInfoData 校验重验证全部堆指针，
 *     彻底免疫《钢铁风暴》阵亡切人、读档与关卡切换期间的悬空指针崩溃（A10）；
 *   - OnSimulationOrRenderTick 运行于 TID_Client 主线程，GetLastState() 通过互斥锁提供给 TID_Dx 渲染线程消费。
 */
class FrostbiteWeaponBridge {
public:
    static FrostbiteWeaponBridge& Instance();

    FrostbiteWeaponBridge() = default;
    ~FrostbiteWeaponBridge();

    FrostbiteWeaponBridge(const FrostbiteWeaponBridge&) = delete;
    FrostbiteWeaponBridge& operator=(const FrostbiteWeaponBridge&) = delete;

    void Initialize();
    void Shutdown();

    // 每仿真/渲染 Tick 调用（TID_Client）：更新相机分类、士兵/武器状态、6DoF 姿态、弹道解耦、近墙射线与 HUD 开关
    void OnSimulationOrRenderTick(const WeaponBridgeInput& input, WeaponBridgeState& outState);

    // 线程安全读取最新一帧桥接状态快照（供 TID_Dx 的 VRHudOverlay 与 VRGamePresenter 消费）
    WeaponBridgeState GetLastState() const;

    // 通过实时校验后的 SelectiveHud ProfileOptionsManager 控制角落 HUD 可见性（keepMinimapVisible=true 供迫击炮单独恢复落点小地图数据源；hideAllNativeUi=true 供沉浸模式将 UISettings::DrawEnable 置 0）
    bool SetVanillaHudDrawEnable(bool enable, bool keepMinimapVisible = false, bool hideAllNativeUi = false);
    void RestoreVanillaHudDrawEnable();
    bool IsVanillaHudDrawEnabled() const;

    // Wave 2: 查询 BorderInputNode 原生输入钩子是否就绪，及线程安全排队原生离散脉冲（供 VRGamePresenter / 遥测 CLI 远程测试）
    bool IsNativeInputHookActive() const noexcept;
    void QueueNativeActionPulse(uint32_t actionMask, uint32_t pulseTicks = 4);

    // Wave 4.4: 进程内 IKeyboard::vt[3] 零补丁按键注入、XInput 单一炮塔控制权闸门与 8-Tick 切弹种看门狗
    bool IsInProcessKeyboardActive() const noexcept;
    void SetInProcessKeyHold(uint8_t idkScanCode, bool held) noexcept;
    void QueueInProcessKeyPulse(uint8_t idkScanCode, uint32_t minSimTicks = 4, float minDurationSeconds = 0.070f) noexcept;
    void ReleaseAllInProcessKeys() noexcept;
    void SetXInputTurretAuthorityActive(bool active) noexcept;
    void RequestMountedFireTypeSwitch() noexcept;

    // Wave 2.1: 供 FrostbiteGameRendererHook 在 Render / WorldRenderModule 提交 GPU 蒙皮前幂等刷新 Post-Ant 1P 骨骼覆写
    void RefreshPostAntSkeletonBeforeRender(bool forceBlocking = false) noexcept;

    // Wave 11.3: 逐眼渲染 Pass 级 1P 全前景（武器 + 双臂）隐藏开关：
    //   在开镜眼（单眼狙击镜或双眼潜望镜）渲染 Pass 前置 true，非开镜裸眼 Pass 前置 false，
    //   彻底消除第一人称枪身/水冷套筒/拉机柄近距离遮挡高倍开镜视野，同时保证裸眼 100% 正常显示 6DoF 武器与双手！
    void SetHideAll1pForegroundForCurrentPass(bool hide) noexcept;
    bool IsHideAll1pForegroundForCurrentPass() const noexcept;

    // Wave 3: 1P 深度骨架/蒙皮/子对象诊断转储 (供 VRTelemetryServer / bf1vr_probe.py 1p-dump 使用)
    std::string Capture1pDeepDumpJson();

    // 实时查询并分类当前活动寒霜 Camera（零代码补丁，基于 ClientCameraViewManager +0x208 与 getType() 继承链）
    static ActiveCameraKind ClassifyActiveCamera(CameraClassificationState* outDetails = nullptr);

    // 查询当前 Win32 硬件鼠标指针是否处于显示状态（主菜单、战局部署大地图、ESC 暂停菜单及配装页均为 true；实时 3D 战斗与过场为 false）
    static bool IsWin32MouseCursorVisible() noexcept;

    // Branch 3 纯函数：严格判定光标归属（仅当 OpenXR FOCUSED + BF1 窗口为前台 + 光标显示且落于 BF1 客户区内时才视为游戏内交互菜单）
    static constexpr bool EvaluateMenuCursorOwnership(
        bool xrFocused,
        bool isForegroundGameWindow,
        bool cursorShowing,
        bool cursorInsideClientArea) noexcept
    {
        return xrFocused && isForegroundGameWindow && cursorShowing && cursorInsideClientArea;
    }

    // Branch 3: 寒霜进程内归属光标判定（彻底杜绝 OpenXR VISIBLE 系统面板/桌面副屏失焦误判为游戏内 ESC 菜单引发分辨率死循环）
    static bool IsInGameInteractiveMenuCursorActive(HWND gameHwnd, bool xrFocused) noexcept;

    // 由 VRGamePresenter 原子同步主游戏窗口句柄与 OpenXR FOCUSED 状态供引擎主线程查询
    static void SetGameWindowAndXrFocus(HWND gameHwnd, bool xrFocused) noexcept;
    static HWND GetTrackedGameWindow() noexcept;
    static bool IsTrackedXrFocused() noexcept;

    // 读取 fb::RenderView::localTransform.y (+0x034) 实时士兵眼高（站 ~1.56m / 蹲 ~1.10m / 趴 ~0.40m）
    static float ReadLiveLocalEyeHeightMeters(uintptr_t renderViewVa, float fallbackMeters = 1.56f);

    static constexpr bool IsRealtime3DCamera(ActiveCameraKind kind) noexcept {
        return kind != ActiveCameraKind::NoneOrMenu;
    }

    static constexpr bool RequiresComfortVignette(ActiveCameraKind kind) noexcept {
        return kind == ActiveCameraKind::ForcedCutsceneOrDeath3D;
    }

    // 纯函数：按 Build 3779779 TypeInfoData RVA 精确分类活动相机
    // 铁律：前端主菜单哑相机基类 Camera (+0x3E2CF38) 与 TargetCamera (+0x3E2CFE0) 及未列明子类一律归为 NoneOrMenu，
    // 仅显式确认的关卡内实时 3D 相机子类允许进入真双目 DirectHMD 渲染！
    static constexpr ActiveCameraKind ClassifyCameraByInfoDataRva(uintptr_t infoDataRva) noexcept {
        switch (infoDataRva) {
        case 0x3EAF0A0: // VeniceFPSCamera
        case 0x3E23BB8: // FPSCamera
            return ActiveCameraKind::InfantryFirstPerson;

        case 0x3E29AB0: // VehicleCamera
        case 0x3E29D88: // StaticCamera
        case 0x3E23790: // ChaseCamera
        case 0x3EAEF50: // UavCamera
            return ActiveCameraKind::VehicleOrTurret3D;

        case 0x3EAF298: // AnimatedSoldierCamera
        case 0x3E239C0: // CameraTrackWithSceneCamera::CameraTrackCamera
        case 0x3E8C980: // ClientSoldierCameraTrack::SoldierCameraTrackCamera
            return ActiveCameraKind::ForcedCutsceneOrDeath3D;

        case 0x3E2CF38: // Camera (FrontEnd 主菜单哑基类相机)
        case 0x3E2CFE0: // TargetCamera
        default:
            return ActiveCameraKind::NoneOrMenu;
        }
    }

    // Wave 8 纯函数：区分多人部署大地图/未重生俯视 StaticCamera (NoneOrMenu -> CinemaFlat 激光指针可点选)
    // 与已坐入固定武器/炮塔/载具驾驶位的 StaticCamera (VehicleOrTurret3D -> 真双目 3D)！
    static constexpr ActiveCameraKind ClassifyStaticCameraWithSpawnContext(
        bool hasLiveVehicleOrEntryMount,
        bool hasLiveSoldierCallback) noexcept
    {
        return (hasLiveVehicleOrEntryMount || hasLiveSoldierCallback)
            ? ActiveCameraKind::VehicleOrTurret3D
            : ActiveCameraKind::NoneOrMenu;
    }

    // 菜单安全 UISettings::DrawEnable 策略（纯函数，供运行时与单元测试共用）：
    // 仅当 VR 激活 + (步兵第一人称存活 或 已接管的 Phase 1 固定武器/载具席位，含载具光学开镜态，杜绝 20 项平面 2D HUD 重影泄漏！)
    // + 未按 X 键查看 HUD + Win32 鼠标光标隐藏时，才隐藏原版全屏 2D HUD；
    // 主菜单、ESC 暂停菜单（光标可见）、大地图、过场/阵亡引言、以及未接管载具（如 D4/D5 Stub）一律保持/恢复原版 HUD！
    static constexpr bool ShouldHideVanillaHud(
        bool vrActive,
        ActiveCameraKind effectiveCamKind,
        bool hasAliveSoldier,
        bool allowVanillaHudPeek,
        bool isWin32CursorVisible,
        bool inMountedWeapon = false,
        bool /*mountedOpticalScopeActive*/ = false) noexcept
    {
        const bool infantryCombat =
            (effectiveCamKind == ActiveCameraKind::InfantryFirstPerson) && hasAliveSoldier;
        const bool vehicleControlledCombat =
            (effectiveCamKind == ActiveCameraKind::VehicleOrTurret3D) &&
            inMountedWeapon;
        return vrActive &&
               (infantryCombat || vehicleControlledCombat) &&
               !allowVanillaHudPeek &&
               !isWin32CursorVisible;
    }

    // 沉浸模式：仅在允许隐藏原生 HUD 的战斗态下，将 UISettings::DrawEnable 置 0 以彻底隐藏全部原生 UI（菜单/X键/过场/退出一律恢复）
    static constexpr bool ShouldSuppressAllNativeUi(
        bool vrActive,
        ActiveCameraKind effectiveCamKind,
        bool hasAliveSoldier,
        bool allowVanillaHudPeek,
        bool isWin32CursorVisible,
        bool inMountedWeapon = false,
        bool immersiveMode = false) noexcept
    {
        return immersiveMode && ShouldHideVanillaHud(
            vrActive,
            effectiveCamKind,
            hasAliveSoldier,
            allowVanillaHudPeek,
            isWin32CursorVisible,
            inMountedWeapon,
            false);
    }

    // F8 只读诊断快照（供 FrostbiteTypeProbe 调用）
    static bool CaptureReadOnlyDiagnostics(WeaponBridgeDiagnostics& outDiag);

    // =========================================================================
    // 纯数学辅助函数（无引擎内存依赖，供运行时与 tests/test_math.cpp 单元测试共用）
    // =========================================================================

    // 单/双手枪口零均值各向同性随机抖动与散布倍率：
    //   - 单手武器 (IsOneHanded) 或双手吸附握持护木时：零额外抖动，dispersionMultiplier = 1.0f（保持原版）；
    //   - 双手长枪单手握持时：dispersionMultiplier = 2.25f，开火时在半径 maxRadiusRad 的圆盘内做均匀零均值随机采样，
    //     E[pitch] = 0、E[yaw] = 0，绝不产生单向向上爬升！
    static inline BarrelJitterResult ComputeSingleHandedBarrelJitter(
        bool isOneHandedWeapon,
        bool isTwoHandedGripping,
        bool isFiring,
        float maxRadiusRad,
        uint32_t sampleIndex) noexcept
    {
        BarrelJitterResult res{};
        if (isOneHandedWeapon || isTwoHandedGripping) {
            res.dispersionMultiplier = 1.0f;
            res.appliedPenalty = false;
            return res;
        }

        res.dispersionMultiplier = 2.25f;
        if (!isFiring || !(maxRadiusRad > 0.0f)) {
            res.appliedPenalty = false;
            return res;
        }

        // SplitMix32 独立双路无偏哈希 -> 圆盘均匀各向同性零均值采样 (r = R*sqrt(u1), theta = 2*pi*u2)
        auto splitmix32 = [](uint32_t x) noexcept -> uint32_t {
            x += 0x9E3779B9u;
            x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
            x = (x ^ (x >> 13)) * 0xC2B2AE35u;
            return x ^ (x >> 16);
        };

        const uint32_t h1 = splitmix32(sampleIndex * 2u + 1u);
        const uint32_t h2 = splitmix32(sampleIndex * 2u + 2u);
        constexpr float kInv24 = 1.0f / 16777216.0f;
        const float u1 = static_cast<float>(h1 >> 8) * kInv24;
        const float u2 = static_cast<float>(h2 >> 8) * kInv24;

        const float radius = maxRadiusRad * std::sqrt(std::clamp(u1, 0.0f, 1.0f));
        const float theta = DirectX::XM_2PI * u2;

        res.pitchRad = radius * std::sin(theta);
        res.yawRad = radius * std::cos(theta);
        res.appliedPenalty = true;
        return res;
    }

    // 枪管碰墙弹性后缩距离计算（A08）：仅当射线命中距离 < barrelLengthMeters + clearance 时后缩
    static inline float ComputeBarrelWallPushback(
        float barrelLengthMeters,
        float wallHitDistanceMeters,
        bool hasWallHit,
        float clearanceMeters = 0.04f) noexcept
    {
        if (!hasWallHit || !(barrelLengthMeters > 0.0f) || !(wallHitDistanceMeters >= 0.0f)) {
            return 0.0f;
        }
        const float effectiveLen = barrelLengthMeters + (clearanceMeters > 0.0f ? clearanceMeters : 0.0f);
        if (wallHitDistanceMeters >= effectiveLen) {
            return 0.0f;
        }
        return std::clamp(effectiveLen - wallHitDistanceMeters, 0.0f, barrelLengthMeters);
    }

    // 头部探身入墙平滑渐黑遮罩（A11）：沿士兵胸口到 HMD 射线检测墙体，返回 [0.0 .. 1.0]
    static inline float ComputeHeadWallFadeAlpha(
        float chestToHmdDistMeters,
        float wallHitDistanceMeters,
        bool hasWallHit,
        float fadeStartMarginMeters = 0.14f,
        float fullBlackMarginMeters = 0.03f) noexcept
    {
        if (!hasWallHit || !(chestToHmdDistMeters > 1e-4f) || !(wallHitDistanceMeters >= 0.0f)) {
            return 0.0f;
        }
        const float startDist = (std::max)(0.0f, chestToHmdDistMeters - fadeStartMarginMeters);
        const float fullDist = (std::max)(0.0f, chestToHmdDistMeters - fullBlackMarginMeters);
        if (wallHitDistanceMeters >= chestToHmdDistMeters + fadeStartMarginMeters) {
            return 0.0f;
        }
        // 当墙体位于胸口到头显连线上，且距离头显小于 fadeStartMarginMeters（或已穿过墙面）时平滑渐黑
        const float signedClearance = wallHitDistanceMeters - chestToHmdDistMeters;
        if (signedClearance >= fadeStartMarginMeters) {
            return 0.0f;
        }
        if (signedClearance <= fullBlackMarginMeters) {
            return 1.0f;
        }
        (void)startDist;
        (void)fullDist;
        const float denom = fadeStartMarginMeters - fullBlackMarginMeters;
        if (denom <= 1e-5f) return 1.0f;
        const float t = (fadeStartMarginMeters - signedClearance) / denom;
        return std::clamp(t * t * (3.0f - 2.0f * t), 0.0f, 1.0f); // smoothstep
    }

    // 由右手主握把矩阵 + 左手护木世界位置构造双手协同武器基矩阵（右手系 -Z 为枪口前向，保留右手滚转）
    static inline DirectX::XMMATRIX ComputeTwoHandedWeaponMatrix(
        const DirectX::XMMATRIX& rightHandWorld,
        const DirectX::XMFLOAT3& leftGripWorldPos) noexcept
    {
        using namespace DirectX;
        const XMVECTOR rightPos = XMVectorSetW(rightHandWorld.r[3], 0.0f);
        const XMVECTOR leftPos = XMVectorSet(leftGripWorldPos.x, leftGripWorldPos.y, leftGripWorldPos.z, 0.0f);
        const XMVECTOR diff = XMVectorSubtract(leftPos, rightPos);
        const float distSq = XMVectorGetX(XMVector3LengthSq(diff));
        if (!(distSq > 1e-5f)) {
            return rightHandWorld;
        }

        const XMVECTOR forward = XMVector3Normalize(diff);
        const XMVECTOR back = XMVectorNegate(forward); // 寒霜/OpenXR 右手系：+Z = Back, -Z = Forward

        // 使用右手原 Up 作为滚转参考，避免直上直下奇点
        XMVECTOR refUp = XMVector3Normalize(XMVectorSetW(rightHandWorld.r[1], 0.0f));
        if (std::fabs(XMVectorGetX(XMVector3Dot(refUp, back))) > 0.985f) {
            refUp = XMVector3Normalize(XMVectorSetW(rightHandWorld.r[0], 0.0f));
        }

        const XMVECTOR rightAxis = XMVector3Normalize(XMVector3Cross(refUp, back));
        const XMVECTOR upAxis = XMVector3Normalize(XMVector3Cross(back, rightAxis));

        return XMMATRIX(
            XMVectorSetW(rightAxis, 0.0f),
            XMVectorSetW(upAxis, 0.0f),
            XMVectorSetW(back, 0.0f),
            XMVectorSetW(rightPos, 1.0f));
    }

    // Wave 2.3 纯数学函数：将 HMD 相对摇杆 (stickX=Right, stickY=Forward) 经精确 2D 点积投影到士兵原生本体水平轴
    //   desiredWorldXZ = stickX * hmdRightXZ + stickY * hmdFwdXZ
    //   outBodyRightX  = dot(desiredWorldXZ, bodyRightXZ)
    //   outBodyFwdY    = dot(desiredWorldXZ, bodyFwdXZ)
    // 零 atan2 符号歧义，确保任意 360° 转头 + Snap Turn 下推摇杆永远朝头显注视方向移动！
    static inline void TransformHmdStickToSoldierBody(
        float stickX,
        float stickY,
        const WeaponBridgeState& st,
        float& outBodyRightX,
        float& outBodyFwdY) noexcept
    {
        if (!st.hasBodyBasisXZ) {
            outBodyRightX = std::clamp(stickX, -1.0f, 1.0f);
            outBodyFwdY   = std::clamp(stickY, -1.0f, 1.0f);
            return;
        }
        const float worldX = stickX * st.hmdRightXZ.x + stickY * st.hmdFwdXZ.x;
        const float worldZ = stickX * st.hmdRightXZ.y + stickY * st.hmdFwdXZ.y;
        const float bodyX  = worldX * st.bodyRightXZ.x + worldZ * st.bodyRightXZ.y;
        const float bodyY  = worldX * st.bodyFwdXZ.x   + worldZ * st.bodyFwdXZ.y;
        outBodyRightX = std::clamp(bodyX, -1.0f, 1.0f);
        outBodyFwdY   = std::clamp(bodyY, -1.0f, 1.0f);
    }

    // Wave 2 纯数学函数：根据实时 HMD 世界矩阵（仅取水平偏航）计算左右虚拟肩关节世界坐标
    // 偏移量对齐人体工学：hmdPos + hmdHorizYaw * (±0.18m Right, -0.23m Up, +0.03m Back)
    static inline DirectX::XMFLOAT3 ComputeVirtualShoulderPos(
        const DirectX::XMFLOAT4X4& hmdWorldMatrix,
        bool isRightArm) noexcept
    {
        const float hmdX = hmdWorldMatrix._41;
        const float hmdY = hmdWorldMatrix._42;
        const float hmdZ = hmdWorldMatrix._43;

        // OpenXR / 寒霜相机矩阵：row2 = +Back (-Forward), row0 = +Right
        float backX = hmdWorldMatrix._31;
        float backZ = hmdWorldMatrix._33;
        float backLen = std::sqrt(backX * backX + backZ * backZ);
        if (backLen > 1e-4f) {
            backX /= backLen;
            backZ /= backLen;
        } else {
            backX = 0.0f;
            backZ = 1.0f;
        }
        // 右手系水平右向量：Right = cross(Up(0,1,0), Back(backX,0,backZ)) = (backZ, 0, -backX)
        const float rightX = backZ;
        const float rightZ = -backX;

        const float sideSign = isRightArm ? 1.0f : -1.0f;
        constexpr float kShoulderHalfWidth = 0.18f;
        constexpr float kShoulderDropY     = -0.23f;
        constexpr float kShoulderBackZ     = 0.03f;

        return DirectX::XMFLOAT3(
            hmdX + rightX * (sideSign * kShoulderHalfWidth) + backX * kShoulderBackZ,
            hmdY + kShoulderDropY,
            hmdZ + rightZ * (sideSign * kShoulderHalfWidth) + backZ * kShoulderBackZ);
    }

    // Wave 2 纯数学函数：解析双骨手臂 IK（肩 -> 肘 -> 腕，精确余弦定理 + 肘部极向量 + 最大臂展防奇点钳制）
    static inline TwoBoneArmIKResult SolveTwoBoneArmIK(
        const DirectX::XMFLOAT3& shoulderPos,
        const DirectX::XMFLOAT3& wristTargetPos,
        const DirectX::XMFLOAT3& elbowPoleDir,
        float upperArmLength,
        float forearmLength) noexcept
    {
        using namespace DirectX;
        TwoBoneArmIKResult res{};
        res.shoulderPos = shoulderPos;

        if (!(upperArmLength > 1e-4f) || !(forearmLength > 1e-4f) ||
            !std::isfinite(upperArmLength) || !std::isfinite(forearmLength))
        {
            return res;
        }

        const XMVECTOR s = XMLoadFloat3(&shoulderPos);
        const XMVECTOR t = XMLoadFloat3(&wristTargetPos);
        const XMVECTOR toTarget = XMVectorSubtract(t, s);
        const float dist = XMVectorGetX(XMVector3Length(toTarget));
        res.targetDistance = dist;

        const float minReach = std::fabs(upperArmLength - forearmLength) + 1e-3f;
        const float maxReach = (upperArmLength + forearmLength) * 0.999f;
        const float clampedD = std::clamp(dist, minReach, maxReach);
        res.clampedDistance = clampedD;
        res.reachedFullExtension = (dist >= maxReach);

        XMVECTOR aimDir = (dist > 1e-5f)
            ? XMVectorScale(toTarget, 1.0f / dist)
            : XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f);

        const XMVECTOR clampedWrist = XMVectorAdd(s, XMVectorScale(aimDir, clampedD));
        XMStoreFloat3(&res.wristPos, clampedWrist);

        // 余弦定理求上臂与肩-腕连线夹角 alpha
        const float l1 = upperArmLength;
        const float l2 = forearmLength;
        const float cosAlpha = std::clamp(
            (l1 * l1 + clampedD * clampedD - l2 * l2) / (2.0f * l1 * clampedD),
            -1.0f, 1.0f);
        const float sinAlpha = std::sqrt((std::max)(0.0f, 1.0f - cosAlpha * cosAlpha));

        // 将肘部极向量正交投影到垂直于 aimDir 的平面上
        XMVECTOR pole = XMLoadFloat3(&elbowPoleDir);
        const float poleDot = XMVectorGetX(XMVector3Dot(pole, aimDir));
        XMVECTOR bendDir = XMVectorSubtract(pole, XMVectorScale(aimDir, poleDot));
        float bendLenSq = XMVectorGetX(XMVector3LengthSq(bendDir));
        if (!(bendLenSq > 1e-6f)) {
            XMVECTOR fallback = (std::fabs(XMVectorGetY(aimDir)) < 0.9f)
                ? XMVectorSet(0.0f, -1.0f, 0.0f, 0.0f)
                : XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
            bendDir = XMVectorSubtract(fallback, XMVectorScale(aimDir, XMVectorGetX(XMVector3Dot(fallback, aimDir))));
            bendLenSq = XMVectorGetX(XMVector3LengthSq(bendDir));
        }
        bendDir = XMVectorScale(bendDir, 1.0f / std::sqrt((std::max)(bendLenSq, 1e-8f)));

        const XMVECTOR elbow = XMVectorAdd(
            s,
            XMVectorAdd(
                XMVectorScale(aimDir, l1 * cosAlpha),
                XMVectorScale(bendDir, l1 * sinAlpha)));
        XMStoreFloat3(&res.elbowPos, elbow);

        const XMVECTOR uDir = XMVector3Normalize(XMVectorSubtract(elbow, s));
        const XMVECTOR fDir = XMVector3Normalize(XMVectorSubtract(clampedWrist, elbow));
        XMStoreFloat3(&res.upperArmDir, uDir);
        XMStoreFloat3(&res.forearmDir, fDir);
        res.valid = true;
        return res;
    }

    // Wave 3.2 纯数学函数：识别纯单手手枪（兼容 M1911 等 IsOneHanded==0 但 AnimBaseSet==1 (wabsPstl) 的副武器）
    static constexpr bool IsPureOneHandedWeapon(bool swdIsOneHanded, int32_t animBaseSet) noexcept {
        return swdIsOneHanded || (animBaseSet == 1 /*wabsPstl*/);
    }

    // Wave 3.2 纯数学函数：武器锁定手臂肩部前伸（Shoulder Protraction），
    // 当目标腕部距离超出 0.995*(L1+L2) 时沿肩->腕连线前移虚拟肩，保证 SolveTwoBoneArmIK 腕部误差 < 0.01mm 绝不脱枪！
    static inline DirectX::XMFLOAT3 ComputeProtractedShoulderPos(
        const DirectX::XMFLOAT3& shoulderPos,
        const DirectX::XMFLOAT3& wristTargetPos,
        float upperArmLength,
        float forearmLength,
        float maxReachRatio = 0.995f) noexcept
    {
        if (!(upperArmLength > 1e-4f) || !(forearmLength > 1e-4f)) return shoulderPos;
        const float dx = wristTargetPos.x - shoulderPos.x;
        const float dy = wristTargetPos.y - shoulderPos.y;
        const float dz = wristTargetPos.z - shoulderPos.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float maxReach = maxReachRatio * (upperArmLength + forearmLength);
        if (!(dist > maxReach) || !(dist > 1e-4f)) {
            return shoulderPos;
        }
        const float shift = dist - maxReach;
        const float invD = 1.0f / dist;
        return DirectX::XMFLOAT3(
            shoulderPos.x + dx * invD * shift,
            shoulderPos.y + dy * invD * shift,
            shoulderPos.z + dz * invD * shift);
    }

    // Wave 3.2 纯数学函数：将行向量 4x4 蒙皮矩阵 S = InvModelPose[i] * BoneRel[i] 打包为寒霜 48B 转置 3x4 GPU 蒙皮矩阵
    //   实机 PID 5960 验证 ant1_1A0+0x48 (FillArmsMeshCmd +0x606CE00 1P 手臂调色板) 误差 == 0.000000！
    static inline void PackTransposedSkin48(const DirectX::XMFLOAT4X4& skinMatRowMajor, float out12[12]) noexcept {
        out12[0]  = skinMatRowMajor._11; out12[1]  = skinMatRowMajor._21; out12[2]  = skinMatRowMajor._31; out12[3]  = skinMatRowMajor._41;
        out12[4]  = skinMatRowMajor._12; out12[5]  = skinMatRowMajor._22; out12[6]  = skinMatRowMajor._32; out12[7]  = skinMatRowMajor._42;
        out12[8]  = skinMatRowMajor._13; out12[9]  = skinMatRowMajor._23; out12[10] = skinMatRowMajor._33; out12[11] = skinMatRowMajor._43;
    }

    // Wave 3.4 纯数学常量与辅助函数：1P 躯干/骨盆/下肢/全身体感知微缩放隐藏（正非奇异 det = 8e-9 > 0，严禁 0.0f 退化矩阵！）
    static constexpr float kTorsoHideMicroScale = 0.002f;
    static constexpr float kMinSkin48Scale      = 0.0005f;
    static constexpr float kNativeZeroScaleEps  = 1.0e-4f;

    // 区分引擎原生零缩放隐藏骨 (如 WepRootOffset(6)/HeadProp(77), w == 0.0f) 与 Wave 3.4 非奇异微缩躯干骨 (w == 0.002f)
    static constexpr bool IsNativeZeroScaleBone(float w) noexcept {
        return (w <= kNativeZeroScaleEps);
    }

    // 将 QuatTransform.w 安全钳位至合法正缩放区间 [kMinSkin48Scale, 4.0f] 供 m_48 (Skin48) 写入
    static constexpr float ClampSkin48Scale(float w) noexcept {
        return (w > kNativeZeroScaleEps)
            ? ((w < kMinSkin48Scale) ? kMinSkin48Scale : ((w > 4.0f) ? 4.0f : w))
            : 1.0f;
    }

    // Wave 3.4 纯数学函数：构造含正非奇异微缩放的 48B 转置 3x4 GPU 蒙皮矩阵 S = InvModelPose * (Scale(s) * Rot(q) * Trans(relPos))
    static inline void BuildScaledSkin48(
        const DirectX::XMFLOAT4X4& invModelPoseRowMajor,
        const DirectX::XMFLOAT4& quatRot,
        const DirectX::XMFLOAT3& relPosFromChunk,
        float scale,
        float out12[12]) noexcept
    {
        using namespace DirectX;
        const float scVal = ClampSkin48Scale(std::isfinite(scale) ? scale : 1.0f);
        XMMATRIX boneRelM = XMMatrixRotationQuaternion(XMQuaternionNormalize(XMLoadFloat4(&quatRot)));
        if (std::fabs(scVal - 1.0f) > 1e-4f) {
            boneRelM.r[0] = XMVectorScale(boneRelM.r[0], scVal);
            boneRelM.r[1] = XMVectorScale(boneRelM.r[1], scVal);
            boneRelM.r[2] = XMVectorScale(boneRelM.r[2], scVal);
        }
        boneRelM.r[3] = XMVectorSet(relPosFromChunk.x, relPosFromChunk.y, relPosFromChunk.z, 1.0f);

        XMMATRIX invM = XMLoadFloat4x4(&invModelPoseRowMajor);
        invM.r[0] = XMVectorSetW(invM.r[0], 0.0f);
        invM.r[1] = XMVectorSetW(invM.r[1], 0.0f);
        invM.r[2] = XMVectorSetW(invM.r[2], 0.0f);
        invM.r[3] = XMVectorSetW(invM.r[3], 1.0f);

        const XMMATRIX skinM = XMMatrixMultiply(invM, boneRelM);
        XMFLOAT4X4 sMat{};
        XMStoreFloat4x4(&sMat, skinM);
        PackTransposedSkin48(sMat, out12);
    }

    // =========================================================================
    // Wave 4 纯数学与分类辅助函数（固定武器 & 载具非驾驶炮手位，无引擎内存依赖）
    // =========================================================================

    // 判断固定武器/炮手位是否自带原生光学瞄具/潜望镜（维克斯/马克沁机械开放照门 Mesh==0 && Mask==0 && FadeToBlack==0 -> false）
    static constexpr bool ClassifyMountedWeaponOpticalScope(
        uintptr_t altViewMeshPtr,
        uintptr_t altViewMaskBlueprintPtr,
        bool altViewFadeToBlack,
        bool altViewLockMeshToRenderView) noexcept
    {
        return (altViewMeshPtr != 0) ||
               (altViewMaskBlueprintPtr != 0) ||
               altViewFadeToBlack ||
               altViewLockMeshToRenderView;
    }

    // 自动区分无阻尼快枪（维克斯/马克沁/AA/副机枪 -> false，走手柄指向）与阻尼重炮（FK96野战炮/重型炮塔 -> true，走右摇杆）
    static constexpr bool ClassifyMountedWeaponDamped(
        bool hasDampedRotationBody,
        float rateOfFireRpm,
        int32_t magCapacity,
        bool nameIndicatesHeavyCannon) noexcept
    {
        if (hasDampedRotationBody || nameIndicatesHeavyCannon) {
            return true;
        }
        // 低射速火炮/单发装填重炮（< 90 RPM 且非无限弹链快射机枪）归为阻尼重炮
        if (rateOfFireRpm > 0.1f && rateOfFireRpm < 90.0f) {
            return true;
        }
        if (magCapacity == 1) {
            return true;
        }
        return false;
    }

    // 将期望世界前向单位向量投影到炮座基底 (ClientAimEntity::m_baseTransform: row0=+Left, row1=+Up, row2=+Fwd)，
    // 计算并钳位至炮座原生方向/俯仰射界 [minYaw, maxYaw] x [minPitch, maxPitch]（弧度，+yaw=左转CCW, +pitch=仰角）
    static inline bool ComputeMountedTurretTargetYawPitch(
        const DirectX::XMFLOAT4X4& mountBaseFbMat,
        const DirectX::XMFLOAT3& desiredWorldFwd,
        float minYawRad,
        float maxYawRad,
        float minPitchRad,
        float maxPitchRad,
        float& outLocalYawRad,
        float& outLocalPitchRad) noexcept
    {
        const float dLen = std::sqrt(
            desiredWorldFwd.x * desiredWorldFwd.x +
            desiredWorldFwd.y * desiredWorldFwd.y +
            desiredWorldFwd.z * desiredWorldFwd.z);
        if (!std::isfinite(dLen) || dLen < 1e-4f) {
            return false;
        }
        const float dx = desiredWorldFwd.x / dLen;
        const float dy = desiredWorldFwd.y / dLen;
        const float dz = desiredWorldFwd.z / dLen;

        const float localLeft = dx * mountBaseFbMat._11 + dy * mountBaseFbMat._12 + dz * mountBaseFbMat._13;
        const float localUp   = dx * mountBaseFbMat._21 + dy * mountBaseFbMat._22 + dz * mountBaseFbMat._23;
        const float localFwd  = dx * mountBaseFbMat._31 + dy * mountBaseFbMat._32 + dz * mountBaseFbMat._33;
        if (!std::isfinite(localLeft) || !std::isfinite(localUp) || !std::isfinite(localFwd)) {
            return false;
        }

        const float rawYaw   = std::atan2(localLeft, localFwd);
        const float rawPitch = std::asin(std::clamp(localUp, -0.995f, 0.995f));
        outLocalYawRad   = std::clamp(rawYaw,   minYawRad,   maxYawRad);
        outLocalPitchRad = std::clamp(rawPitch, minPitchRad, maxPitchRad);
        return true;
    }

    // 阻尼重炮（野战炮/重型炮塔）右摇杆限速角积分（+stickX 右转降低 localYaw，+stickY 上推增加 localPitch）
    static inline void IntegrateDampedTurretAngles(
        float curYawRad,
        float curPitchRad,
        float stickX,
        float stickY,
        float dtSeconds,
        float maxYawRateRadPerSec,
        float maxPitchRateRadPerSec,
        float minYawRad,
        float maxYawRad,
        float minPitchRad,
        float maxPitchRad,
        float& outYawRad,
        float& outPitchRad) noexcept
    {
        const float dt = std::clamp(dtSeconds, 0.0f, 0.1f);
        const float sx = std::clamp(stickX, -1.0f, 1.0f);
        const float sy = std::clamp(stickY, -1.0f, 1.0f);
        const float nextYaw   = curYawRad   - sx * maxYawRateRadPerSec   * dt;
        const float nextPitch = curPitchRad + sy * maxPitchRateRadPerSec * dt;
        outYawRad   = std::clamp(nextYaw,   minYawRad,   maxYawRad);
        outPitchRad = std::clamp(nextPitch, minPitchRad, maxPitchRad);
    }

    // 由炮座基底 (row0=+Left, row1=+Up, row2=+Fwd) 与钳位后的炮座局部 (localYawRad, localPitchRad)
    // 重建标准寒霜正交发射矩阵 ClientWeapon::m_shootSpace (row0=+Left, row1=+Up, row2=+Fwd, row3=muzzlePivotWorld)
    static inline DirectX::XMFLOAT4X4 ComposeMountedShootSpaceFromAngles(
        const DirectX::XMFLOAT4X4& mountBaseFbMat,
        const DirectX::XMFLOAT3& muzzlePivotWorld,
        float localYawRad,
        float localPitchRad) noexcept
    {
        using namespace DirectX;
        const XMVECTOR bLeft = XMVector3Normalize(XMVectorSet(mountBaseFbMat._11, mountBaseFbMat._12, mountBaseFbMat._13, 0.0f));
        const XMVECTOR bUp   = XMVector3Normalize(XMVectorSet(mountBaseFbMat._21, mountBaseFbMat._22, mountBaseFbMat._23, 0.0f));
        const XMVECTOR bFwd  = XMVector3Normalize(XMVectorSet(mountBaseFbMat._31, mountBaseFbMat._32, mountBaseFbMat._33, 0.0f));

        const float cy = std::cos(localYawRad);
        const float sy = std::sin(localYawRad);
        const float cp = std::cos(localPitchRad);
        const float sp = std::sin(localPitchRad);

        // 先绕 bUp 偏航，再绕新左轴俯仰
        const XMVECTOR horizFwd  = XMVectorAdd(XMVectorScale(bFwd, cy),  XMVectorScale(bLeft, sy));
        const XMVECTOR aimLeft   = XMVector3Normalize(XMVectorSubtract(XMVectorScale(bLeft, cy), XMVectorScale(bFwd, sy)));
        const XMVECTOR aimFwd    = XMVector3Normalize(XMVectorAdd(XMVectorScale(horizFwd, cp), XMVectorScale(bUp, sp)));
        const XMVECTOR aimUp     = XMVector3Normalize(XMVector3Cross(aimFwd, aimLeft));

        XMFLOAT3 lF{}, uF{}, fF{};
        XMStoreFloat3(&lF, aimLeft);
        XMStoreFloat3(&uF, aimUp);
        XMStoreFloat3(&fF, aimFwd);

        DirectX::XMFLOAT4X4 out{};
        out._11 = lF.x; out._12 = lF.y; out._13 = lF.z; out._14 = 0.0f;
        out._21 = uF.x; out._22 = uF.y; out._23 = uF.z; out._24 = 0.0f;
        out._31 = fF.x; out._32 = fF.y; out._33 = fF.z; out._34 = 0.0f;
        out._41 = muzzlePivotWorld.x;
        out._42 = muzzlePivotWorld.y;
        out._43 = muzzlePivotWorld.z;
        out._44 = 0.0f;
        return out;
    }

    // 计算固定武器/炮手位照门/炮尾侧方 3D 浮动过热条/弹药锚点世界坐标 (shootSpaceFbMat: row0=+Left, row1=+Up, row2=+Fwd)
    static inline DirectX::XMFLOAT3 ComputeMountedSightAnchorPos(
        const DirectX::XMFLOAT4X4& shootSpaceFbMat,
        float sideRightOffsetMeters = 0.16f,
        float upOffsetMeters = 0.06f,
        float backOffsetMeters = 0.12f) noexcept
    {
        // +Right = -row0, +Up = +row1, +Back = -row2
        return DirectX::XMFLOAT3(
            shootSpaceFbMat._41 - shootSpaceFbMat._11 * sideRightOffsetMeters + shootSpaceFbMat._21 * upOffsetMeters - shootSpaceFbMat._31 * backOffsetMeters,
            shootSpaceFbMat._42 - shootSpaceFbMat._12 * sideRightOffsetMeters + shootSpaceFbMat._22 * upOffsetMeters - shootSpaceFbMat._32 * backOffsetMeters,
            shootSpaceFbMat._43 - shootSpaceFbMat._13 * sideRightOffsetMeters + shootSpaceFbMat._23 * upOffsetMeters - shootSpaceFbMat._33 * backOffsetMeters);
    }

    // Wave 4.1 活体实锤 (PID 28892): 将期望世界前向向量投影至 ClientAimEntity::m_baseTransform (+0x100)，
    // 严格对齐寒霜 ClientSoldierAimingSimulation (+0x30 m_yaw / +0x34 m_pitch) 实机符号约定：
    //   - simYaw   = -atan2(localLeft, localFwd)  （+yaw = 向右转 CW, -yaw = 向左转 CCW，PID 28892 实测 4 位小数完全吻合）
    //   - simPitch = +asin(clamp(localUp, -0.995, +0.995)) （+pitch = 上仰, -pitch = 下俯）
    static inline bool ComputeClientAimEntityLocalYawPitch(
        const DirectX::XMFLOAT4X4& mountBaseFbMat,
        const DirectX::XMFLOAT3& desiredWorldFwd,
        float minYawRad,
        float maxYawRad,
        float minPitchRad,
        float maxPitchRad,
        float& outSimYawRad,
        float& outSimPitchRad) noexcept
    {
        const float dLen = std::sqrt(
            desiredWorldFwd.x * desiredWorldFwd.x +
            desiredWorldFwd.y * desiredWorldFwd.y +
            desiredWorldFwd.z * desiredWorldFwd.z);
        if (!std::isfinite(dLen) || dLen < 1e-4f) {
            return false;
        }
        const float dx = desiredWorldFwd.x / dLen;
        const float dy = desiredWorldFwd.y / dLen;
        const float dz = desiredWorldFwd.z / dLen;

        const float localLeft = dx * mountBaseFbMat._11 + dy * mountBaseFbMat._12 + dz * mountBaseFbMat._13;
        const float localUp   = dx * mountBaseFbMat._21 + dy * mountBaseFbMat._22 + dz * mountBaseFbMat._23;
        const float localFwd  = dx * mountBaseFbMat._31 + dy * mountBaseFbMat._32 + dz * mountBaseFbMat._33;
        if (!std::isfinite(localLeft) || !std::isfinite(localUp) || !std::isfinite(localFwd)) {
            return false;
        }

        const float rawSimYaw   = -std::atan2(localLeft, localFwd);
        const float rawSimPitch =  std::asin(std::clamp(localUp, -0.995f, 0.995f));
        outSimYawRad   = std::clamp(rawSimYaw,   minYawRad,   maxYawRad);
        outSimPitchRad = std::clamp(rawSimPitch, minPitchRad, maxPitchRad);
        return true;
    }

    // Wave 4.2 纯数学函数：将任意弧度角（含寒霜 [0, 2π) 偏航角如 5.235988 rad = -60°）无损归一化至 (-π, +π]
    static inline float WrapAngleSignedPi(float angleRad) noexcept {
        if (!std::isfinite(angleRad)) return 0.0f;
        float a = std::fmod(angleRad, DirectX::XM_2PI);
        if (a >  DirectX::XM_PI) a -= DirectX::XM_2PI;
        if (a <= -DirectX::XM_PI) a += DirectX::XM_2PI;
        return a;
    }

    // Wave 4.1 / 4.2 活体实锤零阻尼闭环伺服：将 (curSimYaw/Pitch -> targetSimYaw/Pitch) 误差换算为
    // RawInputMouseDevice (+0xB0 deltaX, +0xB4 deltaY) 整数增量，驱动 Client + 本地 Server 炮塔 1:1 瞬时同步！
    //   - Wave 4.2 核心修复 (PID 57744 实锤):
    //       1) 先将 curSimYawRad 与 targetSimYawRad 统一归一化至 (-π, +π] (解决寒霜 [0, 2π) 负角 5.236 rad 锁死最左侧 bug!)；
    //       2) 仅 wrapYaw360==true 时才对 errYaw 做跨 ±π 最短弧绕回，受限三脚架绝不穿越后方 180° 死区，跨越 0° 零跳变；
    //       3) 基于实机反汇编解析缩放 (IMouse+0x18 * 0.1 * ZoomLevel[0]=0.4 -> countsPerRad = 25.0 / sens * onlineScale) +
    //          无阻尼单帧无差拍比例增益 propGain = 1.0f + 上限 3200 counts/tick，实现常态 100% 零阻尼 1:1 瞬时跟随！
    static constexpr float kMinMountedOnlineCountsScale = 0.10f;
    static constexpr float kMaxMountedOnlineCountsScale = 6.00f;

    // Wave 14 纯数学函数：有界 [0.35x, 6.00x] 炮塔/支架机枪在线闭环 countsPerRad 比例自整定
    //   - 自动补偿各载具席位不同的 VehicleMouseSensitivity / Turret 缩放系数（解决旧 1.55x 天花板导致空战/坦克副手支架机枪跟手迟滞！）；
    //   - 仅当 |prevDx| >= 6 且实际转角与预期同向且 >= 12% 预期转角时更新，防止顶到机械止挡时风偏拉满。
    static inline float UpdateMountedOnlineCountsScale(
        float curScale,
        int32_t prevDx,
        float prevMouseSens,
        float actualDeltaYawRad) noexcept
    {
        float safeScale = std::clamp(
            std::isfinite(curScale) ? curScale : 1.0f,
            kMinMountedOnlineCountsScale,
            kMaxMountedOnlineCountsScale);
        if (std::abs(prevDx) < 6 || !std::isfinite(actualDeltaYawRad)) {
            return safeScale;
        }
        const float safeSens = std::clamp(
            std::isfinite(prevMouseSens) ? prevMouseSens : 0.07f, 0.01f, 2.0f);
        const float expectedDeltaYaw = static_cast<float>(prevDx) * (safeSens / 25.0f);
        if (actualDeltaYawRad * expectedDeltaYaw > 0.0f &&
            std::fabs(actualDeltaYawRad) >= 0.12f * std::fabs(expectedDeltaYaw))
        {
            const float measured = std::clamp(
                expectedDeltaYaw / actualDeltaYawRad,
                kMinMountedOnlineCountsScale,
                kMaxMountedOnlineCountsScale);
            safeScale = std::clamp(
                safeScale * 0.60f + measured * 0.40f,
                kMinMountedOnlineCountsScale,
                kMaxMountedOnlineCountsScale);
        }
        return safeScale;
    }

    static inline void ComputeMountedTurretServoMouseDelta(
        float curSimYawRad,
        float curSimPitchRad,
        float targetSimYawRad,
        float targetSimPitchRad,
        float mouseSensitivity,
        float& inOutFracX,
        float& inOutFracY,
        int32_t& outDeltaX,
        int32_t& outDeltaY,
        bool wrapYaw360 = false,
        float onlineCountsScale = 1.0f) noexcept
    {
        outDeltaX = 0;
        outDeltaY = 0;
        if (!std::isfinite(curSimYawRad) || !std::isfinite(curSimPitchRad) ||
            !std::isfinite(targetSimYawRad) || !std::isfinite(targetSimPitchRad))
        {
            inOutFracX = 0.0f;
            inOutFracY = 0.0f;
            return;
        }

        const float curYawSigned    = WrapAngleSignedPi(curSimYawRad);
        const float targetYawSigned = WrapAngleSignedPi(targetSimYawRad);
        float errYaw = targetYawSigned - curYawSigned;
        if (wrapYaw360) {
            errYaw = WrapAngleSignedPi(errYaw);
        }
        const float errPitch = targetSimPitchRad - curSimPitchRad;

        constexpr float kDeadzoneRad   = 0.0012f; // ~0.069° 防微振死区
        constexpr float kPropGain      = 1.0f;    // Wave 4.2: 100% 零阻尼单帧无差拍 1:1 跟随
        constexpr float kMaxCountsStep = 3200.0f;
        const float sens = std::clamp(std::isfinite(mouseSensitivity) ? mouseSensitivity : 0.07f, 0.01f, 2.0f);
        const float scaleMult = std::clamp(
            std::isfinite(onlineCountsScale) ? onlineCountsScale : 1.0f,
            kMinMountedOnlineCountsScale,
            kMaxMountedOnlineCountsScale);
        const float countsPerRad = (25.0f / sens) * scaleMult; // sens=0.07 时 357.14 * scaleMult counts/rad

        if (std::fabs(errYaw) <= kDeadzoneRad) {
            inOutFracX = 0.0f;
        } else {
            const float rawDx = std::clamp(+errYaw * kPropGain * countsPerRad, -kMaxCountsStep, kMaxCountsStep);
            const float totalX = inOutFracX + rawDx;
            const int32_t intX = static_cast<int32_t>(std::trunc(totalX));
            outDeltaX = intX;
            inOutFracX = std::clamp(totalX - static_cast<float>(intX), -0.99f, 0.99f);
        }

        if (std::fabs(errPitch) <= kDeadzoneRad) {
            inOutFracY = 0.0f;
        } else {
            const float rawDy = std::clamp(-errPitch * kPropGain * countsPerRad, -kMaxCountsStep, kMaxCountsStep);
            const float totalY = inOutFracY + rawDy;
            const int32_t intY = static_cast<int32_t>(std::trunc(totalY));
            outDeltaY = intY;
            inOutFracY = std::clamp(totalY - static_cast<float>(intY), -0.99f, 0.99f);
        }
    }

    // Wave 17 纯数学函数：步兵原生 IMouse::vt[3] -> EntryInputState 闭环俯仰轴极性自检测（自动适配“反转垂直视角”）
    static inline bool EvaluateInfantryMousePitchPolarityFlip(
        int32_t prevDy,
        float /*prevMouseSens*/,
        float /*onlineScale*/,
        float actualDeltaPitchRad,
        bool currentInvertMouseY,
        uint32_t& inOutMismatchStreak,
        uint32_t requiredStreak = 3u) noexcept
    {
        if (std::abs(prevDy) < 8 || !std::isfinite(actualDeltaPitchRad) || std::fabs(actualDeltaPitchRad) < 0.008f) {
            return false;
        }
        const float expectedPitchSign = currentInvertMouseY
            ? static_cast<float>(prevDy)
            : -static_cast<float>(prevDy);
        if (actualDeltaPitchRad * expectedPitchSign < 0.0f) {
            ++inOutMismatchStreak;
            if (inOutMismatchStreak >= (std::max)(1u, requiredStreak)) {
                inOutMismatchStreak = 0u;
                return true;
            }
            return false;
        }
        inOutMismatchStreak = 0u;
        return false;
    }

    // Wave 17 纯数学函数：步兵（含抛物线手雷/十字弓/反坦克雷与胸口投雷）原生 IMouse::vt[3] -> EntryInputState 闭环伺服
    //   - 让同进程 ClientSoldierEntity 与本地 ServerSoldierEntity 经由原版 EntryInputState 100% 同步真实俯仰/偏航，
    //     彻底根治“只改客户端内存导致抛物线武器半空被服务端 0° 俯仰硬拽回水平同一落点”的权威撕裂！
    static inline void ComputeInfantryAimServoMouseDelta(
        float curSimYawRad,
        float curSimPitchRad,
        float targetSimYawRad,
        float targetSimPitchRad,
        float mouseSensitivity,
        float onlineCountsScale,
        bool invertMouseY,
        float& inOutFracX,
        float& inOutFracY,
        int32_t& outDeltaX,
        int32_t& outDeltaY) noexcept
    {
        outDeltaX = 0;
        outDeltaY = 0;
        if (!std::isfinite(curSimYawRad) || !std::isfinite(curSimPitchRad) ||
            !std::isfinite(targetSimYawRad) || !std::isfinite(targetSimPitchRad))
        {
            inOutFracX = 0.0f;
            inOutFracY = 0.0f;
            return;
        }

        const float errYaw = WrapAngleSignedPi(targetSimYawRad - curSimYawRad);
        const float clampedTargetPitch = std::clamp(targetSimPitchRad, -1.48f, 1.48f);
        const float errPitch = clampedTargetPitch - curSimPitchRad;

        constexpr float kDeadzoneRad   = 0.0012f;
        constexpr float kPropGain      = 1.0f;
        constexpr float kMaxCountsStep = 3200.0f;
        const float sens = std::clamp(std::isfinite(mouseSensitivity) ? mouseSensitivity : 0.07f, 0.01f, 2.0f);
        const float scaleMult = std::clamp(
            std::isfinite(onlineCountsScale) ? onlineCountsScale : 0.40f,
            kMinMountedOnlineCountsScale,
            kMaxMountedOnlineCountsScale);
        const float countsPerRad = (25.0f / sens) * scaleMult;

        if (std::fabs(errYaw) <= kDeadzoneRad) {
            inOutFracX = 0.0f;
        } else {
            const float rawDx = std::clamp(+errYaw * kPropGain * countsPerRad, -kMaxCountsStep, kMaxCountsStep);
            const float totalX = inOutFracX + rawDx;
            const int32_t intX = static_cast<int32_t>(std::trunc(totalX));
            outDeltaX = intX;
            inOutFracX = std::clamp(totalX - static_cast<float>(intX), -0.99f, 0.99f);
        }

        if (std::fabs(errPitch) <= kDeadzoneRad) {
            inOutFracY = 0.0f;
        } else {
            const float signedErrPitch = invertMouseY ? +errPitch : -errPitch;
            const float rawDy = std::clamp(signedErrPitch * kPropGain * countsPerRad, -kMaxCountsStep, kMaxCountsStep);
            const float totalY = inOutFracY + rawDy;
            const int32_t intY = static_cast<int32_t>(std::trunc(totalY));
            outDeltaY = intY;
            inOutFracY = std::clamp(totalY - static_cast<float>(intY), -0.99f, 0.99f);
        }
    }

    // Wave 4.2 纯数学函数：固定机枪并排双握把（Spade-Grip）2H 瞄准方向计算
    //   - 严禁使用步枪前后托 rightPos->leftPos 向量（并排握持维克斯双握把时会突变 90° 向左）！
    //   - 算法：取左右手手柄前向单位向量平均 normalize(fwdR + fwdL)，并叠加双手横杆相对推拉偏航增量
    //     (curBarYaw - latchedBarYaw) * pushPullWeight（按住 Left Grip 首帧锁存 latchedBarYaw，实现零跳变无缝切入，
    //     左推右拉横杆即可像真实维克斯/马克沁双握把一样顺滑转枪！）。
    static inline DirectX::XMFLOAT3 ComputeMountedSpadeGripAimDirection(
        const DirectX::XMFLOAT4X4& rightHandWorldMat,
        const DirectX::XMFLOAT4X4& leftHandWorldMat,
        bool& inOutHasLatchedBarYaw,
        float& inOutLatchedBarYawRad,
        float pushPullWeight = 0.50f) noexcept
    {
        auto norm3 = [](float x, float y, float z, DirectX::XMFLOAT3 fallback) noexcept -> DirectX::XMFLOAT3 {
            const float len = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(len) || len < 1e-4f) return fallback;
            return DirectX::XMFLOAT3(x / len, y / len, z / len);
        };

        // OpenXR 矩阵 row2 = Back = -Forward
        const DirectX::XMFLOAT3 fwdR = norm3(-rightHandWorldMat._31, -rightHandWorldMat._32, -rightHandWorldMat._33, { 0.0f, 0.0f, -1.0f });
        const DirectX::XMFLOAT3 fwdL = norm3(-leftHandWorldMat._31,  -leftHandWorldMat._32,  -leftHandWorldMat._33,  fwdR);
        DirectX::XMFLOAT3 avgFwd = norm3(fwdR.x + fwdL.x, fwdR.y + fwdL.y, fwdR.z + fwdL.z, fwdR);

        // 计算双手横杆水平法向偏航（左手->右手连线顺时针转 90° 即横杆朝向）
        const float spanX = rightHandWorldMat._41 - leftHandWorldMat._41;
        const float spanZ = rightHandWorldMat._43 - leftHandWorldMat._43;
        const float spanLen = std::sqrt(spanX * spanX + spanZ * spanZ);
        if (std::isfinite(spanLen) && spanLen >= 0.08f) {
            // 右手系 +Y 朝上：span=(+1,0) 时横杆前向 barFwdXZ = (spanZ, -spanX) = (0, -1)
            const float barFwdX =  spanZ / spanLen;
            const float barFwdZ = -spanX / spanLen;
            const float barYaw  = std::atan2(barFwdX, -barFwdZ);
            if (!inOutHasLatchedBarYaw) {
                inOutLatchedBarYawRad = barYaw;
                inOutHasLatchedBarYaw = true;
            } else if (pushPullWeight > 1e-4f) {
                const float deltaYaw = std::clamp(
                    WrapAngleSignedPi(barYaw - inOutLatchedBarYawRad) * pushPullWeight,
                    -0.65f, 0.65f);
                // 绕世界 +Y 旋转 avgFwd（+deltaYaw 向右 CW: x' = x*cos - z*sin, z' = x*sin + z*cos，匹配 barYaw = atan2(x, -z)）
                const float c = std::cos(deltaYaw);
                const float s = std::sin(deltaYaw);
                const float rx = avgFwd.x * c - avgFwd.z * s;
                const float rz = avgFwd.x * s + avgFwd.z * c;
                avgFwd = norm3(rx, avgFwd.y, rz, avgFwd);
            }
        }
        return avgFwd;
    }

    // Wave 4.2 纯数学函数：固定武器炮手位 Roomscale 走离检测滞回器（标称 0.45m：>0.48m 自动隐藏手臂，<0.40m 恢复握把手臂）
    static inline bool ComputeMountedWalkAwayHideArms(
        const DirectX::XMFLOAT3& hmdWorldPos,
        const DirectX::XMFLOAT3& seatAnchorWorldPos,
        bool currentlyHidden,
        float hideThresholdMeters = 0.48f,
        float restoreThresholdMeters = 0.40f) noexcept
    {
        const float dx = hmdWorldPos.x - seatAnchorWorldPos.x;
        const float dz = hmdWorldPos.z - seatAnchorWorldPos.z;
        const float distXZ = std::sqrt(dx * dx + dz * dz);
        if (!std::isfinite(distXZ)) return currentlyHidden;
        if (currentlyHidden) {
            return distXZ >= restoreThresholdMeters;
        }
        return distXZ > hideThresholdMeters;
    }

    // Wave 4.3 纯数学函数：逐武器判定是否为火炮/炮弹/重炮类（用于全席位扫描：只要本席位含任一火炮武器，
    // 整个席位锁定右摇杆模式，按 A 在 HE Shell / 同轴 LMG 之间切换绝不跳回手柄模式！）
    static inline bool ClassifyMountedSeatWeaponIsCannon(
        const char* damageGiverName,
        float rateOfFireRpm,
        int32_t magCapacity) noexcept
    {
        if (damageGiverName && damageGiverName[0] != '\0') {
            auto hasSubCi = [](const char* hay, const char* needle) noexcept -> bool {
                const size_t nLen = std::strlen(needle);
                for (const char* p = hay; *p; ++p) {
                    size_t k = 0;
                    while (k < nLen && p[k]) {
                        char a = p[k];
                        char b = needle[k];
                        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
                        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
                        if (a != b) break;
                        ++k;
                    }
                    if (k == nLen) return true;
                }
                return false;
            };
            if (hasSubCi(damageGiverName, "repair") ||
                hasSubCi(damageGiverName, "smoke") ||
                hasSubCi(damageGiverName, "pigeon") ||
                hasSubCi(damageGiverName, "flare") ||
                hasSubCi(damageGiverName, "spotlight") ||
                hasSubCi(damageGiverName, "mine") ||
                hasSubCi(damageGiverName, "crate") ||
                hasSubCi(damageGiverName, "bag") ||
                hasSubCi(damageGiverName, "emergency") ||
                hasSubCi(damageGiverName, "dispenser") ||
                hasSubCi(damageGiverName, "camera") ||
                hasSubCi(damageGiverName, "callin") ||
                hasSubCi(damageGiverName, "grenade") ||
                hasSubCi(damageGiverName, "gas"))
            {
                return false;
            }
            if (hasSubCi(damageGiverName, "shell") ||
                hasSubCi(damageGiverName, "cannon") ||
                hasSubCi(damageGiverName, "howitzer") ||
                hasSubCi(damageGiverName, "mortar") ||
                hasSubCi(damageGiverName, "artillery") ||
                hasSubCi(damageGiverName, "flak") ||
                hasSubCi(damageGiverName, "fieldgun") ||
                hasSubCi(damageGiverName, "fk96") ||
                hasSubCi(damageGiverName, "torpedo") ||
                hasSubCi(damageGiverName, "rocket") ||
                hasSubCi(damageGiverName, "bomb"))
            {
                return true;
            }
        }
        // 单发后膛装填炮弹（如 Mark V HE Shell: mag=1, rof=550 由装填计时器控速）或低射速小弹容重炮
        if (magCapacity == 1) return true;
        if (magCapacity >= 1 && magCapacity <= 6 && rateOfFireRpm > 0.0f && rateOfFireRpm <= 260.0f) {
            return true;
        }
        return false;
    }

    // Wave 4.3 纯数学函数：无 ClientAimEntity 载具纯机枪位（如 Mark V 3/4 号舱侧机枪）直接相对实时枪管矩阵求局部偏航/俯仰误差
    //   - curBarrelFbMat 为寒霜 ClientWeapon::m_shootSpace (row0=+Left, row1=+Up, row2=+Fwd)
    //   - 返回与 ClientAimEntity 完全一致的符号约定：
    //       outErrSimYawRad   = -atan2(dot(desired, curLeft), dot(desired, curFwd))  (+右转CW / -左转CCW)
    //       outErrSimPitchRad = +asin(clamp(dot(desired, curUp), -0.995, +0.995))    (+上仰 / -下俯)
    static inline bool ComputeDirectBarrelLocalErrorYawPitch(
        const DirectX::XMFLOAT4X4& curBarrelFbMat,
        const DirectX::XMFLOAT3& desiredWorldFwd,
        float& outErrSimYawRad,
        float& outErrSimPitchRad) noexcept
    {
        outErrSimYawRad = 0.0f;
        outErrSimPitchRad = 0.0f;
        const float dLen = std::sqrt(
            desiredWorldFwd.x * desiredWorldFwd.x +
            desiredWorldFwd.y * desiredWorldFwd.y +
            desiredWorldFwd.z * desiredWorldFwd.z);
        if (!std::isfinite(dLen) || dLen < 1e-4f) return false;
        const float dx = desiredWorldFwd.x / dLen;
        const float dy = desiredWorldFwd.y / dLen;
        const float dz = desiredWorldFwd.z / dLen;

        auto normRow = [](float x, float y, float z, float& ox, float& oy, float& oz) noexcept -> bool {
            const float l = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(l) || l < 1e-4f) return false;
            ox = x / l; oy = y / l; oz = z / l;
            return true;
        };
        float lx, ly, lz, ux, uy, uz, fx, fy, fz;
        if (!normRow(curBarrelFbMat._11, curBarrelFbMat._12, curBarrelFbMat._13, lx, ly, lz) ||
            !normRow(curBarrelFbMat._21, curBarrelFbMat._22, curBarrelFbMat._23, ux, uy, uz) ||
            !normRow(curBarrelFbMat._31, curBarrelFbMat._32, curBarrelFbMat._33, fx, fy, fz))
        {
            return false;
        }

        const float localLeft = dx * lx + dy * ly + dz * lz;
        const float localUp   = dx * ux + dy * uy + dz * uz;
        const float localFwd  = dx * fx + dy * fy + dz * fz;

        const float errYaw   = -std::atan2(localLeft, localFwd);
        const float errPitch = std::asin(std::clamp(localUp, -0.995f, 0.995f));
        if (!std::isfinite(errYaw) || !std::isfinite(errPitch)) return false;

        outErrSimYawRad   = errYaw;
        outErrSimPitchRad = errPitch;
        return true;
    }

    // Wave 4.4 纯数学函数：修复 Mark V HE Shell (magCapacity=1, rawUsesOverheat=true) 误判过热表盘 Bug
    //   凡火炮或有限弹匣/炮弹武器 (magCapacity >= 1) 一律按炮弹计数+装填进度显示，绝不显示过热表盘！
    static constexpr bool ResolveMountedWeaponUsesOverheat(
        bool rawUsesOverheatFlag,
        bool activeWeaponIsCannon,
        int32_t magCapacity) noexcept
    {
        if (activeWeaponIsCannon || magCapacity >= 1) {
            return false;
        }
        return rawUsesOverheatFlag;
    }

    // Wave 4.4 纯数学函数：生成紧凑大写 2-6 字符载具/固定武器火力简标 ("HE", "CASE", "AT", "FLAK", "SHELL", "HMG", "MG")
    static inline void FormatMountedFireTypeLabel(
        const char* damageGiverName,
        bool activeWeaponIsCannon,
        bool isStationaryMount,
        char outLabel[12]) noexcept
    {
        if (!outLabel) return;
        const char* chosen = nullptr;
        if (damageGiverName && damageGiverName[0] != '\0') {
            auto hasSubCi = [](const char* hay, const char* needle) noexcept -> bool {
                const size_t nLen = std::strlen(needle);
                for (const char* p = hay; *p; ++p) {
                    size_t k = 0;
                    while (k < nLen && p[k]) {
                        char a = p[k];
                        char b = needle[k];
                        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
                        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
                        if (a != b) break;
                        ++k;
                    }
                    if (k == nLen) return true;
                }
                return false;
            };
            if (hasSubCi(damageGiverName, "case") || hasSubCi(damageGiverName, "canister")) {
                chosen = "CASE";
            } else if (hasSubCi(damageGiverName, "flak") || hasSubCi(damageGiverName, "aa_") || hasSubCi(damageGiverName, "aa ")) {
                chosen = "FLAK";
            } else if (hasSubCi(damageGiverName, "at ") || hasSubCi(damageGiverName, "at_") ||
                       hasSubCi(damageGiverName, "anti-tank") || hasSubCi(damageGiverName, "armor") ||
                       hasSubCi(damageGiverName, "ap ") || hasSubCi(damageGiverName, "ap_"))
            {
                chosen = "AT";
            } else if (hasSubCi(damageGiverName, "he ") || hasSubCi(damageGiverName, "he_") ||
                       hasSubCi(damageGiverName, "high explosive") || hasSubCi(damageGiverName, "howitzer") ||
                       hasSubCi(damageGiverName, "mortar") || hasSubCi(damageGiverName, "fieldgun") ||
                       hasSubCi(damageGiverName, "fk96"))
            {
                chosen = "HE";
            } else if (hasSubCi(damageGiverName, "shell") || hasSubCi(damageGiverName, "cannon") ||
                       hasSubCi(damageGiverName, "artillery"))
            {
                chosen = "SHELL";
            } else if (hasSubCi(damageGiverName, "hmg") || hasSubCi(damageGiverName, "vickers") ||
                       hasSubCi(damageGiverName, "maxim"))
            {
                chosen = "HMG";
            } else if (hasSubCi(damageGiverName, "lmg") || hasSubCi(damageGiverName, "mg")) {
                chosen = "MG";
            }
        }
        if (!chosen) {
            chosen = activeWeaponIsCannon ? "SHELL" : (isStationaryMount ? "HMG" : "MG");
        }
        size_t i = 0;
        for (; i < 11 && chosen[i] != '\0'; ++i) {
            outLabel[i] = chosen[i];
        }
        outLabel[i] = '\0';
    }

    // Wave 4.1 / 4.4 阻尼重炮（Mark V 侧炮 / 野战炮 FK96 / 重型炮塔）右摇杆 -> RawInputMouseDevice (+0xB0/+0xB4)
    //   实机 PID 30244 IMouse::vt[8] (+0x5D87930 -> +0xB54CD0) 解析公式:
    //     axis = dx * ([IMouse+0x1C] / [IMouse+0x44]) * [IMouse+0x18] * 0.1f
    //   故满偏 1.0 所需单 Tick 计数 countsPerTickFull = effDtScale / (vehSens * sens * 0.1f) (~54 counts/tick @ dtScale=0.075, vehSens=0.20, sens=0.07)!
    static inline void ComputeDampedTurretStickMouseDelta(
        float stickX,
        float stickY,
        float dtSeconds,
        float mouseSensitivity,
        float& inOutFracX,
        float& inOutFracY,
        int32_t& outDeltaX,
        int32_t& outDeltaY,
        float imouseDtScale44 = 0.0f,
        float vehicleMouseSensitivity = 0.20f) noexcept
    {
        outDeltaX = 0;
        outDeltaY = 0;
        const float dt = std::clamp(std::isfinite(dtSeconds) ? dtSeconds : 0.0111f, 0.001f, 0.05f);
        const float sx = std::clamp(std::isfinite(stickX) ? stickX : 0.0f, -1.0f, 1.0f);
        const float sy = std::clamp(std::isfinite(stickY) ? stickY : 0.0f, -1.0f, 1.0f);
        const float sens = std::clamp(std::isfinite(mouseSensitivity) ? mouseSensitivity : 0.07f, 0.01f, 2.0f);
        const float effDtScale = (std::isfinite(imouseDtScale44) && imouseDtScale44 > 1e-4f)
            ? imouseDtScale44
            : (dt * 3.3333333f);
        const float vehSens = std::clamp(
            std::isfinite(vehicleMouseSensitivity) ? vehicleMouseSensitivity : 0.20f, 0.02f, 2.0f);
        const float countsPerTickFull = std::clamp(effDtScale / (vehSens * sens * 0.1f), 12.0f, 900.0f);

        if (std::fabs(sx) <= 0.01f) {
            inOutFracX = 0.0f;
        } else {
            const float totalX = inOutFracX + (sx * countsPerTickFull);
            const int32_t intX = static_cast<int32_t>(std::trunc(totalX));
            outDeltaX = intX;
            inOutFracX = std::clamp(totalX - static_cast<float>(intX), -0.99f, 0.99f);
        }

        if (std::fabs(sy) <= 0.01f) {
            inOutFracY = 0.0f;
        } else {
            const float totalY = inOutFracY + (-sy * countsPerTickFull);
            const int32_t intY = static_cast<int32_t>(std::trunc(totalY));
            outDeltaY = intY;
            inOutFracY = std::clamp(totalY - static_cast<float>(intY), -0.99f, 0.99f);
        }
    }

    // =========================================================================
    // Wave 5 纯数学函数：三脚架“握把 + 支点”杠杆瞄准 & 二阶临界阻尼后坐力回弹
    // =========================================================================

    // Wave 5 / 14 纯数学函数：全部 W1 支架/三脚架/载具机枪统一跟手枪尾杠杆瞄准（彻底解耦手柄手腕俯仰旋转！）
    //   - 仅使用左右手握把平移位移，完全忽略手柄旋转；
    //   - Wave 14 统一跟手杠杆模型（彻底消除旧版按各载具 mountBase 距离 0.30..0.75m 导致副手支架机枪灵敏度暴跌 2.4x 与边缘衰减/前推奇点！）：
    //       * 所有 W1 支架/三脚架/副手/防空/船载机枪共用单一基准杠杆半径 kUnifiedTripodLeverMeters = 0.22f，
    //         有效角增益 = safeSens / kUnifiedTripodLeverMeters（默认 1.0x 时手部平移 10cm ≈ 26.0°、15cm ≈ 39.1°，全域线性跟手）；
    //       * aimSensitivity 在 [0.25f, 4.00f] 范围内线性缩放角灵敏度（由启动器统一配置）；
    //       * 对滤波后握把点 inOutVirtualPivot 做指数跟随，仅分解垂直于当前枪口朝向的横向步进驱动球面弧旋（前后推拉零奇点、往返零漂移）；
    //       * 零跳变离合锁存 (Clutch Re-Index)：首次按下或单双手切换瞬间直接锁存 activeGripPos，实现 0.00° 零跳变；
    //       * 单手握持采用高带宽 45 Hz 跟手响应，双手握持按 twoHandSmoothHz 稳枪平滑，双手均松开 100% 锁定停放角。
    static constexpr float kUnifiedTripodLeverMeters = 0.22f;
    static constexpr float kMinTripodAimSensitivity  = 0.25f;
    static constexpr float kMaxTripodAimSensitivity  = 4.00f;

    static inline DirectX::XMFLOAT3 ComputeTripodPivotLeverAimDirection(
        const DirectX::XMFLOAT3& pivotWorld,
        const DirectX::XMFLOAT3& rightHandWorldPos,
        const DirectX::XMFLOAT3& leftHandWorldPos,
        bool rightGripHeld,
        bool leftGripHeld,
        float dtSeconds,
        float twoHandSmoothHz,
        DirectX::XMFLOAT3& inOutParkedAimDir,
        bool& inOutHasParkedAimDir,
        DirectX::XMFLOAT3& inOutVirtualPivot,
        uint8_t& inOutPrevGripMask,
        float aimSensitivity = 1.0f) noexcept
    {
        auto norm3 = [](float x, float y, float z, DirectX::XMFLOAT3 fallback) noexcept -> DirectX::XMFLOAT3 {
            const float len = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(len) || len < 1e-4f) return fallback;
            return DirectX::XMFLOAT3(x / len, y / len, z / len);
        };

        if (!inOutHasParkedAimDir) {
            inOutParkedAimDir = norm3(
                pivotWorld.x - rightHandWorldPos.x,
                pivotWorld.y - rightHandWorldPos.y,
                pivotWorld.z - rightHandWorldPos.z,
                { 0.0f, 0.0f, -1.0f });
            inOutHasParkedAimDir = true;
        } else {
            inOutParkedAimDir = norm3(
                inOutParkedAimDir.x, inOutParkedAimDir.y, inOutParkedAimDir.z,
                { 0.0f, 0.0f, -1.0f });
        }

        const uint8_t gripMask = static_cast<uint8_t>(
            (rightGripHeld ? 1u : 0u) | (leftGripHeld ? 2u : 0u));

        // 双手均松开：100% 锁定在松手角度，零漂移
        if (gripMask == 0u) {
            inOutPrevGripMask = 0u;
            return inOutParkedAimDir;
        }

        DirectX::XMFLOAT3 activeGripPos{};
        if (gripMask == 3u) {
            activeGripPos = DirectX::XMFLOAT3(
                0.5f * (rightHandWorldPos.x + leftHandWorldPos.x),
                0.5f * (rightHandWorldPos.y + leftHandWorldPos.y),
                0.5f * (rightHandWorldPos.z + leftHandWorldPos.z));
        } else if (gripMask == 1u) {
            activeGripPos = rightHandWorldPos;
        } else {
            activeGripPos = leftHandWorldPos;
        }

        if (!std::isfinite(activeGripPos.x) || !std::isfinite(activeGripPos.y) || !std::isfinite(activeGripPos.z)) {
            return inOutParkedAimDir;
        }

        // 抓握状态变化（首次按下 / 单双手切换）：零跳变离合锁存滤波握持锚点
        if (gripMask != inOutPrevGripMask ||
            !std::isfinite(inOutVirtualPivot.x) ||
            !std::isfinite(inOutVirtualPivot.y) ||
            !std::isfinite(inOutVirtualPivot.z))
        {
            inOutVirtualPivot = activeGripPos;
            inOutPrevGripMask = gripMask;
            return inOutParkedAimDir;
        }

        // 持续按住期间：指数跟踪滤波握持点（零位移丢失、往返零漂移），按垂直枪轴横向步进做统一灵敏度球面枪尾杠杆旋转
        const float dt = std::clamp(std::isfinite(dtSeconds) ? dtSeconds : 0.0111f, 0.0f, 0.10f);
        const float cutoffHz = (gripMask == 3u)
            ? std::clamp(std::isfinite(twoHandSmoothHz) ? twoHandSmoothHz : 18.0f, 1.0f, 60.0f)
            : 45.0f;
        const float alpha = (dt > 1e-6f)
            ? std::clamp(1.0f - std::exp(-DirectX::XM_2PI * cutoffHz * dt), 0.0f, 1.0f)
            : 1.0f;

        const float stepX = (activeGripPos.x - inOutVirtualPivot.x) * alpha;
        const float stepY = (activeGripPos.y - inOutVirtualPivot.y) * alpha;
        const float stepZ = (activeGripPos.z - inOutVirtualPivot.z) * alpha;
        inOutVirtualPivot.x += stepX;
        inOutVirtualPivot.y += stepY;
        inOutVirtualPivot.z += stepZ;

        // 剔除沿枪管轴向的前后推拉分量，彻底消除高灵敏度下前推穿支点翻转奇点
        const float dotAlong =
            stepX * inOutParkedAimDir.x +
            stepY * inOutParkedAimDir.y +
            stepZ * inOutParkedAimDir.z;
        const float perpX = stepX - dotAlong * inOutParkedAimDir.x;
        const float perpY = stepY - dotAlong * inOutParkedAimDir.y;
        const float perpZ = stepZ - dotAlong * inOutParkedAimDir.z;
        const float perpLen = std::sqrt(perpX * perpX + perpY * perpY + perpZ * perpZ);

        if (std::isfinite(perpLen) && perpLen > 1e-6f) {
            const float safeSens = std::clamp(
                std::isfinite(aimSensitivity) ? aimSensitivity : 1.0f,
                kMinTripodAimSensitivity,
                kMaxTripodAimSensitivity);
            const float effLever = kUnifiedTripodLeverMeters / safeSens;
            const float deltaAngle = std::clamp(perpLen / effLever, 0.0f, DirectX::XM_PIDIV2);
            // 真实枪尾杠杆极性：手部向 +perp 移动（如抬手/左移）-> 枪口向 -perp 摆动（如压低/右摆）
            const float invLen = 1.0f / perpLen;
            const float uX = -perpX * invLen;
            const float uY = -perpY * invLen;
            const float uZ = -perpZ * invLen;
            const float c = std::cos(deltaAngle);
            const float s = std::sin(deltaAngle);
            inOutParkedAimDir = norm3(
                inOutParkedAimDir.x * c + uX * s,
                inOutParkedAimDir.y * c + uY * s,
                inOutParkedAimDir.z * c + uZ * s,
                inOutParkedAimDir);
        }
        return inOutParkedAimDir;
    }

    // Wave 13 / 14 纯数学函数：炮座/机身局部空间 (Mount-Local) 统一跟手枪尾杠杆瞄准 + 右摇杆席位视角旋转同步
    //   - 彻底消除高速飞行固定翼飞机 (60 m/s) 空中 W1 机枪在世界空间锁存虚拟支点被甩在机尾后的卡死 bug；
    //   - 玩家在 W1 席位使用右摇杆旋转 VR 视角 (deltaRigSnapTurnYawRad, +CCW/Left) 时，同步绕炮座局部 +Up 轴旋转
    //     inOutLocalParkedAimDir 并清零 inOutPrevGripMask 触发零跳变离合重锁存，使机枪朝向与握持点无缝跟随玩家转身；
    //   - Wave 14: 透传统一灵敏度倍率 aimSensitivity ([0.25, 4.00])，保证固定三脚架、战机副手、坦克/装甲车/船载支架机枪手感完全一致！
    static inline DirectX::XMFLOAT3 ComputeMountLocalTripodPivotLeverAimDirection(
        const DirectX::XMFLOAT4X4& mountRefFbLinearMat,
        const DirectX::XMFLOAT3& rightHandWorldPos,
        const DirectX::XMFLOAT3& leftHandWorldPos,
        bool rightGripHeld,
        bool leftGripHeld,
        float dtSeconds,
        float twoHandSmoothHz,
        float deltaRigSnapTurnYawRad,
        DirectX::XMFLOAT3& inOutLocalParkedAimDir,
        bool& inOutHasLocalParkedAimDir,
        DirectX::XMFLOAT3& inOutLocalVirtualPivot,
        uint8_t& inOutPrevGripMask,
        float aimSensitivity = 1.0f) noexcept
    {
        auto norm3 = [](float x, float y, float z, DirectX::XMFLOAT3 fallback) noexcept -> DirectX::XMFLOAT3 {
            const float len = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(len) || len < 1e-4f) return fallback;
            return DirectX::XMFLOAT3(x / len, y / len, z / len);
        };

        // 正交化寒霜 LinearTransform 局部基: L = row0 (+Left), U = row1 (+Up), F = cross(L, U) (+Forward, 与 row2 同向)
        const DirectX::XMFLOAT3 L = norm3(
            mountRefFbLinearMat._11, mountRefFbLinearMat._12, mountRefFbLinearMat._13,
            { -1.0f, 0.0f, 0.0f });
        const float dotUL =
            mountRefFbLinearMat._21 * L.x +
            mountRefFbLinearMat._22 * L.y +
            mountRefFbLinearMat._23 * L.z;
        const DirectX::XMFLOAT3 U = norm3(
            mountRefFbLinearMat._21 - dotUL * L.x,
            mountRefFbLinearMat._22 - dotUL * L.y,
            mountRefFbLinearMat._23 - dotUL * L.z,
            { 0.0f, 1.0f, 0.0f });
        DirectX::XMFLOAT3 F = norm3(
            L.y * U.z - L.z * U.y,
            L.z * U.x - L.x * U.z,
            L.x * U.y - L.y * U.x,
            { 0.0f, 0.0f, 1.0f });
        const float dotFRow2 =
            F.x * mountRefFbLinearMat._31 +
            F.y * mountRefFbLinearMat._32 +
            F.z * mountRefFbLinearMat._33;
        if (std::isfinite(dotFRow2) && dotFRow2 < -1e-4f) {
            F.x = -F.x;
            F.y = -F.y;
            F.z = -F.z;
        }

        const float px = std::isfinite(mountRefFbLinearMat._41) ? mountRefFbLinearMat._41 : 0.0f;
        const float py = std::isfinite(mountRefFbLinearMat._42) ? mountRefFbLinearMat._42 : 0.0f;
        const float pz = std::isfinite(mountRefFbLinearMat._43) ? mountRefFbLinearMat._43 : 0.0f;

        if (inOutHasLocalParkedAimDir &&
            std::isfinite(deltaRigSnapTurnYawRad) &&
            std::fabs(deltaRigSnapTurnYawRad) > 1e-5f)
        {
            // 在 (L=+X, U=+Y, F=+Z) 局部系中，+d (CCW/左转) 将 +Z (+Forward) 旋向 +X (+Left)
            const float cd = std::cos(deltaRigSnapTurnYawRad);
            const float sd = std::sin(deltaRigSnapTurnYawRad);
            auto rotLocalY = [cd, sd](DirectX::XMFLOAT3& v) noexcept {
                const float nx =  v.x * cd + v.z * sd;
                const float nz = -v.x * sd + v.z * cd;
                v.x = nx;
                v.z = nz;
            };
            rotLocalY(inOutLocalParkedAimDir);
            rotLocalY(inOutLocalVirtualPivot);
            // 炮手眼位 (basePos) 往往位于枪架支点 (pivotWorld) 后方 ~0.45m，右摇杆旋转围绕 basePos 而非支点原点；
            // 清零 inOutPrevGripMask 触发单帧零跳变离合重锁存，彻底消除按住握持键转身时的反向踢枪误差！
            inOutPrevGripMask = 0u;
        }

        auto worldToLocal = [&](const DirectX::XMFLOAT3& w) noexcept -> DirectX::XMFLOAT3 {
            const float dx = (std::isfinite(w.x) ? w.x : px) - px;
            const float dy = (std::isfinite(w.y) ? w.y : py) - py;
            const float dz = (std::isfinite(w.z) ? w.z : pz) - pz;
            return DirectX::XMFLOAT3(
                dx * L.x + dy * L.y + dz * L.z,
                dx * U.x + dy * U.y + dz * U.z,
                dx * F.x + dy * F.y + dz * F.z);
        };

        const DirectX::XMFLOAT3 rightLocal = worldToLocal(rightHandWorldPos);
        const DirectX::XMFLOAT3 leftLocal  = worldToLocal(leftHandWorldPos);

        const DirectX::XMFLOAT3 localAimDir = ComputeTripodPivotLeverAimDirection(
            DirectX::XMFLOAT3(0.0f, 0.0f, 0.0f),
            rightLocal,
            leftLocal,
            rightGripHeld,
            leftGripHeld,
            dtSeconds,
            twoHandSmoothHz,
            inOutLocalParkedAimDir,
            inOutHasLocalParkedAimDir,
            inOutLocalVirtualPivot,
            inOutPrevGripMask,
            aimSensitivity);

        return norm3(
            localAimDir.x * L.x + localAimDir.y * U.x + localAimDir.z * F.x,
            localAimDir.x * L.y + localAimDir.y * U.y + localAimDir.z * F.y,
            localAimDir.x * L.z + localAimDir.y * U.z + localAimDir.z * F.z,
            F);
    }

    // Wave 16.2 纯数学函数：将 OpenXR Stage 空间手部坐标转换为与相机世界旋转/平移完全解耦的座席基准空间 (Seated Rig-Local Space)
    //   - 输出约定：+X = 玩家座席右 (Seated Right)，+Y = 玩家座席上 (Seated Up)，+Z = 玩家座席后 (-Forward)；
    //   - 仅依赖静态重定位基准 (recenterStagePos, recenterHeadYawRad)，100% 免疫炮塔水平转角 baseYaw、炮座公转 basePos、
    //     载具 60 m/s 飞行速度及玩家自由转头观察四周，从控制论根源上消灭 360° 视角随动时的手部杠杆反馈震荡！
    static inline DirectX::XMFLOAT3 TransformStagePointToSeatedRigLocal(
        const DirectX::XMFLOAT3& stagePos,
        const DirectX::XMFLOAT3& recenterStagePos,
        float recenterHeadYawRad) noexcept
    {
        const float sx = std::isfinite(stagePos.x) ? stagePos.x : 0.0f;
        const float sy = std::isfinite(stagePos.y) ? stagePos.y : 0.0f;
        const float sz = std::isfinite(stagePos.z) ? stagePos.z : 0.0f;
        const float ox = std::isfinite(recenterStagePos.x) ? recenterStagePos.x : 0.0f;
        const float oy = std::isfinite(recenterStagePos.y) ? recenterStagePos.y : 0.0f;
        const float oz = std::isfinite(recenterStagePos.z) ? recenterStagePos.z : 0.0f;
        const float yaw = std::isfinite(recenterHeadYawRad) ? recenterHeadYawRad : 0.0f;

        const float dx = sx - ox;
        const float dy = sy - oy;
        const float dz = sz - oz;
        // Row-vector [dx, dy, dz] * XMMatrixRotationY(-yaw)
        const float c = std::cos(yaw);
        const float s = std::sin(yaw);
        return DirectX::XMFLOAT3(
            dx * c - dz * s,
            dy,
            dx * s + dz * c);
    }

    // Wave 16.2 纯数学函数：360° 旋转支架/防空炮/机载环架 (W1_OpenPintle) 座席解耦球面枪尾杠杆瞄准
    //   - 当 360° 炮塔带动 VR 相机在水平面上 1:1 同步旋转时，玩家物理空间中的双手始终正对炮尾握把；
    //   - 直接用座席局部系手部横向/垂向步进 (stepRight, stepUp) 独立驱动球面方位角 yawCCW 与仰角 pitchUp：
    //       * 手向左移 (stepRight < 0) -> 炮尾左摆 -> 炮口与水平视角同步右转 CW (yawCCW 减小)，跨越 ±180° 连续全向无死点；
    //       * 手向下压 (stepUp < 0)    -> 炮尾下压 -> 炮管上仰 (pitchUp 增大)，水平方位角 yawCCW 严格 0.0000 rad 串扰；
    //       * 前后推拉 (stepBack)      -> 沿炮管轴向分量直接剔除，零翻转奇点；
    //   - 首次握持、单双手切换或 HMD 重定位 (recenterEpoch 变化) 时自动执行零跳变离合锁存。
    static inline DirectX::XMFLOAT3 ComputeStageDecoupled360PintleAimDirection(
        const DirectX::XMFLOAT4X4& mountRefFbLinearMat,
        const DirectX::XMFLOAT3& rightHandRigLocalPos,
        const DirectX::XMFLOAT3& leftHandRigLocalPos,
        bool rightGripHeld,
        bool leftGripHeld,
        float dtSeconds,
        float twoHandSmoothHz,
        float minPitchRad,
        float maxPitchRad,
        uint64_t recenterEpoch,
        DirectX::XMFLOAT3& inOutLocalParkedAimDir,
        bool& inOutHasLocalParkedAimDir,
        DirectX::XMFLOAT3& inOutRigLocalVirtualPivot,
        uint8_t& inOutPrevGripMask,
        uint64_t& inOutPrevRecenterEpoch,
        float aimSensitivity = 1.0f) noexcept
    {
        auto norm3 = [](float x, float y, float z, DirectX::XMFLOAT3 fallback) noexcept -> DirectX::XMFLOAT3 {
            const float len = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(len) || len < 1e-4f) return fallback;
            return DirectX::XMFLOAT3(x / len, y / len, z / len);
        };

        const DirectX::XMFLOAT3 L = norm3(
            mountRefFbLinearMat._11, mountRefFbLinearMat._12, mountRefFbLinearMat._13,
            { -1.0f, 0.0f, 0.0f });
        const float dotUL =
            mountRefFbLinearMat._21 * L.x +
            mountRefFbLinearMat._22 * L.y +
            mountRefFbLinearMat._23 * L.z;
        const DirectX::XMFLOAT3 U = norm3(
            mountRefFbLinearMat._21 - dotUL * L.x,
            mountRefFbLinearMat._22 - dotUL * L.y,
            mountRefFbLinearMat._23 - dotUL * L.z,
            { 0.0f, 1.0f, 0.0f });
        DirectX::XMFLOAT3 F = norm3(
            L.y * U.z - L.z * U.y,
            L.z * U.x - L.x * U.z,
            L.x * U.y - L.y * U.x,
            { 0.0f, 0.0f, 1.0f });
        const float dotFRow2 =
            F.x * mountRefFbLinearMat._31 +
            F.y * mountRefFbLinearMat._32 +
            F.z * mountRefFbLinearMat._33;
        if (std::isfinite(dotFRow2) && dotFRow2 < -1e-4f) {
            F.x = -F.x;
            F.y = -F.y;
            F.z = -F.z;
        }

        if (!inOutHasLocalParkedAimDir) {
            inOutLocalParkedAimDir = DirectX::XMFLOAT3(0.0f, 0.0f, 1.0f);
            inOutHasLocalParkedAimDir = true;
        } else {
            inOutLocalParkedAimDir = norm3(
                inOutLocalParkedAimDir.x, inOutLocalParkedAimDir.y, inOutLocalParkedAimDir.z,
                { 0.0f, 0.0f, 1.0f });
        }

        const float loPitch = std::isfinite(minPitchRad)
            ? std::clamp(minPitchRad, -1.52f, 1.52f)
            : -1.2217f;
        const float hiPitch = std::isfinite(maxPitchRad)
            ? std::clamp((std::max)(maxPitchRad, loPitch), -1.52f, 1.52f)
            : 1.3963f;

        const float horizLen = std::sqrt(
            inOutLocalParkedAimDir.x * inOutLocalParkedAimDir.x +
            inOutLocalParkedAimDir.z * inOutLocalParkedAimDir.z);
        float yawCCW = (horizLen > 1e-5f)
            ? std::atan2(inOutLocalParkedAimDir.x, inOutLocalParkedAimDir.z)
            : 0.0f;
        float pitchUp = std::clamp(
            std::asin(std::clamp(inOutLocalParkedAimDir.y, -1.0f, 1.0f)),
            loPitch,
            hiPitch);

        auto localFromAngles = [](float yawRad, float pitchRad) noexcept -> DirectX::XMFLOAT3 {
            const float cp = std::cos(pitchRad);
            const float sp = std::sin(pitchRad);
            return DirectX::XMFLOAT3(cp * std::sin(yawRad), sp, cp * std::cos(yawRad));
        };
        auto localToWorld = [&](const DirectX::XMFLOAT3& loc) noexcept -> DirectX::XMFLOAT3 {
            return norm3(
                loc.x * L.x + loc.y * U.x + loc.z * F.x,
                loc.x * L.y + loc.y * U.y + loc.z * F.y,
                loc.x * L.z + loc.y * U.z + loc.z * F.z,
                F);
        };

        const uint8_t gripMask = static_cast<uint8_t>(
            (rightGripHeld ? 1u : 0u) | (leftGripHeld ? 2u : 0u));
        if (gripMask == 0u) {
            inOutPrevGripMask = 0u;
            inOutPrevRecenterEpoch = recenterEpoch;
            inOutLocalParkedAimDir = localFromAngles(yawCCW, pitchUp);
            return localToWorld(inOutLocalParkedAimDir);
        }

        DirectX::XMFLOAT3 activeRigPos{};
        if (gripMask == 3u) {
            activeRigPos = DirectX::XMFLOAT3(
                0.5f * (rightHandRigLocalPos.x + leftHandRigLocalPos.x),
                0.5f * (rightHandRigLocalPos.y + leftHandRigLocalPos.y),
                0.5f * (rightHandRigLocalPos.z + leftHandRigLocalPos.z));
        } else if (gripMask == 1u) {
            activeRigPos = rightHandRigLocalPos;
        } else {
            activeRigPos = leftHandRigLocalPos;
        }

        if (!std::isfinite(activeRigPos.x) || !std::isfinite(activeRigPos.y) || !std::isfinite(activeRigPos.z)) {
            inOutLocalParkedAimDir = localFromAngles(yawCCW, pitchUp);
            return localToWorld(inOutLocalParkedAimDir);
        }

        if (gripMask != inOutPrevGripMask ||
            recenterEpoch != inOutPrevRecenterEpoch ||
            !std::isfinite(inOutRigLocalVirtualPivot.x) ||
            !std::isfinite(inOutRigLocalVirtualPivot.y) ||
            !std::isfinite(inOutRigLocalVirtualPivot.z))
        {
            inOutRigLocalVirtualPivot = activeRigPos;
            inOutPrevGripMask = gripMask;
            inOutPrevRecenterEpoch = recenterEpoch;
            inOutLocalParkedAimDir = localFromAngles(yawCCW, pitchUp);
            return localToWorld(inOutLocalParkedAimDir);
        }

        const float dt = std::clamp(std::isfinite(dtSeconds) ? dtSeconds : 0.0111f, 0.0f, 0.10f);
        const float cutoffHz = (gripMask == 3u)
            ? std::clamp(std::isfinite(twoHandSmoothHz) ? twoHandSmoothHz : 18.0f, 1.0f, 60.0f)
            : 45.0f;
        const float alpha = (dt > 1e-6f)
            ? std::clamp(1.0f - std::exp(-DirectX::XM_2PI * cutoffHz * dt), 0.0f, 1.0f)
            : 1.0f;

        const float stepRight = (activeRigPos.x - inOutRigLocalVirtualPivot.x) * alpha;
        const float stepUp    = (activeRigPos.y - inOutRigLocalVirtualPivot.y) * alpha;
        const float stepBack  = (activeRigPos.z - inOutRigLocalVirtualPivot.z) * alpha;
        inOutRigLocalVirtualPivot.x += stepRight;
        inOutRigLocalVirtualPivot.y += stepUp;
        inOutRigLocalVirtualPivot.z += stepBack;

        const float safeSens = std::clamp(
            std::isfinite(aimSensitivity) ? aimSensitivity : 1.0f,
            kMinTripodAimSensitivity,
            kMaxTripodAimSensitivity);
        const float effLever = kUnifiedTripodLeverMeters / safeSens;

        if (std::isfinite(stepRight) && std::fabs(stepRight) > 1e-7f) {
            const float deltaYaw = std::clamp(stepRight / effLever, -DirectX::XM_PIDIV2, DirectX::XM_PIDIV2);
            yawCCW = WrapAngleSignedPi(yawCCW + deltaYaw);
        }
        if (std::isfinite(stepUp) && std::fabs(stepUp) > 1e-7f) {
            const float deltaPitch = std::clamp(-stepUp / effLever, -DirectX::XM_PIDIV2, DirectX::XM_PIDIV2);
            pitchUp = std::clamp(pitchUp + deltaPitch, loPitch, hiPitch);
        }

        inOutLocalParkedAimDir = localFromAngles(yawCCW, pitchUp);
        return localToWorld(inOutLocalParkedAimDir);
    }

    // Wave 5 纯数学函数：二阶临界阻尼后坐力弹簧解析步进（绝对稳定、零高频抖动、停火丝滑归零）
    static inline void StepCriticallyDampedRecoilAxis(
        float& inOutPos,
        float& inOutVel,
        float omegaRadPerSec,
        float dtSeconds) noexcept
    {
        if (!std::isfinite(inOutPos) || !std::isfinite(inOutVel)) {
            inOutPos = 0.0f;
            inOutVel = 0.0f;
            return;
        }
        const float dt = std::clamp(std::isfinite(dtSeconds) ? dtSeconds : 0.0111f, 0.0f, 0.05f);
        const float w  = std::clamp(std::isfinite(omegaRadPerSec) ? omegaRadPerSec : 15.0f, 2.0f, 40.0f);
        if (dt <= 0.0f) return;

        const float b = inOutVel + w * inOutPos;
        const float e = std::exp(-w * dt);
        const float nextPos = (inOutPos + b * dt) * e;
        const float nextVel = (inOutVel - b * w * dt) * e;
        if (std::fabs(nextPos) < 1e-5f && std::fabs(nextVel) < 1e-4f) {
            inOutPos = 0.0f;
            inOutVel = 0.0f;
        } else {
            inOutPos = nextPos;
            inOutVel = nextVel;
        }
    }

    // Wave 5.1 纯数学函数：区分多弹丸霰弹枪物理散布锥与普通单弹头枪械散布，计算最终纯白无点圆圈准星半角（弧度）
    //   - 普通武器 / 独头弹 (!isMultiPelletShotgun)：从 max(liveGunSwayDispRad, minIronSightRad) 随 smoothstep(ironSightEyeAlignment) 平滑收束至 minIronSightRad (~0.0072 rad)
    //   - 多弹丸霰弹枪 (isMultiPelletShotgun)：总半角 = max(shotgunPelletConeRad, minIronSightRad) + (1 - smoothstep(ironSightEyeAlignment)) * max(0, liveGunSwayDispRad)，
    //     腰射与连发时进一步扩散，举枪上眼时仅收掉中心腰射偏移，最低保留真实的大号物理弹丸散布白圈 shotgunPelletConeRad！
    static inline float ComputeEffectiveReticleHalfAngleRad(
        bool isMultiPelletShotgun,
        float shotgunPelletConeRad,
        float liveGunSwayDispRad,
        float ironSightEyeAlignment,
        float minIronSightRad = 0.0072f) noexcept
    {
        const float minRad  = (std::isfinite(minIronSightRad) && minIronSightRad > 0.0f) ? minIronSightRad : 0.0072f;
        const float swayRad = (std::isfinite(liveGunSwayDispRad) && liveGunSwayDispRad > 0.0f) ? liveGunSwayDispRad : 0.0f;
        const float a       = std::clamp(std::isfinite(ironSightEyeAlignment) ? ironSightEyeAlignment : 0.0f, 0.0f, 1.0f);
        const float smoothA = a * a * (3.0f - 2.0f * a);

        if (isMultiPelletShotgun) {
            const float coneRad = (std::isfinite(shotgunPelletConeRad) && shotgunPelletConeRad > 0.0f) ? shotgunPelletConeRad : 0.0f;
            const float basePellet = (std::max)(coneRad, minRad);
            return basePellet + (1.0f - smoothA) * swayRad;
        }

        const float hipRad = (std::max)(swayRad, minRad);
        return hipRad + (minRad - hipRad) * smoothA;
    }

    // Wave 13 纯函数：判定载具/战马席位 CWC 是否属于无 StanceFilter 门控的被动功能/维修/照明/补给挂件，
    // 防止 Wing Repair / Flare Launcher / AmmoPouch 等挂件抢占主武器/航弹槽位！
    static inline bool IsMountedPassiveUtilityWeaponName(const char* dmgName) noexcept {
        if (!dmgName || dmgName[0] == '\0') {
            return false;
        }
        return ContainsAsciiCaseInsensitive(dmgName, "wing repair") ||
               ContainsAsciiCaseInsensitive(dmgName, "wingrepair") ||
               ContainsAsciiCaseInsensitive(dmgName, "quick repair") ||
               ContainsAsciiCaseInsensitive(dmgName, "quickrepair") ||
               ContainsAsciiCaseInsensitive(dmgName, "emergency repair") ||
               ContainsAsciiCaseInsensitive(dmgName, "speedboost") ||
               ContainsAsciiCaseInsensitive(dmgName, "speed boost") ||
               ContainsAsciiCaseInsensitive(dmgName, "smokescreen") ||
               ContainsAsciiCaseInsensitive(dmgName, "smoke screen") ||
               ContainsAsciiCaseInsensitive(dmgName, "flare launcher") ||
               ContainsAsciiCaseInsensitive(dmgName, "flare_deploy") ||
               ContainsAsciiCaseInsensitive(dmgName, "ammopouch") ||
               ContainsAsciiCaseInsensitive(dmgName, "ammo pouch") ||
               ContainsAsciiCaseInsensitive(dmgName, "ammocrate") ||
               ContainsAsciiCaseInsensitive(dmgName, "bandages") ||
               ContainsAsciiCaseInsensitive(dmgName, "medical");
    }

    // Wave 6 零延迟坦克切弹种 UI 槽位选择器与仿真心跳驱动的 vt[44] 存活看门狗数据结构（纯逻辑，供运行时与 tests/test_math.cpp 共用）
    struct MountedSeatSlotCandidate {
        uintptr_t cwc = 0;
        bool hasStanceFilter = false;
        bool stanceActive = false;
        bool cwcActiveFlag = false;
        bool hasShootSpace = false;
        bool shootSpaceNearCam = false;
        bool cwcEcActive = false;
        bool hasWeaponFiring = false;
        bool isPassiveUtility = false;
    };

    struct MountedSeatLivenessState {
        uintptr_t entryPtr = 0;
        uint64_t  prevSeatStateSig = 0;
        bool      hasPrevSeatStateSig = false;
        uintptr_t watchedCwc = 0;
        uint64_t  lastCwcTicks = 0;
        uint64_t  lastSimHeartbeatTicks = 0;
        uint32_t  stallSimTicks = 0;
        uintptr_t demotedCwc = 0;
        uintptr_t provenCwc = 0;
    };

    // Wave 6 纯函数：计算同席位所有武器槽位（entryPtr + 各槽位 cwc / StanceFilter / cwcActiveFlag / cwcEcActive / isPassiveUtility）的 64 位 FNV-1a 状态签名。
    // 任意底层状态标志翻转即刻触发签名变化，用于在评分前零延迟清空历史降权锁存，彻底消除切回旧槽位时的 0.2s–0.4s UI 滞后！
    static inline uint64_t ComputeMountedSeatStateSignature(
        uintptr_t entryPtr,
        const MountedSeatSlotCandidate* candidates,
        size_t count) noexcept
    {
        uint64_t hash = 14695981039346656037ull;
        auto mix64 = [&](uint64_t v) noexcept {
            hash ^= v;
            hash *= 1099511628211ull;
        };
        mix64(static_cast<uint64_t>(entryPtr));
        mix64(static_cast<uint64_t>(count));
        if (candidates != nullptr) {
            for (size_t i = 0; i < count; ++i) {
                const MountedSeatSlotCandidate& c = candidates[i];
                mix64(static_cast<uint64_t>(c.cwc));
                const uint64_t flags =
                    (c.hasStanceFilter  ? 1ull  : 0ull) |
                    (c.stanceActive     ? 2ull  : 0ull) |
                    (c.cwcActiveFlag    ? 4ull  : 0ull) |
                    (c.cwcEcActive      ? 8ull  : 0ull) |
                    (c.isPassiveUtility ? 16ull : 0ull);
                mix64(flags);
            }
        }
        return hash;
    }

    // Wave 6 纯函数：零延迟载具多武器槽位选择器：
    //   1) 更换席位 (entryPtr 变化) 时彻底重置 liveness 状态；
    //   2) 席位武器状态签名变化（StanceFilter / cwcActiveFlag / cwcEcActive 任一翻转）时，
    //      在评分前立即清空历史 demotedCwc / provenCwc / stallSimTicks，确保切回已降权武器在第 0 帧即刻生效；
    //   3) 当多武器席位中恰好有唯一一个槽位满足 cwcActiveFlag ([cwc + 0x28] & 0x04) 时，
    //      赋予 +220 / -120 的权威权重，即便 StanceFilter 偶发晚 1 tick 也能在 Frame 0 零延迟切对武器；
    //   4) 当存在非被动功能武器时，对无 StanceFilter 门控的被动功能挂件施加 -260 降权，杜绝维修/照明弹/弹药包劫持主武器；
    //   5) 仅当签名未变且多武器底层标志未能区分时，才启用后台 vt[44] 存活看门狗的 demotedCwc (-500) / provenCwc (+40) 兜底。
    static inline size_t SelectMountedWeaponSlotZeroLatency(
        uintptr_t entryPtr,
        const MountedSeatSlotCandidate* candidates,
        size_t count,
        MountedSeatLivenessState& inOutLiveness) noexcept
    {
        if (candidates == nullptr || count == 0) {
            return 0;
        }

        if (entryPtr != inOutLiveness.entryPtr) {
            inOutLiveness = MountedSeatLivenessState{};
            inOutLiveness.entryPtr = entryPtr;
        }

        const uint64_t sig = ComputeMountedSeatStateSignature(entryPtr, candidates, count);
        if (!inOutLiveness.hasPrevSeatStateSig || sig != inOutLiveness.prevSeatStateSig) {
            inOutLiveness.prevSeatStateSig = sig;
            inOutLiveness.hasPrevSeatStateSig = true;
            inOutLiveness.demotedCwc = 0;
            inOutLiveness.provenCwc = 0;
            inOutLiveness.stallSimTicks = 0;
        }

        size_t activeFlagCount = 0;
        bool hasNonUtilityCandidate = false;
        for (size_t i = 0; i < count; ++i) {
            if (candidates[i].cwcActiveFlag) {
                ++activeFlagCount;
            }
            if (!candidates[i].isPassiveUtility) {
                hasNonUtilityCandidate = true;
            }
        }
        const bool uniqueActiveFlag = (count >= 2u && activeFlagCount == 1u);

        size_t bestIdx = 0;
        int bestScore = -10000;
        for (size_t i = 0; i < count; ++i) {
            const MountedSeatSlotCandidate& c = candidates[i];
            int score = 0;
            if (c.hasStanceFilter) {
                score += c.stanceActive ? 150 : -150;
            }
            if (c.hasShootSpace) {
                if (!c.hasStanceFilter) {
                    score += c.shootSpaceNearCam ? 45 : -20;
                } else {
                    score += c.shootSpaceNearCam ? 10 : -5;
                }
            }
            if (uniqueActiveFlag) {
                // 唯一置位的 CWC 激活标志位（vt[44] 首条指令 test [rcx+0x28], 4）具有最高实时权威性
                score += c.cwcActiveFlag ? 220 : -120;
            } else {
                score += c.cwcActiveFlag ? 80 : -80;
            }
            if (c.cwcEcActive) {
                score += 12;
            }
            if (c.hasWeaponFiring) {
                score += 5;
            }
            if (hasNonUtilityCandidate && c.isPassiveUtility && !c.hasStanceFilter) {
                score -= 260;
            }
            if (count >= 2u) {
                if (inOutLiveness.demotedCwc != 0 && c.cwc == inOutLiveness.demotedCwc) {
                    score -= 500;
                }
                if (inOutLiveness.provenCwc != 0 && c.cwc == inOutLiveness.provenCwc &&
                    c.cwc != inOutLiveness.demotedCwc)
                {
                    score += 40;
                }
            }
            if (score > bestScore) {
                bestScore = score;
                bestIdx = i;
            }
        }
        return bestIdx;
    }

    // Wave 6 纯函数：仿真心跳驱动的 vt[44] 存活看门狗（替代旧版 18 渲染帧计数器）：
    //   - 仅当 TID_Sim 仿真心跳 (curSimHeartbeatTicks) 实际推进且当前 CWC 的 vt[44] 未推进时才累计停跳计数，
    //     彻底免疫暂停菜单 / Alt-Tab / 渲染掉帧引起的误降权；
    //   - 连续 stallSimTicksThreshold (默认 4 次仿真步进，~0.08–0.10s) 停跳后立即降权 activeCwc，返回 true。
    static inline bool UpdateMountedCwcLivenessWatchdog(
        uintptr_t activeCwc,
        bool hasMultipleWeapons,
        uint64_t curCwcTicks,
        uint64_t curSimHeartbeatTicks,
        MountedSeatLivenessState& inOutLiveness,
        uint32_t stallSimTicksThreshold = 4u) noexcept
    {
        if (!hasMultipleWeapons || activeCwc == 0) {
            inOutLiveness.watchedCwc = 0;
            inOutLiveness.lastCwcTicks = curCwcTicks;
            inOutLiveness.lastSimHeartbeatTicks = curSimHeartbeatTicks;
            inOutLiveness.stallSimTicks = 0;
            inOutLiveness.demotedCwc = 0;
            inOutLiveness.provenCwc = 0;
            return false;
        }

        if (activeCwc != inOutLiveness.watchedCwc) {
            inOutLiveness.watchedCwc = activeCwc;
            inOutLiveness.lastCwcTicks = curCwcTicks;
            inOutLiveness.lastSimHeartbeatTicks = curSimHeartbeatTicks;
            inOutLiveness.stallSimTicks = 0;
            return false;
        }

        if (curCwcTicks != inOutLiveness.lastCwcTicks) {
            inOutLiveness.lastCwcTicks = curCwcTicks;
            inOutLiveness.lastSimHeartbeatTicks = curSimHeartbeatTicks;
            inOutLiveness.stallSimTicks = 0;
            inOutLiveness.provenCwc = activeCwc;
            if (inOutLiveness.demotedCwc == activeCwc) {
                inOutLiveness.demotedCwc = 0;
            }
            return false;
        }

        if (curSimHeartbeatTicks < inOutLiveness.lastSimHeartbeatTicks) {
            inOutLiveness.lastSimHeartbeatTicks = curSimHeartbeatTicks;
            inOutLiveness.stallSimTicks = 0;
            return false;
        }

        if (curSimHeartbeatTicks > inOutLiveness.lastSimHeartbeatTicks) {
            inOutLiveness.lastSimHeartbeatTicks = curSimHeartbeatTicks;
            const uint32_t threshold = (stallSimTicksThreshold >= 1u) ? stallSimTicksThreshold : 4u;
            if (++inOutLiveness.stallSimTicks >= threshold) {
                inOutLiveness.demotedCwc = activeCwc;
                if (inOutLiveness.provenCwc == activeCwc) {
                    inOutLiveness.provenCwc = 0;
                }
                inOutLiveness.stallSimTicks = 0;
                return true;
            }
        }
        return false;
    }

    // =========================================================================
    // Wave 11 纯函数库：支援兵迫击炮 1P 操炮/跟弹眨眼状态机 + 侦察兵光学狙击镜/潜望镜分类与光路几何
    // =========================================================================
    struct MortarRuntimeState {
        uintptr_t entryPtr = 0;
        float entryGraceTimerSec = 0.0f;
        bool latchedAnchor = false;
        DirectX::XMFLOAT3 baseWorldPos{ 0.0f, 0.0f, 0.0f };
        DirectX::XMFLOAT3 initialGroundCamPos{ 0.0f, 0.0f, 0.0f };
        float baseYawRad = 0.0f;
        bool inShellCamera = false;
        float timeSinceLastShotSec = 999.0f;
        float postFirePreBlinkTimerSec = 0.0f;
        float blinkHoldTimerSec = 0.0f;
        float blinkFadeAlpha = 0.0f;
    };

    struct InfantryOpticsClassification {
        bool hasMagnifiedRifleScope = false;
        bool isTrenchPeriscopeOrBinoculars = false;
        bool isElevatedTrenchPeriscope = false;
        int32_t sightType = 0;
        float zoomFovDeg = 55.0f;
        float magnification = 1.0f;
    };

    static inline bool ContainsAsciiCaseInsensitive(const char* haystack, const char* needle) noexcept {
        if (!haystack || !needle || needle[0] == '\0') return false;
        for (size_t i = 0; haystack[i] != '\0'; ++i) {
            size_t j = 0;
            while (needle[j] != '\0' && haystack[i + j] != '\0') {
                char a = haystack[i + j];
                char b = needle[j];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
                if (a != b) break;
                ++j;
            }
            if (needle[j] == '\0') return true;
        }
        return false;
    }

    static inline bool IsDeployedMortarMetadata(
        const char* vehTypeStr,
        const char* vehNameSid,
        const char* activeWeaponDmgName) noexcept
    {
        return ContainsAsciiCaseInsensitive(vehTypeStr, "mortar") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "mortar") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "mortar");
    }

    // 计算支援兵迫击炮第一人称跪姿中立眼位（位于炮座底盘正后方 backOffsetMeters=0.52m、跪姿眼高 eyeHeightMeters=0.96m）
    static inline DirectX::XMFLOAT3 ComputeMortar1pKneelingEyePos(
        const DirectX::XMFLOAT3& mortarBasePos,
        float mortarYawRad,
        float backOffsetMeters = 0.52f,
        float eyeHeightMeters = 0.96f) noexcept
    {
        // 在 OpenXR / 寒霜相机水平偏航约定下，前向为 (-sin(yaw), 0, -cos(yaw))，后方为 (+sin(yaw), 0, +cos(yaw))
        const float backX = std::sin(mortarYawRad);
        const float backZ = std::cos(mortarYawRad);
        return DirectX::XMFLOAT3(
            mortarBasePos.x + backX * backOffsetMeters,
            mortarBasePos.y + eyeHeightMeters,
            mortarBasePos.z + backZ * backOffsetMeters);
    }

    // 推进迫击炮“地面第一人称（随右摇杆绕炮座同步公转） <-> 空中炮弹跟随镜头”状态机与中心扩散虹膜过渡
    //   - isVehicleIndirectArtillery == false (支援兵迫击炮)：
    //       彻底移除基于 initialGroundCamPos 水平距离 dxzCam > 2.40m 的误判（原版地面环绕相机半径 ~2.6m，旋转 >60° 水平位移可达 ~5.2m），
    //       严格以相对炮座底盘的真实高度抬升 dby > 3.40m（或开火窗口内高度+三维距离联合抬升 / UavCamera）识别升空跟弹镜头，
    //       并在地面操炮期间每帧同步 mortarLiveYawRad 令玩家跪姿机位与视角围绕炮座平滑公转！
    //   - isVehicleIndirectArtillery == true (陆海载具与固定重炮曲射火炮，如 Mark V 迫击炮坦克 / 火炮卡车迫击炮 / 装甲列车迫击炮 / BL 9.2)：
    //       利用 state.initialGroundCamPos 存储实时 1P 席位相机相对车体底盘的基准偏移 restOffset = incomingCamPos - mortarBasePos，
    //       爬坡/行驶百米始终同步更新 baseWorldPos 并平滑跟踪 restOffset（无论车体 2m 还是 12m 高，地面 elevAboveRest ≈ 0.0m），
    //       开火升空跟弹与落地回舱均触发完整 0.095s 黑屏保持 + 0.38s 中心扩散虹膜渐出！
    static inline void StepMortarShellCameraAndBlinkState(
        MortarRuntimeState& state,
        uintptr_t entryPtr,
        bool inDeployedMortar,
        bool firedShotThisTick,
        const DirectX::XMFLOAT3& incomingCamPos,
        const DirectX::XMFLOAT3& mortarBasePos,
        float mortarLiveYawRad,
        float dtSeconds,
        bool isUavOrProjectileCamera = false,
        bool isVehicleIndirectArtillery = false) noexcept
    {
        const float dt = (std::isfinite(dtSeconds) && dtSeconds > 0.0f) ? (std::min)(dtSeconds, 0.20f) : 0.0111f;

        auto triggerBlinkCut = [&]() noexcept {
            state.blinkFadeAlpha = 1.0f;
            state.blinkHoldTimerSec = 0.095f;
            state.postFirePreBlinkTimerSec = 0.0f;
        };

        auto stepBlinkTimers = [&]() noexcept {
            if (state.blinkHoldTimerSec > 0.0f) {
                state.blinkHoldTimerSec = (std::max)(0.0f, state.blinkHoldTimerSec - dt);
                state.blinkFadeAlpha = 1.0f;
            } else if (state.postFirePreBlinkTimerSec > 0.0f) {
                state.postFirePreBlinkTimerSec = (std::max)(0.0f, state.postFirePreBlinkTimerSec - dt);
                state.blinkFadeAlpha = (std::min)(1.0f, state.blinkFadeAlpha + dt * 4.2f);
            } else if (state.blinkFadeAlpha > 0.0f) {
                // 0.38s 平滑中心扩散虹膜渐出 (Iris-Open reveal)
                state.blinkFadeAlpha = (std::max)(0.0f, state.blinkFadeAlpha - dt / 0.38f);
            }
        };

        if (!inDeployedMortar) {
            if (state.latchedAnchor && state.entryGraceTimerSec > 0.0f) {
                if (state.inShellCamera) {
                    state.inShellCamera = false;
                    triggerBlinkCut();
                }
                state.entryGraceTimerSec = (std::max)(0.0f, state.entryGraceTimerSec - dt);
                state.timeSinceLastShotSec = (std::min)(999.0f, state.timeSinceLastShotSec + dt);
                stepBlinkTimers();
                if (state.entryGraceTimerSec <= 0.0f && state.blinkFadeAlpha <= 0.001f) {
                    state = MortarRuntimeState{};
                }
            } else {
                state = MortarRuntimeState{};
            }
            return;
        }

        const bool sameEntry = state.latchedAnchor && (entryPtr != 0) && (state.entryPtr == entryPtr);
        if (isVehicleIndirectArtillery) {
            const DirectX::XMFLOAT3 curRestOffset(
                incomingCamPos.x - mortarBasePos.x,
                incomingCamPos.y - mortarBasePos.y,
                incomingCamPos.z - mortarBasePos.z);
            if (!sameEntry) {
                state.entryPtr = entryPtr;
                state.baseWorldPos = mortarBasePos;
                state.initialGroundCamPos = curRestOffset;
                state.baseYawRad = mortarLiveYawRad;
                state.latchedAnchor = true;
                state.inShellCamera = false;
                state.timeSinceLastShotSec = 999.0f;
                state.postFirePreBlinkTimerSec = 0.0f;
            } else if (std::isfinite(mortarBasePos.x) && std::isfinite(mortarBasePos.y) && std::isfinite(mortarBasePos.z)) {
                state.baseWorldPos = mortarBasePos;
            }
            state.entryGraceTimerSec = 0.45f;
            if (firedShotThisTick) {
                state.timeSinceLastShotSec = 0.0f;
            } else {
                state.timeSinceLastShotSec = (std::min)(999.0f, state.timeSinceLastShotSec + dt);
            }

            const DirectX::XMFLOAT3 restEyePos(
                state.baseWorldPos.x + state.initialGroundCamPos.x,
                state.baseWorldPos.y + state.initialGroundCamPos.y,
                state.baseWorldPos.z + state.initialGroundCamPos.z);
            const float rdx = incomingCamPos.x - restEyePos.x;
            const float rdy = incomingCamPos.y - restEyePos.y;
            const float rdz = incomingCamPos.z - restEyePos.z;
            const float elevAboveRest = rdy;
            const float dxzRest = std::hypot(rdx, rdz);
            const float distRest = std::sqrt(rdx * rdx + rdy * rdy + rdz * rdz);

            const bool recentShotWindow = (state.timeSinceLastShotSec <= 14.0f);
            const bool prevShellCam = state.inShellCamera;
            if (!state.inShellCamera) {
                if (isUavOrProjectileCamera ||
                    (recentShotWindow &&
                     (elevAboveRest > 2.40f ||
                      (elevAboveRest > 1.40f && (dxzRest > 3.80f || distRest > 4.40f)))) ||
                    (elevAboveRest > 4.20f && distRest > 6.00f))
                {
                    state.inShellCamera = true;
                }
            } else {
                if (!isUavOrProjectileCamera &&
                    elevAboveRest < 1.30f &&
                    dxzRest < 3.20f &&
                    distRest < 3.60f)
                {
                    state.inShellCamera = false;
                }
            }

            if (sameEntry && !state.inShellCamera && !firedShotThisTick && state.timeSinceLastShotSec > 0.35f) {
                if (std::fabs(curRestOffset.y - state.initialGroundCamPos.y) < 1.30f) {
                    const float alpha = std::clamp(dt * 4.0f, 0.0f, 0.35f);
                    state.initialGroundCamPos.x += (curRestOffset.x - state.initialGroundCamPos.x) * alpha;
                    state.initialGroundCamPos.y += (curRestOffset.y - state.initialGroundCamPos.y) * alpha;
                    state.initialGroundCamPos.z += (curRestOffset.z - state.initialGroundCamPos.z) * alpha;
                } else if (state.timeSinceLastShotSec > 15.0f) {
                    state.initialGroundCamPos = curRestOffset;
                }
            }

            if (!state.inShellCamera && std::isfinite(mortarLiveYawRad)) {
                state.baseYawRad = mortarLiveYawRad;
            }

            if (state.inShellCamera != prevShellCam) {
                triggerBlinkCut();
            } else if (firedShotThisTick && !state.inShellCamera) {
                state.postFirePreBlinkTimerSec = 0.14f;
            }

            stepBlinkTimers();
            return;
        }

        if (!sameEntry) {
            state.entryPtr = entryPtr;
            state.baseWorldPos = mortarBasePos;
            state.initialGroundCamPos = incomingCamPos;
            state.baseYawRad = mortarLiveYawRad;
            state.latchedAnchor = true;
            state.inShellCamera = false;
            state.timeSinceLastShotSec = 999.0f;
            state.postFirePreBlinkTimerSec = 0.0f;
        } else {
            const float bdx = mortarBasePos.x - state.baseWorldPos.x;
            const float bdy = mortarBasePos.y - state.baseWorldPos.y;
            const float bdz = mortarBasePos.z - state.baseWorldPos.z;
            if ((bdx * bdx + bdy * bdy + bdz * bdz) < (1.5f * 1.5f)) {
                state.baseWorldPos = mortarBasePos;
            }
        }
        state.entryGraceTimerSec = 0.45f;
        if (firedShotThisTick) {
            state.timeSinceLastShotSec = 0.0f;
        } else {
            state.timeSinceLastShotSec = (std::min)(999.0f, state.timeSinceLastShotSec + dt);
        }

        const float dbx = incomingCamPos.x - state.baseWorldPos.x;
        const float dby = incomingCamPos.y - state.baseWorldPos.y;
        const float dbz = incomingCamPos.z - state.baseWorldPos.z;
        const float distXZFromBase = std::sqrt(dbx * dbx + dbz * dbz);
        const float distFromBase   = std::sqrt(dbx * dbx + dby * dby + dbz * dbz);

        // 原版迫击炮地面第三人称环绕相机恒定在 dby ≈ 1.3m..1.8m, distXZ ≈ 2.2m..3.2m 圆周上公转；
        // 仅当真正升空跟弹（UavCamera，或垂直抬升 > 3.40m，或开火后垂直 > 2.45m 且离底座 > 5.40m）才切入跟弹镜头！
        const bool recentShotWindow = (state.timeSinceLastShotSec <= 14.0f);
        const bool prevShellCam = state.inShellCamera;
        if (!state.inShellCamera) {
            if (isUavOrProjectileCamera ||
                dby > 3.40f ||
                (recentShotWindow && dby > 2.45f && (distXZFromBase > 4.60f || distFromBase > 5.40f)))
            {
                state.inShellCamera = true;
            }
        } else {
            if (!isUavOrProjectileCamera && dby < 2.15f && distXZFromBase < 3.90f && distFromBase < 4.50f) {
                state.inShellCamera = false;
            }
        }

        // 地面第一人称期间：跪姿机位与基准朝向围绕炮座随右摇杆（mortarLiveYawRad）实时同步公转！
        if (!state.inShellCamera && std::isfinite(mortarLiveYawRad)) {
            state.baseYawRad = mortarLiveYawRad;
        }

        if (state.inShellCamera != prevShellCam) {
            triggerBlinkCut();
        } else if (firedShotThisTick && !state.inShellCamera) {
            state.postFirePreBlinkTimerSec = 0.14f;
        }

        stepBlinkTimers();
    }

    // 寒霜标准 55° 垂直基准正切放大倍率换算：M = tan(27.5°) / tan(zoomFovDeg / 2)
    // 与《战地 1》配装界面 2.0x / 2.5x / 3.0x / 3.5x / 4.0x / 5.0x / 6.0x / 8.0x / 10.0x 严格一一对应！
    static inline float ComputeFrostbiteTangentMagnification(
        float zoomFovDeg,
        float minMag = 1.0f,
        float maxMag = 12.0f) noexcept
    {
        constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
        const float clampedFov = std::clamp(std::isfinite(zoomFovDeg) ? zoomFovDeg : 55.0f, 3.0f, 65.0f);
        const float denom = std::tan(0.5f * clampedFov * kDegToRad);
        if (!(denom > 1e-4f)) return maxMag;
        const float refTan = std::tan(27.5f * kDegToRad); // 0.52056705f
        return std::clamp(refTan / denom, minMag, maxMag);
    }

    // 分类全兵种管状光学倍镜 (Marksman/Sniper/Patrol/Telescopic/Suppressive) vs 机瞄/反射透镜 (Factory/Infantry/Trench/Storm/Optical/Carbine)
    // vs 战壕潜望镜/战役望远镜（严格排除侦察兵无镜步枪与信号弹 FlareGun！）
    static inline InfantryOpticsClassification ClassifyInfantryWeaponOptics(
        bool isFirearmWeapon,
        bool isOneHandedWeapon,
        bool isMultiPelletShotgun,
        int32_t rawWeaponClass,
        int32_t ammoMagCapacity,
        const char* assetOrUnlockName,
        const char* damageGiverName,
        int32_t zoomSightType,
        float effectiveZoomFovDeg,
        bool /*enableBreathControl*/,
        bool fadeToBlackInZoomTransition,
        bool allowPeekOverCover,
        bool /*useDetailedRangeMeterQuery*/,
        float /*maxRangeMeterDistance*/,
        bool useWeaponMeshZoom1p = true) noexcept
    {
        InfantryOpticsClassification res{};
        res.sightType = zoomSightType;
        const float validZoomFov = (std::isfinite(effectiveZoomFovDeg) && effectiveZoomFovDeg >= 3.0f && effectiveZoomFovDeg <= 65.0f)
            ? effectiveZoomFovDeg
            : 55.0f;
        res.zoomFovDeg = validZoomFov;

        const bool isFlareOrLauncher =
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "flare") ||
            ContainsAsciiCaseInsensitive(damageGiverName, "flare") ||
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "gasmask") ||
            ContainsAsciiCaseInsensitive(damageGiverName, "gasmask") ||
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "mortar") ||
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "crossbow") ||
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "grenade") ||
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "rocket");

        const bool nameIsPeriscope =
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "periscope") ||
            ContainsAsciiCaseInsensitive(damageGiverName, "periscope");
        const bool nameIsBinocular =
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "binocular") ||
            ContainsAsciiCaseInsensitive(damageGiverName, "binocular") ||
            ContainsAsciiCaseInsensitive(assetOrUnlockName, "spottingscope") ||
            ContainsAsciiCaseInsensitive(damageGiverName, "spottingscope");

        // 严格限定只有真正的战壕潜望镜 (TrenchPeriscope / AllowPeekOverCover) 与战役望远镜 (Binoculars) 进入双筒潜望镜模式，
        // 彻底剔除信号弹 (FlareGun) 等带测距默认字段的普通配备！
        const bool isGadgetRangefinder =
            !isFlareOrLauncher &&
            rawWeaponClass != 3 /* exclude AT Rocket Gun */ &&
            (nameIsPeriscope || nameIsBinocular || (!isFirearmWeapon && allowPeekOverCover && ammoMagCapacity <= 0));

        if (isGadgetRangefinder) {
            res.isTrenchPeriscopeOrBinoculars = true;
            res.isElevatedTrenchPeriscope = nameIsPeriscope || allowPeekOverCover;
            const float effFov = (validZoomFov <= 42.0f) ? validZoomFov : 11.5f;
            res.zoomFovDeg = effFov;
            res.magnification = ComputeFrostbiteTangentMagnification(effFov, 2.0f, 12.0f);
            return res;
        }

        // 全兵种枪械（医疗/支援/侦察/突击）管状高倍镜判定：
        //   - SightType_Magnifier(2) / SightType_MediumRange(5) / SightType_LongRange(6) -> 管状倍镜触发单眼开镜；
        //   - SightType_IronSights(3) / SightType_ShortRange(4, "光学瞄具 Optical / 卡宾 Carbine") -> 严格保持 1:1 裸眼举枪瞄准！
        //   - 决不使用 base SoldierWeaponData::EnableBreathControl（侦察兵步兵/战壕机瞄步枪同样拥有屏息标记）！
        if (!isFlareOrLauncher && isFirearmWeapon && !isOneHandedWeapon && !isMultiPelletShotgun && rawWeaponClass != 3) {
            const bool nameForcesIronOrReflex =
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_infantry") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_factory") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_trench") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_storm") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_optical") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_lens") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_reddot") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_carbine") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_lowweight") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_experimental") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_backbored") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_sweeper") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_defensive") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_hunter") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_slug") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_wep_pedersen") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_wep_accuracy") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_wep_stability") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_wep_range") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_irons") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_radiumsights") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_buckhorn") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_peepsight") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_aasight") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_lattey");

            const bool nameIndicatesTubeScope =
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_scope") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_wep_scope") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_bipodscope") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_suppression") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_suppressive") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_sniper") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_marksman") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_patrol") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_telescopic") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_silenced") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_sharpshooter") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_spscope") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_spsilencer") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_wep_long") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_wep_medrange") ||
                ContainsAsciiCaseInsensitive(assetOrUnlockName, "_splongrange");

            const bool sightIsTelescopic =
                (zoomSightType == 2 /*SightType_Magnifier*/ ||
                 zoomSightType == 5 /*SightType_MediumRange*/ ||
                 zoomSightType == 6 /*SightType_LongRange*/);
            const bool sightIsIronOrReflex =
                (zoomSightType == 3 /*SightType_IronSights*/ ||
                 zoomSightType == 4 /*SightType_ShortRange*/);

            // 在《战地 1》中：机瞄 FOV >= 29.18° (1.0x..2.0x)，2.5x 光学反射透镜 (Optical/Carbine) 最低 FOV 为 23.53°，
            // 而全兵种管状光学倍镜 (2.5x..10.0x) 均 <= 23.6°（默认 >= 3.0x 均 <= 19.72°），因此 <= 22.8° 物理视场角可直接确认为管状高倍镜！
            const bool isTubeScope =
                sightIsTelescopic ||
                (!sightIsIronOrReflex && !nameForcesIronOrReflex &&
                 (nameIndicatesTubeScope ||
                  (validZoomFov <= 22.8f) ||
                  ((fadeToBlackInZoomTransition || !useWeaponMeshZoom1p) && validZoomFov <= 24.5f)));

            if (isTubeScope) {
                res.hasMagnifiedRifleScope = true;
                const float effFov = (validZoomFov <= 38.0f) ? validZoomFov : 14.83f; // 14.83° = 4.0x
                res.zoomFovDeg = effFov;
                res.magnification = ComputeFrostbiteTangentMagnification(effFov, 2.0f, 12.0f);
            }
        }
        return res;
    }

    // 光学倍率转引擎对称渲染半视场角：tan(renderHalfFov) = tan(eyepieceHalfAngle) / magnification
    // 确保在头显表观半角 eyepieceHalfAngle (步枪镜 ~0.39 rad / 潜望镜 ~0.72 rad) 的目镜窗口内呈现严格 1:1 的 M 倍视网膜角放大率！
    static inline float ComputeOpticalScopeRenderHalfAngleRad(
        float eyepieceApparentHalfAngleRad,
        float magnification) noexcept
    {
        const float safeEyeHalf = std::clamp(eyepieceApparentHalfAngleRad, 0.12f, 0.85f);
        const float safeMag = std::clamp(magnification, 1.0f, 20.0f);
        return std::atan(std::tan(safeEyeHalf) / safeMag);
    }

    // Wave 11.3 纯函数：战壕潜望镜 (U_TrPeriscope) / 望远镜 1P 视觉模型绕局部 +Y 轴 180° 偏航翻转
    //   实机截图与骨骼实锤：U_TrPeriscope 的 Wep_Root(+Z) 朝向玩家目镜端、(-Z) 朝向顶部双物镜端（与普通枪械 +Z=枪口 恰好相差 180°），
    //   直接套用枪械矩阵会导致目镜朝前、物镜朝自己且右手腕外翻 180°；
    //   绕局部 +Y 轴旋转 180° (row0 = -row0, row1 = +row1, row2 = -row2, det = +1) 即可令目镜正对玩家、物镜朝向战场且手腕零扭曲，
    //   同时保持 m_shootSpace / 索敌射线前向不变！
    static inline DirectX::XMFLOAT4X4 FlipFrostbiteWeaponMatrixYaw180(
        const DirectX::XMFLOAT4X4& fbMat) noexcept
    {
        DirectX::XMFLOAT4X4 out = fbMat;
        out._11 = -fbMat._11; out._12 = -fbMat._12; out._13 = -fbMat._13; out._14 = 0.0f;
        out._21 =  fbMat._21; out._22 =  fbMat._22; out._23 =  fbMat._23; out._24 = 0.0f;
        out._31 = -fbMat._31; out._32 = -fbMat._32; out._33 = -fbMat._33; out._34 = 0.0f;
        out._41 =  fbMat._41; out._42 =  fbMat._42; out._43 =  fbMat._43; out._44 = 0.0f;
        return out;
    }

    // Wave 11.3 纯函数：纯扳机开镜时，按左右眼到瞄准镜光轴 (grip + 8.8cm*up + t*fwd) 的垂直距离就近选择主瞄准眼 (0=左眼, 1=右眼)，
    //   无任何空间距离拒绝阈值（无论玩家在胸前还是贴腮按下左扳机均 100% 可靠选眼锁存）！
    static inline uint8_t PickClosestAimingEyeForScope(
        const DirectX::XMFLOAT3& leftEyePos,
        const DirectX::XMFLOAT3& rightEyePos,
        const DirectX::XMFLOAT3& weaponGripPos,
        const DirectX::XMFLOAT3& weaponForward,
        const DirectX::XMFLOAT3& weaponUp,
        uint8_t prevAimingEyeIdx = 1u,
        bool applyHysteresis = false) noexcept
    {
        const float upLen = std::sqrt(
            weaponUp.x * weaponUp.x +
            weaponUp.y * weaponUp.y +
            weaponUp.z * weaponUp.z);
        const DirectX::XMFLOAT3 up = (std::isfinite(upLen) && upLen > 1e-4f)
            ? DirectX::XMFLOAT3(weaponUp.x / upLen, weaponUp.y / upLen, weaponUp.z / upLen)
            : DirectX::XMFLOAT3(0.0f, 1.0f, 0.0f);

        const DirectX::XMFLOAT3 sightOrigin(
            weaponGripPos.x + up.x * 0.088f,
            weaponGripPos.y + up.y * 0.088f,
            weaponGripPos.z + up.z * 0.088f);

        const float fwdLen = std::sqrt(
            weaponForward.x * weaponForward.x +
            weaponForward.y * weaponForward.y +
            weaponForward.z * weaponForward.z);
        const DirectX::XMFLOAT3 fwd = (std::isfinite(fwdLen) && fwdLen > 1e-4f)
            ? DirectX::XMFLOAT3(weaponForward.x / fwdLen, weaponForward.y / fwdLen, weaponForward.z / fwdLen)
            : DirectX::XMFLOAT3(0.0f, 0.0f, -1.0f);

        auto perpDistToAxis = [&](const DirectX::XMFLOAT3& eyePos) noexcept -> float {
            const float vx = eyePos.x - sightOrigin.x;
            const float vy = eyePos.y - sightOrigin.y;
            const float vz = eyePos.z - sightOrigin.z;
            const float along = vx * fwd.x + vy * fwd.y + vz * fwd.z;
            const float px = vx - fwd.x * along;
            const float py = vy - fwd.y * along;
            const float pz = vz - fwd.z * along;
            return std::sqrt(px * px + py * py + pz * pz);
        };

        const float perpL = perpDistToAxis(leftEyePos);
        const float perpR = perpDistToAxis(rightEyePos);
        const float biasL = (applyHysteresis && prevAimingEyeIdx == 0u) ? -0.008f : 0.0f;
        const float biasR = (applyHysteresis && prevAimingEyeIdx == 1u) ? -0.008f : 0.0f;
        return ((perpL + biasL) < (perpR + biasR)) ? 0u : 1u;
    }

    // 自动判定玩家将带镜步枪/机枪贴近左眼(0)还是右眼(1)，并结合左扳机/双手自然举枪上眼与迟滞阈值输出单眼开镜激活态
    static inline bool SelectDominantAimingEyeAndEvaluateScope(
        const DirectX::XMFLOAT3& leftEyePos,
        const DirectX::XMFLOAT3& rightEyePos,
        const DirectX::XMFLOAT3& weaponGripPos,
        const DirectX::XMFLOAT3& weaponForward,
        const DirectX::XMFLOAT3& weaponUp,
        bool leftTriggerHeld,
        bool wasScopeActive,
        uint8_t prevAimingEyeIdx,
        uint8_t& outAimingEyeIdx) noexcept
    {
        const float upLen = std::sqrt(
            weaponUp.x * weaponUp.x +
            weaponUp.y * weaponUp.y +
            weaponUp.z * weaponUp.z);
        const DirectX::XMFLOAT3 up = (std::isfinite(upLen) && upLen > 1e-4f)
            ? DirectX::XMFLOAT3(weaponUp.x / upLen, weaponUp.y / upLen, weaponUp.z / upLen)
            : DirectX::XMFLOAT3(0.0f, 1.0f, 0.0f);

        // 一战步枪/轻机枪高位架设管状光学瞄准镜光轴中心约位于主握把上方 8.8cm (~8.5-10cm)
        const DirectX::XMFLOAT3 sightOrigin(
            weaponGripPos.x + up.x * 0.088f,
            weaponGripPos.y + up.y * 0.088f,
            weaponGripPos.z + up.z * 0.088f);

        const float fwdLen = std::sqrt(
            weaponForward.x * weaponForward.x +
            weaponForward.y * weaponForward.y +
            weaponForward.z * weaponForward.z);
        const DirectX::XMFLOAT3 fwd = (std::isfinite(fwdLen) && fwdLen > 1e-4f)
            ? DirectX::XMFLOAT3(weaponForward.x / fwdLen, weaponForward.y / fwdLen, weaponForward.z / fwdLen)
            : DirectX::XMFLOAT3(0.0f, 0.0f, -1.0f);

        auto evalEye = [&](const DirectX::XMFLOAT3& eyePos, float& outPerpDist, float& outDist3D) noexcept {
            const float vx = eyePos.x - sightOrigin.x;
            const float vy = eyePos.y - sightOrigin.y;
            const float vz = eyePos.z - sightOrigin.z;
            outDist3D = std::sqrt(vx * vx + vy * vy + vz * vz);
            const float along = vx * fwd.x + vy * fwd.y + vz * fwd.z;
            const float px = vx - fwd.x * along;
            const float py = vy - fwd.y * along;
            const float pz = vz - fwd.z * along;
            outPerpDist = std::sqrt(px * px + py * py + pz * pz);
        };

        float perpL = 99.0f, distL = 99.0f;
        float perpR = 99.0f, distR = 99.0f;
        evalEye(leftEyePos, perpL, distL);
        evalEye(rightEyePos, perpR, distR);

        // 8mm 轴向迟滞防左右眼临界抖动
        const float biasL = (wasScopeActive && prevAimingEyeIdx == 0) ? -0.008f : 0.0f;
        const float biasR = (wasScopeActive && prevAimingEyeIdx == 1) ? -0.008f : 0.0f;
        const uint8_t chosenEye = ((perpL + biasL) < (perpR + biasR)) ? 0u : 1u;
        outAimingEyeIdx = chosenEye;

        if (!leftTriggerHeld) {
            return false;
        }

        const float chosenPerp = (chosenEye == 0u) ? perpL : perpR;
        const float chosenDist = (chosenEye == 0u) ? distL : distR;
        const float chosenEyeY = (chosenEye == 0u) ? leftEyePos.y : rightEyePos.y;
        const float gripBelowEye = chosenEyeY - weaponGripPos.y;

        // 放宽开镜进入垂直轴偏差与握把落差（杜绝自然贴腮举枪或扣左扳机因过紧的径向阈值被误拒），同时放回腰际 (>=0.45m) 干净退镜！
        const float maxDist3D   = wasScopeActive ? 0.64f : 0.48f;
        const float maxPerpDist = wasScopeActive ? 0.44f : 0.28f;
        const float maxDropY    = wasScopeActive ? 0.43f : 0.31f;
        const float minDropY    = wasScopeActive ? -0.24f : -0.18f;

        return (chosenDist <= maxDist3D) &&
               (chosenPerp <= maxPerpDist) &&
               (gripBelowEye >= minDropY) &&
               (gripBelowEye <= maxDropY);
    }

    // 构建地平线零滚转稳定的光学物镜世界矩阵（row0=Right, row1=Up, row2=Back=-Forward, row3=LensWorldPos）
    static inline DirectX::XMFLOAT4X4 BuildHorizonLeveledOpticalCameraMatrix(
        const DirectX::XMFLOAT3& lensWorldPos,
        const DirectX::XMFLOAT3& forwardDirWorld,
        float stereoIpdOffsetMeters = 0.0f) noexcept
    {
        using namespace DirectX;
        XMVECTOR fwd = XMVectorSet(forwardDirWorld.x, forwardDirWorld.y, forwardDirWorld.z, 0.0f);
        if (XMVectorGetX(XMVector3LengthSq(fwd)) < 1e-6f) {
            fwd = XMVectorSet(0.0f, 0.0f, -1.0f, 0.0f);
        } else {
            fwd = XMVector3Normalize(fwd);
        }

        const XMVECTOR worldUp = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        XMVECTOR right = XMVector3Cross(fwd, worldUp);
        if (XMVectorGetX(XMVector3LengthSq(right)) < 1e-4f) {
            right = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
            right = XMVector3Normalize(XMVectorSubtract(right, XMVectorScale(fwd, XMVectorGetX(XMVector3Dot(right, fwd)))));
        } else {
            right = XMVector3Normalize(right);
        }
        const XMVECTOR up   = XMVector3Normalize(XMVector3Cross(right, fwd));
        const XMVECTOR back = XMVectorNegate(fwd);
        const XMVECTOR pos  = XMVectorAdd(
            XMVectorSet(lensWorldPos.x, lensWorldPos.y, lensWorldPos.z, 1.0f),
            XMVectorScale(right, stereoIpdOffsetMeters));

        XMFLOAT4X4 out{};
        XMStoreFloat4x4(&out, XMMATRIX(
            XMVectorSetW(right, 0.0f),
            XMVectorSetW(up,    0.0f),
            XMVectorSetW(back,  0.0f),
            XMVectorSetW(pos,   1.0f)));
        return out;
    }

    // Wave 11.3 纯函数：构造开镜眼 Pass 的 1P 前景相机裁剪矩阵（不动 3D 世界相机，仅将前景相机沿前向 -row2 与上向 +row1 外移 +25.0m，
    //   使全部 1P 枪身/水冷套筒/拉机柄/手臂几何体落于前景近裁剪面后方被 GPU 硬件完整剔除，裸眼 Pass 原样返回零修改）！
    static inline DirectX::XMFLOAT4X4 ComputeOpticalForegroundCullCameraMatrix(
        const DirectX::XMFLOAT4X4& worldCamMat,
        bool isOpticalPass,
        float cullShiftMeters = 25.0f) noexcept
    {
        DirectX::XMFLOAT4X4 fg = worldCamMat;
        if (isOpticalPass) {
            fg._41 += (-fg._31 + fg._21) * cullShiftMeters;
            fg._42 += (-fg._32 + fg._22) * cullShiftMeters;
            fg._43 += (-fg._33 + fg._23) * cullShiftMeters;
        }
        return fg;
    }

    // =========================================================================
    // Wave 12 纯函数库：Phase 1 全量载具席位分类 (W1-W4 / D1-D3 + D4/D5 Stub)、
    // 光学瞄具几何分类、人类可进席位循环掩码、普季洛夫 180° 后炮塔翻转与 4 槽位铭牌
    // =========================================================================

    // 基于权威 EBX 元数据判定固定阵地/部署武器（彻底移除 maxPlayers == 1 误判单座战斗机/FT-17/火炮车/战马的缺陷！）
    static inline bool IsAuthoritativeStationaryVehicleMetadata(
        const char* vehCategoryIcon,
        const char* vehTypeStr,
        const char* vehNameSid,
        bool isHeavyStationaryFlag) noexcept
    {
        if (isHeavyStationaryFlag) {
            return true;
        }
        if (ContainsAsciiCaseInsensitive(vehCategoryIcon, "vehicles.stationary") ||
            ContainsAsciiCaseInsensitive(vehCategoryIcon, "fortressturret") ||
            ContainsAsciiCaseInsensitive(vehCategoryIcon, "stationary"))
        {
            return true;
        }
        // 显式排除全部移动载具（含所有 maxPlayers == 1 的单座飞机/FT-17/火炮车/战马与多座巨兽）
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "horse") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "horse") ||
            ContainsAsciiCaseInsensitive(vehCategoryIcon, "horse") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "plane") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "fighter") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "bomber") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "spad") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "camel") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "albatros") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "fokker") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "bristol") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "rumpler") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "halberstadt") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "salmson") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "gotha") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "caproni") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "dh10") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "dh_10") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "brandenburg") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "muromets") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "pigeon") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ft17") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ft_17") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ft-17") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "piercearrow") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "artillerytruck") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "markv") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "a7v") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "chamond") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "putilov") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "garford") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char-2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char_2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "armoredtrain") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "dreadnought") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ironduke") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "destroyer") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "hms_lance") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "zeppelin") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "airship") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "astratorres"))
        {
            return false;
        }
        return ContainsAsciiCaseInsensitive(vehTypeStr, "stationary") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "vickers") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "maxim") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "beckerm") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "fieldgun") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "fk96") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "fk_96") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "qf1") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "fortressturret") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "coastalcannon") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "sk45") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "ru_dago") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "bl9") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "siegegun") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "mortar") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "aa_gun") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "stationary") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "maxim") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "vickers") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "fk96") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "fieldgun") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "fortressturret") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "coastal") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "mortar") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "bl9") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "qf1");
    }

    // 判定曲射地图火炮武器/席位（覆盖支援兵迫击炮、BL 9.2 攻城炮、305mm 岸防巨炮、无畏舰 0/1 号主炮、装甲列车迫击炮、火炮车/Mark V 迫击炮槽）
    static inline bool IsIndirectArtilleryMetadata(
        const char* vehTypeStr,
        const char* vehNameSid,
        const char* activeWeaponDmgName,
        int32_t entryOrder = 0) noexcept
    {
        if (ContainsAsciiCaseInsensitive(activeWeaponDmgName, "mortar") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "indirect") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "bl9") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "siege") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "dreadnought") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "305mm") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "coastalgun"))
        {
            return true;
        }
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "bl9") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "bl9") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ru_dago") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "ru_dago"))
        {
            return true;
        }
        if ((ContainsAsciiCaseInsensitive(vehTypeStr, "ironduke") ||
             ContainsAsciiCaseInsensitive(vehTypeStr, "dreadnought") ||
             ContainsAsciiCaseInsensitive(vehNameSid, "dreadnought")) &&
            (entryOrder == 0 || entryOrder == 1))
        {
            return true;
        }
        if ((ContainsAsciiCaseInsensitive(vehTypeStr, "armoredtrain") ||
             ContainsAsciiCaseInsensitive(vehNameSid, "armoredtrain")) &&
            entryOrder == 0)
        {
            return true;
        }
        // 支援兵迫击炮（固定部署武器，非移动载具）
        if (IsAuthoritativeStationaryVehicleMetadata(nullptr, vehTypeStr, vehNameSid, false) &&
            (ContainsAsciiCaseInsensitive(vehTypeStr, "mortar") ||
             ContainsAsciiCaseInsensitive(vehNameSid, "mortar")))
        {
            return true;
        }
        return false;
    }

    // Wave 13 纯函数：识别原版 3P 飞行信鸽（单人战役信鸽、相机信鸽、圣沙蒙炮击召唤信鸽），严格排除圣沙蒙/伊利亚重轰本体车壳
    static inline bool IsWarPigeonVehicle(
        const char* vehTypeStr,
        const char* vehNameSid) noexcept
    {
        const bool hasPigeon =
            ContainsAsciiCaseInsensitive(vehTypeStr, "pigeon") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "pigeon");
        if (!hasPigeon) {
            return false;
        }
        const bool isExcludedHull =
            ContainsAsciiCaseInsensitive(vehTypeStr, "ilyamuromets") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "ilyamuromets") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "chamond") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "chamond");
        return !isExcludedHull;
    }

    // Wave 13 纯函数：识别全部固定翼飞机（单座战斗机/双座攻击机/三座轰炸机/四座重轰炸机），
    // 严格排除齐柏林/C 级飞艇（zeppelin/airship/astratorres）以及原版 3P 信鸽（IsWarPigeonVehicle）！
    static inline bool IsFixedWingAircraftVehicle(
        const char* vehCategoryIcon,
        const char* vehTypeStr,
        const char* vehNameSid,
        const char* inputConceptName) noexcept
    {
        if (IsWarPigeonVehicle(vehTypeStr, vehNameSid)) {
            return false;
        }
        const bool isAirship =
            ContainsAsciiCaseInsensitive(vehCategoryIcon, "airship") ||
            ContainsAsciiCaseInsensitive(vehCategoryIcon, "zeppelin") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "zeppelin") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "airship") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "astratorres") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "zeppelin") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "airship") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "astratorres");
        if (isAirship) {
            return false;
        }
        auto hasFixedWingToken = [](const char* s) noexcept -> bool {
            return ContainsAsciiCaseInsensitive(s, "spad") ||
                   ContainsAsciiCaseInsensitive(s, "camel") ||
                   ContainsAsciiCaseInsensitive(s, "albatros") ||
                   ContainsAsciiCaseInsensitive(s, "fokker") ||
                   ContainsAsciiCaseInsensitive(s, "bristol") ||
                   ContainsAsciiCaseInsensitive(s, "rumpler") ||
                   ContainsAsciiCaseInsensitive(s, "halberstadt") ||
                   ContainsAsciiCaseInsensitive(s, "salmson") ||
                   ContainsAsciiCaseInsensitive(s, "gotha") ||
                   ContainsAsciiCaseInsensitive(s, "caproni") ||
                   ContainsAsciiCaseInsensitive(s, "dh10") ||
                   ContainsAsciiCaseInsensitive(s, "dh_10") ||
                   ContainsAsciiCaseInsensitive(s, "brandenburg") ||
                   ContainsAsciiCaseInsensitive(s, "muromets") ||
                   ContainsAsciiCaseInsensitive(s, "plane") ||
                   ContainsAsciiCaseInsensitive(s, "fighter") ||
                   ContainsAsciiCaseInsensitive(s, "bomber") ||
                   ContainsAsciiCaseInsensitive(s, "attackplane");
        };
        return ContainsAsciiCaseInsensitive(inputConceptName, "airplane") ||
               ContainsAsciiCaseInsensitive(vehCategoryIcon, "plane") ||
               ContainsAsciiCaseInsensitive(vehCategoryIcon, "fighter") ||
               ContainsAsciiCaseInsensitive(vehCategoryIcon, "bomber") ||
               ContainsAsciiCaseInsensitive(vehCategoryIcon, "attackplane") ||
               hasFixedWingToken(vehTypeStr) ||
               hasFixedWingToken(vehNameSid);
    }

    // Wave 13 纯函数：判定固定翼飞机当前激活槽位是否为向下投弹武器（航弹/集束弹/战壕飞镖/空投水雷），
    // 严格排除正前方鱼雷/轰炸机杀手火箭/机炮/机枪/照明弹/维修/加速/照相/补给槽！
    static inline bool IsAircraftDownwardBombWeapon(const char* activeWeaponDmgName) noexcept {
        if (!activeWeaponDmgName || activeWeaponDmgName[0] == '\0') {
            return false;
        }
        if (ContainsAsciiCaseInsensitive(activeWeaponDmgName, "torpedo") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "killer") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "rocket") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "prieur") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "cannon") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "hmg") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "lmg") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "becker") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "flare") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "repair") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "speed") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "camera") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "supply") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "_mg") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, " mg"))
        {
            return false;
        }
        return ContainsAsciiCaseInsensitive(activeWeaponDmgName, "bomb") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "cluster") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "dart") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "250kg") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "125kg") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "50kg") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "10kg") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "navalmine");
    }

    // Wave 13 纯函数：判定固定翼飞机原版 Stance 2 腹部向下投弹镜相机 (#56) 是否激活：
    //   - 相机 RegularView.Mesh != nullptr，或传入相机前向 (-row2) 相对机身局部 +Up (hullCam.row1) 剧烈俯视 (dot < -0.60f，
    //     与飞机大坡度翻滚/筋斗无关，因为前向驾驶舱相机始终满足 dot(camFwd, hullUp) ≈ 0)。
    static inline bool IsAircraftBellyBombCameraActive(
        bool hasRegViewMesh,
        const DirectX::XMFLOAT4X4& hullCamMat,
        bool hasIncomingCam,
        const DirectX::XMFLOAT4X4& incomingCamMat) noexcept
    {
        if (hasRegViewMesh) {
            return true;
        }
        if (!hasIncomingCam) {
            return false;
        }
        const float camFwdX = -incomingCamMat._31;
        const float camFwdY = -incomingCamMat._32;
        const float camFwdZ = -incomingCamMat._33;
        const float camLen  = std::sqrt(camFwdX * camFwdX + camFwdY * camFwdY + camFwdZ * camFwdZ);

        const float hullUpX = hullCamMat._21;
        const float hullUpY = hullCamMat._22;
        const float hullUpZ = hullCamMat._23;
        const float hullLen = std::sqrt(hullUpX * hullUpX + hullUpY * hullUpY + hullUpZ * hullUpZ);

        if (!std::isfinite(camLen) || camLen < 1e-4f || !std::isfinite(hullLen) || hullLen < 1e-4f) {
            return false;
        }
        const float dotVal = (camFwdX * hullUpX + camFwdY * hullUpY + camFwdZ * hullUpZ) / (camLen * hullLen);
        return std::isfinite(dotVal) && (dotVal < -0.60f);
    }

    // Wave 17 纯函数：仅在固定翼飞机未按住 LT 的常态 1P 座舱视角中隐藏 #56 机腹相机遮罩网格；
    //   - 当玩家按住 LT 进入投弹镜 (aircraftDownwardBombSightActive == true) 或飞艇向下投弹镜时，
    //     必须保留原版 EnableCameraMesh = 1，直接渲染寒霜原版 3D 投弹分划网格与镜头框！
    static constexpr bool ShouldSuppressBombSightCameraMesh(
        bool isFixedWingPilot,
        bool isWarPigeon,
        bool isBellyBombCam,
        bool aircraftDownwardBombSightActive,
        bool inHoverAirshipPilot,
        bool airshipDownwardBombSightActive) noexcept
    {
        (void)inHoverAirshipPilot;
        (void)airshipDownwardBombSightActive;
        if (isWarPigeon) {
            return false;
        }
        if (isFixedWingPilot && isBellyBombCam && !aircraftDownwardBombSightActive) {
            return true;
        }
        return false;
    }

    // Wave 13 纯函数：将世界坐标点投影至载具相机基底 (row0=+Right, row1=+Up, row2=+Back, row3=Origin) 局部坐标
    static inline DirectX::XMFLOAT3 ExtractVehicleLocalPoint(
        const DirectX::XMFLOAT4X4& hullCamMat,
        const DirectX::XMFLOAT3& worldPt) noexcept
    {
        auto norm3 = [](float x, float y, float z, DirectX::XMFLOAT3 fallback) noexcept -> DirectX::XMFLOAT3 {
            const float len = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(len) || len < 1e-4f) return fallback;
            return DirectX::XMFLOAT3(x / len, y / len, z / len);
        };
        const DirectX::XMFLOAT3 R = norm3(hullCamMat._11, hullCamMat._12, hullCamMat._13, { 1.0f, 0.0f, 0.0f });
        const float dotUR = hullCamMat._21 * R.x + hullCamMat._22 * R.y + hullCamMat._23 * R.z;
        const DirectX::XMFLOAT3 U = norm3(
            hullCamMat._21 - dotUR * R.x,
            hullCamMat._22 - dotUR * R.y,
            hullCamMat._23 - dotUR * R.z,
            { 0.0f, 1.0f, 0.0f });
        DirectX::XMFLOAT3 B = norm3(
            R.y * U.z - R.z * U.y,
            R.z * U.x - R.x * U.z,
            R.x * U.y - R.y * U.x,
            { 0.0f, 0.0f, 1.0f });
        const float dotBRow2 = B.x * hullCamMat._31 + B.y * hullCamMat._32 + B.z * hullCamMat._33;
        if (std::isfinite(dotBRow2) && dotBRow2 < -1e-4f) {
            B.x = -B.x; B.y = -B.y; B.z = -B.z;
        }
        const float ox = std::isfinite(hullCamMat._41) ? hullCamMat._41 : 0.0f;
        const float oy = std::isfinite(hullCamMat._42) ? hullCamMat._42 : 0.0f;
        const float oz = std::isfinite(hullCamMat._43) ? hullCamMat._43 : 0.0f;
        const float dx = (std::isfinite(worldPt.x) ? worldPt.x : ox) - ox;
        const float dy = (std::isfinite(worldPt.y) ? worldPt.y : oy) - oy;
        const float dz = (std::isfinite(worldPt.z) ? worldPt.z : oz) - oz;
        return DirectX::XMFLOAT3(
            dx * R.x + dy * R.y + dz * R.z,
            dx * U.x + dy * U.y + dz * U.z,
            dx * B.x + dy * B.y + dz * B.z);
    }

    // Wave 13 纯函数：将载具局部坐标点还原至世界坐标（使用正交化后的 hullCamMat 3x3 行基 + row3 原点）
    static inline DirectX::XMFLOAT3 TransformVehicleLocalPointToWorld(
        const DirectX::XMFLOAT4X4& hullCamMat,
        const DirectX::XMFLOAT3& localPt) noexcept
    {
        auto norm3 = [](float x, float y, float z, DirectX::XMFLOAT3 fallback) noexcept -> DirectX::XMFLOAT3 {
            const float len = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(len) || len < 1e-4f) return fallback;
            return DirectX::XMFLOAT3(x / len, y / len, z / len);
        };
        const DirectX::XMFLOAT3 R = norm3(hullCamMat._11, hullCamMat._12, hullCamMat._13, { 1.0f, 0.0f, 0.0f });
        const float dotUR = hullCamMat._21 * R.x + hullCamMat._22 * R.y + hullCamMat._23 * R.z;
        const DirectX::XMFLOAT3 U = norm3(
            hullCamMat._21 - dotUR * R.x,
            hullCamMat._22 - dotUR * R.y,
            hullCamMat._23 - dotUR * R.z,
            { 0.0f, 1.0f, 0.0f });
        DirectX::XMFLOAT3 B = norm3(
            R.y * U.z - R.z * U.y,
            R.z * U.x - R.x * U.z,
            R.x * U.y - R.y * U.x,
            { 0.0f, 0.0f, 1.0f });
        const float dotBRow2 = B.x * hullCamMat._31 + B.y * hullCamMat._32 + B.z * hullCamMat._33;
        if (std::isfinite(dotBRow2) && dotBRow2 < -1e-4f) {
            B.x = -B.x; B.y = -B.y; B.z = -B.z;
        }
        const float ox = std::isfinite(hullCamMat._41) ? hullCamMat._41 : 0.0f;
        const float oy = std::isfinite(hullCamMat._42) ? hullCamMat._42 : 0.0f;
        const float oz = std::isfinite(hullCamMat._43) ? hullCamMat._43 : 0.0f;
        const float lx = std::isfinite(localPt.x) ? localPt.x : 0.0f;
        const float ly = std::isfinite(localPt.y) ? localPt.y : 0.0f;
        const float lz = std::isfinite(localPt.z) ? localPt.z : 0.0f;
        return DirectX::XMFLOAT3(
            ox + lx * R.x + ly * U.x + lz * B.x,
            oy + lx * R.y + ly * U.y + lz * B.y,
            oz + lx * R.z + ly * U.z + lz * B.z);
    }

    // Wave 13 纯函数：判定骑兵当前激活武器是否为马刀/长枪近战武器
    static inline bool IsCavalryMeleeWeaponName(const char* activeWeaponDmgName) noexcept {
        if (!activeWeaponDmgName || activeWeaponDmgName[0] == '\0') {
            return false;
        }
        return ContainsAsciiCaseInsensitive(activeWeaponDmgName, "saber") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "sabre") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "sword") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "lance") ||
               ContainsAsciiCaseInsensitive(activeWeaponDmgName, "melee");
    }

    // Wave 13 纯函数：将骑兵相对马身的左摇杆 (stickX, stickY) 逆旋至 ClientAimEntity 当前水平瞄准偏航空间，
    // 抵消原版 camrelativecontrol_horse 以瞄准/相机朝向解释 (ConceptMoveLR, ConceptMoveFB) 引起的侧向跑偏！
    static inline void TransformCavalryStickToAimRelative(
        float stickX,
        float stickY,
        float horseYawRad,
        float activeAimYawRad,
        float& outMoveLR,
        float& outMoveFB) noexcept
    {
        const float sx = std::isfinite(stickX) ? std::clamp(stickX, -1.0f, 1.0f) : 0.0f;
        const float sy = std::isfinite(stickY) ? std::clamp(stickY, -1.0f, 1.0f) : 0.0f;
        const float delta = (std::isfinite(horseYawRad) && std::isfinite(activeAimYawRad))
            ? (horseYawRad - activeAimYawRad)
            : 0.0f;
        const float c = std::cos(delta);
        const float s = std::sin(delta);
        outMoveLR = std::clamp(sx * c - sy * s, -1.0f, 1.0f);
        outMoveFB = std::clamp(sx * s + sy * c, -1.0f, 1.0f);
    }

    struct CavalryHeadLocalFilterState {
        bool initialized = false;
        DirectX::XMFLOAT3 smoothedLocalHead{ 0.0f, 2.22f, 0.14f }; // (Left, Up, Fwd) in horseHullFb 3D basis
    };

    // Wave 15 纯函数：将骑兵 310-骨 ant3 实时 Head 骨骼锚定进战马完整 3D 刚体局部空间 (L, U, F)：
    //   - 在马体局部空间以 2.8 Hz 低通剥离 3Hz 疾驰颠簸与挥刀晃头（衰减 ~85%），并限制在安全马鞍局部包络盒内；
    //   - 重建世界眼位时直接乘回“当帧未滤波”的完整三维马体矩阵 horseHullFb，做到上下陡坡与跨障跳跃 0.000m 延迟 1:1 跟随！
    static inline DirectX::XMFLOAT3 ComputeCavalryRiderHeadBoundEyeWorldPos(
        bool hasHorseHull3D,
        const DirectX::XMFLOAT4X4& horseHullFb,
        bool hasLiveRiderHeadWorld,
        const DirectX::XMFLOAT3& liveRiderHeadWorld,
        bool headIsNeckFallback,
        float dtSeconds,
        bool resetFilter,
        CavalryHeadLocalFilterState& ioState,
        float* outHorsePitchRad = nullptr) noexcept
    {
        auto norm3 = [](float x, float y, float z, DirectX::XMFLOAT3 fallback) noexcept -> DirectX::XMFLOAT3 {
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return fallback;
            const float lenSq = x * x + y * y + z * z;
            if (!std::isfinite(lenSq) || lenSq < 1e-6f) return fallback;
            const float inv = 1.0f / std::sqrt(lenSq);
            return DirectX::XMFLOAT3(x * inv, y * inv, z * inv);
        };

        const bool hullValid =
            hasHorseHull3D &&
            std::isfinite(horseHullFb._41) &&
            std::isfinite(horseHullFb._42) &&
            std::isfinite(horseHullFb._43);

        DirectX::XMFLOAT3 L(1.0f, 0.0f, 0.0f);
        DirectX::XMFLOAT3 U(0.0f, 1.0f, 0.0f);
        DirectX::XMFLOAT3 F(0.0f, 0.0f, 1.0f);
        DirectX::XMFLOAT3 O(0.0f, 0.0f, 0.0f);
        if (hullValid) {
            O = DirectX::XMFLOAT3(horseHullFb._41, horseHullFb._42, horseHullFb._43);
            L = norm3(horseHullFb._11, horseHullFb._12, horseHullFb._13, L);
            const float dotUL = horseHullFb._21 * L.x + horseHullFb._22 * L.y + horseHullFb._23 * L.z;
            U = norm3(
                horseHullFb._21 - dotUL * L.x,
                horseHullFb._22 - dotUL * L.y,
                horseHullFb._23 - dotUL * L.z,
                DirectX::XMFLOAT3(0.0f, 1.0f, 0.0f));
            F = norm3(
                L.y * U.z - L.z * U.y,
                L.z * U.x - L.x * U.z,
                L.x * U.y - L.y * U.x,
                DirectX::XMFLOAT3(0.0f, 0.0f, 1.0f));
            const float dotF = F.x * horseHullFb._31 + F.y * horseHullFb._32 + F.z * horseHullFb._33;
            if (std::isfinite(dotF) && dotF < -1e-4f) {
                F.x = -F.x; F.y = -F.y; F.z = -F.z;
            }
        }
        if (outHorsePitchRad) {
            *outHorsePitchRad = std::asin(std::clamp(F.y, -1.0f, 1.0f));
        }

        const DirectX::XMFLOAT3 defaultLocal(0.0f, 2.22f, 0.14f);
        DirectX::XMFLOAT3 targetLocal = ioState.initialized ? ioState.smoothedLocalHead : defaultLocal;
        if (hullValid &&
            hasLiveRiderHeadWorld &&
            std::isfinite(liveRiderHeadWorld.x) &&
            std::isfinite(liveRiderHeadWorld.y) &&
            std::isfinite(liveRiderHeadWorld.z))
        {
            const float rx = liveRiderHeadWorld.x - O.x;
            const float ry = liveRiderHeadWorld.y - O.y;
            const float rz = liveRiderHeadWorld.z - O.z;
            const float lx = rx * L.x + ry * L.y + rz * L.z;
            const float ly = (rx * U.x + ry * U.y + rz * U.z) + (headIsNeckFallback ? 0.18f : 0.08f);
            const float lz = (rx * F.x + ry * F.y + rz * F.z) + 0.06f;
            if (std::isfinite(lx) && std::isfinite(ly) && std::isfinite(lz) &&
                std::fabs(lx) <= 1.8f && ly >= 0.6f && ly <= 3.6f && std::fabs(lz) <= 2.2f)
            {
                targetLocal.x = std::clamp(lx, -0.55f, 0.55f);
                targetLocal.y = std::clamp(ly,  1.45f, 2.65f);
                targetLocal.z = std::clamp(lz, -0.65f, 0.85f);
            }
        }

        const float safeDt = (std::isfinite(dtSeconds) && dtSeconds > 0.0f)
            ? std::clamp(dtSeconds, 0.001f, 0.10f)
            : 0.0111f;
        const float dx = targetLocal.x - ioState.smoothedLocalHead.x;
        const float dy = targetLocal.y - ioState.smoothedLocalHead.y;
        const float dz = targetLocal.z - ioState.smoothedLocalHead.z;
        const float jumpSq = dx * dx + dy * dy + dz * dz;
        if (resetFilter || !ioState.initialized || !std::isfinite(jumpSq) || jumpSq > (1.50f * 1.50f)) {
            ioState.smoothedLocalHead = targetLocal;
            ioState.initialized = true;
        } else {
            // 马体局部坐标系下的高频颠簸低通滤波（~2.8 Hz 衰减 3 Hz 奔跑颠簸约 85%）
            const float alphaY  = 1.0f - std::exp(-2.8f * safeDt);
            const float alphaXZ = 1.0f - std::exp(-3.2f * safeDt);
            ioState.smoothedLocalHead.x += dx * alphaXZ;
            ioState.smoothedLocalHead.y += dy * alphaY;
            ioState.smoothedLocalHead.z += dz * alphaXZ;
        }

        if (!hullValid) {
            return (hasLiveRiderHeadWorld && std::isfinite(liveRiderHeadWorld.y))
                ? DirectX::XMFLOAT3(
                      liveRiderHeadWorld.x,
                      liveRiderHeadWorld.y + (headIsNeckFallback ? 0.18f : 0.08f),
                      liveRiderHeadWorld.z)
                : DirectX::XMFLOAT3(0.0f, 2.22f, 0.0f);
        }

        return DirectX::XMFLOAT3(
            O.x + ioState.smoothedLocalHead.x * L.x + ioState.smoothedLocalHead.y * U.x + ioState.smoothedLocalHead.z * F.x,
            O.y + ioState.smoothedLocalHead.x * L.y + ioState.smoothedLocalHead.y * U.y + ioState.smoothedLocalHead.z * F.y,
            O.z + ioState.smoothedLocalHead.x * L.z + ioState.smoothedLocalHead.y * U.z + ioState.smoothedLocalHead.z * F.z);
    }

    // Wave 16.1 常量与纯函数：骑兵长枪（U_Lance）贴合手柄物理握把/虎口轴（相对 -45° 手枪枪管轴上扬 +38°）
    //   - ant3 骨架中 U_Lance 的 2.5m 枪杆沿 Wep_Root 局部 +Y (row1) 建模；
    //   - 自然平举手柄（枪管轴 0°）时枪尖呈 +38° 斜向上提枪姿态；前压手腕 ~35°~40° 时枪尖水平朝前！
    static constexpr float kCavalryLanceHandleElevationDeg = 38.0f;

    static inline DirectX::XMFLOAT3 ComputeCavalryLanceTipDirectionFromXrAxes(
        const DirectX::XMFLOAT3& barrelForwardVec,
        const DirectX::XMFLOAT3& barrelUpVec,
        float handleElevationDeg = kCavalryLanceHandleElevationDeg) noexcept
    {
        const float fLen = std::sqrt(
            barrelForwardVec.x * barrelForwardVec.x +
            barrelForwardVec.y * barrelForwardVec.y +
            barrelForwardVec.z * barrelForwardVec.z);
        const float uLen = std::sqrt(
            barrelUpVec.x * barrelUpVec.x +
            barrelUpVec.y * barrelUpVec.y +
            barrelUpVec.z * barrelUpVec.z);
        if (!std::isfinite(fLen) || fLen < 1e-4f || !std::isfinite(uLen) || uLen < 1e-4f) {
            return DirectX::XMFLOAT3(0.0f, 0.0f, -1.0f);
        }
        const float fx = barrelForwardVec.x / fLen;
        const float fy = barrelForwardVec.y / fLen;
        const float fz = barrelForwardVec.z / fLen;
        const float ux = barrelUpVec.x / uLen;
        const float uy = barrelUpVec.y / uLen;
        const float uz = barrelUpVec.z / uLen;

        const float elevRad = std::clamp(handleElevationDeg, -45.0f, 85.0f) * (DirectX::XM_PI / 180.0f);
        const float c = std::cos(elevRad);
        const float s = std::sin(elevRad);
        DirectX::XMFLOAT3 tip(
            c * fx + s * ux,
            c * fy + s * uy,
            c * fz + s * uz);
        const float tLen = std::sqrt(tip.x * tip.x + tip.y * tip.y + tip.z * tip.z);
        if (!std::isfinite(tLen) || tLen < 1e-4f) {
            return DirectX::XMFLOAT3(fx, fy, fz);
        }
        return DirectX::XMFLOAT3(tip.x / tLen, tip.y / tLen, tip.z / tLen);
    }

    static inline DirectX::XMFLOAT3 ComputeCavalryLanceTipDirectionFromOpenXrWeaponMat(
        const DirectX::XMFLOAT4X4& xrWeaponMat,
        float handleElevationDeg = kCavalryLanceHandleElevationDeg) noexcept
    {
        return ComputeCavalryLanceTipDirectionFromXrAxes(
            DirectX::XMFLOAT3(-xrWeaponMat._31, -xrWeaponMat._32, -xrWeaponMat._33),
            DirectX::XMFLOAT3( xrWeaponMat._21,  xrWeaponMat._22,  xrWeaponMat._23),
            handleElevationDeg);
    }

    // 将标准寒霜武器矩阵 (row0=+Left, row1=+BarrelUp, row2=+BarrelFwd, det=+1) 转换为骑兵长枪 Wep_Root 目标矩阵：
    //   令 Wep_Root 局部 +Y (row1，即 2.5m 长枪枪尖轴) 严格指向手柄握把/虎口方向 (+38°)，同时保持 row0=+Left 零滚转扭曲与 det=+1！
    static inline DirectX::XMFLOAT4X4 BuildCavalryLanceFrostbiteWeaponMatrix(
        const DirectX::XMFLOAT4X4& fbBarrelWeaponMat,
        float handleElevationDeg = kCavalryLanceHandleElevationDeg) noexcept
    {
        DirectX::XMFLOAT3 leftV(fbBarrelWeaponMat._11, fbBarrelWeaponMat._12, fbBarrelWeaponMat._13);
        const float lLen = std::sqrt(leftV.x * leftV.x + leftV.y * leftV.y + leftV.z * leftV.z);
        if (!std::isfinite(lLen) || lLen < 1e-4f) {
            return fbBarrelWeaponMat;
        }
        leftV.x /= lLen; leftV.y /= lLen; leftV.z /= lLen;

        const DirectX::XMFLOAT3 tipDir = ComputeCavalryLanceTipDirectionFromXrAxes(
            DirectX::XMFLOAT3(fbBarrelWeaponMat._31, fbBarrelWeaponMat._32, fbBarrelWeaponMat._33),
            DirectX::XMFLOAT3(fbBarrelWeaponMat._21, fbBarrelWeaponMat._22, fbBarrelWeaponMat._23),
            handleElevationDeg);

        // 右手正交基: row2 = row0 x row1 (det = +1)
        DirectX::XMFLOAT3 row2(
            leftV.y * tipDir.z - leftV.z * tipDir.y,
            leftV.z * tipDir.x - leftV.x * tipDir.z,
            leftV.x * tipDir.y - leftV.y * tipDir.x);
        const float r2Len = std::sqrt(row2.x * row2.x + row2.y * row2.y + row2.z * row2.z);
        if (!std::isfinite(r2Len) || r2Len < 1e-4f) {
            return fbBarrelWeaponMat;
        }
        row2.x /= r2Len; row2.y /= r2Len; row2.z /= r2Len;

        // 反交正化 row1 = row2 x row0 确保严格正交
        DirectX::XMFLOAT3 row1(
            row2.y * leftV.z - row2.z * leftV.y,
            row2.z * leftV.x - row2.x * leftV.z,
            row2.x * leftV.y - row2.y * leftV.x);

        DirectX::XMFLOAT4X4 out{};
        out._11 = leftV.x; out._12 = leftV.y; out._13 = leftV.z; out._14 = 0.0f;
        out._21 = row1.x;  out._22 = row1.y;  out._23 = row1.z;  out._24 = 0.0f;
        out._31 = row2.x;  out._32 = row2.y;  out._33 = row2.z;  out._34 = 0.0f;
        out._41 = fbBarrelWeaponMat._41;
        out._42 = fbBarrelWeaponMat._42;
        out._43 = fbBarrelWeaponMat._43;
        out._44 = fbBarrelWeaponMat._44;
        return out;
    }

    // Wave 15 / 16 纯函数：判定右手骑枪（长枪 Lance）真实视觉枪尖向量是否指向马头前方端枪冲刺扇区
    //   默认 4 参调用按对称俯仰 ±maxPitchDeg；显式传入 minPitchDeg 时按非对称 [minPitchDeg, maxPitchDeg] 判定。
    static inline bool IsCavalryLanceCouchedForwardPose(
        const DirectX::XMFLOAT3& weaponForwardVec,
        const DirectX::XMFLOAT3& horseForwardXZ,
        float maxYawDeg = 45.0f,
        float maxPitchDeg = 42.0f,
        float minPitchDeg = std::numeric_limits<float>::quiet_NaN()) noexcept
    {
        if (!std::isfinite(weaponForwardVec.x) || !std::isfinite(weaponForwardVec.y) || !std::isfinite(weaponForwardVec.z) ||
            !std::isfinite(horseForwardXZ.x) || !std::isfinite(horseForwardXZ.z))
        {
            return false;
        }
        const float wLen = std::sqrt(
            weaponForwardVec.x * weaponForwardVec.x +
            weaponForwardVec.y * weaponForwardVec.y +
            weaponForwardVec.z * weaponForwardVec.z);
        const float hHorizLen = std::sqrt(
            horseForwardXZ.x * horseForwardXZ.x +
            horseForwardXZ.z * horseForwardXZ.z);
        if (!std::isfinite(wLen) || wLen < 1e-4f || !std::isfinite(hHorizLen) || hHorizLen < 1e-4f) {
            return false;
        }
        const float fx = weaponForwardVec.x / wLen;
        const float fy = weaponForwardVec.y / wLen;
        const float fz = weaponForwardVec.z / wLen;
        const float wHorizLen = std::sqrt(fx * fx + fz * fz);
        if (wHorizLen < 1e-3f) {
            return false;
        }
        constexpr float kDegToRad = DirectX::XM_PI / 180.0f;
        const float safeMaxPitchDeg = std::clamp(maxPitchDeg, 5.0f, 80.0f);
        const float safeMinPitchDeg = std::isfinite(minPitchDeg)
            ? std::clamp(minPitchDeg, -80.0f, safeMaxPitchDeg)
            : -safeMaxPitchDeg;
        const float safeMaxYawRad = std::clamp(maxYawDeg, 5.0f, 85.0f) * kDegToRad;
        const float pitchRad = std::atan2(fy, wHorizLen);
        if (pitchRad < safeMinPitchDeg * kDegToRad || pitchRad > safeMaxPitchDeg * kDegToRad) {
            return false;
        }
        const float hx = horseForwardXZ.x / hHorizLen;
        const float hz = horseForwardXZ.z / hHorizLen;
        const float yawDot = (fx / wHorizLen) * hx + (fz / wHorizLen) * hz;
        return yawDot >= std::cos(safeMaxYawRad);
    }

    // Wave 16 / 16.1 纯函数：识别服务端权威抛物线投掷物与低初速榴弹发射器（十字弓、反坦克手雷、手雷、枪榴弹等 GhostedProjectileEntityData）
    static inline bool IsParabolicWeaponOrThrowable(
        int32_t animBaseSet,
        int32_t rawWeaponClass,
        const char* assetOrDmgName) noexcept
    {
        if (assetOrDmgName && assetOrDmgName[0] != '\0') {
            if (ContainsAsciiCaseInsensitive(assetOrDmgName, "periscope") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "binocular") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "mortar") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "flare"))
            {
                return false;
            }
            if (ContainsAsciiCaseInsensitive(assetOrDmgName, "crossbow") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "grenade") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "atgren") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "incendiary") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "ugl") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "_rgl") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "rgl_") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "/rgl") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "riflegren") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "grenadelauncher") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "smoke_gl") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "frag_gl") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "he_gl") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "frag_launcher") ||
                ContainsAsciiCaseInsensitive(assetOrDmgName, "he_launcher"))
            {
                return true;
            }
        }
        if (animBaseSet == 2 /*wabsHgr*/ ||
            rawWeaponClass == 21 /*wcUgl*/ ||
            rawWeaponClass == 22 /*wcHgr*/ ||
            rawWeaponClass == 31 /*wcMortarStrike (U_Crossbow_HE/Frag)*/)
        {
            return true;
        }
        return false;
    }

    // Wave 16.1 纯函数：步兵 ShotConfigData / AimFollowEyeTransform 服务端权威同步策略：
    //   - 十字弓 (U_Crossbow_HE) 与手雷/反坦克手雷 (U_Grenade_AT) 均生成服务端权威 GhostedProjectileEntityData (ServerGrenadeEntity)；
    //     若将共享 .ebx ForceSpawnToCamera 或 AimFollowEyeTransform 置 0，本地 Server (UseExternalAimDir=0) 会回退至未对齐 3P 投掷动画骨并在高仰角擦碰胶囊体砸地！
    //   - 胸口快捷拉雷 (grenadeQuickThrowHmdActive == true)：恢复 ForceSpawnToCamera=1 + AimFollowEyeTransform=1，由 HMD 视线中心驱动；
    //   - 手持抛物线武器 (isParabolicThrowable == true)：同样恢复原版 ForceSpawnToCamera=1 + AimFollowEyeTransform=1，
    //     并将右手 6DoF 武器偏航+俯仰同步至 m_fpsAimer / aimingSim (+0x30/+0x34/+0x40/+0x44)，使客户端与本地服务端沿右手瞄准方向一致抛出原版抛物线；
    //   - 常规直射枪械 (BulletEntity)：保持 ForceSpawnToCamera=0, SpawnVisualAtWeaponBone=1, AimFollowEyeTransform=0 与客户端 m_shootSpace 直出，零回归！
    static inline void ResolveInfantryShotConfigPolicy(
        bool grenadeQuickThrowHmdActive,
        bool isParabolicThrowable,
        uint8_t origSpawnVisualAtWeaponBone,
        uint8_t& outForceSpawnToCam,
        uint8_t& outActiveForceSpawnToCam,
        uint8_t& outSpawnVisualAtBone,
        bool& outUseHmdCenterAim,
        bool& outSyncAimYawToWeapon,
        bool* outRestoreAimFollowEye = nullptr,
        uint8_t origForceSpawnToCam = 1u,
        uint8_t origActiveForceSpawnToCam = 1u) noexcept
    {
        if (grenadeQuickThrowHmdActive) {
            outUseHmdCenterAim       = true;
            outForceSpawnToCam       = (origForceSpawnToCam != 0u) ? origForceSpawnToCam : 1u;
            outActiveForceSpawnToCam = (origActiveForceSpawnToCam != 0u) ? origActiveForceSpawnToCam : 1u;
            outSpawnVisualAtBone     = origSpawnVisualAtWeaponBone;
            outSyncAimYawToWeapon    = false;
            if (outRestoreAimFollowEye) *outRestoreAimFollowEye = true;
            return;
        }
        if (isParabolicThrowable) {
            outUseHmdCenterAim       = false;
            outForceSpawnToCam       = (origForceSpawnToCam != 0u) ? origForceSpawnToCam : 1u;
            outActiveForceSpawnToCam = (origActiveForceSpawnToCam != 0u) ? origActiveForceSpawnToCam : 1u;
            outSpawnVisualAtBone     = origSpawnVisualAtWeaponBone;
            outSyncAimYawToWeapon    = true;
            if (outRestoreAimFollowEye) *outRestoreAimFollowEye = true;
            return;
        }
        outUseHmdCenterAim       = false;
        outForceSpawnToCam       = 0u;
        outActiveForceSpawnToCam = 0u;
        outSpawnVisualAtBone     = 1u;
        outSyncAimYawToWeapon    = false;
        if (outRestoreAimFollowEye) *outRestoreAimFollowEye = false;
    }

    // Wave 16.1 纯函数：对照未注入 VR 旋转前的原生 VeniceFPSCamera 前向分量 (camFwdY = -incomingCamMat._32)
    //   闭环校验 AimAssist / ClientSoldierAimingSimulation 的俯仰极性；若连续 >=3 帧观测到显著反向则自动翻转 invertPitch。
    static inline bool EvaluateAimPitchPolarityMismatch(
        float desiredAimDirY,
        float incomingCameraFwdY,
        uint32_t& inOutMismatchStreak,
        uint32_t requiredStreak = 3u) noexcept
    {
        if (!std::isfinite(desiredAimDirY) || !std::isfinite(incomingCameraFwdY) ||
            std::fabs(desiredAimDirY) < 0.18f || std::fabs(incomingCameraFwdY) < 0.10f)
        {
            if (std::isfinite(desiredAimDirY) && std::isfinite(incomingCameraFwdY) &&
                desiredAimDirY * incomingCameraFwdY > 0.025f)
            {
                inOutMismatchStreak = 0u;
            }
            return false;
        }
        if (desiredAimDirY * incomingCameraFwdY < -0.025f) {
            ++inOutMismatchStreak;
            if (inOutMismatchStreak >= (std::max)(1u, requiredStreak)) {
                inOutMismatchStreak = 0u;
                return true;
            }
        } else if (desiredAimDirY * incomingCameraFwdY > 0.025f) {
            inOutMismatchStreak = 0u;
        }
        return false;
    }

    // Wave 16.1 纯函数：迫击炮等全身体隐藏模式下判定某骨骼角色是否必须微缩隐藏（豁免根跳过骨与 Wep_* 武器子树骨！）
    static inline bool ShouldHideMountedBoneRole(
        uint8_t boneRole,
        bool hideAllBonesIncludingArms,
        bool hideArmsWalkedAway,
        float origScaleW) noexcept
    {
        // kMountedBoneSkip (0) 与 kMountedBoneWeaponSubtree (7, Wep_Root/Wep_* 迫击炮炮身与支架) 永远豁免，绝不微缩隐藏！
        if (boneRole == 0u /*kMountedBoneSkip*/ || boneRole == 7u /*kMountedBoneWeaponSubtree*/) {
            return false;
        }
        if (IsNativeZeroScaleBone(origScaleW)) {
            return false;
        }
        if (hideAllBonesIncludingArms) {
            return true;
        }
        const bool isHideBone = (boneRole == 1u /*kMountedBoneHide*/);
        const bool isArmBone  = (boneRole >= 2u /*kMountedBoneUpperArm*/ && boneRole <= 6u /*kMountedBoneHandChild*/);
        return isHideBone || (isArmBone && hideArmsWalkedAway);
    }

    // Wave 13 纯函数：计算战马第一人称防奔跑颠簸马鞍眼位锚点（严格脱离 ~3.5m 后的 3pstatichorsecamera！）
    //   - EBX 实锤 Horse_Aiming BaseOffset=(0,0,0) 位于马蹄地面高度，Entry[0] 马鞍位于 +1.95058m（骑手眼位 ≈ +2.25m）；
    //   - 优先使用 vehicleHullTransform（+0.18m 沿马身前向，+2.25m 竖直高度），回退 mountBaseTransform 同样使用 +0.18m / +2.25m；
    //   - 竖直 Y 使用 4.5 Hz 低通滤波（剥离 3 Hz ±0.20m 疾驰颠簸，同时平滑跟坡/跳跃；换座或跳变 >1.80m 时瞬间对齐）。
    static inline DirectX::XMFLOAT3 ComputeCavalrySaddleEyeWorldPos(
        bool hasMountBase,
        const DirectX::XMFLOAT4X4& mountBaseTransform,
        bool hasVehicleHull,
        const DirectX::XMFLOAT4X4& vehicleHullTransform,
        float horseYawRad,
        float dtSeconds,
        bool resetFilter,
        float& inOutSmoothedY) noexcept
    {
        const float safeYaw = std::isfinite(horseYawRad) ? horseYawRad : 0.0f;
        // 相机水平朝向约定 (XMMatrixRotationY(yaw)): Forward = -Row2 = (-sin(yaw), 0, -cos(yaw))
        const float horseFwdX = -std::sin(safeYaw);
        const float horseFwdZ = -std::cos(safeYaw);

        const bool mountBaseValid =
            hasMountBase &&
            std::isfinite(mountBaseTransform._41) &&
            std::isfinite(mountBaseTransform._42) &&
            std::isfinite(mountBaseTransform._43);
        const bool hullValid =
            hasVehicleHull &&
            std::isfinite(vehicleHullTransform._41) &&
            std::isfinite(vehicleHullTransform._42) &&
            std::isfinite(vehicleHullTransform._43);

        float anchorX = 0.0f;
        float anchorZ = 0.0f;
        float rawTargetY = 2.25f;
        if (hullValid) {
            anchorX = vehicleHullTransform._41 + horseFwdX * 0.18f;
            anchorZ = vehicleHullTransform._43 + horseFwdZ * 0.18f;
            rawTargetY = vehicleHullTransform._42 + 2.25f;
        } else if (mountBaseValid) {
            anchorX = mountBaseTransform._41 + horseFwdX * 0.18f;
            anchorZ = mountBaseTransform._43 + horseFwdZ * 0.18f;
            rawTargetY = mountBaseTransform._42 + 2.25f;
        }

        const float safeDt = (std::isfinite(dtSeconds) && dtSeconds > 0.0f)
            ? std::clamp(dtSeconds, 0.001f, 0.10f)
            : 0.0111f;
        if (resetFilter || !std::isfinite(inOutSmoothedY) || std::fabs(rawTargetY - inOutSmoothedY) > 1.80f) {
            inOutSmoothedY = rawTargetY;
        } else {
            const float alphaY = 1.0f - std::exp(-4.5f * safeDt);
            inOutSmoothedY += (rawTargetY - inOutSmoothedY) * alphaY;
        }

        return DirectX::XMFLOAT3(anchorX, inOutSmoothedY, anchorZ);
    }

    // Wave 12 / 12.1 / 13 核心纯函数：从权威 EBX 元数据与 1P 枪械/双手可见性分类 9 大 VR 席位原型 (W1-W4 / D1-D5)
    //   - W1_OpenPintle 仅在 hasVisible1pGunAndHands == true（即 AnimatedSoldierCamera && Show1pSoldierInEntry）且 !isDamped 时入选；
    //   - 全部封闭式/无 3D 枪械模型炮位（StaticCamera 或 !Show1pSoldierInEntry，含 Mark V/A7V/圣沙蒙/装甲车/普季洛夫/Char 2C/列车/舰船机枪与 AA）
    //     无论射速高低一律归入 W2_DampedTurret（右摇杆连续瞄准，绝不误走手部握把杠杆）！
    static inline VehicleSeatArchetype ClassifyVehicleSeatArchetype(
        const char* vehCategoryIcon,
        const char* vehTypeStr,
        const char* vehNameSid,
        bool isHeavyStationary,
        int32_t entryOrder,
        const char* inputConceptName,
        int32_t seatWeaponCount,
        bool isDamped,
        bool hasIndirectFireWeapon,
        int32_t /*maxPlayers*/,
        bool hasVisible1pGunAndHands = true) noexcept
    {
        // 1. 战马骑兵 (Horse) 严格归入 D5_CavalryRider，绝不误判为固定武器或坦克！
        if (ContainsAsciiCaseInsensitive(vehCategoryIcon, "horse") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "horse") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "horse") ||
            ContainsAsciiCaseInsensitive(inputConceptName, "horse"))
        {
            return VehicleSeatArchetype::D5_CavalryRider;
        }

        // 2. 权威固定阵地/部署武器 (Vickers/Maxim/Becker/QF1/FK96/Fortress/SK45/Support Mortar/BL9.2/305mm)
        const bool isStationary = IsAuthoritativeStationaryVehicleMetadata(
            vehCategoryIcon, vehTypeStr, vehNameSid, isHeavyStationary);
        if (isStationary) {
            if (hasIndirectFireWeapon) {
                return VehicleSeatArchetype::W3_IndirectArtillery;
            }
            return (isDamped || !hasVisible1pGunAndHands)
                ? VehicleSeatArchetype::W2_DampedTurret
                : VehicleSeatArchetype::W1_OpenPintle;
        }

        const bool isSoldierConcept = ContainsAsciiCaseInsensitive(inputConceptName, "soldier");
        const bool isGunnerConcept  = ContainsAsciiCaseInsensitive(inputConceptName, "gunner");

        // 3. W4 敞开步兵乘员/维修位 (摩托挎斗 Entry[1] / 侦察车 Entry[2] / 重轰炸机维修舱 Entry[3])
        if (entryOrder > 0 && seatWeaponCount <= 0 && !hasIndirectFireWeapon &&
            (isSoldierConcept || !isGunnerConcept))
        {
            return VehicleSeatArchetype::W4_InfantryPassenger;
        }

        // 4. 移动载具主驾 / 飞行员 / 舵手位 (entryOrder == 0 且非纯炮手概念)
        if (entryOrder == 0 && !isGunnerConcept) {
            // 4a. D3 平飞悬停飞艇主驾 (L30 齐柏林 / C 级飞艇 —— 必须在固定翼飞机前判定，因 C 级使用 InputConcepts_Airplane!)
            const bool isAirship =
                ContainsAsciiCaseInsensitive(vehCategoryIcon, "airship") ||
                ContainsAsciiCaseInsensitive(vehCategoryIcon, "zeppelin") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "zeppelin") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "airship") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "astratorres") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "zeppelin") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "airship");
            if (isAirship) {
                return VehicleSeatArchetype::D3_HoverAirshipPilot;
            }

            // 4b. D4 固定翼飞机飞行员 / 原版 3P 信鸽 (全部单座战斗机/双座攻击机/三座轰炸机/四座重轰炸机/信鸽)
            if (IsFixedWingAircraftVehicle(vehCategoryIcon, vehTypeStr, vehNameSid, inputConceptName) ||
                IsWarPigeonVehicle(vehTypeStr, vehNameSid))
            {
                return VehicleSeatArchetype::D4_FixedWingPilot;
            }

            // 4c. D2 主战装甲/巨舰驾驶位 (全系坦克/火炮装甲车/普季洛夫/驱逐舰/装甲列车/无畏舰/Char 2C)
            const bool isCombatDriverVehicle =
                ContainsAsciiCaseInsensitive(vehTypeStr, "ft17") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "ft_17") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "ft-17") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "markv") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "a7v") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "chamond") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "piercearrow") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "artillerytruck") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "putilov") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "garford") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "char2c") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "char-2c") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "char_2c") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "destroyer") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "hms_lance") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "armoredtrain") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "dreadnought") ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "ironduke") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "tank") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "destroyer") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "armoredtrain") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "dreadnought") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "char2c") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "char-2c") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "putilov");

            const bool isCarConcept =
                ContainsAsciiCaseInsensitive(inputConceptName, "_car") ||
                ContainsAsciiCaseInsensitive(inputConceptName, "carinput") ||
                ContainsAsciiCaseInsensitive(inputConceptName, "boat");
            const bool isTankConcept =
                ContainsAsciiCaseInsensitive(inputConceptName, "tank");

            // 4d. D1 纯运输驾驶/鱼雷艇位 (侦察车/摩托/装甲车主驾/登陆艇/M.A.S. 鱼雷快艇)
            const bool isTransportDriverVehicle =
                !isCombatDriverVehicle &&
                (isCarConcept ||
                 ContainsAsciiCaseInsensitive(vehCategoryIcon, "transport") ||
                 ContainsAsciiCaseInsensitive(vehCategoryIcon, "car") ||
                 ContainsAsciiCaseInsensitive(vehCategoryIcon, "boat") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "motorcycle") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "mc18") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "sidecar") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "scoutcar") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "m30") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "kft") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "37-95") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "rollsroyce") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "rnas") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "ehrhardt") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "ev4") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "romfell") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "fiat") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "armoredcar") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "ylighter") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "y_lighter") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "landingcraft") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "mas15") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "mas_") ||
                 ContainsAsciiCaseInsensitive(vehTypeStr, "torpedoboat") ||
                 (!isTankConcept && seatWeaponCount <= 0 && !hasIndirectFireWeapon));
            if (isTransportDriverVehicle) {
                return VehicleSeatArchetype::D1_TransportDriver;
            }
            return VehicleSeatArchetype::D2_CombatDriver;
        }

        // 5. 多乘员载具非驾驶炮手位 (entryOrder > 0 或显式 VeniceGunnerInputConcepts)
        if (hasIndirectFireWeapon) {
            return VehicleSeatArchetype::W3_IndirectArtillery;
        }
        return (isDamped || !hasVisible1pGunAndHands)
            ? VehicleSeatArchetype::W2_DampedTurret
            : VehicleSeatArchetype::W1_OpenPintle;
    }

    // Wave 12 核心纯函数：分类载具原生光学瞄具几何形态 (CircularTelescopic / RectangularVisorSlit / DualTubeBinocular / DownwardBombSight)
    static inline VehicleOpticalSightShape ClassifyVehicleOpticalSightShape(
        VehicleSeatArchetype archetype,
        bool hasOpticalScope,
        float altViewFovDeg,
        const char* vehTypeStr,
        const char* activeWeaponDmgName,
        bool airshipBombSlotActive = false) noexcept
    {
        if (archetype == VehicleSeatArchetype::D3_HoverAirshipPilot) {
            if (airshipBombSlotActive ||
                ContainsAsciiCaseInsensitive(activeWeaponDmgName, "bomb"))
            {
                return VehicleOpticalSightShape::DownwardBombSight;
            }
            if (ContainsAsciiCaseInsensitive(activeWeaponDmgName, "callin") ||
                ContainsAsciiCaseInsensitive(activeWeaponDmgName, "barrage") ||
                ContainsAsciiCaseInsensitive(activeWeaponDmgName, "binoc") ||
                ContainsAsciiCaseInsensitive(activeWeaponDmgName, "spot") ||
                (hasOpticalScope && std::isfinite(altViewFovDeg) && altViewFovDeg > 1.0f && altViewFovDeg <= 15.0f))
            {
                return VehicleOpticalSightShape::DualTubeBinocular;
            }
            return hasOpticalScope
                ? VehicleOpticalSightShape::DownwardBombSight
                : VehicleOpticalSightShape::None;
        }

        if (archetype == VehicleSeatArchetype::D4_FixedWingPilot) {
            if (IsWarPigeonVehicle(vehTypeStr, nullptr)) {
                return VehicleOpticalSightShape::None;
            }
            if (airshipBombSlotActive || IsAircraftDownwardBombWeapon(activeWeaponDmgName)) {
                return VehicleOpticalSightShape::DownwardBombSight;
            }
            return hasOpticalScope
                ? VehicleOpticalSightShape::CircularTelescopic
                : VehicleOpticalSightShape::None;
        }

        if (archetype == VehicleSeatArchetype::D5_CavalryRider) {
            return VehicleOpticalSightShape::None;
        }

        if (!hasOpticalScope) {
            return VehicleOpticalSightShape::None;
        }

        // 11° 无畏舰炮击呼叫望远镜 (L 级驱逐舰 Entry[0] / 任意望远镜与炮击呼叫镜)
        if (ContainsAsciiCaseInsensitive(activeWeaponDmgName, "callin") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "barrage") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "binoc") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "periscope") ||
            (std::isfinite(altViewFovDeg) && altViewFovDeg > 1.0f && altViewFovDeg <= 13.5f))
        {
            return VehicleOpticalSightShape::DualTubeBinocular;
        }

        if (ContainsAsciiCaseInsensitive(activeWeaponDmgName, "bomb")) {
            return VehicleOpticalSightShape::DownwardBombSight;
        }

        const bool isHighMagCannonWeapon =
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "shell") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "cannon") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "howitzer") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "fieldgun") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "fk96") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "anti-tank") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "at_") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "at ") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "tankgewehr") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "13pdr") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "57mm") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "75mm") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "76mm") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "4inch") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "sk45") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "fortress") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "fk96") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "fk_96") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "fortressturret") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "coastalcannon") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "destroyer");

        const bool isArmoredVisorVehicle =
            ContainsAsciiCaseInsensitive(vehTypeStr, "a7v") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "chamond") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "markv") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ft17") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ft_17") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "rnas") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ev4") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "romfell") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "fiat") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "rollsroyce") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "armoredcar") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "putilov") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "garford");

        const bool isMgOrVisorWeapon =
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "hmg") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "lmg") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "mg") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "flamer") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "flame") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "case") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "visor") ||
            (!activeWeaponDmgName || activeWeaponDmgName[0] == '\0');

        if (isArmoredVisorVehicle &&
            (isMgOrVisorWeapon || (std::isfinite(altViewFovDeg) && altViewFovDeg >= 28.0f && !isHighMagCannonWeapon)))
        {
            return VehicleOpticalSightShape::RectangularVisorSlit;
        }
        if (isHighMagCannonWeapon || (std::isfinite(altViewFovDeg) && altViewFovDeg > 1.0f && altViewFovDeg < 28.0f)) {
            return VehicleOpticalSightShape::CircularTelescopic;
        }
        return isArmoredVisorVehicle
            ? VehicleOpticalSightShape::RectangularVisorSlit
            : VehicleOpticalSightShape::CircularTelescopic;
    }

    // Wave 12 纯函数：按人类可进席位掩码 (bit i = EntryOrderNumber i -> F1..F8) 循环切换下一/上一有效席位，
    // 自动跳过 ForbiddenForHuman AI 席位（如空战飞艇 Entry[0]）与空槽缺口（如无畏舰空缺 Entry[2]）！
    static constexpr int32_t CycleHumanEnterableSeat(
        int32_t currentEntryOrder,
        uint8_t humanEnterableSeatMask,
        int32_t stepDirection) noexcept
    {
        const int32_t cur = (currentEntryOrder >= 0 && currentEntryOrder < 8) ? currentEntryOrder : 0;
        if (humanEnterableSeatMask == 0u) {
            return cur;
        }
        const int32_t dir = (stepDirection < 0) ? -1 : 1;
        for (int32_t offset = 1; offset <= 8; ++offset) {
            const int32_t cand = (cur + dir * offset + 8) & 7;
            if ((humanEnterableSeatMask & static_cast<uint8_t>(1u << cand)) != 0u) {
                return cand;
            }
        }
        return cur;
    }

    static constexpr int32_t CountHumanEnterableSeats(uint8_t humanEnterableSeatMask) noexcept {
        int32_t cnt = 0;
        for (int32_t i = 0; i < 8; ++i) {
            if ((humanEnterableSeatMask & static_cast<uint8_t>(1u << i)) != 0u) {
                ++cnt;
            }
        }
        return (cnt > 0) ? cnt : 1;
    }

    static constexpr uint8_t GetSeatIdkScanCodeForEntryOrder(int32_t entryOrder) noexcept {
        switch (entryOrder) {
        case 0: return IdkKey::F1;
        case 1: return IdkKey::F2;
        case 2: return IdkKey::F3;
        case 3: return IdkKey::F4;
        case 4: return IdkKey::F5;
        case 5: return IdkKey::F6;
        case 6: return IdkKey::F7;
        case 7: return IdkKey::F8;
        default: return 0u;
        }
    }

    // Wave 12.2 纯函数：验证候选载具车体世界矩阵为有效右手正交矩阵且平移坐标合理，
    //   100% 剔除 ComponentCollection 内的局部 (0,0,0) Identity 矩阵（曾导致 A7V / Mark V / 圣沙蒙车体偏航锁死 0° 世界正北！）
    //   以及偏离参考世界位置超过 maxDistMeters（默认 140m，完整覆盖 200m 齐柏林飞艇 / 无畏舰 / 装甲列车车体）的异常世界原点。
    static inline bool IsPlausibleVehicleWorldTransform(
        const DirectX::XMFLOAT4X4& cand,
        const DirectX::XMFLOAT3* refWorldPos = nullptr,
        float maxDistMeters = 140.0f) noexcept
    {
        if (!std::isfinite(cand._11) || !std::isfinite(cand._12) || !std::isfinite(cand._13) ||
            !std::isfinite(cand._21) || !std::isfinite(cand._22) || !std::isfinite(cand._23) ||
            !std::isfinite(cand._31) || !std::isfinite(cand._32) || !std::isfinite(cand._33) ||
            !std::isfinite(cand._41) || !std::isfinite(cand._42) || !std::isfinite(cand._43))
        {
            return false;
        }

        const float l0 = cand._11 * cand._11 + cand._12 * cand._12 + cand._13 * cand._13;
        const float l1 = cand._21 * cand._21 + cand._22 * cand._22 + cand._23 * cand._23;
        const float l2 = cand._31 * cand._31 + cand._32 * cand._32 + cand._33 * cand._33;
        if (std::fabs(l0 - 1.0f) >= 0.08f ||
            std::fabs(l1 - 1.0f) >= 0.08f ||
            std::fabs(l2 - 1.0f) >= 0.08f)
        {
            return false;
        }

        const float d01 = cand._11 * cand._21 + cand._12 * cand._22 + cand._13 * cand._23;
        const float d02 = cand._11 * cand._31 + cand._12 * cand._32 + cand._13 * cand._33;
        const float d12 = cand._21 * cand._31 + cand._22 * cand._32 + cand._23 * cand._33;
        if (std::fabs(d01) >= 0.08f || std::fabs(d02) >= 0.08f || std::fabs(d12) >= 0.08f) {
            return false;
        }

        // 右手正交行列式 det = row0 · (row1 × row2) ∈ [0.85, 1.15]
        const float c0 = cand._22 * cand._33 - cand._23 * cand._32;
        const float c1 = cand._23 * cand._31 - cand._21 * cand._33;
        const float c2 = cand._21 * cand._32 - cand._22 * cand._31;
        const float det = cand._11 * c0 + cand._12 * c1 + cand._13 * c2;
        if (!std::isfinite(det) || det < 0.85f || det > 1.15f) {
            return false;
        }

        if (refWorldPos != nullptr &&
            std::isfinite(refWorldPos->x) &&
            std::isfinite(refWorldPos->y) &&
            std::isfinite(refWorldPos->z))
        {
            const float refLenSq =
                refWorldPos->x * refWorldPos->x +
                refWorldPos->y * refWorldPos->y +
                refWorldPos->z * refWorldPos->z;
            const float candLenSq =
                cand._41 * cand._41 +
                cand._42 * cand._42 +
                cand._43 * cand._43;
            if (refLenSq > 16.0f && candLenSq < 0.25f) {
                return false;
            }
            const float dx = cand._41 - refWorldPos->x;
            const float dy = cand._42 - refWorldPos->y;
            const float dz = cand._43 - refWorldPos->z;
            const float distSq = dx * dx + dy * dy + dz * dz;
            if (!std::isfinite(distSq)) {
                return false;
            }
            if (std::isfinite(maxDistMeters) && maxDistMeters > 0.0f &&
                distSq > maxDistMeters * maxDistMeters)
            {
                return false;
            }
        }

        return true;
    }

    // Wave 12 纯函数：寒霜车体 LinearTransform (row0=+Left, row1=+Up, row2=+Fwd) -> OpenXR/相机基底 (row0=+Right, row1=+Up, row2=+Back)
    static inline DirectX::XMFLOAT4X4 ConvertFrostbiteLinearToCameraMatrix(
        const DirectX::XMFLOAT4X4& fbMat) noexcept
    {
        DirectX::XMFLOAT4X4 out{};
        out._11 = -fbMat._11; out._12 = -fbMat._12; out._13 = -fbMat._13; out._14 = 0.0f;
        out._21 =  fbMat._21; out._22 =  fbMat._22; out._23 =  fbMat._23; out._24 = 0.0f;
        out._31 = -fbMat._31; out._32 = -fbMat._32; out._33 = -fbMat._33; out._34 = 0.0f;
        out._41 =  fbMat._41; out._42 =  fbMat._42; out._43 =  fbMat._43; out._44 = 1.0f;
        return out;
    }

    // Wave 12 纯函数：普季洛夫·加福德突击车 (Putilov-Garford) 驾驶员 2 号车尾 76mm 火炮槽位激活时，
    // 将相机参考基底 mountBaseWorldMatrix 绕局部 +Up 轴精确旋转 180°（row0=-row0, row1=+row1, row2=-row2, det=+1）
    static inline bool IsPutilovGarfordVehicle(const char* vehTypeStr, const char* vehNameSid) noexcept {
        return ContainsAsciiCaseInsensitive(vehTypeStr, "putilov") ||
               ContainsAsciiCaseInsensitive(vehTypeStr, "garford") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "putilov") ||
               ContainsAsciiCaseInsensitive(vehNameSid, "garford");
    }

    static inline DirectX::XMFLOAT4X4 ComputePutilovRearTurretMountBase(
        const DirectX::XMFLOAT4X4& baseCamWorldMatrix,
        bool isPutilovGarford,
        bool isRearCannonSlotActive) noexcept
    {
        if (!isPutilovGarford || !isRearCannonSlotActive) {
            return baseCamWorldMatrix;
        }
        DirectX::XMFLOAT4X4 out = baseCamWorldMatrix;
        out._11 = -baseCamWorldMatrix._11; out._12 = -baseCamWorldMatrix._12; out._13 = -baseCamWorldMatrix._13; out._14 = 0.0f;
        out._21 =  baseCamWorldMatrix._21; out._22 =  baseCamWorldMatrix._22; out._23 =  baseCamWorldMatrix._23; out._24 = 0.0f;
        out._31 = -baseCamWorldMatrix._31; out._32 = -baseCamWorldMatrix._32; out._33 = -baseCamWorldMatrix._33; out._34 = 0.0f;
        out._41 =  baseCamWorldMatrix._41; out._42 =  baseCamWorldMatrix._42; out._43 =  baseCamWorldMatrix._43; out._44 = 1.0f;
        return out;
    }

    // Wave 12.1 纯函数：判定该席位是否属于物理上可 360°（或宽角炮塔穹顶）旋转的炮塔/平台。
    //   - 返回 true：FT-17 旋转炮塔版（排除 75mm Howitzer 炮廓）、Char 2C 0/1 号炮塔、装甲车 1 号顶炮塔、
    //     火炮卡车 2 号后炮塔、普季洛夫 2 号 76mm 后炮塔、装甲列车各炮塔、L 级驱逐舰/无畏舰旋转舰炮塔、
    //     以及所有固定阵地重炮/曲射迫击炮 (FK 96 / 要塞炮 / SK 45 / 305mm / 支援兵迫击炮 / BL 9.2)；
    //   - 返回 false：全部固定观察窗/限定射界车体席位（D1/D3 驾驶、A7V 全席、Mark V 驾驶/侧炮/舷窗机枪、
    //     圣沙蒙全席、装甲车 0/2..4 号位、火炮卡车 1 号驾驶室、普季洛夫 1 号驾驶室与 1..2 号侧机枪、Char 2C 2..4 号车体机枪）。
    // Wave 16.2 纯函数：精确识别 360° 全向旋转敞开枢轴武器席位 (W1_OpenPintle)：
    //   - 返回 true：QF 1 防空炮 (GBR_QF1 / 地面/飞艇/舰船/列车 AA)、360° 立柱重机枪 (*_360)、
    //     双座攻击机与轰炸机 1 号背部/尾部 360° 斯卡夫环形机枪架、侦察车 (M30/37-95/KFT) 1 号后座 360° 敞开机枪、
    //     装甲车 (RNAS/Rolls-Royce/EV4/Romfell/Fiat) 1 号顶部 360° 机枪塔、L30 齐柏林 3/5 号顶部 360° 机枪与 C 级飞艇 3 号顶棚 AA；
    //   - 返回 false：战壕/护盾受限射界三脚架重机枪 (Vickers/MG08 _Trench / _Shield ±60°/±45°)、
    //     Mark V / A7V / 圣沙蒙 / 普季洛夫 / Char 2C 侧舷射击孔机枪、M.A.S. 15 鱼雷艇 (±90°)、Y-Lighter 登陆艇 (±70°)、
    //     三座轰炸机 2 号机头炮 (±57°) 与伊利亚·穆罗梅茨重轰炸机机头/机尾炮 (±110°/±100°)。
    static inline bool Is360OpenPintleTurretSeat(
        VehicleSeatArchetype archetype,
        const char* vehTypeStr,
        const char* vehNameSid,
        const char* activeWeaponDmgName,
        int32_t entryOrder,
        bool isFixedWingAircraft = false,
        bool isWarPigeon3P = false) noexcept
    {
        if (archetype != VehicleSeatArchetype::W1_OpenPintle || isWarPigeon3P) {
            return false;
        }

        // 明确排除固定观察窗/限定射界船舷/战壕三脚架资产
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "_trench") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "_trench") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "_shield") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "_shield") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "a7v") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "a7v") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "markv") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "markv") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "chamond") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "chamond") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "putilov") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "garford") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "putilov") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char-2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char_2c") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "char2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "mas15") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "mas15") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ylighter") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "landingcraft") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "sidecar") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "mc18") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "motorcycle"))
        {
            return false;
        }

        // 1. 全系 QF 1 防空炮 / 高射机炮 / 显式 360° 立柱枪架（含地面阵地、飞艇、驱逐舰、无畏舰、列车防空位）
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "qf1") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "qf1") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "qf1") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "aa_") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "_aa") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "aa_") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "_aa") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "flak") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "flak") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "flak") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "pompom") ||
            ContainsAsciiCaseInsensitive(activeWeaponDmgName, "pompom") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "360") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "360") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "turret"))
        {
            return true;
        }

        // 2. 固定翼飞机 360° 斯卡夫环形机枪位（双座攻击机与三座轰炸机 Entry[1] 背部/尾部环架；排除重轰炸机 ±110°/±100° 与三座轰炸机 Entry[2] 机头 ±57°）
        const bool isHeavyBomberLimitedArc =
            ContainsAsciiCaseInsensitive(vehTypeStr, "muromets") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ilya") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "muromets") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "ilya");
        if (isFixedWingAircraft && !isHeavyBomberLimitedArc && entryOrder <= 1) {
            return true;
        }

        // 3. 侦察车 (M30 / 37-95 / KFT) Entry[1] 后部敞开 360° 立柱重机枪
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "scoutcar") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "scoutcar") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "m30") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "kft") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "37-95"))
        {
            return (entryOrder == 1);
        }

        // 4. 火炮卡车 (PierceArrow，资产路径含 "armoredcar" 需先排除其 1 号前机枪；2 号后置 AA/火炮若走 W1 则为 360°)
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "piercearrow") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "artillerytruck") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "artillerytruck") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "piercearrow"))
        {
            return false;
        }

        // 5. 四款装甲车 (Rolls-Royce / RNAS / Ehrhardt EV4 / Romfell / Fiat Terni) Entry[1] 顶部 360° 机枪炮塔
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "rollsroyce") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "rnas") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ehrhardt") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ev4") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "romfell") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "fiat") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "armoredcar") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "armoredcar"))
        {
            return (entryOrder == 1);
        }

        // 6. L30 齐柏林飞艇 Entry[3, 5] 气囊顶棚 360° 重机枪 & C 级小型飞艇 Entry[3] 顶棚 360° 防空位
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "zeppelin") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "zeppelin"))
        {
            return (entryOrder == 3 || entryOrder == 5);
        }
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "airship") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "airship"))
        {
            return (entryOrder == 3);
        }

        // 7. 驱逐舰、无畏舰与装甲列车甲板/车顶敞开 360° 防空/机枪炮座
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "armoredtrain") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "armoredtrain") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "destroyer") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "hms_lance") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "destroyer") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "dreadnought") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ironduke") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "dreadnought"))
        {
            return true;
        }

        return false;
    }

    static inline bool IsFull360RotatingTurretSeat(
        VehicleSeatArchetype archetype,
        const char* vehTypeStr,
        const char* vehNameSid,
        int32_t entryOrder,
        int32_t activeWeaponSlot = 0,
        const char* activeWeaponDmgName = nullptr,
        bool activeWeaponIsCannon = false,
        bool activeWeaponIsIndirectFire = false,
        bool isStationaryMount = false,
        bool seatHasLimitedCasemateArc = false,
        bool isFixedWingAircraft = false,
        bool isWarPigeon3P = false) noexcept
    {
        if (archetype == VehicleSeatArchetype::W1_OpenPintle) {
            return Is360OpenPintleTurretSeat(
                archetype,
                vehTypeStr,
                vehNameSid,
                activeWeaponDmgName,
                entryOrder,
                isFixedWingAircraft,
                isWarPigeon3P);
        }
        if (archetype == VehicleSeatArchetype::None ||
            archetype == VehicleSeatArchetype::W4_InfantryPassenger ||
            archetype == VehicleSeatArchetype::D1_TransportDriver ||
            archetype == VehicleSeatArchetype::D3_HoverAirshipPilot ||
            archetype == VehicleSeatArchetype::D4_FixedWingPilot ||
            archetype == VehicleSeatArchetype::D5_CavalryRider)
        {
            return false;
        }

        const bool stationary = isStationaryMount ||
            IsAuthoritativeStationaryVehicleMetadata(nullptr, vehTypeStr, vehNameSid, false);
        if (stationary) {
            return (archetype == VehicleSeatArchetype::W2_DampedTurret ||
                    archetype == VehicleSeatArchetype::W3_IndirectArtillery);
        }

        // 明确为固定观察窗/炮廓的履带重坦与突击坦克：全车所有席位一律锁定车体观察窗方向！
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "a7v") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "a7v") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "markv") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "markv") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "chamond") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "chamond"))
        {
            return false;
        }

        // FT-17 轻型坦克：Close Support (37mm) / Flanker (20mm) 为 360° 旋转炮塔；Howitzer (75mm) 为 ±50° 固定炮廓！
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "ft17") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ft_17") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ft-17") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "ft17") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "ft_17") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "ft-17"))
        {
            if (entryOrder != 0) return false;
            const bool isHowitzerCasemate =
                seatHasLimitedCasemateArc ||
                ContainsAsciiCaseInsensitive(vehTypeStr, "howitzer") ||
                ContainsAsciiCaseInsensitive(vehNameSid, "howitzer") ||
                ContainsAsciiCaseInsensitive(activeWeaponDmgName, "howitzer") ||
                ContainsAsciiCaseInsensitive(activeWeaponDmgName, "75mm");
            return !isHowitzerCasemate;
        }

        // Char 2C 巨型坦克：Entry[0] 前炮塔 (±140°) 与 Entry[1] 后炮塔 (-131°..+124°) 旋转；Entry[2..4] 车体机枪口固定！
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "char2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char-2c") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "char_2c") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "char2c") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "char-2c"))
        {
            return (entryOrder == 0 || entryOrder == 1);
        }

        // 火炮卡车 (PierceArrow，注意其资产路径含 "armoredcar"，必须在通用装甲车前判定！)：
        // 仅 2 号后部火炮/AA/迫击炮 360° 炮台旋转；1 号驾驶室前机枪固定向前！
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "piercearrow") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "artillerytruck") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "artillerytruck") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "piercearrow"))
        {
            if (entryOrder != 0) return false;
            return (activeWeaponSlot == 1) ||
                   activeWeaponIsCannon ||
                   activeWeaponIsIndirectFire ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "cannon") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "13pdr") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "qf1") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "aa") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "flak") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "mortar") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "shell");
        }

        // 普季洛夫·加福德突击车：仅 Entry[0] 2 号车尾 76mm 旋转炮塔 (±143°) 旋转；
        // Entry[0] 1 号驾驶室机枪与 Entry[1..2] 侧舷机枪口一律锁定车体观察窗！
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "putilov") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "garford") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "putilov") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "garford"))
        {
            if (entryOrder != 0) return false;
            return (activeWeaponSlot == 1) ||
                   activeWeaponIsCannon ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "76mm") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "cannon") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "shell") ||
                   ContainsAsciiCaseInsensitive(activeWeaponDmgName, "shrapnel");
        }

        // 装甲车 (Rolls-Royce / RNAS / Ehrhardt EV4 / Romfell / Fiat Terni)：
        // 仅 Entry[1] 顶部 360° 机枪炮塔旋转；Entry[0] 主驾与 Entry[2..4] 车体机枪口一律固定！
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "rollsroyce") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "rnas") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ehrhardt") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ev4") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "romfell") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "fiat") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "armoredcar") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "armoredcar"))
        {
            return (entryOrder == 1);
        }

        // 装甲列车全席炮塔、L 级驱逐舰甲板炮塔、无畏舰主炮与防空炮塔：均为 360° / 宽角旋转炮塔
        if (ContainsAsciiCaseInsensitive(vehTypeStr, "armoredtrain") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "armoredtrain") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "destroyer") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "hms_lance") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "destroyer") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "dreadnought") ||
            ContainsAsciiCaseInsensitive(vehTypeStr, "ironduke") ||
            ContainsAsciiCaseInsensitive(vehNameSid, "dreadnought"))
        {
            return true;
        }

        return false;
    }

    // Wave 12.1 纯函数：计算观察/炮座相机矩阵 (seatCam) 相对车体三维基底 (hullCam) 的局部水平偏航角（弧度，绕 hullUp 旋转）。
    static inline float ExtractHullRelativeYawRad(
        const DirectX::XMFLOAT4X4& hullCam,
        const DirectX::XMFLOAT4X4& seatCam) noexcept
    {
        using namespace DirectX;
        XMVECTOR hRight = XMVectorSet(hullCam._11, hullCam._12, hullCam._13, 0.0f);
        XMVECTOR hUp    = XMVectorSet(hullCam._21, hullCam._22, hullCam._23, 0.0f);
        if (!std::isfinite(hullCam._11) || !std::isfinite(hullCam._12) || !std::isfinite(hullCam._13) ||
            XMVectorGetX(XMVector3LengthSq(hRight)) < 1e-6f)
        {
            hRight = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
        } else {
            hRight = XMVector3Normalize(hRight);
        }
        if (!std::isfinite(hullCam._21) || !std::isfinite(hullCam._22) || !std::isfinite(hullCam._23) ||
            XMVectorGetX(XMVector3LengthSq(hUp)) < 1e-6f)
        {
            hUp = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        } else {
            hUp = XMVector3Normalize(hUp);
        }
        XMVECTOR hBack = XMVector3Cross(hRight, hUp);
        if (XMVectorGetX(XMVector3LengthSq(hBack)) < 1e-5f) {
            const XMVECTOR fallbackUp = (std::fabs(XMVectorGetY(hRight)) < 0.9f)
                ? XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f)
                : XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
            hBack = XMVector3Normalize(XMVector3Cross(hRight, fallbackUp));
        } else {
            hBack = XMVector3Normalize(hBack);
        }

        const XMVECTOR cBack  = XMVectorSet(seatCam._31, seatCam._32, seatCam._33, 0.0f);
        const XMVECTOR cRight = XMVectorSet(seatCam._11, seatCam._12, seatCam._13, 0.0f);
        const bool cBackValid =
            std::isfinite(seatCam._31) && std::isfinite(seatCam._32) && std::isfinite(seatCam._33) &&
            XMVectorGetX(XMVector3LengthSq(cBack)) > 1e-6f;
        const bool cRightValid =
            std::isfinite(seatCam._11) && std::isfinite(seatCam._12) && std::isfinite(seatCam._13) &&
            XMVectorGetX(XMVector3LengthSq(cRight)) > 1e-6f;

        if (cBackValid) {
            const XMVECTOR cBackN = XMVector3Normalize(cBack);
            const float projR = XMVectorGetX(XMVector3Dot(cBackN, hRight));
            const float projB = XMVectorGetX(XMVector3Dot(cBackN, hBack));
            if (projR * projR + projB * projB >= 0.04f) {
                return std::atan2(projR, projB);
            }
        }
        if (cRightValid) {
            const XMVECTOR cRightN = XMVector3Normalize(cRight);
            const float rProjR = XMVectorGetX(XMVector3Dot(cRightN, hRight));
            const float rProjB = XMVectorGetX(XMVector3Dot(cRightN, hBack));
            if (rProjR * rProjR + rProjB * rProjB > 1e-6f) {
                return std::atan2(-rProjB, rProjR);
            }
        }
        return 0.0f;
    }

    // Wave 12.1 纯函数：将车体三维姿态 (hullCam) 绕局部车体法向 hullUp 旋转固定观察窗偏航角 fixedHullRelYawRad，
    //   平移优先取 eyeWorldPos（否则取 hullCam 平移），输出严格正交右手相机基底 (det = +1)。
    static inline DirectX::XMFLOAT4X4 ComposeHullAttitudeWithFixedYawOffset(
        const DirectX::XMFLOAT4X4& hullCam,
        float fixedHullRelYawRad,
        const DirectX::XMFLOAT3* eyeWorldPos = nullptr) noexcept
    {
        using namespace DirectX;
        XMVECTOR hRight = XMVectorSet(hullCam._11, hullCam._12, hullCam._13, 0.0f);
        XMVECTOR hUp    = XMVectorSet(hullCam._21, hullCam._22, hullCam._23, 0.0f);
        if (!std::isfinite(hullCam._11) || !std::isfinite(hullCam._12) || !std::isfinite(hullCam._13) ||
            XMVectorGetX(XMVector3LengthSq(hRight)) < 1e-6f)
        {
            hRight = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
        } else {
            hRight = XMVector3Normalize(hRight);
        }
        if (!std::isfinite(hullCam._21) || !std::isfinite(hullCam._22) || !std::isfinite(hullCam._23) ||
            XMVectorGetX(XMVector3LengthSq(hUp)) < 1e-6f)
        {
            hUp = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        } else {
            hUp = XMVector3Normalize(hUp);
        }
        XMVECTOR hBack = XMVector3Cross(hRight, hUp);
        if (XMVectorGetX(XMVector3LengthSq(hBack)) < 1e-5f) {
            const XMVECTOR fallbackUp = (std::fabs(XMVectorGetY(hRight)) < 0.9f)
                ? XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f)
                : XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
            hBack = XMVector3Normalize(XMVector3Cross(hRight, fallbackUp));
        } else {
            hBack = XMVector3Normalize(hBack);
        }

        const float yaw = std::isfinite(fixedHullRelYawRad) ? fixedHullRelYawRad : 0.0f;
        const float c = std::cos(yaw);
        const float s = std::sin(yaw);
        const XMVECTOR outRight = XMVector3Normalize(XMVectorSubtract(XMVectorScale(hRight, c), XMVectorScale(hBack, s)));
        const XMVECTOR outBack  = XMVector3Normalize(XMVectorAdd(XMVectorScale(hRight, s), XMVectorScale(hBack, c)));
        const XMVECTOR outUp    = XMVector3Normalize(XMVector3Cross(outBack, outRight));

        const bool useEyePos =
            eyeWorldPos != nullptr &&
            std::isfinite(eyeWorldPos->x) && std::isfinite(eyeWorldPos->y) && std::isfinite(eyeWorldPos->z);
        const XMVECTOR outPos = useEyePos
            ? XMVectorSet(eyeWorldPos->x, eyeWorldPos->y, eyeWorldPos->z, 1.0f)
            : XMVectorSet(hullCam._41, hullCam._42, hullCam._43, 1.0f);

        XMFLOAT4X4 out{};
        XMStoreFloat4x4(&out, XMMATRIX(
            XMVectorSetW(outRight, 0.0f),
            XMVectorSetW(outUp,    0.0f),
            XMVectorSetW(outBack,  0.0f),
            outPos));
        return out;
    }

    // Wave 12 纯函数：将移动载具真实车体三维姿态 (hullCam: OpenXR/相机约定 row0=+Right, row1=+Up, row2=+Back)
    // 与炮塔观察相机 (incomingCam) 的水平相对方位角合成——严格保留车体三维纵坡俯仰与侧倾平面，彻底剔除炮管高仰角 (+45°..+85° AA/主炮) 对 VR 地平线的错误倾转！
    //   - 当 incomingCam 接近天顶/天底 (|projBack|^2 < 0.04) 时，无缝回退至 camRight 投影求方位角，零奇点抖动；
    //   - 普季洛夫·加福德后炮塔槽激活且 cos(turretRelYaw) > 0.707 时自动叠加 180° 后向翻转，且避免对已朝后相机二次翻转；
    //   - 输出矩阵平移采用 incomingCam 眼位，行基严格正交右手 (det = +1)。
    static inline DirectX::XMFLOAT4X4 ComposeHullAttitudeWithTurretAzimuth(
        const DirectX::XMFLOAT4X4& hullCam,
        const DirectX::XMFLOAT4X4& incomingCam,
        bool isPutilovGarford = false,
        bool isRearCannonActive = false) noexcept
    {
        float turretRelYaw = ExtractHullRelativeYawRad(hullCam, incomingCam);
        if (isPutilovGarford && isRearCannonActive && std::cos(turretRelYaw) > 0.707f) {
            turretRelYaw += DirectX::XM_PI;
        }
        const bool useCamPos =
            std::isfinite(incomingCam._41) && std::isfinite(incomingCam._42) && std::isfinite(incomingCam._43);
        const DirectX::XMFLOAT3 camPos(incomingCam._41, incomingCam._42, incomingCam._43);
        return ComposeHullAttitudeWithFixedYawOffset(hullCam, turretRelYaw, useCamPos ? &camPos : nullptr);
    }

    // Wave 12 纯函数：从 OpenXR/相机基底矩阵 (row0=+Right, row1=+Up, row2=+Back) 提取车体纵坡俯仰角与横滚侧倾角（弧度）
    static inline void ExtractPitchRollFromCameraMatrix(
        const DirectX::XMFLOAT4X4& camMat,
        float& outPitchRad,
        float& outRollRad) noexcept
    {
        const float fwdY = -camMat._32;
        outPitchRad = std::isfinite(fwdY) ? std::asin(std::clamp(fwdY, -1.0f, 1.0f)) : 0.0f;
        if (std::isfinite(camMat._12) && std::isfinite(camMat._22) &&
            (std::fabs(camMat._12) >= 1e-5f || std::fabs(camMat._22) >= 1e-5f))
        {
            outRollRad = std::atan2(camMat._12, camMat._22);
        } else {
            outRollRad = 0.0f;
        }
    }

    // Wave 12 纯函数：格式化载具 1..4 槽位紧凑大写简标（同时覆盖主副武器与全部战术配备槽：SMOKE/REPAIR/GAS/MINE/FLARE/PIGEON/SPOT/CRATE/BOMB/TORP/FLAME/CALLIN/MORTAR）
    static inline void FormatVehicleSlotLabel(
        const char* damageGiverName,
        bool activeWeaponIsCannon,
        bool isStationaryMount,
        char outLabel[12]) noexcept
    {
        if (!outLabel) return;
        const char* chosen = nullptr;
        if (damageGiverName && damageGiverName[0] != '\0') {
            if (ContainsAsciiCaseInsensitive(damageGiverName, "emergency") ||
                ContainsAsciiCaseInsensitive(damageGiverName, "repair"))
            {
                chosen = "REPAIR";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "smoke")) {
                chosen = "SMOKE";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "gas")) {
                chosen = "GAS";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "pigeon")) {
                chosen = "PIGEON";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "spotlight")) {
                chosen = "LIGHT";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "flare")) {
                chosen = "FLARE";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "mine")) {
                chosen = "MINE";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "crate") ||
                       ContainsAsciiCaseInsensitive(damageGiverName, "dispenser") ||
                       ContainsAsciiCaseInsensitive(damageGiverName, "bag"))
            {
                chosen = "SUPPLY";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "callin") ||
                       ContainsAsciiCaseInsensitive(damageGiverName, "barrage") ||
                       ContainsAsciiCaseInsensitive(damageGiverName, "binoc"))
            {
                chosen = "CALLIN";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "camera") ||
                       ContainsAsciiCaseInsensitive(damageGiverName, "spot"))
            {
                chosen = "SPOT";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "torpedo")) {
                chosen = "TORP";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "rocket") ||
                       ContainsAsciiCaseInsensitive(damageGiverName, "prieur"))
            {
                chosen = "ROCKET";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "dart")) {
                chosen = "DART";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "speed")) {
                chosen = "BOOST";
            } else if (IsAircraftDownwardBombWeapon(damageGiverName)) {
                chosen = "BOMB";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "flame")) {
                chosen = "FLAME";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "grenade")) {
                chosen = "GREN";
            } else if (ContainsAsciiCaseInsensitive(damageGiverName, "mortar")) {
                chosen = "MORTAR";
            }
        }
        if (chosen) {
            size_t i = 0;
            for (; i < 11 && chosen[i] != '\0'; ++i) {
                outLabel[i] = chosen[i];
            }
            outLabel[i] = '\0';
            return;
        }
        FormatMountedFireTypeLabel(damageGiverName, activeWeaponIsCannon, isStationaryMount, outLabel);
    }

    // Wave 13.2: 防穿墙黑屏射线构造（起点严格锚定于地面以上 >= soldierFeetY + 0.22m 且绝不向下指向地板，
    // 彻底根治卧倒 ~0.25m 眼高时旧 chestPos = hmdY - 0.35m 落入地底 -0.10m 反向命中地板触发 100% 全黑遮罩的 Bug！）
    static inline bool ComputeHeadWallRaySegment(
        const DirectX::XMFLOAT3& soldierFeetPos,
        const DirectX::XMFLOAT3& hmdPos,
        float localEyeHeightMeters,
        DirectX::XMFLOAT3& outRayOrigin,
        DirectX::XMFLOAT3& outRayDirUnit,
        float& outAnchorToHmdDist) noexcept
    {
        outRayOrigin = soldierFeetPos;
        outRayDirUnit = DirectX::XMFLOAT3(0.0f, 0.0f, -1.0f);
        outAnchorToHmdDist = 0.0f;

        if (!std::isfinite(soldierFeetPos.x) || !std::isfinite(soldierFeetPos.y) || !std::isfinite(soldierFeetPos.z) ||
            !std::isfinite(hmdPos.x) || !std::isfinite(hmdPos.y) || !std::isfinite(hmdPos.z))
        {
            return false;
        }

        const float clampedEyeH = std::isfinite(localEyeHeightMeters)
            ? std::clamp(localEyeHeightMeters, 0.12f, 2.10f)
            : 1.56f;
        const float soldierFeetY = soldierFeetPos.y;
        const float soldierEyeY  = soldierFeetY + clampedEyeH;
        const float minSafeFloorEyeY = soldierFeetY + 0.22f;

        // 水平探墙为主；仅当玩家物理向上抬头顶天花板 (hmdPos.y > anchorY) 时允许射线带正仰角，绝不允许 dy < 0 扎向地面！
        const float anchorY = (std::max)((std::min)(hmdPos.y, soldierEyeY), minSafeFloorEyeY);
        const float targetY = (std::max)(hmdPos.y, anchorY);

        const DirectX::XMFLOAT3 anchor(soldierFeetPos.x, anchorY, soldierFeetPos.z);
        const float dx = hmdPos.x - anchor.x;
        const float dy = targetY - anchor.y;
        const float dz = hmdPos.z - anchor.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!std::isfinite(dist) || dist <= 0.06f || dist >= 1.80f) {
            return false;
        }

        const float invDist = 1.0f / dist;
        outRayOrigin = anchor;
        outRayDirUnit = DirectX::XMFLOAT3(dx * invDist, dy * invDist, dz * invDist);
        outAnchorToHmdDist = dist;
        return true;
    }

    // Wave 13.2: 仅非地面法线 (normalY < 0.72f，即垂直墙面/斜墙/天花板) 才触发入墙渐黑；可站立/爬行地面与斜坡绝不误判为墙体
    static inline bool IsHeadWallSurfaceNormalBlocking(float hitNormalY) noexcept {
        return std::isfinite(hitNormalY) && (hitNormalY < 0.72f);
    }

    // Wave 13.2: 构造头显正下方地形高度向下探测射线（卧倒时从 <= soldierFeetY + 0.42m 起射，确保钻卡车底盘/木桌下爬行时绝不误中桌面）
    static inline bool BuildProneGroundProbeRay(
        const DirectX::XMFLOAT3& soldierFeetPos,
        const DirectX::XMFLOAT3& hmdPos,
        float localEyeHeightMeters,
        DirectX::XMFLOAT3& outOrigin,
        float& outMaxDownDistMeters) noexcept
    {
        outOrigin = hmdPos;
        outMaxDownDistMeters = 0.0f;
        if (!std::isfinite(soldierFeetPos.y) ||
            !std::isfinite(hmdPos.x) || !std::isfinite(hmdPos.y) || !std::isfinite(hmdPos.z))
        {
            return false;
        }

        const float clampedEyeH = std::isfinite(localEyeHeightMeters)
            ? std::clamp(localEyeHeightMeters, 0.12f, 2.10f)
            : 1.56f;
        const float soldierFeetY = soldierFeetPos.y;
        const float soldierEyeY  = soldierFeetY + clampedEyeH;
        const float probeStartY = (clampedEyeH < 0.80f)
            ? (std::min)(soldierFeetY + 0.42f, (std::max)(soldierEyeY + 0.16f, soldierFeetY + 0.34f))
            : (std::min)(soldierFeetY + 1.15f, (std::max)(hmdPos.y + 0.15f, soldierFeetY + 0.65f));

        outOrigin = DirectX::XMFLOAT3(hmdPos.x, probeStartY, hmdPos.z);
        outMaxDownDistMeters = (std::max)(1.20f, (probeStartY - soldierFeetY) + 0.85f);
        return true;
    }

    static inline bool EvaluateProneGroundProbeHit(
        float soldierFeetY,
        float localEyeHeightMeters,
        float hitPosY,
        float hitNormalY,
        float& outValidGroundY) noexcept
    {
        outValidGroundY = soldierFeetY;
        if (!std::isfinite(soldierFeetY) || !std::isfinite(hitPosY) || !std::isfinite(hitNormalY)) {
            return false;
        }
        if (hitNormalY < 0.35f) {
            return false; // 排除近似垂直墙体侧面
        }
        const float clampedEyeH = std::isfinite(localEyeHeightMeters)
            ? std::clamp(localEyeHeightMeters, 0.12f, 2.10f)
            : 1.56f;
        const float maxAllowedStepUp = (clampedEyeH < 0.80f) ? 0.38f : 0.65f;
        if (hitPosY < soldierFeetY - 0.50f || hitPosY > soldierFeetY + maxAllowedStepUp) {
            return false; // 排除桌面/车底盘顶部等悬空遮挡物或深坑异常值
        }
        outValidGroundY = hitPosY;
        return true;
    }

    // Wave 13.2: 强制步兵第一人称中心眼世界高度 >= authoritativeGroundY + minEyeAboveGroundMeters (默认 0.28m)，
    // 返回需叠加到 adjustedBasePos.y 的托底抬升量（>= 0.0f），使双眼立体视差与双手 6DoF 机械瞄具同步刚性抬升！
    static inline float ComputeInfantryAboveGroundBasePosLift(
        float soldierBaseEyeWorldY,
        float localEyeHeightMeters,
        float stanceHeightCompMeters,
        float centerHeadStageDeltaY,
        bool hasLiveGroundUnderHmd,
        float liveGroundUnderHmdY,
        float minEyeAboveGroundMeters = 0.28f) noexcept
    {
        if (!std::isfinite(soldierBaseEyeWorldY)) {
            return 0.0f;
        }
        const float clampedLocalEye = std::isfinite(localEyeHeightMeters)
            ? std::clamp(localEyeHeightMeters, 0.12f, 2.10f)
            : 1.56f;
        const float safeComp = std::isfinite(stanceHeightCompMeters) ? stanceHeightCompMeters : 0.0f;
        const float safeStageDelta = std::isfinite(centerHeadStageDeltaY) ? centerHeadStageDeltaY : 0.0f;
        const float safeMinClearance = std::isfinite(minEyeAboveGroundMeters)
            ? std::clamp(minEyeAboveGroundMeters, 0.15f, 0.80f)
            : 0.28f;

        const float soldierFeetY = soldierBaseEyeWorldY - clampedLocalEye;
        float authoritativeGroundY = soldierFeetY;
        if (hasLiveGroundUnderHmd &&
            std::isfinite(liveGroundUnderHmdY) &&
            liveGroundUnderHmdY >= soldierFeetY - 0.35f &&
            liveGroundUnderHmdY <= soldierFeetY + 0.45f)
        {
            authoritativeGroundY = (std::max)(authoritativeGroundY, liveGroundUnderHmdY);
        }

        float minTargetCenterEyeY = authoritativeGroundY + safeMinClearance;
        if (clampedLocalEye < 0.72f && safeStageDelta < 0.0f) {
            minTargetCenterEyeY = (std::max)(minTargetCenterEyeY, soldierBaseEyeWorldY);
        }

        const float unclampedCenterEyeY = soldierBaseEyeWorldY + safeComp + safeStageDelta;
        if (unclampedCenterEyeY < minTargetCenterEyeY) {
            return minTargetCenterEyeY - unclampedCenterEyeY;
        }
        return 0.0f;
    }

    // Wave 13.2: 从寒霜 Build 3779779 AimAssist::m_yaw (formula=1: yaw = atan2(m._31, -m._33)) 直接还原士兵物理移动水平基底，
    // 确保医疗复活起身、上下马/上下车、翻越等过渡帧即便 m_fpsAimer 与相机短时分离，左摇杆仍 100% 沿真实头显朝向移动！
    static inline bool ComputeFrostbiteAimSimBodyBasisXZ(
        float aimAssistYawRad,
        DirectX::XMFLOAT2& outBodyRightXZ,
        DirectX::XMFLOAT2& outBodyFwdXZ) noexcept
    {
        if (!std::isfinite(aimAssistYawRad) || std::fabs(aimAssistYawRad) > 1.0e5f) {
            return false;
        }
        const float s = std::sin(aimAssistYawRad);
        const float c = std::cos(aimAssistYawRad);
        outBodyFwdXZ   = DirectX::XMFLOAT2(-s,  c);
        outBodyRightXZ = DirectX::XMFLOAT2(-c, -s);
        return true;
    }

    // Wave 14 纯函数：多核 AI 并发零污染克隆隔离常量与辅助函数 (Bug 3: 彻底禁止原地写共享 .ebx SWCD / WCD)
    //   - SoldierWeaponsComponentData: sizeof = 0x900, align = 16 (info_va 0x143E91EF8), AimDir = +0x70, UseExternalAimDir = +0x8F0
    //   - WeaponComponentData:         sizeof = 0x170, align = 16 (info_va 0x143F39BA8), Shootspace = +0x90, OverrideShootspace = +0x15D
    static constexpr size_t kSizeofSoldierWeaponsCompData = 0x900;
    static constexpr size_t kOffSwcDataAimDirPublic       = 0x0070;
    static constexpr size_t kOffSwcDataUseExtAimDirPublic = 0x08F0;
    static constexpr size_t kSizeofWeaponCompData         = 0x170;
    static constexpr size_t kOffWcdShootspacePublic       = 0x0090;
    static constexpr size_t kOffWcdOverrideShootspacePub  = 0x015D;

    // 并发读 m_data (+0x10) 时解包临时克隆指针：若 PrepareViews 恰好撞上 TID_Sim vt[44] 的 ~50us 克隆窗口，
    // 立即还原为真实共享 .ebx 原指针，绝不把私有克隆地址锁存为长期指针！
    static constexpr uintptr_t UnwrapClonedDataPtr(
        uintptr_t observedDataPtr,
        uintptr_t cloneAddr,
        uintptr_t savedOrigPtr) noexcept
    {
        if (cloneAddr != 0 && observedDataPtr == cloneAddr) {
            return (savedOrigPtr != cloneAddr) ? savedOrigPtr : 0u;
        }
        return observedDataPtr;
    }

    // 零共享资产写入：将原版 SoldierWeaponsComponentData 完整镜像至私有 16B 对齐克隆缓冲区，
    // 仅在私有克隆内覆写 AimDir (+0x70) 与 UseExternalAimDir (+0x8F0 = 1)，对 srcOrigSwcd 保持 0 字节写入！
    static inline bool PatchSwcdCloneForExternalAimDir(
        const void* srcOrigSwcd,
        void* dstCloneSwcd,
        size_t bufferBytes,
        const DirectX::XMFLOAT4X4& fbMuzzleLinearMat) noexcept
    {
        if (!srcOrigSwcd || !dstCloneSwcd || srcOrigSwcd == dstCloneSwcd ||
            bufferBytes < kSizeofSoldierWeaponsCompData)
        {
            return false;
        }
        auto* dstBytes = static_cast<uint8_t*>(dstCloneSwcd);
        std::memcpy(dstBytes, srcOrigSwcd, kSizeofSoldierWeaponsCompData);

        DirectX::XMFLOAT4X4 lt = fbMuzzleLinearMat;
        lt._14 = 0.0f;
        lt._24 = 0.0f;
        lt._34 = 0.0f;
        lt._44 = 0.0f;
        std::memcpy(dstBytes + kOffSwcDataAimDirPublic, &lt, sizeof(lt));
        dstBytes[kOffSwcDataUseExtAimDirPublic] = 1u;
        return true;
    }

    // 零共享资产写入：将原版 WeaponComponentData 完整镜像至私有 16B 对齐克隆缓冲区，
    // 仅在私有克隆内覆写 Shootspace (+0x90) 与 OverrideShootspace (+0x15D = 1)，对 srcOrigWcd 保持 0 字节写入！
    static inline bool PatchWcdCloneForOverrideShootspace(
        const void* srcOrigWcd,
        void* dstCloneWcd,
        size_t bufferBytes,
        const DirectX::XMFLOAT4X4& fbShootSpaceMat) noexcept
    {
        if (!srcOrigWcd || !dstCloneWcd || srcOrigWcd == dstCloneWcd ||
            bufferBytes < kSizeofWeaponCompData)
        {
            return false;
        }
        auto* dstBytes = static_cast<uint8_t*>(dstCloneWcd);
        std::memcpy(dstBytes, srcOrigWcd, kSizeofWeaponCompData);

        DirectX::XMFLOAT4X4 lt = fbShootSpaceMat;
        lt._14 = 0.0f;
        lt._24 = 0.0f;
        lt._34 = 0.0f;
        lt._44 = 0.0f;
        std::memcpy(dstBytes + kOffWcdShootspacePublic, &lt, sizeof(lt));
        dstBytes[kOffWcdOverrideShootspacePub] = 1u;
        return true;
    }

    // Wave 13.2: 容忍 AimAssist::m_yaw 多圈未归一化累计值 (|curYaw| <= 1e5f)，彻底移除旧 <= 10.0f (573°) 静默断写阈值！
    static inline bool IsValidAimAssistSlotReadback(float curYawRad, float curPitchRad) noexcept {
        return std::isfinite(curYawRad) && (std::fabs(curYawRad) <= 1.0e5f) &&
               std::isfinite(curPitchRad) && (std::fabs(curPitchRad) <= 4.0f);
    }

private:
    struct SavedWeaponOverrides {
        uintptr_t aimingDataPtr = 0;
        uint8_t origUpdateCameraFov = 1;
        bool aimingDataPatched = false;

        uintptr_t firingFuncDataPtr = 0;
        uint8_t origForceSpawnToCamera = 1;
        uint8_t origActiveForceSpawnToCamera = 1;
        uint8_t origSpawnVisualAtBone = 0;
        DirectX::XMFLOAT4 origInitialPosition{ 0.0f, 0.0f, 0.0f, 0.0f };
        DirectX::XMFLOAT4 origInitialDirection{ 0.0f, 0.0f, 1.0f, 0.0f };
        bool firingDataPatched = false;

        uintptr_t soldierEntityDataPtr = 0;
        uint8_t origAimFollowEye = 1;
        bool soldierDataPatched = false;

        // Wave 4: 固定武器开放照门 FOV 锁存还原（退出固定武器或切入光学瞄具时 100% 恢复）
        uintptr_t mountedCamCompDataPtr = 0;
        uint8_t origMountedAltViewEnabled = 1;
        bool mountedCamDataPatched = false;

        // Wave 12: 载具光学镜/观察缝 LockMeshToRenderView 抑制锁存还原（防止分划板/观察缝随 HMD 歪头倾转）
        uintptr_t mountedAltViewDataPtr = 0;
        uint8_t origAltViewLockMesh = 0;
        bool mountedAltViewLockPatched = false;

        uintptr_t mountedRegViewCamDataPtr = 0;
        uint8_t origRegViewLockMesh = 0;
        bool mountedRegViewLockPatched = false;

        // Wave 17: AlternateCameraViewData::FadeToBlack (+0x0076) 瞬时切镜抑制（零黑屏延迟进出原版载具光学镜/投弹镜，离车/退出 100% 恢复）
        uintptr_t mountedAltViewFadeDataPtr = 0;
        uint8_t origAltViewFadeToBlack = 0;
        bool mountedAltViewFadePatched = false;

        // Wave 13 / 17: D4 固定翼腹部投弹镜 #56 EnableCameraMesh 抑制锁存还原（仅未按 LT 座舱态隐藏，按 LT/离机/换座 100% 恢复）
        uintptr_t mountedBombCamMeshDataPtr = 0;
        uint8_t origEnableCameraMesh = 1;
        bool mountedBombCamMeshPatched = false;
    };

    void RestoreWeaponOverrides();

    mutable std::mutex m_stateMutex;
    WeaponBridgeState m_lastState{};
    SavedWeaponOverrides m_savedOverrides{};

    bool m_initialized = false;
    bool m_hudOverridden = false;
    uint8_t m_savedHudDrawEnable = 1;
    uintptr_t m_lastUiSettingsPtr = 0;

    int32_t m_prevAmmoInMag = -1;
    uintptr_t m_prevWeaponPtr = 0;
    float m_prevMountedOverheat = 0.0f;
    uintptr_t m_prevMountedWeaponPtr = 0;
    bool m_wasBarrelBlocked = false;
    uint32_t m_jitterSampleCounter = 0;
};

} // namespace bf1vr::bf1

#include "FrostbiteWeaponBridge.hpp"
#include "FrostbiteTypeProbe.hpp"
#include "../module/Logger.hpp"

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>

namespace bf1vr::bf1 {

namespace {

// =============================================================================
// Build 3779779 (BF1_Legacy) 已通过离线反射表与《钢铁风暴》活体进程 (PID 52164) 100% 实机验证的常量
// =============================================================================
constexpr uintptr_t kRvaGameRendererSingleton        = 0x39E6D08;
constexpr uintptr_t kRvaClientGameContextSingleton   = 0x37F7758; // 活体实锤 ClientGameContext* (vptr=+0x2B3A408)
constexpr uintptr_t kRvaClientGameContextSingleton2  = 0x392C6C8; // 同单例镜像槽
constexpr uintptr_t kRvaClientGameContextVTable      = 0x2B3A408;
constexpr uintptr_t kRvaClientPlayerMgrVTable        = 0x2B03178;
constexpr uintptr_t kRvaPhysicsManagerLiveVTable     = 0x2BB32F0; // HavokPhysicsManager (ClientLevel +0x108)
constexpr uintptr_t kRvaPhysicsRayCasterVTable       = 0x2B47770; // IPhysicsRayCaster (PhysicsManager +0x88, vtable[1]=+0xCBEA80)
constexpr uintptr_t kRvaCamViewMgrPtr                = 0x3803338;
constexpr uintptr_t kRvaCamViewMgrVTable             = 0x2B09938;
constexpr size_t    kOffActiveCameraInMgr            = 0x208;
constexpr size_t    kOffViewsBeginInRenderer         = 0x60;
constexpr size_t    kOffRenderViewLocalEyeY          = 0x034; // RenderView::localTransform.trans.y
constexpr size_t    kOffFpsCamLocalEyeY              = 0x044; // VeniceFPSCamera/FPSCamera localTransform.trans.y
constexpr size_t    kOffFpsCamCallbackPtr            = 0x150; // VeniceFPSCamera -> VeniceClientSoldierCameraCallback* (vptr=+0x2D2E508)
constexpr size_t    kOffSoldierInCamCallback         = 0x008; // VeniceClientSoldierCameraCallback -> 本地存活 ClientSoldierEntity* (零扫描 2 跳直达!)

// 已实机验证的主虚表 RVA (Build 3779779 live FrostbiteTypeProbe & PID 52164 快照实锤)
constexpr uintptr_t kRvaBaseCameraVTable             = 0x2B0A0E0; // FrontEnd 哑基类 Camera -> NoneOrMenu
constexpr uintptr_t kRvaTargetCameraVTable           = 0x2B3DF58; // TargetCamera -> NoneOrMenu
constexpr uintptr_t kRvaVeniceFpsCamVTable           = 0x2CE38A8;
constexpr uintptr_t kRvaFpsCamVTable                 = 0x2B092E8;
constexpr uintptr_t kRvaVehicleCamVTable             = 0x2B29A78;
constexpr uintptr_t kRvaStaticCamVTable              = 0x2B29990;
constexpr uintptr_t kRvaChaseCamVTable               = 0x2B09200;
constexpr uintptr_t kRvaUavCamVTable                 = 0x2CE37C0;
constexpr uintptr_t kRvaAnimatedSoldierCamVTable     = 0x2CE36D8;
constexpr uintptr_t kRvaCameraTrackCamVTable         = 0x2B09798;
constexpr uintptr_t kRvaSoldierCameraTrackCamVTable  = 0x2C7F498;
constexpr uintptr_t kRvaVeniceCamCallbackVTable      = 0x2D2E508;
constexpr uintptr_t kRvaClientSoldierEntityVTable    = 0x2C67CD8;
constexpr uintptr_t kRvaSoldierWeaponsCompVTable     = 0x2C75880;
constexpr uintptr_t kRvaClientSoldierWeaponVTable    = 0x2C75638;
constexpr uintptr_t kRvaClientAimEntityVTable        = 0x2C75C98;
constexpr uintptr_t kRvaSoldierAimingSimVTable       = 0x2C67810;
constexpr uintptr_t kRvaBfSoldierHealthCompVTable    = 0x2D2CC60;
constexpr uintptr_t kRvaSoldierHealthCompVTable      = 0x2C7D5D0;
constexpr uintptr_t kRvaClientWeaponVTable           = 0x2DFE770;
constexpr uintptr_t kRvaClientIKCompVTable           = 0x2B35308;
constexpr uintptr_t kRvaPhysicsManagerVTable         = 0x2BB3298;
// Wave 2 活体实机 FrostbiteTypeProbe 实锤的 1P 动画/骨架/布娃娃/躯干虚表 RVA (Build 3779779)
constexpr uintptr_t kRvaClientAntAnimatableVTable    = 0x2B11400;
constexpr uintptr_t kRvaClientRagdollCompVTable      = 0x2C7D2C0;
constexpr uintptr_t kRvaClientBoneCollisionVTable    = 0x2C7AFE8;
constexpr uintptr_t kRvaClientSoldierBodyVTable      = 0x2C7D968;
constexpr uintptr_t kRvaSkeletonAssetVTable          = 0x2AEEED8;
constexpr uintptr_t kRvaAnt1Sub180VTable             = 0x2B27C18;
constexpr uintptr_t kRvaAnt1Sub1A0VTable             = 0x2AB3CC8;
// Wave 3.1 活体实锤 1P GPU 蒙皮管线 (PID 38112, SoldierMeshRenderer +0x1418CA0 / +0x141973E)
constexpr uintptr_t kRvaAnt1Sub50VTable              = 0x2B114E8; // ant1 + 0x50 虚表 (vtable[-1]=+0xBDDCD0, vt[4]=+0xBD6E00 GetChunkOrigin)
constexpr size_t    kOffAnt1Sub50                    = 0x0050;
constexpr size_t    kOffAnt1_1A0                     = 0x01A0;
constexpr size_t    kOffAnt1SkeletonAssetFallback    = 0x0648;
constexpr size_t    kOffAnt1_1A0ModelPose40          = 0x0040;
constexpr size_t    kOffAnt1_1A0Skin48               = 0x0048; // 159*48B 转置 3x4 1P 手臂/身体 GPU 蒙皮调色板 (FillArmsMeshCmd +0x606CE00 -> ant1+0x50::vt[1] 读取)
constexpr size_t    kOffAnt1_1A0RenderPose50         = 0x0050;
constexpr size_t    kOffAnt1_1A0PoseMeta             = 0x01A8; // *(+0x1A8) -> [+0x00]=1P 159-bone SkeletonAsset*, [+0x08]=boneCount(0x9F)

// Wave 4 活体实机验证 (PID 47800, 《钢铁风暴》维克斯/马克沁固定重机枪): 固定武器 & 载具非驾驶炮手位虚表/反射/偏移
constexpr uintptr_t kRvaCompTargetCamCallbackVTable  = 0x2B04978; // ClientComponentTargetCameraCallback (Cam+0x150)
constexpr uintptr_t kRvaClientCameraCompVTable       = 0x2B03D60; // ClientCameraComponent (Cb+0x008)
constexpr uintptr_t kRvaDiceShooterVehEntryVTable    = 0x2A64338; // ClientDiceShooterVehicleEntryComponent (CamComp+0x020)
constexpr uintptr_t kRvaClientVehicleEntityVTable    = 0x2B069B0; // ClientVehicleEntity (Entry+0xAD8)
constexpr uintptr_t kRvaClientWeaponCompVTable       = 0x2E02360; // ClientWeaponComponent (vt[44]=+0x1B02080)
constexpr uintptr_t kRvaClientWeaponCompReplVTable   = 0x2E025E0; // ClientWeaponComponentReplication (Cwc+0x30C8)
constexpr uintptr_t kRvaWeaponFiringVTable           = 0x2DFE890; // WeaponFiring (Repl+0x0008, +0x120 subobject)
constexpr uintptr_t kRvaClientPlayerVTable           = 0x2B02A40; // ClientPlayer (Entry+0x190)
constexpr uintptr_t kRvaCameraCompDataVTable         = 0x2B8D680; // CameraComponentData
constexpr uintptr_t kRvaVehicleEntityDataVTable      = 0x2B8D2B0; // VehicleEntityData
constexpr uintptr_t kRvaWeaponCompDataVTable         = 0x2E06D70; // WeaponComponentData
constexpr uintptr_t kRvaAimRotationBoneCompVTable    = 0x2CFEB50; // ClientAimRotationBoneComponent
constexpr uintptr_t kRvaClientPartCompVTable         = 0x2B2E720; // ClientPartComponent
constexpr uintptr_t kRvaClientChassisCompVTable      = 0x2B33D78; // ClientChassisComponent
constexpr uintptr_t kRvaStanceFilterCompVTable       = 0x2B35AD8; // Wave 4.3 活体实锤 (PID 55904 Mark V): ClientStanceFilterComponent
constexpr size_t    kOffStanceFilterActiveFlag       = 0x00F4;    // uint8_t: 1=当前激活槽位 (SF33 HE=1 vs SF38 LMG=0)
constexpr size_t    kOffCwcActiveSlotMarker          = 0x00EC;    // uint32_t: 0xFFFFFFFF=当前激活 CWC 辅助印证
constexpr size_t    kSlotEntityGetTransform          = 26;        // ClientVehicleEntity::vt[26] (+0xCBB810 -> +0x6133890)
// Wave 4.1 活体实机验证 (PID 28892): IMouse + RawInputMouseDevice 闭环炮塔伺服通道（同时驱动 Client 3D 机枪骨骼 + 本地 Server 实弹！）
constexpr uintptr_t kRvaIMouseVTable                 = 0x2AFDA08; // IMouse (BorderInputNode+0x78, 28槽, vt[3]=preFrameUpdate +0x5D92310, vt[4]=peekUpdate +0x5D923B0)
constexpr uintptr_t kRvaRawInputMouseVTable          = 0x2AFD8E8; // RawInputMouseDevice (IMouse+0x10, vt[1]=+0xB59860 拷贝 +0xC4->+0xB0, vt[8]=+0xB55CE0 读 +0xB0/+0xB4)
constexpr size_t    kOffRawMouseInIMouse             = 0x0010;    // IMouse -> RawInputMouseDevice*
constexpr size_t    kOffMouseSensInIMouse            = 0x0018;    // IMouse -> float m_sensitivity (实机默认 0.070000f)
constexpr size_t    kOffVehSensInIMouse              = 0x001C;    // Wave 4.4 实机 PID 30244 实锤: IMouse -> float MouseSensitivityVehicle (默认 0.20f)
constexpr size_t    kOffDtScaleInIMouse              = 0x0044;    // Wave 4.4 实机 PID 30244 实锤: IMouse -> float dtScaled (~0.037..0.076f)
constexpr size_t    kOffDeltaXInRawMouse             = 0x00B0;    // RawInputMouseDevice::m_currentDeltaX (int32, +右/-左)
constexpr size_t    kOffDeltaYInRawMouse             = 0x00B4;    // RawInputMouseDevice::m_currentDeltaY (int32, +下/-上)
constexpr size_t    kOffWcdDamageGiverName           = 0x0120;    // WeaponComponentData::DamageGiverName (CString: "HMG" vs "AI HMG")
constexpr size_t    kSlotIMousePreFrameUpdate        = 3;         // IMouse::vt[3] (+0x18, RVA +0xB5C9C0 -> +0x5D92310)
constexpr size_t    kSlotIMousePeekUpdate            = 4;         // IMouse::vt[4] (+0x20, RVA +0xB5CA20 -> +0x5D923B0)
// Wave 4.4 活体实锤 (PID 30244, Build 3779779): Shadow VTable #8 — 进程内 IKeyboard::vt[3] (+0xB5C9A0 -> +0x5D92220)
constexpr uintptr_t kRvaIKeyboardVTable              = 0x2AFD9B0; // IKeyboard (BorderInputNode+0x70, vt[3]=preFrameUpdate)
constexpr uintptr_t kRvaRawKeyboardVTable            = 0x2AFD948; // RawKeyboard (IKeyboard+0x08, +0xB8..+0x1B6 current keys, +0x2B8 typingMode!)
constexpr size_t    kOffRawKeyboardInIKeyboard       = 0x0008;    // IKeyboard -> RawKeyboard*
constexpr size_t    kOffCurKeysInRawKeyboard         = 0x00B8;    // RawKeyboard::m_currentKeys[256] (0x01=isDown, 0x02=wentDown, 0x04=wentUp)
constexpr size_t    kSlotIKeyboardPreFrame           = 3;         // IKeyboard::vt[3] (+0x18)
constexpr uint8_t   kMaxSafeIdkScanCode              = 220;       // 严格安全边界: 0x01..0xDC (最高写 rkb+0x194, 远离 +0x1B8 pending 与 +0x2B8 typingMode!)

// Wave 5 / 5.1 活体实锤 (PID 34244 / 57740, Build 3779779): ProfileOptionsManager 实时 Player 0 哈希表、apply() 通知与 GunSway 实时散布
constexpr uintptr_t kRvaProfileOptionsManagerPtr     = 0x392A3E0; // 全局 ProfileOptionsManager* (vt=+0x2B27D08, Player0 始于 +0x10 步长 0x11A0)
constexpr uintptr_t kRvaProfileOptionsManagerVTable  = 0x2B27D08; // ProfileOptionsManager 虚表
constexpr uintptr_t kRvaProfileOptionsMgrApplyFn     = 0x0C4D350; // void __fastcall ProfileOptionsManager::apply(pom, uint32_t cat, uint32_t localPlayerId) -> 派发官方 ProfileOptionsApplyMessage!
constexpr size_t    kOffProfileMgrPlayer0HudMap      = 0x01C8;    // Player0 Category 4 (HUD) 实时 eastl::hash_map (p0+0x1B8 = pom+0x1C8, 含全部 18 项 HUD 开关!)
constexpr uint32_t  kProfileOptionsHudCategory       = 4u;        // Category 4 = HUD (p0 + 4*0x60 + 0x38)
constexpr uintptr_t kRvaProfileOptionsMapPrimary     = 0x34AB520; // 静态默认模板 ProfileOptions::m_options (b_cnt=199, e_cnt=101)
constexpr uintptr_t kRvaProfileOptionsMapScanBegin   = 0x34AB4C0; // 相邻默认模板哈希表扫描下界 (步长 0x30)
constexpr uintptr_t kRvaProfileOptionsMapScanEnd     = 0x34AB5E0; // 相邻默认模板哈希表扫描上界
constexpr size_t    kProfileOptionsMapStride         = 0x0030;
constexpr uintptr_t kRvaProfileOptionsAllocator      = 0x374E800; // ProfileOptions eastl::hash_map 共享分配器校验锚点
constexpr uintptr_t kRvaProfileOptFloatVTable        = 0x2B6D360; // ProfileOptionDataFloat 虚表
constexpr uintptr_t kRvaProfileOptEnumVTable         = 0x2B6D388; // ProfileOptionDataEnum 虚表
constexpr uintptr_t kRvaProfileOptBoolVTable         = 0x2B6D398; // ProfileOptionDataBool 虚表 (AwardsWidgetOn)
constexpr size_t    kOffUISettingsProfileOptions     = 0x0028;    // UISettings -> ProfileOptionsAsset*
constexpr size_t    kOffProfileAssetOptionsArr       = 0x0030;    // ProfileOptionsAsset -> Array<ProfileOptionData*>
constexpr size_t    kOffProfileAssetAutoSaveOnQuit   = 0x0060;    // ProfileOptionsAsset::AutoSaveOnQuit (bool)
constexpr size_t    kOffProfileOptUniqueId           = 0x0018;    // ProfileOptionData::UniqueId (CString)
constexpr size_t    kOffProfileOptBoolVal            = 0x0028;    // ProfileOptionDataBool::Value (bool)
constexpr size_t    kOffProfileOptFloatMin           = 0x0028;    // ProfileOptionDataFloat::Min (float)
constexpr size_t    kOffProfileOptFloatVal           = 0x0030;    // ProfileOptionDataFloat::Value (float)
constexpr size_t    kOffProfileNodeKeyName           = 0x0000;    // ProfileOptions 哈希节点: const char* keyName
constexpr size_t    kOffProfileNodeTypeTag           = 0x0008;    // ProfileOptions 哈希节点: uint32_t (1=Float, 2=Enum/Bool/Int)
constexpr size_t    kOffProfileNodeValue             = 0x0010;    // ProfileOptions 哈希节点: 实时生效值 (float 或 int32_t)
constexpr size_t    kOffProfileNodeOptData           = 0x0020;    // ProfileOptions 哈希节点: ProfileOptionData*
constexpr size_t    kOffProfileNodeNext              = 0x0028;    // ProfileOptions 哈希节点: Node* next

constexpr uintptr_t kRvaGunSwayVTable                = 0x2C7F768; // 活体 PID 34244 实锤: WeaponFiring+0x50/+0x148 -> GunSway*
constexpr size_t    kOffGunSwayInWeaponFiring        = 0x0050;    // WeaponFiring -> GunSway* (与 +0x148 同指)
constexpr size_t    kOffGunSwayMinDispDeg            = 0x00F8;    // float m_minDispersionAngle (deg, 实机匹配 Stand.NoZoom.BaseValue.minAngle 至 5 位小数)
constexpr size_t    kOffGunSwayCurDispDeg            = 0x00FC;    // float m_currentDispersionAngle (deg, 含姿态/移动/连发实时扩散)
constexpr size_t    kOffGunSwayMaxDispDeg            = 0x0100;    // float m_maxDispersionAngle (deg, 实机匹配 Stand.NoZoom.BaseValue.maxAngle 至 5 位小数)

// Wave 5.2 活体实锤 (PID 45604, Build 3779779): ClientEntityInteractionComponent 与地面/武器箱拾取锥角对齐
constexpr uintptr_t kRvaClientEntityInteractionVTable = 0x2D6C448; // ClientEntityInteractionComponent (soldier->m_components +0x38)
constexpr uintptr_t kInfoRvaClientEntityInteraction   = 0x3EE8458;
constexpr uintptr_t kInfoRvaEntityInteractionData     = 0x3ED0150; // EntityInteractionComponentData (+0x70 Interactions Array)
constexpr uintptr_t kInfoRvaDroppedWeaponInterData    = 0x3ED0738; // DroppedWeaponInteractionData (dist=3.0m, ang=135°)
constexpr uintptr_t kInfoRvaDroppedKitInterData       = 0x3ED08C0; // DroppedKitInteractionData
constexpr uintptr_t kInfoRvaWeaponPickupInterData     = 0x3ED09D8; // WeaponPickupInteractionData (原版 maxLookAtAngle 仅 20°!)
constexpr uintptr_t kInfoRvaAmmoPickupInterData       = 0x3ECFD98; // AmmoPickupInteractionData (原版 maxLookAtAngle 仅 20°!)
constexpr size_t    kOffEicDataInteractionsArr        = 0x0070;    // EntityInteractionComponentData::Interactions (Array<InteractionData*>)
constexpr size_t    kOffInteractionDist               = 0x0010;    // InteractionData::DistanceToInteract (float, meters)
constexpr size_t    kOffInteractionMaxLookAtDeg       = 0x0014;    // InteractionData::MaxLookAtAngle (float, degrees!)

// 活体实锤的 BF1 Build 3779779 运行时结构体成员偏移（零猜测！）
constexpr size_t kOffLevelInGameContext              = 0x0030; // ClientGameContext -> ClientLevel*
constexpr size_t kOffPlayerMgrInGameContext          = 0x0068; // ClientGameContext -> ClientPlayerManager*
constexpr size_t kOffPhysicsMgrInLevel               = 0x0108; // ClientLevel -> HavokPhysicsManager*
constexpr size_t kOffRayCasterInPhysicsMgr           = 0x0088; // HavokPhysicsManager -> IPhysicsRayCaster* (vtable[1]=physicsRayQuery)

constexpr size_t kOffSoldierDataInSoldier            = 0x0030; // ClientSoldierEntity -> SoldierEntityData*
constexpr size_t kOffHealthCompInSoldier             = 0x01D0; // ClientSoldierEntity -> BFClientSoldierHealthComponent*
constexpr size_t kOffClientWeaponInSoldier           = 0x0488; // ClientSoldierEntity -> ClientWeapon* (直达)
constexpr size_t kOffWeaponsCompInSoldier            = 0x0698; // ClientSoldierEntity -> ClientSoldierWeaponsComponent*
constexpr size_t kOffAimEntityInSoldier              = 0x06B8; // ClientSoldierEntity -> ClientAimEntity*
constexpr size_t kOffActiveWeaponInSoldier           = 0x06C0; // ClientSoldierEntity -> 当前活动 ClientSoldierWeapon* (1 跳直达!)

constexpr size_t kOffHealthCurInHealthComp           = 0x0020; // float m_health
constexpr size_t kOffHealthMaxInHealthComp           = 0x0024; // float m_maxHealth

constexpr size_t kOffSwcDataInSwc                    = 0x0010; // ClientSoldierWeaponsComponent -> SoldierWeaponsComponentData*
constexpr size_t kOffWeaponTransformInSwc            = 0x00F0; // ClientSoldierWeaponsComponent::m_weaponTransform (LinearTransform, +Z=Fwd/+X=Left)
constexpr size_t kOffAnt1InSwc                       = 0x08E0; // ClientSoldierWeaponsComponent -> ClientAntAnimatableEntity* (1P 159-bone CQ32)
constexpr size_t kOffAnt3InSwc                       = 0x08E8; // ClientSoldierWeaponsComponent -> ClientAntAnimatableEntity* (3P 310-bone WQ32, Wave 4.2 实机 PID 57744 实锤)
constexpr size_t kOffSoldierWeakPtrInPlayer          = 0x1D28; // ClientPlayer -> WeakPtr<ClientSoldierEntity> (tok -> *tok - 8, 固定机枪炮手实体直达)

constexpr size_t kOffAimSimInAimEntity               = 0x01A8; // ClientAimEntity -> ClientSoldierAimingSimulation* (vt=+0x2C67810)
constexpr size_t kOffYawInAimSim                     = 0x0030; // float m_yaw (atan2(-fwd.x, +fwd.z) mod 2pi)
constexpr size_t kOffPitchInAimSim                   = 0x0034; // float m_pitch (asin(fwd.y))

constexpr size_t kOffSwdInSoldierWeapon              = 0x0030; // ClientSoldierWeapon -> SoldierWeaponData*
constexpr size_t kOffClientWeaponInSoldierWeapon     = 0x4A30; // ClientSoldierWeapon -> ClientWeapon*
constexpr size_t kOffPredictedFiringInWeapon         = 0x4A48; // ClientSoldierWeapon -> WeaponFiring* (m_predictedFiring)
constexpr size_t kOffShootSpaceInClientWeapon        = 0x0040; // ClientWeapon::m_shootSpace (LinearTransform, +Z=Fwd/+X=Left)
constexpr size_t kOffWfdInWeaponFiring               = 0x0130; // WeaponFiring -> WeaponFiringData*
constexpr size_t kOffWeaponStateInWeaponFiring       = 0x0158; // int32_t m_weaponState
constexpr size_t kOffAmmoLoadedInWeaponFiring        = 0x0220; // int32_t m_projectilesLoaded (当前弹匣余弹)
constexpr size_t kOffAmmoReserveInWeaponFiring       = 0x0224; // int32_t m_projectilesInMagazines (备弹)
constexpr size_t kOffOverheatedInWeaponFiring        = 0x022E; // bool m_isOverheated (+0x120 + 0x10E, 活体 PID 47800 实锤)
constexpr size_t kOffOverheatInWeaponFiring          = 0x0230; // float m_overheat [0..1] (+0x120 + 0x110)
constexpr size_t kOffOverheatPenaltyInWeaponFiring   = 0x0234; // float m_overheatPenaltyTimer (+0x120 + 0x114)
constexpr size_t kOffHeatPerBulletInWeaponFiring     = 0x02A8; // float m_heatPerBullet (+0x120 + 0x188)
constexpr size_t kOffUsesOverheatInWeaponFiring      = 0x02C4; // bool m_usesOverheat (+0x120 + 0x1A4)

// Wave 4 活体实锤固定武器 / 载具炮手位结构体偏移 (PID 47800)
constexpr size_t kOffCamCompInTargetCamCb            = 0x0008; // ClientComponentTargetCameraCallback -> ClientCameraComponent*
constexpr size_t kOffCamCompDataInCamComp            = 0x0010; // ClientCameraComponent -> CameraComponentData*
constexpr size_t kOffEntryInCamComp                  = 0x0020; // ClientCameraComponent -> ClientDiceShooterVehicleEntryComponent*
constexpr size_t kOffAltViewInCamCompData            = 0x0118; // CameraComponentData -> AlternateCameraViewData*
constexpr size_t kOffAltViewEnabledInCamCompData     = 0x016B; // CameraComponentData::AlternateViewEnabled (bool)
constexpr size_t kOffRegViewFieldOfViewInCamCompData = 0x0088; // Wave 12: CameraComponentData::RegularView (+0x70) + 0x18 FieldOfView (float)
constexpr size_t kOffRegViewMeshInCamCompData        = 0x0090; // Wave 13: CameraComponentData::RegularView (+0x70) + 0x20 Mesh (void*)
constexpr size_t kOffRegViewLockMeshInCamCompData    = 0x00A6; // Wave 12: CameraComponentData::RegularView (+0x70) + 0x36 LockMeshToRenderView (bool)
constexpr size_t kOffEnableCamMeshInCamCompData      = 0x0168; // Wave 13: CameraComponentData::EnableCameraMesh (bool)
constexpr size_t kOffAltViewFieldOfView              = 0x0010; // Wave 12: AlternateCameraViewData::FieldOfView (float, deg)
constexpr size_t kOffAltViewMesh                     = 0x0038; // AlternateCameraViewData::Mesh (void*)
constexpr size_t kOffAltViewMaskBlueprint            = 0x0040; // AlternateCameraViewData::MaskMeshBlueprint (void*)
constexpr size_t kOffAltViewLockMesh                 = 0x0075; // AlternateCameraViewData::LockMeshToRenderView (bool)
constexpr size_t kOffAltViewFadeToBlack              = 0x0076; // AlternateCameraViewData::FadeToBlack (bool)
constexpr size_t kOffEntryDataInEntry                = 0x0010; // EntryComponent -> EntryComponentData*
constexpr size_t kOffPlayerInEntry                   = 0x0190; // EntryComponent -> ClientPlayer*
constexpr size_t kOffAttachedControllableInPlayer    = 0x1D38; // Wave 12: ClientPlayer::m_attachedControllable (ClientVehicleEntity* when in vehicle)
constexpr size_t kOffAttachedEntryIdInPlayer         = 0x1D40; // Wave 12: ClientPlayer::m_attachedEntryId (int32)
constexpr size_t kOffVehicleInDiceEntry              = 0x0AD8; // ClientDiceShooterVehicleEntryComponent -> ClientVehicleEntity*
constexpr size_t kOffAimEntityInDiceEntry            = 0x0AE0; // ClientDiceShooterVehicleEntryComponent -> ClientAimEntity*
constexpr size_t kOffAimSimDataInDiceEntry           = 0x0AF0; // ClientDiceShooterVehicleEntryComponent -> SoldierAimingSimulationData*
constexpr size_t kOffEntryClassInEntryData           = 0x0090; // EntryComponentData::EntryClass (int32)
constexpr size_t kOffEntryInputConceptDefInEntryData = 0x00A0; // Wave 12: EntryComponentData::InputConceptDefinition (Asset* -> +0x10 Name)
constexpr size_t kOffEntryOrderInEntryData           = 0x00D4; // EntryComponentData::EntryOrderNumber (int32)
constexpr size_t kOffEntryForbiddenForHuman          = 0x00F0; // Wave 12: EntryComponentData::ForbiddenForHuman (bool)
constexpr size_t kOffEntryShowSoldierInEntry         = 0x00F4; // Wave 12: EntryComponentData::ShowSoldierInEntry (bool)
constexpr size_t kOffEntryShow1pSoldierInEntry       = 0x00F5; // Wave 12: EntryComponentData::Show1pSoldierInEntry (bool)
constexpr size_t kOffVehicleDataInVehicle            = 0x0030; // ClientVehicleEntity -> VehicleEntityData*
constexpr size_t kOffCompCollInEntity                = 0x0038; // ClientGameEntity -> ComponentCollection*
constexpr size_t kOffHealthCompInControllable        = 0x01D0; // Wave 12: ClientControllableEntity -> ClientHealthComponent* (Soldier & Vehicle)
constexpr size_t kOffVehHealthCurInVehHealthComp     = 0x0040; // Wave 12: ClientVehicleHealthComponent::m_vehicleHealth (float)
constexpr size_t kOffVehCategoryInVehData            = 0x0130; // VehicleEntityData::HudData+0x50 CString ("vehicles.stationary")
constexpr size_t kOffVehIsHeavyStationaryInVehData   = 0x0156; // Wave 12: VehicleEntityData::HudData (+0xE0) + 0x76 IsHeavyStationary (bool)
constexpr size_t kOffVehImitateSoldierInvInVehData   = 0x0157; // Wave 12: VehicleEntityData::HudData (+0xE0) + 0x77 ImitateSoldierInventory (bool)
constexpr size_t kOffVehTypeStrInVehData             = 0x01D8; // VehicleEntityData::ControllableType (CString)
constexpr size_t kOffVehFrontHealthZoneMaxHp         = 0x01F8; // Wave 12: VehicleEntityData::FrontHealthZone (+0x1F8) + 0x00 MaxHealth (float)
constexpr size_t kOffVehNameSidInVehData             = 0x02F8; // VehicleEntityData::NameSid (CString)
constexpr size_t kOffVehMaxPlayersInVehData          = 0x0300; // VehicleEntityData::MaxPlayersInVehicle (int32)
constexpr size_t kOffVehCanBeRepairedInVehData       = 0x03BD; // Wave 12: VehicleEntityData::CanBeRepaired (bool)
constexpr size_t kOffAimTransformInAimEntity         = 0x00C0; // ClientAimEntity::m_aimTransform (LinearTransform)
constexpr size_t kOffBaseTransformInAimEntity        = 0x0100; // ClientAimEntity::m_baseTransform (炮座/车体世界基底!)
constexpr size_t kOffVehicleInAimEntity              = 0x01A0; // ClientAimEntity -> ClientVehicleEntity*
constexpr size_t kOffCwcDataInCwc                    = 0x0010; // ClientWeaponComponent -> WeaponComponentData*
constexpr size_t kOffCwcFlagsInCwc                   = 0x0028; // ClientWeaponComponent active bitmask (bit 2 = 0x04 active)
constexpr size_t kOffCwcClientWeapon                 = 0x30C0; // ClientWeaponComponent -> ClientWeapon*
constexpr size_t kOffCwcReplication                  = 0x30C8; // ClientWeaponComponent -> ClientWeaponComponentReplication*
constexpr size_t kOffCwcOwningEntry                  = 0x3108; // ClientWeaponComponent -> owning EntryComponent*
constexpr size_t kOffWeaponFiringInCwcRepl           = 0x0008; // ClientWeaponComponentReplication -> WeaponFiring*
constexpr size_t kOffWcdShootspace                   = 0x0090; // WeaponComponentData::Shootspace (LinearTransform)
constexpr size_t kOffWcdWeaponFiringData             = 0x0110; // WeaponComponentData::WeaponFiring (WeaponFiringData*)
constexpr size_t kOffWcdCustomWeaponType             = 0x0130; // Wave 12: WeaponComponentData::CustomWeaponType (IndirectFireWeaponData*)
constexpr size_t kOffWcdClassification               = 0x013C; // WeaponComponentData::Classification (int32)
constexpr size_t kOffWcdOverrideShootspace           = 0x015D; // WeaponComponentData::OverrideShootspace (bool)
constexpr size_t kOffAimStandMinPitch                = 0x0020; // SoldierAimingSimulationData::StandPose.MinimumPitch (deg)
constexpr size_t kOffAimStandMaxPitch                = 0x0024; // SoldierAimingSimulationData::StandPose.MaximumPitch (deg)
constexpr size_t kOffRotBodyUseDamping               = 0x0042; // RotationBodyData::UseAngularMomentumDamping (bool)
constexpr size_t kOffRotBodyDamping                  = 0x0020; // RotationBodyData::AngularMomentumDamping (float)

// Build 3779779 TypeInfoData (info_va - 0x140000000) 权威锚点 (local/fb_types_3779779.json)
constexpr uintptr_t kInfoRvaCamera                   = 0x3E2CF38;
constexpr uintptr_t kInfoRvaTargetCamera             = 0x3E2CFE0;
constexpr uintptr_t kInfoRvaFpsCamera                = 0x3E23BB8;
constexpr uintptr_t kInfoRvaVeniceFpsCamera          = 0x3EAF0A0;
constexpr uintptr_t kInfoRvaVehicleCamera            = 0x3E29AB0;
constexpr uintptr_t kInfoRvaStaticCamera             = 0x3E29D88;
constexpr uintptr_t kInfoRvaChaseCamera              = 0x3E23790;
constexpr uintptr_t kInfoRvaUavCamera                = 0x3EAEF50;
constexpr uintptr_t kInfoRvaAnimatedSoldierCamera    = 0x3EAF298;
constexpr uintptr_t kInfoRvaCameraTrackCamera        = 0x3E239C0;
constexpr uintptr_t kInfoRvaSoldierCameraTrackCamera = 0x3E8C980;
constexpr uintptr_t kInfoRvaFreeCamera               = 0x3E23B10;
constexpr uintptr_t kInfoRvaDemoRecorderCamera       = 0x3E23AA0;
constexpr uintptr_t kInfoRvaSpecFreeCamera           = 0x3EBBE58;
constexpr uintptr_t kInfoRvaSpecOverviewCamera       = 0x3EBBF38;

constexpr uintptr_t kInfoRvaClientSoldierEntity      = 0x3E890E8;
constexpr uintptr_t kInfoRvaSoldierEntityData        = 0x3E91E50;
constexpr uintptr_t kInfoRvaBfSoldierHealthComp      = 0x3ECBB50;
constexpr uintptr_t kInfoRvaSoldierHealthComp        = 0x3E8BE50;
constexpr uintptr_t kInfoRvaCharHealthComp           = 0x3E29B58;
constexpr uintptr_t kInfoRvaSoldierWeaponsComp       = 0x3E8AE98;
constexpr uintptr_t kInfoRvaSoldierWeaponsCompData   = 0x3E91EF8;
constexpr uintptr_t kInfoRvaClientSoldierWeapon      = 0x3E8AE60;
constexpr uintptr_t kInfoRvaClientWeapon             = 0x3F378E8;
constexpr uintptr_t kInfoRvaSoldierWeaponData        = 0x3E92B00;
constexpr uintptr_t kInfoRvaAimingSimData            = 0x3E92E10;
constexpr uintptr_t kInfoRvaWeaponFiringData         = 0x3F39978;
constexpr uintptr_t kInfoRvaFiringFunctionData       = 0x3F39DD8;
constexpr uintptr_t kInfoRvaGunSwayData              = 0x3E92D30;
constexpr uintptr_t kInfoRvaClientIKComponent        = 0x3E2B290;
constexpr uintptr_t kInfoRvaIKComponentData          = 0x3E520F8;
constexpr uintptr_t kInfoRvaPhysicsManager           = 0x3E665F0;
constexpr uintptr_t kInfoRvaClientAntAnimatable      = 0x3E262F0;
constexpr uintptr_t kInfoRvaClientRagdollComponent   = 0x3E8C048;
constexpr uintptr_t kInfoRvaClientBoneCollisionComp  = 0x3E8BDA8;
constexpr uintptr_t kInfoRvaClientSoldierBodyComp    = 0x3E8BF68;
constexpr uintptr_t kInfoRvaSkeletonAsset            = 0x3E164D8;
constexpr uintptr_t kInfoRvaRagdollComponentData     = 0x3E8E1E8;
constexpr uintptr_t kInfoRvaAntAnimatableEntityData  = 0x3E57360;
// Wave 4 TypeInfoData RVAs (local/fb_types_3779779.json)
constexpr uintptr_t kInfoRvaDiceShooterVehEntry      = 0x3DE3D28;
constexpr uintptr_t kInfoRvaClientVehEntry           = 0x3E2B418;
constexpr uintptr_t kInfoRvaClientPlayerEntry        = 0x3E227D8;
constexpr uintptr_t kInfoRvaClientEntry              = 0x3E22928;
constexpr uintptr_t kInfoRvaClientVehicleEntity      = 0x3E23178;
constexpr uintptr_t kInfoRvaClientCameraComponent    = 0x3E22810;
constexpr uintptr_t kInfoRvaCameraCompData           = 0x3E514F0;
constexpr uintptr_t kInfoRvaAltCameraViewData        = 0x3E4ABA0;
constexpr uintptr_t kInfoRvaWeaponCompData           = 0x3F39BA8;
constexpr uintptr_t kInfoRvaClientWeaponComponent    = 0x3F37E68;
constexpr uintptr_t kInfoRvaRotationBodyData         = 0x3E61550;
constexpr uintptr_t kInfoRvaChildRotationBodyData    = 0x3E4A8C8;
constexpr uintptr_t kInfoRvaVehicleEntityData        = 0x3E51B10;
constexpr uintptr_t kInfoRvaClientAimEntity          = 0x3E8AF40;
// Wave 12 TypeInfoData RVAs (local/fb_types_3779779.json)
constexpr uintptr_t kInfoRvaClientBFVehicleHealthComp = 0x3EE85E0; // ClientBFVehicleHealthComponent
constexpr uintptr_t kInfoRvaClientVehicleHealthComp   = 0x3E2B220; // ClientVehicleHealthComponent
constexpr uintptr_t kInfoRvaClientHorseHealthComp     = 0x3EE84C8; // ClientHorseHealthComponent
constexpr uintptr_t kInfoRvaClientControllableHealth  = 0x3E226C0; // ClientControllableHealthComponent
constexpr uintptr_t kInfoRvaClientIndirectFireWeapon  = 0x3EC56F0; // ClientIndirectFireWeapon
constexpr uintptr_t kInfoRvaIndirectFireWeaponData    = 0x3EB9190; // IndirectFireWeaponData

// Wave 11.1: 全兵种运行时 WeaponModifier、变体解锁资产与真实倍率配置反射锚点 (local/fb_types_3779779.json)
constexpr uintptr_t kInfoRvaSoldierWeaponBlueprint   = 0x3E8DEA0; // SoldierWeaponBlueprint (+0x0010 = Asset::Name CString; SoldierWeaponData + 0x01D0)
constexpr uintptr_t kInfoRvaSoldierWeaponUnlockAsset = 0x3E92438; // SoldierWeaponUnlockAsset (+0x0010 = Asset::Name CString)
constexpr uintptr_t kInfoRvaWeaponZoomLevelData      = 0x3E91F68; // WeaponZoomLevelData (+0x0010 = RenderFov float, +0x002C = SightType int32)
constexpr uintptr_t kInfoRvaZoomLevelData            = 0x3E920B8; // ZoomLevelData (+0x0010 = FieldOfView float, +0x008D = FadeToBlack bool, +0x008F = UseWeaponMeshZoom1p bool)
constexpr uintptr_t kInfoRvaWeaponZoomLevelModifier  = 0x3E92278; // WeaponZoomLevelModifier (+0x0018 = ZoomLevelIndex int32, +0x0020 = ZoomLevelData*, +0x0028 = WeaponZoomLevelData*)
constexpr uintptr_t kInfoRvaWeaponZoomModifier       = 0x3E92358; // WeaponZoomModifier (+0x0018 = ZoomRenderFov float, 玩家配装倍率滑条最高优先级!)
constexpr uintptr_t kInfoRvaWeaponOwnerModifier      = 0x3F39A20; // WeaponOwnerModifier (+0x0018 = SoldierWeaponUnlockAsset*)
constexpr uintptr_t kInfoRvaWeaponAimSimModifier     = 0x3E926D8; // WeaponAimingSimulationModifier (+0x0018 = SoldierAimingSimulationData*)

// Wave 2: SkeletonAsset / Ragdoll / AntAnimatable / InputConceptIdentifiers (local/fb_types_3779779.json 实锤)
constexpr size_t    kOffSkeletonBoneNames            = 0x0018; // SkeletonAsset::BoneNames (Array<const char*>)
constexpr size_t    kOffSkeletonHierarchy            = 0x0028; // SkeletonAsset::Hierarchy (Array<int32_t>)
constexpr size_t    kOffRagdollDataSkeleton          = 0x0078; // RagdollComponentData::SkeletonAsset*
constexpr size_t    kOffAntDataMasterSkeleton        = 0x0088; // AntAnimatableEntityData +0x20 AnimationData +0x68 MasterSkeletonAsset*
constexpr size_t    kOffRagdollPoseResultData        = 0x0088; // ClientRagdollComponent::m_ragdollTransforms (UpdatePoseResultData)
constexpr size_t    kOffPoseActiveWorldTransforms    = 0x0020; // UpdatePoseResultData::m_ActiveWorldTransforms (QuatTransform*)

constexpr uintptr_t kRvaRdataSecBegin                = 0x298D000;
constexpr uintptr_t kRvaRdataSecEnd                  = 0x347D000;

// Wave 3.3: Build 3779779 (BF1_Legacy) .rdata 离线实锤 Engine/Input 虚表集群与常用桩函数
//   +0x2AFD2D0: IInputDevice 纯虚基类 (10槽)
//   +0x2AFD320: Keyboard (WindowsKeyboard, 紧邻 GUID_SysKeyboard @ +0x2AFD378)
//   +0x2AFD8E8: DirectInput/Pad 设备 (12槽, 紧邻 Controls_Pov4East)
//   +0x2AFD948: Mouse/Device (13槽)
//   +0x2AFD9B0: Mouse/Input 子接口 (9槽, 紧邻 MouseRawInput)
//   +0x2AFDA08: RawInputMouse / InputNode (24槽, 紧邻 MouseRawInput)
//   +0x2AFDAC8: Pad / InputDevice (20槽, 与 Gamepad +0x2B07D60 共享槽 [11..16])
//   +0x2AFDCB8: Input 辅助/次接口 (7槽, vt[5]=+0xB591C0 sz=0x13D)
//   +0x2AFDD10: Input 辅助/次接口 (5槽, vt[3]=+0xB5C2A0 sz=0x15E)
//   +0x2AFDD50: InputManager (2槽, 紧邻 "InputManager")
//   +0x2B07D60: Gamepad / Joystick (19槽, 紧邻 "Gamepad Button")
constexpr uintptr_t kRvaInputVtClusterBegin          = 0x2AFD2D0;
constexpr uintptr_t kRvaInputVtClusterEnd            = 0x2AFDD60;
constexpr uintptr_t kRvaGamepadVt                    = 0x2B07D60;
constexpr uintptr_t kRvaGameClientVtBegin            = 0x2AFB000;
constexpr uintptr_t kRvaGameClientVtEnd              = 0x2B16000;
constexpr uintptr_t kRvaMinBorderVt                  = 0x2AF0000; // 严格排除 ANT 动画虚表 (如 +0x29EA620)
constexpr uintptr_t kRvaInputHelperVt5               = 0x2AFDD10;
constexpr uintptr_t kRvaPureCallFn                   = 0x1B25DEE;
constexpr uintptr_t kRvaNoopRet0Fn                   = 0x02DCA30;
constexpr uintptr_t kRvaNoopRetVoidFn                = 0x02FA110;
constexpr uintptr_t kRvaNoopRet1Fn                   = 0x10B2500;

// InputConceptIdentifiers (Build 3779779 fb_types_3779779.json 精确枚举值, ConceptSize = 279)
constexpr size_t    kConceptSize                     = 279;
constexpr uint32_t  kConceptMoveFB                   = 0;
constexpr uint32_t  kConceptMoveLR                   = 1;
constexpr uint32_t  kConceptMoveForward              = 2;
constexpr uint32_t  kConceptMoveBackward             = 3;
constexpr uint32_t  kConceptMoveLeft                 = 4;
constexpr uint32_t  kConceptMoveRight                = 5;
constexpr uint32_t  kConceptYaw                      = 6;
constexpr uint32_t  kConceptPitch                    = 7;
constexpr uint32_t  kConceptFire                     = 10;
constexpr uint32_t  kConceptFireCountermeasure       = 12; // Wave 12: Vehicle Self-Repair (X)
constexpr uint32_t  kConceptReload                   = 13;
constexpr uint32_t  kConceptZoom                     = 14;
constexpr uint32_t  kConceptToggleCamera             = 15; // Wave 12: 1P/3P Toggle (C) — blocked in Phase 1 VR!
constexpr uint32_t  kConceptSprint                   = 16;
constexpr uint32_t  kConceptJump                     = 30;
constexpr uint32_t  kConceptCrouch                   = 31;
constexpr uint32_t  kConceptCrouchOnHold             = 32;
constexpr uint32_t  kConceptProne                    = 33;
constexpr uint32_t  kConceptInteract                 = 34;
constexpr uint32_t  kConceptExtraGadget              = 39; // GasMask (T)
constexpr uint32_t  kConceptSelectInv1               = 41; // Primary
constexpr uint32_t  kConceptSelectInv2               = 42; // Secondary
constexpr uint32_t  kConceptSelectInv3               = 43; // Gadget1
constexpr uint32_t  kConceptSelectInv4               = 44; // Gadget2
constexpr uint32_t  kConceptSelectInv6               = 46; // EquipMelee
constexpr uint32_t  kConceptSwitchPrimary            = 50;
constexpr uint32_t  kConceptSwitchGadget1            = 53;
constexpr uint32_t  kConceptSwitchGadget2            = 54;
constexpr uint32_t  kConceptMeleeAttack              = 55;
constexpr uint32_t  kConceptThrowGrenade             = 57;
constexpr uint32_t  kConceptCycleFireMode            = 58;
constexpr uint32_t  kConceptNextPosition             = 66; // Cycle Vehicle Seat
constexpr uint32_t  kConceptMapSize                  = 80; // BigMap (M)
constexpr uint32_t  kConceptCommMenu1                = 89; // Spot / CommoRose (Q)
constexpr size_t    kNumDiscreteNativeActions        = 21;

// 反射数据库实锤字段偏移
constexpr size_t kOffUISettingsDrawEnable            = 0x0048; // UISettings::DrawEnable (bool)
constexpr size_t kOffSoldierDataAimFollowEye         = 0x0186; // SoldierEntityData::AimFollowEyeTransform (bool)
constexpr size_t kOffSwcDataAimDir                   = 0x0070; // SoldierWeaponsComponentData::AimDir (LinearTransform)
constexpr size_t kOffSwcDataUseExternalAimDir        = 0x08F0; // SoldierWeaponsComponentData::UseExternalAimDir (bool)
constexpr size_t kOffSwdWeaponClass                  = 0x0080; // WeaponEntityData::WeaponClass (WeaponClassEnum)
constexpr size_t kOffSwdWeaponFiringData             = 0x0090; // WeaponEntityData::WeaponFiring (WeaponFiringData*)
constexpr size_t kOffSwdDamageGiverName              = 0x0180; // SoldierWeaponData::DamageGiverName (CString)
constexpr size_t kOffSwdZoomLevelsArr                = 0x0188; // SoldierWeaponData::ZoomLevels (Array<WeaponZoomLevelData*>)
constexpr size_t kOffSwdWeaponModifierData           = 0x0190; // SoldierWeaponData::WeaponModifierData (Array<WeaponModifierData>, stride 24B: +0x00 Guid16, +0x10 Array<WeaponModifierBase*>)
constexpr size_t kOffSwdAimingController             = 0x0198; // SoldierWeaponData::AimingController (SoldierAimingSimulationData*)
constexpr size_t kOffAssetName                       = 0x0010; // Asset::Name (CString)
constexpr size_t kOffSwUnlockToBlueprintArr          = 0x0108; // SoldierWeaponUnlockAsset::UnlockToBlueprintBundle (Array<UnlockToBlueprintBundle>, stride 80B: +0x00 Guid16)
constexpr size_t kOffSwdAnimBaseSet                  = 0x01B8; // SoldierWeaponData::AnimBaseSet (WeaponAnimBaseSetEnum)
constexpr size_t kOffSwdWeaponBlueprint              = 0x01D0; // SoldierWeaponData::SoldierWeaponBlueprint (SoldierWeaponBlueprint*)
constexpr size_t kOffSwdPersistenceId                = 0x01D8; // SoldierWeaponData::PersistenceId (CString)
constexpr size_t kOffSwdMaxRangeMeterDistance        = 0x01F4; // SoldierWeaponData::MaxRangeMeterDistance (float)
constexpr size_t kOffSwdAllowPeekOverCover           = 0x020D; // SoldierWeaponData::AllowPeekOverCover (bool)
constexpr size_t kOffSwdIsOneHanded                  = 0x0216; // SoldierWeaponData::IsOneHanded (bool)
constexpr size_t kOffSwdEnableBreathControl          = 0x021A; // SoldierWeaponData::EnableBreathControl (bool)
constexpr size_t kOffSwdUseDetailedRangeQuery        = 0x021D; // SoldierWeaponData::UseDetailedRangeMeterQuery (bool)
constexpr size_t kOffWepZoomRenderFov                = 0x0010; // WeaponZoomLevelData::RenderFov (float, deg)
constexpr size_t kOffWepZoomSightType                = 0x002C; // WeaponZoomLevelData::SightType (SightType enum)
constexpr size_t kOffAimDataZoomLevelsArr            = 0x0010; // SoldierAimingSimulationData::ZoomLevels (Array<ZoomLevelData*>)
constexpr size_t kOffAimDataUpdateCameraFov          = 0x00A9; // SoldierAimingSimulationData::UpdateCameraFOV (bool)
constexpr size_t kOffZoomLevelFov                    = 0x0010; // ZoomLevelData::FieldOfView (float, deg)
constexpr size_t kOffZoomLevelFadeToBlack            = 0x008D; // ZoomLevelData::FadeToBlackInZoomTransition (bool)
constexpr size_t kOffZoomLevelUseWeaponMesh1p        = 0x008F; // ZoomLevelData::UseWeaponMeshZoom1p (bool)
constexpr size_t kOffWepZoomLevelModIndex            = 0x0018; // WeaponZoomLevelModifier::ZoomLevelIndex (int32)
constexpr size_t kOffWepZoomLevelModZoomData         = 0x0020; // WeaponZoomLevelModifier::ZoomLevel (ZoomLevelData*)
constexpr size_t kOffWepZoomLevelModWepZoomData      = 0x0028; // WeaponZoomLevelModifier::WeaponZoomLevel (WeaponZoomLevelData*)
constexpr size_t kOffWepZoomModRenderFov             = 0x0018; // WeaponZoomModifier::ZoomRenderFov (float, deg)
constexpr size_t kOffWepOwnerModUnlock               = 0x0018; // WeaponOwnerModifier::Unlock (SoldierWeaponUnlockAsset*)
constexpr size_t kOffWepAimSimModAimData             = 0x0018; // WeaponAimingSimulationModifier::AimingController (SoldierAimingSimulationData*)
constexpr size_t kOffWfdPrimaryFire                  = 0x0010; // WeaponFiringData::PrimaryFire (FiringFunctionData*)
constexpr size_t kOffWfdWeaponSway                   = 0x0038; // WeaponFiringData::WeaponSway (GunSwayData*)
constexpr size_t kOffFfdWeaponDispStandMin           = 0x0010; // FiringFunctionData::WeaponDispersion.StandDispersion.MinAngle (deg)
constexpr size_t kOffFfdWeaponDispCrouchMin          = 0x002C; // FiringFunctionData::WeaponDispersion.CrouchDispersion.MinAngle (deg)
constexpr size_t kOffFfdWeaponDispProneMin           = 0x0048; // FiringFunctionData::WeaponDispersion.ProneDispersion.MinAngle (deg)
constexpr size_t kOffFfdShotInitialPosition          = 0x0080; // FiringFunctionData::Shot.InitialPosition (Vec3)
constexpr size_t kOffFfdShotInitialDirection         = 0x0090; // FiringFunctionData::Shot.InitialDirection (Vec3)
constexpr size_t kOffFfdShotInitialSpeed             = 0x00A0; // FiringFunctionData::Shot.InitialSpeed (Vec3)
constexpr size_t kOffFfdShotInheritWeaponSpeed       = 0x00D0; // FiringFunctionData::Shot.InheritWeaponSpeedAmount (float)
constexpr size_t kOffFfdShotBulletsPerShell          = 0x0104; // FiringFunctionData::Shot.NumberOfBulletsPerShell (uint32)
constexpr size_t kOffFfdShotForceSpawnToCam          = 0x0112; // FiringFunctionData::Shot.ForceSpawnToCamera (bool)
constexpr size_t kOffFfdShotSpawnVisualAtBone        = 0x0113; // FiringFunctionData::Shot.SpawnVisualAtWeaponBone (bool)
constexpr size_t kOffFfdShotActiveForceSpawnToCam    = 0x0114; // FiringFunctionData::Shot.ActiveForceSpawnToCamera (bool)
constexpr size_t kOffFfdFireLogicRateOfFire          = 0x0224; // FiringFunctionData::FireLogic.RateOfFire (float)
constexpr size_t kOffFfdFireLogicType                = 0x0240; // FiringFunctionData::FireLogic.FireLogicType (int32)
constexpr size_t kOffFfdAmmoMagCapacity              = 0x0268; // FiringFunctionData::Ammo.MagazineCapacity (int32)
constexpr size_t kOffGunSwayDispersionArr            = 0x0010; // GunSwayData::Dispersion (Array<GunSwayDispersionData>, count=24, 24B/elem)
constexpr size_t kOffGunSwayRecoilArr                = 0x0018; // GunSwayData::Recoil (Array<GunSwayRecoilData>, count=6, 24B/elem)
constexpr size_t kOffGunSwayStandNoZoom              = 0x0038; // GunSwayData::Stand.NoZoom (GunSwayBaseMoveJumpData, 0x78 bytes)
constexpr size_t kOffGunSwayStandNoZoomBase          = 0x0038; // GunSwayData::Stand.NoZoom.BaseValue (GunSwayDispersionData: 0x18 bytes)
constexpr size_t kOffGunSwayStandNoZoomRecoil        = 0x0098; // GunSwayData::Stand.NoZoom.Recoil (GunSwayRecoilData: 0x18 bytes)
constexpr size_t kOffGunSwayStandZoom                = 0x00B0; // GunSwayData::Stand.Zoom (GunSwayBaseMoveJumpData, 0x78 bytes)
constexpr size_t kOffGunSwayCrouchNoZoom             = 0x0128; // GunSwayData::Crouch.NoZoom (GunSwayBaseMoveData, 0x48 bytes)
constexpr size_t kOffGunSwayCrouchZoom               = 0x0170; // GunSwayData::Crouch.Zoom (GunSwayBaseMoveData, 0x48 bytes)
constexpr size_t kOffGunSwayProneNoZoom              = 0x01B8; // GunSwayData::Prone.NoZoom (GunSwayBaseMoveData, 0x48 bytes)
constexpr size_t kOffGunSwayProneZoom                = 0x0200; // GunSwayData::Prone.Zoom (GunSwayBaseMoveData, 0x48 bytes)
constexpr size_t kOffGunSwayFirstShotNoZoomDispMult  = 0x03CC; // GunSwayData::FirstShotNoZoomDispersionMultiplier (float)
constexpr size_t kOffGunSwayFirstShotZoomDispMult    = 0x03D0; // GunSwayData::FirstShotZoomDispersionMultiplier (float)
constexpr size_t kOffGunSwayCameraRecoil             = 0x03E0; // GunSwayData::CameraRecoil (CameraRecoilData*)
constexpr size_t kOffGunSwayCameraRecoilWhenZoomed   = 0x03E8; // GunSwayData::CameraRecoilWhenZoomed (bool)
constexpr size_t kOffIKDataTransform                 = 0x0020; // ComponentData::Transform (LinearTransform)
constexpr size_t kOffIKDataEffector                  = 0x0070; // IKComponentData::IKEffector (0=IKLeftHand, 1=IKRightHand)
constexpr size_t kOffIKDataHIK                       = 0x0074; // IKComponentData::IKData (HIKData: ReachT, ReachR, Pull, Resist)

// Build 3779779 活体实锤 Zero-Code-Patch 堆实例影子虚表槽位
constexpr size_t kShadowVTableSlots                  = 320; // 覆盖 ClientSoldierEntity(247槽) 与 ClientSoldierWeaponsComponent(256+槽)
constexpr size_t kSlotSolGetFirstPersonFov           = 119; // ClientSoldierEntity::vt[119] (+0x3B8, RVA +0x136EC50) 返回 45.0f 或 -1.0f 跳过哨兵
constexpr size_t kSlotSwcUpdate                      = 44;  // ClientSoldierWeaponsComponent::vt[44] (+0x160, RVA +0x13DA2D0 -> +0x13DA73D -> +0x13EE360)
constexpr size_t kSlotWeaponSetTransform             = 27;  // ClientSoldierWeapon::vt[27] (+0xD8, RVA +0x0CC2D90 -> +0x6142860 -> +0x6145C60 加密变换写入)
constexpr size_t kSlotAnt1Sub50GetChunkOrigin        = 4;   // ant1+0x50::vt[4] (+0x20, RVA +0xBD6E00 -> 返回 &ant1_1A0->m_50[0]，在 1P 蒙皮/挂件/1P手臂前精确触发)
constexpr size_t kSlotMountedCwcUpdate               = 44;  // Wave 4: ClientWeaponComponent::vt[44] (+0x160, RVA +0x1B02080 仿真线程射击与发射空间更新)

// BF1 Build 3779779 .code 全局数据节范围 (用于零硬编码自发现 ClientGameContext 单例)
constexpr uintptr_t kRvaCodeDataSecBegin             = 0x347D000;
constexpr uintptr_t kRvaCodeDataSecEnd               = 0x3B8A000;

constexpr float kSingleHandedJitterMaxRad            = 0.036f; // ~2.06 度零均值各向同性枪口散布抖动半径
constexpr float kMaxReticleRaycastMeters             = 500.0f;
constexpr float kDefaultReticleDistanceMeters        = 50.0f;

// =============================================================================
// 零代码段补丁 SEH 内存安全读写封装（严格禁止写入 bf1.exe PE 镜像范围！）
// =============================================================================
uintptr_t g_cachedImgBase = 0;
size_t    g_cachedImgSize = 0;

void EnsureImageBoundsCached() noexcept {
    if (g_cachedImgBase != 0 && g_cachedImgSize != 0) return;
    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) return;
    const uintptr_t base = reinterpret_cast<uintptr_t>(hExe);
    g_cachedImgBase = base;
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE) {
                g_cachedImgSize = nt->OptionalHeader.SizeOfImage;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_cachedImgSize = 0x0D000000;
    }
}

bool IsValidUserPtr(uintptr_t addr) noexcept {
    return (addr >= 0x10000ULL && addr <= 0x00007FFFFFFE0000ULL);
}

bool IsSafeHeapWriteTarget(uintptr_t addr, size_t len) noexcept {
    if (!IsValidUserPtr(addr) || len == 0 || !IsValidUserPtr(addr + len)) return false;
    EnsureImageBoundsCached();
    // 铁律：严禁向 bf1.exe 镜像区间 (.link/.xcode/.rdata/.pdata/.xtext 等) 写入任何字节！
    if (g_cachedImgBase != 0 && g_cachedImgSize != 0) {
        const uintptr_t imgEnd = g_cachedImgBase + g_cachedImgSize;
        if (addr < imgEnd && (addr + len) > g_cachedImgBase) {
            return false;
        }
    }
    return true;
}

bool SafeReadMem(uintptr_t addr, void* dst, size_t len) noexcept {
    if (!IsValidUserPtr(addr) || !dst || len == 0) return false;
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeWriteMem(uintptr_t addr, const void* src, size_t len) noexcept {
    if (!IsSafeHeapWriteTarget(addr, len) || !src) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), src, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeWriteByte(uintptr_t addr, uint8_t val) noexcept {
    return SafeWriteMem(addr, &val, sizeof(val));
}

bool SafeWriteFloat(uintptr_t addr, float val) noexcept {
    return SafeWriteMem(addr, &val, sizeof(val));
}

bool IsInBf1ExecSections(uintptr_t va, uintptr_t imgBase) noexcept {
    if (!imgBase || va < imgBase) return false;
    const uintptr_t rva = va - imgBase;
    const bool inLink  = (rva >= 0x0001000ULL && rva < 0x2791000ULL);
    const bool inXcode = (rva >= 0x3FFE000ULL && rva < 0xCD2A000ULL);
    return inLink || inXcode;
}

// 纯 POD 原子 CAS 虚表指针切换（严格禁止写 PE 镜像，绝不向已被引擎析构/复用的旧对象写回）
bool SafeSwapVPtrAtomic(uintptr_t objAddr, uintptr_t expectedOldVt, uintptr_t newVt) noexcept {
    if (!IsSafeHeapWriteTarget(objAddr, sizeof(uintptr_t)) || (objAddr & 0x7) != 0) return false;
    __try {
        auto* slot = reinterpret_cast<volatile LONG64*>(objAddr);
        const LONG64 prev = InterlockedCompareExchange64(
            slot, static_cast<LONG64>(newVt), static_cast<LONG64>(expectedOldVt));
        return static_cast<uintptr_t>(prev) == expectedOldVt;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// =============================================================================
// Zero-Code-Patch 堆实例影子虚表前向状态（保留 vtable[-1] 与全量槽位，绝不修改 .rdata/.link/.xcode）
// =============================================================================
struct alignas(16) ShadowVTableStorage {
    uintptr_t entries[kShadowVTableSlots + 1]{}; // [0] = origVTable[-1], [1..N] = vtable[0..N-1]
    uintptr_t  VTableAddr() const noexcept { return reinterpret_cast<uintptr_t>(&entries[1]); }
};

ShadowVTableStorage      g_solShadowStorage{};
ShadowVTableStorage      g_swcShadowStorage{};
ShadowVTableStorage      g_ant1Sub50ShadowStorage{};
ShadowVTableStorage      g_ant3Sub50ShadowStorage{};
ShadowVTableStorage      g_cwcShadowStorage{};
ShadowVTableStorage      g_imouseShadowStorage{};
ShadowVTableStorage      g_ikbShadowStorage{};

// Wave 14 (Bug 3): 私有 16B 对齐 SWCD / WCD 克隆存储与 RAII 原子 m_data 作用域切换守卫
//   - 严禁原地改写多核 64 人共享 .ebx SoldierWeaponsComponentData (0x900) 与 WeaponComponentData (0x170)！
//   - 静态永不释放存储确保即便并发渲染线程 (build_skin_48b) 在 ~50us vt[44] 窗口内读取 m_data 也绝无 UAF；
//   - 作用域结束即刻原子 CAS 还原 self+0x10 -> curOrigPtr，保证 ~Component 析构时 refcount 与生命周期 100% 洁净！
struct alignas(16) SwcdCloneStorage {
    uint8_t bytes[FrostbiteWeaponBridge::kSizeofSoldierWeaponsCompData]{};
};
struct alignas(16) WcdCloneStorage {
    uint8_t bytes[FrostbiteWeaponBridge::kSizeofWeaponCompData]{};
};
static_assert(alignof(SwcdCloneStorage) == 16 && sizeof(SwcdCloneStorage) == 0x900, "SWCD clone layout mismatch");
static_assert(alignof(WcdCloneStorage)  == 16 && sizeof(WcdCloneStorage)  == 0x170, "WCD clone layout mismatch");

SwcdCloneStorage         g_localSwcdClone{};
std::atomic<uintptr_t>   g_localSwcdOrigPtr{ 0 };
WcdCloneStorage          g_mountedWcdClone{};
std::atomic<uintptr_t>   g_mountedWcdOrigPtr{ 0 };

struct ScopedDataPtrSwapGuard {
    uintptr_t slotAddr = 0;
    uintptr_t cloneAddr = 0;
    uintptr_t origPtr = 0;
    bool swapped = false;

    ScopedDataPtrSwapGuard() = default;
    ScopedDataPtrSwapGuard(const ScopedDataPtrSwapGuard&) = delete;
    ScopedDataPtrSwapGuard& operator=(const ScopedDataPtrSwapGuard&) = delete;

    bool Engage(uintptr_t inSlotAddr, uintptr_t inOrigPtr, uintptr_t inCloneAddr) noexcept {
        if (!inSlotAddr || !inOrigPtr || !inCloneAddr || inOrigPtr == inCloneAddr) {
            return false;
        }
        std::atomic_thread_fence(std::memory_order_release);
        if (SafeSwapVPtrAtomic(inSlotAddr, inOrigPtr, inCloneAddr)) {
            slotAddr = inSlotAddr;
            origPtr = inOrigPtr;
            cloneAddr = inCloneAddr;
            swapped = true;
            return true;
        }
        return false;
    }

    void RestoreNow() noexcept {
        if (swapped) {
            SafeSwapVPtrAtomic(slotAddr, cloneAddr, origPtr);
            swapped = false;
        }
    }

    ~ScopedDataPtrSwapGuard() noexcept {
        RestoreNow();
    }
};
std::atomic<bool>        g_solShadowInstalled{ false };
std::atomic<bool>        g_swcShadowInstalled{ false };
std::atomic<bool>        g_ant1Sub50ShadowInstalled{ false };
std::atomic<bool>        g_ant3Sub50ShadowInstalled{ false };
std::atomic<bool>        g_cwcShadowInstalled{ false };
std::atomic<bool>        g_imouseShadowInstalled{ false };
std::atomic<bool>        g_ikbShadowInstalled{ false };
std::atomic<uintptr_t>   g_solShadowTarget{ 0 };
std::atomic<uintptr_t>   g_swcShadowTarget{ 0 };
std::atomic<uintptr_t>   g_ant1Sub50ShadowTarget{ 0 };
std::atomic<uintptr_t>   g_ant3Sub50ShadowTarget{ 0 };
std::atomic<uintptr_t>   g_cwcShadowTarget{ 0 };
std::atomic<uintptr_t>   g_imouseShadowTarget{ 0 };
std::atomic<uintptr_t>   g_ikbShadowTarget{ 0 };
std::atomic<uintptr_t>   g_origSolGet1pFov{ 0 };
std::atomic<uintptr_t>   g_origSwcUpdate{ 0 };
std::atomic<uintptr_t>   g_origAnt1Sub50GetOrigin{ 0 };
std::atomic<uintptr_t>   g_origAnt3Sub50GetOrigin{ 0 };
std::atomic<uintptr_t>   g_origCwcUpdate{ 0 };
std::atomic<uintptr_t>   g_origIMousePreFrame{ 0 };
std::atomic<uintptr_t>   g_origIMousePeekUpdate{ 0 };
std::atomic<uintptr_t>   g_origIkbPreFrame{ 0 };
std::atomic<bool>        g_vr1pFovOverrideActive{ false };
std::atomic<bool>        g_setTransformTripped{ false };
std::atomic<uint64_t>    g_solFovHookHits{ 0 };
std::atomic<uint64_t>    g_swcHookTicks{ 0 };
std::atomic<uint64_t>    g_swcActiveInstanceTicks{ 0 };
std::atomic<uint64_t>    g_swcSetTransformCalls{ 0 };
std::atomic<uint64_t>    g_ant1Sub50HookHits{ 0 };
std::atomic<uint64_t>    g_ant3Sub50HookHits{ 0 };
std::atomic<uint64_t>    g_mountedCwcHookTicks{ 0 };
std::atomic<uint64_t>    g_mountedMouseHookTicks{ 0 };
std::atomic<uint64_t>    g_imouseVt3Hits{ 0 };
std::atomic<uint64_t>    g_ikbHookTicks{ 0 };
std::atomic<bool>        g_xinputTurretAuthorityActive{ false };
std::atomic<int32_t>     g_latestMountedActiveSlot{ 0 };
std::atomic<int32_t>     g_lastInjectedMouseDx{ 0 };
std::atomic<int32_t>     g_lastInjectedMouseDy{ 0 };
std::atomic<bool>        g_mountedBodyHiddenActive{ false };
std::atomic<bool>        g_mountedArmsWalkedAwayHidden{ false };
float                    g_imouseFracX = 0.0f;
float                    g_imouseFracY = 0.0f;
// Wave 4.2 / 14: 有界 [0.35x, 6.00x] 单 Tick 在线闭环 countsPerRad 精修状态（同时支持 ClientAimEntity 与 useDirectBarrelServo，防机械止挡风偏）
uintptr_t                g_imouseOnlineWeaponComp = 0;
bool                     g_imouseOnlineHasPrev = false;
float                    g_imouseOnlinePrevYawSigned = 0.0f;
int32_t                  g_imouseOnlinePrevDx = 0;
float                    g_imouseOnlinePrevSens = 0.07f;
bool                     g_imouseDirectHasPrev = false;
DirectX::XMFLOAT3        g_imouseDirectPrevLeft{ -1.0f, 0.0f, 0.0f };
DirectX::XMFLOAT3        g_imouseDirectPrevFwd{ 0.0f, 0.0f, 1.0f };
int32_t                  g_imouseDirectPrevDx = 0;
float                    g_imouseDirectPrevSens = 0.07f;
float                    g_imouseOnlineScale = 1.0f;
std::atomic<float>       g_imouseOnlineScaleDiag{ 1.0f };
// Wave 4.4: 进程内 IKeyboard::vt[3] 按键持有/脉冲表与 8-Tick 切弹种看门狗状态
std::mutex               g_ikbStateMutex;
bool                     g_ikbHeld[224]{};
uint32_t                 g_ikbPulseTicks[224]{};
float                    g_ikbPulseSec[224]{};
bool                     g_ikbPrevSyntheticDown[224]{};
std::mutex               g_switchWatchdogMutex;
bool                     g_switchWatchdogPending = false;
int32_t                  g_switchWatchdogExpectedOldSlot = 0;
int32_t                  g_switchWatchdogTicksRemaining = 0;
int32_t                  g_switchWatchdogRetryStage = 0;
std::mutex               g_shadowVTableMutex;

bool IsAcceptedSoldierVTable(uintptr_t vptr, uintptr_t imgBase) noexcept {
    if (vptr == imgBase + kRvaClientSoldierEntityVTable) return true;
    return g_solShadowInstalled.load(std::memory_order_acquire) &&
           vptr == g_solShadowStorage.VTableAddr();
}

bool IsAcceptedSwcVTable(uintptr_t vptr, uintptr_t imgBase) noexcept {
    if (vptr == imgBase + kRvaSoldierWeaponsCompVTable) return true;
    return g_swcShadowInstalled.load(std::memory_order_acquire) &&
           vptr == g_swcShadowStorage.VTableAddr();
}

bool IsAcceptedMountedCwcVTable(uintptr_t vptr, uintptr_t imgBase) noexcept {
    if (vptr == imgBase + kRvaClientWeaponCompVTable) return true;
    return g_cwcShadowInstalled.load(std::memory_order_acquire) &&
           vptr == g_cwcShadowStorage.VTableAddr();
}

// =============================================================================
// 相机 VTable -> ActiveCameraKind 高速缓存
// =============================================================================
struct CameraVTableCacheEntry {
    uintptr_t vptr = 0;
    uintptr_t infoDataRva = 0;
    ActiveCameraKind kind = ActiveCameraKind::NoneOrMenu;
};

std::mutex g_camCacheMutex;
std::array<CameraVTableCacheEntry, 32> g_camVTableCache{};
size_t g_camVTableCacheCount = 0;

ActiveCameraKind ClassifyInfoDataRva(uintptr_t /*camPtr*/, uintptr_t infoRva) {
    // 严格白名单策略：仅显式确认的关卡内实时 3D 相机子类返回 3D 分类；
    // FrontEnd 主菜单哑基类 Camera (+0x3E2CF38)、TargetCamera (+0x3E2CFE0)、UIGlobe 及未列明子类一律归为 NoneOrMenu！
    return FrostbiteWeaponBridge::ClassifyCameraByInfoDataRva(infoRva);
}

std::atomic<uintptr_t> g_lastVerifiedLocalPlayer{ 0 };
std::atomic<uintptr_t> g_lastVerifiedGameContext{ 0 };
std::atomic<HWND>      g_trackedGameHwnd{ nullptr };
std::atomic<bool>      g_trackedXrFocused{ false };

bool IsWin32MouseCursorVisibleInternal() noexcept {
    CURSORINFO ci{};
    ci.cbSize = sizeof(CURSORINFO);
    return (GetCursorInfo(&ci) != FALSE) && ((ci.flags & CURSOR_SHOWING) != 0);
}

bool IsInGameInteractiveMenuCursorActiveInternal(HWND gameHwnd, bool xrFocused) noexcept {
    if (!xrFocused || !gameHwnd || !IsWindow(gameHwnd) || IsIconic(gameHwnd)) {
        return false;
    }

    const bool isForeground = (GetForegroundWindow() == gameHwnd);
    if (!isForeground) {
        return false;
    }

    // Cross-check GUI thread active window ownership (rejects external overlays/dialogs)
    const DWORD gameTid = GetWindowThreadProcessId(gameHwnd, nullptr);
    if (gameTid != 0) {
        GUITHREADINFO gui{};
        gui.cbSize = sizeof(GUITHREADINFO);
        if (GetGUIThreadInfo(gameTid, &gui) != FALSE) {
            if (gui.hwndActive != nullptr &&
                gui.hwndActive != gameHwnd &&
                !IsChild(gameHwnd, gui.hwndActive))
            {
                return false;
            }
        }
    }

    CURSORINFO ci{};
    ci.cbSize = sizeof(CURSORINFO);
    const bool cursorShowing = (GetCursorInfo(&ci) != FALSE) && ((ci.flags & CURSOR_SHOWING) != 0);
    if (!cursorShowing) {
        return false;
    }

    RECT clientRc{};
    if (!GetClientRect(gameHwnd, &clientRc)) {
        return false;
    }
    POINT tl{ clientRc.left, clientRc.top };
    POINT br{ clientRc.right, clientRc.bottom };
    if (!ClientToScreen(gameHwnd, &tl) || !ClientToScreen(gameHwnd, &br)) {
        return false;
    }

    const bool insideClient =
        (ci.ptScreenPos.x >= tl.x) && (ci.ptScreenPos.x < br.x) &&
        (ci.ptScreenPos.y >= tl.y) && (ci.ptScreenPos.y < br.y);

    return FrostbiteWeaponBridge::EvaluateMenuCursorOwnership(
        xrFocused,
        isForeground,
        cursorShowing,
        insideClient);
}

bool IsInGameMenuCursorActiveForTrackedWindow() noexcept {
    const HWND gameHwnd = g_trackedGameHwnd.load(std::memory_order_acquire);
    if (!gameHwnd) {
        return IsWin32MouseCursorVisibleInternal();
    }
    return IsInGameInteractiveMenuCursorActiveInternal(
        gameHwnd,
        g_trackedXrFocused.load(std::memory_order_acquire));
}

// =============================================================================
// 零猜测、活体实锤指针链：
//   - ClientGameContext = [bf1.exe + 0x37F7758] (vptr=+0x2B3A408) -> ClientLevel (+0x30) -> PhysicsManager (+0x108) -> IPhysicsRayCaster (+0x88, vtable[1]=+0xCBEA80)
//   - LocalSoldier      = [[bf1.exe + 0x3803338]]+0x208 (VeniceFPSCamera) -> +0x150 (VeniceClientSoldierCameraCallback) -> +0x008 (ClientSoldierEntity, vptr=+0x2C67CD8)
// =============================================================================
uintptr_t GetVerifiedClientGameContext(uintptr_t imgBase) noexcept {
    const uintptr_t expectedVt = imgBase + kRvaClientGameContextVTable;
    const uintptr_t slots[2] = { kRvaClientGameContextSingleton, kRvaClientGameContextSingleton2 };
    for (uintptr_t rva : slots) {
        uintptr_t ctx = 0, vp = 0;
        if (SafeReadMem(imgBase + rva, &ctx, sizeof(ctx)) && IsValidUserPtr(ctx) &&
            SafeReadMem(ctx, &vp, sizeof(vp)) && vp == expectedVt)
        {
            return ctx;
        }
    }
    return 0;
}

bool IsVerifiedSoldierEntity(uintptr_t ptr, uintptr_t imgBase) noexcept {
    if (!IsValidUserPtr(ptr)) return false;
    uintptr_t vptr = 0;
    if (!SafeReadMem(ptr, &vptr, sizeof(vptr))) return false;
    return IsAcceptedSoldierVTable(vptr, imgBase);
}

uintptr_t ResolveLocalSoldierFromActiveCamera(uintptr_t imgBase) noexcept {
    uintptr_t mgrHolder = 0, camMgr = 0, mgrVptr = 0, activeCam = 0, camVptr = 0;
    if (!SafeReadMem(imgBase + kRvaCamViewMgrPtr, &mgrHolder, sizeof(mgrHolder)) || !IsValidUserPtr(mgrHolder) ||
        !SafeReadMem(mgrHolder, &camMgr, sizeof(camMgr)) || !IsValidUserPtr(camMgr) ||
        !SafeReadMem(camMgr, &mgrVptr, sizeof(mgrVptr)) || mgrVptr != (imgBase + kRvaCamViewMgrVTable) ||
        !SafeReadMem(camMgr + kOffActiveCameraInMgr, &activeCam, sizeof(activeCam)) || !IsValidUserPtr(activeCam) ||
        !SafeReadMem(activeCam, &camVptr, sizeof(camVptr)))
    {
        return 0;
    }

    if (camVptr != imgBase + kRvaVeniceFpsCamVTable && camVptr != imgBase + kRvaFpsCamVTable) {
        return 0;
    }

    uintptr_t camCb = 0;
    if (!SafeReadMem(activeCam + kOffFpsCamCallbackPtr, &camCb, sizeof(camCb)) || !IsValidUserPtr(camCb)) {
        return 0;
    }

    uintptr_t sol = 0;
    if (SafeReadMem(camCb + kOffSoldierInCamCallback, &sol, sizeof(sol)) && IsVerifiedSoldierEntity(sol, imgBase)) {
        return sol;
    }
    return 0;
}

struct LiveSoldierPointers {
    uintptr_t clientGameContext = 0;
    uintptr_t clientPlayerManager = 0;
    uintptr_t localPlayer = 0;
    uintptr_t soldier = 0;
    uintptr_t soldierData = 0;
    uintptr_t healthComp = 0;
    uintptr_t weaponsComp = 0;
    uintptr_t weaponsCompData = 0;
    uintptr_t activeWeapon = 0;
    uintptr_t soldierWeaponData = 0;
    uintptr_t aimingSimData = 0;
    uintptr_t weaponFiringData = 0;
    uintptr_t firingFuncData = 0;
    uintptr_t gunSwayData = 0;
    uintptr_t clientWeapon = 0;
    uintptr_t soldierClientWeapon = 0;
    uintptr_t weaponFiring = 0;
    uintptr_t aimEntity = 0;
    uintptr_t aimingSim = 0;
    uintptr_t ant1Entity = 0;
    uintptr_t ant1Sub180 = 0;
    uintptr_t ant1AnchorObj = 0;
    uintptr_t ant3Entity = 0;
    uintptr_t ragdollComp = 0;
    uintptr_t boneCollisionComp = 0;
    uintptr_t soldierBodyComp = 0;
    uintptr_t weaponAntEntity = 0;
    uintptr_t ikLeftHandComp = 0;
    uintptr_t ikLeftHandData = 0;
};

uintptr_t FindTypedMemberPtrInStruct(
    uintptr_t structBase,
    size_t preferredOff,
    size_t scanStart,
    size_t scanEnd,
    uintptr_t expectedInfoRva,
    uintptr_t expectedVTableVa = 0,
    size_t* outFoundOff = nullptr)
{
    auto matches = [&](uintptr_t ptr) -> bool {
        if (!IsValidUserPtr(ptr) || (ptr & 0x7) != 0) return false;
        if (expectedVTableVa != 0) {
            uintptr_t vp = 0;
            if (SafeReadMem(ptr, &vp, sizeof(vp)) && vp == expectedVTableVa) return true;
        }
        return FrostbiteTypeProbe::ResolveObjectInfoDataRva(ptr) == expectedInfoRva;
    };

    uintptr_t cand = 0;
    if (SafeReadMem(structBase + preferredOff, &cand, sizeof(cand)) && matches(cand)) {
        if (outFoundOff) *outFoundOff = preferredOff;
        return cand;
    }

    for (size_t off = scanStart; off + 8 <= scanEnd; off += 8) {
        if (off == preferredOff) continue;
        if (SafeReadMem(structBase + off, &cand, sizeof(cand)) && matches(cand)) {
            if (outFoundOff) *outFoundOff = off;
            return cand;
        }
    }
    return 0;
}

bool IsOrthonormalLinearTransformNear(const DirectX::XMFLOAT4X4& m, const DirectX::XMFLOAT3& refPos, float maxDist) noexcept {
    auto finite3 = [](float x, float y, float z) {
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
    };
    if (!finite3(m._11, m._12, m._13) || !finite3(m._21, m._22, m._23) ||
        !finite3(m._31, m._32, m._33) || !finite3(m._41, m._42, m._43))
    {
        return false;
    }
    const float l0 = m._11 * m._11 + m._12 * m._12 + m._13 * m._13;
    const float l1 = m._21 * m._21 + m._22 * m._22 + m._23 * m._23;
    const float l2 = m._31 * m._31 + m._32 * m._32 + m._33 * m._33;
    if (std::fabs(l0 - 1.0f) > 0.05f || std::fabs(l1 - 1.0f) > 0.05f || std::fabs(l2 - 1.0f) > 0.05f) {
        return false;
    }
    const float d01 = m._11 * m._21 + m._12 * m._22 + m._13 * m._23;
    const float d02 = m._11 * m._31 + m._12 * m._32 + m._13 * m._33;
    const float d12 = m._21 * m._31 + m._22 * m._32 + m._23 * m._33;
    if (std::fabs(d01) > 0.05f || std::fabs(d02) > 0.05f || std::fabs(d12) > 0.05f) {
        return false;
    }
    const float dx = m._41 - refPos.x;
    const float dy = m._42 - refPos.y;
    const float dz = m._43 - refPos.z;
    return (dx * dx + dy * dy + dz * dz) <= (maxDist * maxDist);
}

void ResolveComponentCollectionExtras(uintptr_t soldier, uintptr_t imgBase, LiveSoldierPointers& out) {
    // 1. 直接扫描 ClientSoldierEntity (sizeof=0x9E0) 成员槽位，按活体实锤 .rdata 虚表 O(1) 捕获 Ragdoll/BoneCollision/Body/Ant
    for (size_t off = 0x40; off + 8 <= 0x9E0; off += 8) {
        uintptr_t p = 0;
        if (!SafeReadMem(soldier + off, &p, sizeof(p)) || !IsValidUserPtr(p) || (p & 0x7) != 0) continue;
        uintptr_t vp = 0;
        if (!SafeReadMem(p, &vp, sizeof(vp))) continue;
        if (!out.ragdollComp && vp == imgBase + kRvaClientRagdollCompVTable) {
            out.ragdollComp = p;
        } else if (!out.boneCollisionComp && vp == imgBase + kRvaClientBoneCollisionVTable) {
            out.boneCollisionComp = p;
        } else if (!out.soldierBodyComp && vp == imgBase + kRvaClientSoldierBodyVTable) {
            out.soldierBodyComp = p;
        } else if (!out.ant3Entity && vp == imgBase + kRvaClientAntAnimatableVTable && p != out.ant1Entity) {
            out.ant3Entity = p;
        }
    }

    // 2. 寒霜 3 ClientGameEntity::m_components (ComponentCollection*) 位于 +0x0038，条目步长 32 字节 (0x20)
    uintptr_t compColl = 0;
    if (!SafeReadMem(soldier + 0x38, &compColl, sizeof(compColl)) || !IsValidUserPtr(compColl)) {
        return;
    }

    uint8_t totalCount = 0;
    if (!SafeReadMem(compColl + 0x08, &totalCount, 1) || totalCount == 0 || totalCount > 128) {
        totalCount = 64;
    }

    // 扫描 ComponentCollection 条目区 (+0x10 .. +0x10 + totalCount*32，上限 4096B)
    const size_t maxBytes = (std::min)(static_cast<size_t>(totalCount) * 32, static_cast<size_t>(4096));
    for (size_t off = 0x10; off + 8 <= 0x10 + maxBytes; off += 8) {
        uintptr_t comp = 0;
        if (!SafeReadMem(compColl + off, &comp, sizeof(comp)) || !IsValidUserPtr(comp) || (comp & 0x7) != 0) {
            continue;
        }
        uintptr_t vptr = 0;
        if (!SafeReadMem(comp, &vptr, sizeof(vptr))) continue;

        if (!out.weaponsComp && IsAcceptedSwcVTable(vptr, imgBase)) {
            out.weaponsComp = comp;
            continue;
        }
        if (!out.ragdollComp && vptr == imgBase + kRvaClientRagdollCompVTable) {
            out.ragdollComp = comp;
            continue;
        }
        if (!out.boneCollisionComp && vptr == imgBase + kRvaClientBoneCollisionVTable) {
            out.boneCollisionComp = comp;
            continue;
        }
        if (!out.soldierBodyComp && vptr == imgBase + kRvaClientSoldierBodyVTable) {
            out.soldierBodyComp = comp;
            continue;
        }
        if (!out.ikLeftHandComp && vptr == imgBase + kRvaClientIKCompVTable) {
            uintptr_t ikData = FindTypedMemberPtrInStruct(comp, 0x10, 0x08, 0x38, kInfoRvaIKComponentData);
            if (ikData) {
                int32_t eff = -1;
                if (SafeReadMem(ikData + kOffIKDataEffector, &eff, sizeof(eff)) && eff == 0) {
                    out.ikLeftHandComp = comp;
                    out.ikLeftHandData = ikData;
                }
            }
            continue;
        }
        if (out.healthComp && out.weaponsComp && out.ragdollComp && out.boneCollisionComp && out.soldierBodyComp && out.ikLeftHandComp) {
            break;
        }

        const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(comp);
        if (!infoRva) continue;

        if (!out.healthComp &&
            (infoRva == kInfoRvaBfSoldierHealthComp ||
             infoRva == kInfoRvaSoldierHealthComp ||
             infoRva == kInfoRvaCharHealthComp))
        {
            out.healthComp = comp;
        } else if (!out.weaponsComp && infoRva == kInfoRvaSoldierWeaponsComp) {
            out.weaponsComp = comp;
        } else if (!out.ragdollComp && infoRva == kInfoRvaClientRagdollComponent) {
            out.ragdollComp = comp;
        } else if (!out.boneCollisionComp && infoRva == kInfoRvaClientBoneCollisionComp) {
            out.boneCollisionComp = comp;
        } else if (!out.soldierBodyComp && infoRva == kInfoRvaClientSoldierBodyComp) {
            out.soldierBodyComp = comp;
        } else if (!out.ikLeftHandComp && infoRva == kInfoRvaClientIKComponent) {
            uintptr_t ikData = FindTypedMemberPtrInStruct(comp, 0x10, 0x08, 0x38, kInfoRvaIKComponentData);
            if (ikData) {
                int32_t eff = -1;
                if (SafeReadMem(ikData + kOffIKDataEffector, &eff, sizeof(eff)) && eff == 0) {
                    out.ikLeftHandComp = comp;
                    out.ikLeftHandData = ikData;
                }
            }
        }
    }
}

bool IsClientWeaponOrIndirectObject(
    uintptr_t cwPtr,
    uintptr_t imgBase,
    bool* outIsIndirect = nullptr) noexcept
{
    if (outIsIndirect) *outIsIndirect = false;
    if (!IsValidUserPtr(cwPtr) || (cwPtr & 0x7) != 0 || !imgBase) return false;
    uintptr_t cwVp = 0;
    if (!SafeReadMem(cwPtr, &cwVp, sizeof(cwVp))) return false;
    if (cwVp == imgBase + kRvaClientWeaponVTable) {
        return true;
    }
    const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(cwPtr);
    if (infoRva == kInfoRvaClientIndirectFireWeapon) {
        if (outIsIndirect) *outIsIndirect = true;
        return true;
    }
    return (infoRva == kInfoRvaClientWeapon);
}

bool IsVehicleHealthComponentObject(uintptr_t ptr, uintptr_t imgBase) noexcept {
    if (!IsValidUserPtr(ptr) || (ptr & 0x7) != 0 || !imgBase) return false;
    const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(ptr);
    return (infoRva == kInfoRvaClientBFVehicleHealthComp ||
            infoRva == kInfoRvaClientVehicleHealthComp ||
            infoRva == kInfoRvaClientHorseHealthComp ||
            infoRva == kInfoRvaClientControllableHealth);
}

bool ReadVehicleHullHealth(
    uintptr_t vehEntity,
    uintptr_t vehData,
    uintptr_t vehHealthCompFromColl,
    uintptr_t imgBase,
    float& outHealth,
    float& outMaxHealth) noexcept
{
    outHealth = 100.0f;
    outMaxHealth = 100.0f;
    if (!imgBase) return false;

    uintptr_t hc = vehHealthCompFromColl;
    if (!hc && IsValidUserPtr(vehEntity)) {
        uintptr_t candHc = 0;
        if (SafeReadMem(vehEntity + kOffHealthCompInControllable, &candHc, sizeof(candHc)) &&
            IsVehicleHealthComponentObject(candHc, imgBase))
        {
            hc = candHc;
        }
    }
    if (!hc) return false;

    float maxHpFromData = 0.0f;
    if (IsValidUserPtr(vehData)) {
        float fhMax = 0.0f;
        if (SafeReadMem(vehData + kOffVehFrontHealthZoneMaxHp, &fhMax, sizeof(fhMax)) &&
            std::isfinite(fhMax) && fhMax >= 10.0f && fhMax <= 100000.0f)
        {
            maxHpFromData = fhMax;
        }
    }

    float hp20 = 0.0f, max24 = 0.0f, hp40 = 0.0f;
    const bool has20 = SafeReadMem(hc + kOffHealthCurInHealthComp, &hp20, sizeof(hp20)) && std::isfinite(hp20);
    const bool has24 = SafeReadMem(hc + kOffHealthMaxInHealthComp, &max24, sizeof(max24)) && std::isfinite(max24);
    const bool has40 = SafeReadMem(hc + kOffVehHealthCurInVehHealthComp, &hp40, sizeof(hp40)) && std::isfinite(hp40);

    const bool valid20Pair = has20 && has24 && max24 >= 10.0f && max24 <= 100000.0f &&
                             hp20 >= 0.0f && hp20 <= max24 * 1.10f;
    const bool valid40WithData = has40 && maxHpFromData >= 10.0f &&
                                 hp40 >= 0.0f && hp40 <= maxHpFromData * 1.10f;

    if (valid40WithData) {
        if (hp40 <= 0.01f && valid20Pair && hp20 > 0.01f) {
            outMaxHealth = max24;
            outHealth = std::clamp(hp20, 0.0f, max24);
            return true;
        }
        outMaxHealth = maxHpFromData;
        outHealth = std::clamp(hp40, 0.0f, maxHpFromData);
        return true;
    }
    if (valid20Pair) {
        outMaxHealth = max24;
        outHealth = std::clamp(hp20, 0.0f, max24);
        return true;
    }
    if (has40 && hp40 >= 0.0f && hp40 <= 100000.0f) {
        outMaxHealth = (maxHpFromData >= 10.0f) ? maxHpFromData : (std::max)(100.0f, hp40);
        outHealth = std::clamp(hp40, 0.0f, outMaxHealth);
        return true;
    }
    return false;
}

bool ResolveLiveSoldierAndWeapon(
    uintptr_t imgBase,
    uint32_t /*tickCounter*/,
    LiveSoldierPointers& out,
    uintptr_t explicitSoldierPtr = 0)
{
    out = LiveSoldierPointers{};

    // 1. 静态已实锤单例读取 ClientGameContext & ClientPlayerManager (零扫描)
    out.clientGameContext = GetVerifiedClientGameContext(imgBase);
    if (out.clientGameContext) {
        uintptr_t pm = 0, pmVp = 0;
        if (SafeReadMem(out.clientGameContext + kOffPlayerMgrInGameContext, &pm, sizeof(pm)) && IsValidUserPtr(pm) &&
            SafeReadMem(pm, &pmVp, sizeof(pmVp)) && pmVp == imgBase + kRvaClientPlayerMgrVTable)
        {
            out.clientPlayerManager = pm;
        }
    }

    // 2. 经由活动 VeniceFPSCamera (+0x150) -> (+0x008) 零扫描 2 跳直达当前本地存活 ClientSoldierEntity
    //    (Wave 12: W4 步兵乘员位允许经由 explicitSoldierPtr 直传已验证士兵指针以保留完整 6DoF 枪械/扳手!)
    const uintptr_t sol = (explicitSoldierPtr != 0 && IsVerifiedSoldierEntity(explicitSoldierPtr, imgBase))
        ? explicitSoldierPtr
        : ResolveLocalSoldierFromActiveCamera(imgBase);
    if (!sol) {
        return false;
    }
    out.soldier = sol;

    // 3. SoldierEntityData* (soldier + 0x030)
    uintptr_t sData = 0;
    if (SafeReadMem(sol + kOffSoldierDataInSoldier, &sData, sizeof(sData)) &&
        FrostbiteTypeProbe::ResolveObjectInfoDataRva(sData) == kInfoRvaSoldierEntityData)
    {
        out.soldierData = sData;
    }

    // 4. BFClientSoldierHealthComponent* (soldier + 0x1D0, VTable +0x2D2CC60 / +0x2C7D5D0)
    uintptr_t hc = 0, hcVp = 0;
    if (SafeReadMem(sol + kOffHealthCompInSoldier, &hc, sizeof(hc)) && IsValidUserPtr(hc) &&
        SafeReadMem(hc, &hcVp, sizeof(hcVp)) &&
        (hcVp == imgBase + kRvaBfSoldierHealthCompVTable || hcVp == imgBase + kRvaSoldierHealthCompVTable))
    {
        out.healthComp = hc;
    }

    // 5. ClientSoldierWeaponsComponent* (soldier + 0x698, VTable +0x2C75880 或影子虚表)
    uintptr_t swc = 0, swcVp = 0;
    if (SafeReadMem(sol + kOffWeaponsCompInSoldier, &swc, sizeof(swc)) && IsValidUserPtr(swc) &&
        SafeReadMem(swc, &swcVp, sizeof(swcVp)) && IsAcceptedSwcVTable(swcVp, imgBase))
    {
        out.weaponsComp = swc;

        uintptr_t swcData = 0;
        if (SafeReadMem(swc + kOffSwcDataInSwc, &swcData, sizeof(swcData))) {
            const uintptr_t swcdCloneAddr = reinterpret_cast<uintptr_t>(&g_localSwcdClone.bytes[0]);
            swcData = FrostbiteWeaponBridge::UnwrapClonedDataPtr(
                swcData,
                swcdCloneAddr,
                g_localSwcdOrigPtr.load(std::memory_order_acquire));
            if (swcData != 0 && swcData != swcdCloneAddr &&
                FrostbiteTypeProbe::ResolveObjectInfoDataRva(swcData) == kInfoRvaSoldierWeaponsCompData)
            {
                out.weaponsCompData = swcData;
            }
        }

        // LocalPlayer via ClientPlayerEntryComponent (swc + 0x20 -> +0x190, disasm +0x13EEAF7..+0x13EEB00)
        uintptr_t entryComp = 0, lp = 0, lpVp = 0;
        if (SafeReadMem(swc + 0x20, &entryComp, sizeof(entryComp)) && IsValidUserPtr(entryComp) &&
            SafeReadMem(entryComp + 0x190, &lp, sizeof(lp)) && IsValidUserPtr(lp) &&
            SafeReadMem(lp, &lpVp, sizeof(lpVp)) && lpVp == imgBase + kRvaClientPlayerVTable)
        {
            out.localPlayer = lp;
            g_lastVerifiedLocalPlayer.store(lp, std::memory_order_release);
            g_lastVerifiedGameContext.store(out.clientGameContext, std::memory_order_release);
        }

        // 1P ClientAntAnimatableEntity (swc + 0x8E0, vt=+0x2B11400 -> +0x180 vt=+0x2B27C18, +0x1A0 vt=+0x2AB3CC8)
        uintptr_t ant1 = 0, ant1Sub = 0, ant1Obj = 0;
        if (SafeReadMem(swc + kOffAnt1InSwc, &ant1, sizeof(ant1)) && IsValidUserPtr(ant1)) {
            out.ant1Entity = ant1;
            if (SafeReadMem(ant1 + 0x180, &ant1Sub, sizeof(ant1Sub)) && IsValidUserPtr(ant1Sub)) {
                out.ant1Sub180 = ant1Sub;
            }
            if (SafeReadMem(ant1 + 0x1A0, &ant1Obj, sizeof(ant1Obj)) && IsValidUserPtr(ant1Obj)) {
                out.ant1AnchorObj = ant1Obj;
            }
        }
        uintptr_t ant3 = 0, ant3Vp = 0;
        if (SafeReadMem(swc + kOffAnt1InSwc + 8, &ant3, sizeof(ant3)) && IsValidUserPtr(ant3) &&
            SafeReadMem(ant3, &ant3Vp, sizeof(ant3Vp)) && ant3Vp == imgBase + kRvaClientAntAnimatableVTable)
        {
            out.ant3Entity = ant3;
        }
    }

    // 6. ClientAimEntity* (soldier + 0x6B8, VTable +0x2C75C98) -> ClientSoldierAimingSimulation* (+0x1A8, VTable +0x2C67810)
    uintptr_t aimEnt = 0, aeVp = 0;
    if (SafeReadMem(sol + kOffAimEntityInSoldier, &aimEnt, sizeof(aimEnt)) && IsValidUserPtr(aimEnt) &&
        SafeReadMem(aimEnt, &aeVp, sizeof(aeVp)) && aeVp == imgBase + kRvaClientAimEntityVTable)
    {
        out.aimEntity = aimEnt;
        uintptr_t sim = 0, simVp = 0;
        if (SafeReadMem(aimEnt + kOffAimSimInAimEntity, &sim, sizeof(sim)) && IsValidUserPtr(sim) &&
            SafeReadMem(sim, &simVp, sizeof(simVp)) && simVp == imgBase + kRvaSoldierAimingSimVTable)
        {
            out.aimingSim = sim;
        }
    }

    // 7. 直达 ClientWeapon* (soldier + 0x488, VTable +0x2DFE770)
    uintptr_t solCw = 0, solCwVp = 0;
    if (SafeReadMem(sol + kOffClientWeaponInSoldier, &solCw, sizeof(solCw)) && IsValidUserPtr(solCw) &&
        SafeReadMem(solCw, &solCwVp, sizeof(solCwVp)) && solCwVp == imgBase + kRvaClientWeaponVTable)
    {
        out.soldierClientWeapon = solCw;
    }

    // 8. 扫描 ComponentCollection (+0x38) 补齐 ClientIKComponent (IKLeftHand)
    ResolveComponentCollectionExtras(sol, imgBase, out);

    // 9. 1 跳直达当前活动 ClientSoldierWeapon* (soldier + 0x6C0, VTable +0x2C75638)
    uintptr_t csw = 0, cswVp = 0;
    if (SafeReadMem(sol + kOffActiveWeaponInSoldier, &csw, sizeof(csw)) && IsValidUserPtr(csw) &&
        SafeReadMem(csw, &cswVp, sizeof(cswVp)) && cswVp == imgBase + kRvaClientSoldierWeaponVTable)
    {
        out.activeWeapon = csw;
        // 扫描活动武器内部可能持有的 1P 武器专属 ClientAntAnimatableEntity (vt=+0x2B11400)
        for (size_t wOff = 0x40; wOff + 8 <= 0x4AE0; wOff += 8) {
            uintptr_t p = 0;
            if (!SafeReadMem(csw + wOff, &p, sizeof(p)) || !IsValidUserPtr(p) || (p & 0x7) != 0) continue;
            uintptr_t vp = 0;
            if (SafeReadMem(p, &vp, sizeof(vp)) && vp == imgBase + kRvaClientAntAnimatableVTable) {
                out.weaponAntEntity = p;
                break;
            }
        }
    }

    if (!out.activeWeapon) {
        return true;
    }

    // 10. 从 ClientSoldierWeapon 解析经 TypeInfo/VTable 校验的全部武器资产与弹药对象
    uintptr_t swd = 0;
    if (SafeReadMem(out.activeWeapon + kOffSwdInSoldierWeapon, &swd, sizeof(swd)) &&
        FrostbiteTypeProbe::ResolveObjectInfoDataRva(swd) == kInfoRvaSoldierWeaponData)
    {
        out.soldierWeaponData = swd;

        uintptr_t aimData = 0;
        if (SafeReadMem(swd + kOffSwdAimingController, &aimData, sizeof(aimData)) &&
            FrostbiteTypeProbe::ResolveObjectInfoDataRva(aimData) == kInfoRvaAimingSimData)
        {
            out.aimingSimData = aimData;
        }

        uintptr_t wfd = 0;
        if (SafeReadMem(swd + kOffSwdWeaponFiringData, &wfd, sizeof(wfd)) &&
            FrostbiteTypeProbe::ResolveObjectInfoDataRva(wfd) == kInfoRvaWeaponFiringData)
        {
            out.weaponFiringData = wfd;

            uintptr_t ffd = 0;
            if (SafeReadMem(wfd + kOffWfdPrimaryFire, &ffd, sizeof(ffd)) &&
                FrostbiteTypeProbe::ResolveObjectInfoDataRva(ffd) == kInfoRvaFiringFunctionData)
            {
                out.firingFuncData = ffd;
            }

            uintptr_t sway = 0;
            if (SafeReadMem(wfd + kOffWfdWeaponSway, &sway, sizeof(sway)) &&
                FrostbiteTypeProbe::ResolveObjectInfoDataRva(sway) == kInfoRvaGunSwayData)
            {
                out.gunSwayData = sway;
            }
        }
    }

    // 11. ClientWeapon* (csw + 0x4A30, VTable +0x2DFE770)
    uintptr_t cw = 0, cwVp = 0;
    if (SafeReadMem(out.activeWeapon + kOffClientWeaponInSoldierWeapon, &cw, sizeof(cw)) && IsValidUserPtr(cw) &&
        SafeReadMem(cw, &cwVp, sizeof(cwVp)) && cwVp == imgBase + kRvaClientWeaponVTable)
    {
        out.clientWeapon = cw;
    } else if (out.soldierClientWeapon) {
        out.clientWeapon = out.soldierClientWeapon;
    }

    // 12. WeaponFiring* (csw + 0x4A48 m_predictedFiring，核验 [wf + 0x130] == weaponFiringData)
    uintptr_t wf = 0;
    if (SafeReadMem(out.activeWeapon + kOffPredictedFiringInWeapon, &wf, sizeof(wf)) && IsValidUserPtr(wf)) {
        uintptr_t pWfd = 0;
        if (!out.weaponFiringData ||
            (SafeReadMem(wf + kOffWfdInWeaponFiring, &pWfd, sizeof(pWfd)) && pWfd == out.weaponFiringData))
        {
            out.weaponFiring = wf;
        }
    }

    return true;
}

// =============================================================================
// 武器类型分类 (供 OpenXR 分类震动)
// =============================================================================
WeaponHapticClass ClassifyWeaponHaptic(
    bool isOneHanded,
    int32_t animBaseSet,
    int32_t weaponClassEnum,
    int32_t fireLogicType,
    uint32_t bulletsPerShell) noexcept
{
    if (bulletsPerShell > 1 || animBaseSet == 4 /*wabsShg*/ ||
        weaponClassEnum == 0 /*wc12gauge*/ || weaponClassEnum == 17 /*wcShotgun*/)
    {
        return WeaponHapticClass::Shotgun;
    }
    if (animBaseSet == 2 /*wabsHgr*/ || animBaseSet == 3 /*wabsAT*/ || animBaseSet == 6 /*wabsBag*/ ||
        (weaponClassEnum >= 22 && weaponClassEnum <= 39))
    {
        return WeaponHapticClass::MeleeOrGadget;
    }
    if (isOneHanded || animBaseSet == 1 /*wabsPstl*/) {
        return WeaponHapticClass::Pistol;
    }
    if (animBaseSet == 5 /*wabsLMG*/ || weaponClassEnum == 19 /*wcLmg*/) {
        return WeaponHapticClass::LMG;
    }
    if (animBaseSet == 7 /*wabsSnp*/ || weaponClassEnum == 20 /*wcSniper*/ ||
        fireLogicType == 1 /*fltSingleFireWithBoltAction*/)
    {
        return WeaponHapticClass::BoltRifle;
    }
    if (weaponClassEnum == 18 /*wcSmg*/ || fireLogicType == 2 /*fltAutomaticFire*/) {
        return WeaponHapticClass::SMG;
    }
    return WeaponHapticClass::BoltRifle;
}

// =============================================================================
// 寒霜 3 IPhysicsRayCaster::physicsRayQuery 安全封装（Wave 2: 严格 16 字节对齐 + TID_Sim 仿真线程执行 + 异常定位熔断）
// =============================================================================
struct alignas(16) FbRayCastHit {
    DirectX::XMFLOAT4 position{ 0.0f, 0.0f, 0.0f, 0.0f }; // +0x00
    DirectX::XMFLOAT4 normal{ 0.0f, 1.0f, 0.0f, 0.0f };   // +0x10
    uintptr_t rigidBody = 0;                               // +0x20
    uint64_t  material = 0;                                // +0x28
    uint32_t  part = 0;                                    // +0x30
    uint32_t  bone = 0;                                    // +0x34
    float     lambda = 1.0f;                               // +0x38
    uint8_t   padding[0xC4]{};                             // 补齐至 0x100 字节 16B 对齐防跨版本写栈
};
static_assert(sizeof(FbRayCastHit) == 0x100, "FbRayCastHit must be 0x100 bytes");

using PFN_PhysicsRayQuery = bool(__fastcall*)(
    void* rayCaster,
    const char* identifier,
    DirectX::XMFLOAT4* from,
    DirectX::XMFLOAT4* to,
    FbRayCastHit* outHit,
    int flags,
    void* physicsEntityList);

struct RayCasterState {
    uintptr_t rayCasterPtr = 0;
    uintptr_t queryFnVa = 0;
    int       verifiedSlot = -1;
    bool      verified = false;
    bool      tripped = false; // 一旦 SEH 捕获异常，立即永久熔断并回退安全距离钳制，绝不崩溃
    uint32_t  lastProbeTick = 0;
};

RayCasterState g_rayCaster{};
std::mutex     g_simRayCastMutex;
std::atomic<uint32_t> g_simRayTickCounter{ 0 };

struct SimRayResultSnapshot {
    bool rayCasterReady = false;
    bool hasMuzzleHit = false;
    float muzzleHitDist = kDefaultReticleDistanceMeters;
    DirectX::XMFLOAT3 muzzleHitPoint{ 0.0f, 0.0f, -kDefaultReticleDistanceMeters };
    bool hasHeadWallHit = false;
    float headWallHitDist = 0.0f;
    float headWallChestToHmd = 0.0f;
    bool hasGroundHitUnderHmd = false;
    float groundYUnderHmd = 0.0f;
    uint32_t simTick = 0;
};

std::atomic<uint32_t> g_simRayResSeq{ 0 };
SimRayResultSnapshot  g_simRayResData{};

void PublishSimRayResult(const SimRayResultSnapshot& res) noexcept {
    const uint32_t s = g_simRayResSeq.load(std::memory_order_relaxed);
    g_simRayResSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_simRayResData = res;
    std::atomic_thread_fence(std::memory_order_release);
    g_simRayResSeq.store(s + 2, std::memory_order_release);
}

bool TryReadSimRayResult(SimRayResultSnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_simRayResSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const SimRayResultSnapshot tmp = g_simRayResData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_simRayResSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

DWORD CaptureSehExceptionFilter(EXCEPTION_POINTERS* ep, DWORD* outCode, uintptr_t* outAddr) noexcept {
    if (ep && ep->ExceptionRecord) {
        if (outCode) *outCode = ep->ExceptionRecord->ExceptionCode;
        if (outAddr) *outAddr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// 纯 POD 函数（无 C++ 析构对象），严格 16 字节对齐栈变量，符合 MSVC /EHsc SEH 规范
bool TryCallPhysicsRayQuerySeh(
    uintptr_t rayCasterPtr,
    uintptr_t queryFnVa,
    const DirectX::XMFLOAT3& from3,
    const DirectX::XMFLOAT3& to3,
    FbRayCastHit* outHit,
    int flags,
    bool* outExceptionCaught,
    DWORD* outExcCode,
    uintptr_t* outExcAddr) noexcept
{
    *outExceptionCaught = false;
    if (outExcCode) *outExcCode = 0;
    if (outExcAddr) *outExcAddr = 0;
    alignas(16) DirectX::XMFLOAT4 from{ from3.x, from3.y, from3.z, 0.0f };
    alignas(16) DirectX::XMFLOAT4 to{ to3.x, to3.y, to3.z, 0.0f };
    __try {
        auto fn = reinterpret_cast<PFN_PhysicsRayQuery>(queryFnVa);
        return fn(reinterpret_cast<void*>(rayCasterPtr), "BF1VR_Ray", &from, &to, outHit, flags, nullptr);
    } __except (CaptureSehExceptionFilter(GetExceptionInformation(), outExcCode, outExcAddr)) {
        *outExceptionCaught = true;
        return false;
    }
}

bool ValidateCandidateRayCaster(uintptr_t candPtr, const DirectX::XMFLOAT3& eyeWorldPos) {
    if (!IsValidUserPtr(candPtr) || (candPtr & 0x7) != 0) return false;
    EnsureImageBoundsCached();
    if (!g_cachedImgBase) return false;

    uintptr_t vptr = 0;
    if (!SafeReadMem(candPtr, &vptr, sizeof(vptr))) return false;
    if (vptr != g_cachedImgBase + kRvaPhysicsRayCasterVTable) return false;

    // 优先验证 Build 3779779 实锤槽位 vtable[1] (+0xCBEA80) — 必须在 TID_Sim (拥有 Havok hkMemoryRouter TLS) 下执行且 16B 对齐！
    uintptr_t fnQuery = 0;
    if (!SafeReadMem(vptr + 8, &fnQuery, sizeof(fnQuery))) return false;
    if (!IsInBf1ExecSections(fnQuery, g_cachedImgBase)) return false;

    const DirectX::XMFLOAT3 from3{ eyeWorldPos.x, eyeWorldPos.y, eyeWorldPos.z };
    const DirectX::XMFLOAT3 to3{ eyeWorldPos.x, eyeWorldPos.y - 5.0f, eyeWorldPos.z };
    alignas(16) FbRayCastHit hit{};
    bool caught = false;
    DWORD excCode = 0;
    uintptr_t excAddr = 0;
    constexpr int kRayFlagsNoChar = 0x10 | 0x20 | 0x04;
    const bool hitOk = TryCallPhysicsRayQuerySeh(
        candPtr, fnQuery, from3, to3, &hit, kRayFlagsNoChar, &caught, &excCode, &excAddr);
    if (caught) {
        g_rayCaster.tripped = true;
        std::ostringstream oss;
        oss << "[WeaponBridge WARN] SEH tripped during TID_Sim IPhysicsRayCaster::vt[1] self-test (code=0x"
            << std::hex << std::uppercase << excCode << ", faultRva=+0x"
            << (excAddr >= g_cachedImgBase ? (excAddr - g_cachedImgBase) : excAddr)
            << ") -> falling back to safe geometric clamping.";
        bf1vr::Log(oss.str());
        return false;
    }

    if (hitOk &&
        std::isfinite(hit.position.x) && std::isfinite(hit.position.y) && std::isfinite(hit.position.z) &&
        std::isfinite(hit.normal.y) && hit.normal.y > 0.2f)
    {
        const float dy = eyeWorldPos.y - hit.position.y;
        if (dy >= 0.20f && dy <= 4.5f) {
            g_rayCaster.rayCasterPtr = candPtr;
            g_rayCaster.queryFnVa = fnQuery;
            g_rayCaster.verifiedSlot = 1;
            g_rayCaster.verified = true;
            std::ostringstream oss;
            oss << "[WeaponBridge] Verified live TID_Sim IPhysicsRayCaster @ 0x" << std::hex << std::uppercase << candPtr
                << " (vt[1]=+0x" << (fnQuery - g_cachedImgBase) << ", floorDist=" << std::dec << std::fixed
                << std::setprecision(3) << dy << "m)";
            bf1vr::Log(oss.str());
            return true;
        }
    }
    return false;
}

bool EnsureRayCasterReadyOnSimThread(uintptr_t clientGameContext, const DirectX::XMFLOAT3& eyeWorldPos, uint32_t simTick) {
    if (g_rayCaster.tripped || !IsValidUserPtr(clientGameContext)) return false;

    if (g_rayCaster.verified) {
        uintptr_t vp = 0, fn1 = 0;
        if (SafeReadMem(g_rayCaster.rayCasterPtr, &vp, sizeof(vp)) &&
            SafeReadMem(vp + 8, &fn1, sizeof(fn1)) &&
            fn1 == g_rayCaster.queryFnVa)
        {
            return true;
        }
        g_rayCaster.verified = false;
        g_rayCaster.rayCasterPtr = 0;
        g_rayCaster.queryFnVa = 0;
    }

    if (g_rayCaster.lastProbeTick != 0 && (simTick - g_rayCaster.lastProbeTick) < 120) {
        return false;
    }
    g_rayCaster.lastProbeTick = simTick;

    // 活体实锤链：ClientGameContext -> ClientLevel (+0x30) -> HavokPhysicsManager (+0x108, vt=+0x2BB32F0) -> IPhysicsRayCaster (+0x88, vt=+0x2B47770)
    uintptr_t level = 0, pm = 0, pmVp = 0, rc = 0;
    if (SafeReadMem(clientGameContext + kOffLevelInGameContext, &level, sizeof(level)) && IsValidUserPtr(level) &&
        SafeReadMem(level + kOffPhysicsMgrInLevel, &pm, sizeof(pm)) && IsValidUserPtr(pm) &&
        SafeReadMem(pm, &pmVp, sizeof(pmVp)) && pmVp == g_cachedImgBase + kRvaPhysicsManagerLiveVTable &&
        SafeReadMem(pm + kOffRayCasterInPhysicsMgr, &rc, sizeof(rc)) && IsValidUserPtr(rc))
    {
        return ValidateCandidateRayCaster(rc, eyeWorldPos);
    }
    return false;
}

bool CastWorldRayOnSimThread(
    const DirectX::XMFLOAT3& origin,
    const DirectX::XMFLOAT3& dirUnit,
    float maxDistMeters,
    float& outHitDist,
    DirectX::XMFLOAT3& outHitPoint,
    DirectX::XMFLOAT3* outHitNormal = nullptr)
{
    if (outHitNormal) {
        *outHitNormal = DirectX::XMFLOAT3(0.0f, 1.0f, 0.0f);
    }
    if (!g_rayCaster.verified || g_rayCaster.tripped) return false;

    const DirectX::XMFLOAT3 to3{
        origin.x + dirUnit.x * maxDistMeters,
        origin.y + dirUnit.y * maxDistMeters,
        origin.z + dirUnit.z * maxDistMeters
    };

    alignas(16) FbRayCastHit hit{};
    bool caught = false;
    DWORD excCode = 0;
    uintptr_t excAddr = 0;
    constexpr int kRayFlags = 0x10 | 0x20 | 0x04; // 忽略玩家自身胶囊体与布娃娃/水域，命中场景墙体与敌方实体
    const bool didHit = TryCallPhysicsRayQuerySeh(
        g_rayCaster.rayCasterPtr, g_rayCaster.queryFnVa, origin, to3, &hit, kRayFlags, &caught, &excCode, &excAddr);
    if (caught) {
        g_rayCaster.tripped = true;
        g_rayCaster.verified = false;
        std::ostringstream oss;
        oss << "[WeaponBridge WARN] SEH tripped in CastWorldRayOnSimThread (code=0x"
            << std::hex << std::uppercase << excCode << ", faultRva=+0x"
            << (excAddr >= g_cachedImgBase ? (excAddr - g_cachedImgBase) : excAddr)
            << ") -> disabling physics raycaster safely.";
        bf1vr::Log(oss.str());
        return false;
    }

    if (!didHit ||
        !std::isfinite(hit.position.x) || !std::isfinite(hit.position.y) || !std::isfinite(hit.position.z))
    {
        return false;
    }

    const float dx = hit.position.x - origin.x;
    const float dy = hit.position.y - origin.y;
    const float dz = hit.position.z - origin.z;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!std::isfinite(dist) || dist < 0.0f || dist > maxDistMeters + 0.5f) {
        return false;
    }

    outHitDist = dist;
    outHitPoint = DirectX::XMFLOAT3(hit.position.x, hit.position.y, hit.position.z);
    if (outHitNormal &&
        std::isfinite(hit.normal.x) && std::isfinite(hit.normal.y) && std::isfinite(hit.normal.z))
    {
        *outHitNormal = DirectX::XMFLOAT3(hit.normal.x, hit.normal.y, hit.normal.z);
    }
    return true;
}

struct GunSwayDispersionFullPod {
    float minAngle = 0.0f;
    float maxAngle = 0.0f;
    float increasePerShot = 0.0f;
    float decreasePerSecond = 0.0f;
    float noFireDecreasePerSecond = 0.0f;
    float noFireTimeThreshold = 0.0f;
};
static_assert(sizeof(GunSwayDispersionFullPod) == 0x18, "GunSwayDispersionData must be 0x18 bytes");

struct GunSwayRecoilFullPod {
    float amplitudeMax = 0.0f;
    float amplitudeIncPerShot = 0.0f;
    float horizIncMin = 0.0f;
    float horizIncMax = 0.0f;
    float horizMax = 0.0f;
    float decreaseFactor = 0.0f;
};
static_assert(sizeof(GunSwayRecoilFullPod) == 0x18, "GunSwayRecoilData must be 0x18 bytes");

struct GunSwayBaseMoveJumpPod {
    GunSwayDispersionFullPod baseValue{};
    GunSwayDispersionFullPod moving{};
    GunSwayDispersionFullPod jumping{};
    GunSwayDispersionFullPod sprinting{};
    GunSwayRecoilFullPod     recoil{};
};
static_assert(sizeof(GunSwayBaseMoveJumpPod) == 0x78, "GunSwayBaseMoveJumpData must be 0x78 bytes");

struct GunSwayBaseMovePod {
    GunSwayDispersionFullPod baseValue{};
    GunSwayDispersionFullPod moving{};
    GunSwayRecoilFullPod     recoil{};
};
static_assert(sizeof(GunSwayBaseMovePod) == 0x48, "GunSwayBaseMoveData must be 0x48 bytes");

struct ExtraSavedOverrides {
    uintptr_t gunSwayPtr = 0;
    uint8_t origCamRecoilWhenZoomed = 1;
    GunSwayBaseMoveJumpPod origStandNoZoom{};
    GunSwayBaseMoveJumpPod origStandZoom{};
    GunSwayBaseMovePod     origCrouchNoZoom{};
    GunSwayBaseMovePod     origCrouchZoom{};
    GunSwayBaseMovePod     origProneNoZoom{};
    GunSwayBaseMovePod     origProneZoom{};
    float origFirstShotNoZoomDispMult = 1.0f;
    float origFirstShotZoomDispMult = 1.0f;
    uintptr_t dispArrPtr = 0;
    bool hasDispArr = false;
    GunSwayDispersionFullPod origDispArr[24]{};
    uintptr_t recArrPtr = 0;
    bool hasRecArr = false;
    GunSwayRecoilFullPod origRecArr[6]{};
    int lastSwayMode = 0; // 0=unapplied, 1=vanillaZoomADS, 2=singleHandedPenalty
    float lastPenaltyMult = 1.0f;
    bool gunSwaySaved = false;

    // Wave 5.2: 拾取交互数据 (InteractionData::DistanceToInteract / MaxLookAtAngle) 原值缓存，退出/菜单/Shutdown 100% 还原
    struct SavedInteractionDataPod {
        uintptr_t dataPtr = 0;
        float origDist = 0.0f;
        float origMaxLookAtDeg = 0.0f;
    };
    uintptr_t interactionCompDataPtr = 0;
    std::array<SavedInteractionDataPod, 8> savedInteractions{};
    size_t savedInteractionCount = 0;
    bool loggedPickupInteractionPatch = false;
};

ExtraSavedOverrides g_extraOverrides{};

void RestoreExtraPickupInteractionOverrides() {
    for (size_t i = 0; i < g_extraOverrides.savedInteractionCount; ++i) {
        const auto& saved = g_extraOverrides.savedInteractions[i];
        if (IsValidUserPtr(saved.dataPtr)) {
            const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(saved.dataPtr);
            if (infoRva == kInfoRvaDroppedWeaponInterData ||
                infoRva == kInfoRvaDroppedKitInterData ||
                infoRva == kInfoRvaWeaponPickupInterData ||
                infoRva == kInfoRvaAmmoPickupInterData)
            {
                SafeWriteFloat(saved.dataPtr + kOffInteractionDist, saved.origDist);
                SafeWriteFloat(saved.dataPtr + kOffInteractionMaxLookAtDeg, saved.origMaxLookAtDeg);
            }
        }
    }
    g_extraOverrides.savedInteractionCount = 0;
    g_extraOverrides.interactionCompDataPtr = 0;
}

// Wave 5.2: 1:1 对齐原版拾取提示距离 (~2.15m..3.0m 不拉远提示) 并放宽 20° 针孔注视锥至 >=52°，
// 确保凡屏幕上出现拾取提示时，长按握持键 100% 落在可拾取角锥与距离内！
void EnsurePickupInteractionDataPatched(uintptr_t soldierPtr, uintptr_t imgBase) {
    if (!IsValidUserPtr(soldierPtr) || !imgBase) return;

    uintptr_t compColl = 0;
    if (!SafeReadMem(soldierPtr + kOffCompCollInEntity, &compColl, sizeof(compColl)) || !IsValidUserPtr(compColl)) {
        return;
    }
    uint8_t totalCount = 0;
    if (!SafeReadMem(compColl + 0x09, &totalCount, 1) || totalCount == 0) {
        totalCount = 96;
    }
    const int maxIdx = (std::min)(static_cast<int>(totalCount), 160);

    uintptr_t eic = 0;
    for (int idx = 0; idx < maxIdx; ++idx) {
        uintptr_t comp = 0;
        if (!SafeReadMem(compColl + 0x20 + static_cast<size_t>(idx) * 0x20, &comp, sizeof(comp)) ||
            !IsValidUserPtr(comp) || (comp & 0x7) != 0)
        {
            continue;
        }
        uintptr_t cvp = 0;
        if (SafeReadMem(comp, &cvp, sizeof(cvp)) && cvp == imgBase + kRvaClientEntityInteractionVTable) {
            eic = comp;
            break;
        }
    }
    if (!eic) return;

    uintptr_t eicd = 0;
    if (!SafeReadMem(eic + 0x10, &eicd, sizeof(eicd)) || !IsValidUserPtr(eicd)) return;
    if (g_extraOverrides.interactionCompDataPtr == eicd && g_extraOverrides.savedInteractionCount > 0u) {
        return; // 已针对当前 EntityInteractionComponentData 幂等应用
    }
    if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(eicd) != kInfoRvaEntityInteractionData) return;

    RestoreExtraPickupInteractionOverrides();

    uintptr_t arrPtr = 0;
    uint32_t arrCnt = 0;
    if (!SafeReadMem(eicd + kOffEicDataInteractionsArr, &arrPtr, sizeof(arrPtr)) || !IsValidUserPtr(arrPtr) ||
        !SafeReadMem(arrPtr - 4, &arrCnt, sizeof(arrCnt)) || arrCnt == 0u || arrCnt > 32u)
    {
        return;
    }

    for (uint32_t k = 0; k < arrCnt && g_extraOverrides.savedInteractionCount < g_extraOverrides.savedInteractions.size(); ++k) {
        uintptr_t idata = 0;
        if (!SafeReadMem(arrPtr + static_cast<size_t>(k) * sizeof(uintptr_t), &idata, sizeof(idata)) ||
            !IsValidUserPtr(idata))
        {
            continue;
        }
        const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(idata);
        if (infoRva != kInfoRvaDroppedWeaponInterData &&
            infoRva != kInfoRvaDroppedKitInterData &&
            infoRva != kInfoRvaWeaponPickupInterData &&
            infoRva != kInfoRvaAmmoPickupInterData)
        {
            continue;
        }
        float origDist = 0.0f, origAngDeg = 0.0f;
        if (!SafeReadMem(idata + kOffInteractionDist, &origDist, sizeof(origDist)) ||
            !SafeReadMem(idata + kOffInteractionMaxLookAtDeg, &origAngDeg, sizeof(origAngDeg)) ||
            !std::isfinite(origDist) || !std::isfinite(origAngDeg))
        {
            continue;
        }
        g_extraOverrides.savedInteractions[g_extraOverrides.savedInteractionCount++] =
            ExtraSavedOverrides::SavedInteractionDataPod{ idata, origDist, origAngDeg };

        const float targetDist = (std::max)(origDist, 2.15f);
        const float targetAng  = (std::max)(origAngDeg, 52.0f);
        SafeWriteFloat(idata + kOffInteractionDist, targetDist);
        SafeWriteFloat(idata + kOffInteractionMaxLookAtDeg, targetAng);
    }

    if (g_extraOverrides.savedInteractionCount > 0u) {
        g_extraOverrides.interactionCompDataPtr = eicd;
        if (!g_extraOverrides.loggedPickupInteractionPatch) {
            g_extraOverrides.loggedPickupInteractionPatch = true;
            std::ostringstream oss;
            oss << "[WeaponBridge PICKUP] Wave 5.2 aligned " << g_extraOverrides.savedInteractionCount
                << " pickup InteractionData entries on eicd=0x" << std::hex << std::uppercase << eicd
                << " (maxLookAtAngle >= 52 deg, dist >= 2.15m; vanilla prompt range preserved)";
            bf1vr::Log(oss.str());
        }
    }
}

void RestoreExtraGunSwayOverride() {
    if (g_extraOverrides.gunSwaySaved && IsValidUserPtr(g_extraOverrides.gunSwayPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(g_extraOverrides.gunSwayPtr) == kInfoRvaGunSwayData) {
            SafeWriteByte(g_extraOverrides.gunSwayPtr + kOffGunSwayCameraRecoilWhenZoomed,
                          g_extraOverrides.origCamRecoilWhenZoomed);
            SafeWriteMem(g_extraOverrides.gunSwayPtr + kOffGunSwayStandNoZoom,
                         &g_extraOverrides.origStandNoZoom, sizeof(GunSwayBaseMoveJumpPod));
            SafeWriteMem(g_extraOverrides.gunSwayPtr + kOffGunSwayCrouchNoZoom,
                         &g_extraOverrides.origCrouchNoZoom, sizeof(GunSwayBaseMovePod));
            SafeWriteMem(g_extraOverrides.gunSwayPtr + kOffGunSwayProneNoZoom,
                         &g_extraOverrides.origProneNoZoom, sizeof(GunSwayBaseMovePod));
            SafeWriteFloat(g_extraOverrides.gunSwayPtr + kOffGunSwayFirstShotNoZoomDispMult,
                           g_extraOverrides.origFirstShotNoZoomDispMult);
            if (g_extraOverrides.hasDispArr && IsSafeHeapWriteTarget(g_extraOverrides.dispArrPtr, sizeof(g_extraOverrides.origDispArr))) {
                SafeWriteMem(g_extraOverrides.dispArrPtr, g_extraOverrides.origDispArr, sizeof(g_extraOverrides.origDispArr));
            }
            if (g_extraOverrides.hasRecArr && IsSafeHeapWriteTarget(g_extraOverrides.recArrPtr, sizeof(g_extraOverrides.origRecArr))) {
                SafeWriteMem(g_extraOverrides.recArrPtr, g_extraOverrides.origRecArr, sizeof(g_extraOverrides.origRecArr));
            }
        }
        g_extraOverrides.gunSwaySaved = false;
        g_extraOverrides.gunSwayPtr = 0;
        g_extraOverrides.hasDispArr = false;
        g_extraOverrides.dispArrPtr = 0;
        g_extraOverrides.hasRecArr = false;
        g_extraOverrides.recArrPtr = 0;
        g_extraOverrides.lastSwayMode = 0;
    }
}

void RestoreExtraWeaponOverrides() {
    RestoreExtraGunSwayOverride();
    RestoreExtraPickupInteractionOverrides();
}

// 将 OpenXR/RenderView 矩阵 (row0=+Right, row1=+Up, row2=+Back/-Forward)
// 转换为寒霜武器空间 LinearTransform (row0=-Right/+Left, row1=+Up, row2=+Forward, row3=Pos, w=0)
// 实机已于 ClientWeapon::m_shootSpace (+0x40) 与 ClientSoldierWeaponsComponent::m_weaponTransform (+0xF0) 验证一致！
DirectX::XMFLOAT4X4 ConvertOpenXrToFrostbiteWeaponMatrix(const DirectX::XMFLOAT4X4& xrMat) noexcept {
    DirectX::XMFLOAT4X4 fb{};
    fb._11 = -xrMat._11; fb._12 = -xrMat._12; fb._13 = -xrMat._13; fb._14 = 0.0f;
    fb._21 =  xrMat._21; fb._22 =  xrMat._22; fb._23 =  xrMat._23; fb._24 = 0.0f;
    fb._31 = -xrMat._31; fb._32 = -xrMat._32; fb._33 = -xrMat._33; fb._34 = 0.0f;
    fb._41 =  xrMat._41; fb._42 =  xrMat._42; fb._43 =  xrMat._43; fb._44 = 0.0f;
    return fb;
}

// 将 DirectX::XMFLOAT4X4 转换为寒霜 64 字节 LinearTransform (row3.w = 0)
void WriteLinearTransformSafe(uintptr_t addr, const DirectX::XMFLOAT4X4& mat) noexcept {
    DirectX::XMFLOAT4X4 lt = mat;
    lt._14 = 0.0f;
    lt._24 = 0.0f;
    lt._34 = 0.0f;
    lt._44 = 0.0f;
    SafeWriteMem(addr, &lt, sizeof(lt));
}

// =============================================================================
// 无锁 Seqlock 跨线程 6DoF 武器、1P 骨骼与射线仿真快照 (PrepareViews 写 -> Client::update vt[44] 读)
// =============================================================================
struct SimWeaponPoseSnapshot {
    bool vr1pActive = false;
    bool poseValid = false;
    bool isReloading = false;
    bool hide1pTorsoMesh = true;
    bool enable1pArmIk = true;
    bool isTwoHandedGripping = false;
    bool isLeftHandTracked = false;
    bool isTrenchPeriscopeOrBinoculars = false;
    bool bypassClientExternalAimDir = false;
    bool useImouseNativeAim = false;
    float ikCrossfadeAlpha = 0.0f;
    uintptr_t clientGameContext = 0;
    uintptr_t soldierPtr = 0;
    uintptr_t swcPtr = 0;
    uintptr_t swcdPtr = 0;
    uintptr_t activeWeaponPtr = 0;
    uintptr_t clientWeaponPtr = 0;
    uintptr_t soldierClientWeaponPtr = 0;
    uintptr_t ant1EntityPtr = 0;
    uintptr_t ant1AnchorObj = 0;
    uintptr_t ragdollCompPtr = 0;
    uintptr_t aimingSimPtr = 0;
    DirectX::XMFLOAT4X4 hmdWorldMat{};
    DirectX::XMFLOAT4X4 effectiveWeaponWorldMat{};
    DirectX::XMFLOAT4X4 leftHandWorldMat{};
    DirectX::XMFLOAT4X4 fbWeaponMat{};
    DirectX::XMFLOAT4X4 fbMuzzleMat{};
    DirectX::XMFLOAT3 hmdPosF{};
    DirectX::XMFLOAT3 gripOriginF{};
    DirectX::XMFLOAT3 muzzleDirF{};
    DirectX::XMFLOAT3 muzzleOriginF{};
    DirectX::XMFLOAT3 foregripAnchorF{};
    DirectX::XMFLOAT3 soldierBasePosF{};
    DirectX::XMFLOAT3 fgOriginF{};
    bool hasFgOrigin = false;
    float localEyeHeightMeters = 1.56f;
    float hmdFwdY = 0.0f;
    float muzzleDirY = 0.0f;
    float hmdHorizYawRad = 0.0f;
    uint32_t frameTickCounter = 0;
};

std::atomic<uint32_t> g_simPoseSeq{ 0 };
SimWeaponPoseSnapshot g_simPoseData{};

void PublishSimWeaponPose(const SimWeaponPoseSnapshot& snap) noexcept {
    const uint32_t s = g_simPoseSeq.load(std::memory_order_relaxed);
    g_simPoseSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_simPoseData = snap;
    std::atomic_thread_fence(std::memory_order_release);
    g_simPoseSeq.store(s + 2, std::memory_order_release);
}

void ClearSimWeaponPose() noexcept {
    SimWeaponPoseSnapshot empty{};
    PublishSimWeaponPose(empty);
}

bool TryReadSimWeaponPose(SimWeaponPoseSnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_simPoseSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const SimWeaponPoseSnapshot tmp = g_simPoseData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_simPoseSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

// =============================================================================
// Wave 4: 无锁 Seqlock 固定武器/载具炮手位仿真快照 (PrepareViews 写 -> ClientWeaponComponent::vt[44] TID_Sim 读)
// =============================================================================
struct SimMountedWeaponSnapshot {
    bool active = false;
    bool isDamped = false;
    bool hasTargetPose = false;
    bool wrapYaw360 = false;
    bool useDirectBarrelServo = false; // Wave 4.3: 无 ClientAimEntity 载具纯机枪位（Mark V 3/4号舱侧机枪）直接相对 m_shootSpace 伺服
    bool preferSnapMuzzleRay = false;  // Wave 5.1: 阻尼重炮未开火期间 ClientWeapon::m_shootSpace 冻结，射线直接采用实时旋转炮口相机向量！
    uintptr_t clientGameContext = 0;
    uintptr_t weaponCompPtr = 0;
    uintptr_t weaponCompDataPtr = 0;
    uintptr_t clientWeaponPtr = 0;
    uintptr_t aimingSimPtr = 0;
    float targetLocalYawRad = 0.0f;
    float targetLocalPitchRad = 0.0f;
    float targetSimYawRad = 0.0f;     // Wave 4.1: ClientAimEntity 实机符号约定 (+yaw=右转CW, +pitch=上仰)
    float targetSimPitchRad = 0.0f;
    float turretAimStickX = 0.0f;     // Wave 4.1: 阻尼重炮右摇杆连续瞄准输入
    float turretAimStickY = 0.0f;
    DirectX::XMFLOAT3 desiredWorldFwdF{ 0.0f, 0.0f, -1.0f }; // Wave 4.3: 直接枪管闭环伺服目标世界方向
    DirectX::XMFLOAT4X4 fbShootSpaceMat{};
    DirectX::XMFLOAT3 muzzleOriginF{};
    DirectX::XMFLOAT3 muzzleDirF{ 0.0f, 0.0f, -1.0f };
    DirectX::XMFLOAT3 hmdPosF{};
    uint32_t frameTickCounter = 0;
};

std::atomic<uint32_t>    g_simMountedSeq{ 0 };
SimMountedWeaponSnapshot g_simMountedData{};

void PublishSimMountedWeapon(const SimMountedWeaponSnapshot& snap) noexcept {
    const uint32_t s = g_simMountedSeq.load(std::memory_order_relaxed);
    g_simMountedSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_simMountedData = snap;
    std::atomic_thread_fence(std::memory_order_release);
    g_simMountedSeq.store(s + 2, std::memory_order_release);
}

void ClearSimMountedWeapon() noexcept {
    SimMountedWeaponSnapshot empty{};
    PublishSimMountedWeapon(empty);
}

bool TryReadSimMountedWeapon(SimMountedWeaponSnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_simMountedSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const SimMountedWeaponSnapshot tmp = g_simMountedData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_simMountedSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

// Wave 17: 步兵原生 IMouse::vt[3] -> EntryInputState 闭环瞄准快照
//   驱动 ClientSoldierEntity 与本地 ServerSoldierEntity 100% 经由原生 EntryInputState 同步真实偏航/俯仰，
//   彻底根除抛物线武器（十字弓/反坦克雷/手雷/枪榴弹）服务端俯仰锁死在 0° 导致的半空纠偏回同一落点问题！
struct SimInfantryAimServoSnapshot {
    bool active = false;
    uintptr_t soldierPtr = 0;
    uintptr_t aimingSimPtr = 0;
    float targetYawRad = 0.0f;
    float targetPitchRad = 0.0f;
};

std::atomic<uint32_t>        g_simInfantryAimSeq{ 0 };
SimInfantryAimServoSnapshot  g_simInfantryAimData{};

void PublishSimInfantryAimServo(const SimInfantryAimServoSnapshot& snap) noexcept {
    const uint32_t s = g_simInfantryAimSeq.load(std::memory_order_relaxed);
    g_simInfantryAimSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_simInfantryAimData = snap;
    std::atomic_thread_fence(std::memory_order_release);
    g_simInfantryAimSeq.store(s + 2, std::memory_order_release);
}

void ClearSimInfantryAimServo() noexcept {
    SimInfantryAimServoSnapshot empty{};
    PublishSimInfantryAimServo(empty);
}

bool TryReadSimInfantryAimServo(SimInfantryAimServoSnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_simInfantryAimSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const SimInfantryAimServoSnapshot tmp = g_simInfantryAimData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_simInfantryAimSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

uintptr_t g_infantryImouseAimSim = 0;
float     g_infantryImouseScale = 0.40f;
float     g_infantryImouseFracX = 0.0f;
float     g_infantryImouseFracY = 0.0f;
bool      g_infantryImouseHasPrev = false;
int32_t   g_infantryImousePrevDx = 0;
int32_t   g_infantryImousePrevDy = 0;
float     g_infantryImousePrevSens = 0.07f;
float     g_infantryImousePrevYawSigned = 0.0f;
float     g_infantryImousePrevPitch = 0.0f;
bool      g_infantryImouseInvertY = false;
uint32_t  g_infantryImousePitchFlipStreak = 0;

// Wave 5: 统一载具/固定武器 500m TID_Sim 物理射线检测（由 Hooked_IKeyboard_PreFrameUpdate 与 Hooked_MountedCwc_Update 共享，
// 彻底解决 Mark V 同轴 LMG 的 ClientWeaponComponent::vt[44] 停跳导致 3D 准星冻结的 Bug！）
void RunMountedRaycastOnSimThread(
    const SimMountedWeaponSnapshot& snap,
    uintptr_t imgBase,
    const DirectX::XMFLOAT3* overrideOrigin = nullptr,
    const DirectX::XMFLOAT3* overrideDir = nullptr) noexcept
{
    if (!snap.active || !snap.clientGameContext) return;
    std::unique_lock<std::mutex> lock(g_simRayCastMutex, std::try_to_lock);
    if (!lock.owns_lock()) return;

    DirectX::XMFLOAT3 liveRayOrigin = overrideOrigin ? *overrideOrigin : snap.muzzleOriginF;
    DirectX::XMFLOAT3 liveRayDir    = overrideDir    ? *overrideDir    : snap.muzzleDirF;
    if (!overrideOrigin && !overrideDir && !snap.preferSnapMuzzleRay && snap.clientWeaponPtr && imgBase) {
        DirectX::XMFLOAT4X4 curShoot{};
        if (IsClientWeaponOrIndirectObject(snap.clientWeaponPtr, imgBase) &&
            SafeReadMem(snap.clientWeaponPtr + kOffShootSpaceInClientWeapon, &curShoot, sizeof(curShoot)) &&
            IsOrthonormalLinearTransformNear(curShoot, snap.hmdPosF, 8.0f))
        {
            liveRayOrigin = DirectX::XMFLOAT3(curShoot._41, curShoot._42, curShoot._43);
            const float dl = std::sqrt(
                curShoot._31 * curShoot._31 +
                curShoot._32 * curShoot._32 +
                curShoot._33 * curShoot._33);
            if (dl > 1e-4f) {
                liveRayDir = DirectX::XMFLOAT3(curShoot._31 / dl, curShoot._32 / dl, curShoot._33 / dl);
            }
        }
    }

    const uint32_t simTick = g_simRayTickCounter.fetch_add(1u, std::memory_order_relaxed) + 1u;
    const bool rayReady = EnsureRayCasterReadyOnSimThread(snap.clientGameContext, snap.hmdPosF, simTick);
    SimRayResultSnapshot rayRes{};
    rayRes.rayCasterReady = rayReady;
    rayRes.simTick = simTick;
    if (rayReady) {
        float mDist = kDefaultReticleDistanceMeters;
        DirectX::XMFLOAT3 mPt{};
        // 沿枪口前移安全偏移发射射线（阻尼坦克炮前移 1.20m 越过装甲炮盾，开放机枪前移 0.25m）
        const float rayBias = snap.isDamped ? 1.20f : 0.25f;
        const DirectX::XMFLOAT3 rayStart(
            liveRayOrigin.x + liveRayDir.x * rayBias,
            liveRayOrigin.y + liveRayDir.y * rayBias,
            liveRayOrigin.z + liveRayDir.z * rayBias);
        if (CastWorldRayOnSimThread(rayStart, liveRayDir, kMaxReticleRaycastMeters, mDist, mPt)) {
            rayRes.hasMuzzleHit = true;
            rayRes.muzzleHitDist = mDist + rayBias;
            rayRes.muzzleHitPoint = mPt;
        }
    }
    PublishSimRayResult(rayRes);
}

// =============================================================================
// Wave 4.2: 无锁 Seqlock 固定武器炮手身体隐藏快照 (PrepareViews 写 -> ant1+0x50 / ant3+0x50 / Render 读)
//   保留 LeftArm/RightArm 双臂原生动画贴合铲形握把，隐藏躯干/领口/头颈/肩垫/骨盆/下肢；
//   当 Roomscale 走离炮座 > 0.48m 时同步收束双臂（回退 < 0.40m 自动恢复）。
// =============================================================================
struct SimMountedBodySnapshot {
    bool active = false;
    bool hideBody = true;
    bool hideArmsWalkedAway = false;
    bool hideAllBonesIncludingArms = false;
    bool isCavalryRider = false;
    bool cavalry6DofHandsActive = false;
    bool isRightHandTracked = false;
    bool isLeftHandTracked = false;
    bool isTwoHandedGripping = false;
    bool hasHorseHullOrigin = false;
    uintptr_t soldierPtr = 0;
    uintptr_t ant1EntityPtr = 0;
    uintptr_t ant3EntityPtr = 0;
    DirectX::XMFLOAT3 hmdPosF{};
    DirectX::XMFLOAT3 neckTuckWorldF{};
    DirectX::XMFLOAT3 hmdRightF{ 1.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 hmdUpF{ 0.0f, 1.0f, 0.0f };
    DirectX::XMFLOAT3 hmdBackXZF{ 0.0f, 0.0f, 1.0f };
    DirectX::XMFLOAT3 horseHullOriginF{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT4X4 fbWeaponWorldMat = MakeIdentityFloat4x4();
    DirectX::XMFLOAT4X4 leftHandWorldMat = MakeIdentityFloat4x4();
};

struct LiveCavalryRiderHeadSnapshot {
    bool valid = false;
    bool isNeckFallback = false;
    uintptr_t soldierPtr = 0;
    DirectX::XMFLOAT3 headWorldPos{ 0.0f, 0.0f, 0.0f };
};

std::atomic<uint32_t>        g_liveCavalryHeadSeq{ 0 };
LiveCavalryRiderHeadSnapshot g_liveCavalryHeadData{};

void PublishLiveCavalryRiderHead(
    uintptr_t soldierPtr,
    const DirectX::XMFLOAT3& headWorldPos,
    bool isNeckFallback) noexcept
{
    if (!soldierPtr || !std::isfinite(headWorldPos.x) || !std::isfinite(headWorldPos.y) || !std::isfinite(headWorldPos.z)) {
        return;
    }
    LiveCavalryRiderHeadSnapshot snap{};
    snap.valid          = true;
    snap.isNeckFallback = isNeckFallback;
    snap.soldierPtr     = soldierPtr;
    snap.headWorldPos   = headWorldPos;
    const uint32_t s = g_liveCavalryHeadSeq.load(std::memory_order_relaxed);
    g_liveCavalryHeadSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_liveCavalryHeadData = snap;
    std::atomic_thread_fence(std::memory_order_release);
    g_liveCavalryHeadSeq.store(s + 2, std::memory_order_release);
}

void ClearLiveCavalryRiderHead() noexcept {
    LiveCavalryRiderHeadSnapshot empty{};
    const uint32_t s = g_liveCavalryHeadSeq.load(std::memory_order_relaxed);
    g_liveCavalryHeadSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_liveCavalryHeadData = empty;
    std::atomic_thread_fence(std::memory_order_release);
    g_liveCavalryHeadSeq.store(s + 2, std::memory_order_release);
}

bool TryReadLiveCavalryRiderHead(LiveCavalryRiderHeadSnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_liveCavalryHeadSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const LiveCavalryRiderHeadSnapshot tmp = g_liveCavalryHeadData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_liveCavalryHeadSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

std::atomic<uint32_t>  g_simMountedBodySeq{ 0 };
SimMountedBodySnapshot g_simMountedBodyData{};

void PublishSimMountedBody(const SimMountedBodySnapshot& snap) noexcept {
    const uint32_t s = g_simMountedBodySeq.load(std::memory_order_relaxed);
    g_simMountedBodySeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_simMountedBodyData = snap;
    std::atomic_thread_fence(std::memory_order_release);
    g_simMountedBodySeq.store(s + 2, std::memory_order_release);
}

void ClearSimMountedBody() noexcept {
    SimMountedBodySnapshot empty{};
    PublishSimMountedBody(empty);
    g_mountedBodyHiddenActive.store(false, std::memory_order_relaxed);
    g_mountedArmsWalkedAwayHidden.store(false, std::memory_order_relaxed);
}

bool TryReadSimMountedBody(SimMountedBodySnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_simMountedBodySeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const SimMountedBodySnapshot tmp = g_simMountedBodyData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_simMountedBodySeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

// =============================================================================
// Wave 2.3: 正交矩阵验证、水平 XZ 基底提取、自动校准 m_fpsAimer (AimAssist*) 与偏航公式
// =============================================================================
bool IsOrthonormal3x3(const DirectX::XMFLOAT4X4& m) noexcept {
    if (!std::isfinite(m._11) || !std::isfinite(m._12) || !std::isfinite(m._13) ||
        !std::isfinite(m._21) || !std::isfinite(m._22) || !std::isfinite(m._23) ||
        !std::isfinite(m._31) || !std::isfinite(m._32) || !std::isfinite(m._33) ||
        !std::isfinite(m._41) || !std::isfinite(m._42) || !std::isfinite(m._43))
    {
        return false;
    }
    const float l0 = m._11 * m._11 + m._12 * m._12 + m._13 * m._13;
    const float l1 = m._21 * m._21 + m._22 * m._22 + m._23 * m._23;
    const float l2 = m._31 * m._31 + m._32 * m._32 + m._33 * m._33;
    if (l0 < 0.88f || l0 > 1.12f || l1 < 0.88f || l1 > 1.12f || l2 < 0.88f || l2 > 1.12f) return false;
    const float d01 = m._11 * m._21 + m._12 * m._22 + m._13 * m._23;
    const float d02 = m._11 * m._31 + m._12 * m._32 + m._13 * m._33;
    const float d12 = m._21 * m._31 + m._22 * m._32 + m._23 * m._33;
    return (std::fabs(d01) < 0.08f && std::fabs(d02) < 0.08f && std::fabs(d12) < 0.08f);
}

// Wave 3: 寒霜 1P 骨架会通过零缩放 (l0=l1=l2=0) 隐藏头部/颈部骨骼（如 Ant1:WL64 的 k=27），
//         必须识别并容忍零缩放隐藏骨，防止测长器在到达 RightArm(165) 与 WepRoot(198) 前过早中止！
bool IsOrthonormalOrZeroScale3x3(const DirectX::XMFLOAT4X4& m, bool& outIsZeroScale) noexcept {
    outIsZeroScale = false;
    if (!std::isfinite(m._11) || !std::isfinite(m._12) || !std::isfinite(m._13) ||
        !std::isfinite(m._21) || !std::isfinite(m._22) || !std::isfinite(m._23) ||
        !std::isfinite(m._31) || !std::isfinite(m._32) || !std::isfinite(m._33) ||
        !std::isfinite(m._41) || !std::isfinite(m._42) || !std::isfinite(m._43))
    {
        return false;
    }
    const float l0 = m._11 * m._11 + m._12 * m._12 + m._13 * m._13;
    const float l1 = m._21 * m._21 + m._22 * m._22 + m._23 * m._23;
    const float l2 = m._31 * m._31 + m._32 * m._32 + m._33 * m._33;
    if (l0 < 1e-6f && l1 < 1e-6f && l2 < 1e-6f) {
        outIsZeroScale = true;
        return true;
    }
    if (l0 < 0.88f || l0 > 1.12f || l1 < 0.88f || l1 > 1.12f || l2 < 0.88f || l2 > 1.12f) return false;
    const float d01 = m._11 * m._21 + m._12 * m._22 + m._13 * m._23;
    const float d02 = m._11 * m._31 + m._12 * m._32 + m._13 * m._33;
    const float d12 = m._21 * m._31 + m._22 * m._32 + m._23 * m._33;
    return (std::fabs(d01) < 0.08f && std::fabs(d02) < 0.08f && std::fabs(d12) < 0.08f);
}

// 寒霜 LinearTransform 的第 4 列 (_14.._44) 常为 0，在矩阵乘法/求逆前必须强制归一化为仿射 (0,0,0,1)
DirectX::XMMATRIX LoadAffineLinearTransform(const DirectX::XMFLOAT4X4& raw) noexcept {
    DirectX::XMFLOAT4X4 m = raw;
    m._14 = 0.0f;
    m._24 = 0.0f;
    m._34 = 0.0f;
    m._44 = 1.0f;
    return DirectX::XMLoadFloat4x4(&m);
}

DirectX::XMFLOAT4X4 StoreFrostbiteLinearTransform(DirectX::XMMATRIX m) noexcept {
    DirectX::XMFLOAT4X4 lt{};
    DirectX::XMStoreFloat4x4(&lt, m);
    lt._14 = 0.0f;
    lt._24 = 0.0f;
    lt._34 = 0.0f;
    lt._44 = 0.0f;
    return lt;
}

bool ExtractHorizBasisXZ(
    const DirectX::XMFLOAT4X4& m,
    DirectX::XMFLOAT2& outRightXZ,
    DirectX::XMFLOAT2& outFwdXZ) noexcept
{
    const float fx = -m._31;
    const float fz = -m._33;
    const float fLen = std::sqrt(fx * fx + fz * fz);
    if (!std::isfinite(fLen) || fLen < 1e-4f) return false;
    outFwdXZ = DirectX::XMFLOAT2(fx / fLen, fz / fLen);

    float rx = m._11;
    float rz = m._13;
    const float rLen = std::sqrt(rx * rx + rz * rz);
    if (std::isfinite(rLen) && rLen > 1e-4f) {
        rx /= rLen;
        rz /= rLen;
    } else {
        // 右手系 +Y 朝上: Right = Forward x Up = (-fz, fx)
        rx = -outFwdXZ.y;
        rz = outFwdXZ.x;
    }
    outRightXZ = DirectX::XMFLOAT2(rx, rz);
    return true;
}

bool TryReadLiveCameraWorldMatrix(uintptr_t imgBase, uintptr_t activeCamPtr, DirectX::XMFLOAT4X4& outMat) noexcept {
    if (activeCamPtr) {
        DirectX::XMFLOAT4X4 cand{};
        if (SafeReadMem(activeCamPtr + 0x50, &cand, sizeof(cand)) && IsOrthonormal3x3(cand)) {
            outMat = cand;
            return true;
        }
        if (SafeReadMem(activeCamPtr + 0x40, &cand, sizeof(cand)) && IsOrthonormal3x3(cand)) {
            outMat = cand;
            return true;
        }
    }
    if (imgBase) {
        uintptr_t grPtr = 0, view0Va = 0;
        DirectX::XMFLOAT4X4 cand{};
        if (SafeReadMem(imgBase + kRvaGameRendererSingleton, &grPtr, sizeof(grPtr)) && IsValidUserPtr(grPtr) &&
            SafeReadMem(grPtr + kOffViewsBeginInRenderer, &view0Va, sizeof(view0Va)) && IsValidUserPtr(view0Va) &&
            SafeReadMem(view0Va + 0x40, &cand, sizeof(cand)) && IsOrthonormal3x3(cand))
        {
            outMat = cand;
            return true;
        }
    }
    return false;
}

float EvalYawFormula(const DirectX::XMFLOAT4X4& m, int formula, bool wrapZeroToTwoPi) noexcept {
    float yaw = 0.0f;
    switch (formula) {
    case 0:  yaw = std::atan2( m._31,  m._33); break; // atan2(-fwdX, -fwdZ) = 标准寒霜右手法则
    case 1:  yaw = std::atan2( m._31, -m._33); break; // atan2(-fwdX, +fwdZ)
    case 2:  yaw = std::atan2(-m._31,  m._33); break; // atan2(+fwdX, -fwdZ)
    case 3:  yaw = std::atan2(-m._31, -m._33); break; // atan2(+fwdX, +fwdZ)
    default: yaw = std::atan2( m._31,  m._33); break;
    }
    if (wrapZeroToTwoPi) {
        while (yaw < 0.0f)              yaw += DirectX::XM_2PI;
        while (yaw >= DirectX::XM_2PI)  yaw -= DirectX::XM_2PI;
    } else {
        while (yaw >  DirectX::XM_PI)   yaw -= DirectX::XM_2PI;
        while (yaw <= -DirectX::XM_PI)  yaw += DirectX::XM_2PI;
    }
    return yaw;
}

float ShortestAngleDiffRad(float a, float b) noexcept {
    float d = a - b;
    while (d >  DirectX::XM_PI) d -= DirectX::XM_2PI;
    while (d < -DirectX::XM_PI) d += DirectX::XM_2PI;
    return std::fabs(d);
}

struct AimYawPitchSlot {
    size_t childPtrOffInAimSim = 0; // 0 = 直接位于 aimingSimPtr; 非 0 = 每帧经由 aimingSimPtr+off 重验证子指针 (m_fpsAimer / AimAssist*)
    size_t yawOff = 0;
    size_t pitchOff = 0;
};

constexpr size_t kMaxAimYawPitchSlots = 8;

struct AimAssistCalibration {
    uintptr_t aimingSimPtr = 0;
    bool calibrated = false;
    int yawFormula = 0;
    bool wrapZeroToTwoPi = true;
    bool invertPitch = false;
    float bestYawErrRad = 0.0f;
    AimYawPitchSlot slots[kMaxAimYawPitchSlots]{};
    uint32_t slotCount = 0;
};

std::atomic<uint32_t> g_aimCalibSeq{ 0 };
AimAssistCalibration  g_aimCalibData{};
AimAssistCalibration  g_aimCalibClient{}; // 仅在 TID_Client 读写
uint32_t              g_pitchPolarityMismatchStreak = 0;
uint32_t              g_pitchPolarityFlipCooldownFrames = 0;
uintptr_t             g_pitchPolarityConfirmedSimPtr = 0;

void PublishAimAssistCalibration(const AimAssistCalibration& c) noexcept {
    const uint32_t s = g_aimCalibSeq.load(std::memory_order_relaxed);
    g_aimCalibSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_aimCalibData = c;
    std::atomic_thread_fence(std::memory_order_release);
    g_aimCalibSeq.store(s + 2, std::memory_order_release);
}

bool TryReadAimAssistCalibration(AimAssistCalibration& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_aimCalibSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const AimAssistCalibration tmp = g_aimCalibData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_aimCalibSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

void ResetAimAssistCalibration() noexcept {
    g_aimCalibClient = AimAssistCalibration{};
    g_pitchPolarityMismatchStreak = 0;
    g_pitchPolarityFlipCooldownFrames = 0;
    g_pitchPolarityConfirmedSimPtr = 0;
    PublishAimAssistCalibration(g_aimCalibClient);
}

// 首次在写入任何 yaw/pitch 之前对新的 aimingSimPtr 执行无损自动校准：
//   1) 对比 4 种水平偏航约定与未修改相机矩阵，锁定最小角误差公式与值域 ([0, 2pi) 或 [-pi, pi])；
//   2) 扫描 aimingSimPtr +0x08..+0x28 全部子指针 (m_fpsAimer / AimAssist*) 的 +0x00..+0x58
//      以及 aimingSimPtr +0x30..+0x78，定位全部与 (initYaw, initPitch) 精确吻合 (<=3e-3f) 的槽位！
void CalibrateAimingSimAndFpsAimer(
    uintptr_t aimingSimPtr,
    uintptr_t imgBase,
    uintptr_t activeCamPtr,
    const DirectX::XMFLOAT4X4& incomingCamMat,
    bool hasIncomingCam)
{
    if (!aimingSimPtr || !imgBase) return;
    if (g_aimCalibClient.calibrated && g_aimCalibClient.aimingSimPtr == aimingSimPtr) {
        return;
    }

    uintptr_t simVp = 0;
    if (!SafeReadMem(aimingSimPtr, &simVp, sizeof(simVp)) || simVp != imgBase + kRvaSoldierAimingSimVTable) {
        return;
    }

    float initYaw = 0.0f, initPitch = 0.0f;
    if (!SafeReadMem(aimingSimPtr + kOffYawInAimSim, &initYaw, sizeof(initYaw)) ||
        !SafeReadMem(aimingSimPtr + kOffPitchInAimSim, &initPitch, sizeof(initPitch)) ||
        !FrostbiteWeaponBridge::IsValidAimAssistSlotReadback(initYaw, initPitch))
    {
        return;
    }

    DirectX::XMFLOAT4X4 camMat{};
    bool haveCam = false;
    if (hasIncomingCam && IsOrthonormal3x3(incomingCamMat)) {
        camMat = incomingCamMat;
        haveCam = true;
    } else {
        haveCam = TryReadLiveCameraWorldMatrix(imgBase, activeCamPtr, camMat);
    }

    // Wave 13.2: Build 3779779 ClientSoldierAimingSimulation (vt=+0x2C67810) 100% 确定性偏航约定与三槽位绑定：
    //   - formula = 1 (atan2(m._31, -m._33)), wrapZeroToTwoPi = true, invertPitch = false
    //   - 始终无条件绑定 sim+0x30/+0x34 与 m_fpsAimer (child+0x28) 的 +0x20/+0x24 (当前物理移动偏航) 及 +0x48/+0x4C (目标偏航)，
    //     彻底免疫复活起身、下马/下车、处决恢复或 initYaw==0.0 过渡帧插值导致的 child(+0x28) 漏绑与移动方向锁死！
    AimAssistCalibration next{};
    next.aimingSimPtr = aimingSimPtr;
    next.calibrated = true;
    next.wrapZeroToTwoPi = true;
    next.yawFormula = 1;
    next.invertPitch = false;
    next.bestYawErrRad = 0.0f;

    if (haveCam) {
        const float horizLenSq = camMat._31 * camMat._31 + camMat._33 * camMat._33;
        if (horizLenSq > 1e-4f) {
            const float candYaw = EvalYawFormula(camMat, next.yawFormula, next.wrapZeroToTwoPi);
            next.bestYawErrRad = ShortestAngleDiffRad(candYaw, initYaw);
        }
        const float initCamFwdY = -camMat._32;
        if (std::isfinite(initCamFwdY) && std::fabs(initPitch) >= 0.16f && std::fabs(initCamFwdY) >= 0.12f &&
            (initCamFwdY * initPitch) < -0.025f)
        {
            next.invertPitch = true;
        }
    }

    auto appendSlot = [&](size_t childOff, size_t yOff, size_t pOff) {
        if (next.slotCount >= kMaxAimYawPitchSlots) return;
        for (uint32_t i = 0; i < next.slotCount; ++i) {
            if (next.slots[i].childPtrOffInAimSim == childOff && next.slots[i].yawOff == yOff) {
                return;
            }
        }
        next.slots[next.slotCount++] = AimYawPitchSlot{ childOff, yOff, pOff };
    };

    // Build 3779779 权威四槽位（含 EntryInputState 服务端镜像槽 sim+0x40/+0x44，每帧写前仍逐次校验堆指针与有限值）：
    appendSlot(0,    kOffYawInAimSim, kOffPitchInAimSim); // ClientSoldierAimingSimulation::m_yaw (+0x30) / m_pitch (+0x34)
    appendSlot(0,    0x40,            0x44);              // ClientSoldierAimingSimulation EntryInputState 导出镜像 (+0x40 / +0x44 -> AuthoritativeYaw/Pitch)
    appendSlot(0x28, 0x20,            0x24);              // AimAssist (m_fpsAimer)::m_yaw (+0x20) / m_pitch (+0x24) -> 驱动角色物理移动与权威俯仰
    appendSlot(0x28, 0x48,            0x4C);              // AimAssist (m_fpsAimer)::m_aimAngles (+0x48 / +0x4C) -> 目标朝向

    // 补充扫描 aimingSimPtr +0x30 .. +0x78 中的额外镜像 (yaw, pitch) 对（仅非零初值时附加）
    const bool nonTrivialInit = (std::fabs(initYaw) > 0.02f || std::fabs(initPitch) > 0.02f);
    if (nonTrivialInit) {
        float simBuf[20]{};
        if (SafeReadMem(aimingSimPtr + 0x30, simBuf, sizeof(simBuf))) {
            for (size_t idx = 0; idx + 1 < 20; ++idx) {
                const size_t yOff = 0x30 + idx * sizeof(float);
                if (yOff == kOffYawInAimSim) continue;
                if (std::fabs(simBuf[idx] - initYaw) <= 3e-3f &&
                    std::fabs(simBuf[idx + 1] - initPitch) <= 3e-3f)
                {
                    appendSlot(0, yOff, yOff + sizeof(float));
                }
            }
        }
    }

    g_aimCalibClient = next;
    g_pitchPolarityMismatchStreak = 0;
    g_pitchPolarityFlipCooldownFrames = 6;
    PublishAimAssistCalibration(next);

    std::ostringstream oss;
    oss << "[WeaponBridge] Calibrated AimAssist & YawFormula: aimSim=0x"
        << std::hex << std::uppercase << aimingSimPtr << std::dec
        << " formula=" << next.yawFormula
        << " wrap2pi=" << (next.wrapZeroToTwoPi ? 1 : 0)
        << " invPitch=" << (next.invertPitch ? 1 : 0)
        << std::fixed << std::setprecision(4)
        << " initYaw=" << initYaw << " initPitch=" << initPitch
        << " yawErr=" << next.bestYawErrRad
        << " haveCam=" << (haveCam ? 1 : 0)
        << " slots=" << next.slotCount << " [";
    for (uint32_t i = 0; i < next.slotCount; ++i) {
        if (i > 0) oss << ", ";
        if (next.slots[i].childPtrOffInAimSim == 0) {
            oss << "sim+0x" << std::hex << next.slots[i].yawOff << "/+0x" << next.slots[i].pitchOff;
        } else {
            oss << "child(+0x" << std::hex << next.slots[i].childPtrOffInAimSim
                << ")+0x" << next.slots[i].yawOff << "/+0x" << next.slots[i].pitchOff;
        }
    }
    oss << "]";
    bf1vr::Log(oss.str());
}

float ComputeFrostbiteHorizontalYawFromHmd(const DirectX::XMFLOAT4X4& hmdMat) noexcept {
    const float fwdX = -hmdMat._31;
    const float fwdZ = -hmdMat._33;
    if (fwdX * fwdX + fwdZ * fwdZ < 1e-6f) return 0.0f;

    int formula = 1;
    bool wrap2pi = true;
    AimAssistCalibration calib{};
    if (TryReadAimAssistCalibration(calib) && calib.calibrated) {
        formula = calib.yawFormula;
        wrap2pi = calib.wrapZeroToTwoPi;
    }
    return EvalYawFormula(hmdMat, formula, wrap2pi);
}

void SyncSoldierAimYawAndPitch(uintptr_t aimingSimPtr, uintptr_t imgBase, float targetYawRad, float muzzleDirY) noexcept {
    if (!aimingSimPtr || !imgBase || !std::isfinite(targetYawRad)) return;
    uintptr_t simVp = 0;
    if (!SafeReadMem(aimingSimPtr, &simVp, sizeof(simVp)) || simVp != imgBase + kRvaSoldierAimingSimVTable) {
        return;
    }

    AimAssistCalibration calib{};
    if (!TryReadAimAssistCalibration(calib) || !calib.calibrated || calib.aimingSimPtr != aimingSimPtr || calib.slotCount < 3) {
        // Wave 13.2 / 16.1 自愈兜底：即便处于复活/下马首帧尚未完成 Calibrate 发布，也直接写入权威四槽位（含 sim+0x40/+0x44），确保第 0 帧即同步服务端权威瞄准角！
        calib = AimAssistCalibration{};
        calib.aimingSimPtr    = aimingSimPtr;
        calib.calibrated      = true;
        calib.yawFormula      = 1;
        calib.wrapZeroToTwoPi = true;
        calib.invertPitch     = false;
        calib.slots[0]        = AimYawPitchSlot{ 0,    kOffYawInAimSim, kOffPitchInAimSim };
        calib.slots[1]        = AimYawPitchSlot{ 0,    0x40,            0x44 };
        calib.slots[2]        = AimYawPitchSlot{ 0x28, 0x20,            0x24 };
        calib.slots[3]        = AimYawPitchSlot{ 0x28, 0x48,            0x4C };
        calib.slotCount       = 4;
    }

    float normYaw = targetYawRad;
    if (calib.wrapZeroToTwoPi) {
        while (normYaw < 0.0f)              normYaw += DirectX::XM_2PI;
        while (normYaw >= DirectX::XM_2PI)  normYaw -= DirectX::XM_2PI;
    } else {
        while (normYaw >  DirectX::XM_PI)   normYaw -= DirectX::XM_2PI;
        while (normYaw <= -DirectX::XM_PI)  normYaw += DirectX::XM_2PI;
    }

    float targetPitch = std::asin(std::clamp(muzzleDirY, -0.985f, 0.985f));
    if (calib.invertPitch) targetPitch = -targetPitch;
    if (!std::isfinite(normYaw) || !std::isfinite(targetPitch)) return;

    // 直接无延迟写入全部 m_fpsAimer (AimAssist*) 与 aimSim 槽位，且容忍未归一化多圈累计偏航 (<= 1e5f)！
    for (uint32_t i = 0; i < calib.slotCount; ++i) {
        const AimYawPitchSlot& s = calib.slots[i];
        uintptr_t baseObj = aimingSimPtr;
        if (s.childPtrOffInAimSim != 0) {
            uintptr_t child = 0;
            if (!SafeReadMem(aimingSimPtr + s.childPtrOffInAimSim, &child, sizeof(child)) ||
                !IsSafeHeapWriteTarget(child, s.pitchOff + sizeof(float)) ||
                (child & 0x7) != 0 ||
                child == aimingSimPtr)
            {
                continue;
            }
            baseObj = child;
        }
        float curYaw = 0.0f, curPitch = 0.0f;
        if (SafeReadMem(baseObj + s.yawOff, &curYaw, sizeof(curYaw)) &&
            SafeReadMem(baseObj + s.pitchOff, &curPitch, sizeof(curPitch)) &&
            FrostbiteWeaponBridge::IsValidAimAssistSlotReadback(curYaw, curPitch))
        {
            SafeWriteFloat(baseObj + s.yawOff, normYaw);
            SafeWriteFloat(baseObj + s.pitchOff, targetPitch);
        }
    }
}

void VerifyAndAutoCorrectAimPitchPolarity(
    uintptr_t aimingSimPtr,
    float desiredAimDirY,
    const DirectX::XMFLOAT4X4& incomingCamMat,
    bool hasIncomingCam,
    bool isForcedAnimOrReloading) noexcept
{
    if (!aimingSimPtr || !g_aimCalibClient.calibrated || g_aimCalibClient.aimingSimPtr != aimingSimPtr) {
        return;
    }
    if (g_pitchPolarityFlipCooldownFrames > 0) {
        --g_pitchPolarityFlipCooldownFrames;
        return;
    }
    if (!hasIncomingCam || isForcedAnimOrReloading ||
        g_swcActiveInstanceTicks.load(std::memory_order_relaxed) < 8 ||
        !IsOrthonormal3x3(incomingCamMat))
    {
        g_pitchPolarityMismatchStreak = 0;
        return;
    }
    const float incomingCamFwdY = -incomingCamMat._32;
    if (FrostbiteWeaponBridge::EvaluateAimPitchPolarityMismatch(
            desiredAimDirY, incomingCamFwdY, g_pitchPolarityMismatchStreak, 3u))
    {
        g_aimCalibClient.invertPitch = !g_aimCalibClient.invertPitch;
        g_pitchPolarityFlipCooldownFrames = 8;
        g_pitchPolarityConfirmedSimPtr = 0;
        PublishAimAssistCalibration(g_aimCalibClient);
        std::ostringstream oss;
        oss << "[WeaponBridge] Auto-corrected AimAssist pitch polarity -> invPitch="
            << (g_aimCalibClient.invertPitch ? 1 : 0)
            << std::fixed << std::setprecision(3)
            << " (desiredDirY=" << desiredAimDirY << ", incomingCamFwdY=" << incomingCamFwdY << ")";
        bf1vr::Log(oss.str());
    } else if (g_pitchPolarityConfirmedSimPtr != aimingSimPtr &&
               std::fabs(desiredAimDirY) >= 0.18f &&
               std::fabs(incomingCamFwdY) >= 0.10f &&
               (desiredAimDirY * incomingCamFwdY) > 0.03f)
    {
        g_pitchPolarityConfirmedSimPtr = aimingSimPtr;
        std::ostringstream oss;
        oss << "[WeaponBridge] Confirmed AimAssist pitch polarity: invPitch="
            << (g_aimCalibClient.invertPitch ? 1 : 0)
            << std::fixed << std::setprecision(3)
            << " (desiredDirY=" << desiredAimDirY << ", incomingCamFwdY=" << incomingCamFwdY << ")";
        bf1vr::Log(oss.str());
    }
}

// =============================================================================
// Wave 2: Post-Ant 1P 骨骼自发现 + 1P 躯干领口隐藏 + 6DoF 武器子树 + 解析双骨手臂 IK
// =============================================================================
struct alignas(16) FbQuatTransform {
    DirectX::XMFLOAT4 transAndScale{ 0.0f, 0.0f, 0.0f, 1.0f }; // +0x00 (xyz=pos, w=scale)
    DirectX::XMFLOAT4 rotation{ 0.0f, 0.0f, 0.0f, 1.0f };      // +0x10 (xyzw unit quat)
};
static_assert(sizeof(FbQuatTransform) == 0x20, "FbQuatTransform must be 32 bytes");

enum BoneRoleKind : uint8_t {
    kRoleOther           = 0,
    kRoleTorsoHide       = 1,
    kRoleLeftArm         = 2,
    kRoleLeftHandChild   = 3,
    kRoleRightArm        = 4,
    kRoleRightHandChild  = 5,
    kRoleWeaponSubtree   = 6,
    kRoleLeftUpperTwist  = 7,
    kRoleLeftForeTwist   = 8,
    kRoleRightUpperTwist = 9,
    kRoleRightForeTwist  = 10,
};

enum class BoneArrayFormat : uint8_t {
    None            = 0,
    WorldQuat32     = 1, // WQ32: QuatTransform[N] 世界空间
    WorldLinear64   = 2, // WL64: LinearTransform[N] 世界空间（容忍零缩放 1P 隐藏骨）
    FgQuat32        = 3, // FQ32: QuatTransform[N] fgOrigin 相对拼接空间 (pos_world = pos_fg + fgOrigin)
    FgLinear64      = 4, // FL64: LinearTransform[N] fgOrigin 相对拼接空间
    WorldSkin64     = 5, // WS64: LinearTransform[N] 世界空间预乘蒙皮矩阵 (InvModelPose[i] * BoneWorld[i])
    FgSkin64        = 6, // FS64: LinearTransform[N] fgOrigin 预乘蒙皮矩阵 (InvModelPose[i] * BoneFg[i])
    ChunkOriginQuat32 = 7, // CQ32: QuatTransform[159] 精度重中心块原点空间 (bone[0]=originChunk, worldPos(i)=bone[0].xyz + bone[i].xyz)
};

const char* BoneFormatTag(BoneArrayFormat fmt) noexcept {
    switch (fmt) {
    case BoneArrayFormat::WorldQuat32:       return "WQ32";
    case BoneArrayFormat::WorldLinear64:     return "WL64";
    case BoneArrayFormat::FgQuat32:          return "FQ32";
    case BoneArrayFormat::FgLinear64:        return "FL64";
    case BoneArrayFormat::WorldSkin64:       return "WS64";
    case BoneArrayFormat::FgSkin64:          return "FS64";
    case BoneArrayFormat::ChunkOriginQuat32: return "CQ32";
    default:                                 return "NONE";
    }
}

bool IsLinear64Format(BoneArrayFormat fmt) noexcept {
    return fmt == BoneArrayFormat::WorldLinear64 ||
           fmt == BoneArrayFormat::FgLinear64 ||
           fmt == BoneArrayFormat::WorldSkin64 ||
           fmt == BoneArrayFormat::FgSkin64;
}

bool IsFgOriginFormat(BoneArrayFormat fmt) noexcept {
    return fmt == BoneArrayFormat::FgQuat32 ||
           fmt == BoneArrayFormat::FgLinear64 ||
           fmt == BoneArrayFormat::FgSkin64;
}

bool IsSkinningFormat(BoneArrayFormat fmt) noexcept {
    return fmt == BoneArrayFormat::WorldSkin64 ||
           fmt == BoneArrayFormat::FgSkin64;
}

bool IsChunkOriginFormat(BoneArrayFormat fmt) noexcept {
    return fmt == BoneArrayFormat::ChunkOriginQuat32;
}

struct BoundBoneSlot {
    uintptr_t ptrSlotAddr = 0;  // 指向组件内部保存骨数组指针的字段地址（自动跟随双缓冲 m_Slot 翻转）
    BoneArrayFormat format = BoneArrayFormat::None;
    const char* sourceTag = "";
    size_t fieldOff = 0;
    size_t subFieldOff = 0;
    bool isStandaloneWeaponRig = false;
    uint32_t lastNBones = 0;
};

constexpr size_t kMaxSkeletonBones = 320;
constexpr size_t kMaxBoundBoneSlots = 16;
constexpr size_t kMaxRejectedBoneCandidates = 12;

struct RejectedBoneCandidate {
    const char* sourceTag = "";
    size_t off = 0;
    size_t subOff = 0;
    uintptr_t arrPtr = 0;
    bool isLinear64 = false;
    DirectX::XMFLOAT3 b0{};
    DirectX::XMFLOAT3 b4{};
    DirectX::XMFLOAT3 b8{};
    DirectX::XMFLOAT3 b15{};
};

struct alignas(16) SkeletonModelPoseData {
    uintptr_t skeletonAssetPtr = 0;
    uint32_t boneCount = 0;
    bool valid = false;
    DirectX::XMFLOAT4X4 modelPose[kMaxSkeletonBones]{};
    DirectX::XMFLOAT4X4 invModelPose[kMaxSkeletonBones]{};
};

struct Live1pSkeletonBinding {
    uintptr_t soldierPtr = 0;
    uintptr_t ant1EntityPtr = 0;
    uintptr_t ant1Sub180Ptr = 0;
    uintptr_t ant1AnchorPtr = 0;
    uintptr_t ragdollCompPtr = 0;
    uintptr_t boneCollisionPtr = 0;
    uintptr_t soldierBodyPtr = 0;
    uintptr_t weaponAntPtr = 0;
    uintptr_t activeWeaponPtr = 0;
    uintptr_t skeletonAssetPtr = 0;
    uintptr_t weaponSkeletonAssetPtr = 0;
    uintptr_t skelHierarchyArr = 0;  // SkeletonAsset +0x28 (静态 .ebx 严禁写入)
    uintptr_t skelLocalPoseArr = 0;  // SkeletonAsset +0x30 (静态 .ebx Bind-Pose 严禁写入)
    uintptr_t skelModelPoseArr = 0;  // SkeletonAsset +0x38 (静态 .ebx Bind-Pose 严禁写入)
    bool      hasModelPose = false;
    std::array<BoundBoneSlot, kMaxBoundBoneSlots> boundSlots{};
    uint32_t  boundSlotCount = 0;
    std::array<RejectedBoneCandidate, kMaxRejectedBoneCandidates> rejectedCandidates{};
    uint32_t  rejectedCandidateCount = 0;
    uint32_t  boneCount = 0;
    uint32_t  lastProbeTick = 0;

    int32_t idxHead = -1;
    int32_t idxNeck = -1;
    int32_t idxLeftShoulder = -1;
    int32_t idxLeftArm = -1;
    int32_t idxLeftForeArm = -1;
    int32_t idxLeftHand = -1;
    int32_t idxRightShoulder = -1;
    int32_t idxRightArm = -1;
    int32_t idxRightForeArm = -1;
    int32_t idxRightHand = -1;
    int32_t idxWeaponRoot = -1;
    int32_t idxIkLeftHand = -1;
    int32_t idxIkRightHand = -1;
    bool    is1p159Skeleton = false;
    bool    cq32Active = false;
    DirectX::XMFLOAT3 lastOriginChunk{ 0.0f, 0.0f, 0.0f };

    std::array<int32_t, kMaxSkeletonBones> parentIdx{};
    std::array<uint8_t, kMaxSkeletonBones> boneRole{};
};

struct TickOrigBoneCacheEntry {
    uintptr_t arrPtr = 0;
    BoneArrayFormat fmt = BoneArrayFormat::None;
    uint32_t nBones = 0;
    DirectX::XMFLOAT3 originChunk{ 0.0f, 0.0f, 0.0f };
    bool hasWrittenFingerprint = false;
    bool wasFull1pHidden = false;
    uint32_t sentinelCount = 0;
    int32_t sentinelIdx[3]{ -1, -1, -1 };
    size_t writtenElemSize = 0;
    uint8_t writtenRawBytes[3][64]{};
    FbQuatTransform origBones[kMaxSkeletonBones]{};
};

struct alignas(16) BoneOverrideScratch {
    FbQuatTransform origBones[kMaxSkeletonBones]{};
    FbQuatTransform outBones[kMaxSkeletonBones]{};
    DirectX::XMFLOAT4X4 rawMats[kMaxSkeletonBones]{};
    bool dirty[kMaxSkeletonBones]{};
    TickOrigBoneCacheEntry tickCache[kMaxBoundBoneSlots]{};
};

struct LiveForegripSnapshot {
    uintptr_t soldierPtr = 0;
    DirectX::XMFLOAT3 pos{ 0.0f, 0.0f, 0.0f };
    bool valid = false;
};

std::mutex                             g_skelMutex;
Live1pSkeletonBinding                  g_skelBinding{};
std::unique_ptr<BoneOverrideScratch>   g_boneScratch;
std::unique_ptr<SkeletonModelPoseData> g_modelPoseData;
uintptr_t                            g_loggedFirstOverrideSoldier = 0;
std::atomic<uint64_t> g_skeletonHookTicks{ 0 };
std::atomic<uint64_t> g_skin48WriteTicks{ 0 };
std::atomic<bool>     g_torsoHiddenActive{ false };
std::atomic<bool>     g_armIkActive{ false };
std::atomic<bool>     g_weaponBoneOverrideActive{ false };
std::atomic<bool>     g_hideAll1pForCurrentRenderPass{ false };
std::atomic<uint32_t> g_boneTeleSeq{ 0 };
BoneTelemetrySnapshot g_boneTeleData{};
std::atomic<uint32_t> g_liveForegripSeq{ 0 };
LiveForegripSnapshot  g_liveForegripData{};

void PublishLiveForegrip(uintptr_t soldierPtr, const DirectX::XMFLOAT3& pos) noexcept {
    LiveForegripSnapshot snap{};
    snap.soldierPtr = soldierPtr;
    snap.pos = pos;
    snap.valid = (soldierPtr != 0 && std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z));
    const uint32_t s = g_liveForegripSeq.load(std::memory_order_relaxed);
    g_liveForegripSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_liveForegripData = snap;
    std::atomic_thread_fence(std::memory_order_release);
    g_liveForegripSeq.store(s + 2, std::memory_order_release);
}

void ClearLiveForegrip() noexcept {
    PublishLiveForegrip(0, DirectX::XMFLOAT3(0.0f, 0.0f, 0.0f));
}

bool TryReadLiveForegrip(LiveForegripSnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_liveForegripSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const LiveForegripSnapshot tmp = g_liveForegripData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_liveForegripSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

void PublishBoneTelemetry(const BoneTelemetrySnapshot& tele) noexcept {
    const uint32_t s = g_boneTeleSeq.load(std::memory_order_relaxed);
    g_boneTeleSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_boneTeleData = tele;
    std::atomic_thread_fence(std::memory_order_release);
    g_boneTeleSeq.store(s + 2, std::memory_order_release);
}

bool TryReadBoneTelemetry(BoneTelemetrySnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_boneTeleSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const BoneTelemetrySnapshot tmp = g_boneTeleData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_boneTeleSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

bool ReadAsciiBoneName(uintptr_t cstrAddr, char* outBuf, size_t maxLen) noexcept {
    if (!IsValidUserPtr(cstrAddr) || !outBuf || maxLen < 2) return false;
    if (!SafeReadMem(cstrAddr, outBuf, maxLen - 1)) return false;
    outBuf[maxLen - 1] = '\0';
    size_t len = 0;
    while (len < maxLen - 1 && outBuf[len] != '\0') {
        const unsigned char c = static_cast<unsigned char>(outBuf[len]);
        if (c < 32 || c >= 127) return false;
        ++len;
    }
    return len >= 2;
}

bool ContainsAsciiInsensitive(const char* hay, const char* needle) noexcept {
    if (!hay || !needle || !*needle) return false;
    const size_t nlen = std::strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t k = 0;
        while (k < nlen && p[k]) {
            char a = p[k];
            char b = needle[k];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + ('a' - 'A'));
            if (a != b) break;
            ++k;
        }
        if (k == nlen) return true;
    }
    return false;
}

bool IsUnitQuat(const DirectX::XMFLOAT4& q) noexcept {
    if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w)) return false;
    const float n2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    return (n2 >= 0.90f && n2 <= 1.10f);
}

bool EndsWithAscii(const std::string& s, const char* suffix) noexcept {
    if (!suffix) return false;
    const size_t slen = std::strlen(suffix);
    return s.size() >= slen && (s.compare(s.size() - slen, slen, suffix) == 0);
}

// 严禁向任何静态 .ebx Asset / Data / Blueprint 对象或 SkeletonAsset Bind-Pose 写入！
bool IsFrostbiteImmutableAssetOrData(uintptr_t objPtr, const Live1pSkeletonBinding& bind) {
    if (!IsValidUserPtr(objPtr) || (objPtr & 0x7) != 0) return false;
    if (bind.skeletonAssetPtr != 0 && objPtr == bind.skeletonAssetPtr) return true;
    std::string typeName;
    if (FrostbiteTypeProbe::ReadObjectTypeName(objPtr, typeName) && !typeName.empty()) {
        if (EndsWithAscii(typeName, "Asset") ||
            EndsWithAscii(typeName, "Data") ||
            EndsWithAscii(typeName, "Blueprint"))
        {
            return true;
        }
    }
    return false;
}

bool IsProtectedStaticBindPoseArr(uintptr_t arrPtr, const Live1pSkeletonBinding& bind) noexcept {
    if (!arrPtr) return true;
    if (bind.skelHierarchyArr != 0 && arrPtr == bind.skelHierarchyArr) return true;
    if (bind.skelLocalPoseArr != 0 && arrPtr == bind.skelLocalPoseArr) return true;
    if (bind.skelModelPoseArr != 0 && arrPtr == bind.skelModelPoseArr) return true;
    return false;
}

struct BoneClassifyDiag {
    bool looksLikeBoneArray = false;
    bool isLinear64 = false;
    DirectX::XMFLOAT3 b0{};
    DirectX::XMFLOAT3 b4{};
    DirectX::XMFLOAT3 b8{};
    DirectX::XMFLOAT3 b15{};
};

// Wave 3: 校验 fgOrigin 相对拼接骨骼空间 (pos_world = pos_fg + fgOrigin)，100% 排除父相对 m_localTransforms！
bool ValidateFgSpaceBones(
    const DirectX::XMFLOAT3* pos,
    const bool* validPos,
    uint32_t count,
    const DirectX::XMFLOAT3& hmdPosF,
    const DirectX::XMFLOAT3& fgOriginF,
    bool hasFgOrigin,
    const Live1pSkeletonBinding& bind) noexcept
{
    uint32_t fgMidRange = 0;
    uint32_t nearHmdViaFg = 0;
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f, minZ = 1e9f, maxZ = -1e9f;
    const uint32_t upper = (bind.boneCount >= 16u && bind.boneCount < count) ? bind.boneCount : count;

    for (uint32_t i = 5; i < upper; ++i) {
        if (!validPos[i]) continue;
        const float px = pos[i].x, py = pos[i].y, pz = pos[i].z;
        const float r = std::sqrt(px * px + py * py + pz * pz);
        if (r > 0.35f && r < 2.50f) {
            ++fgMidRange;
        }
        if (r < 3.0f) {
            minX = (std::min)(minX, px); maxX = (std::max)(maxX, px);
            minY = (std::min)(minY, py); maxY = (std::max)(maxY, py);
            minZ = (std::min)(minZ, pz); maxZ = (std::max)(maxZ, pz);
        }
        if (hasFgOrigin) {
            const float wx = px + fgOriginF.x - hmdPosF.x;
            const float wy = py + fgOriginF.y - hmdPosF.y;
            const float wz = pz + fgOriginF.z - hmdPosF.z;
            if (wx * wx + wy * wy + wz * wz <= 3.0f * 3.0f) {
                ++nearHmdViaFg;
            }
        }
    }

    if (fgMidRange < 10u) return false;
    if (hasFgOrigin && nearHmdViaFg < 10u) return false;
    if ((maxX - minX) + (maxY - minY) + (maxZ - minZ) <= 0.20f) return false;

    // 使用 bind.parentIdx 校验父子骨骼拼接距离 (< 0.85m)
    if (bind.boneCount >= 32u) {
        uint32_t pcTotal = 0, pcClose = 0;
        for (uint32_t i = 5; i < upper; ++i) {
            if (!validPos[i]) continue;
            const int32_t p = bind.parentIdx[i];
            if (p >= 5 && p < static_cast<int32_t>(i) && validPos[p]) {
                ++pcTotal;
                const float dx = pos[i].x - pos[p].x;
                const float dy = pos[i].y - pos[p].y;
                const float dz = pos[i].z - pos[p].z;
                if (dx * dx + dy * dy + dz * dz < 0.85f * 0.85f) {
                    ++pcClose;
                }
            }
        }
        if (pcTotal >= 4u && pcClose * 4u < pcTotal * 3u) return false;
    }

    // 手指骨 (17..30) 必须紧邻 LeftHand (16) (< 0.28m)，100% 排除父相对局部骨骼！
    const int32_t lhIdx = (bind.idxLeftHand >= 0 && bind.idxLeftHand < static_cast<int32_t>(upper))
        ? bind.idxLeftHand : 16;
    if (lhIdx >= 0 && lhIdx < static_cast<int32_t>(upper) && validPos[lhIdx]) {
        uint32_t fTotal = 0, fNear = 0;
        for (uint32_t i = 17; i <= 30 && i < upper; ++i) {
            if (!validPos[i]) continue;
            ++fTotal;
            const float dx = pos[i].x - pos[lhIdx].x;
            const float dy = pos[i].y - pos[lhIdx].y;
            const float dz = pos[i].z - pos[lhIdx].z;
            if (dx * dx + dy * dy + dz * dz < 0.28f * 0.28f) {
                ++fNear;
            }
        }
        if (fTotal >= 4u && fNear < 6u && fNear * 4u < fTotal * 3u) return false;
    }

    return true;
}

// Wave 3: 六格式 1P 骨骼/蒙皮数组分类器（采样前 48 根骨）：
//   1) WQ32 / WL64: 世界空间（容忍零缩放 1P 隐藏骨）；
//   2) FQ32 / FL64: fgOrigin 相对拼接空间（严审父子距 <0.85m 与手指距 LeftHand <0.28m，零误判局部骨）；
//   3) WS64 / FS64: 预乘蒙皮矩阵 (ModelPose[i] * Cand[i] 重建验证)。
BoneArrayFormat ClassifyBoneArray(
    uintptr_t arrPtr,
    const DirectX::XMFLOAT3& hmdPosF,
    const DirectX::XMFLOAT3& fgOriginF,
    bool hasFgOrigin,
    const Live1pSkeletonBinding& bind,
    const SkeletonModelPoseData* modelPose,
    BoneClassifyDiag* outDiag = nullptr) noexcept
{
    using namespace DirectX;
    if (outDiag) *outDiag = BoneClassifyDiag{};
    constexpr uint32_t kN = 48;
    if (!IsSafeHeapWriteTarget(arrPtr, kN * sizeof(FbQuatTransform)) || (arrPtr & 0xF) != 0) {
        return BoneArrayFormat::None;
    }

    // 1. 尝试 32 字节 QuatTransform[48] (WQ32 / FQ32)
    {
        FbQuatTransform tmp[kN]{};
        if (SafeReadMem(arrPtr, tmp, sizeof(tmp))) {
            uint32_t unitQ = 0, nearWorld = 0, nonZeroPos = 0;
            XMFLOAT3 pos[kN]{};
            bool validPos[kN]{};
            float wMinX = 1e9f, wMaxX = -1e9f, wMinY = 1e9f, wMaxY = -1e9f, wMinZ = 1e9f, wMaxZ = -1e9f;
            for (uint32_t i = 0; i < kN; ++i) {
                if (!IsUnitQuat(tmp[i].rotation)) continue;
                const auto& p = tmp[i].transAndScale;
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
                if (std::isfinite(p.w) && (p.w < -0.05f || p.w > 4.0f)) continue;
                ++unitQ;
                pos[i] = XMFLOAT3(p.x, p.y, p.z);
                const bool isNonZeroScale = (!std::isfinite(p.w) || p.w > 0.01f);
                validPos[i] = isNonZeroScale;
                if (std::fabs(p.x) + std::fabs(p.y) + std::fabs(p.z) > 1e-3f) ++nonZeroPos;

                const float dx = p.x - hmdPosF.x;
                const float dy = p.y - hmdPosF.y;
                const float dz = p.z - hmdPosF.z;
                if (isNonZeroScale && dx * dx + dy * dy + dz * dz <= 2.8f * 2.8f) {
                    ++nearWorld;
                    wMinX = (std::min)(wMinX, p.x); wMaxX = (std::max)(wMaxX, p.x);
                    wMinY = (std::min)(wMinY, p.y); wMaxY = (std::max)(wMaxY, p.y);
                    wMinZ = (std::min)(wMinZ, p.z); wMaxZ = (std::max)(wMaxZ, p.z);
                }
            }
            if (unitQ >= 38 && nonZeroPos >= 10) {
                if (nearWorld >= 12 && ((wMaxX - wMinX) + (wMaxY - wMinY) + (wMaxZ - wMinZ)) > 0.20f) {
                    return BoneArrayFormat::WorldQuat32;
                }
                if (hasFgOrigin && ValidateFgSpaceBones(pos, validPos, kN, hmdPosF, fgOriginF, hasFgOrigin, bind)) {
                    return BoneArrayFormat::FgQuat32;
                }
            }
            if (outDiag && unitQ >= 30 && nonZeroPos >= 4) {
                outDiag->looksLikeBoneArray = true;
                outDiag->isLinear64 = false;
                outDiag->b0  = XMFLOAT3(tmp[0].transAndScale.x,  tmp[0].transAndScale.y,  tmp[0].transAndScale.z);
                outDiag->b4  = XMFLOAT3(tmp[4].transAndScale.x,  tmp[4].transAndScale.y,  tmp[4].transAndScale.z);
                outDiag->b8  = XMFLOAT3(tmp[8].transAndScale.x,  tmp[8].transAndScale.y,  tmp[8].transAndScale.z);
                outDiag->b15 = XMFLOAT3(tmp[15].transAndScale.x, tmp[15].transAndScale.y, tmp[15].transAndScale.z);
            }
        }
    }

    // 2. 尝试 64 字节 LinearTransform[48] (WL64 / FL64 / WS64 / FS64，容忍零缩放隐藏骨！)
    if (IsSafeHeapWriteTarget(arrPtr, kN * sizeof(XMFLOAT4X4))) {
        XMFLOAT4X4 mats[kN]{};
        if (SafeReadMem(arrPtr, mats, sizeof(mats))) {
            uint32_t validMat = 0, orthoCount = 0, nearWorld = 0, nonZeroPos = 0;
            XMFLOAT3 pos[kN]{};
            bool validPos[kN]{};
            float wMinX = 1e9f, wMaxX = -1e9f, wMinY = 1e9f, wMaxY = -1e9f, wMinZ = 1e9f, wMaxZ = -1e9f;
            for (uint32_t i = 0; i < kN; ++i) {
                bool isZero = false;
                if (!IsOrthonormalOrZeroScale3x3(mats[i], isZero)) continue;
                ++validMat;
                const float px = mats[i]._41, py = mats[i]._42, pz = mats[i]._43;
                pos[i] = XMFLOAT3(px, py, pz);
                if (std::fabs(px) + std::fabs(py) + std::fabs(pz) > 1e-3f) ++nonZeroPos;
                if (!isZero) {
                    ++orthoCount;
                    validPos[i] = true;
                    const float dx = px - hmdPosF.x, dy = py - hmdPosF.y, dz = pz - hmdPosF.z;
                    if (dx * dx + dy * dy + dz * dz <= 2.8f * 2.8f) {
                        ++nearWorld;
                        wMinX = (std::min)(wMinX, px); wMaxX = (std::max)(wMaxX, px);
                        wMinY = (std::min)(wMinY, py); wMaxY = (std::max)(wMaxY, py);
                        wMinZ = (std::min)(wMinZ, pz); wMaxZ = (std::max)(wMaxZ, pz);
                    }
                }
            }
            if (validMat >= 38 && orthoCount >= 12) {
                if (nearWorld >= 12 && ((wMaxX - wMinX) + (wMaxY - wMinY) + (wMaxZ - wMinZ)) > 0.20f) {
                    return BoneArrayFormat::WorldLinear64;
                }
                if (hasFgOrigin && ValidateFgSpaceBones(pos, validPos, kN, hmdPosF, fgOriginF, hasFgOrigin, bind)) {
                    return BoneArrayFormat::FgLinear64;
                }

                // 3. 尝试用 SkeletonAsset::ModelPose 重建预乘蒙皮矩阵: Recon[i] = ModelPose[i] * CandMat[i]
                if (modelPose && modelPose->valid && modelPose->boneCount >= kN) {
                    XMFLOAT3 reconPos[kN]{};
                    bool reconValid[kN]{};
                    uint32_t rNearWorld = 0;
                    float rMinX = 1e9f, rMaxX = -1e9f, rMinY = 1e9f, rMaxY = -1e9f, rMinZ = 1e9f, rMaxZ = -1e9f;
                    for (uint32_t i = 0; i < kN; ++i) {
                        if (!validPos[i]) continue;
                        const XMMATRIX recon = XMMatrixMultiply(
                            LoadAffineLinearTransform(modelPose->modelPose[i]),
                            LoadAffineLinearTransform(mats[i]));
                        XMFLOAT3 rp{};
                        XMStoreFloat3(&rp, recon.r[3]);
                        if (!std::isfinite(rp.x) || !std::isfinite(rp.y) || !std::isfinite(rp.z)) continue;
                        reconPos[i] = rp;
                        reconValid[i] = true;
                        const float dx = rp.x - hmdPosF.x, dy = rp.y - hmdPosF.y, dz = rp.z - hmdPosF.z;
                        if (dx * dx + dy * dy + dz * dz <= 2.8f * 2.8f) {
                            ++rNearWorld;
                            rMinX = (std::min)(rMinX, rp.x); rMaxX = (std::max)(rMaxX, rp.x);
                            rMinY = (std::min)(rMinY, rp.y); rMaxY = (std::max)(rMaxY, rp.y);
                            rMinZ = (std::min)(rMinZ, rp.z); rMaxZ = (std::max)(rMaxZ, rp.z);
                        }
                    }
                    if (rNearWorld >= 12 && ((rMaxX - rMinX) + (rMaxY - rMinY) + (rMaxZ - rMinZ)) > 0.20f) {
                        return BoneArrayFormat::WorldSkin64;
                    }
                    if (hasFgOrigin && ValidateFgSpaceBones(reconPos, reconValid, kN, hmdPosF, fgOriginF, hasFgOrigin, bind)) {
                        return BoneArrayFormat::FgSkin64;
                    }
                }
            }
            if (outDiag && !outDiag->looksLikeBoneArray && validMat >= 30 && nonZeroPos >= 4) {
                outDiag->looksLikeBoneArray = true;
                outDiag->isLinear64 = true;
                outDiag->b0  = XMFLOAT3(mats[0]._41,  mats[0]._42,  mats[0]._43);
                outDiag->b4  = XMFLOAT3(mats[4]._41,  mats[4]._42,  mats[4]._43);
                outDiag->b8  = XMFLOAT3(mats[8]._41,  mats[8]._42,  mats[8]._43);
                outDiag->b15 = XMFLOAT3(mats[15]._41, mats[15]._42, mats[15]._43);
            }
        }
    }

    return BoneArrayFormat::None;
}

// 独立武器骨架分类器 (ActiveWep / WepAnt 专属，支持 8..64 根骨的 World / fgOrigin 武器刚体骨架)
BoneArrayFormat ClassifyStandaloneWeaponBoneArray(
    uintptr_t arrPtr,
    const DirectX::XMFLOAT3& hmdPosF,
    const DirectX::XMFLOAT3& fgOriginF,
    bool hasFgOrigin) noexcept
{
    using namespace DirectX;
    constexpr uint32_t kMinWepBones = 8;
    constexpr uint32_t kProbeWep = 16;
    if (!IsSafeHeapWriteTarget(arrPtr, kMinWepBones * sizeof(FbQuatTransform)) || (arrPtr & 0xF) != 0) {
        return BoneArrayFormat::None;
    }

    // 1. Quat32
    {
        FbQuatTransform tmp[kProbeWep]{};
        uint32_t validW = 0, validF = 0, orthoW = 0, orthoF = 0;
        float wMinX = 1e9f, wMaxX = -1e9f, wMinY = 1e9f, wMaxY = -1e9f, wMinZ = 1e9f, wMaxZ = -1e9f;
        float fMinX = 1e9f, fMaxX = -1e9f, fMinY = 1e9f, fMaxY = -1e9f, fMinZ = 1e9f, fMaxZ = -1e9f;
        for (uint32_t i = 0; i < kProbeWep; ++i) {
            if (!IsSafeHeapWriteTarget(arrPtr + i * sizeof(FbQuatTransform), sizeof(FbQuatTransform))) break;
            if (!SafeReadMem(arrPtr + i * sizeof(FbQuatTransform), &tmp[i], sizeof(FbQuatTransform))) break;
            if (!IsUnitQuat(tmp[i].rotation)) break;
            const auto& p = tmp[i].transAndScale;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) break;
            if (std::isfinite(p.w) && (p.w < -0.05f || p.w > 4.0f)) break;
            const float dx = p.x - hmdPosF.x, dy = p.y - hmdPosF.y, dz = p.z - hmdPosF.z;
            if (dx * dx + dy * dy + dz * dz <= 2.4f * 2.4f) {
                ++validW;
                if (!std::isfinite(p.w) || p.w > 0.01f) ++orthoW;
                wMinX = (std::min)(wMinX, p.x); wMaxX = (std::max)(wMaxX, p.x);
                wMinY = (std::min)(wMinY, p.y); wMaxY = (std::max)(wMaxY, p.y);
                wMinZ = (std::min)(wMinZ, p.z); wMaxZ = (std::max)(wMaxZ, p.z);
            }
            if (hasFgOrigin) {
                const float fx = p.x + fgOriginF.x - hmdPosF.x;
                const float fy = p.y + fgOriginF.y - hmdPosF.y;
                const float fz = p.z + fgOriginF.z - hmdPosF.z;
                if (fx * fx + fy * fy + fz * fz <= 2.4f * 2.4f && (p.x * p.x + p.y * p.y + p.z * p.z) > 0.01f) {
                    ++validF;
                    if (!std::isfinite(p.w) || p.w > 0.01f) ++orthoF;
                    fMinX = (std::min)(fMinX, p.x); fMaxX = (std::max)(fMaxX, p.x);
                    fMinY = (std::min)(fMinY, p.y); fMaxY = (std::max)(fMaxY, p.y);
                    fMinZ = (std::min)(fMinZ, p.z); fMaxZ = (std::max)(fMaxZ, p.z);
                }
            }
        }
        const float wSpan = (wMaxX - wMinX) + (wMaxY - wMinY) + (wMaxZ - wMinZ);
        if (validW >= kMinWepBones && orthoW >= 6 && wSpan > 0.04f && wSpan < 2.5f) {
            return BoneArrayFormat::WorldQuat32;
        }
        const float fSpan = (fMaxX - fMinX) + (fMaxY - fMinY) + (fMaxZ - fMinZ);
        if (hasFgOrigin && validF >= kMinWepBones && orthoF >= 6 && fSpan > 0.04f && fSpan < 2.5f) {
            return BoneArrayFormat::FgQuat32;
        }
    }

    // 2. Linear64
    if (IsSafeHeapWriteTarget(arrPtr, kMinWepBones * sizeof(XMFLOAT4X4))) {
        XMFLOAT4X4 m{};
        uint32_t validW = 0, validF = 0, orthoW = 0, orthoF = 0;
        float wMinX = 1e9f, wMaxX = -1e9f, wMinY = 1e9f, wMaxY = -1e9f, wMinZ = 1e9f, wMaxZ = -1e9f;
        float fMinX = 1e9f, fMaxX = -1e9f, fMinY = 1e9f, fMaxY = -1e9f, fMinZ = 1e9f, fMaxZ = -1e9f;
        for (uint32_t i = 0; i < kProbeWep; ++i) {
            if (!IsSafeHeapWriteTarget(arrPtr + i * sizeof(XMFLOAT4X4), sizeof(XMFLOAT4X4))) break;
            if (!SafeReadMem(arrPtr + i * sizeof(XMFLOAT4X4), &m, sizeof(m))) break;
            bool isZero = false;
            if (!IsOrthonormalOrZeroScale3x3(m, isZero)) break;
            const float px = m._41, py = m._42, pz = m._43;
            const float dx = px - hmdPosF.x, dy = py - hmdPosF.y, dz = pz - hmdPosF.z;
            if (isZero || dx * dx + dy * dy + dz * dz <= 2.4f * 2.4f) {
                ++validW;
                if (!isZero) {
                    ++orthoW;
                    wMinX = (std::min)(wMinX, px); wMaxX = (std::max)(wMaxX, px);
                    wMinY = (std::min)(wMinY, py); wMaxY = (std::max)(wMaxY, py);
                    wMinZ = (std::min)(wMinZ, pz); wMaxZ = (std::max)(wMaxZ, pz);
                }
            }
            if (hasFgOrigin) {
                const float fx = px + fgOriginF.x - hmdPosF.x;
                const float fy = py + fgOriginF.y - hmdPosF.y;
                const float fz = pz + fgOriginF.z - hmdPosF.z;
                if (isZero || (fx * fx + fy * fy + fz * fz <= 2.4f * 2.4f && (px * px + py * py + pz * pz) > 0.01f)) {
                    ++validF;
                    if (!isZero) {
                        ++orthoF;
                        fMinX = (std::min)(fMinX, px); fMaxX = (std::max)(fMaxX, px);
                        fMinY = (std::min)(fMinY, py); fMaxY = (std::max)(fMaxY, py);
                        fMinZ = (std::min)(fMinZ, pz); fMaxZ = (std::max)(fMaxZ, pz);
                    }
                }
            }
        }
        const float wSpan = (wMaxX - wMinX) + (wMaxY - wMinY) + (wMaxZ - wMinZ);
        if (validW >= kMinWepBones && orthoW >= 6 && wSpan > 0.04f && wSpan < 2.5f) {
            return BoneArrayFormat::WorldLinear64;
        }
        const float fSpan = (fMaxX - fMinX) + (fMaxY - fMinY) + (fMaxZ - fMinZ);
        if (hasFgOrigin && validF >= kMinWepBones && orthoF >= 6 && fSpan > 0.04f && fSpan < 2.5f) {
            return BoneArrayFormat::FgLinear64;
        }
    }

    return BoneArrayFormat::None;
}

// Wave 3.1: 100% 实锤校验 1P 精度重中心块原点空间 QuatTransform[N] (CQ32):
//   - bone[0] (Reference) = 整数对齐的世界块原点 originChunk (如 -83, 97, -647)
//   - i = 1..expectedBones-1: worldPos(i) = originChunk + raw[i].transAndScale.xyz
bool ValidateChunkOriginQuat32(
    uintptr_t arrPtr,
    uint32_t expectedBones,
    const DirectX::XMFLOAT3& hmdPosF,
    DirectX::XMFLOAT3* outOriginChunk = nullptr) noexcept
{
    using namespace DirectX;
    if (expectedBones < 32u || expectedBones > kMaxSkeletonBones) return false;
    if ((arrPtr & 0xF) != 0 || !IsSafeHeapWriteTarget(arrPtr, static_cast<size_t>(expectedBones) * sizeof(FbQuatTransform))) {
        return false;
    }

    FbQuatTransform bone0{};
    if (!SafeReadMem(arrPtr, &bone0, sizeof(bone0))) return false;
    if (!IsUnitQuat(bone0.rotation)) return false;
    const XMFLOAT3 originChunk(bone0.transAndScale.x, bone0.transAndScale.y, bone0.transAndScale.z);
    if (!std::isfinite(originChunk.x) || !std::isfinite(originChunk.y) || !std::isfinite(originChunk.z) ||
        std::fabs(originChunk.x) > 1.0e6f || std::fabs(originChunk.y) > 1.0e6f || std::fabs(originChunk.z) > 1.0e6f)
    {
        return false;
    }

    uint32_t validCount = 0;
    uint32_t nonZeroCount = 0;
    uint32_t nearHmd = 0;
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f, minZ = 1e9f, maxZ = -1e9f;

    FbQuatTransform chunkBuf[64]{};
    for (uint32_t base = 1; base < expectedBones; base += 64) {
        const uint32_t batch = (std::min)(64u, expectedBones - base);
        if (!SafeReadMem(arrPtr + static_cast<size_t>(base) * sizeof(FbQuatTransform),
                         chunkBuf, static_cast<size_t>(batch) * sizeof(FbQuatTransform)))
        {
            return false;
        }
        for (uint32_t j = 0; j < batch; ++j) {
            const FbQuatTransform& qt = chunkBuf[j];
            const auto& p = qt.transAndScale;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
            if (std::isfinite(p.w) && (p.w < -0.05f || p.w > 4.0f)) continue;
            const bool isZeroScale = (std::isfinite(p.w) && FrostbiteWeaponBridge::IsNativeZeroScaleBone(p.w));
            if (!isZeroScale && !IsUnitQuat(qt.rotation)) continue;
            ++validCount;
            if (isZeroScale) continue;

            const float wx = originChunk.x + p.x;
            const float wy = originChunk.y + p.y;
            const float wz = originChunk.z + p.z;
            ++nonZeroCount;
            const float dx = wx - hmdPosF.x;
            const float dy = wy - hmdPosF.y;
            const float dz = wz - hmdPosF.z;
            if (dx * dx + dy * dy + dz * dz <= 3.5f * 3.5f) {
                ++nearHmd;
                minX = (std::min)(minX, wx); maxX = (std::max)(maxX, wx);
                minY = (std::min)(minY, wy); maxY = (std::max)(maxY, wy);
                minZ = (std::min)(minZ, wz); maxZ = (std::max)(maxZ, wz);
            }
        }
    }

    const uint32_t bodyCount = expectedBones - 1u;
    if (validCount * 10u < bodyCount * 9u) return false;
    if (nonZeroCount < 24u || nearHmd < 20u) return false;
    if ((maxX - minX) + (maxY - minY) + (maxZ - minZ) <= 0.25f) return false;

    if (outOriginChunk) *outOriginChunk = originChunk;
    return true;
}

// 逐槽动态测长防越界守卫（支持全部 7 种格式含 CQ32，且完整容忍零缩放 1P 隐藏骨，绝不在 k=27 过早中止！）
uint32_t MeasureContiguousBones(
    uintptr_t arrPtr,
    BoneArrayFormat fmt,
    const DirectX::XMFLOAT3& hmdPosF,
    const DirectX::XMFLOAT3& fgOriginF,
    bool hasFgOrigin,
    const SkeletonModelPoseData* modelPose,
    uint32_t maxBones) noexcept
{
    using namespace DirectX;
    if (!arrPtr || maxBones == 0 || fmt == BoneArrayFormat::None) return 0;
    const uint32_t limit = (std::min)(maxBones, static_cast<uint32_t>(kMaxSkeletonBones));
    constexpr float kMaxDistSq = 15.0f * 15.0f;

    const bool isFg = IsFgOriginFormat(fmt);
    const bool isSkin = IsSkinningFormat(fmt);
    const bool isChunk = IsChunkOriginFormat(fmt);
    if (isSkin && (!modelPose || !modelPose->valid)) return 0;

    if (isChunk) {
        if (!IsSafeHeapWriteTarget(arrPtr, sizeof(FbQuatTransform))) return 0;
        FbQuatTransform bone0{};
        if (!SafeReadMem(arrPtr, &bone0, sizeof(bone0)) || !IsUnitQuat(bone0.rotation)) return 0;
        const XMFLOAT3 originChunk(bone0.transAndScale.x, bone0.transAndScale.y, bone0.transAndScale.z);
        if (!std::isfinite(originChunk.x) || !std::isfinite(originChunk.y) || !std::isfinite(originChunk.z) ||
            std::fabs(originChunk.x) > 1.0e6f || std::fabs(originChunk.y) > 1.0e6f || std::fabs(originChunk.z) > 1.0e6f)
        {
            return 0;
        }
        // CQ32 块网格单元可达 32m..128m，且 AITrajectory(1)/WepRootOffset(6) 等辅助骨可停留在 chunk 原点 (0,0,0)；
        // 严禁按距 HMD 15m 截断，仅校验安全堆边界、有限局部偏移 (<=4096m)、合法缩放与非零缩放单位四元数！
        for (uint32_t k = 1; k < limit; ++k) {
            const uintptr_t elemAddr = arrPtr + static_cast<size_t>(k) * sizeof(FbQuatTransform);
            if (!IsSafeHeapWriteTarget(elemAddr, sizeof(FbQuatTransform))) return k;
            FbQuatTransform qt{};
            if (!SafeReadMem(elemAddr, &qt, sizeof(qt))) return k;
            const auto& p = qt.transAndScale;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                std::fabs(p.x) > 4096.0f || std::fabs(p.y) > 4096.0f || std::fabs(p.z) > 4096.0f)
            {
                return k;
            }
            if (std::isfinite(p.w) && (p.w < -0.05f || p.w > 4.0f)) return k;
            const bool isZeroScale = (std::isfinite(p.w) && FrostbiteWeaponBridge::IsNativeZeroScaleBone(p.w));
            if (!isZeroScale && !IsUnitQuat(qt.rotation)) return k;
        }
        return limit;
    }

    auto isValidPos = [&](float px, float py, float pz) noexcept -> bool {
        if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) return false;
        if (isFg) {
            if (std::fabs(px) < 3.5f && std::fabs(py) < 3.5f && std::fabs(pz) < 3.5f) return true;
            if (hasFgOrigin) {
                const float dx = px + fgOriginF.x - hmdPosF.x;
                const float dy = py + fgOriginF.y - hmdPosF.y;
                const float dz = pz + fgOriginF.z - hmdPosF.z;
                return (dx * dx + dy * dy + dz * dz <= kMaxDistSq);
            }
            return false;
        } else {
            if (std::fabs(px) < 1.0f && std::fabs(py) < 1.0f && std::fabs(pz) < 1.0f) return true;
            const float dx = px - hmdPosF.x;
            const float dy = py - hmdPosF.y;
            const float dz = pz - hmdPosF.z;
            return (dx * dx + dy * dy + dz * dz <= kMaxDistSq);
        }
    };

    if (IsLinear64Format(fmt)) {
        const uint32_t cap = isSkin ? (std::min)(limit, modelPose->boneCount) : limit;
        for (uint32_t k = 0; k < cap; ++k) {
            const uintptr_t elemAddr = arrPtr + static_cast<size_t>(k) * sizeof(XMFLOAT4X4);
            if (!IsSafeHeapWriteTarget(elemAddr, sizeof(XMFLOAT4X4))) return k;
            XMFLOAT4X4 m{};
            if (!SafeReadMem(elemAddr, &m, sizeof(m))) return k;
            bool isZero = false;
            if (!IsOrthonormalOrZeroScale3x3(m, isZero)) return k;
            if (isZero) continue; // 零缩放 1P 隐藏骨直接放行，继续测长至 310 骨！
            if (isSkin) {
                const XMMATRIX recon = XMMatrixMultiply(
                    LoadAffineLinearTransform(modelPose->modelPose[k]),
                    LoadAffineLinearTransform(m));
                XMFLOAT3 rp{};
                XMStoreFloat3(&rp, recon.r[3]);
                if (!isValidPos(rp.x, rp.y, rp.z)) return k;
            } else {
                if (!isValidPos(m._41, m._42, m._43)) return k;
            }
        }
        return cap;
    }

    // WorldQuat32 / FgQuat32
    for (uint32_t k = 0; k < limit; ++k) {
        const uintptr_t elemAddr = arrPtr + static_cast<size_t>(k) * sizeof(FbQuatTransform);
        if (!IsSafeHeapWriteTarget(elemAddr, sizeof(FbQuatTransform))) return k;
        FbQuatTransform qt{};
        if (!SafeReadMem(elemAddr, &qt, sizeof(qt))) return k;
        if (!IsUnitQuat(qt.rotation)) return k;
        const auto& p = qt.transAndScale;
        if (std::isfinite(p.w) && (p.w < -0.05f || p.w > 4.0f)) return k;
        if (std::isfinite(p.w) && p.w <= 0.01f) continue; // 零缩放隐藏骨放行
        if (!isValidPos(p.x, p.y, p.z)) return k;
    }
    return limit;
}

void TryRecordRejectedCandidate(
    Live1pSkeletonBinding& bind,
    const char* tag,
    size_t off,
    size_t subOff,
    uintptr_t arrPtr,
    const BoneClassifyDiag& diag) noexcept
{
    if (!diag.looksLikeBoneArray || !arrPtr || bind.rejectedCandidateCount >= kMaxRejectedBoneCandidates) return;
    if (IsProtectedStaticBindPoseArr(arrPtr, bind)) return;
    for (uint32_t i = 0; i < bind.rejectedCandidateCount; ++i) {
        if (bind.rejectedCandidates[i].arrPtr == arrPtr) return;
    }
    bind.rejectedCandidates[bind.rejectedCandidateCount++] = RejectedBoneCandidate{
        tag, off, subOff, arrPtr, diag.isLinear64, diag.b0, diag.b4, diag.b8, diag.b15
    };
}

void TryAppendBoundSlot(
    Live1pSkeletonBinding& bind,
    uintptr_t slotAddr,
    BoneArrayFormat fmt,
    const char* tag,
    size_t fieldOff,
    size_t subFieldOff,
    bool isStandaloneWeaponRig) noexcept
{
    if (!slotAddr || fmt == BoneArrayFormat::None || bind.boundSlotCount >= kMaxBoundBoneSlots) return;
    uintptr_t arrVal = 0;
    if (!SafeReadMem(slotAddr, &arrVal, sizeof(arrVal)) || IsProtectedStaticBindPoseArr(arrVal, bind)) return;

    // 仅按 ptrSlotAddr 去重（保留首帧恰好指向同一缓冲的 UpdatePoseResultData +0x20/+0x28 双缓冲/插值槽位，
    // 在 ApplyPostAnt1pSkeletonOverride 内再按当前帧实际 arrPtr 去重！）
    for (uint32_t i = 0; i < bind.boundSlotCount; ++i) {
        if (bind.boundSlots[i].ptrSlotAddr == slotAddr) return;
    }
    bind.boundSlots[bind.boundSlotCount++] = BoundBoneSlot{
        slotAddr, fmt, tag, fieldOff, subFieldOff, isStandaloneWeaponRig, 0u
    };
}

void ScanObjectGraphForBoneSlots(
    uintptr_t rootObj,
    size_t scanBytes,
    size_t preferredOff,
    int maxDepth,
    size_t subScanBytes,
    bool isWeaponSource,
    const DirectX::XMFLOAT3& hmdPosF,
    const DirectX::XMFLOAT3& fgOriginF,
    bool hasFgOrigin,
    const SkeletonModelPoseData* modelPose,
    const char* sourceTag,
    Live1pSkeletonBinding& outBind)
{
    if (!IsValidUserPtr(rootObj) || scanBytes < 16 || outBind.boundSlotCount >= kMaxBoundBoneSlots) return;
    if (IsFrostbiteImmutableAssetOrData(rootObj, outBind)) return;

    auto classifyAndBind = [&](uintptr_t slotAddr, uintptr_t arrCand, size_t off, size_t subOff) -> bool {
        BoneClassifyDiag diag{};
        BoneArrayFormat fmt = ClassifyBoneArray(arrCand, hmdPosF, fgOriginF, hasFgOrigin, outBind, modelPose, &diag);
        if (fmt != BoneArrayFormat::None) {
            TryAppendBoundSlot(outBind, slotAddr, fmt, sourceTag, off, subOff, false);
            return true;
        }
        if (isWeaponSource) {
            BoneArrayFormat wepFmt = ClassifyStandaloneWeaponBoneArray(arrCand, hmdPosF, fgOriginF, hasFgOrigin);
            if (wepFmt != BoneArrayFormat::None) {
                TryAppendBoundSlot(outBind, slotAddr, wepFmt, sourceTag, off, subOff, true);
                return true;
            }
        }
        if (diag.looksLikeBoneArray) {
            TryRecordRejectedCandidate(outBind, sourceTag, off, subOff, arrCand, diag);
        }
        return false;
    };

    auto checkOff = [&](size_t off) {
        if (outBind.boundSlotCount >= kMaxBoundBoneSlots) return;
        if (off == 0x10) return; // 严禁踏入寒霜 Entity/Component +0x10 m_data (静态 .ebx DataContainer)
        uintptr_t cand = 0;
        if (!SafeReadMem(rootObj + off, &cand, sizeof(cand)) || !IsSafeHeapWriteTarget(cand, 64) || (cand & 0x7) != 0) {
            return;
        }
        if (IsProtectedStaticBindPoseArr(cand, outBind) || IsFrostbiteImmutableAssetOrData(cand, outBind)) {
            return;
        }
        if (classifyAndBind(rootObj + off, cand, off, 0)) {
            return;
        }
        if (maxDepth > 1 && cand != rootObj && subScanBytes >= 16) {
            // 向第 2 层非静态堆子对象递归（已排除所有 *Asset / *Data / *Blueprint 对象）
            for (size_t subOff = 0x08; subOff + 8 <= subScanBytes; subOff += 8) {
                if (outBind.boundSlotCount >= kMaxBoundBoneSlots) break;
                if (subOff == 0x10) continue;
                uintptr_t subCand = 0;
                if (!SafeReadMem(cand + subOff, &subCand, sizeof(subCand)) ||
                    !IsSafeHeapWriteTarget(subCand, 64) || (subCand & 0xF) != 0)
                {
                    continue;
                }
                if (IsProtectedStaticBindPoseArr(subCand, outBind) || IsFrostbiteImmutableAssetOrData(subCand, outBind)) {
                    continue;
                }
                classifyAndBind(cand + subOff, subCand, off, subOff);
            }
        }
    };

    if (preferredOff + 8 <= scanBytes && preferredOff != 0x10) {
        checkOff(preferredOff);
    }
    for (size_t off = 0x08; off + 8 <= scanBytes; off += 8) {
        if (off == preferredOff || off == 0x10) continue;
        checkOff(off);
        if (outBind.boundSlotCount >= kMaxBoundBoneSlots) break;
    }
}

uintptr_t ScanObjectForSkeletonAsset2Hop(uintptr_t base, size_t maxBytes, uintptr_t imgBase) noexcept {
    if (!IsValidUserPtr(base)) return 0;
    const uintptr_t skelVt = imgBase ? (imgBase + kRvaSkeletonAssetVTable) : 0;
    auto isSkel = [&](uintptr_t p) noexcept -> bool {
        if (!IsValidUserPtr(p) || (p & 0x7) != 0) return false;
        if (skelVt) {
            uintptr_t vp = 0;
            if (SafeReadMem(p, &vp, sizeof(vp)) && vp == skelVt) return true;
        }
        return FrostbiteTypeProbe::ResolveObjectInfoDataRva(p) == kInfoRvaSkeletonAsset;
    };

    for (size_t off = 0x08; off + 8 <= maxBytes; off += 8) {
        uintptr_t p = 0;
        if (!SafeReadMem(base + off, &p, sizeof(p)) || !IsValidUserPtr(p) || (p & 0x7) != 0) continue;
        if (isSkel(p)) return p;
        for (size_t s = 0x10; s + 8 <= 0xB0; s += 8) {
            uintptr_t p2 = 0;
            if (SafeReadMem(p + s, &p2, sizeof(p2)) && isSkel(p2)) return p2;
        }
    }
    return 0;
}

// Wave 3: 优先从 1P 动画源 (Ant1 / Ant1+180 / BodyComp) 解析 SkeletonAsset，仅兜底时再回退 Ragdoll！
uintptr_t ResolveSkeletonAssetFromSoldier(const LiveSoldierPointers& ptrs, uintptr_t imgBase) noexcept {
    if (ptrs.ant1Entity) {
        if (uintptr_t found = ScanObjectForSkeletonAsset2Hop(ptrs.ant1Entity, 0x600, imgBase)) return found;
    }
    if (ptrs.ant1Sub180) {
        if (uintptr_t found = ScanObjectForSkeletonAsset2Hop(ptrs.ant1Sub180, 0x600, imgBase)) return found;
    }
    if (ptrs.soldierBodyComp) {
        if (uintptr_t found = ScanObjectForSkeletonAsset2Hop(ptrs.soldierBodyComp, 0x480, imgBase)) return found;
    }
    if (ptrs.ragdollComp) {
        uintptr_t rdData = 0, skel = 0;
        if (SafeReadMem(ptrs.ragdollComp + 0x10, &rdData, sizeof(rdData)) && IsValidUserPtr(rdData) &&
            SafeReadMem(rdData + kOffRagdollDataSkeleton, &skel, sizeof(skel)) &&
            IsValidUserPtr(skel) && FrostbiteTypeProbe::ResolveObjectInfoDataRva(skel) == kInfoRvaSkeletonAsset)
        {
            return skel;
        }
        if (uintptr_t found = ScanObjectForSkeletonAsset2Hop(ptrs.ragdollComp, 0x2A0, imgBase)) return found;
    }
    if (ptrs.boneCollisionComp) {
        if (uintptr_t found = ScanObjectForSkeletonAsset2Hop(ptrs.boneCollisionComp, 0x100, imgBase)) return found;
    }
    if (ptrs.weaponAntEntity) {
        if (uintptr_t found = ScanObjectForSkeletonAsset2Hop(ptrs.weaponAntEntity, 0x600, imgBase)) return found;
    }
    return 0;
}

void EnsureModelPoseLoaded(Live1pSkeletonBinding& bind) {
    using namespace DirectX;
    bind.hasModelPose = false;
    if (!bind.skeletonAssetPtr || !bind.skelModelPoseArr || bind.boneCount < 16u || !IsValidUserPtr(bind.skelModelPoseArr)) {
        return;
    }
    if (!g_modelPoseData) {
        g_modelPoseData = std::make_unique<SkeletonModelPoseData>();
    }
    if (g_modelPoseData->valid &&
        g_modelPoseData->skeletonAssetPtr == bind.skeletonAssetPtr &&
        g_modelPoseData->boneCount == bind.boneCount)
    {
        bind.hasModelPose = true;
        return;
    }

    const uint32_t n = (std::min)(bind.boneCount, static_cast<uint32_t>(kMaxSkeletonBones));
    SkeletonModelPoseData& mp = *g_modelPoseData;
    mp.valid = false;
    mp.skeletonAssetPtr = bind.skeletonAssetPtr;
    mp.boneCount = n;

    if (!SafeReadMem(bind.skelModelPoseArr, mp.modelPose, n * sizeof(XMFLOAT4X4))) {
        return;
    }

    uint32_t validOrtho = 0;
    for (uint32_t i = 0; i < n; ++i) {
        bool isZero = false;
        const bool ok = IsOrthonormalOrZeroScale3x3(mp.modelPose[i], isZero);
        if (ok && !isZero) {
            ++validOrtho;
            const XMMATRIX m = LoadAffineLinearTransform(mp.modelPose[i]);
            XMStoreFloat4x4(&mp.modelPose[i], m);
            XMVECTOR det{};
            const XMMATRIX invM = XMMatrixInverse(&det, m);
            if (std::fabs(XMVectorGetX(det)) > 1e-5f) {
                XMStoreFloat4x4(&mp.invModelPose[i], invM);
            } else {
                XMStoreFloat4x4(&mp.invModelPose[i], XMMatrixIdentity());
            }
        } else {
            XMStoreFloat4x4(&mp.modelPose[i], XMMatrixIdentity());
            XMStoreFloat4x4(&mp.invModelPose[i], XMMatrixIdentity());
        }
    }

    if (validOrtho * 5u >= n * 4u) { // >= 80% 正交才认为有效 ModelPose
        mp.valid = true;
        bind.hasModelPose = true;
    }
}

bool IsVerifiedSkeletonAssetPtr(uintptr_t ptr, uintptr_t imgBase) noexcept {
    if (!IsValidUserPtr(ptr) || (ptr & 0x7) != 0) return false;
    if (imgBase) {
        uintptr_t vp = 0;
        if (SafeReadMem(ptr, &vp, sizeof(vp)) && vp == imgBase + kRvaSkeletonAssetVTable) {
            return true;
        }
    }
    return FrostbiteTypeProbe::ResolveObjectInfoDataRva(ptr) == kInfoRvaSkeletonAsset;
}

void ClassifySkeletonBonesFromAsset(Live1pSkeletonBinding& bind) {
    bind.idxHead = bind.idxNeck = -1;
    bind.idxLeftShoulder = bind.idxLeftArm = bind.idxLeftForeArm = bind.idxLeftHand = -1;
    bind.idxRightShoulder = bind.idxRightArm = bind.idxRightForeArm = bind.idxRightHand = -1;
    bind.idxWeaponRoot = -1;
    bind.idxIkLeftHand = -1;
    bind.idxIkRightHand = -1;
    bind.is1p159Skeleton = false;
    bind.parentIdx.fill(-1);
    bind.boneRole.fill(kRoleOther);
    bind.boneCount = 0;

    if (!bind.skeletonAssetPtr) return;

    uintptr_t namesArr = 0, hierArr = 0;
    if (!SafeReadMem(bind.skeletonAssetPtr + kOffSkeletonBoneNames, &namesArr, sizeof(namesArr)) ||
        !IsValidUserPtr(namesArr))
    {
        return;
    }

    // 逐项读取 BoneNames 与 Hierarchy，严格在首个无效骨名或非法父索引处 break，绝不越界推高 boneCount！
    uint32_t rawCount = 0;
    uint32_t maxScan = static_cast<uint32_t>(kMaxSkeletonBones);
    if (SafeReadMem(namesArr - 4, &rawCount, sizeof(rawCount)) && rawCount >= 16u && rawCount <= kMaxSkeletonBones) {
        maxScan = rawCount;
    }

    const bool hasHier = (SafeReadMem(bind.skeletonAssetPtr + kOffSkeletonHierarchy, &hierArr, sizeof(hierArr)) &&
                          IsValidUserPtr(hierArr));

    uint32_t validContiguous = 0;
    int32_t fallbackWeaponRoot = -1;
    int32_t exactHeadIdx = -1;
    int32_t exactNeckIdx = -1;
    char nameBuf[64]{};
    bool isHeadOrFaceName[kMaxSkeletonBones]{};
    bool isConnectName[kMaxSkeletonBones]{};

    for (uint32_t i = 0; i < maxScan; ++i) {
        uintptr_t pName = 0;
        if (!SafeReadMem(namesArr + i * sizeof(uintptr_t), &pName, sizeof(pName))) break;
        if (!ReadAsciiBoneName(pName, nameBuf, sizeof(nameBuf))) break;

        int32_t pParent = -1;
        if (hasHier) {
            if (!SafeReadMem(hierArr + i * sizeof(int32_t), &pParent, sizeof(pParent))) break;
            if (i == 0) {
                if (pParent != -1) break;
            } else {
                if (pParent < -1 || pParent >= static_cast<int32_t>(i)) break;
            }
            bind.parentIdx[i] = pParent;
        }
        ++validContiguous;

        if (std::strcmp(nameBuf, "Head") == 0) exactHeadIdx = static_cast<int32_t>(i);
        if (bind.idxHead < 0 && ContainsAsciiInsensitive(nameBuf, "Head")) {
            if (!ContainsAsciiInsensitive(nameBuf, "Headset") && !ContainsAsciiInsensitive(nameBuf, "Weapon"))
                bind.idxHead = static_cast<int32_t>(i);
        }
        if (std::strcmp(nameBuf, "Neck") == 0) exactNeckIdx = static_cast<int32_t>(i);
        if (bind.idxNeck < 0 && ContainsAsciiInsensitive(nameBuf, "Neck")) {
            bind.idxNeck = static_cast<int32_t>(i);
        }
        if (bind.idxLeftShoulder < 0 && std::strcmp(nameBuf, "LeftShoulder") == 0)   bind.idxLeftShoulder = static_cast<int32_t>(i);
        if (bind.idxLeftArm < 0 && std::strcmp(nameBuf, "LeftArm") == 0)             bind.idxLeftArm = static_cast<int32_t>(i);
        if (bind.idxLeftForeArm < 0 && std::strcmp(nameBuf, "LeftForeArm") == 0)     bind.idxLeftForeArm = static_cast<int32_t>(i);
        if (bind.idxLeftHand < 0 && std::strcmp(nameBuf, "LeftHand") == 0)           bind.idxLeftHand = static_cast<int32_t>(i);
        if (bind.idxRightShoulder < 0 && std::strcmp(nameBuf, "RightShoulder") == 0) bind.idxRightShoulder = static_cast<int32_t>(i);
        if (bind.idxRightArm < 0 && std::strcmp(nameBuf, "RightArm") == 0)           bind.idxRightArm = static_cast<int32_t>(i);
        if (bind.idxRightForeArm < 0 && std::strcmp(nameBuf, "RightForeArm") == 0)   bind.idxRightForeArm = static_cast<int32_t>(i);
        if (bind.idxRightHand < 0 && std::strcmp(nameBuf, "RightHand") == 0)         bind.idxRightHand = static_cast<int32_t>(i);
        if (bind.idxIkLeftHand < 0 && std::strcmp(nameBuf, "IK_Joint_LeftHand") == 0)   bind.idxIkLeftHand = static_cast<int32_t>(i);
        if (bind.idxIkRightHand < 0 && std::strcmp(nameBuf, "IK_Joint_RightHand") == 0) bind.idxIkRightHand = static_cast<int32_t>(i);

        // 严格优先精确匹配 "Wep_Root"，绝不允许 LeftWeapon(40)/RightWeapon(86) 劫持 idxWeaponRoot！
        if (std::strcmp(nameBuf, "Wep_Root") == 0) {
            bind.idxWeaponRoot = static_cast<int32_t>(i);
        } else if (fallbackWeaponRoot < 0 &&
                   (std::strcmp(nameBuf, "Weapon") == 0 || ContainsAsciiInsensitive(nameBuf, "RightHandAttach")))
        {
            fallbackWeaponRoot = static_cast<int32_t>(i);
        }

        const bool isLegOrHip =
            ContainsAsciiInsensitive(nameBuf, "Leg") || ContainsAsciiInsensitive(nameBuf, "Foot") ||
            ContainsAsciiInsensitive(nameBuf, "Toe") || ContainsAsciiInsensitive(nameBuf, "Hip") ||
            ContainsAsciiInsensitive(nameBuf, "Pelvis");

        if (std::strcmp(nameBuf, "Connect") == 0 || std::strcmp(nameBuf, "ConnectEnd") == 0) {
            isConnectName[i] = true;
        }

        if (ContainsAsciiInsensitive(nameBuf, "Head") || ContainsAsciiInsensitive(nameBuf, "Face") ||
            ContainsAsciiInsensitive(nameBuf, "Eye"))
        {
            if (!ContainsAsciiInsensitive(nameBuf, "Wep_")) {
                isHeadOrFaceName[i] = true;
            }
        }

        // 先按名称归类武器子树（排除 WepRootOffset(6) 与 LeftWeapon(40)/RightWeapon(86)）与上身领口/脊柱/脖子收束集合
        if ((ContainsAsciiInsensitive(nameBuf, "Wep_") && std::strcmp(nameBuf, "WepRootOffset") != 0) ||
            ContainsAsciiInsensitive(nameBuf, "IK_Joint_"))
        {
            bind.boneRole[i] = kRoleWeaponSubtree;
        } else if (i > 7 && !isLegOrHip &&
                   (ContainsAsciiInsensitive(nameBuf, "Spine") || ContainsAsciiInsensitive(nameBuf, "Neck") ||
                    ContainsAsciiInsensitive(nameBuf, "Collar") || ContainsAsciiInsensitive(nameBuf, "Cape") ||
                    ContainsAsciiInsensitive(nameBuf, "Coat") || ContainsAsciiInsensitive(nameBuf, "Chest") ||
                    ContainsAsciiInsensitive(nameBuf, "Clavicle")))
        {
            bind.boneRole[i] = kRoleTorsoHide;
        }
    }
    if (exactHeadIdx >= 0) bind.idxHead = exactHeadIdx;
    if (exactNeckIdx >= 0) bind.idxNeck = exactNeckIdx;
    if (bind.idxWeaponRoot < 0 && fallbackWeaponRoot >= 0) {
        bind.idxWeaponRoot = fallbackWeaponRoot;
    }
    bind.boneCount = (validContiguous >= 16u) ? validContiguous : 0u;
    bind.is1p159Skeleton = (bind.boneCount >= 140u && bind.boneCount <= 180u &&
                            bind.idxWeaponRoot >= 100 && bind.idxRightHand >= 70 && bind.idxLeftHand >= 30);

    // 在实锤 1P 159-骨骨架中 (CameraBase=4, CameraJoint=5 与 Head=71 完全分离)，将 Head..HeadProp(71..77) 也纳入非奇异后收
    if (bind.is1p159Skeleton) {
        for (uint32_t i = 8; i < bind.boneCount; ++i) {
            if (isHeadOrFaceName[i]) {
                bind.boneRole[i] = kRoleTorsoHide;
            }
        }
    }

    // 显式保护根骨 (1P: 0..6 = Reference/AITrajectory/Trajectory/TrajectoryEnd/CameraBase/CameraJoint/WepRootOffset；
    //   注意 [7] 是 Hips 骨盆/弹袋/腰带/下肢根，Wave 3.4 严禁再保护 [7]！通用骨架保护 0..4)
    // 并通过父子层级传播左右臂、手指、扭转辅助骨与武器子树角色
    auto isDescendantOf = [&](int32_t idx, int32_t ancestor) noexcept -> bool {
        if (ancestor < 0 || idx < 0) return false;
        int32_t cur = idx;
        for (int depth = 0; depth < 32 && cur >= 0 && cur < static_cast<int32_t>(bind.boneCount); ++depth) {
            if (cur == ancestor) return true;
            const int32_t p = bind.parentIdx[cur];
            if (p == cur) break;
            cur = p;
        }
        return false;
    };

    const uint32_t protectRootEnd = bind.is1p159Skeleton ? 6u : 4u;
    for (uint32_t i = 0; i <= protectRootEnd && i < bind.boneCount; ++i) {
        bind.boneRole[i] = kRoleOther;
    }
    if (!bind.is1p159Skeleton && bind.idxHead >= 0 && bind.idxHead < static_cast<int32_t>(bind.boneCount)) {
        bind.boneRole[bind.idxHead] = kRoleOther;
    }

    if (bind.idxLeftShoulder >= 0)  bind.boneRole[bind.idxLeftShoulder]  = kRoleLeftArm;
    if (bind.idxLeftArm >= 0)       bind.boneRole[bind.idxLeftArm]       = kRoleLeftArm;
    if (bind.idxLeftForeArm >= 0)   bind.boneRole[bind.idxLeftForeArm]   = kRoleLeftArm;
    if (bind.idxLeftHand >= 0)      bind.boneRole[bind.idxLeftHand]      = kRoleLeftArm;
    if (bind.idxRightShoulder >= 0) bind.boneRole[bind.idxRightShoulder] = kRoleRightArm;
    if (bind.idxRightArm >= 0)      bind.boneRole[bind.idxRightArm]      = kRoleRightArm;
    if (bind.idxRightForeArm >= 0)  bind.boneRole[bind.idxRightForeArm]  = kRoleRightArm;
    if (bind.idxRightHand >= 0)     bind.boneRole[bind.idxRightHand]     = kRoleRightArm;
    if (bind.idxWeaponRoot >= 0)    bind.boneRole[bind.idxWeaponRoot]    = kRoleWeaponSubtree;

    for (uint32_t i = protectRootEnd + 1u; i < bind.boneCount; ++i) {
        const int32_t ii = static_cast<int32_t>(i);
        if (bind.boneRole[i] == kRoleLeftArm || bind.boneRole[i] == kRoleRightArm) continue;
        if (bind.idxWeaponRoot >= 0 && isDescendantOf(ii, bind.idxWeaponRoot)) {
            bind.boneRole[i] = kRoleWeaponSubtree;
        } else if (bind.idxLeftHand >= 0 && ii != bind.idxLeftHand && isDescendantOf(ii, bind.idxLeftHand)) {
            // 包含 LeftWeapon(40) 与 LeftFingers(41..64)
            bind.boneRole[i] = kRoleLeftHandChild;
        } else if (bind.idxRightHand >= 0 && ii != bind.idxRightHand && isDescendantOf(ii, bind.idxRightHand)) {
            // 包含 RightWeapon(86) 与 RightFingers(87..110)
            bind.boneRole[i] = kRoleRightHandChild;
        } else if (bind.idxLeftForeArm >= 0 && ii != bind.idxLeftForeArm && isDescendantOf(ii, bind.idxLeftForeArm)) {
            bind.boneRole[i] = kRoleLeftForeTwist;
        } else if (bind.idxLeftArm >= 0 && ii != bind.idxLeftArm && isDescendantOf(ii, bind.idxLeftArm)) {
            bind.boneRole[i] = kRoleLeftUpperTwist;
        } else if (bind.idxLeftShoulder >= 0 && ii != bind.idxLeftShoulder && isDescendantOf(ii, bind.idxLeftShoulder)) {
            bind.boneRole[i] = kRoleLeftUpperTwist;
        } else if (bind.idxRightForeArm >= 0 && ii != bind.idxRightForeArm && isDescendantOf(ii, bind.idxRightForeArm)) {
            bind.boneRole[i] = kRoleRightForeTwist;
        } else if (bind.idxRightArm >= 0 && ii != bind.idxRightArm && isDescendantOf(ii, bind.idxRightArm)) {
            bind.boneRole[i] = kRoleRightUpperTwist;
        } else if (bind.idxRightShoulder >= 0 && ii != bind.idxRightShoulder && isDescendantOf(ii, bind.idxRightShoulder)) {
            bind.boneRole[i] = kRoleRightUpperTwist;
        } else if (bind.is1p159Skeleton) {
            // Wave 3.4 严格排除法 (Strict Opt-Out):
            //   BF1 1P 全身体感知 (领口/胸甲/防毒面具扣/弹袋/腰带/大衣摆/骨盆 Hips(7)/双腿 11..30/头颈 69..77)
            //   全部经由 SoldierMeshRenderer (+0x141AA38 -> +0xC4FDC0, is1P=1) 消费同一 159-骨 ant1_1A0+0x48 蒙皮调色板！
            //   因此除 0..6 根骨、左右臂子树 (33..68, 79..114)、武器子树 (115..151, 154..158) 及武器 BoneMap 锚点 Connect/ConnectEnd (152..153) 外，
            //   其余全部非武器/非手臂骨 (i >= 7) 一律纳入 kRoleTorsoHide，在 Roomscale 走动时彻底消除悬浮空壳躯干与双腿！
            if (isConnectName[i]) {
                bind.boneRole[i] = kRoleOther;
            } else if (bind.boneRole[i] != kRoleWeaponSubtree) {
                bind.boneRole[i] = kRoleTorsoHide;
            }
        }
    }
}

void EnsureLive1pSkeletonBound(
    const LiveSoldierPointers& ptrs,
    const DirectX::XMFLOAT3& hmdPosF,
    const DirectX::XMFLOAT3& fgOriginF,
    bool hasFgOrigin,
    uint32_t tickCounter)
{
    if (!ptrs.soldier) return;
    std::lock_guard<std::mutex> lock(g_skelMutex);

    const bool sameSoldier = (g_skelBinding.soldierPtr == ptrs.soldier &&
                              g_skelBinding.ant1EntityPtr == ptrs.ant1Entity &&
                              g_skelBinding.activeWeaponPtr == ptrs.activeWeapon);
    if (sameSoldier && g_skelBinding.boundSlotCount > 0 && (g_skelBinding.cq32Active || ptrs.ant1Entity == 0)) {
        return;
    }
    const uint32_t retryInterval = (!g_skelBinding.cq32Active && ptrs.ant1Entity != 0) ? 30u : 120u;
    if (sameSoldier && g_skelBinding.lastProbeTick != 0 && (tickCounter - g_skelBinding.lastProbeTick) < retryInterval) {
        return;
    }

    Live1pSkeletonBinding next{};
    next.soldierPtr       = ptrs.soldier;
    next.ant1EntityPtr    = ptrs.ant1Entity;
    next.ant1Sub180Ptr    = ptrs.ant1Sub180;
    next.ant1AnchorPtr    = ptrs.ant1AnchorObj;
    next.ragdollCompPtr   = ptrs.ragdollComp;
    next.boneCollisionPtr = ptrs.boneCollisionComp;
    next.soldierBodyPtr   = ptrs.soldierBodyComp;
    next.weaponAntPtr     = ptrs.weaponAntEntity;
    next.activeWeaponPtr  = ptrs.activeWeapon;
    next.lastProbeTick    = tickCounter;

    // Wave 3.1 确定性 1P 159-骨 SkeletonAsset 解析:
    //   1) *(*(ant1_1A0 + 0x1A8) + 0x00) (实机 PID 38112 实锤: 159 骨 1P SkeletonAsset)
    //   2) *(ant1 + 0x648) (同 1P SkeletonAsset 备用槽)
    //   3) 兜底回退旧扫描 ResolveSkeletonAssetFromSoldier
    uintptr_t verifiedAnt1_1A0 = 0;
    {
        uintptr_t cand1A0 = ptrs.ant1AnchorObj;
        if (!cand1A0 && ptrs.ant1Entity) {
            SafeReadMem(ptrs.ant1Entity + kOffAnt1_1A0, &cand1A0, sizeof(cand1A0));
        }
        uintptr_t vp1A0 = 0;
        if (IsValidUserPtr(cand1A0) && SafeReadMem(cand1A0, &vp1A0, sizeof(vp1A0)) &&
            g_cachedImgBase != 0 && vp1A0 == g_cachedImgBase + kRvaAnt1Sub1A0VTable)
        {
            verifiedAnt1_1A0 = cand1A0;
            next.ant1AnchorPtr = cand1A0;
            uintptr_t poseMeta = 0;
            if (SafeReadMem(cand1A0 + kOffAnt1_1A0PoseMeta, &poseMeta, sizeof(poseMeta)) && IsValidUserPtr(poseMeta)) {
                uintptr_t skel1p = 0;
                uint32_t metaBoneCount = 0;
                if (SafeReadMem(poseMeta + 0x00, &skel1p, sizeof(skel1p)) &&
                    SafeReadMem(poseMeta + 0x08, &metaBoneCount, sizeof(metaBoneCount)) &&
                    metaBoneCount >= 32u && metaBoneCount <= kMaxSkeletonBones &&
                    IsVerifiedSkeletonAssetPtr(skel1p, g_cachedImgBase))
                {
                    next.skeletonAssetPtr = skel1p;
                }
            }
        }
    }
    if (!next.skeletonAssetPtr && ptrs.ant1Entity) {
        uintptr_t skelFallback = 0;
        if (SafeReadMem(ptrs.ant1Entity + kOffAnt1SkeletonAssetFallback, &skelFallback, sizeof(skelFallback)) &&
            IsVerifiedSkeletonAssetPtr(skelFallback, g_cachedImgBase))
        {
            next.skeletonAssetPtr = skelFallback;
        }
    }
    if (!next.skeletonAssetPtr) {
        next.skeletonAssetPtr = ResolveSkeletonAssetFromSoldier(ptrs, g_cachedImgBase);
    }

    if (ptrs.weaponAntEntity) {
        next.weaponSkeletonAssetPtr = ScanObjectForSkeletonAsset2Hop(ptrs.weaponAntEntity, 0x600, g_cachedImgBase);
    }
    if (!next.weaponSkeletonAssetPtr && ptrs.activeWeapon) {
        next.weaponSkeletonAssetPtr = ScanObjectForSkeletonAsset2Hop(ptrs.activeWeapon, 0x400, g_cachedImgBase);
    }

    if (next.skeletonAssetPtr) {
        // 记录静态 .ebx SkeletonAsset 的 Hierarchy (+0x28)、LocalPose (+0x30) 与 ModelPose (+0x38) 以严禁覆写，并加载 ModelPose/InvModelPose！
        SafeReadMem(next.skeletonAssetPtr + 0x28, &next.skelHierarchyArr, sizeof(next.skelHierarchyArr));
        SafeReadMem(next.skeletonAssetPtr + 0x30, &next.skelLocalPoseArr, sizeof(next.skelLocalPoseArr));
        SafeReadMem(next.skeletonAssetPtr + 0x38, &next.skelModelPoseArr, sizeof(next.skelModelPoseArr));
        ClassifySkeletonBonesFromAsset(next);
        EnsureModelPoseLoaded(next);
    }

    // Wave 3.1 确定性绑定 ant1_1A0 + 0x50 (主 1P 渲染姿态 CQ32) 与 +0x40 (镜像/双缓冲 CQ32)：
    //   100% 实锤为 getAttachments (+0x13D0AB0)、build_skin_48b (+0x925850) 与 1P 手臂 (+0xC4FDC0) 的唯一共同数据源！
    //   一旦确定性 CQ32 绑定成功，直接跳过全部启发式扫描，彻底杜绝任何误绑或 3P 污染！
    if (verifiedAnt1_1A0 && next.boneCount >= 32u) {
        uintptr_t arr50 = 0;
        DirectX::XMFLOAT3 chunk50{};
        if (SafeReadMem(verifiedAnt1_1A0 + kOffAnt1_1A0RenderPose50, &arr50, sizeof(arr50)) &&
            !IsProtectedStaticBindPoseArr(arr50, next) &&
            ValidateChunkOriginQuat32(arr50, next.boneCount, hmdPosF, &chunk50))
        {
            TryAppendBoundSlot(next, verifiedAnt1_1A0 + kOffAnt1_1A0RenderPose50,
                               BoneArrayFormat::ChunkOriginQuat32, "Ant1+1A0_50",
                               kOffAnt1_1A0RenderPose50, 0, false);
            next.cq32Active = true;
            next.lastOriginChunk = chunk50;
        }
        uintptr_t arr40 = 0;
        DirectX::XMFLOAT3 chunk40{};
        if (SafeReadMem(verifiedAnt1_1A0 + kOffAnt1_1A0ModelPose40, &arr40, sizeof(arr40)) &&
            !IsProtectedStaticBindPoseArr(arr40, next) &&
            ValidateChunkOriginQuat32(arr40, next.boneCount, hmdPosF, &chunk40))
        {
            TryAppendBoundSlot(next, verifiedAnt1_1A0 + kOffAnt1_1A0ModelPose40,
                               BoneArrayFormat::ChunkOriginQuat32, "Ant1+1A0_40",
                               kOffAnt1_1A0ModelPose40, 0, false);
            if (!next.cq32Active) {
                next.cq32Active = true;
                next.lastOriginChunk = chunk40;
            }
        }
    }

    // 仅当确定性 CQ32 绑定失败时才执行旧启发式扫描兜底
    if (next.boundSlotCount == 0) {
        const SkeletonModelPoseData* mpPtr = (next.hasModelPose && g_modelPoseData && g_modelPoseData->valid)
            ? g_modelPoseData.get() : nullptr;

        if (ptrs.ant1Entity) {
            ScanObjectGraphForBoneSlots(ptrs.ant1Entity, 0x7E0, 0x00A8, 2, 0x300, false, hmdPosF, fgOriginF, hasFgOrigin, mpPtr, "Ant1", next);
        }
        if (ptrs.ant1Sub180) {
            ScanObjectGraphForBoneSlots(ptrs.ant1Sub180, 0x600, 0x0020, 2, 0x400, false, hmdPosF, fgOriginF, hasFgOrigin, mpPtr, "Ant1+180", next);
        }
        if (ptrs.ant1AnchorObj) {
            ScanObjectGraphForBoneSlots(ptrs.ant1AnchorObj, 0x400, 0x0020, 2, 0x300, false, hmdPosF, fgOriginF, hasFgOrigin, mpPtr, "Ant1+1A0", next);
        }
        if (ptrs.soldierBodyComp) {
            ScanObjectGraphForBoneSlots(ptrs.soldierBodyComp, 0x480, 0x0020, 2, 0x300, false, hmdPosF, fgOriginF, hasFgOrigin, mpPtr, "BodyComp", next);
        }
        if (ptrs.weaponsComp) {
            ScanObjectGraphForBoneSlots(ptrs.weaponsComp + 0x880, 0x200, 0x0060, 2, 0x200, false, hmdPosF, fgOriginF, hasFgOrigin, mpPtr, "SWC_880", next);
        }
        if (ptrs.weaponAntEntity) {
            ScanObjectGraphForBoneSlots(ptrs.weaponAntEntity, 0x7E0, 0x00A8, 2, 0x300, true, hmdPosF, fgOriginF, hasFgOrigin, mpPtr, "WepAnt", next);
        }
        if (ptrs.activeWeapon && next.boundSlotCount < kMaxBoundBoneSlots) {
            ScanObjectGraphForBoneSlots(ptrs.activeWeapon, 0x4AE0, 0x0080, 2, 0x300, true, hmdPosF, fgOriginF, hasFgOrigin, mpPtr, "ActiveWep", next);
        }
        if (next.boundSlotCount == 0 && ptrs.ragdollComp) {
            ScanObjectGraphForBoneSlots(
                ptrs.ragdollComp, 0x2A0, kOffRagdollPoseResultData + kOffPoseActiveWorldTransforms, 2, 0x200, false, hmdPosF, fgOriginF, hasFgOrigin, mpPtr, "RagdollFallback", next);
        }
    }

    // 若成功定位到骨骼数组但未找到 SkeletonAsset，回退 Build 3779779 实机实锤步兵骨架索引表
    if (next.boundSlotCount > 0 && next.boneCount == 0) {
        next.boneCount = 159;
        next.is1p159Skeleton = true;
        next.idxHead = 71;
        next.idxNeck = 69;
        next.idxLeftShoulder = 33;
        next.idxLeftArm = 34;
        next.idxLeftForeArm = 36;
        next.idxLeftHand = 39;
        next.idxRightShoulder = 79;
        next.idxRightArm = 80;
        next.idxRightForeArm = 82;
        next.idxRightHand = 85;
        next.idxWeaponRoot = 115;
        next.idxIkLeftHand = 138;
        next.idxIkRightHand = 139;
        next.boneRole[8] = next.boneRole[9] = next.boneRole[10] = kRoleTorsoHide;
        next.boneRole[69] = next.boneRole[70] = next.boneRole[71] = kRoleTorsoHide;
    }

    if (next.boundSlotCount > 0) {
        std::ostringstream oss;
        oss << "[WeaponBridge] Bound live 1P skeleton: bones=" << next.boneCount
            << " is1p159=" << (next.is1p159Skeleton ? 1 : 0)
            << " cq32=" << (next.cq32Active ? 1 : 0)
            << " modelPose=" << (next.hasModelPose ? 1 : 0)
            << " slots=" << next.boundSlotCount
            << " skelAsset=0x" << std::hex << std::uppercase << next.skeletonAssetPtr << " [";
        for (uint32_t i = 0; i < next.boundSlotCount; ++i) {
            if (i > 0) oss << ", ";
            oss << next.boundSlots[i].sourceTag << ":" << BoneFormatTag(next.boundSlots[i].format)
                << (next.boundSlots[i].isStandaloneWeaponRig ? "(WepRig)" : "")
                << "@0x" << next.boundSlots[i].ptrSlotAddr;
        }
        oss << "]" << std::dec
            << " idx(Head=" << next.idxHead
            << ",LSh=" << next.idxLeftShoulder << ",LArm=" << next.idxLeftArm << ",LFore=" << next.idxLeftForeArm << ",LHand=" << next.idxLeftHand
            << ",RSh=" << next.idxRightShoulder << ",RArm=" << next.idxRightArm << ",RFore=" << next.idxRightForeArm << ",RHand=" << next.idxRightHand
            << ",WepRoot=" << next.idxWeaponRoot << ",IK_L=" << next.idxIkLeftHand << ",IK_R=" << next.idxIkRightHand << ")";
        uint32_t torsoRoleCount = 0;
        for (uint32_t bi = 0; bi < next.boneCount; ++bi) {
            if (next.boneRole[bi] == kRoleTorsoHide) ++torsoRoleCount;
        }
        oss << " torsoHideRoles=" << torsoRoleCount;
        if (next.cq32Active) {
            oss << std::fixed << std::setprecision(1)
                << " originChunk=(" << next.lastOriginChunk.x << "," << next.lastOriginChunk.y << "," << next.lastOriginChunk.z << ")";
        }
        bf1vr::Log(oss.str());
    }
    if (g_boneScratch) {
        for (size_t c = 0; c < kMaxBoundBoneSlots; ++c) {
            g_boneScratch->tickCache[c].arrPtr = 0;
            g_boneScratch->tickCache[c].nBones = 0;
            g_boneScratch->tickCache[c].hasWrittenFingerprint = false;
            g_boneScratch->tickCache[c].sentinelCount = 0;
        }
    }
    g_skelBinding = next;
}

DirectX::XMVECTOR ShortestArcQuat(DirectX::XMVECTOR fromUnit, DirectX::XMVECTOR toUnit) noexcept {
    using namespace DirectX;
    const float dot = std::clamp(XMVectorGetX(XMVector3Dot(fromUnit, toUnit)), -1.0f, 1.0f);
    if (dot > 0.9999f) {
        return XMQuaternionIdentity();
    }
    if (dot < -0.9999f) {
        XMVECTOR ortho = (std::fabs(XMVectorGetX(fromUnit)) < 0.9f)
            ? XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f)
            : XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        XMVECTOR axis = XMVector3Normalize(XMVector3Cross(fromUnit, ortho));
        return XMQuaternionRotationNormal(axis, XM_PI);
    }
    const XMVECTOR c = XMVector3Cross(fromUnit, toUnit);
    return XMQuaternionNormalize(XMVectorSetW(c, 1.0f + dot));
}

DirectX::XMMATRIX MatrixFromQuatTransform(const FbQuatTransform& qt) noexcept {
    using namespace DirectX;
    const XMVECTOR q = XMQuaternionNormalize(XMLoadFloat4(&qt.rotation));
    XMMATRIX m = XMMatrixRotationQuaternion(q);
    m.r[3] = XMVectorSet(qt.transAndScale.x, qt.transAndScale.y, qt.transAndScale.z, 1.0f);
    return m;
}

FbQuatTransform BlendQuatTransform(const FbQuatTransform& orig, DirectX::XMVECTOR newPos, DirectX::XMVECTOR newQuat, float alpha) noexcept {
    using namespace DirectX;
    FbQuatTransform out = orig;
    const XMVECTOR oPos = XMVectorSet(orig.transAndScale.x, orig.transAndScale.y, orig.transAndScale.z, 0.0f);
    const XMVECTOR oQuat = XMQuaternionNormalize(XMLoadFloat4(&orig.rotation));
    const XMVECTOR bPos = XMVectorLerp(oPos, newPos, alpha);
    const XMVECTOR bQuat = XMQuaternionNormalize(XMQuaternionSlerp(oQuat, XMQuaternionNormalize(newQuat), alpha));
    XMFLOAT3 p3{};
    XMStoreFloat3(&p3, bPos);
    out.transAndScale = XMFLOAT4(
        p3.x, p3.y, p3.z,
        (!FrostbiteWeaponBridge::IsNativeZeroScaleBone(orig.transAndScale.w)) ? orig.transAndScale.w : 1.0f);
    XMStoreFloat4(&out.rotation, bQuat);
    return out;
}

void ApplyPostAnt1pSkeletonOverride(const SimWeaponPoseSnapshot& snap, bool nonBlocking) {
    using namespace DirectX;
    if (!snap.vr1pActive) return;

    std::unique_lock<std::mutex> lock(g_skelMutex, std::defer_lock);
    if (nonBlocking) {
        if (!lock.try_lock()) return;
    } else {
        lock.lock();
    }

    Live1pSkeletonBinding& bind = g_skelBinding;
    const SkeletonModelPoseData* mpPtr = (bind.hasModelPose && g_modelPoseData && g_modelPoseData->valid)
        ? g_modelPoseData.get() : nullptr;
    const float leftVrAlpha = std::clamp(snap.ikCrossfadeAlpha, 0.0f, 1.0f);
    const float wepAlpha = snap.poseValid ? 1.0f : 0.0f; // Wave 3 Branch 2/4: 换弹期间枪支与右手始终 1:1 保持 6DoF！

    // 计算虚拟双肩与双骨 IK（即便骨架尚未绑定，也可提供实时骨骼遥测给 bf1vr_probe.py）
    const XMFLOAT3 rShoulderF = FrostbiteWeaponBridge::ComputeVirtualShoulderPos(snap.hmdWorldMat, true);
    const XMFLOAT3 lShoulderF = FrostbiteWeaponBridge::ComputeVirtualShoulderPos(snap.hmdWorldMat, false);

    XMFLOAT3 hmdRightF(snap.hmdWorldMat._11, 0.0f, snap.hmdWorldMat._13);
    XMFLOAT3 hmdBackF(snap.hmdWorldMat._31, 0.0f, snap.hmdWorldMat._33);
    const float rLen = std::sqrt(hmdRightF.x * hmdRightF.x + hmdRightF.z * hmdRightF.z);
    if (rLen > 1e-4f) { hmdRightF.x /= rLen; hmdRightF.z /= rLen; } else { hmdRightF = XMFLOAT3(1.0f, 0.0f, 0.0f); }
    const float bLen = std::sqrt(hmdBackF.x * hmdBackF.x + hmdBackF.z * hmdBackF.z);
    if (bLen > 1e-4f) { hmdBackF.x /= bLen; hmdBackF.z /= bLen; } else { hmdBackF = XMFLOAT3(0.0f, 0.0f, 1.0f); }

    const XMFLOAT3 rElbowPole = snap.isTrenchPeriscopeOrBinoculars
        ? XMFLOAT3(0.32f * hmdRightF.x + 0.18f * hmdBackF.x, -0.92f, 0.32f * hmdRightF.z + 0.18f * hmdBackF.z)
        : XMFLOAT3(0.45f * hmdRightF.x + 0.35f * hmdBackF.x, -0.80f, 0.45f * hmdRightF.z + 0.35f * hmdBackF.z);
    const XMFLOAT3 lElbowPole(-0.45f * hmdRightF.x + 0.35f * hmdBackF.x, -0.80f, -0.45f * hmdRightF.z + 0.35f * hmdBackF.z);

    const XMFLOAT3 rHandTargetF(snap.effectiveWeaponWorldMat._41, snap.effectiveWeaponWorldMat._42, snap.effectiveWeaponWorldMat._43);
    const XMFLOAT3 lHandTargetF = snap.isTwoHandedGripping
        ? snap.foregripAnchorF
        : XMFLOAT3(snap.leftHandWorldMat._41, snap.leftHandWorldMat._42, snap.leftHandWorldMat._43);

    TwoBoneArmIKResult rIK = FrostbiteWeaponBridge::SolveTwoBoneArmIK(rShoulderF, rHandTargetF, rElbowPole, 0.28f, 0.25f);
    TwoBoneArmIKResult lIK = FrostbiteWeaponBridge::SolveTwoBoneArmIK(lShoulderF, lHandTargetF, lElbowPole, 0.28f, 0.25f);

    BoneTelemetrySnapshot tele{};
    tele.valid = true;
    tele.skeletonBoneCount = bind.boneCount;
    tele.head = snap.hmdPosF;
    tele.leftShoulder = lShoulderF;
    tele.leftElbow = lIK.valid ? lIK.elbowPos : lShoulderF;
    tele.leftHand = lIK.valid ? lIK.wristPos : lHandTargetF;
    tele.rightShoulder = rShoulderF;
    tele.rightElbow = rIK.valid ? rIK.elbowPos : rShoulderF;
    tele.rightHand = rIK.valid ? rIK.wristPos : rHandTargetF;
    tele.weaponRoot = rHandTargetF;
    tele.muzzle = snap.muzzleOriginF;

    if (bind.soldierPtr != snap.soldierPtr || bind.boneCount == 0 || bind.boundSlotCount == 0) {
        g_torsoHiddenActive.store(false, std::memory_order_relaxed);
        g_armIkActive.store(false, std::memory_order_relaxed);
        g_weaponBoneOverrideActive.store(false, std::memory_order_relaxed);
        PublishBoneTelemetry(tele);
        return;
    }

    if (!g_boneScratch) {
        g_boneScratch = std::make_unique<BoneOverrideScratch>();
    }
    BoneOverrideScratch& scBuf = *g_boneScratch;

    bool anyTorsoHidden = false;
    bool anyArmIk = false;
    bool anyWepOverridden = false;
    uint32_t hiddenCount = 0;
    uint32_t wepCount = 0;

    const XMMATRIX fbWepM = LoadAffineLinearTransform(snap.fbWeaponMat);
    const XMVECTOR fbWepQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(fbWepM));
    XMMATRIX targetWepRotM = fbWepM;
    targetWepRotM.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);

    // Wave 3.1 活体实锤自由左手精确基底 (PID 38112 实测 LeftHand(39) vs Wep_Root(115) 点积 ±1.000, det=+1 零扭曲):
    //   row0 (+X) = +Forward (-L.row2), row1 (+Y) = +Right (+L.row0), row2 (+Z) = -Up (-L.row1)
    const XMVECTOR lhR0 = XMVector3Normalize(XMVectorSet(-snap.leftHandWorldMat._31, -snap.leftHandWorldMat._32, -snap.leftHandWorldMat._33, 0.0f));
    const XMVECTOR lhR1 = XMVector3Normalize(XMVectorSet( snap.leftHandWorldMat._11,  snap.leftHandWorldMat._12,  snap.leftHandWorldMat._13, 0.0f));
    const XMVECTOR lhR2 = XMVector3Normalize(XMVector3Cross(lhR0, lhR1));
    XMMATRIX freeLeftRotM = XMMatrixIdentity();
    freeLeftRotM.r[0] = lhR0;
    freeLeftRotM.r[1] = XMVector3Normalize(XMVector3Cross(lhR2, lhR0));
    freeLeftRotM.r[2] = lhR2;
    const XMVECTOR freeLeftQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(freeLeftRotM));
    const XMFLOAT3 freeLeftPos(snap.leftHandWorldMat._41, snap.leftHandWorldMat._42, snap.leftHandWorldMat._43);

    // 非奇异躯干后收点：hmdPos - 0.30m * hmdHorizForward - 0.18m * Up (= +0.30m * hmdBackF)
    const XMFLOAT3 neckTuckWorld(
        snap.hmdPosF.x + 0.30f * hmdBackF.x,
        snap.hmdPosF.y - 0.18f,
        snap.hmdPosF.z + 0.30f * hmdBackF.z);

    const bool logFirstForSoldier = (g_loggedFirstOverrideSoldier != snap.soldierPtr);
    std::ostringstream firstSlotLog;
    if (logFirstForSoldier) {
        firstSlotLog << "[WeaponBridge] First 1P bone override (soldier=0x"
                     << std::hex << std::uppercase << snap.soldierPtr << std::dec << "):";
    }
    bool loggedAnySlot = false;

    uintptr_t seenArrs[kMaxBoundBoneSlots]{};
    uint32_t seenArrCount = 0;

    for (uint32_t sIdx = 0; sIdx < bind.boundSlotCount; ++sIdx) {
        BoundBoneSlot& slot = bind.boundSlots[sIdx];
        uintptr_t arrPtr = 0;
        if (!SafeReadMem(slot.ptrSlotAddr, &arrPtr, sizeof(arrPtr)) || IsProtectedStaticBindPoseArr(arrPtr, bind)) {
            continue;
        }

        // 同一帧内若多个双缓冲/插值槽位恰好指向同一 arrPtr，仅处理一次
        bool alreadySeen = false;
        for (uint32_t j = 0; j < seenArrCount; ++j) {
            if (seenArrs[j] == arrPtr) { alreadySeen = true; break; }
        }
        if (alreadySeen) continue;
        if (seenArrCount < kMaxBoundBoneSlots) {
            seenArrs[seenArrCount++] = arrPtr;
        }

        BoneArrayFormat liveFmt = BoneArrayFormat::None;
        uint32_t nBones = 0;
        XMFLOAT3 originChunk{ 0.0f, 0.0f, 0.0f };
        const uint32_t maxCheck = slot.isStandaloneWeaponRig
            ? 64u
            : (std::min)(bind.boneCount, static_cast<uint32_t>(kMaxSkeletonBones));
        const uint32_t minReqBones = slot.isStandaloneWeaponRig ? 4u : 16u;

        // Wave 3.1 写指纹幂等缓存：对比上次写入的原始字节哨兵 (Wep_Root/RightHand/LeftHand)，
        // 若 Ant 尚未刷新数组则直接复用未篡改原版骨骼 origBones；若 Ant 已写出新原版姿态则哨兵失配并自动捕获新原版快照！
        bool hitFingerprintCache = false;
        size_t matchedCacheIdx = kMaxBoundBoneSlots;
        for (size_t c = 0; c < kMaxBoundBoneSlots; ++c) {
            const TickOrigBoneCacheEntry& ent = scBuf.tickCache[c];
            if (ent.arrPtr == arrPtr && ent.hasWrittenFingerprint && ent.sentinelCount > 0 &&
                ent.nBones >= minReqBones && ent.nBones <= maxCheck &&
                ent.writtenElemSize > 0 && ent.writtenElemSize <= 64)
            {
                bool allMatch = true;
                if (IsChunkOriginFormat(ent.fmt)) {
                    FbQuatTransform b0{};
                    if (!SafeReadMem(arrPtr, &b0, sizeof(b0)) ||
                        b0.transAndScale.x != ent.originChunk.x ||
                        b0.transAndScale.y != ent.originChunk.y ||
                        b0.transAndScale.z != ent.originChunk.z)
                    {
                        allMatch = false;
                    }
                }
                for (uint32_t si = 0; allMatch && si < ent.sentinelCount; ++si) {
                    const int32_t bIdx = ent.sentinelIdx[si];
                    if (bIdx < 0 || bIdx >= static_cast<int32_t>(ent.nBones)) {
                        allMatch = false;
                        break;
                    }
                    uint8_t liveRaw[64]{};
                    if (!SafeReadMem(arrPtr + static_cast<size_t>(bIdx) * ent.writtenElemSize, liveRaw, ent.writtenElemSize) ||
                        std::memcmp(liveRaw, ent.writtenRawBytes[si], ent.writtenElemSize) != 0)
                    {
                        allMatch = false;
                        break;
                    }
                }
                if (allMatch) {
                    liveFmt = ent.fmt;
                    nBones = ent.nBones;
                    originChunk = ent.originChunk;
                    std::memcpy(scBuf.origBones, ent.origBones, nBones * sizeof(FbQuatTransform));
                    hitFingerprintCache = true;
                    matchedCacheIdx = c;
                    break;
                }
            }
        }

        if (!hitFingerprintCache) {
            if (IsChunkOriginFormat(slot.format)) {
                if (ValidateChunkOriginQuat32(arrPtr, maxCheck, snap.hmdPosF, &originChunk)) {
                    liveFmt = BoneArrayFormat::ChunkOriginQuat32;
                }
            } else if (slot.isStandaloneWeaponRig) {
                liveFmt = ClassifyStandaloneWeaponBoneArray(arrPtr, snap.hmdPosF, snap.fgOriginF, snap.hasFgOrigin);
                if (liveFmt == BoneArrayFormat::None) liveFmt = slot.format;
            } else {
                liveFmt = ClassifyBoneArray(arrPtr, snap.hmdPosF, snap.fgOriginF, snap.hasFgOrigin, bind, mpPtr);
            }
            if (liveFmt == BoneArrayFormat::None) {
                continue;
            }
            if (IsFgOriginFormat(liveFmt) && !snap.hasFgOrigin) {
                continue;
            }
            if (IsSkinningFormat(liveFmt) && (!mpPtr || !mpPtr->valid)) {
                continue;
            }

            nBones = MeasureContiguousBones(arrPtr, liveFmt, snap.hmdPosF, snap.fgOriginF, snap.hasFgOrigin, mpPtr, maxCheck);
            if (nBones < minReqBones) continue;

            const bool isLinearRead = IsLinear64Format(liveFmt);
            const bool isFgRead = IsFgOriginFormat(liveFmt);
            const bool isSkinRead = IsSkinningFormat(liveFmt);
            const bool isChunkRead = IsChunkOriginFormat(liveFmt);

            if (isLinearRead) {
                if (!SafeReadMem(arrPtr, scBuf.rawMats, nBones * sizeof(XMFLOAT4X4))) continue;
                for (uint32_t i = 0; i < nBones; ++i) {
                    bool isZero = false;
                    if (!IsOrthonormalOrZeroScale3x3(scBuf.rawMats[i], isZero) || isZero) {
                        const float px = scBuf.rawMats[i]._41 + (isFgRead ? snap.fgOriginF.x : 0.0f);
                        const float py = scBuf.rawMats[i]._42 + (isFgRead ? snap.fgOriginF.y : 0.0f);
                        const float pz = scBuf.rawMats[i]._43 + (isFgRead ? snap.fgOriginF.z : 0.0f);
                        scBuf.origBones[i].transAndScale = XMFLOAT4(px, py, pz, 0.0f);
                        scBuf.origBones[i].rotation = XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f);
                        continue;
                    }
                    XMMATRIX m = LoadAffineLinearTransform(scBuf.rawMats[i]);
                    if (isSkinRead) {
                        m = XMMatrixMultiply(LoadAffineLinearTransform(mpPtr->modelPose[i]), m);
                    }
                    XMFLOAT3 p3{};
                    XMStoreFloat3(&p3, m.r[3]);
                    if (isFgRead) {
                        p3.x += snap.fgOriginF.x;
                        p3.y += snap.fgOriginF.y;
                        p3.z += snap.fgOriginF.z;
                    }
                    scBuf.origBones[i].transAndScale = XMFLOAT4(p3.x, p3.y, p3.z, 1.0f);
                    XMStoreFloat4(&scBuf.origBones[i].rotation, XMQuaternionNormalize(XMQuaternionRotationMatrix(m)));
                }
            } else {
                if (!SafeReadMem(arrPtr, scBuf.origBones, nBones * sizeof(FbQuatTransform))) continue;
                if (isChunkRead) {
                    // bone[0] = originChunk (保持原值严禁修改!); i = 1..nBones-1 重建为世界空间
                    originChunk = XMFLOAT3(
                        scBuf.origBones[0].transAndScale.x,
                        scBuf.origBones[0].transAndScale.y,
                        scBuf.origBones[0].transAndScale.z);
                    bind.lastOriginChunk = originChunk;
                    for (uint32_t i = 1; i < nBones; ++i) {
                        if (!std::isfinite(scBuf.origBones[i].transAndScale.w) ||
                            !FrostbiteWeaponBridge::IsNativeZeroScaleBone(scBuf.origBones[i].transAndScale.w))
                        {
                            scBuf.origBones[i].transAndScale.x += originChunk.x;
                            scBuf.origBones[i].transAndScale.y += originChunk.y;
                            scBuf.origBones[i].transAndScale.z += originChunk.z;
                        }
                    }
                } else if (isFgRead) {
                    for (uint32_t i = 0; i < nBones; ++i) {
                        if (!FrostbiteWeaponBridge::IsNativeZeroScaleBone(scBuf.origBones[i].transAndScale.w)) {
                            scBuf.origBones[i].transAndScale.x += snap.fgOriginF.x;
                            scBuf.origBones[i].transAndScale.y += snap.fgOriginF.y;
                            scBuf.origBones[i].transAndScale.z += snap.fgOriginF.z;
                        }
                    }
                }
            }

            // 分配或复用写指纹缓存槽位
            size_t cacheIdx = sIdx % kMaxBoundBoneSlots;
            for (size_t c = 0; c < kMaxBoundBoneSlots; ++c) {
                if (scBuf.tickCache[c].arrPtr == arrPtr || scBuf.tickCache[c].arrPtr == 0) {
                    cacheIdx = c;
                    break;
                }
            }
            matchedCacheIdx = cacheIdx;
            TickOrigBoneCacheEntry& dst = scBuf.tickCache[cacheIdx];
            dst.arrPtr = arrPtr;
            dst.fmt = liveFmt;
            dst.nBones = nBones;
            dst.originChunk = originChunk;
            dst.hasWrittenFingerprint = false;
            dst.wasFull1pHidden = false;
            dst.sentinelCount = 0;
            std::memcpy(dst.origBones, scBuf.origBones, nBones * sizeof(FbQuatTransform));
        }

        slot.lastNBones = nBones;
        slot.format = liveFmt;

        if (logFirstForSoldier) {
            firstSlotLog << " " << slot.sourceTag << ":" << BoneFormatTag(liveFmt)
                         << (slot.isStandaloneWeaponRig ? "(WepRig)" : "")
                         << "(nBones=" << nBones << "/" << maxCheck << ")";
            loggedAnySlot = true;
        }

        const bool isLinear64 = IsLinear64Format(liveFmt);
        const bool isFgWrite = IsFgOriginFormat(liveFmt);
        const bool isSkinWrite = IsSkinningFormat(liveFmt);
        const bool isChunkWrite = IsChunkOriginFormat(liveFmt);
        const bool hideAll1pThisPass =
            g_hideAll1pForCurrentRenderPass.load(std::memory_order_acquire) && snap.poseValid;

        std::memcpy(scBuf.outBones, scBuf.origBones, nBones * sizeof(FbQuatTransform));
        std::memset(scBuf.dirty, 0, nBones * sizeof(bool));

        // 若上一眼 Pass 曾开启全前景隐藏 (wasFull1pHidden)，切换到裸眼 Pass 时先把全部非原生零缩放骨标记为 dirty，
        // 确保上一 Pass 微缩收束过的任意辅助骨/挂件骨 100% 从未篡改 origBones 或本 Pass IK/6DoF 结果完整还原至 arrPtr 与 skin48！
        if (!hideAll1pThisPass &&
            hitFingerprintCache &&
            matchedCacheIdx < kMaxBoundBoneSlots &&
            scBuf.tickCache[matchedCacheIdx].wasFull1pHidden)
        {
            const uint32_t restoreStart = isChunkWrite ? 1u : 0u;
            for (uint32_t i = restoreStart; i < nBones; ++i) {
                if (!FrostbiteWeaponBridge::IsNativeZeroScaleBone(scBuf.origBones[i].transAndScale.w)) {
                    scBuf.dirty[i] = true;
                }
            }
        }

        auto inBounds = [&](int32_t idx) noexcept -> bool {
            return idx >= 0 && idx < static_cast<int32_t>(nBones);
        };

        // Wave 11.3: 开镜眼 Pass 全 1P 前景（枪身 + 双臂 + 手指 + 挂件）非奇异微缩放收束至头显后下方 neckTuckWorld，
        //   彻底消除开镜画面中枪身/水冷套筒/拉机柄贴脸遮挡准星，同时不破坏 origBones 缓存供另一只裸眼 100% 正常渲染！
        if (hideAll1pThisPass) {
            // 即便当前 Pass 隐藏 1P 枪模，仍从 origBones 预计算并发布护木世界锚点供下帧双手持枪判定
            if (!slot.isStandaloneWeaponRig && !snap.isTrenchPeriscopeOrBinoculars && wepAlpha > 0.001f) {
                int32_t rootIdx = inBounds(bind.idxWeaponRoot) ? bind.idxWeaponRoot : bind.idxRightHand;
                if (inBounds(rootIdx) && scBuf.origBones[rootIdx].transAndScale.w <= 0.01f &&
                    inBounds(bind.idxRightHand) && scBuf.origBones[bind.idxRightHand].transAndScale.w > 0.01f)
                {
                    rootIdx = bind.idxRightHand;
                }
                if (inBounds(rootIdx) && scBuf.origBones[rootIdx].transAndScale.w > 0.01f &&
                    inBounds(bind.idxIkLeftHand) && scBuf.origBones[bind.idxIkLeftHand].transAndScale.w > 0.01f)
                {
                    int32_t gripIdx = rootIdx;
                    if (inBounds(bind.idxIkRightHand) && scBuf.origBones[bind.idxIkRightHand].transAndScale.w > 0.01f) {
                        gripIdx = bind.idxIkRightHand;
                    } else if (inBounds(bind.idxRightHand) && scBuf.origBones[bind.idxRightHand].transAndScale.w > 0.01f) {
                        gripIdx = bind.idxRightHand;
                    }
                    const XMVECTOR origWepQ = XMQuaternionNormalize(XMLoadFloat4(&scBuf.origBones[rootIdx].rotation));
                    const XMMATRIX origWepRotM = XMMatrixRotationQuaternion(origWepQ);
                    const XMMATRIX rotDelta = XMMatrixMultiply(XMMatrixTranspose(origWepRotM), targetWepRotM);
                    const auto& gp = scBuf.origBones[gripIdx].transAndScale;
                    const XMMATRIX deltaWepTmp = XMMatrixMultiply(
                        XMMatrixMultiply(XMMatrixTranslation(-gp.x, -gp.y, -gp.z), rotDelta),
                        XMMatrixTranslation(snap.fbWeaponMat._41, snap.fbWeaponMat._42, snap.fbWeaponMat._43));
                    const XMMATRIX fgM = XMMatrixMultiply(MatrixFromQuatTransform(scBuf.origBones[bind.idxIkLeftHand]), deltaWepTmp);
                    XMFLOAT3 liveFgPos{};
                    XMStoreFloat3(&liveFgPos, fgM.r[3]);
                    PublishLiveForegrip(snap.soldierPtr, liveFgPos);
                }
            }

            const uint32_t startIdx = isChunkWrite ? 1u : 0u;
            uint32_t locHidden = 0;
            for (uint32_t i = startIdx; i < nBones; ++i) {
                if (FrostbiteWeaponBridge::IsNativeZeroScaleBone(scBuf.origBones[i].transAndScale.w)) continue;
                scBuf.outBones[i].transAndScale = XMFLOAT4(
                    neckTuckWorld.x, neckTuckWorld.y, neckTuckWorld.z,
                    FrostbiteWeaponBridge::kTorsoHideMicroScale);
                scBuf.dirty[i] = true;
                ++locHidden;
            }
            if (locHidden > 0) {
                anyTorsoHidden = true;
                hiddenCount = (std::max)(hiddenCount, locHidden);
            }
        }
        // 独立 1P 武器刚体骨架槽位 (ActiveWep / WepAnt 专属)：整棵武器骨架按 deltaWep = inv(origBone0) * fbWepM 刚体跟随 6DoF！
        else if (slot.isStandaloneWeaponRig) {
            if (wepAlpha > 0.001f) {
                int32_t rootIdx = -1;
                for (uint32_t i = 0; i < nBones; ++i) {
                    if (scBuf.origBones[i].transAndScale.w > 0.01f) {
                        rootIdx = static_cast<int32_t>(i);
                        break;
                    }
                }
                if (inBounds(rootIdx)) {
                    const XMMATRIX origRootM = MatrixFromQuatTransform(scBuf.origBones[rootIdx]);
                    const XMMATRIX invOrigRoot = XMMatrixInverse(nullptr, origRootM);
                    const XMMATRIX deltaWep = XMMatrixMultiply(invOrigRoot, fbWepM);
                    uint32_t locWep = 0;
                    for (uint32_t i = 0; i < nBones; ++i) {
                        if (scBuf.origBones[i].transAndScale.w <= 0.01f) continue;
                        const XMMATRIX oM = MatrixFromQuatTransform(scBuf.origBones[i]);
                        const XMMATRIX nM = XMMatrixMultiply(oM, deltaWep);
                        scBuf.outBones[i] = BlendQuatTransform(
                            scBuf.origBones[i], nM.r[3], XMQuaternionNormalize(XMQuaternionRotationMatrix(nM)), wepAlpha);
                        scBuf.dirty[i] = true;
                        ++locWep;
                    }
                    if (locWep > 0) {
                        anyWepOverridden = true;
                        wepCount = (std::max)(wepCount, locWep);
                    }
                }
            }
        } else {
            // 1. Wave 3.4 非奇异微缩放躯干/骨盆/下肢/头颈全隐藏（仅在 1P VR 有效姿态下执行，严禁触碰 0..6 根骨与原生零缩放骨！）：
            //    将全部 kRoleTorsoHide 骨 (1P 159-骨共 36 根: Hips(7)/Spine..Spine2/Left+Right Legs/SpineX*/Neck..HeadProp)
            //    以正非奇异微缩放 kTorsoHideMicroScale = 0.002f (det = 8e-9 > 0，绝不使用 0.0f 退化矩阵！)
            //    同步收束至跟随 HMD 移动的 neckTuckWorld，同时写入 m_50 (CQ32) 与 m_48 (Skin48)，彻底消除 Roomscale 走动悬浮空壳！
            if (snap.hide1pTorsoMesh && snap.poseValid) {
                uint32_t locHidden = 0;
                for (uint32_t i = 1; i < nBones; ++i) {
                    if (bind.boneRole[i] == kRoleTorsoHide) {
                        if (FrostbiteWeaponBridge::IsNativeZeroScaleBone(scBuf.origBones[i].transAndScale.w)) continue;
                        scBuf.outBones[i].transAndScale = XMFLOAT4(
                            neckTuckWorld.x, neckTuckWorld.y, neckTuckWorld.z,
                            FrostbiteWeaponBridge::kTorsoHideMicroScale);
                        scBuf.dirty[i] = true;
                        ++locHidden;
                    }
                }
                if (locHidden > 0) {
                    anyTorsoHidden = true;
                    hiddenCount = (std::max)(hiddenCount, locHidden);
                }
            }

            // 2. 全 6DoF 1P 武器骨骼子树（以 IK_Joint_RightHand(139)/RightHand(85) 握把为枢轴 + Wep_Root(115) 为朝向基准！）
            XMMATRIX deltaWep = XMMatrixIdentity();
            bool hasDeltaWep = false;
            if (wepAlpha > 0.001f) {
                int32_t rootIdx = inBounds(bind.idxWeaponRoot) ? bind.idxWeaponRoot : bind.idxRightHand;
                if (inBounds(rootIdx) && scBuf.origBones[rootIdx].transAndScale.w <= 0.01f &&
                    inBounds(bind.idxRightHand) && scBuf.origBones[bind.idxRightHand].transAndScale.w > 0.01f)
                {
                    rootIdx = bind.idxRightHand;
                }
                if (inBounds(rootIdx) && scBuf.origBones[rootIdx].transAndScale.w > 0.01f) {
                    int32_t gripIdx = rootIdx;
                    if (inBounds(bind.idxIkRightHand) && scBuf.origBones[bind.idxIkRightHand].transAndScale.w > 0.01f) {
                        gripIdx = bind.idxIkRightHand;
                    } else if (inBounds(bind.idxRightHand) && scBuf.origBones[bind.idxRightHand].transAndScale.w > 0.01f) {
                        gripIdx = bind.idxRightHand;
                    }

                    const XMVECTOR origWepQ = XMQuaternionNormalize(XMLoadFloat4(&scBuf.origBones[rootIdx].rotation));
                    const XMMATRIX origWepRotM = XMMatrixRotationQuaternion(origWepQ);
                    const XMMATRIX rotDelta = XMMatrixMultiply(XMMatrixTranspose(origWepRotM), targetWepRotM);

                    const auto& gp = scBuf.origBones[gripIdx].transAndScale;
                    const XMMATRIX toOrigin = XMMatrixTranslation(-gp.x, -gp.y, -gp.z);
                    const XMMATRIX toTarget = XMMatrixTranslation(snap.fbWeaponMat._41, snap.fbWeaponMat._42, snap.fbWeaponMat._43);
                    deltaWep = XMMatrixMultiply(XMMatrixMultiply(toOrigin, rotDelta), toTarget);
                    hasDeltaWep = true;

                    uint32_t locWep = 0;
                    for (uint32_t i = 1; i < nBones; ++i) {
                        if (bind.boneRole[i] == kRoleWeaponSubtree) {
                            if (scBuf.origBones[i].transAndScale.w <= 0.01f) continue;
                            const XMMATRIX oM = MatrixFromQuatTransform(scBuf.origBones[i]);
                            const XMMATRIX nM = XMMatrixMultiply(oM, deltaWep);
                            const XMVECTOR nPos = nM.r[3];
                            const XMVECTOR nQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(nM));
                            scBuf.outBones[i] = BlendQuatTransform(scBuf.origBones[i], nPos, nQuat, wepAlpha);
                            scBuf.dirty[i] = true;
                            ++locWep;
                        }
                    }
                    if (locWep > 0) {
                        anyWepOverridden = true;
                        wepCount = (std::max)(wepCount, locWep);
                    }

                    // 发布实时 1P 护木世界锚点 (IK_Joint_LeftHand(138) * deltaWep) 供下帧双手吸附距离判定！
                    if (inBounds(bind.idxIkLeftHand) && scBuf.origBones[bind.idxIkLeftHand].transAndScale.w > 0.01f) {
                        const XMMATRIX fgM = XMMatrixMultiply(MatrixFromQuatTransform(scBuf.origBones[bind.idxIkLeftHand]), deltaWep);
                        XMFLOAT3 liveFgPos{};
                        XMStoreFloat3(&liveFgPos, fgM.r[3]);
                        PublishLiveForegrip(snap.soldierPtr, liveFgPos);
                    }
                }
            }

            // 3. 零扭曲解析双骨手臂 IK + 武器锁定肩部前伸 (Wave 3.2: 绝不脱枪，腕部误差 < 0.01mm！)
            if (snap.enable1pArmIk && snap.poseValid) {
                auto solveAndApplyArm = [&](
                    int32_t idxSh, int32_t idxUpper, int32_t idxFore, int32_t idxHand,
                    uint8_t upperTwistRole, uint8_t foreTwistRole, uint8_t childRole,
                    const XMFLOAT3& virtSh, const XMFLOAT3& wristTarget, const XMFLOAT3& poleDir,
                    XMVECTOR targetHandQuat, float armAlpha, bool allowShoulderProtraction, TwoBoneArmIKResult& outIk)
                {
                    if (!inBounds(idxUpper) || !inBounds(idxFore) || !inBounds(idxHand)) return false;
                    if (scBuf.origBones[idxUpper].transAndScale.w <= 0.01f ||
                        scBuf.origBones[idxFore].transAndScale.w <= 0.01f ||
                        scBuf.origBones[idxHand].transAndScale.w <= 0.01f)
                    {
                        return false;
                    }

                    auto posOf = [&](int32_t idx) noexcept -> XMVECTOR {
                        const auto& p = scBuf.origBones[idx].transAndScale;
                        return XMVectorSet(p.x, p.y, p.z, 0.0f);
                    };
                    const XMVECTOR oUpperPos = posOf(idxUpper);
                    const XMVECTOR oForePos  = posOf(idxFore);
                    const XMVECTOR oHandPos  = posOf(idxHand);

                    const float liveL1 = std::clamp(XMVectorGetX(XMVector3Length(XMVectorSubtract(oForePos, oUpperPos))), 0.20f, 0.38f);
                    const float liveL2 = std::clamp(XMVectorGetX(XMVector3Length(XMVectorSubtract(oHandPos, oForePos))), 0.18f, 0.35f);
                    const XMFLOAT3 effVirtSh = allowShoulderProtraction
                        ? FrostbiteWeaponBridge::ComputeProtractedShoulderPos(virtSh, wristTarget, liveL1, liveL2, 0.995f)
                        : virtSh;
                    TwoBoneArmIKResult locIk = FrostbiteWeaponBridge::SolveTwoBoneArmIK(effVirtSh, wristTarget, poleDir, liveL1, liveL2);
                    if (!locIk.valid) return false;
                    outIk = locIk;

                    const XMVECTOR origUpperDir = XMVector3Normalize(XMVectorSubtract(oForePos, oUpperPos));
                    const XMVECTOR origForeDir  = XMVector3Normalize(XMVectorSubtract(oHandPos, oForePos));
                    const XMVECTOR oUpperQ = XMQuaternionNormalize(XMLoadFloat4(&scBuf.origBones[idxUpper].rotation));
                    const XMVECTOR oForeQ  = XMQuaternionNormalize(XMLoadFloat4(&scBuf.origBones[idxFore].rotation));
                    const XMVECTOR oHandQ  = XMQuaternionNormalize(XMLoadFloat4(&scBuf.origBones[idxHand].rotation));

                    const XMVECTOR foreDirV = XMVector3Normalize(XMLoadFloat3(&locIk.forearmDir));
                    const XMVECTOR swingU   = ShortestArcQuat(origUpperDir, XMLoadFloat3(&locIk.upperArmDir));
                    const XMVECTOR swingF   = ShortestArcQuat(origForeDir, foreDirV);
                    const XMVECTOR newUpperQ = XMQuaternionNormalize(XMQuaternionMultiply(oUpperQ, swingU));
                    const XMVECTOR baseForeQ = XMQuaternionNormalize(XMQuaternionMultiply(oForeQ, swingF));

                    // 解剖学零位移前臂旋前/旋后 (Pronation/Supination) 轴向扭转分配：
                    // 仅绕肘->腕轴线 foreDirV 提取与 targetHandQuat 之间的轴向滚转（腕/肘坐标误差严格为 0.000mm！），
                    // 由前臂吸收 55%、袖口扭转辅助骨 (foreTwistRole) 吸收 85%，彻底消除竖握潜望镜或转腕时的袖口/手套麻花扭曲！
                    const XMVECTOR normTargetHandQ = XMQuaternionNormalize(targetHandQuat);
                    const XMVECTOR handDeltaWorldQ = XMQuaternionMultiply(XMQuaternionConjugate(oHandQ), normTargetHandQ);
                    const XMVECTOR idealForeQ      = XMQuaternionNormalize(XMQuaternionMultiply(oForeQ, handDeltaWorldQ));
                    XMVECTOR qResidualWorld        = XMQuaternionMultiply(XMQuaternionConjugate(baseForeQ), idealForeQ);
                    if (XMVectorGetW(qResidualWorld) < 0.0f) {
                        qResidualWorld = XMVectorNegate(qResidualWorld);
                    }
                    const float twistProj = XMVectorGetX(XMVector3Dot(qResidualWorld, foreDirV));
                    const float twistW    = XMVectorGetW(qResidualWorld);
                    const float twistNorm = std::sqrt(twistProj * twistProj + twistW * twistW);
                    float foreTwistRad = 0.0f;
                    if (std::isfinite(twistNorm) && twistNorm > 1e-4f) {
                        foreTwistRad = std::clamp(
                            2.0f * std::atan2(twistProj / twistNorm, twistW / twistNorm),
                            -1.35f, 1.35f);
                    }
                    const XMVECTOR newForeQ = (std::fabs(foreTwistRad) > 1e-4f)
                        ? XMQuaternionNormalize(XMQuaternionMultiply(baseForeQ, XMQuaternionRotationNormal(foreDirV, 0.55f * foreTwistRad)))
                        : baseForeQ;
                    const XMVECTOR cuffForeQ = (std::fabs(foreTwistRad) > 1e-4f)
                        ? XMQuaternionNormalize(XMQuaternionMultiply(baseForeQ, XMQuaternionRotationNormal(foreDirV, 0.85f * foreTwistRad)))
                        : baseForeQ;

                    const XMVECTOR shV    = XMLoadFloat3(&locIk.shoulderPos);
                    const XMVECTOR elbowV = XMLoadFloat3(&locIk.elbowPos);
                    const XMVECTOR wristV = XMLoadFloat3(&locIk.wristPos);

                    if (inBounds(idxSh) && idxSh > 0 && scBuf.origBones[idxSh].transAndScale.w > 0.01f) {
                        scBuf.outBones[idxSh] = BlendQuatTransform(scBuf.origBones[idxSh], shV, XMLoadFloat4(&scBuf.origBones[idxSh].rotation), armAlpha);
                        scBuf.dirty[idxSh] = true;
                    }
                    scBuf.outBones[idxUpper] = BlendQuatTransform(scBuf.origBones[idxUpper], shV, newUpperQ, armAlpha);
                    scBuf.outBones[idxFore]  = BlendQuatTransform(scBuf.origBones[idxFore], elbowV, newForeQ, armAlpha);
                    scBuf.outBones[idxHand]  = BlendQuatTransform(scBuf.origBones[idxHand], wristV, normTargetHandQ, armAlpha);
                    scBuf.dirty[idxUpper] = scBuf.dirty[idxFore] = scBuf.dirty[idxHand] = true;

                    // 同步变换上臂/前臂袖口扭转辅助骨与手指/手持挂点，彻底消除袖口拉伸与手指漂移
                    const FbQuatTransform cuffForeBone = BlendQuatTransform(scBuf.origBones[idxFore], elbowV, cuffForeQ, armAlpha);
                    const XMMATRIX deltaUpper = XMMatrixMultiply(
                        XMMatrixInverse(nullptr, MatrixFromQuatTransform(scBuf.origBones[idxUpper])),
                        MatrixFromQuatTransform(scBuf.outBones[idxUpper]));
                    const XMMATRIX deltaForeTwist = XMMatrixMultiply(
                        XMMatrixInverse(nullptr, MatrixFromQuatTransform(scBuf.origBones[idxFore])),
                        MatrixFromQuatTransform(cuffForeBone));
                    const XMMATRIX deltaHand = XMMatrixMultiply(
                        XMMatrixInverse(nullptr, MatrixFromQuatTransform(scBuf.origBones[idxHand])),
                        MatrixFromQuatTransform(scBuf.outBones[idxHand]));

                    for (uint32_t i = 1; i < nBones; ++i) {
                        const uint8_t role = bind.boneRole[i];
                        if (role == upperTwistRole || role == foreTwistRole || role == childRole) {
                            if (scBuf.origBones[i].transAndScale.w <= 0.01f) continue;
                            const XMMATRIX& deltaM = (role == childRole) ? deltaHand
                                                   : (role == foreTwistRole ? deltaForeTwist : deltaUpper);
                            const XMMATRIX oM = MatrixFromQuatTransform(scBuf.origBones[i]);
                            const XMMATRIX nM = XMMatrixMultiply(oM, deltaM);
                            scBuf.outBones[i] = BlendQuatTransform(
                                scBuf.origBones[i], nM.r[3], XMQuaternionNormalize(XMQuaternionRotationMatrix(nM)), 1.0f);
                            scBuf.dirty[i] = true;
                        }
                    }
                    return true;
                };

                // 右臂：保留原版 RightHand(85) 相对枪把精确轴向，乘以 deltaWep 实现 100% 零腕部扭曲 + 始终开启肩部前伸绝不脱枪！
                XMFLOAT3 effRightWrist = rHandTargetF;
                XMVECTOR effRightQuat = fbWepQuat;
                if (hasDeltaWep && inBounds(bind.idxRightHand) && scBuf.origBones[bind.idxRightHand].transAndScale.w > 0.01f) {
                    const XMMATRIX rHandMoved = XMMatrixMultiply(MatrixFromQuatTransform(scBuf.origBones[bind.idxRightHand]), deltaWep);
                    XMStoreFloat3(&effRightWrist, rHandMoved.r[3]);
                    effRightQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(rHandMoved));
                }
                const bool rOk = solveAndApplyArm(
                    bind.idxRightShoulder, bind.idxRightArm, bind.idxRightForeArm, bind.idxRightHand,
                    kRoleRightUpperTwist, kRoleRightForeTwist, kRoleRightHandChild,
                    rShoulderF, effRightWrist, rElbowPole, effRightQuat, 1.0f, true, rIK);

                // 左臂：
                //   - 双手握持护木: 使用 orig[IK_Joint_LeftHand(138)] * deltaWep + 开启肩部前伸 (零腕部扭曲且全伸展绝不脱护木);
                //   - 单手自由左手: 使用 VR 左手柄位置 + 实锤 LeftHand(39) 精确基底 (物理脱离枪身、零扭曲);
                //   - 换弹/拉栓期间: 通过 leftVrAlpha 平滑回吸至 orig[LeftHand(39)] * deltaWep + 开启肩部前伸!
                bool lOk = false;
                XMFLOAT3 effLeftWrist = freeLeftPos;
                XMVECTOR effLeftQuat = freeLeftQuat;
                bool runLeftArm = false;
                const bool protractLeftArm = !snap.isTrenchPeriscopeOrBinoculars &&
                    (snap.isTwoHandedGripping || leftVrAlpha < 0.999f || !snap.isLeftHandTracked);

                // 战壕潜望镜/望远镜为纯单手竖持无换弹配备：严禁将原版双手握持动画中的 LeftHand(39) * deltaWep 拉回潜望镜镜身，杜绝左臂穿入潜望镜扭曲！
                bool hasWepReloadLeft = false;
                XMVECTOR wepReloadPosV = XMVectorZero();
                XMVECTOR wepReloadQuat = freeLeftQuat;
                if (!snap.isTrenchPeriscopeOrBinoculars &&
                    hasDeltaWep && inBounds(bind.idxLeftHand) && scBuf.origBones[bind.idxLeftHand].transAndScale.w > 0.01f)
                {
                    const XMMATRIX relM = XMMatrixMultiply(MatrixFromQuatTransform(scBuf.origBones[bind.idxLeftHand]), deltaWep);
                    wepReloadPosV = relM.r[3];
                    wepReloadQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(relM));
                    hasWepReloadLeft = true;
                }

                bool hasWepGripLeft = false;
                XMVECTOR wepGripPosV = XMVectorZero();
                XMVECTOR wepGripQuat = freeLeftQuat;
                const int32_t fgBoneIdx = (inBounds(bind.idxIkLeftHand) && scBuf.origBones[bind.idxIkLeftHand].transAndScale.w > 0.01f)
                    ? bind.idxIkLeftHand : bind.idxLeftHand;
                if (!snap.isTrenchPeriscopeOrBinoculars &&
                    hasDeltaWep && inBounds(fgBoneIdx) && scBuf.origBones[fgBoneIdx].transAndScale.w > 0.01f)
                {
                    const XMMATRIX gripM = XMMatrixMultiply(MatrixFromQuatTransform(scBuf.origBones[fgBoneIdx]), deltaWep);
                    wepGripPosV = gripM.r[3];
                    wepGripQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(gripM));
                    hasWepGripLeft = true;
                }

                if (!snap.isTrenchPeriscopeOrBinoculars && snap.isTwoHandedGripping) {
                    if (hasWepGripLeft) {
                        if (leftVrAlpha < 0.999f && hasWepReloadLeft) {
                            XMStoreFloat3(&effLeftWrist, XMVectorLerp(wepReloadPosV, wepGripPosV, leftVrAlpha));
                            effLeftQuat = XMQuaternionNormalize(XMQuaternionSlerp(wepReloadQuat, wepGripQuat, leftVrAlpha));
                        } else {
                            XMStoreFloat3(&effLeftWrist, wepGripPosV);
                            effLeftQuat = wepGripQuat;
                        }
                    } else {
                        effLeftWrist = lHandTargetF;
                        effLeftQuat = fbWepQuat;
                    }
                    runLeftArm = true;
                } else if (snap.isLeftHandTracked) {
                    if (leftVrAlpha < 0.999f && hasWepReloadLeft) {
                        XMStoreFloat3(&effLeftWrist, XMVectorLerp(wepReloadPosV, XMLoadFloat3(&freeLeftPos), leftVrAlpha));
                        effLeftQuat = XMQuaternionNormalize(XMQuaternionSlerp(wepReloadQuat, freeLeftQuat, leftVrAlpha));
                    } else {
                        effLeftWrist = freeLeftPos;
                        effLeftQuat = freeLeftQuat;
                    }
                    runLeftArm = true;
                } else if (snap.isTrenchPeriscopeOrBinoculars) {
                    // 左手柄未追踪时将左手自然垂放于身体左下方视野外，绝不吸附到潜望镜镜身
                    effLeftWrist = XMFLOAT3(
                        lShoulderF.x - 0.06f * hmdRightF.x - 0.12f * hmdBackF.x,
                        lShoulderF.y - 0.44f,
                        lShoulderF.z - 0.06f * hmdRightF.z - 0.12f * hmdBackF.z);
                    effLeftQuat = freeLeftQuat;
                    runLeftArm = true;
                } else if (hasWepReloadLeft) {
                    XMStoreFloat3(&effLeftWrist, wepReloadPosV);
                    effLeftQuat = wepReloadQuat;
                    runLeftArm = true;
                }

                if (runLeftArm) {
                    lOk = solveAndApplyArm(
                        bind.idxLeftShoulder, bind.idxLeftArm, bind.idxLeftForeArm, bind.idxLeftHand,
                        kRoleLeftUpperTwist, kRoleLeftForeTwist, kRoleLeftHandChild,
                        lShoulderF, effLeftWrist, lElbowPole, effLeftQuat, 1.0f, protractLeftArm, lIK);
                }
                if (rOk || lOk) {
                    anyArmIk = true;
                }
            }
        }

        // 仅回写被修改且在动态测长 nBones 内的安全槽位（CQ32 铁律: 绝不覆写 bone[0] originChunk！）
        const float offX = isChunkWrite ? originChunk.x : (isFgWrite ? snap.fgOriginF.x : 0.0f);
        const float offY = isChunkWrite ? originChunk.y : (isFgWrite ? snap.fgOriginF.y : 0.0f);
        const float offZ = isChunkWrite ? originChunk.z : (isFgWrite ? snap.fgOriginF.z : 0.0f);
        const size_t elemSize = isLinear64 ? sizeof(XMFLOAT4X4) : sizeof(FbQuatTransform);

        // Wave 3.2 实锤修复 1P 士兵手臂蒙皮同步：
        //   FillArmsMeshCmd (+0x606CE00) 经由 ant1+0x50::vt[1] (+0xBD64F0 -> +0x612D440) 读取 ant1_1A0+0x48 (159*48B 转置 3x4 GPU 蒙皮调色板)
        //   直接 memcpy 至 meshRenderCmd+0x58！因此必须将所有脏骨 i>=1 按 InvModelPose[i] * BoneRel[i] 同步回写至 ant1_1A0+0x48！
        uintptr_t skin48Arr = 0;
        bool writeSkin48 = false;
        if (isChunkWrite && !slot.isStandaloneWeaponRig && bind.ant1AnchorPtr != 0 && mpPtr && mpPtr->valid) {
            uintptr_t cand48 = 0;
            if (SafeReadMem(bind.ant1AnchorPtr + kOffAnt1_1A0Skin48, &cand48, sizeof(cand48)) &&
                (cand48 & 0xF) == 0 &&
                !IsProtectedStaticBindPoseArr(cand48, bind) &&
                IsSafeHeapWriteTarget(cand48, static_cast<size_t>(nBones) * 48u))
            {
                float b0_48[12]{};
                if (SafeReadMem(cand48, b0_48, sizeof(b0_48))) {
                    const float r0LenSq = b0_48[0] * b0_48[0] + b0_48[1] * b0_48[1] + b0_48[2] * b0_48[2];
                    if (std::isfinite(r0LenSq) && r0LenSq >= 0.70f && r0LenSq <= 1.30f) {
                        skin48Arr = cand48;
                        writeSkin48 = true;
                    }
                }
            }
        }

        uint32_t skin48Written = 0;
        for (uint32_t i = 0; i < nBones; ++i) {
            if (!scBuf.dirty[i]) continue;
            if (isChunkWrite && i == 0) continue; // 铁律: 绝不修改 bone[0] (originChunk)
            const float wx = scBuf.outBones[i].transAndScale.x - offX;
            const float wy = scBuf.outBones[i].transAndScale.y - offY;
            const float wz = scBuf.outBones[i].transAndScale.z - offZ;
            if (isLinear64) {
                const float scVal = FrostbiteWeaponBridge::ClampSkin48Scale(
                    std::isfinite(scBuf.outBones[i].transAndScale.w) ? scBuf.outBones[i].transAndScale.w : 1.0f);
                XMMATRIX m = XMMatrixRotationQuaternion(XMQuaternionNormalize(XMLoadFloat4(&scBuf.outBones[i].rotation)));
                if (std::fabs(scVal - 1.0f) > 1e-4f) {
                    m.r[0] = XMVectorScale(m.r[0], scVal);
                    m.r[1] = XMVectorScale(m.r[1], scVal);
                    m.r[2] = XMVectorScale(m.r[2], scVal);
                }
                m.r[3] = XMVectorSet(wx, wy, wz, 1.0f);
                if (isSkinWrite) {
                    m = XMMatrixMultiply(LoadAffineLinearTransform(mpPtr->invModelPose[i]), m);
                }
                const XMFLOAT4X4 lt = StoreFrostbiteLinearTransform(m);
                SafeWriteMem(arrPtr + static_cast<size_t>(i) * sizeof(XMFLOAT4X4), &lt, sizeof(lt));
            } else {
                FbQuatTransform outQt = scBuf.outBones[i];
                outQt.transAndScale.x = wx;
                outQt.transAndScale.y = wy;
                outQt.transAndScale.z = wz;
                SafeWriteMem(arrPtr + static_cast<size_t>(i) * sizeof(FbQuatTransform), &outQt, sizeof(FbQuatTransform));

                if (writeSkin48 && i < mpPtr->boneCount) {
                    alignas(16) float m48[12]{};
                    FrostbiteWeaponBridge::BuildScaledSkin48(
                        mpPtr->invModelPose[i], outQt.rotation, XMFLOAT3(wx, wy, wz), outQt.transAndScale.w, m48);
                    if (SafeWriteMem(skin48Arr + static_cast<size_t>(i) * 48u, m48, sizeof(m48))) {
                        ++skin48Written;
                    }
                }
            }
        }
        if (skin48Written > 0) {
            g_skin48WriteTicks.fetch_add(1, std::memory_order_relaxed);
        }

        // 记录本次回写的原始字节哨兵指纹，供下次 vt[4] / PrepareViews / RefreshPostAnt 零漂移幂等识别
        if (matchedCacheIdx < kMaxBoundBoneSlots) {
            TickOrigBoneCacheEntry& dst = scBuf.tickCache[matchedCacheIdx];
            dst.writtenElemSize = elemSize;
            dst.sentinelCount = 0;
            const int32_t candSentinels[4] = { bind.idxWeaponRoot, bind.idxRightHand, bind.idxLeftHand, bind.idxNeck };
            for (int32_t sBone : candSentinels) {
                if (dst.sentinelCount >= 3u) break;
                if (sBone < 1 || sBone >= static_cast<int32_t>(nBones) || !scBuf.dirty[sBone]) continue;
                bool dup = false;
                for (uint32_t k = 0; k < dst.sentinelCount; ++k) {
                    if (dst.sentinelIdx[k] == sBone) { dup = true; break; }
                }
                if (dup) continue;
                if (SafeReadMem(arrPtr + static_cast<size_t>(sBone) * elemSize,
                                dst.writtenRawBytes[dst.sentinelCount], elemSize))
                {
                    dst.sentinelIdx[dst.sentinelCount++] = sBone;
                }
            }
            dst.hasWrittenFingerprint = (dst.sentinelCount > 0);
            dst.wasFull1pHidden = hideAll1pThisPass;
        }

        if (!slot.isStandaloneWeaponRig) {
            if (inBounds(bind.idxHead) && !FrostbiteWeaponBridge::IsNativeZeroScaleBone(scBuf.origBones[bind.idxHead].transAndScale.w)) {
                const auto& p = scBuf.origBones[bind.idxHead].transAndScale;
                tele.head = XMFLOAT3(p.x, p.y, p.z);
            }
            if (inBounds(bind.idxWeaponRoot) && !FrostbiteWeaponBridge::IsNativeZeroScaleBone(scBuf.outBones[bind.idxWeaponRoot].transAndScale.w)) {
                const auto& p = scBuf.outBones[bind.idxWeaponRoot].transAndScale;
                tele.weaponRoot = XMFLOAT3(p.x, p.y, p.z);
            }
        }
    }

    if (logFirstForSoldier && loggedAnySlot) {
        g_loggedFirstOverrideSoldier = snap.soldierPtr;
        bf1vr::Log(firstSlotLog.str());
    }

    tele.hiddenTorsoBoneCount = hiddenCount;
    tele.overriddenWeaponBoneCount = wepCount;
    tele.leftElbow = lIK.valid ? lIK.elbowPos : lShoulderF;
    tele.leftHand = lIK.valid ? lIK.wristPos : lHandTargetF;
    tele.rightElbow = rIK.valid ? rIK.elbowPos : rShoulderF;
    tele.rightHand = rIK.valid ? rIK.wristPos : rHandTargetF;
    PublishBoneTelemetry(tele);

    g_torsoHiddenActive.store(anyTorsoHidden, std::memory_order_relaxed);
    g_armIkActive.store(anyArmIk, std::memory_order_relaxed);
    g_weaponBoneOverrideActive.store(anyWepOverridden, std::memory_order_relaxed);
    if (anyTorsoHidden || anyArmIk || anyWepOverridden) {
        g_skeletonHookTicks.fetch_add(1, std::memory_order_relaxed);
    }
}

// =============================================================================
// Wave 4.2 / 15: 固定武器炮手身体隐藏 & 骑兵 310-骨前臂真 6DoF 手臂/武器 IK
//   - 非骑兵固定武器 (Vickers/Maxim/D1): 保持 LeftArm/RightArm 整臂原生动画，隐藏躯干/头颈/双腿，走离 >0.48m 自动隐藏；
//   - D5 战马骑兵 (ant3 310-骨):
//       1) 收束前实时提取 Head (回退 Neck) 动画世界坐标供马体三维空间低通眼位锚点使用；
//       2) 隐藏躯干、胸甲、领口、头颈、双腿及上臂 (LeftArm/RightArm)，彻底消除肩胸网格拉扯；
//       3) 仅保留 LeftForeArm/RightForeArm + 手掌 + 武器子树并执行真 6DoF 解析腕/肘 IK（马枪支持双手护木）！
// =============================================================================
enum MountedBoneRole : uint8_t {
    kMountedBoneSkip          = 0, // 根骨/轨迹/相机（严禁修改）
    kMountedBoneHide          = 1, // 躯干/领口/肩垫/头颈/骨盆/下肢/装具 -> 始终微缩放隐藏
    kMountedBoneUpperArm      = 2, // LeftArm / RightArm 及上臂扭转子骨 -> 固定武器保留原生；骑兵模式下微缩放隐藏
    kMountedBoneForeArm       = 3, // LeftForeArm / RightForeArm
    kMountedBoneForeTwist     = 4, // 前臂扭转子骨 (非 Hand 后代)
    kMountedBoneHand          = 5, // LeftHand / RightHand
    kMountedBoneHandChild     = 6, // 手指 / RightWeapon / LeftWeapon
    kMountedBoneWeaponSubtree = 7, // Wep_Root / Wep_* / IK_Joint_* / Connect
};

struct MountedSkeletonSlotBinding {
    uintptr_t antEntityPtr = 0;
    uintptr_t ant1A0Ptr = 0;
    uintptr_t skeletonAssetPtr = 0;
    uintptr_t skelHierarchyArr = 0;
    uintptr_t skelLocalPoseArr = 0;
    uintptr_t skelModelPoseArr = 0;
    uint32_t  boneCount = 0;
    bool      valid = false;
    bool      hasModelPose = false;
    int32_t   idxHead = -1;
    int32_t   idxNeck = -1;
    int32_t   idxLeftShoulder = -1;
    int32_t   idxLeftArm = -1;
    int32_t   idxLeftForeArm = -1;
    int32_t   idxLeftHand = -1;
    int32_t   idxIkLeftHand = -1;
    int32_t   idxRightShoulder = -1;
    int32_t   idxRightArm = -1;
    int32_t   idxRightForeArm = -1;
    int32_t   idxRightHand = -1;
    int32_t   idxIkRightHand = -1;
    int32_t   idxRightWeapon = -1;
    int32_t   idxWeaponRoot = -1;
    bool      hasCachedOrigBones = false;
    DirectX::XMFLOAT3 cachedOriginChunk{ 0.0f, 0.0f, 0.0f };
    bool      hasCachedHandInWepSpace = false;
    DirectX::XMFLOAT4 cachedHandInWepQuat{ 0.0f, 0.0f, 0.0f, 1.0f };
    std::array<int32_t, kMaxSkeletonBones> parentIdx{};
    std::array<uint8_t, kMaxSkeletonBones> boneRole{};
    std::array<uint8_t, kMaxSkeletonBones> boneSide{}; // 0=none, 1=left, 2=right
    std::unique_ptr<DirectX::XMFLOAT4X4[]> invModelPose;
    std::unique_ptr<FbQuatTransform[]> cachedOrigBones;
};

struct MountedBodyBindingState {
    uintptr_t soldierPtr = 0;
    uint32_t  lastProbeTick = 0;
    MountedSkeletonSlotBinding ant1{};
    MountedSkeletonSlotBinding ant3{};
};

struct MountedBoneScratchBuffers {
    FbQuatTransform curBones[kMaxSkeletonBones]{};
    FbQuatTransform origWorld[kMaxSkeletonBones]{};
    FbQuatTransform outWorld[kMaxSkeletonBones]{};
    bool            dirty[kMaxSkeletonBones]{};
};

std::mutex              g_mountedSkelMutex;
MountedBodyBindingState g_mountedSkelBinding{};
std::unique_ptr<MountedBoneScratchBuffers> g_mountedBoneScratch;

bool BindMountedSkeletonSlot(uintptr_t antEntityPtr, uintptr_t imgBase, MountedSkeletonSlotBinding& out) {
    using namespace DirectX;
    out = MountedSkeletonSlotBinding{};
    if (!antEntityPtr || !imgBase || !IsValidUserPtr(antEntityPtr)) return false;

    uintptr_t antVt = 0;
    if (!SafeReadMem(antEntityPtr, &antVt, sizeof(antVt)) || antVt != imgBase + kRvaClientAntAnimatableVTable) {
        return false;
    }

    uintptr_t ant1A0 = 0, vp1A0 = 0;
    if (!SafeReadMem(antEntityPtr + kOffAnt1_1A0, &ant1A0, sizeof(ant1A0)) || !IsValidUserPtr(ant1A0) ||
        !SafeReadMem(ant1A0, &vp1A0, sizeof(vp1A0)) || vp1A0 != imgBase + kRvaAnt1Sub1A0VTable)
    {
        return false;
    }

    uintptr_t skelPtr = 0;
    uint32_t metaBoneCount = 0;
    uintptr_t poseMeta = 0;
    if (SafeReadMem(ant1A0 + kOffAnt1_1A0PoseMeta, &poseMeta, sizeof(poseMeta)) && IsValidUserPtr(poseMeta)) {
        uintptr_t candSkel = 0;
        uint32_t candCnt = 0;
        if (SafeReadMem(poseMeta + 0x00, &candSkel, sizeof(candSkel)) &&
            SafeReadMem(poseMeta + 0x08, &candCnt, sizeof(candCnt)) &&
            candCnt >= 32u && candCnt <= kMaxSkeletonBones &&
            IsVerifiedSkeletonAssetPtr(candSkel, imgBase))
        {
            skelPtr = candSkel;
            metaBoneCount = candCnt;
        }
    }
    if (!skelPtr) {
        uintptr_t fallbackSkel = 0;
        if (SafeReadMem(antEntityPtr + kOffAnt1SkeletonAssetFallback, &fallbackSkel, sizeof(fallbackSkel)) &&
            IsVerifiedSkeletonAssetPtr(fallbackSkel, imgBase))
        {
            skelPtr = fallbackSkel;
        }
    }
    if (!skelPtr) return false;

    uintptr_t namesArr = 0, hierArr = 0, localArr = 0, modelArr = 0;
    if (!SafeReadMem(skelPtr + kOffSkeletonBoneNames, &namesArr, sizeof(namesArr)) || !IsValidUserPtr(namesArr)) {
        return false;
    }
    SafeReadMem(skelPtr + kOffSkeletonHierarchy, &hierArr, sizeof(hierArr));
    SafeReadMem(skelPtr + 0x30, &localArr, sizeof(localArr));
    SafeReadMem(skelPtr + 0x38, &modelArr, sizeof(modelArr));

    uint32_t rawCount = 0;
    uint32_t maxScan = (metaBoneCount >= 32u && metaBoneCount <= kMaxSkeletonBones)
        ? metaBoneCount
        : static_cast<uint32_t>(kMaxSkeletonBones);
    if (SafeReadMem(namesArr - 4, &rawCount, sizeof(rawCount)) && rawCount >= 32u && rawCount <= kMaxSkeletonBones) {
        maxScan = rawCount;
    }

    const bool hasHier = IsValidUserPtr(hierArr);
    out.parentIdx.fill(-1);
    out.boneRole.fill(kMountedBoneHide);
    out.boneSide.fill(0u);

    uint32_t validContiguous = 0;
    char nameBuf[64]{};
    bool isSkipName[kMaxSkeletonBones]{};
    bool isWepName[kMaxSkeletonBones]{};
    bool isConnectName[kMaxSkeletonBones]{};
    int32_t exactHeadIdx = -1;
    int32_t exactNeckIdx = -1;
    int32_t fallbackWeaponRoot = -1;

    for (uint32_t i = 0; i < maxScan; ++i) {
        uintptr_t pName = 0;
        if (!SafeReadMem(namesArr + i * sizeof(uintptr_t), &pName, sizeof(pName))) break;
        if (!ReadAsciiBoneName(pName, nameBuf, sizeof(nameBuf))) break;

        int32_t pParent = -1;
        if (hasHier) {
            if (!SafeReadMem(hierArr + i * sizeof(int32_t), &pParent, sizeof(pParent))) break;
            if (i == 0) {
                if (pParent != -1) break;
            } else if (pParent < -1 || pParent >= static_cast<int32_t>(i)) {
                break;
            }
            out.parentIdx[i] = pParent;
        }
        ++validContiguous;

        if (std::strcmp(nameBuf, "Head") == 0) exactHeadIdx = static_cast<int32_t>(i);
        if (out.idxHead < 0 && ContainsAsciiInsensitive(nameBuf, "Head") && !ContainsAsciiInsensitive(nameBuf, "Wep_")) {
            out.idxHead = static_cast<int32_t>(i);
        }
        if (std::strcmp(nameBuf, "Neck") == 0) exactNeckIdx = static_cast<int32_t>(i);
        if (out.idxNeck < 0 && ContainsAsciiInsensitive(nameBuf, "Neck")) {
            out.idxNeck = static_cast<int32_t>(i);
        }
        if (out.idxLeftShoulder < 0 && std::strcmp(nameBuf, "LeftShoulder") == 0)   out.idxLeftShoulder = static_cast<int32_t>(i);
        if (out.idxLeftArm < 0 && std::strcmp(nameBuf, "LeftArm") == 0)             out.idxLeftArm = static_cast<int32_t>(i);
        if (out.idxLeftForeArm < 0 && std::strcmp(nameBuf, "LeftForeArm") == 0)     out.idxLeftForeArm = static_cast<int32_t>(i);
        if (out.idxLeftHand < 0 && std::strcmp(nameBuf, "LeftHand") == 0)           out.idxLeftHand = static_cast<int32_t>(i);
        if (out.idxIkLeftHand < 0 && std::strcmp(nameBuf, "IK_Joint_LeftHand") == 0)   out.idxIkLeftHand = static_cast<int32_t>(i);
        if (out.idxRightShoulder < 0 && std::strcmp(nameBuf, "RightShoulder") == 0) out.idxRightShoulder = static_cast<int32_t>(i);
        if (out.idxRightArm < 0 && std::strcmp(nameBuf, "RightArm") == 0)           out.idxRightArm = static_cast<int32_t>(i);
        if (out.idxRightForeArm < 0 && std::strcmp(nameBuf, "RightForeArm") == 0)   out.idxRightForeArm = static_cast<int32_t>(i);
        if (out.idxRightHand < 0 && std::strcmp(nameBuf, "RightHand") == 0)         out.idxRightHand = static_cast<int32_t>(i);
        if (out.idxIkRightHand < 0 && std::strcmp(nameBuf, "IK_Joint_RightHand") == 0) out.idxIkRightHand = static_cast<int32_t>(i);
        if (out.idxRightWeapon < 0 && std::strcmp(nameBuf, "RightWeapon") == 0)     out.idxRightWeapon = static_cast<int32_t>(i);

        if (std::strcmp(nameBuf, "Wep_Root") == 0) {
            out.idxWeaponRoot = static_cast<int32_t>(i);
        } else if (fallbackWeaponRoot < 0 &&
                   (std::strcmp(nameBuf, "Weapon") == 0 || ContainsAsciiInsensitive(nameBuf, "RightHandAttach")))
        {
            fallbackWeaponRoot = static_cast<int32_t>(i);
        }

        if (std::strcmp(nameBuf, "Connect") == 0 || std::strcmp(nameBuf, "ConnectEnd") == 0) {
            isConnectName[i] = true;
        }
        if ((ContainsAsciiInsensitive(nameBuf, "Wep_") && std::strcmp(nameBuf, "WepRootOffset") != 0) ||
            ContainsAsciiInsensitive(nameBuf, "IK_Joint_"))
        {
            isWepName[i] = true;
        }

        if (i == 0 ||
            std::strcmp(nameBuf, "Reference") == 0 ||
            std::strcmp(nameBuf, "AITrajectory") == 0 ||
            std::strcmp(nameBuf, "Trajectory") == 0 ||
            std::strcmp(nameBuf, "TrajectoryEnd") == 0 ||
            std::strcmp(nameBuf, "CameraBase") == 0 ||
            std::strcmp(nameBuf, "CameraJoint") == 0 ||
            std::strcmp(nameBuf, "WepRootOffset") == 0)
        {
            isSkipName[i] = true;
        }
    }
    if (exactHeadIdx >= 0) out.idxHead = exactHeadIdx;
    if (exactNeckIdx >= 0) out.idxNeck = exactNeckIdx;
    if (out.idxWeaponRoot < 0 && fallbackWeaponRoot >= 0) {
        out.idxWeaponRoot = fallbackWeaponRoot;
    }

    if (validContiguous < 32u) return false;
    out.boneCount = validContiguous;

    auto isDescendantOf = [&](int32_t idx, int32_t ancestor) noexcept -> bool {
        if (ancestor < 0 || idx < 0) return false;
        int32_t cur = idx;
        for (int depth = 0; depth < 32 && cur >= 0 && cur < static_cast<int32_t>(out.boneCount); ++depth) {
            if (cur == ancestor) return true;
            const int32_t p = out.parentIdx[cur];
            if (p == cur) break;
            cur = p;
        }
        return false;
    };

    out.boneRole[0] = kMountedBoneSkip;
    for (uint32_t i = 1; i < out.boneCount; ++i) {
        const int32_t ii = static_cast<int32_t>(i);
        if (isSkipName[i]) {
            out.boneRole[i] = kMountedBoneSkip;
            out.boneSide[i] = 0u;
        } else if (isWepName[i] || isConnectName[i] ||
                   (out.idxWeaponRoot >= 0 && isDescendantOf(ii, out.idxWeaponRoot)))
        {
            out.boneRole[i] = kMountedBoneWeaponSubtree;
            out.boneSide[i] = 0u;
        } else if (ii == out.idxLeftHand) {
            out.boneRole[i] = kMountedBoneHand;
            out.boneSide[i] = 1u;
        } else if (out.idxLeftHand >= 0 && isDescendantOf(ii, out.idxLeftHand)) {
            out.boneRole[i] = kMountedBoneHandChild;
            out.boneSide[i] = 1u;
        } else if (ii == out.idxRightHand) {
            out.boneRole[i] = kMountedBoneHand;
            out.boneSide[i] = 2u;
        } else if (out.idxRightHand >= 0 && isDescendantOf(ii, out.idxRightHand)) {
            out.boneRole[i] = kMountedBoneHandChild;
            out.boneSide[i] = 2u;
        } else if (ii == out.idxLeftForeArm) {
            out.boneRole[i] = kMountedBoneForeArm;
            out.boneSide[i] = 1u;
        } else if (out.idxLeftForeArm >= 0 && isDescendantOf(ii, out.idxLeftForeArm)) {
            out.boneRole[i] = kMountedBoneForeTwist;
            out.boneSide[i] = 1u;
        } else if (ii == out.idxRightForeArm) {
            out.boneRole[i] = kMountedBoneForeArm;
            out.boneSide[i] = 2u;
        } else if (out.idxRightForeArm >= 0 && isDescendantOf(ii, out.idxRightForeArm)) {
            out.boneRole[i] = kMountedBoneForeTwist;
            out.boneSide[i] = 2u;
        } else if (out.idxLeftArm >= 0 && isDescendantOf(ii, out.idxLeftArm)) {
            out.boneRole[i] = kMountedBoneUpperArm;
            out.boneSide[i] = 1u;
        } else if (out.idxRightArm >= 0 && isDescendantOf(ii, out.idxRightArm)) {
            out.boneRole[i] = kMountedBoneUpperArm;
            out.boneSide[i] = 2u;
        } else {
            // Hips / Spine..Spine2 / LeftShoulder / RightShoulder / Neck..Head / Legs / Gear 一律微缩放隐藏！
            out.boneRole[i] = kMountedBoneHide;
            out.boneSide[i] = 0u;
        }
    }

    // 加载 SkeletonAsset +0x38 ModelPose 并预计算 InvModelPose，确保 m_48 (48B 转置 3x4 GPU 蒙皮) 100% 同步隐藏与 6DoF 手臂蒙皮！
    out.hasModelPose = false;
    if (IsValidUserPtr(modelArr)) {
        auto rawMp = std::make_unique<XMFLOAT4X4[]>(out.boneCount);
        if (SafeReadMem(modelArr, rawMp.get(), static_cast<size_t>(out.boneCount) * sizeof(XMFLOAT4X4))) {
            auto invMp = std::make_unique<XMFLOAT4X4[]>(out.boneCount);
            uint32_t validOrtho = 0;
            for (uint32_t i = 0; i < out.boneCount; ++i) {
                bool isZero = false;
                if (IsOrthonormalOrZeroScale3x3(rawMp[i], isZero) && !isZero) {
                    ++validOrtho;
                    const XMMATRIX m = LoadAffineLinearTransform(rawMp[i]);
                    XMVECTOR det{};
                    const XMMATRIX invM = XMMatrixInverse(&det, m);
                    if (std::fabs(XMVectorGetX(det)) > 1e-5f) {
                        XMStoreFloat4x4(&invMp[i], invM);
                    } else {
                        XMStoreFloat4x4(&invMp[i], XMMatrixIdentity());
                    }
                } else {
                    XMStoreFloat4x4(&invMp[i], XMMatrixIdentity());
                }
            }
            if (validOrtho * 5u >= out.boneCount * 4u) {
                out.invModelPose = std::move(invMp);
                out.hasModelPose = true;
            }
        }
    }

    out.antEntityPtr     = antEntityPtr;
    out.ant1A0Ptr        = ant1A0;
    out.skeletonAssetPtr = skelPtr;
    out.skelHierarchyArr = hierArr;
    out.skelLocalPoseArr = localArr;
    out.skelModelPoseArr = modelArr;
    out.valid            = true;
    return true;
}

void EnsureMountedGunnerBodyBound(
    uintptr_t soldierPtr,
    uintptr_t ant1Ptr,
    uintptr_t ant3Ptr,
    uintptr_t imgBase,
    uint32_t tickCounter)
{
    if (!soldierPtr || !imgBase) return;
    std::lock_guard<std::mutex> lock(g_mountedSkelMutex);
    const bool same =
        (g_mountedSkelBinding.soldierPtr == soldierPtr) &&
        (g_mountedSkelBinding.ant1.antEntityPtr == ant1Ptr) &&
        (g_mountedSkelBinding.ant3.antEntityPtr == ant3Ptr);
    if (same && (g_mountedSkelBinding.ant1.valid || g_mountedSkelBinding.ant3.valid)) {
        return;
    }
    if (same && g_mountedSkelBinding.lastProbeTick != 0 && (tickCounter - g_mountedSkelBinding.lastProbeTick) < 60u) {
        return;
    }

    g_mountedSkelBinding.soldierPtr = soldierPtr;
    g_mountedSkelBinding.lastProbeTick = tickCounter;
    const bool ok1 = ant1Ptr ? BindMountedSkeletonSlot(ant1Ptr, imgBase, g_mountedSkelBinding.ant1) : false;
    const bool ok3 = ant3Ptr ? BindMountedSkeletonSlot(ant3Ptr, imgBase, g_mountedSkelBinding.ant3) : false;
    if (!ok1) g_mountedSkelBinding.ant1 = MountedSkeletonSlotBinding{};
    if (!ok3) g_mountedSkelBinding.ant3 = MountedSkeletonSlotBinding{};

    if (ok1 || ok3) {
        auto countRoles = [](const MountedSkeletonSlotBinding& b, uint8_t rMin, uint8_t rMax) -> uint32_t {
            uint32_t c = 0;
            for (uint32_t i = 0; i < b.boneCount; ++i) {
                if (b.boneRole[i] >= rMin && b.boneRole[i] <= rMax) ++c;
            }
            return c;
        };
        std::ostringstream oss;
        oss << "[WeaponBridge] Bound mounted gunner body skeletons (soldier=0x"
            << std::hex << std::uppercase << soldierPtr << std::dec << "): "
            << "ant1=" << (ok1 ? 1 : 0) << "(bones=" << g_mountedSkelBinding.ant1.boneCount
            << ",hide=" << countRoles(g_mountedSkelBinding.ant1, kMountedBoneHide, kMountedBoneHide)
            << ",arm=" << countRoles(g_mountedSkelBinding.ant1, kMountedBoneUpperArm, kMountedBoneHandChild)
            << ",head=" << g_mountedSkelBinding.ant1.idxHead
            << ",mp=" << (g_mountedSkelBinding.ant1.hasModelPose ? 1 : 0) << ") "
            << "ant3=" << (ok3 ? 1 : 0) << "(bones=" << g_mountedSkelBinding.ant3.boneCount
            << ",hide=" << countRoles(g_mountedSkelBinding.ant3, kMountedBoneHide, kMountedBoneHide)
            << ",arm=" << countRoles(g_mountedSkelBinding.ant3, kMountedBoneUpperArm, kMountedBoneHandChild)
            << ",head=" << g_mountedSkelBinding.ant3.idxHead
            << ",wepRoot=" << g_mountedSkelBinding.ant3.idxWeaponRoot
            << ",mp=" << (g_mountedSkelBinding.ant3.hasModelPose ? 1 : 0) << ")";
        bf1vr::Log(oss.str());
    }
}

void ApplyMountedBodyHideOverride(
    const SimMountedBodySnapshot& snap,
    uintptr_t filterAntPtr,
    bool nonBlocking) noexcept
{
    using namespace DirectX;
    if (!snap.active || !snap.hideBody) return;
    const uintptr_t imgBase = g_cachedImgBase;
    if (!imgBase) return;

    std::unique_lock<std::mutex> lock(g_mountedSkelMutex, std::defer_lock);
    if (nonBlocking) {
        if (!lock.try_lock()) return;
    } else {
        lock.lock();
    }

    if (g_mountedSkelBinding.soldierPtr != snap.soldierPtr) {
        return;
    }
    if (!g_mountedBoneScratch) {
        try {
            g_mountedBoneScratch = std::make_unique<MountedBoneScratchBuffers>();
        } catch (...) {
            return;
        }
    }

    bool anyHidden = false;
    bool anyArmsHidden = false;
    bool anyArmIk = false;
    bool anyWepOverridden = false;

    MountedSkeletonSlotBinding* slots[2] = { &g_mountedSkelBinding.ant1, &g_mountedSkelBinding.ant3 };
    for (MountedSkeletonSlotBinding* pSlot : slots) {
        if (!pSlot || !pSlot->valid || pSlot->boneCount < 32u || pSlot->boneCount > kMaxSkeletonBones) continue;
        if (filterAntPtr != 0 && pSlot->antEntityPtr != filterAntPtr) continue;

        uintptr_t vp1A0 = 0;
        if (!SafeReadMem(pSlot->ant1A0Ptr, &vp1A0, sizeof(vp1A0)) || vp1A0 != imgBase + kRvaAnt1Sub1A0VTable) {
            continue;
        }

        auto isStaticBindArr = [&](uintptr_t arr) noexcept -> bool {
            return arr == 0 ||
                   arr == pSlot->skelHierarchyArr ||
                   arr == pSlot->skelLocalPoseArr ||
                   arr == pSlot->skelModelPoseArr;
        };

        uintptr_t arr50 = 0, arr40 = 0, skin48 = 0;
        if (!SafeReadMem(pSlot->ant1A0Ptr + kOffAnt1_1A0RenderPose50, &arr50, sizeof(arr50)) ||
            isStaticBindArr(arr50) || (arr50 & 0xF) != 0 ||
            !IsSafeHeapWriteTarget(arr50, static_cast<size_t>(pSlot->boneCount) * sizeof(FbQuatTransform)))
        {
            continue;
        }
        SafeReadMem(pSlot->ant1A0Ptr + kOffAnt1_1A0ModelPose40, &arr40, sizeof(arr40));
        const bool writeArr40 =
            (arr40 != 0 && arr40 != arr50 && !isStaticBindArr(arr40) && (arr40 & 0xF) == 0 &&
             IsSafeHeapWriteTarget(arr40, static_cast<size_t>(pSlot->boneCount) * sizeof(FbQuatTransform)));

        SafeReadMem(pSlot->ant1A0Ptr + kOffAnt1_1A0Skin48, &skin48, sizeof(skin48));
        bool writeSkin48 = false;
        if (pSlot->hasModelPose && pSlot->invModelPose &&
            !isStaticBindArr(skin48) && (skin48 & 0xF) == 0 &&
            IsSafeHeapWriteTarget(skin48, static_cast<size_t>(pSlot->boneCount) * 48u))
        {
            float b0_48[12]{};
            if (SafeReadMem(skin48, b0_48, sizeof(b0_48))) {
                const float r0LenSq = b0_48[0] * b0_48[0] + b0_48[1] * b0_48[1] + b0_48[2] * b0_48[2];
                const float microSq = FrostbiteWeaponBridge::kTorsoHideMicroScale * FrostbiteWeaponBridge::kTorsoHideMicroScale;
                if (std::isfinite(r0LenSq) &&
                    ((r0LenSq >= 0.50f && r0LenSq <= 1.50f) ||
                     ((snap.hideAllBonesIncludingArms || snap.cavalry6DofHandsActive) &&
                      std::fabs(r0LenSq - microSq) <= microSq * 0.50f)))
                {
                    writeSkin48 = true;
                }
            }
        }

        const uint32_t nBones = pSlot->boneCount;
        FbQuatTransform* curBones = g_mountedBoneScratch->curBones;
        if (!SafeReadMem(arr50, curBones, static_cast<size_t>(nBones) * sizeof(FbQuatTransform))) {
            continue;
        }

        // 自动识别 CQ32 (m_50[0]=chunkOrigin) vs WQ32 (m_50[0]=(0,0,0))
        const auto& b0 = curBones[0].transAndScale;
        if (!std::isfinite(b0.x) || !std::isfinite(b0.y) || !std::isfinite(b0.z) ||
            std::fabs(b0.x) > 1.0e6f || std::fabs(b0.y) > 1.0e6f || std::fabs(b0.z) > 1.0e6f)
        {
            continue;
        }
        const bool alreadyTuckedWq0 =
            std::isfinite(b0.w) && (std::fabs(b0.w - FrostbiteWeaponBridge::kTorsoHideMicroScale) < 1.0e-4f);
        const bool isChunk = !alreadyTuckedWq0 &&
            (std::fabs(b0.x) > 1.0f || std::fabs(b0.y) > 1.0f || std::fabs(b0.z) > 1.0f);
        const XMFLOAT3 originChunk = isChunk ? XMFLOAT3(b0.x, b0.y, b0.z) : XMFLOAT3(0.0f, 0.0f, 0.0f);

        // Wave 15: 判断本阵帧 arr50 是否来自寒霜 Ant 刚刷新出的未覆盖原生骨骼；
        //   若是，缓存一份原始骨骼快照（含 Head/Arm/Hand/Weapon），并在收束骨骼前读取骑兵实时 Head 世界坐标！
        int32_t sentHeadIdx = -1;
        bool sentIsNeck = false;
        if (pSlot->idxHead > 0 && pSlot->idxHead < static_cast<int32_t>(nBones)) {
            sentHeadIdx = pSlot->idxHead;
        } else if (pSlot->idxNeck > 0 && pSlot->idxNeck < static_cast<int32_t>(nBones)) {
            sentHeadIdx = pSlot->idxNeck;
            sentIsNeck = true;
        }
        int32_t freshProbeIdx = sentHeadIdx;
        if (freshProbeIdx <= 0) {
            for (uint32_t k = 1; k < nBones; ++k) {
                if (pSlot->boneRole[k] == kMountedBoneHide &&
                    std::isfinite(curBones[k].transAndScale.w) &&
                    curBones[k].transAndScale.w > 0.25f)
                {
                    freshProbeIdx = static_cast<int32_t>(k);
                    break;
                }
            }
        }
        const bool isFreshAntPose =
            (freshProbeIdx > 0 && freshProbeIdx < static_cast<int32_t>(nBones)) &&
            std::isfinite(curBones[freshProbeIdx].transAndScale.w) &&
            (curBones[freshProbeIdx].transAndScale.w > 0.25f) &&
            (std::fabs(curBones[freshProbeIdx].transAndScale.w - FrostbiteWeaponBridge::kTorsoHideMicroScale) > 1.0e-3f);

        if (isFreshAntPose) {
            if (!pSlot->cachedOrigBones) {
                try {
                    pSlot->cachedOrigBones = std::make_unique<FbQuatTransform[]>(kMaxSkeletonBones);
                } catch (...) {
                }
            }
            if (pSlot->cachedOrigBones) {
                std::memcpy(pSlot->cachedOrigBones.get(), curBones, static_cast<size_t>(nBones) * sizeof(FbQuatTransform));
                pSlot->cachedOriginChunk = originChunk;
                pSlot->hasCachedOrigBones = true;
            }
            if (snap.isCavalryRider && pSlot == &g_mountedSkelBinding.ant3 && sentHeadIdx > 0) {
                const auto& hp = curBones[sentHeadIdx].transAndScale;
                const XMFLOAT3 headWorld(hp.x + originChunk.x, hp.y + originChunk.y, hp.z + originChunk.z);
                if (std::isfinite(headWorld.x) && std::isfinite(headWorld.y) && std::isfinite(headWorld.z)) {
                    bool nearHorse = true;
                    if (snap.hasHorseHullOrigin) {
                        const float hdx = headWorld.x - snap.horseHullOriginF.x;
                        const float hdy = headWorld.y - snap.horseHullOriginF.y;
                        const float hdz = headWorld.z - snap.horseHullOriginF.z;
                        nearHorse = (hdx * hdx + hdz * hdz <= 4.5f * 4.5f) && (hdy >= -1.0f && hdy <= 5.0f);
                    }
                    if (nearHorse) {
                        PublishLiveCavalryRiderHead(snap.soldierPtr, headWorld, sentIsNeck);
                    }
                }
            }
        }

        const bool useCavalry6DofOnSlot =
            snap.isCavalryRider &&
            snap.cavalry6DofHandsActive &&
            (pSlot == &g_mountedSkelBinding.ant3);

        if (useCavalry6DofOnSlot) {
            const FbQuatTransform* srcBones = (!isFreshAntPose && pSlot->hasCachedOrigBones && pSlot->cachedOrigBones)
                ? pSlot->cachedOrigBones.get()
                : curBones;
            const XMFLOAT3 srcChunk = (!isFreshAntPose && pSlot->hasCachedOrigBones)
                ? pSlot->cachedOriginChunk
                : originChunk;
            const XMFLOAT3 writeChunk = isChunk ? originChunk : XMFLOAT3(0.0f, 0.0f, 0.0f);

            FbQuatTransform* origWorld = g_mountedBoneScratch->origWorld;
            FbQuatTransform* outWorld  = g_mountedBoneScratch->outWorld;
            bool* dirty                = g_mountedBoneScratch->dirty;
            for (uint32_t i = 0; i < nBones; ++i) {
                origWorld[i] = srcBones[i];
                if (i >= 1u) {
                    origWorld[i].transAndScale.x += srcChunk.x;
                    origWorld[i].transAndScale.y += srcChunk.y;
                    origWorld[i].transAndScale.z += srcChunk.z;
                }
                outWorld[i] = origWorld[i];
                dirty[i] = false;
            }

            auto inBounds = [&](int32_t idx) noexcept -> bool {
                return idx > 0 && idx < static_cast<int32_t>(nBones);
            };
            auto distSqPos = [](const XMFLOAT4& a, const XMFLOAT4& b) noexcept -> float {
                const float dx = a.x - b.x;
                const float dy = a.y - b.y;
                const float dz = a.z - b.z;
                return dx * dx + dy * dy + dz * dz;
            };

            // 1. 彻底隐藏全身躯干/头颈/双腿 (kMountedBoneHide) 与上臂 (kMountedBoneUpperArm -> LeftArm/RightArm)，
            //    全数收束至马鞍后下方盲区，杜绝穿入身体或肩胸三角面拉伸，仅保留左右前臂 + 手掌 + 武器！
            const XMFLOAT3 torsoTuckWorld(
                snap.hmdPosF.x + 0.42f * snap.hmdBackXZF.x,
                snap.hmdPosF.y - 0.48f,
                snap.hmdPosF.z + 0.42f * snap.hmdBackXZF.z);

            for (uint32_t i = 1; i < nBones; ++i) {
                const uint8_t role = pSlot->boneRole[i];
                if (role == kMountedBoneHide || role == kMountedBoneUpperArm || snap.hideAllBonesIncludingArms) {
                    if (role == kMountedBoneSkip) continue;
                    if (!snap.hideAllBonesIncludingArms &&
                        FrostbiteWeaponBridge::IsNativeZeroScaleBone(origWorld[i].transAndScale.w))
                    {
                        continue;
                    }
                    outWorld[i].transAndScale = XMFLOAT4(
                        torsoTuckWorld.x, torsoTuckWorld.y, torsoTuckWorld.z,
                        FrostbiteWeaponBridge::kTorsoHideMicroScale);
                    outWorld[i].rotation = IsUnitQuat(origWorld[i].rotation)
                        ? origWorld[i].rotation
                        : XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f);
                    dirty[i] = true;
                    anyHidden = true;
                    if (role == kMountedBoneUpperArm || snap.hideAllBonesIncludingArms) {
                        anyArmsHidden = true;
                    }
                }
            }

            // 2. 6DoF 右手武器与前臂 IK（支持马刀/长枪/Winchester 马枪与右手随动）
            if (!snap.hideAllBonesIncludingArms && snap.isRightHandTracked) {
                const XMMATRIX fbWepM = LoadAffineLinearTransform(snap.fbWeaponWorldMat);
                const XMVECTOR fbWepQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(fbWepM));
                XMMATRIX targetWepRotM = fbWepM;
                targetWepRotM.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);

                int32_t wepRootIdx = -1;
                if (inBounds(pSlot->idxWeaponRoot) &&
                    origWorld[pSlot->idxWeaponRoot].transAndScale.w > 0.01f &&
                    (!inBounds(pSlot->idxRightHand) ||
                     distSqPos(origWorld[pSlot->idxWeaponRoot].transAndScale, origWorld[pSlot->idxRightHand].transAndScale) <= 0.85f * 0.85f))
                {
                    wepRootIdx = pSlot->idxWeaponRoot;
                } else if (inBounds(pSlot->idxRightWeapon) &&
                           origWorld[pSlot->idxRightWeapon].transAndScale.w > 0.01f &&
                           (!inBounds(pSlot->idxRightHand) ||
                            distSqPos(origWorld[pSlot->idxRightWeapon].transAndScale, origWorld[pSlot->idxRightHand].transAndScale) <= 0.85f * 0.85f))
                {
                    wepRootIdx = pSlot->idxRightWeapon;
                }

                XMMATRIX deltaWep = XMMatrixIdentity();
                bool hasDeltaWep = false;
                if (wepRootIdx > 0) {
                    int32_t gripIdx = wepRootIdx;
                    if (inBounds(pSlot->idxIkRightHand) && origWorld[pSlot->idxIkRightHand].transAndScale.w > 0.01f &&
                        distSqPos(origWorld[pSlot->idxIkRightHand].transAndScale, origWorld[wepRootIdx].transAndScale) <= 0.60f * 0.60f)
                    {
                        gripIdx = pSlot->idxIkRightHand;
                    } else if (inBounds(pSlot->idxRightHand) && origWorld[pSlot->idxRightHand].transAndScale.w > 0.01f) {
                        gripIdx = pSlot->idxRightHand;
                    }

                    const XMVECTOR origWepQ = XMQuaternionNormalize(XMLoadFloat4(&origWorld[wepRootIdx].rotation));
                    const XMMATRIX origWepRotM = XMMatrixRotationQuaternion(origWepQ);
                    const XMMATRIX rotDelta = XMMatrixMultiply(XMMatrixTranspose(origWepRotM), targetWepRotM);

                    const auto& gp = origWorld[gripIdx].transAndScale;
                    const XMMATRIX toOrigin = XMMatrixTranslation(-gp.x, -gp.y, -gp.z);
                    const XMMATRIX toTarget = XMMatrixTranslation(
                        snap.fbWeaponWorldMat._41, snap.fbWeaponWorldMat._42, snap.fbWeaponWorldMat._43);
                    deltaWep = XMMatrixMultiply(XMMatrixMultiply(toOrigin, rotDelta), toTarget);
                    hasDeltaWep = true;

                    // 缓存 RightHand 在 Wep_Root 局部坐标下的标准握姿四元数，供短暂切投掷道具时零跳变兜底
                    if (inBounds(pSlot->idxRightHand) && origWorld[pSlot->idxRightHand].transAndScale.w > 0.01f) {
                        const XMVECTOR origRhQ = XMQuaternionNormalize(XMLoadFloat4(&origWorld[pSlot->idxRightHand].rotation));
                        const XMVECTOR handInWep = XMQuaternionNormalize(XMQuaternionMultiply(origRhQ, XMQuaternionConjugate(origWepQ)));
                        XMStoreFloat4(&pSlot->cachedHandInWepQuat, handInWep);
                        pSlot->hasCachedHandInWepSpace = true;
                    }

                    for (uint32_t i = 1; i < nBones; ++i) {
                        if (pSlot->boneRole[i] != kMountedBoneWeaponSubtree) continue;
                        if (origWorld[i].transAndScale.w <= 0.01f) continue;
                        if (inBounds(pSlot->idxRightHand) &&
                            distSqPos(origWorld[i].transAndScale, origWorld[pSlot->idxRightHand].transAndScale) > 1.25f * 1.25f)
                        {
                            continue;
                        }
                        const XMMATRIX oM = MatrixFromQuatTransform(origWorld[i]);
                        const XMMATRIX nM = XMMatrixMultiply(oM, deltaWep);
                        outWorld[i] = BlendQuatTransform(
                            origWorld[i], nM.r[3], XMQuaternionNormalize(XMQuaternionRotationMatrix(nM)), 1.0f);
                        dirty[i] = true;
                        anyWepOverridden = true;
                    }
                }

                // 3. 解析骑兵前臂-手掌 6DoF IK（仅修改 ForeArm / ForeTwist / Hand / HandChild，绝不解除 UpperArm 隐藏！）
                auto applyCavalryForearmAndHandIk = [&](
                    int32_t idxFore,
                    int32_t idxHand,
                    uint8_t sideTag,
                    const XMFLOAT3& virtSh,
                    const XMFLOAT3& wristTarget,
                    const XMFLOAT3& poleDir,
                    XMVECTOR targetHandQuat) -> bool
                {
                    if (!inBounds(idxFore) || !inBounds(idxHand)) return false;
                    if (origWorld[idxFore].transAndScale.w <= 0.01f ||
                        origWorld[idxHand].transAndScale.w <= 0.01f)
                    {
                        return false;
                    }
                    auto posOf = [&](int32_t idx) noexcept -> XMVECTOR {
                        const auto& p = origWorld[idx].transAndScale;
                        return XMVectorSet(p.x, p.y, p.z, 0.0f);
                    };
                    const XMVECTOR oForePos = posOf(idxFore);
                    const XMVECTOR oHandPos = posOf(idxHand);
                    const float liveL1 = 0.28f;
                    const float liveL2 = std::clamp(
                        XMVectorGetX(XMVector3Length(XMVectorSubtract(oHandPos, oForePos))),
                        0.18f, 0.35f);
                    const XMFLOAT3 effVirtSh = FrostbiteWeaponBridge::ComputeProtractedShoulderPos(
                        virtSh, wristTarget, liveL1, liveL2, 0.995f);
                    TwoBoneArmIKResult locIk = FrostbiteWeaponBridge::SolveTwoBoneArmIK(
                        effVirtSh, wristTarget, poleDir, liveL1, liveL2);
                    if (!locIk.valid) return false;

                    const XMVECTOR origForeDir = XMVector3Normalize(XMVectorSubtract(oHandPos, oForePos));
                    const XMVECTOR oForeQ = XMQuaternionNormalize(XMLoadFloat4(&origWorld[idxFore].rotation));
                    const XMVECTOR oHandQ = XMQuaternionNormalize(XMLoadFloat4(&origWorld[idxHand].rotation));
                    const XMVECTOR foreDirV = XMVector3Normalize(XMVectorSet(locIk.forearmDir.x, locIk.forearmDir.y, locIk.forearmDir.z, 0.0f));
                    const XMVECTOR swingF   = ShortestArcQuat(origForeDir, foreDirV);
                    const XMVECTOR baseForeQ = XMQuaternionNormalize(XMQuaternionMultiply(oForeQ, swingF));

                    const XMVECTOR normTargetHandQ = XMQuaternionNormalize(targetHandQuat);
                    const XMVECTOR handDeltaWorldQ = XMQuaternionMultiply(XMQuaternionConjugate(oHandQ), normTargetHandQ);
                    const XMVECTOR idealForeQ      = XMQuaternionNormalize(XMQuaternionMultiply(oForeQ, handDeltaWorldQ));
                    XMVECTOR qResidualWorld        = XMQuaternionMultiply(XMQuaternionConjugate(baseForeQ), idealForeQ);
                    if (XMVectorGetW(qResidualWorld) < 0.0f) {
                        qResidualWorld = XMVectorNegate(qResidualWorld);
                    }
                    const float twistProj = XMVectorGetX(XMVector3Dot(qResidualWorld, foreDirV));
                    const float twistW    = XMVectorGetW(qResidualWorld);
                    const float twistNorm = std::sqrt(twistProj * twistProj + twistW * twistW);
                    float foreTwistRad = 0.0f;
                    if (std::isfinite(twistNorm) && twistNorm > 1e-4f) {
                        foreTwistRad = std::clamp(
                            2.0f * std::atan2(twistProj / twistNorm, twistW / twistNorm),
                            -1.35f, 1.35f);
                    }
                    const XMVECTOR newForeQ = (std::fabs(foreTwistRad) > 1e-4f)
                        ? XMQuaternionNormalize(XMQuaternionMultiply(baseForeQ, XMQuaternionRotationNormal(foreDirV, 0.55f * foreTwistRad)))
                        : baseForeQ;
                    const XMVECTOR cuffForeQ = (std::fabs(foreTwistRad) > 1e-4f)
                        ? XMQuaternionNormalize(XMQuaternionMultiply(baseForeQ, XMQuaternionRotationNormal(foreDirV, 0.85f * foreTwistRad)))
                        : baseForeQ;

                    const XMVECTOR elbowV = XMLoadFloat3(&locIk.elbowPos);
                    const XMVECTOR wristV = XMLoadFloat3(&locIk.wristPos);

                    outWorld[idxFore] = BlendQuatTransform(origWorld[idxFore], elbowV, newForeQ, 1.0f);
                    outWorld[idxHand] = BlendQuatTransform(origWorld[idxHand], wristV, normTargetHandQ, 1.0f);
                    dirty[idxFore] = dirty[idxHand] = true;

                    const FbQuatTransform cuffForeBone = BlendQuatTransform(origWorld[idxFore], elbowV, cuffForeQ, 1.0f);
                    const XMMATRIX deltaForeTwist = XMMatrixMultiply(
                        XMMatrixInverse(nullptr, MatrixFromQuatTransform(origWorld[idxFore])),
                        MatrixFromQuatTransform(cuffForeBone));
                    const XMMATRIX deltaHand = XMMatrixMultiply(
                        XMMatrixInverse(nullptr, MatrixFromQuatTransform(origWorld[idxHand])),
                        MatrixFromQuatTransform(outWorld[idxHand]));

                    for (uint32_t i = 1; i < nBones; ++i) {
                        if (pSlot->boneSide[i] != sideTag) continue;
                        const uint8_t role = pSlot->boneRole[i];
                        if (role == kMountedBoneForeTwist || role == kMountedBoneHandChild) {
                            if (origWorld[i].transAndScale.w <= 0.01f) continue;
                            const XMMATRIX& deltaM = (role == kMountedBoneHandChild) ? deltaHand : deltaForeTwist;
                            const XMMATRIX oM = MatrixFromQuatTransform(origWorld[i]);
                            const XMMATRIX nM = XMMatrixMultiply(oM, deltaM);
                            outWorld[i] = BlendQuatTransform(
                                origWorld[i], nM.r[3], XMQuaternionNormalize(XMQuaternionRotationMatrix(nM)), 1.0f);
                            dirty[i] = true;
                        }
                    }
                    return true;
                };

                const XMFLOAT3 rShoulder(
                    snap.hmdPosF.x + 0.17f * snap.hmdRightF.x - 0.22f * snap.hmdUpF.x + 0.06f * snap.hmdBackXZF.x,
                    snap.hmdPosF.y + 0.17f * snap.hmdRightF.y - 0.22f * snap.hmdUpF.y + 0.06f * snap.hmdBackXZF.y,
                    snap.hmdPosF.z + 0.17f * snap.hmdRightF.z - 0.22f * snap.hmdUpF.z + 0.06f * snap.hmdBackXZF.z);
                const XMFLOAT3 lShoulder(
                    snap.hmdPosF.x - 0.17f * snap.hmdRightF.x - 0.22f * snap.hmdUpF.x + 0.06f * snap.hmdBackXZF.x,
                    snap.hmdPosF.y - 0.17f * snap.hmdRightF.y - 0.22f * snap.hmdUpF.y + 0.06f * snap.hmdBackXZF.y,
                    snap.hmdPosF.z - 0.17f * snap.hmdRightF.z - 0.22f * snap.hmdUpF.z + 0.06f * snap.hmdBackXZF.z);
                const XMFLOAT3 rElbowPole(
                    0.42f * snap.hmdRightF.x - 0.85f * snap.hmdUpF.x + 0.30f * snap.hmdBackXZF.x,
                    0.42f * snap.hmdRightF.y - 0.85f * snap.hmdUpF.y + 0.30f * snap.hmdBackXZF.y,
                    0.42f * snap.hmdRightF.z - 0.85f * snap.hmdUpF.z + 0.30f * snap.hmdBackXZF.z);
                const XMFLOAT3 lElbowPole(
                    -0.42f * snap.hmdRightF.x - 0.85f * snap.hmdUpF.x + 0.30f * snap.hmdBackXZF.x,
                    -0.42f * snap.hmdRightF.y - 0.85f * snap.hmdUpF.y + 0.30f * snap.hmdBackXZF.y,
                    -0.42f * snap.hmdRightF.z - 0.85f * snap.hmdUpF.z + 0.30f * snap.hmdBackXZF.z);

                XMFLOAT3 effRightWrist(snap.fbWeaponWorldMat._41, snap.fbWeaponWorldMat._42, snap.fbWeaponWorldMat._43);
                XMVECTOR effRightQuat = pSlot->hasCachedHandInWepSpace
                    ? XMQuaternionNormalize(XMQuaternionMultiply(XMLoadFloat4(&pSlot->cachedHandInWepQuat), fbWepQuat))
                    : fbWepQuat;
                if (hasDeltaWep && inBounds(pSlot->idxRightHand) && origWorld[pSlot->idxRightHand].transAndScale.w > 0.01f) {
                    const XMMATRIX rHandMoved = XMMatrixMultiply(MatrixFromQuatTransform(origWorld[pSlot->idxRightHand]), deltaWep);
                    XMStoreFloat3(&effRightWrist, rHandMoved.r[3]);
                    effRightQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(rHandMoved));
                }
                const bool rOk = applyCavalryForearmAndHandIk(
                    pSlot->idxRightForeArm, pSlot->idxRightHand, 2u,
                    rShoulder, effRightWrist, rElbowPole, effRightQuat);

                bool lOk = false;
                if (snap.isTwoHandedGripping && hasDeltaWep) {
                    const int32_t fgBoneIdx = (inBounds(pSlot->idxIkLeftHand) && origWorld[pSlot->idxIkLeftHand].transAndScale.w > 0.01f)
                        ? pSlot->idxIkLeftHand
                        : pSlot->idxLeftHand;
                    if (inBounds(fgBoneIdx) && origWorld[fgBoneIdx].transAndScale.w > 0.01f) {
                        const XMMATRIX gripM = XMMatrixMultiply(MatrixFromQuatTransform(origWorld[fgBoneIdx]), deltaWep);
                        XMFLOAT3 effLeftWrist{};
                        XMStoreFloat3(&effLeftWrist, gripM.r[3]);
                        const XMVECTOR effLeftQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(gripM));
                        lOk = applyCavalryForearmAndHandIk(
                            pSlot->idxLeftForeArm, pSlot->idxLeftHand, 1u,
                            lShoulder, effLeftWrist, lElbowPole, effLeftQuat);
                    }
                } else if (snap.isLeftHandTracked) {
                    const XMVECTOR lhR0 = XMVector3Normalize(XMVectorSet(-snap.leftHandWorldMat._31, -snap.leftHandWorldMat._32, -snap.leftHandWorldMat._33, 0.0f));
                    const XMVECTOR lhR1 = XMVector3Normalize(XMVectorSet( snap.leftHandWorldMat._11,  snap.leftHandWorldMat._12,  snap.leftHandWorldMat._13, 0.0f));
                    const XMVECTOR lhR2 = XMVector3Normalize(XMVector3Cross(lhR0, lhR1));
                    XMMATRIX freeLeftRotM = XMMatrixIdentity();
                    freeLeftRotM.r[0] = lhR0;
                    freeLeftRotM.r[1] = XMVector3Normalize(XMVector3Cross(lhR2, lhR0));
                    freeLeftRotM.r[2] = lhR2;
                    const XMVECTOR freeLeftQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(freeLeftRotM));
                    const XMFLOAT3 freeLeftPos(snap.leftHandWorldMat._41, snap.leftHandWorldMat._42, snap.leftHandWorldMat._43);
                    lOk = applyCavalryForearmAndHandIk(
                        pSlot->idxLeftForeArm, pSlot->idxLeftHand, 1u,
                        lShoulder, freeLeftPos, lElbowPole, freeLeftQuat);
                }
                if (rOk || lOk) {
                    anyArmIk = true;
                }
            }

            uint32_t skin48Written = 0;
            const uint32_t startIdx = isChunk ? 1u : 0u;
            for (uint32_t i = startIdx; i < nBones; ++i) {
                if (!dirty[i]) continue;
                FbQuatTransform outQt = outWorld[i];
                if (i >= 1u) {
                    outQt.transAndScale.x -= writeChunk.x;
                    outQt.transAndScale.y -= writeChunk.y;
                    outQt.transAndScale.z -= writeChunk.z;
                }
                SafeWriteMem(arr50 + static_cast<size_t>(i) * sizeof(FbQuatTransform), &outQt, sizeof(outQt));
                if (writeArr40) {
                    SafeWriteMem(arr40 + static_cast<size_t>(i) * sizeof(FbQuatTransform), &outQt, sizeof(outQt));
                }
                if (writeSkin48 && i < pSlot->boneCount) {
                    alignas(16) float m48[12]{};
                    FrostbiteWeaponBridge::BuildScaledSkin48(
                        pSlot->invModelPose[i],
                        outQt.rotation,
                        XMFLOAT3(outQt.transAndScale.x, outQt.transAndScale.y, outQt.transAndScale.z),
                        outQt.transAndScale.w,
                        m48);
                    if (SafeWriteMem(skin48 + static_cast<size_t>(i) * 48u, m48, sizeof(m48))) {
                        ++skin48Written;
                    }
                }
            }
            if (skin48Written > 0) {
                g_skin48WriteTicks.fetch_add(1, std::memory_order_relaxed);
            }
        } else {
            // 常规固定武器 / 非骑兵载具炮手逻辑（100% 保持原版整条手臂贴合铲形握把、走离自动隐藏）
            const XMFLOAT3 tuckRel(
                snap.neckTuckWorldF.x - originChunk.x,
                snap.neckTuckWorldF.y - originChunk.y,
                snap.neckTuckWorldF.z - originChunk.z);

            uint32_t skin48Written = 0;
            for (uint32_t i = 1u; i < nBones; ++i) {
                const uint8_t role = pSlot->boneRole[i];
                const bool isArmBone = (role >= kMountedBoneUpperArm && role <= kMountedBoneHandChild);
                if (!FrostbiteWeaponBridge::ShouldHideMountedBoneRole(
                        role,
                        snap.hideAllBonesIncludingArms,
                        snap.hideArmsWalkedAway,
                        curBones[i].transAndScale.w))
                {
                    continue;
                }

                FbQuatTransform outQt{};
                outQt.transAndScale = XMFLOAT4(
                    tuckRel.x, tuckRel.y, tuckRel.z,
                    FrostbiteWeaponBridge::kTorsoHideMicroScale);
                outQt.rotation = IsUnitQuat(curBones[i].rotation)
                    ? curBones[i].rotation
                    : XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f);

                if (!(i == 0u && isChunk)) {
                    SafeWriteMem(arr50 + static_cast<size_t>(i) * sizeof(FbQuatTransform), &outQt, sizeof(outQt));
                    if (writeArr40) {
                        SafeWriteMem(arr40 + static_cast<size_t>(i) * sizeof(FbQuatTransform), &outQt, sizeof(outQt));
                    }
                }
                if (writeSkin48) {
                    alignas(16) float m48[12]{};
                    FrostbiteWeaponBridge::BuildScaledSkin48(
                        pSlot->invModelPose[i], outQt.rotation, tuckRel,
                        FrostbiteWeaponBridge::kTorsoHideMicroScale, m48);
                    if (SafeWriteMem(skin48 + static_cast<size_t>(i) * 48u, m48, sizeof(m48))) {
                        ++skin48Written;
                    }
                }
                anyHidden = true;
                if (isArmBone || snap.hideAllBonesIncludingArms) anyArmsHidden = true;
            }
            if (skin48Written > 0) {
                g_skin48WriteTicks.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    if (anyHidden) {
        g_mountedBodyHiddenActive.store(true, std::memory_order_relaxed);
        g_mountedArmsWalkedAwayHidden.store(anyArmsHidden, std::memory_order_relaxed);
    }
    if (anyArmIk) {
        g_armIkActive.store(true, std::memory_order_relaxed);
    }
    if (anyWepOverridden) {
        g_weaponBoneOverrideActive.store(true, std::memory_order_relaxed);
    }
}

// =============================================================================
// Wave 2: 寒霜引擎原生 BorderInputNode / InputCache 零补丁堆影子虚表注入引擎
// =============================================================================
struct NativeContinuousSnapshot {
    bool active = false;
    float moveFB = 0.0f;
    float moveLR = 0.0f;
    bool moveAlreadyInBodySpace = false;
    bool hasBodyBasisXZ = false;
    DirectX::XMFLOAT2 hmdRightXZ{ 1.0f, 0.0f };
    DirectX::XMFLOAT2 hmdFwdXZ{ 0.0f, -1.0f };
    DirectX::XMFLOAT2 bodyRightXZ{ 1.0f, 0.0f };
    DirectX::XMFLOAT2 bodyFwdXZ{ 0.0f, -1.0f };
    bool fire = false;
    bool zoom = false;
    bool sprint = false;
    bool crouch = false;
    bool jump = false;
    // Wave 4: 阻尼重炮（野战炮/重型炮塔）右摇杆持续瞄准输入 -> ConceptYaw(6) / ConceptPitch(7)
    bool dampedTurretAimActive = false;
    float turretAimStickX = 0.0f;
    float turretAimStickY = 0.0f;
    // Wave 12: Phase 1 载具长按自修 (ConceptFireCountermeasure 12)、D3 飞艇升降与强制 1P 视角锁定 (屏蔽 ConceptToggleCamera 15)
    bool selfRepairHeld = false;
    float airshipAltitudeAxis = 0.0f;
    bool blockToggleCamera = false;
};

struct BorderHookPlan {
    uintptr_t ownerAddr = 0;
    uintptr_t origVtVa  = 0;
    size_t    slot      = 0;
    const char* tag     = "none";
};

ShadowVTableStorage       g_borderShadowStorage{};
std::atomic<bool>         g_borderShadowInstalled{ false };
std::atomic<uintptr_t>    g_borderVPtrOwnerAddr{ 0 };     // node + 0x00 或 node + secOff (IInputNode)
std::atomic<uintptr_t>    g_borderNodeBaseAddr{ 0 };      // BorderInputNode* 基址 (+0x08/+0x10 = InputCache*)
std::atomic<size_t>       g_borderCachePtrOff{ 0x08 };
std::atomic<size_t>       g_borderFlBufOff{ 0x04 };
std::atomic<uintptr_t>    g_borderOrigVtVa{ 0 };
std::atomic<size_t>       g_borderActiveSlot{ 0 };
std::atomic<uintptr_t>    g_origBorderPreFrame{ 0 };
std::atomic<uint64_t>     g_nativeInputTicks{ 0 };
std::atomic<uint64_t>     g_nativePulseCount{ 0 };
std::atomic<uint32_t>     g_nativeContSeq{ 0 };
NativeContinuousSnapshot  g_nativeContData{};
std::array<std::atomic<uint32_t>, kNumDiscreteNativeActions> g_nativePulseTicks{};
uint32_t                  g_borderLastProbeTick = 0;
uint32_t                  g_borderHookInstallTick = 0;
BorderHookPlan            g_borderPlans[4]{};
size_t                    g_borderPlanCount = 0;
size_t                    g_borderPlanIndex = 0;
bool                      g_borderExhausted = false;
bool                      g_borderDiagLogged = false;
std::string               g_borderLastDiagSummary;
bool                      g_prevCrouchHeld = false;

void PublishNativeContinuous(const NativeContinuousSnapshot& c) noexcept {
    const uint32_t s = g_nativeContSeq.load(std::memory_order_relaxed);
    g_nativeContSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_nativeContData = c;
    std::atomic_thread_fence(std::memory_order_release);
    g_nativeContSeq.store(s + 2, std::memory_order_release);
}

bool TryReadNativeContinuous(NativeContinuousSnapshot& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = g_nativeContSeq.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0) continue;
        const NativeContinuousSnapshot tmp = g_nativeContData;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint32_t s2 = g_nativeContSeq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            out = tmp;
            return true;
        }
    }
    return false;
}

void QueueNativeActionPulseInternal(uint32_t actionMask, uint32_t pulseTicks) noexcept {
    if (actionMask == 0 || pulseTicks == 0) return;
    const uint32_t clampedTicks = std::clamp(pulseTicks, 1u, 16u);
    for (size_t bit = 0; bit < kNumDiscreteNativeActions; ++bit) {
        if ((actionMask & (1u << bit)) != 0) {
            uint32_t cur = g_nativePulseTicks[bit].load(std::memory_order_relaxed);
            while (cur < clampedTicks &&
                   !g_nativePulseTicks[bit].compare_exchange_weak(cur, clampedTicks, std::memory_order_release, std::memory_order_relaxed))
            {
            }
        }
    }
}

void InjectConceptFloatMax(uintptr_t flBufAddr, uint32_t conceptId, float val) noexcept {
    if (conceptId >= kConceptSize) return;
    float cur = 0.0f;
    const uintptr_t slot = flBufAddr + static_cast<size_t>(conceptId) * sizeof(float);
    if (SafeReadMem(slot, &cur, sizeof(cur)) && std::isfinite(cur)) {
        if (val > cur) {
            SafeWriteFloat(slot, val);
        }
    }
}

void InjectConceptFloatAxis(uintptr_t flBufAddr, uint32_t conceptId, float val) noexcept {
    if (conceptId >= kConceptSize || std::fabs(val) < 0.01f) return;
    float cur = 0.0f;
    const uintptr_t slot = flBufAddr + static_cast<size_t>(conceptId) * sizeof(float);
    if (SafeReadMem(slot, &cur, sizeof(cur)) && std::isfinite(cur)) {
        const float merged = std::clamp(cur + val, -1.0f, 1.0f);
        SafeWriteFloat(slot, merged);
    }
}

// Shadow VTable #3: BorderInputNode::preFrameUpdate (vtSec[3] 或 vt0[27])
uintptr_t __fastcall Hooked_BorderInputNode_PreFrameUpdate(void* thisPtr, float deltaTime) {
    using PFN_PreFrame = uintptr_t(__fastcall*)(void*, float);
    const uintptr_t origVa = g_origBorderPreFrame.load(std::memory_order_acquire);
    if (!origVa) return 0;

    static thread_local bool t_inBorderPreFrame = false;
    if (t_inBorderPreFrame) {
        return reinterpret_cast<PFN_PreFrame>(origVa)(thisPtr, deltaTime);
    }
    struct ScopedFlag {
        bool& f;
        ~ScopedFlag() noexcept { f = false; }
    };
    t_inBorderPreFrame = true;
    ScopedFlag guard{ t_inBorderPreFrame };

    const uintptr_t ret = reinterpret_cast<PFN_PreFrame>(origVa)(thisPtr, deltaTime);

    const uintptr_t expectedOwner = g_borderVPtrOwnerAddr.load(std::memory_order_acquire);
    if (expectedOwner == 0 || reinterpret_cast<uintptr_t>(thisPtr) != expectedOwner) {
        return ret;
    }

    g_nativeInputTicks.fetch_add(1, std::memory_order_relaxed);

    NativeContinuousSnapshot cont{};
    if (!TryReadNativeContinuous(cont) || !cont.active) {
        return ret;
    }

    const uintptr_t nodeBase = g_borderNodeBaseAddr.load(std::memory_order_acquire);
    const size_t cacheOff = g_borderCachePtrOff.load(std::memory_order_acquire);
    const size_t flOff = g_borderFlBufOff.load(std::memory_order_acquire);
    uintptr_t inputCache = 0;
    if (!nodeBase || !SafeReadMem(nodeBase + cacheOff, &inputCache, sizeof(inputCache)) ||
        !IsSafeHeapWriteTarget(inputCache, flOff + kConceptSize * sizeof(float)))
    {
        return ret;
    }

    const uintptr_t flBuf = inputCache + flOff;

    // 1. 模拟摇杆轴 (MoveFB / MoveLR + 数字方向兜底；若调用方传入 HMD 空间摇杆则自动 2D 点积投影到士兵本体水平基底)
    float moveFB = cont.moveFB;
    float moveLR = cont.moveLR;
    if (!cont.moveAlreadyInBodySpace && cont.hasBodyBasisXZ &&
        (std::fabs(moveLR) > 0.01f || std::fabs(moveFB) > 0.01f))
    {
        const float worldX = moveLR * cont.hmdRightXZ.x + moveFB * cont.hmdFwdXZ.x;
        const float worldZ = moveLR * cont.hmdRightXZ.y + moveFB * cont.hmdFwdXZ.y;
        moveLR = std::clamp(worldX * cont.bodyRightXZ.x + worldZ * cont.bodyRightXZ.y, -1.0f, 1.0f);
        moveFB = std::clamp(worldX * cont.bodyFwdXZ.x   + worldZ * cont.bodyFwdXZ.y,   -1.0f, 1.0f);
    }

    if (std::fabs(moveFB) > 0.02f) {
        InjectConceptFloatAxis(flBuf, kConceptMoveFB, moveFB);
        if (moveFB > 0.05f)  InjectConceptFloatMax(flBuf, kConceptMoveForward, moveFB);
        if (moveFB < -0.05f) InjectConceptFloatMax(flBuf, kConceptMoveBackward, -moveFB);
    }
    if (std::fabs(moveLR) > 0.02f) {
        InjectConceptFloatAxis(flBuf, kConceptMoveLR, moveLR);
        if (moveLR > 0.05f)  InjectConceptFloatMax(flBuf, kConceptMoveRight, moveLR);
        if (moveLR < -0.05f) InjectConceptFloatMax(flBuf, kConceptMoveLeft, -moveLR);
    }

    // 2. 连续动作 (Fire / Zoom / Sprint / Crouch / Jump / Wave 4 阻尼重炮右摇杆 ConceptYaw/Pitch)
    if (cont.fire)   InjectConceptFloatMax(flBuf, kConceptFire, 1.0f);
    if (cont.zoom)   InjectConceptFloatMax(flBuf, kConceptZoom, 1.0f);
    if (cont.sprint) InjectConceptFloatMax(flBuf, kConceptSprint, 1.0f);
    if (cont.jump)   InjectConceptFloatMax(flBuf, kConceptJump, 1.0f);
    if (cont.dampedTurretAimActive) {
        if (std::fabs(cont.turretAimStickX) > 0.01f) {
            InjectConceptFloatAxis(flBuf, kConceptYaw, std::clamp(cont.turretAimStickX, -1.0f, 1.0f));
        }
        if (std::fabs(cont.turretAimStickY) > 0.01f) {
            InjectConceptFloatAxis(flBuf, kConceptPitch, std::clamp(cont.turretAimStickY, -1.0f, 1.0f));
        }
    }
    if (cont.crouch) {
        InjectConceptFloatMax(flBuf, kConceptCrouchOnHold, 1.0f);
        if (!g_prevCrouchHeld) {
            InjectConceptFloatMax(flBuf, kConceptCrouch, 1.0f);
        }
    }
    g_prevCrouchHeld = cont.crouch;

    // Wave 12: 载具长按自修 (ConceptFireCountermeasure 12)、D3 飞艇升降 (ConceptJump/Crouch) 与 1P 锁定 (清零 ConceptToggleCamera 15)
    if (cont.selfRepairHeld) {
        InjectConceptFloatMax(flBuf, kConceptFireCountermeasure, 1.0f);
    }
    if (cont.airshipAltitudeAxis > 0.15f) {
        InjectConceptFloatMax(flBuf, kConceptJump, std::clamp(cont.airshipAltitudeAxis, 0.0f, 1.0f));
    } else if (cont.airshipAltitudeAxis < -0.15f) {
        const float downMag = std::clamp(-cont.airshipAltitudeAxis, 0.0f, 1.0f);
        InjectConceptFloatMax(flBuf, kConceptCrouchOnHold, downMag);
        InjectConceptFloatMax(flBuf, kConceptCrouch, downMag);
    }
    if (cont.blockToggleCamera) {
        SafeWriteFloat(flBuf + static_cast<size_t>(kConceptToggleCamera) * sizeof(float), 0.0f);
    }

    // 3. 离散 4-仿真帧脉冲队列 (Reload / FireMode / 武器切枪 / 手雷 / 防毒面具 / 交互 / 近战 / 标记 / 趴下 / 大地图 / 切座位 / 载具自修 / 1..4 载具槽)
    static constexpr uint32_t kPrimaryConcept[kNumDiscreteNativeActions] = {
        kConceptReload,             // 0: Reload
        kConceptCycleFireMode,      // 1: ToggleFireMode
        kConceptSelectInv1,         // 2: SwitchPrimary
        kConceptSelectInv2,         // 3: SwitchSecondary
        kConceptSelectInv3,         // 4: Gadget1
        kConceptSelectInv4,         // 5: Gadget2
        kConceptThrowGrenade,       // 6: Grenade
        kConceptExtraGadget,        // 7: GasMask
        kConceptInteract,           // 8: Interact
        kConceptInteract,           // 9: ExitVehicle
        kConceptMeleeAttack,        // 10: Melee
        kConceptSelectInv6,         // 11: EquipMelee
        kConceptCommMenu1,          // 12: Spot
        kConceptProne,              // 13: ToggleProne
        kConceptMapSize,            // 14: ToggleBigMap
        kConceptNextPosition,       // 15: CycleVehicleSeat
        kConceptFireCountermeasure, // 16: SelfRepair
        kConceptSelectInv1,         // 17: VehicleSlot1
        kConceptSelectInv2,         // 18: VehicleSlot2
        kConceptSelectInv3,         // 19: VehicleSlot3
        kConceptSelectInv4,         // 20: VehicleSlot4
    };
    static constexpr uint32_t kSecondaryConcept[kNumDiscreteNativeActions] = {
        0xFFFFFFFFu,                // 0
        0xFFFFFFFFu,                // 1
        kConceptSwitchPrimary,      // 2
        0xFFFFFFFFu,                // 3
        kConceptSwitchGadget1,      // 4
        kConceptSwitchGadget2,      // 5
        0xFFFFFFFFu,                // 6
        0xFFFFFFFFu,                // 7
        0xFFFFFFFFu,                // 8
        0xFFFFFFFFu,                // 9
        0xFFFFFFFFu,                // 10
        0xFFFFFFFFu,                // 11
        0xFFFFFFFFu,                // 12
        0xFFFFFFFFu,                // 13
        0xFFFFFFFFu,                // 14
        0xFFFFFFFFu,                // 15
        0xFFFFFFFFu,                // 16: SelfRepair
        kConceptSwitchPrimary,      // 17: VehicleSlot1
        0xFFFFFFFFu,                // 18: VehicleSlot2
        kConceptSwitchGadget1,      // 19: VehicleSlot3
        kConceptSwitchGadget2,      // 20: VehicleSlot4
    };

    bool pulsedAny = false;
    for (size_t bit = 0; bit < kNumDiscreteNativeActions; ++bit) {
        uint32_t rem = g_nativePulseTicks[bit].load(std::memory_order_acquire);
        if (rem > 0) {
            g_nativePulseTicks[bit].compare_exchange_strong(rem, rem - 1, std::memory_order_acq_rel);
            InjectConceptFloatMax(flBuf, kPrimaryConcept[bit], 1.0f);
            if (kSecondaryConcept[bit] != 0xFFFFFFFFu) {
                InjectConceptFloatMax(flBuf, kSecondaryConcept[bit], 1.0f);
            }
            pulsedAny = true;
        }
    }
    if (pulsedAny) {
        g_nativePulseCount.fetch_add(1, std::memory_order_relaxed);
    }
    return ret;
}

bool IsInRdataSection(uintptr_t va, uintptr_t imgBase) noexcept {
    if (!imgBase || va < imgBase) return false;
    const uintptr_t rva = va - imgBase;
    return (rva >= kRvaRdataSecBegin && rva < kRvaRdataSecEnd);
}

bool IsInInputVtCluster(uintptr_t va, uintptr_t imgBase) noexcept {
    if (!imgBase || va < imgBase) return false;
    const uintptr_t rva = va - imgBase;
    return (rva >= kRvaInputVtClusterBegin && rva < kRvaInputVtClusterEnd) || (rva == kRvaGamepadVt);
}

bool IsInGameClientVtRange(uintptr_t va, uintptr_t imgBase) noexcept {
    if (!imgBase || va < imgBase) return false;
    const uintptr_t rva = va - imgBase;
    return (rva >= kRvaGameClientVtBegin && rva < kRvaGameClientVtEnd);
}

bool IsTrivialOrPureFn(uintptr_t fnVa, uintptr_t imgBase) noexcept {
    if (!imgBase || fnVa < imgBase) return true;
    const uintptr_t rva = fnVa - imgBase;
    return (rva == kRvaPureCallFn || rva == kRvaNoopRet0Fn || rva == kRvaNoopRetVoidFn || rva == kRvaNoopRet1Fn);
}

// 已知短于 28 槽的 Engine/Input 设备与辅助虚表 (避免与相邻 .rdata 虚表粘连误判 >=28 槽)
bool IsKnownShortInputDeviceVt(uintptr_t vtVa, uintptr_t imgBase) noexcept {
    if (!imgBase || vtVa < imgBase) return false;
    const uintptr_t rva = vtVa - imgBase;
    static constexpr uintptr_t kShortVts[] = {
        0x2AFD2D0, 0x2AFD320, 0x2AFD8E8, 0x2AFD948, 0x2AFD9B0,
        0x2AFDA08, 0x2AFDAC8, 0x2AFDCB8, 0x2AFDD10, 0x2AFDD50,
        0x2B07D60
    };
    for (uintptr_t s : kShortVts) {
        if (rva == s) return true;
    }
    return false;
}

size_t MeasureVTableExecSlots(uintptr_t vtVa, uintptr_t imgBase, size_t maxSlots) noexcept {
    if (!IsInRdataSection(vtVa, imgBase)) return 0;
    size_t count = 0;
    for (size_t i = 0; i < maxSlots; ++i) {
        uintptr_t fn = 0;
        if (!SafeReadMem(vtVa + i * sizeof(uintptr_t), &fn, sizeof(fn)) || !IsInBf1ExecSections(fn, imgBase)) {
            break;
        }
        ++count;
    }
    return count;
}

bool ValidateInputCacheBuffer(uintptr_t cachePtr, size_t& outFlBufOff, uint8_t& outDisableFlag) noexcept {
    outFlBufOff = 0x04;
    outDisableFlag = 0xFF;
    if (!IsSafeHeapWriteTarget(cachePtr, 8 + kConceptSize * sizeof(float)) || (cachePtr & 0x7) != 0) {
        return false;
    }
    // 排除大页对齐全零虚拟保留块 (修复 Wave 2 对 0x40000000 / 0x41000000 的误报)
    if ((cachePtr & 0xFFFFFULL) == 0) {
        return false;
    }
    uint8_t headByte = 0xFF;
    SafeReadMem(cachePtr, &headByte, sizeof(headByte));

    const size_t offsets[2] = { 0x04, 0x00 };
    for (size_t bufOff : offsets) {
        if (bufOff == 0x04 && headByte > 1) {
            continue;
        }
        float buf[kConceptSize]{};
        if (!SafeReadMem(cachePtr + bufOff, buf, sizeof(buf))) continue;
        uint32_t zeros = 0;
        bool allOk = true;
        for (size_t i = 0; i < kConceptSize; ++i) {
            if (!std::isfinite(buf[i]) || std::fabs(buf[i]) > 50.0f) {
                allOk = false;
                break;
            }
            if (i <= kConceptFire && std::fabs(buf[i]) > 10.0f) {
                allOk = false;
                break;
            }
            if (buf[i] == 0.0f) ++zeros;
        }
        if (allOk && zeros >= 200) {
            outFlBufOff = bufOff;
            outDisableFlag = headByte;
            return true;
        }
    }
    return false;
}

// 穿透最多 3 层 Denuvo .link -> .xcode E9 rel32 跳板，检查是否为 MSVC 多重继承 this-adjust (`sub/add/lea rcx, -secOff`)
bool IsSubRcxThunk(uintptr_t fnVa, uintptr_t imgBase, uint8_t expectedSubByte) noexcept {
    uintptr_t cur = fnVa;
    const uint8_t negByte = static_cast<uint8_t>(-static_cast<int8_t>(expectedSubByte));
    for (int hop = 0; hop < 4; ++hop) {
        if (!IsInBf1ExecSections(cur, imgBase)) return false;
        uint8_t b[8]{};
        if (!SafeReadMem(cur, b, sizeof(b))) return false;
        // sub rcx, imm8 (48 83 E9 xx)
        if (b[0] == 0x48 && b[1] == 0x83 && b[2] == 0xE9 && b[3] == expectedSubByte) {
            return true;
        }
        // add rcx, -imm8 (48 83 C1 -xx)
        if (b[0] == 0x48 && b[1] == 0x83 && b[2] == 0xC1 && b[3] == negByte) {
            return true;
        }
        // lea rcx, [rcx - imm8] (48 8D 49 -xx)
        if (b[0] == 0x48 && b[1] == 0x8D && b[2] == 0x49 && b[3] == negByte) {
            return true;
        }
        if (b[0] == 0xE9) {
            int32_t rel = 0;
            std::memcpy(&rel, &b[1], sizeof(rel));
            cur = cur + 5 + static_cast<intptr_t>(rel);
            continue;
        }
        break;
    }
    return false;
}

bool InstallBorderHookPlanLocked(
    const BorderHookPlan& plan,
    uintptr_t imgBase,
    uintptr_t nodeBase,
    size_t cacheOff,
    size_t flBufOff,
    const std::string& extraTag)
{
    if (!plan.ownerAddr || !plan.origVtVa || plan.slot >= 64) return false;
    std::memset(g_borderShadowStorage.entries, 0, sizeof(g_borderShadowStorage.entries));
    SafeReadMem(plan.origVtVa - sizeof(uintptr_t), &g_borderShadowStorage.entries[0], sizeof(uintptr_t));
    for (size_t i = 0; i < 64; ++i) {
        uintptr_t slotVal = 0;
        if (!SafeReadMem(plan.origVtVa + i * sizeof(uintptr_t), &slotVal, sizeof(slotVal))) {
            if (i <= plan.slot) return false;
            break;
        }
        g_borderShadowStorage.entries[1 + i] = slotVal;
    }
    const uintptr_t origFnVa = g_borderShadowStorage.entries[1 + plan.slot];
    if (!IsInBf1ExecSections(origFnVa, imgBase) || IsTrivialOrPureFn(origFnVa, imgBase)) {
        return false;
    }

    g_borderShadowStorage.entries[1 + plan.slot] = reinterpret_cast<uintptr_t>(&Hooked_BorderInputNode_PreFrameUpdate);
    g_origBorderPreFrame.store(origFnVa, std::memory_order_release);
    g_borderNodeBaseAddr.store(nodeBase, std::memory_order_release);
    g_borderCachePtrOff.store(cacheOff, std::memory_order_release);
    g_borderFlBufOff.store(flBufOff, std::memory_order_release);
    g_borderVPtrOwnerAddr.store(plan.ownerAddr, std::memory_order_release);
    g_borderOrigVtVa.store(plan.origVtVa, std::memory_order_release);
    g_borderActiveSlot.store(plan.slot, std::memory_order_release);
    g_borderShadowInstalled.store(true, std::memory_order_release);

    const uintptr_t shadowAddr = g_borderShadowStorage.VTableAddr();
    if (!SafeSwapVPtrAtomic(plan.ownerAddr, plan.origVtVa, shadowAddr)) {
        g_borderShadowInstalled.store(false, std::memory_order_release);
        g_borderVPtrOwnerAddr.store(0, std::memory_order_release);
        g_borderOrigVtVa.store(0, std::memory_order_release);
        g_origBorderPreFrame.store(0, std::memory_order_release);
        return false;
    }

    uintptr_t cachePtr = 0;
    SafeReadMem(nodeBase + cacheOff, &cachePtr, sizeof(cachePtr));
    std::ostringstream oss;
    oss << "[WeaponBridge] ShadowVTable installed (BorderInputNode::preFrameUpdate/" << plan.tag << ") node=0x"
        << std::hex << std::uppercase << nodeBase
        << " owner=0x" << plan.ownerAddr
        << " cache(+0x" << cacheOff << "+0x" << flBufOff << ")=0x" << cachePtr
        << " origVt=+0x" << (plan.origVtVa - imgBase)
        << " slot=" << std::dec << plan.slot
        << " origFn=+0x" << std::hex << (origFnVa - imgBase);
    if (!extraTag.empty()) {
        oss << " " << extraTag;
    }
    bf1vr::Log(oss.str());
    return true;
}

void DumpBorderNodeDiagnostics(uintptr_t imgBase, uintptr_t node) {
    if (!imgBase || !IsValidUserPtr(node)) return;
    std::ostringstream oss;
    oss << "[WeaponBridge] BorderInputNode DIAG node=0x" << std::hex << std::uppercase << node << " members(+0x00..+0x98):";
    for (size_t off = 0; off <= 0x98; off += 8) {
        uintptr_t v = 0;
        if (!SafeReadMem(node + off, &v, sizeof(v)) || v == 0) continue;
        if (IsInRdataSection(v, imgBase)) {
            oss << " +0x" << off << "=VT(+0x" << (v - imgBase) << ")";
        } else if (IsValidUserPtr(v)) {
            uintptr_t subVt = 0;
            if (SafeReadMem(v, &subVt, sizeof(subVt)) && IsInRdataSection(subVt, imgBase)) {
                oss << " +0x" << off << "->0x" << v << "(vt=+0x" << (subVt - imgBase) << ")";
            } else {
                oss << " +0x" << off << "=0x" << v;
            }
        }
    }
    bf1vr::Log(oss.str());
}

// =============================================================================
// Shadow VTable #6 (Wave 4.1): IMouse::vt[3] (+0x5D92310 preFrameUpdate) & vt[4] (+0x5D923B0 peekUpdate)
//   实机 PID 28892 100% 验证完整客户端+本地服务端炮塔链路：
//     IMouse::vt[3] -> RawInputMouseDevice::vt[1] 拷贝 pending (+0xC4) -> current (+0xB0/+0xB4)
//     -> BorderInputNode / IMouse::vt[8] 读 +0xB0/+0xB4 -> EntryInputState
//     -> ClientAimEntity::update (+0x13E96B0) -> ClientSoldierAimingSimulation (+0x30/+0x34/+0x40/+0x44)
//     -> ClientAimRotationBoneComponent (3D 机枪骨骼 + 1P 握把双手) + EntryInputState #2 (+0x4F8/+0x4FC)
//     -> 本地 ServerVehicleEntity / ServerAimEntity / ServerRotationBody / ServerWeaponComponent 真实弹道发弹！
//   严守零步兵回归隔离：当 !snap.active（步兵/菜单/过场）时 100% 透传，零写入 RawInputMouseDevice！
// =============================================================================
void InjectMountedTurretMouseDeltaLocked(uintptr_t imouseSelf, float deltaTime) noexcept {
    const uintptr_t imgBase = g_cachedImgBase;
    if (!imgBase) return;

    SimMountedWeaponSnapshot snap{};
    const bool mountedActive = TryReadSimMountedWeapon(snap) && snap.active;
    SimInfantryAimServoSnapshot infSnap{};
    const bool infantryServoActive = !mountedActive && TryReadSimInfantryAimServo(infSnap) &&
                                     infSnap.active && infSnap.aimingSimPtr != 0;

    if (!mountedActive && !infantryServoActive) {
        g_imouseFracX = 0.0f;
        g_imouseFracY = 0.0f;
        g_imouseOnlineWeaponComp = 0;
        g_imouseOnlineHasPrev = false;
        g_imouseOnlinePrevDx = 0;
        g_imouseDirectHasPrev = false;
        g_imouseDirectPrevDx = 0;
        g_imouseOnlineScale = 1.0f;
        g_imouseOnlineScaleDiag.store(1.0f, std::memory_order_relaxed);
        g_infantryImouseHasPrev = false;
        g_infantryImouseFracX = 0.0f;
        g_infantryImouseFracY = 0.0f;
        g_infantryImousePrevDx = 0;
        g_infantryImousePrevDy = 0;
        g_lastInjectedMouseDx.store(0, std::memory_order_relaxed);
        g_lastInjectedMouseDy.store(0, std::memory_order_relaxed);
        return;
    }

    uintptr_t rawMouse = 0, rawVt = 0;
    if (!SafeReadMem(imouseSelf + kOffRawMouseInIMouse, &rawMouse, sizeof(rawMouse)) ||
        !IsSafeHeapWriteTarget(rawMouse + kOffDeltaXInRawMouse, sizeof(int32_t) * 2) ||
        !SafeReadMem(rawMouse, &rawVt, sizeof(rawVt)) ||
        rawVt != imgBase + kRvaRawInputMouseVTable)
    {
        return;
    }

    float mouseSens = 0.07f;
    SafeReadMem(imouseSelf + kOffMouseSensInIMouse, &mouseSens, sizeof(mouseSens));
    if (!std::isfinite(mouseSens) || mouseSens < 0.01f || mouseSens > 2.0f) {
        mouseSens = 0.07f;
    }

    if (infantryServoActive) {
        g_imouseOnlineHasPrev = false;
        g_imouseDirectHasPrev = false;
        if (infSnap.aimingSimPtr != g_infantryImouseAimSim) {
            g_infantryImouseAimSim = infSnap.aimingSimPtr;
            g_infantryImouseScale = 0.40f;
            g_infantryImouseFracX = 0.0f;
            g_infantryImouseFracY = 0.0f;
            g_infantryImouseHasPrev = false;
            g_infantryImousePrevDx = 0;
            g_infantryImousePrevDy = 0;
            g_infantryImousePitchFlipStreak = 0;
        }

        uintptr_t simVp = 0;
        float curYaw = 0.0f, curPitch = 0.0f;
        int32_t addDx = 0, addDy = 0;
        if (SafeReadMem(infSnap.aimingSimPtr, &simVp, sizeof(simVp)) &&
            simVp == imgBase + kRvaSoldierAimingSimVTable &&
            SafeReadMem(infSnap.aimingSimPtr + kOffYawInAimSim, &curYaw, sizeof(curYaw)) &&
            SafeReadMem(infSnap.aimingSimPtr + kOffPitchInAimSim, &curPitch, sizeof(curPitch)) &&
            std::isfinite(curYaw) && std::isfinite(curPitch))
        {
            const float curYawSigned = FrostbiteWeaponBridge::WrapAngleSignedPi(curYaw);
            if (g_infantryImouseHasPrev && std::abs(g_infantryImousePrevDx) >= 6) {
                const float actualDeltaYaw = FrostbiteWeaponBridge::WrapAngleSignedPi(
                    curYawSigned - g_infantryImousePrevYawSigned);
                g_infantryImouseScale = FrostbiteWeaponBridge::UpdateMountedOnlineCountsScale(
                    g_infantryImouseScale,
                    g_infantryImousePrevDx,
                    g_infantryImousePrevSens,
                    actualDeltaYaw);
            }
            if (g_infantryImouseHasPrev && std::abs(g_infantryImousePrevDy) >= 8) {
                const float actualDeltaPitch = curPitch - g_infantryImousePrevPitch;
                if (FrostbiteWeaponBridge::EvaluateInfantryMousePitchPolarityFlip(
                        g_infantryImousePrevDy,
                        g_infantryImousePrevSens,
                        g_infantryImouseScale,
                        actualDeltaPitch,
                        g_infantryImouseInvertY,
                        g_infantryImousePitchFlipStreak,
                        3u))
                {
                    g_infantryImouseInvertY = !g_infantryImouseInvertY;
                    bf1vr::Log(std::string("[WeaponBridge] Infantry IMouse pitch polarity auto-flipped -> invertY=") +
                               (g_infantryImouseInvertY ? "1" : "0"));
                }
            }

            FrostbiteWeaponBridge::ComputeInfantryAimServoMouseDelta(
                curYaw, curPitch,
                infSnap.targetYawRad, infSnap.targetPitchRad,
                mouseSens, g_infantryImouseScale,
                g_infantryImouseInvertY,
                g_infantryImouseFracX, g_infantryImouseFracY,
                addDx, addDy);

            g_infantryImouseHasPrev = true;
            g_infantryImousePrevYawSigned = curYawSigned;
            g_infantryImousePrevPitch = curPitch;
            g_infantryImousePrevDx = addDx;
            g_infantryImousePrevDy = addDy;
            g_infantryImousePrevSens = mouseSens;
        }

        g_lastInjectedMouseDx.store(addDx, std::memory_order_relaxed);
        g_lastInjectedMouseDy.store(addDy, std::memory_order_relaxed);

        if (addDx != 0) {
            int32_t curDx = 0;
            if (SafeReadMem(rawMouse + kOffDeltaXInRawMouse, &curDx, sizeof(curDx))) {
                const int32_t nextDx = std::clamp(curDx + addDx, -4000, 4000);
                SafeWriteMem(rawMouse + kOffDeltaXInRawMouse, &nextDx, sizeof(nextDx));
            }
        }
        if (addDy != 0) {
            int32_t curDy = 0;
            if (SafeReadMem(rawMouse + kOffDeltaYInRawMouse, &curDy, sizeof(curDy))) {
                const int32_t nextDy = std::clamp(curDy + addDy, -4000, 4000);
                SafeWriteMem(rawMouse + kOffDeltaYInRawMouse, &nextDy, sizeof(nextDy));
            }
        }
        return;
    }

    g_infantryImouseHasPrev = false;

    if (snap.weaponCompPtr != g_imouseOnlineWeaponComp) {
        g_imouseOnlineWeaponComp = snap.weaponCompPtr;
        g_imouseOnlineHasPrev = false;
        g_imouseOnlinePrevDx = 0;
        g_imouseDirectHasPrev = false;
        g_imouseDirectPrevDx = 0;
        g_imouseOnlineScale = 1.0f;
        g_imouseOnlineScaleDiag.store(1.0f, std::memory_order_relaxed);
    }

    int32_t addDx = 0, addDy = 0;
    if (!snap.isDamped && snap.hasTargetPose && snap.aimingSimPtr && !snap.useDirectBarrelServo) {
        g_imouseDirectHasPrev = false;
        uintptr_t simVp = 0;
        float curYaw = 0.0f, curPitch = 0.0f;
        if (SafeReadMem(snap.aimingSimPtr, &simVp, sizeof(simVp)) &&
            simVp == imgBase + kRvaSoldierAimingSimVTable &&
            SafeReadMem(snap.aimingSimPtr + kOffYawInAimSim, &curYaw, sizeof(curYaw)) &&
            SafeReadMem(snap.aimingSimPtr + kOffPitchInAimSim, &curPitch, sizeof(curPitch)))
        {
            // Wave 4.2 / 14: 有界 [0.35x, 6.00x] 单 Tick 在线闭环 countsPerRad 精修（自动适配空战/坦克副手支架机枪倍率，且在机械止挡处防风偏）
            const float curYawSigned = FrostbiteWeaponBridge::WrapAngleSignedPi(curYaw);
            if (g_imouseOnlineHasPrev && std::abs(g_imouseOnlinePrevDx) >= 6) {
                const float actualDeltaYaw = FrostbiteWeaponBridge::WrapAngleSignedPi(curYawSigned - g_imouseOnlinePrevYawSigned);
                g_imouseOnlineScale = FrostbiteWeaponBridge::UpdateMountedOnlineCountsScale(
                    g_imouseOnlineScale,
                    g_imouseOnlinePrevDx,
                    g_imouseOnlinePrevSens,
                    actualDeltaYaw);
                g_imouseOnlineScaleDiag.store(g_imouseOnlineScale, std::memory_order_relaxed);
            }

            FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
                curYaw, curPitch,
                snap.targetSimYawRad, snap.targetSimPitchRad,
                mouseSens,
                g_imouseFracX, g_imouseFracY,
                addDx, addDy,
                snap.wrapYaw360,
                g_imouseOnlineScale);

            g_imouseOnlineHasPrev = true;
            g_imouseOnlinePrevYawSigned = curYawSigned;
            g_imouseOnlinePrevDx = addDx;
            g_imouseOnlinePrevSens = mouseSens;
        }
    } else if (!snap.isDamped && snap.hasTargetPose && snap.useDirectBarrelServo && snap.clientWeaponPtr) {
        // Wave 4.3 / 14: 无 ClientAimEntity 的载具纯机枪席位（如 Mark V 3/4 号舱侧机枪）：
        //   每仿真 Tick 直接读取实时 ClientWeapon::m_shootSpace (+0x40)，计算相对枪管局部误差 (errYaw, errPitch) 并同步执行 [0.35x, 6.00x] 在线缩放精修！
        g_imouseOnlineHasPrev = false;
        DirectX::XMFLOAT4X4 curShoot{};
        if (IsClientWeaponOrIndirectObject(snap.clientWeaponPtr, imgBase) &&
            SafeReadMem(snap.clientWeaponPtr + kOffShootSpaceInClientWeapon, &curShoot, sizeof(curShoot)) &&
            IsOrthonormal3x3(curShoot))
        {
            const DirectX::XMFLOAT3 curLeft(curShoot._11, curShoot._12, curShoot._13);
            const DirectX::XMFLOAT3 curFwd(curShoot._31, curShoot._32, curShoot._33);
            if (g_imouseDirectHasPrev && std::abs(g_imouseDirectPrevDx) >= 6) {
                const float dotL = curFwd.x * g_imouseDirectPrevLeft.x + curFwd.y * g_imouseDirectPrevLeft.y + curFwd.z * g_imouseDirectPrevLeft.z;
                const float dotF = curFwd.x * g_imouseDirectPrevFwd.x  + curFwd.y * g_imouseDirectPrevFwd.y  + curFwd.z * g_imouseDirectPrevFwd.z;
                const float actualDeltaYaw = -std::atan2(dotL, dotF);
                g_imouseOnlineScale = FrostbiteWeaponBridge::UpdateMountedOnlineCountsScale(
                    g_imouseOnlineScale,
                    g_imouseDirectPrevDx,
                    g_imouseDirectPrevSens,
                    actualDeltaYaw);
                g_imouseOnlineScaleDiag.store(g_imouseOnlineScale, std::memory_order_relaxed);
            }

            float errYaw = 0.0f, errPitch = 0.0f;
            if (FrostbiteWeaponBridge::ComputeDirectBarrelLocalErrorYawPitch(
                    curShoot, snap.desiredWorldFwdF, errYaw, errPitch))
            {
                errYaw = std::clamp(errYaw, -1.45f, 1.45f);
                errPitch = std::clamp(errPitch, -1.10f, 1.10f);
                FrostbiteWeaponBridge::ComputeMountedTurretServoMouseDelta(
                    0.0f, 0.0f,
                    errYaw, errPitch,
                    mouseSens,
                    g_imouseFracX, g_imouseFracY,
                    addDx, addDy,
                    false,
                    g_imouseOnlineScale);
            }

            g_imouseDirectHasPrev  = true;
            g_imouseDirectPrevLeft = curLeft;
            g_imouseDirectPrevFwd  = curFwd;
            g_imouseDirectPrevDx   = addDx;
            g_imouseDirectPrevSens = mouseSens;
        }
    } else if (snap.isDamped) {
        g_imouseOnlineHasPrev = false;
        g_imouseDirectHasPrev = false;
        if (g_xinputTurretAuthorityActive.load(std::memory_order_acquire)) {
            // Wave 4.4 单一控制权闸门：Virtual XInput 已接管阻尼炮塔右摇杆时严禁叠加鼠标增量！
            g_imouseFracX = 0.0f;
            g_imouseFracY = 0.0f;
        } else {
            float imouseDtScale44 = 0.0f;
            float vehSens1C = 0.20f;
            SafeReadMem(imouseSelf + kOffDtScaleInIMouse, &imouseDtScale44, sizeof(imouseDtScale44));
            SafeReadMem(imouseSelf + kOffVehSensInIMouse, &vehSens1C, sizeof(vehSens1C));
            FrostbiteWeaponBridge::ComputeDampedTurretStickMouseDelta(
                snap.turretAimStickX, snap.turretAimStickY,
                deltaTime, mouseSens,
                g_imouseFracX, g_imouseFracY,
                addDx, addDy,
                imouseDtScale44, vehSens1C);
        }
    }

    g_lastInjectedMouseDx.store(addDx, std::memory_order_relaxed);
    g_lastInjectedMouseDy.store(addDy, std::memory_order_relaxed);

    if (addDx != 0) {
        int32_t curDx = 0;
        if (SafeReadMem(rawMouse + kOffDeltaXInRawMouse, &curDx, sizeof(curDx))) {
            const int32_t nextDx = std::clamp(curDx + addDx, -4000, 4000);
            SafeWriteMem(rawMouse + kOffDeltaXInRawMouse, &nextDx, sizeof(nextDx));
        }
    }
    if (addDy != 0) {
        int32_t curDy = 0;
        if (SafeReadMem(rawMouse + kOffDeltaYInRawMouse, &curDy, sizeof(curDy))) {
            const int32_t nextDy = std::clamp(curDy + addDy, -4000, 4000);
            SafeWriteMem(rawMouse + kOffDeltaYInRawMouse, &nextDy, sizeof(nextDy));
        }
    }
}

void __fastcall Hooked_IMouse_PreFrameUpdate(void* thisPtr, float deltaTime) {
    using PFN_IMousePreFrame = void(__fastcall*)(void*, float);
    const uintptr_t origVa = g_origIMousePreFrame.load(std::memory_order_acquire);
    if (!origVa) return;

    static thread_local bool t_inIMouseHook = false;
    if (t_inIMouseHook) {
        reinterpret_cast<PFN_IMousePreFrame>(origVa)(thisPtr, deltaTime);
        return;
    }
    t_inIMouseHook = true;
    reinterpret_cast<PFN_IMousePreFrame>(origVa)(thisPtr, deltaTime);

    const uintptr_t self = reinterpret_cast<uintptr_t>(thisPtr);
    if (self != 0 && self == g_imouseShadowTarget.load(std::memory_order_acquire)) {
        g_imouseVt3Hits.fetch_add(1, std::memory_order_relaxed);
        g_mountedMouseHookTicks.fetch_add(1, std::memory_order_relaxed);
        InjectMountedTurretMouseDeltaLocked(self, deltaTime);
    }
    t_inIMouseHook = false;
}

void __fastcall Hooked_IMouse_PeekUpdate(void* thisPtr, float deltaTime) {
    using PFN_IMousePeek = void(__fastcall*)(void*, float);
    const uintptr_t origVa = g_origIMousePeekUpdate.load(std::memory_order_acquire);
    if (!origVa) return;

    static thread_local bool t_inIMousePeek = false;
    if (t_inIMousePeek) {
        reinterpret_cast<PFN_IMousePeek>(origVa)(thisPtr, deltaTime);
        return;
    }
    t_inIMousePeek = true;
    reinterpret_cast<PFN_IMousePeek>(origVa)(thisPtr, deltaTime);

    const uintptr_t self = reinterpret_cast<uintptr_t>(thisPtr);
    if (self != 0 &&
        self == g_imouseShadowTarget.load(std::memory_order_acquire) &&
        g_imouseVt3Hits.load(std::memory_order_relaxed) == 0)
    {
        g_mountedMouseHookTicks.fetch_add(1, std::memory_order_relaxed);
        InjectMountedTurretMouseDeltaLocked(self, deltaTime);
    }
    t_inIMousePeek = false;
}

bool EnsureIMouseShadowVTable(uintptr_t imgBase, uintptr_t imousePtr) {
    if (!imgBase || !IsSafeHeapWriteTarget(imousePtr, sizeof(uintptr_t)) || (imousePtr & 0x7) != 0) {
        return false;
    }

    const uintptr_t shadowAddr = g_imouseShadowStorage.VTableAddr();
    if (g_imouseShadowInstalled.load(std::memory_order_acquire) &&
        g_imouseShadowTarget.load(std::memory_order_acquire) == imousePtr)
    {
        uintptr_t curVt = 0;
        if (SafeReadMem(imousePtr, &curVt, sizeof(curVt)) && curVt == shadowAddr) {
            return true;
        }
    }

    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    const uintptr_t expectedOrigVt = imgBase + kRvaIMouseVTable;
    const uintptr_t prevTarget = g_imouseShadowTarget.load(std::memory_order_acquire);
    if (prevTarget != 0 && prevTarget != imousePtr && g_imouseShadowInstalled.load(std::memory_order_acquire)) {
        SafeSwapVPtrAtomic(prevTarget, shadowAddr, expectedOrigVt);
        g_imouseShadowTarget.store(0, std::memory_order_release);
        g_imouseShadowInstalled.store(false, std::memory_order_release);
    }

    uintptr_t curVt = 0;
    if (!SafeReadMem(imousePtr, &curVt, sizeof(curVt))) return false;
    if (curVt == shadowAddr) {
        g_imouseShadowTarget.store(imousePtr, std::memory_order_release);
        g_imouseShadowInstalled.store(true, std::memory_order_release);
        return true;
    }
    if (curVt != expectedOrigVt) return false;

    std::memset(g_imouseShadowStorage.entries, 0, sizeof(g_imouseShadowStorage.entries));
    SafeReadMem(expectedOrigVt - sizeof(uintptr_t), &g_imouseShadowStorage.entries[0], sizeof(uintptr_t));
    constexpr size_t kIMouseSlots = 32;
    for (size_t i = 0; i < kIMouseSlots; ++i) {
        uintptr_t fn = 0;
        if (!SafeReadMem(expectedOrigVt + i * sizeof(uintptr_t), &fn, sizeof(fn))) {
            if (i <= kSlotIMousePeekUpdate) return false;
            break;
        }
        g_imouseShadowStorage.entries[1 + i] = fn;
    }

    const uintptr_t origPre  = g_imouseShadowStorage.entries[1 + kSlotIMousePreFrameUpdate];
    const uintptr_t origPeek = g_imouseShadowStorage.entries[1 + kSlotIMousePeekUpdate];
    if (!IsInBf1ExecSections(origPre, imgBase) || !IsInBf1ExecSections(origPeek, imgBase)) {
        return false;
    }

    g_imouseShadowStorage.entries[1 + kSlotIMousePreFrameUpdate] = reinterpret_cast<uintptr_t>(&Hooked_IMouse_PreFrameUpdate);
    g_imouseShadowStorage.entries[1 + kSlotIMousePeekUpdate]     = reinterpret_cast<uintptr_t>(&Hooked_IMouse_PeekUpdate);
    g_origIMousePreFrame.store(origPre, std::memory_order_release);
    g_origIMousePeekUpdate.store(origPeek, std::memory_order_release);
    g_imouseShadowTarget.store(imousePtr, std::memory_order_release);
    g_imouseShadowInstalled.store(true, std::memory_order_release);

    if (!SafeSwapVPtrAtomic(imousePtr, expectedOrigVt, shadowAddr)) {
        g_imouseShadowTarget.store(0, std::memory_order_release);
        g_imouseShadowInstalled.store(false, std::memory_order_release);
        return false;
    }

    uintptr_t rawMouse = 0;
    SafeReadMem(imousePtr + kOffRawMouseInIMouse, &rawMouse, sizeof(rawMouse));
    std::ostringstream oss;
    oss << "[WeaponBridge] ShadowVTable installed (IMouse::vt[3/4]_MountedTurretServo) obj=0x"
        << std::hex << std::uppercase << imousePtr
        << " rawMouse=0x" << rawMouse
        << " origVt=+0x" << kRvaIMouseVTable
        << " origVt3=+0x" << (origPre - imgBase)
        << " origVt4=+0x" << (origPeek - imgBase)
        << " shadowVt=0x" << shadowAddr;
    bf1vr::Log(oss.str());
    return true;
}

void UninstallIMouseShadowVTable() {
    ClearSimMountedWeapon();
    ClearSimInfantryAimServo();
    g_imouseFracX = 0.0f;
    g_imouseFracY = 0.0f;
    g_imouseOnlineWeaponComp = 0;
    g_imouseOnlineHasPrev = false;
    g_imouseOnlinePrevDx = 0;
    g_imouseDirectHasPrev = false;
    g_imouseDirectPrevDx = 0;
    g_imouseOnlineScale = 1.0f;
    g_imouseOnlineScaleDiag.store(1.0f, std::memory_order_relaxed);
    g_infantryImouseAimSim = 0;
    g_infantryImouseScale = 0.40f;
    g_infantryImouseFracX = 0.0f;
    g_infantryImouseFracY = 0.0f;
    g_infantryImouseHasPrev = false;
    g_infantryImousePrevDx = 0;
    g_infantryImousePrevDy = 0;
    g_infantryImousePitchFlipStreak = 0;
    EnsureImageBoundsCached();
    if (!g_cachedImgBase) return;
    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    const uintptr_t oldTarget = g_imouseShadowTarget.load(std::memory_order_acquire);
    const uintptr_t shadowAddr = g_imouseShadowStorage.VTableAddr();
    if (oldTarget != 0 && g_imouseShadowInstalled.load(std::memory_order_acquire)) {
        const bool restored = SafeSwapVPtrAtomic(oldTarget, shadowAddr, g_cachedImgBase + kRvaIMouseVTable);
        std::ostringstream oss;
        oss << "[WeaponBridge] ShadowVTable uninstall (IMouse::vt[3/4]_MountedTurretServo) obj=0x"
            << std::hex << std::uppercase << oldTarget << " casRestored=" << std::dec << (restored ? 1 : 0);
        bf1vr::Log(oss.str());
    }
    g_imouseShadowTarget.store(0, std::memory_order_release);
    g_imouseShadowInstalled.store(false, std::memory_order_release);
    g_origIMousePreFrame.store(0, std::memory_order_release);
    g_origIMousePeekUpdate.store(0, std::memory_order_release);
    g_mountedMouseHookTicks.store(0, std::memory_order_relaxed);
    g_imouseVt3Hits.store(0, std::memory_order_relaxed);
}

// =============================================================================
// Shadow VTable #8 (Wave 4.4): IKeyboard::vt[3] (+0xB5C9A0 -> +0x5D92220 preFrameUpdate)
//   实机 PID 30244 100% 验证进程内键盘零补丁直注通道（彻底绕过 Windows 中文拼音 IME HKL=0x08040804 吞键！）：
//     - origVt3(this, dt) 调用 RawKeyboard::vt[1] 将物理键 pending (+0x1B8) 拷贝至 current (+0xB8..+0x1B6)
//     - 本钩子仅对存在合成按下或合成释放边沿的 idk in [1..220] 修改 [rkb + 0xB8 + idk]
//       (0x01=isDown, 0x02=wentDown, 0x04=wentUp)，完全不碰物理键与 +0x2B8 typingMode！
// =============================================================================
void SetInProcessKeyHoldInternal(uint8_t idkScanCode, bool held) noexcept {
    if (idkScanCode < 1u || idkScanCode > kMaxSafeIdkScanCode) return;
    std::lock_guard<std::mutex> lock(g_ikbStateMutex);
    g_ikbHeld[idkScanCode] = held;
}

void QueueInProcessKeyPulseInternal(uint8_t idkScanCode, uint32_t minSimTicks, float minDurationSeconds) noexcept {
    if (idkScanCode < 1u || idkScanCode > kMaxSafeIdkScanCode) return;
    const uint32_t ticks = std::clamp(minSimTicks, 1u, 180u);
    const float secs = std::clamp(std::isfinite(minDurationSeconds) ? minDurationSeconds : 0.070f, 0.0f, 3.0f);
    std::lock_guard<std::mutex> lock(g_ikbStateMutex);
    if (ticks > g_ikbPulseTicks[idkScanCode]) g_ikbPulseTicks[idkScanCode] = ticks;
    if (secs  > g_ikbPulseSec[idkScanCode])   g_ikbPulseSec[idkScanCode]   = secs;
}

void ReleaseAllInProcessKeysInternal() noexcept {
    std::lock_guard<std::mutex> lock(g_ikbStateMutex);
    std::memset(g_ikbHeld, 0, sizeof(g_ikbHeld));
    std::memset(g_ikbPulseTicks, 0, sizeof(g_ikbPulseTicks));
    std::memset(g_ikbPulseSec, 0, sizeof(g_ikbPulseSec));
}

// Wave 12: Phase 1 载具合成按键边沿与释放追踪（确保离车/退回菜单时绝不卡键 X/Space/LeftCtrl）
bool   g_prevVehicleSelfRepairHeld = false;
bool   g_prevAirshipAltUpHeld      = false;
bool   g_prevAirshipAltDownHeld    = false;
int8_t g_prevRequestedVehicleSlot  = -1;

void ReleaseVehicleSyntheticKeys() noexcept {
    if (g_prevVehicleSelfRepairHeld) {
        SetInProcessKeyHoldInternal(IdkKey::X, false);
        g_prevVehicleSelfRepairHeld = false;
    }
    if (g_prevAirshipAltUpHeld) {
        SetInProcessKeyHoldInternal(IdkKey::Space, false);
        g_prevAirshipAltUpHeld = false;
    }
    if (g_prevAirshipAltDownHeld) {
        SetInProcessKeyHoldInternal(IdkKey::LeftCtrl, false);
        g_prevAirshipAltDownHeld = false;
    }
    g_prevRequestedVehicleSlot = -1;
}

void __fastcall Hooked_IKeyboard_PreFrameUpdate(void* thisPtr, float deltaTime, void* r8, void* r9) {
    using PFN_IkbPreFrame = void(__fastcall*)(void*, float, void*, void*);
    const uintptr_t origVa = g_origIkbPreFrame.load(std::memory_order_acquire);
    if (!origVa) return;

    static thread_local bool t_inIkbHook = false;
    if (t_inIkbHook) {
        reinterpret_cast<PFN_IkbPreFrame>(origVa)(thisPtr, deltaTime, r8, r9);
        return;
    }
    t_inIkbHook = true;
    reinterpret_cast<PFN_IkbPreFrame>(origVa)(thisPtr, deltaTime, r8, r9);

    const uintptr_t self = reinterpret_cast<uintptr_t>(thisPtr);
    const uintptr_t imgBase = g_cachedImgBase;
    if (self != 0 && imgBase != 0 && self == g_ikbShadowTarget.load(std::memory_order_acquire)) {
        g_ikbHookTicks.fetch_add(1, std::memory_order_relaxed);

        uintptr_t rkb = 0, rkbVt = 0;
        if (SafeReadMem(self + kOffRawKeyboardInIKeyboard, &rkb, sizeof(rkb)) &&
            IsValidUserPtr(rkb) && (rkb & 0x7) == 0 &&
            SafeReadMem(rkb, &rkbVt, sizeof(rkbVt)) &&
            rkbVt == imgBase + kRvaRawKeyboardVTable &&
            IsSafeHeapWriteTarget(rkb + kOffCurKeysInRawKeyboard, 0x100))
        {
            const float clampedDt = std::clamp(std::isfinite(deltaTime) ? deltaTime : 0.016f, 0.001f, 0.10f);
            bool wantDown[kMaxSafeIdkScanCode + 1]{};
            {
                std::lock_guard<std::mutex> lock(g_ikbStateMutex);
                for (uint32_t idk = 1u; idk <= kMaxSafeIdkScanCode; ++idk) {
                    const bool pulseActive = (g_ikbPulseTicks[idk] > 0u || g_ikbPulseSec[idk] > 0.0f);
                    wantDown[idk] = g_ikbHeld[idk] || pulseActive;
                    if (g_ikbPulseTicks[idk] > 0u) {
                        --g_ikbPulseTicks[idk];
                    }
                    if (g_ikbPulseSec[idk] > 0.0f) {
                        g_ikbPulseSec[idk] = (std::max)(0.0f, g_ikbPulseSec[idk] - clampedDt);
                    }
                }
            }

            for (uint32_t idk = 1u; idk <= kMaxSafeIdkScanCode; ++idk) {
                const bool nowDown = wantDown[idk];
                const bool prevDown = g_ikbPrevSyntheticDown[idk];
                if (!nowDown && !prevDown) {
                    continue; // 严禁触碰未激活的物理按键槽位，PC 物理键盘 100% 透传！
                }
                const uintptr_t keyAddr = rkb + kOffCurKeysInRawKeyboard + idk;
                uint8_t curByte = 0;
                if (SafeReadMem(keyAddr, &curByte, 1)) {
                    if (nowDown && !prevDown) {
                        curByte = static_cast<uint8_t>((curByte & ~0x04u) | 0x03u); // isDown | wentDown
                    } else if (nowDown && prevDown) {
                        curByte = static_cast<uint8_t>((curByte & ~0x04u) | 0x01u); // isDown
                    } else {
                        curByte = static_cast<uint8_t>((curByte & ~0x01u) | 0x04u); // wentUp
                    }
                    SafeWriteByte(keyAddr, curByte);
                }
                g_ikbPrevSyntheticDown[idk] = nowDown;
            }
        }

        // Wave 5: 在每仿真帧必触发的 IKeyboard::preFrameUpdate (TID_Sim) 中驱动载具/固定武器 500m 物理射线，
        // 确保即使同轴 LMG 的 ClientWeaponComponent::vt[44] 不跳帧，3D 深度准星也每帧实时更新绝不冻结！
        SimMountedWeaponSnapshot mSnap{};
        if (TryReadSimMountedWeapon(mSnap) && mSnap.active) {
            RunMountedRaycastOnSimThread(mSnap, imgBase);
        }
    }
    t_inIkbHook = false;
}

bool EnsureIKeyboardShadowVTable(uintptr_t imgBase, uintptr_t ikbPtr) {
    if (!imgBase || !IsSafeHeapWriteTarget(ikbPtr, sizeof(uintptr_t)) || (ikbPtr & 0x7) != 0) {
        return false;
    }

    const uintptr_t shadowAddr = g_ikbShadowStorage.VTableAddr();
    if (g_ikbShadowInstalled.load(std::memory_order_acquire) &&
        g_ikbShadowTarget.load(std::memory_order_acquire) == ikbPtr)
    {
        uintptr_t curVt = 0;
        if (SafeReadMem(ikbPtr, &curVt, sizeof(curVt)) && curVt == shadowAddr) {
            return true;
        }
    }

    // 严格核验 *(ikb + 0x08) 为 RawKeyboard (+0x2AFD948)
    uintptr_t rkb = 0, rkbVt = 0;
    if (!SafeReadMem(ikbPtr + kOffRawKeyboardInIKeyboard, &rkb, sizeof(rkb)) ||
        !IsSafeHeapWriteTarget(rkb + kOffCurKeysInRawKeyboard, 0x100) ||
        !SafeReadMem(rkb, &rkbVt, sizeof(rkbVt)) ||
        rkbVt != imgBase + kRvaRawKeyboardVTable)
    {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    const uintptr_t expectedOrigVt = imgBase + kRvaIKeyboardVTable;
    const uintptr_t prevTarget = g_ikbShadowTarget.load(std::memory_order_acquire);
    if (prevTarget != 0 && prevTarget != ikbPtr && g_ikbShadowInstalled.load(std::memory_order_acquire)) {
        SafeSwapVPtrAtomic(prevTarget, shadowAddr, expectedOrigVt);
        g_ikbShadowTarget.store(0, std::memory_order_release);
        g_ikbShadowInstalled.store(false, std::memory_order_release);
    }

    uintptr_t curVt = 0;
    if (!SafeReadMem(ikbPtr, &curVt, sizeof(curVt))) return false;
    if (curVt == shadowAddr) {
        g_ikbShadowTarget.store(ikbPtr, std::memory_order_release);
        g_ikbShadowInstalled.store(true, std::memory_order_release);
        return true;
    }
    if (curVt != expectedOrigVt) return false;

    std::memset(g_ikbShadowStorage.entries, 0, sizeof(g_ikbShadowStorage.entries));
    SafeReadMem(expectedOrigVt - sizeof(uintptr_t), &g_ikbShadowStorage.entries[0], sizeof(uintptr_t));
    constexpr size_t kIkbSlots = 32;
    for (size_t i = 0; i < kIkbSlots; ++i) {
        uintptr_t fn = 0;
        if (!SafeReadMem(expectedOrigVt + i * sizeof(uintptr_t), &fn, sizeof(fn))) {
            if (i <= kSlotIKeyboardPreFrame) return false;
            break;
        }
        g_ikbShadowStorage.entries[1 + i] = fn;
    }

    const uintptr_t origPre = g_ikbShadowStorage.entries[1 + kSlotIKeyboardPreFrame];
    if (!IsInBf1ExecSections(origPre, imgBase)) {
        return false;
    }

    g_ikbShadowStorage.entries[1 + kSlotIKeyboardPreFrame] = reinterpret_cast<uintptr_t>(&Hooked_IKeyboard_PreFrameUpdate);
    g_origIkbPreFrame.store(origPre, std::memory_order_release);
    g_ikbShadowTarget.store(ikbPtr, std::memory_order_release);
    g_ikbShadowInstalled.store(true, std::memory_order_release);

    if (!SafeSwapVPtrAtomic(ikbPtr, expectedOrigVt, shadowAddr)) {
        g_ikbShadowTarget.store(0, std::memory_order_release);
        g_ikbShadowInstalled.store(false, std::memory_order_release);
        return false;
    }

    std::ostringstream oss;
    oss << "[WeaponBridge] ShadowVTable installed (IKeyboard::vt[3]_InProcessKeys) obj=0x"
        << std::hex << std::uppercase << ikbPtr
        << " rawKb=0x" << rkb
        << " origVt=+0x" << kRvaIKeyboardVTable
        << " origVt3=+0x" << (origPre - imgBase)
        << " shadowVt=0x" << shadowAddr;
    bf1vr::Log(oss.str());
    return true;
}

void UninstallIKeyboardShadowVTable() {
    ReleaseAllInProcessKeysInternal();
    std::memset(g_ikbPrevSyntheticDown, 0, sizeof(g_ikbPrevSyntheticDown));
    EnsureImageBoundsCached();
    if (!g_cachedImgBase) return;
    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    const uintptr_t oldTarget = g_ikbShadowTarget.load(std::memory_order_acquire);
    const uintptr_t shadowAddr = g_ikbShadowStorage.VTableAddr();
    if (oldTarget != 0 && g_ikbShadowInstalled.load(std::memory_order_acquire)) {
        const bool restored = SafeSwapVPtrAtomic(oldTarget, shadowAddr, g_cachedImgBase + kRvaIKeyboardVTable);
        std::ostringstream oss;
        oss << "[WeaponBridge] ShadowVTable uninstall (IKeyboard::vt[3]_InProcessKeys) obj=0x"
            << std::hex << std::uppercase << oldTarget << " casRestored=" << std::dec << (restored ? 1 : 0);
        bf1vr::Log(oss.str());
    }
    g_ikbShadowTarget.store(0, std::memory_order_release);
    g_ikbShadowInstalled.store(false, std::memory_order_release);
    g_origIkbPreFrame.store(0, std::memory_order_release);
    g_ikbHookTicks.store(0, std::memory_order_relaxed);
}

void EnsureBorderInputNodeReady(uintptr_t imgBase, uint32_t tickCounter) {
    if (!imgBase) return;

    // 1. 已安装 Shadow VTable #3：若已收到真实仿真心跳则 O(1) 快速返回；若 90 帧内仍为 0 跳则安全还原并尝试下一个验证方案
    if (g_borderShadowInstalled.load(std::memory_order_acquire)) {
        if (g_nativeInputTicks.load(std::memory_order_relaxed) > 0) {
            return;
        }
        if (g_borderHookInstallTick != 0 && (tickCounter - g_borderHookInstallTick) >= 90) {
            std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
            if (!g_borderShadowInstalled.load(std::memory_order_acquire) ||
                g_nativeInputTicks.load(std::memory_order_relaxed) > 0)
            {
                return;
            }
            const uintptr_t oldOwner = g_borderVPtrOwnerAddr.load(std::memory_order_acquire);
            const uintptr_t oldOrigVt = g_borderOrigVtVa.load(std::memory_order_acquire);
            const size_t oldSlot = g_borderActiveSlot.load(std::memory_order_acquire);
            const bool restored = SafeSwapVPtrAtomic(oldOwner, g_borderShadowStorage.VTableAddr(), oldOrigVt);
            g_borderShadowInstalled.store(false, std::memory_order_release);
            g_borderVPtrOwnerAddr.store(0, std::memory_order_release);
            g_borderOrigVtVa.store(0, std::memory_order_release);
            g_origBorderPreFrame.store(0, std::memory_order_release);

            {
                std::ostringstream oss;
                oss << "[WeaponBridge] BorderInputNode watchdog: 0 ticks after 90f on owner=0x"
                    << std::hex << std::uppercase << oldOwner
                    << " origVt=+0x" << (oldOrigVt ? (oldOrigVt - imgBase) : 0)
                    << " slot=" << std::dec << oldSlot
                    << " restored=" << (restored ? 1 : 0);
                bf1vr::Log(oss.str());
            }

            const uintptr_t nodeBase = g_borderNodeBaseAddr.load(std::memory_order_acquire);
            const size_t cacheOff = g_borderCachePtrOff.load(std::memory_order_acquire);
            const size_t flBufOff = g_borderFlBufOff.load(std::memory_order_acquire);
            while (g_borderPlanIndex + 1 < g_borderPlanCount) {
                ++g_borderPlanIndex;
                if (InstallBorderHookPlanLocked(g_borderPlans[g_borderPlanIndex], imgBase, nodeBase, cacheOff, flBufOff, "watchdog-next")) {
                    g_borderHookInstallTick = tickCounter;
                    return;
                }
            }
            DumpBorderNodeDiagnostics(imgBase, nodeBase);
            g_borderExhausted = true;
        }
        return;
    }

    if (g_borderExhausted) {
        return;
    }
    if (g_borderLastProbeTick != 0 && (tickCounter - g_borderLastProbeTick) < 180) {
        return;
    }
    g_borderLastProbeTick = tickCounter;

    // 2. Wave 3.3 零补丁硬指纹自发现：
    //    扫描 .code 全局槽位 (1跳、2跳单例容器、GameClient/Input 单例成员展开至 Main->Client->m_inputNode) 与 ClientGameContext：
    //      A) node+0x00 = .rdata VTable (vt0 >= +0x2AF0000，严格排除 ANT 动画类如 +0x29EA620)
    //      B) node+0x08 (+0x10/+0x18) = 合法 InputCache* (非大页全零块, +0x04/+0x00 为 279 个有限浮点且 >=200 个 0.0f)
    //      C) 必须通过 Engine/Input 硬身份证明之一 (杜绝 100% 误报):
    //         - 成员指针 (+0x18..+0xD0) 中至少 1 个指向已实锤 Engine/Input 设备虚表集群 (+0x2AFD2D0..+0x2AFDD60 / +0x2B07D60: Keyboard/Mouse/Pad)
    //         - 或 vt0 自身位于 Engine/Input 虚表集群
    //         - 或内联次虚表 vtSec (+0x40..+0x60) 位于 Engine/Input 集群，或带 this-adjust 跳板且 vt0 位于 GameClient 区间
    struct ScoredBorderCandidate {
        int         score = -1;
        uintptr_t   node = 0;
        uintptr_t   vt0 = 0;
        size_t      vt0Slots = 0;
        uintptr_t   vtSec = 0;
        size_t      vtSecOff = 0;
        size_t      vtSecSlots = 0;
        bool        vtSecSubThunk = false;
        uintptr_t   cachePtr = 0;
        size_t      cacheOff = 0x08;
        size_t      flBufOff = 0x04;
        uint32_t    inputDevHits = 0;
        uintptr_t   devVtRva[2]{ 0, 0 };
        size_t      devOff[2]{ 0, 0 };
        const char* sourceTag = "none";
    };

    ScoredBorderCandidate best{};
    // 记录最多 4 个 Engine/Input 近失候选，便于极端异常时一次日志排障
    std::ostringstream nearMissOss;
    uint32_t nearMissCount = 0;

    auto evaluateCandidate = [&](uintptr_t node, const char* srcTag) {
        if (!IsSafeHeapWriteTarget(node, 0xA0) || (node & 0x7) != 0) return;
        uintptr_t vt0 = 0;
        if (!SafeReadMem(node + 0x00, &vt0, sizeof(vt0)) || !IsInRdataSection(vt0, imgBase)) return;
        const uintptr_t vt0Rva = vt0 - imgBase;
        if (vt0Rva < kRvaMinBorderVt) return;

        // 先快速检测 InputCache* (+0x08 优先，其次 +0x10 / +0x18)
        uintptr_t cache = 0;
        size_t cacheOff = 0, flBufOff = 0;
        uint8_t disableFlag = 0xFF;
        const size_t cacheOffsets[3] = { 0x08, 0x10, 0x18 };
        for (size_t co : cacheOffsets) {
            uintptr_t c = 0;
            if (SafeReadMem(node + co, &c, sizeof(c)) && c != node && ValidateInputCacheBuffer(c, flBufOff, disableFlag)) {
                cache = c;
                cacheOff = co;
                break;
            }
        }
        if (!cache) {
            // 若该对象本身是 Engine/Input 虚表对象但暂未命中 InputCache，记入近失诊断
            if (IsInInputVtCluster(vt0, imgBase) && nearMissCount < 4) {
                uintptr_t p08 = 0, p50 = 0, p58 = 0;
                SafeReadMem(node + 0x08, &p08, sizeof(p08));
                SafeReadMem(node + 0x50, &p50, sizeof(p50));
                SafeReadMem(node + 0x58, &p58, sizeof(p58));
                nearMissOss << " [nm" << nearMissCount << ":" << srcTag
                            << " obj=0x" << std::hex << std::uppercase << node
                            << " vt=+0x" << vt0Rva
                            << " +08=0x" << p08 << " +50=0x" << p50 << " +58=0x" << p58 << "]" << std::dec;
                ++nearMissCount;
            }
            return;
        }

        // 扫描 +0x18..+0xD0 的直属输入设备子指针 (Keyboard* +0x50 / Mouse* +0x58 / Pad* +0x60 等)
        uint32_t devHits = 0;
        uintptr_t matchedDevVt[2]{ 0, 0 };
        size_t matchedDevOff[2]{ 0, 0 };
        for (size_t off = 0x18; off <= 0xD0; off += 8) {
            uintptr_t dev = 0;
            if (!SafeReadMem(node + off, &dev, sizeof(dev)) || !IsValidUserPtr(dev) || (dev & 0x7) != 0) continue;
            if (dev == node || dev == cache || IsInRdataSection(dev, imgBase)) continue;
            uintptr_t devVt = 0;
            if (SafeReadMem(dev, &devVt, sizeof(devVt)) && IsInInputVtCluster(devVt, imgBase)) {
                if (devHits < 2) {
                    matchedDevVt[devHits] = devVt - imgBase;
                    matchedDevOff[devHits] = off;
                }
                ++devHits;
            }
        }

        // 扫描内联次虚表 (+0x50 / +0x48 / +0x40 / +0x58 / +0x60，例如 vtable_class_40 / IInputNode)
        uintptr_t bestSecVt = 0;
        size_t bestSecOff = 0;
        size_t bestSecSlots = 0;
        bool bestSecSubThunk = false;
        const size_t secOffsets[5] = { 0x50, 0x48, 0x40, 0x58, 0x60 };
        for (size_t secOff : secOffsets) {
            uintptr_t vtSec = 0;
            if (!SafeReadMem(node + secOff, &vtSec, sizeof(vtSec)) || !IsInRdataSection(vtSec, imgBase) || vtSec == vt0) {
                continue;
            }
            const size_t secSlots = MeasureVTableExecSlots(vtSec, imgBase, 32);
            if (secSlots < 4) continue;
            uintptr_t fn3 = 0;
            if (!SafeReadMem(vtSec + 3 * sizeof(uintptr_t), &fn3, sizeof(fn3)) || !IsInBf1ExecSections(fn3, imgBase)) {
                continue;
            }
            const uint8_t subImm = static_cast<uint8_t>(secOff);
            bool hasSubThunk = IsSubRcxThunk(fn3, imgBase, subImm);
            if (!hasSubThunk) {
                const size_t lim = (secSlots < 12) ? secSlots : 12;
                for (size_t s = 0; s < lim; ++s) {
                    uintptr_t fnS = 0;
                    if (SafeReadMem(vtSec + s * sizeof(uintptr_t), &fnS, sizeof(fnS)) && IsSubRcxThunk(fnS, imgBase, subImm)) {
                        hasSubThunk = true;
                        break;
                    }
                }
            }
            if (!bestSecVt || (hasSubThunk && !bestSecSubThunk) || (IsInInputVtCluster(vtSec, imgBase) && !IsInInputVtCluster(bestSecVt, imgBase))) {
                bestSecVt = vtSec;
                bestSecOff = secOff;
                bestSecSlots = secSlots;
                bestSecSubThunk = hasSubThunk;
            }
        }

        const bool vt0InInput = IsInInputVtCluster(vt0, imgBase);
        const bool vt0InClient = IsInGameClientVtRange(vt0, imgBase);
        const bool vtSecInInput = (bestSecVt != 0) && IsInInputVtCluster(bestSecVt, imgBase);

        // 硬身份闸门：杜绝非输入类对象误报
        const bool hardProof =
            (devHits >= 1) ||
            vt0InInput ||
            vtSecInInput ||
            (bestSecVt != 0 && bestSecSubThunk && vt0InClient);
        if (!hardProof) return;

        int score = 0;
        score += static_cast<int>(devHits) * 120;
        if (vt0InInput) score += 90;
        if (vtSecInInput) score += 70;
        if (bestSecSubThunk) score += 60;
        if (cacheOff == 0x08 && flBufOff == 0x04 && disableFlag <= 1) score += 40;
        else if (cacheOff == 0x08) score += 20;
        if (vt0InClient) score += 25;

        if (score > best.score) {
            best.score = score;
            best.node = node;
            best.vt0 = vt0;
            best.vt0Slots = MeasureVTableExecSlots(vt0, imgBase, 64);
            best.vtSec = bestSecVt;
            best.vtSecOff = bestSecOff;
            best.vtSecSlots = bestSecSlots;
            best.vtSecSubThunk = bestSecSubThunk;
            best.cachePtr = cache;
            best.cacheOff = cacheOff;
            best.flBufOff = flBufOff;
            best.inputDevHits = devHits;
            best.devVtRva[0] = matchedDevVt[0];
            best.devVtRva[1] = matchedDevVt[1];
            best.devOff[0] = matchedDevOff[0];
            best.devOff[1] = matchedDevOff[1];
            best.sourceTag = srcTag;
        }
    };

    // 路径 A: 扫描 .code 全局指针槽 (+0x347D000..+0x3B8A000)
    //   - 1 跳: 直接全局 BorderInputNode*
    //   - 2 跳: 单例包装器 *(p1+0x00) / *(p1+0x08)
    //   - 2~3 跳展开: 若 p1 自身虚表位于 GameClient/Input (+0x2AFB000..+0x2B16000, 如 Main/Client/InputManager)，展开其成员 +0x10..+0x180
    for (uintptr_t rva = kRvaCodeDataSecBegin; rva + 8 <= kRvaCodeDataSecEnd; rva += 8) {
        uintptr_t p1 = 0;
        if (!SafeReadMem(imgBase + rva, &p1, sizeof(p1)) || !IsValidUserPtr(p1) || (p1 & 0x7) != 0) continue;
        evaluateCandidate(p1, "code_1hop");

        uintptr_t p2 = 0;
        if (SafeReadMem(p1, &p2, sizeof(p2)) && IsValidUserPtr(p2) && (p2 & 0x7) == 0) {
            if (IsInGameClientVtRange(p2, imgBase)) {
                // p1 是活体 GameClient/Input 单例 (如 Client/Main/InputManager)，展开其指针成员
                for (size_t off = 0x10; off <= 0x180; off += 8) {
                    uintptr_t child = 0;
                    if (!SafeReadMem(p1 + off, &child, sizeof(child)) || !IsValidUserPtr(child) || (child & 0x7) != 0) continue;
                    evaluateCandidate(child, "client_member");
                    uintptr_t childVt = 0;
                    if (SafeReadMem(child, &childVt, sizeof(childVt)) && IsInGameClientVtRange(childVt, imgBase)) {
                        for (size_t subOff = 0x08; subOff <= 0x100; subOff += 8) {
                            uintptr_t grand = 0;
                            if (SafeReadMem(child + subOff, &grand, sizeof(grand)) && IsValidUserPtr(grand) && (grand & 0x7) == 0) {
                                evaluateCandidate(grand, "main_client_member");
                            }
                        }
                    }
                }
            } else if (!IsInRdataSection(p2, imgBase)) {
                evaluateCandidate(p2, "code_2hop_00");
            }
        }

        uintptr_t p3 = 0;
        if (SafeReadMem(p1 + 0x08, &p3, sizeof(p3)) && IsValidUserPtr(p3) && (p3 & 0x7) == 0 && !IsInRdataSection(p3, imgBase)) {
            evaluateCandidate(p3, "code_2hop_08");
        }
    }

    // 路径 B: ClientGameContext 成员扫描
    const uintptr_t gcx = GetVerifiedClientGameContext(imgBase);
    if (gcx) {
        for (size_t off = 0x08; off <= 0x120; off += 8) {
            uintptr_t m = 0;
            if (SafeReadMem(gcx + off, &m, sizeof(m)) && IsValidUserPtr(m) && (m & 0x7) == 0) {
                evaluateCandidate(m, "gcx_member");
            }
        }
    }

    if (best.score < 80 || !best.node || !best.vt0) {
        g_borderLastDiagSummary = nearMissCount > 0 ? nearMissOss.str() : "no_input_candidate";
        if (!g_borderDiagLogged) {
            g_borderDiagLogged = true;
            bf1vr::Log("[WeaponBridge] BorderInputNode probe missed (will retry):" + g_borderLastDiagSummary);
        }
        return;
    }

    // Wave 4.1: 从已定位的 BorderInputNode (+0x78 优先，遍历 +0x50..+0x90) 自动挂接 Shadow VTable #6 (IMouse::vt[3/4])！
    //   在 Build 3779779 中 BorderInputNode 主虚表 (+0x2AFDCE0) 仅 2 槽，实际设备轮询走 bn+0x78 (IMouse, +0x2AFDA08)！
    if (!g_imouseShadowInstalled.load(std::memory_order_acquire)) {
        const size_t mouseOffsets[] = { 0x78, 0x70, 0x68, 0x60, 0x58, 0x50, 0x80, 0x88, 0x90 };
        for (size_t mo : mouseOffsets) {
            uintptr_t mPtr = 0, mVt = 0;
            if (SafeReadMem(best.node + mo, &mPtr, sizeof(mPtr)) && IsValidUserPtr(mPtr) && (mPtr & 0x7) == 0 &&
                SafeReadMem(mPtr, &mVt, sizeof(mVt)) && mVt == imgBase + kRvaIMouseVTable)
            {
                EnsureIMouseShadowVTable(imgBase, mPtr);
                break;
            }
        }
    }

    // Wave 4.4: 同步自动挂接 Shadow VTable #8 (IKeyboard::vt[3], BorderInputNode +0x70 优先) 彻底绕过 Win32 IME 吞键！
    if (!g_ikbShadowInstalled.load(std::memory_order_acquire)) {
        const size_t kbOffsets[] = { 0x70, 0x68, 0x78, 0x60, 0x80 };
        for (size_t ko : kbOffsets) {
            uintptr_t kPtr = 0, kVt = 0;
            if (SafeReadMem(best.node + ko, &kPtr, sizeof(kPtr)) && IsValidUserPtr(kPtr) && (kPtr & 0x7) == 0 &&
                SafeReadMem(kPtr, &kVt, sizeof(kVt)) && kVt == imgBase + kRvaIKeyboardVTable)
            {
                if (EnsureIKeyboardShadowVTable(imgBase, kPtr)) {
                    break;
                }
            }
        }
    }

    // 3. 按优先级构造有序挂钩候选计划 (Watchdog 若 90 帧 0 跳自动切换下一候补)
    BorderHookPlan plans[4]{};
    size_t planCount = 0;
    auto pushPlan = [&](uintptr_t owner, uintptr_t origVt, size_t slot, const char* tag) {
        if (planCount >= 4 || !owner || !origVt || slot >= 64) return;
        for (size_t i = 0; i < planCount; ++i) {
            if (plans[i].ownerAddr == owner && plans[i].slot == slot) return;
        }
        uintptr_t fn = 0;
        if (!SafeReadMem(origVt + slot * sizeof(uintptr_t), &fn, sizeof(fn)) ||
            !IsInBf1ExecSections(fn, imgBase) || IsTrivialOrPureFn(fn, imgBase))
        {
            return;
        }
        plans[planCount++] = BorderHookPlan{ owner, origVt, slot, tag };
    };

    // 计划 A: 已验证 this-adjust 跳板或位于 Input 集群的次虚表 IInputNode::vtSec[3] (+0x18)
    if (best.vtSec != 0 && best.vtSecSlots >= 4 && (best.vtSecSubThunk || IsInInputVtCluster(best.vtSec, imgBase))) {
        pushPlan(best.node + best.vtSecOff, best.vtSec, 3, "vtSec[3]_verified");
    }
    // 计划 B: 经典 Frostbite 3 主虚表 BorderInputNode::vt0[27] (+0xD8，严格排除已知短设备虚表)
    if (!IsKnownShortInputDeviceVt(best.vt0, imgBase) && best.vt0Slots >= 28) {
        pushPlan(best.node, best.vt0, 27, "vt0[27]");
    }
    // 计划 C: Denuvo 混淆跳板场景下的次虚表 vtSec[3] (+0x18)
    if (best.vtSec != 0 && best.vtSecSlots >= 4) {
        pushPlan(best.node + best.vtSecOff, best.vtSec, 3, "vtSec[3]_fallback");
    }
    // 计划 D: Build 3779779 5槽 Input 辅助虚表 (+0x2AFDD10, vt[3]=+0xB5C2A0 sz=0x15E)
    if ((best.vt0 - imgBase) == kRvaInputHelperVt5) {
        pushPlan(best.node, best.vt0, 3, "vt0_2AFDD10[3]");
    }

    if (planCount == 0) {
        if (!g_borderDiagLogged) {
            g_borderDiagLogged = true;
            DumpBorderNodeDiagnostics(imgBase, best.node);
        }
        if (g_imouseShadowInstalled.load(std::memory_order_acquire) &&
            g_ikbShadowInstalled.load(std::memory_order_acquire))
        {
            g_borderExhausted = true;
        }
        return;
    }

    std::ostringstream extraOss;
    extraOss << "src=" << best.sourceTag
             << " score=" << best.score
             << " vt0=+0x" << std::hex << std::uppercase << (best.vt0 - imgBase)
             << "(" << std::dec << best.vt0Slots << "s)"
             << " devs=" << best.inputDevHits;
    if (best.inputDevHits >= 1) {
        extraOss << "[+0x" << std::hex << best.devOff[0] << ":+0x" << best.devVtRva[0];
        if (best.inputDevHits >= 2) {
            extraOss << ",+0x" << best.devOff[1] << ":+0x" << best.devVtRva[1];
        }
        extraOss << "]" << std::dec;
    }
    if (best.vtSec != 0) {
        extraOss << " vtSec(+0x" << std::hex << best.vtSecOff << ")=+0x" << (best.vtSec - imgBase)
                 << "(thunk=" << std::dec << (best.vtSecSubThunk ? 1 : 0) << ")";
    }
    extraOss << " plans=" << planCount;
    g_borderLastDiagSummary = extraOss.str();

    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    if (g_borderShadowInstalled.load(std::memory_order_acquire)) return;

    g_borderPlanCount = planCount;
    g_borderPlanIndex = 0;
    for (size_t i = 0; i < planCount; ++i) {
        g_borderPlans[i] = plans[i];
    }

    for (size_t i = 0; i < planCount; ++i) {
        g_borderPlanIndex = i;
        if (InstallBorderHookPlanLocked(g_borderPlans[i], imgBase, best.node, best.cacheOff, best.flBufOff, extraOss.str())) {
            g_borderHookInstallTick = tickCounter;
            return;
        }
    }
    DumpBorderNodeDiagnostics(imgBase, best.node);
}

void UninstallBorderInputShadowVTable() {
    NativeContinuousSnapshot off{};
    PublishNativeContinuous(off);
    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    const uintptr_t ownerAddr = g_borderVPtrOwnerAddr.load(std::memory_order_acquire);
    const uintptr_t origVt = g_borderOrigVtVa.load(std::memory_order_acquire);
    if (ownerAddr != 0 && origVt != 0 && g_borderShadowInstalled.load(std::memory_order_acquire)) {
        const bool restored = SafeSwapVPtrAtomic(ownerAddr, g_borderShadowStorage.VTableAddr(), origVt);
        std::ostringstream oss;
        oss << "[WeaponBridge] ShadowVTable uninstall (BorderInputNode::preFrameUpdate) owner=0x"
            << std::hex << std::uppercase << ownerAddr << " casRestored=" << std::dec << (restored ? 1 : 0);
        bf1vr::Log(oss.str());
    }
    g_borderShadowInstalled.store(false, std::memory_order_release);
    g_borderVPtrOwnerAddr.store(0, std::memory_order_release);
    g_borderNodeBaseAddr.store(0, std::memory_order_release);
    g_borderOrigVtVa.store(0, std::memory_order_release);
    g_borderActiveSlot.store(0, std::memory_order_release);
    g_origBorderPreFrame.store(0, std::memory_order_release);
    g_nativeInputTicks.store(0, std::memory_order_relaxed);
    g_borderPlanCount = 0;
    g_borderPlanIndex = 0;
    g_borderHookInstallTick = 0;
    g_borderExhausted = false;
    g_borderDiagLogged = false;
    g_borderLastProbeTick = 0;
}

// Wave 2 跨帧运行态（放于匿名命名空间，避免破坏 FrostbiteWeaponBridge.hpp ABI）
float g_ikCrossfadeAlpha = 0.0f;
float g_3dGameplaySeconds = 0.0f;
bool  g_selfTestLoggedThisEntry = false;

void DumpObjectVTableChildren(std::ostringstream& oss, const char* label, uintptr_t obj, size_t startOff, size_t endOff, size_t maxItems) {
    if (!IsValidUserPtr(obj) || !g_cachedImgBase) return;
    oss << "  [DEEP-DIAG " << label << " @0x" << std::hex << std::uppercase << obj << "]:";
    size_t printed = 0;
    for (size_t off = startOff; off + 8 <= endOff && printed < maxItems; off += 8) {
        uintptr_t p = 0;
        if (!SafeReadMem(obj + off, &p, sizeof(p)) || !IsValidUserPtr(p) || (p & 0x7) != 0) continue;
        uintptr_t vp = 0;
        if (!SafeReadMem(p, &vp, sizeof(vp)) || !IsInRdataSection(vp, g_cachedImgBase)) continue;
        oss << " +0x" << off << "->0x" << p << "(vt=+0x" << (vp - g_cachedImgBase) << ")";
        ++printed;
    }
    if (printed == 0) oss << " (none)";
    oss << "\n";
}

void LogStructuredSelfTestReport(const WeaponBridgeState& st, const LiveSoldierPointers& ptrs) {
    const uintptr_t borderNode = g_borderNodeBaseAddr.load(std::memory_order_relaxed);
    uintptr_t borderCache = 0;
    if (borderNode) SafeReadMem(borderNode + g_borderCachePtrOff.load(std::memory_order_relaxed), &borderCache, sizeof(borderCache));

    uint32_t boundSlotsCount = 0;
    uintptr_t skelAsset = 0;
    std::string boundSlotSummary;
    std::string rejectedSummary;
    {
        std::lock_guard<std::mutex> lock(g_skelMutex);
        boundSlotsCount = g_skelBinding.boundSlotCount;
        skelAsset = g_skelBinding.skeletonAssetPtr;
        std::ostringstream bss;
        for (uint32_t i = 0; i < g_skelBinding.boundSlotCount; ++i) {
            if (i > 0) bss << ", ";
            bss << g_skelBinding.boundSlots[i].sourceTag << ":" << BoneFormatTag(g_skelBinding.boundSlots[i].format)
                << "@0x" << std::hex << std::uppercase << g_skelBinding.boundSlots[i].ptrSlotAddr;
        }
        boundSlotSummary = bss.str();

        if (boundSlotsCount == 0 && g_skelBinding.rejectedCandidateCount > 0) {
            std::ostringstream rss;
            rss << std::fixed << std::setprecision(2);
            for (uint32_t i = 0; i < g_skelBinding.rejectedCandidateCount; ++i) {
                const auto& c = g_skelBinding.rejectedCandidates[i];
                rss << "  [DEEP-DIAG RejCand #" << i << "] " << c.sourceTag
                    << "+0x" << std::hex << std::uppercase << c.off
                    << (c.subOff ? (std::string("->+0x")) : std::string(""));
                if (c.subOff) rss << c.subOff;
                rss << " arr=0x" << c.arrPtr << " (" << (c.isLinear64 ? "L64" : "Q32") << ")" << std::dec
                    << " b0=(" << c.b0.x << "," << c.b0.y << "," << c.b0.z << ")"
                    << " b4=(" << c.b4.x << "," << c.b4.y << "," << c.b4.z << ")"
                    << " b8=(" << c.b8.x << "," << c.b8.y << "," << c.b8.z << ")"
                    << " b15=(" << c.b15.x << "," << c.b15.y << "," << c.b15.z << ")\n";
            }
            rejectedSummary = rss.str();
        }
    }

    std::ostringstream oss;
    oss << "==================== [BF1VR SELF-TEST (3s 3D)] ====================\n"
        << "  Soldier=0x" << std::hex << std::uppercase << ptrs.soldier
        << " Weapon=0x" << ptrs.activeWeapon
        << " HP=" << std::dec << std::fixed << std::setprecision(1) << st.health << "/" << st.maxHealth
        << " Ammo=" << st.ammoInMag << "/" << st.ammoReserve << "\n"
        << "  [1] solFovHook (vt[119]):   " << (st.solFovHookHits > 0 ? "PASS" : "WARN")
        << " (hits=" << st.solFovHookHits << ")\n"
        << "  [2] swcUpdateHook (vt[44]): " << (st.swcHookTicks > 0 ? "PASS" : "WARN")
        << " (ticks=" << st.swcHookTicks << ", setXf=" << g_swcSetTransformCalls.load(std::memory_order_relaxed) << ")\n"
        << "  [3] skeleton1p & armIK:     " << ((st.torsoHiddenActive || st.armIkActive || st.weaponBoneOverrideActive) ? "PASS" : "WARN")
        << " (bones=" << st.boneTelemetry.skeletonBoneCount
        << ", slots=" << boundSlotsCount
        << ", torsoHidden=" << (st.torsoHiddenActive ? 1 : 0) << "(" << st.boneTelemetry.hiddenTorsoBoneCount << ")"
        << ", armIk=" << (st.armIkActive ? 1 : 0)
        << ", wepBones=" << (st.weaponBoneOverrideActive ? 1 : 0) << "(" << st.boneTelemetry.overriddenWeaponBoneCount << ")"
        << ", ant50Hits=" << st.ant1Sub50HookHits
        << ", skin48=" << st.skin48WriteTicks
        << ", alpha=" << std::setprecision(2) << st.ikCrossfadeAlpha << ")\n"
        << "  [4] nativeBorderInput:      " << (st.nativeBorderInputActive ? "PASS" : "FALLBACK_SCANCODE")
        << " (node=0x" << std::hex << borderNode << ", cache=0x" << borderCache
        << ", slot=" << std::dec << g_borderActiveSlot.load(std::memory_order_relaxed)
        << ", ticks=" << st.nativeInputTicks << ", pulses=" << st.nativePulseCount
        << (g_borderLastDiagSummary.empty() ? "" : (std::string(", ") + g_borderLastDiagSummary)) << ")\n"
        << "  [5] physicsRayCaster:       " << (st.rayCasterActive ? "PASS" : "FALLBACK_CLAMP")
        << " (rc=0x" << std::hex << g_rayCaster.rayCasterPtr << std::dec << ", slot=" << g_rayCaster.verifiedSlot << ")\n"
        << "  [DEEP-DIAG Comp] ragdoll=0x" << std::hex << ptrs.ragdollComp
        << " boneColl=0x" << ptrs.boneCollisionComp
        << " bodyComp=0x" << ptrs.soldierBodyComp
        << " ant1=0x" << ptrs.ant1Entity
        << " ant1_180=0x" << ptrs.ant1Sub180
        << " ant1_1A0=0x" << ptrs.ant1AnchorObj
        << " wepAnt=0x" << ptrs.weaponAntEntity
        << " skelAsset=0x" << skelAsset
        << " bound=[" << (boundSlotSummary.empty() ? "NONE" : boundSlotSummary) << "]\n"
        << "  [Bones] Head=(" << std::dec << std::setprecision(2) << st.boneTelemetry.head.x << "," << st.boneTelemetry.head.y << "," << st.boneTelemetry.head.z << ")"
        << " LHand=(" << st.boneTelemetry.leftHand.x << "," << st.boneTelemetry.leftHand.y << "," << st.boneTelemetry.leftHand.z << ")"
        << " RHand=(" << st.boneTelemetry.rightHand.x << "," << st.boneTelemetry.rightHand.y << "," << st.boneTelemetry.rightHand.z << ")"
        << " Muzzle=(" << st.boneTelemetry.muzzle.x << "," << st.boneTelemetry.muzzle.y << "," << st.boneTelemetry.muzzle.z << ")\n";
    if (boundSlotsCount == 0) {
        if (!rejectedSummary.empty()) {
            oss << rejectedSummary;
        }
        DumpObjectVTableChildren(oss, "LocalSoldier(400..720)", ptrs.soldier, 0x400, 0x720, 14);
        DumpObjectVTableChildren(oss, "SWC(8A0..950)", ptrs.weaponsComp, 0x8A0, 0x950, 12);
        DumpObjectVTableChildren(oss, "Ant1(00..280)", ptrs.ant1Entity, 0x08, 0x280, 14);
        DumpObjectVTableChildren(oss, "Ant1+180(00..180)", ptrs.ant1Sub180, 0x08, 0x180, 10);
        DumpObjectVTableChildren(oss, "Ant1+1A0(00..180)", ptrs.ant1AnchorObj, 0x08, 0x180, 10);
        DumpObjectVTableChildren(oss, "ActiveWeapon(00..4AE0)", ptrs.activeWeapon, 0x40, 0x4AE0, 14);
    }
    oss << "===================================================================";
    bf1vr::Log(oss.str());
}

// 纯 POD SEH 封装调用 ClientSoldierWeapon::vtable[27] (+0xD8, SpatialEntity::setTransform 加密变换写入)
bool TryCallWeaponSetTransformSeh(
    uintptr_t weaponPtr,
    uintptr_t fnSetTransformVa,
    const DirectX::XMFLOAT4X4* alignedFbLinearTransform,
    bool* outExceptionCaught) noexcept
{
    *outExceptionCaught = false;
    __try {
        using PFN_SetTransform = void(__fastcall*)(void*, const DirectX::XMFLOAT4X4*);
        auto fn = reinterpret_cast<PFN_SetTransform>(fnSetTransformVa);
        fn(reinterpret_cast<void*>(weaponPtr), alignedFbLinearTransform);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outExceptionCaught = true;
        return false;
    }
}

// =============================================================================
// Shadow VTable #1 (Bug C): ClientSoldierEntity::vt[119] (+0x3B8, +0x136EC50)
//   VR 步兵 1P 下返回 -1.0f，使 .xcode +0x73EF1E9 跳过原版 45° 1P FOV 覆盖，
//   从而让 1P 武器与手臂完全沿用 VR symEyeFov 渲染！
// =============================================================================
float __fastcall Hooked_LocalSol_GetFirstPersonWeaponFov(void* thisPtr) noexcept {
    const uintptr_t self = reinterpret_cast<uintptr_t>(thisPtr);
    if (self != 0 &&
        self == g_solShadowTarget.load(std::memory_order_acquire) &&
        g_vr1pFovOverrideActive.load(std::memory_order_acquire))
    {
        g_solFovHookHits.fetch_add(1, std::memory_order_relaxed);
        return -1.0f;
    }
    const uintptr_t origVa = g_origSolGet1pFov.load(std::memory_order_acquire);
    if (origVa != 0) {
        using PFN_SolGet1pFov = float(__fastcall*)(void*);
        return reinterpret_cast<PFN_SolGet1pFov>(origVa)(thisPtr);
    }
    return -1.0f;
}

// =============================================================================
// Shadow VTable #2 (Bug A + Bug B): ClientSoldierWeaponsComponent::vt[44] (+0x160, +0x13DA2D0)
//   在寒霜仿真线程 Client::update 调用 +0x13EE360 的精确时机：
//   1) 临时保存并设置 SWCD::AimDir (+0x70, 纯世界空间) 与 UseExternalAimDir (+0x8F0) = 1；
//   2) 调用原版 vt[44]（驱动 +0x13EE360 -> 写入 m_shootSpace 并执行同帧弹丸发射与武器更新）；
//   3) 立即恢复 SWCD 原始字节（绝不持久污染 .ebx 资产，彻底杜绝 AI 跨实体污染）；
//   4) 同步写回 m_weaponTransform / m_shootSpace / ant1Anchor / aimingSim::m_pitch，
//      并以 16 字节对齐矩阵调用 activeWeapon->vtable[27] (setTransform) 加密写入 1P 实体变换！
// =============================================================================
uintptr_t __fastcall Hooked_LocalSwc_Update(void* thisPtr, void* arg1, void* arg2) {
    using PFN_SwcUpdate = uintptr_t(__fastcall*)(void*, void*, void*);
    const uintptr_t origVa = g_origSwcUpdate.load(std::memory_order_acquire);
    if (origVa == 0) {
        return 0;
    }
    auto origFn = reinterpret_cast<PFN_SwcUpdate>(origVa);

    static thread_local bool t_inSwcHook = false;
    if (t_inSwcHook) {
        return origFn(thisPtr, arg1, arg2);
    }

    const uintptr_t self = reinterpret_cast<uintptr_t>(thisPtr);
    SimWeaponPoseSnapshot snap{};
    const bool activeForSwcAimAndRays =
        (self != 0) &&
        (self == g_swcShadowTarget.load(std::memory_order_acquire)) &&
        TryReadSimWeaponPose(snap) &&
        snap.vr1pActive &&
        (snap.swcPtr == self);
    const bool activeFor6DoFWeapon = activeForSwcAimAndRays && snap.poseValid;

    if (!activeForSwcAimAndRays) {
        return origFn(thisPtr, arg1, arg2);
    }

    t_inSwcHook = true;
    g_swcHookTicks.fetch_add(1, std::memory_order_relaxed);
    g_swcActiveInstanceTicks.fetch_add(1, std::memory_order_relaxed);

    const float effectivePitchDirY = activeFor6DoFWeapon ? snap.muzzleDirY : snap.hmdFwdY;

    // 1. Wave 14 (Bug 3): 私有 16B 对齐 SWCD 克隆 + 作用域原子 CAS 切换 self+0x10（对共享 .ebx SWCD 保持 0 字节写入！）
    //    彻底根治多核 AI 并发读取共享 SWCD::UseExternalAimDir/AimDir 导致 AI 枪口火光/曳光弹/异枪声瞬移至本地玩家枪口！
    ScopedDataPtrSwapGuard swcdSwapGuard{};
    if (activeFor6DoFWeapon && !snap.bypassClientExternalAimDir && snap.swcdPtr != 0) {
        const uintptr_t cloneAddr = reinterpret_cast<uintptr_t>(&g_localSwcdClone.bytes[0]);
        uintptr_t curSwcd = 0;
        if (SafeReadMem(self + kOffSwcDataInSwc, &curSwcd, sizeof(curSwcd)) &&
            curSwcd != 0 &&
            curSwcd != cloneAddr &&
            curSwcd == snap.swcdPtr)
        {
            SwcdCloneStorage origSnapshot{};
            if (SafeReadMem(curSwcd, origSnapshot.bytes, sizeof(origSnapshot.bytes)) &&
                FrostbiteWeaponBridge::PatchSwcdCloneForExternalAimDir(
                    origSnapshot.bytes,
                    g_localSwcdClone.bytes,
                    sizeof(g_localSwcdClone.bytes),
                    snap.fbMuzzleMat))
            {
                g_localSwcdOrigPtr.store(curSwcd, std::memory_order_release);
                swcdSwapGuard.Engage(self + kOffSwcDataInSwc, curSwcd, cloneAddr);
            }
        }
    }

    // 预先写入 m_weaponTransform (+0x00F0) 与 m_fpsAimer / aimSim 水平偏航（即便右手柄短时丢追踪也持续同步头显朝向！）
    DirectX::XMFLOAT4X4 curWp{};
    if (activeFor6DoFWeapon &&
        SafeReadMem(self + kOffWeaponTransformInSwc, &curWp, sizeof(curWp)) &&
        IsOrthonormalLinearTransformNear(curWp, snap.hmdPosF, 4.0f))
    {
        WriteLinearTransformSafe(self + kOffWeaponTransformInSwc, snap.fbWeaponMat);
    }
    if (!snap.useImouseNativeAim && snap.aimingSimPtr && g_cachedImgBase) {
        SyncSoldierAimYawAndPitch(snap.aimingSimPtr, g_cachedImgBase, snap.hmdHorizYawRad, effectivePitchDirY);
    }

    // 2. 执行原版 ClientSoldierWeaponsComponent::vt[44] (内部于 +0x13DA73D 调用 +0x13EE360)
    const uintptr_t ret = origFn(thisPtr, arg1, arg2);

    // 3. 即刻原子 CAS 还原 self+0x10 -> curSwcd（RAII 析构同时兜底），保证 0 共享 .ebx 修改与 0 析构泄漏！
    swcdSwapGuard.RestoreNow();

    const uintptr_t imgBase = g_cachedImgBase;
    if (activeFor6DoFWeapon) {
        // 4. 在仿真帧尾部锁定最终 6DoF 武器矩阵与发射空间，供同帧骨骼蒙皮与弹道读取
        if (SafeReadMem(self + kOffWeaponTransformInSwc, &curWp, sizeof(curWp)) &&
            IsOrthonormalLinearTransformNear(curWp, snap.hmdPosF, 4.0f))
        {
            WriteLinearTransformSafe(self + kOffWeaponTransformInSwc, snap.fbWeaponMat);
        }

        auto writeShootSpaceVerified = [&](uintptr_t cwPtr) {
            if (!cwPtr || !imgBase) return;
            uintptr_t cwVp = 0;
            DirectX::XMFLOAT4X4 curShoot{};
            if (SafeReadMem(cwPtr, &cwVp, sizeof(cwVp)) && cwVp == imgBase + kRvaClientWeaponVTable &&
                SafeReadMem(cwPtr + kOffShootSpaceInClientWeapon, &curShoot, sizeof(curShoot)) &&
                IsOrthonormalLinearTransformNear(curShoot, snap.hmdPosF, 4.0f))
            {
                WriteLinearTransformSafe(cwPtr + kOffShootSpaceInClientWeapon, snap.fbMuzzleMat);
            }
        };
        if (!snap.bypassClientExternalAimDir) {
            writeShootSpaceVerified(snap.clientWeaponPtr);
            if (snap.soldierClientWeaponPtr && snap.soldierClientWeaponPtr != snap.clientWeaponPtr) {
                writeShootSpaceVerified(snap.soldierClientWeaponPtr);
            }
        }

        if (snap.ant1AnchorObj) {
            DirectX::XMFLOAT4X4 curAnc{};
            if (SafeReadMem(snap.ant1AnchorObj + 0x0B0, &curAnc, sizeof(curAnc)) &&
                IsOrthonormalLinearTransformNear(curAnc, snap.hmdPosF, 4.0f))
            {
                WriteLinearTransformSafe(snap.ant1AnchorObj + 0x0B0, snap.fbWeaponMat);
            }
        }
    }

    if (!snap.useImouseNativeAim && snap.aimingSimPtr && imgBase) {
        SyncSoldierAimYawAndPitch(snap.aimingSimPtr, imgBase, snap.hmdHorizYawRad, effectivePitchDirY);
    }

    // 5. 调用 ClientSoldierWeapon::vt[27] (+0xD8, SpatialEntity::setTransform) 以更新寒霜加密变换与子挂件
    if (activeFor6DoFWeapon && snap.activeWeaponPtr && snap.soldierPtr && imgBase && !g_setTransformTripped.load(std::memory_order_acquire)) {
        uintptr_t liveActiveWp = 0, wpVp = 0, fn27 = 0;
        if (SafeReadMem(snap.soldierPtr + kOffActiveWeaponInSoldier, &liveActiveWp, sizeof(liveActiveWp)) &&
            liveActiveWp == snap.activeWeaponPtr &&
            SafeReadMem(liveActiveWp, &wpVp, sizeof(wpVp)) &&
            wpVp == imgBase + kRvaClientSoldierWeaponVTable &&
            SafeReadMem(wpVp + kSlotWeaponSetTransform * sizeof(uintptr_t), &fn27, sizeof(fn27)) &&
            IsInBf1ExecSections(fn27, imgBase))
        {
            alignas(16) DirectX::XMFLOAT4X4 alignedMat = snap.fbWeaponMat;
            alignedMat._14 = 0.0f;
            alignedMat._24 = 0.0f;
            alignedMat._34 = 0.0f;
            alignedMat._44 = 0.0f;
            bool caught = false;
            if (TryCallWeaponSetTransformSeh(liveActiveWp, fn27, &alignedMat, &caught)) {
                g_swcSetTransformCalls.fetch_add(1, std::memory_order_relaxed);
            } else if (caught) {
                g_setTransformTripped.store(true, std::memory_order_release);
                bf1vr::Log("[WeaponBridge WARN] SEH tripped in ClientSoldierWeapon::vt[27] setTransform -> circuit breaker tripped.");
            }
        }
    }

    // 6. Wave 2 / Wave 13.2: 在拥有 Havok TLS 的仿真线程 TID_Sim 上执行 16B 对齐物理射线自检、500m 准星、防地面误判入墙射线与头显正下方地形高度探测
    {
        const uint32_t simTick = static_cast<uint32_t>(g_swcHookTicks.load(std::memory_order_relaxed));
        const bool rayReady = EnsureRayCasterReadyOnSimThread(snap.clientGameContext, snap.hmdPosF, simTick);
        SimRayResultSnapshot rayRes{};
        rayRes.rayCasterReady = rayReady;
        rayRes.simTick = simTick;
        if (rayReady) {
            if (activeFor6DoFWeapon) {
                float mDist = kDefaultReticleDistanceMeters;
                DirectX::XMFLOAT3 mPt{};
                if (CastWorldRayOnSimThread(snap.gripOriginF, snap.muzzleDirF, kMaxReticleRaycastMeters, mDist, mPt)) {
                    rayRes.hasMuzzleHit = true;
                    rayRes.muzzleHitDist = mDist;
                    rayRes.muzzleHitPoint = mPt;
                }
            }

            DirectX::XMFLOAT3 wallOrig{}, wallDir{};
            float anchorToHmd = 0.0f;
            if (FrostbiteWeaponBridge::ComputeHeadWallRaySegment(
                    snap.soldierBasePosF,
                    snap.hmdPosF,
                    snap.localEyeHeightMeters,
                    wallOrig,
                    wallDir,
                    anchorToHmd))
            {
                float hDist = 0.0f;
                DirectX::XMFLOAT3 hPt{}, hNorm{};
                constexpr float kHeadFadeStartMargin = 0.14f;
                if (CastWorldRayOnSimThread(wallOrig, wallDir, anchorToHmd + kHeadFadeStartMargin, hDist, hPt, &hNorm) &&
                    FrostbiteWeaponBridge::IsHeadWallSurfaceNormalBlocking(hNorm.y))
                {
                    rayRes.headWallChestToHmd = anchorToHmd;
                    rayRes.hasHeadWallHit = true;
                    rayRes.headWallHitDist = hDist;
                }
            }

            DirectX::XMFLOAT3 groundProbeOrig{};
            float groundProbeMaxDist = 0.0f;
            if (FrostbiteWeaponBridge::BuildProneGroundProbeRay(
                    snap.soldierBasePosF,
                    snap.hmdPosF,
                    snap.localEyeHeightMeters,
                    groundProbeOrig,
                    groundProbeMaxDist))
            {
                float gDist = 0.0f;
                DirectX::XMFLOAT3 gPt{}, gNorm{};
                const DirectX::XMFLOAT3 downDir(0.0f, -1.0f, 0.0f);
                const float clampedEyeH = std::isfinite(snap.localEyeHeightMeters)
                    ? std::clamp(snap.localEyeHeightMeters, 0.12f, 2.10f)
                    : 1.56f;
                const float soldierFeetY = snap.soldierBasePosF.y;
                float validGroundY = soldierFeetY;
                if (CastWorldRayOnSimThread(groundProbeOrig, downDir, groundProbeMaxDist, gDist, gPt, &gNorm) &&
                    FrostbiteWeaponBridge::EvaluateProneGroundProbeHit(
                        soldierFeetY,
                        clampedEyeH,
                        gPt.y,
                        gNorm.y,
                        validGroundY))
                {
                    rayRes.hasGroundHitUnderHmd = true;
                    rayRes.groundYUnderHmd = validGroundY;
                }
            }
        }
        PublishSimRayResult(rayRes);
    }

    // 注意：不在 TID_Sim (Hooked_LocalSwc_Update) 中修改骨骼数组，确保 Havok/Ant/相机仿真始终读取原版完整骨骼；
    //       1P 骨骼覆写仅在渲染路径 ant1+0x50::vt[4]、PrepareViews 与 GameRenderer::Render 前执行！
    t_inSwcHook = false;
    return ret;
}

// =============================================================================
// Shadow VTable #4 (Wave 3.1): ant1 + 0x50::vt[4] (+0x20, RVA +0xBD6E00 GetChunkOrigin)
//   实机 PID 38112 100% 实锤精确时序：SoldierMeshRenderer (+0x141973E) 在 Ant 完成本帧姿态计算后、
//   紧接着 getAttachments (+0x1419C62 -> +0x13D0AB0)、build_skin_48b (+0x1419D4B -> +0x925850) 与
//   1P 手臂蒙皮 (+0x141AA38 -> +0xC4FDC0) 读取 ant1_1A0->m_50 之前精确调用此虚函数！
//   因此在此直接覆写 ant1_1A0->m_50 (CQ32 159-bone)，所有 1P 手臂 + 1P 枪身 + 瞄具/挂件 100% 同步零延迟！
// =============================================================================
uintptr_t __fastcall Hooked_Ant1Sub50_GetChunkOrigin(void* thisPtr) {
    using PFN_GetChunkOrigin = uintptr_t(__fastcall*)(void*);
    const uintptr_t origVa = g_origAnt1Sub50GetOrigin.load(std::memory_order_acquire);
    if (origVa == 0) {
        return 0;
    }
    const uintptr_t ret = reinterpret_cast<PFN_GetChunkOrigin>(origVa)(thisPtr);

    static thread_local bool t_inAnt1Sub50Hook = false;
    if (t_inAnt1Sub50Hook) {
        return ret;
    }

    const uintptr_t self = reinterpret_cast<uintptr_t>(thisPtr);
    if (self != 0 && self == g_ant1Sub50ShadowTarget.load(std::memory_order_acquire)) {
        t_inAnt1Sub50Hook = true;
        g_ant1Sub50HookHits.fetch_add(1, std::memory_order_relaxed);
        SimWeaponPoseSnapshot snap{};
        if (TryReadSimWeaponPose(snap) && snap.vr1pActive && snap.poseValid) {
            try {
                ApplyPostAnt1pSkeletonOverride(snap, false);
            } catch (...) {
            }
        } else {
            SimMountedBodySnapshot mBody{};
            if (TryReadSimMountedBody(mBody) && mBody.active && mBody.hideBody) {
                ApplyMountedBodyHideOverride(mBody, mBody.ant1EntityPtr, false);
            }
        }
        t_inAnt1Sub50Hook = false;
    }
    return ret;
}

// =============================================================================
// Shadow VTable #7 (Wave 4.2): ant3 + 0x50::vt[4] (+0x20, RVA +0xBD6E00 GetChunkOrigin)
//   固定武器炮手 3P 310-骨骨架渲染前即时收束躯干/头颈/双腿，保留原生双臂贴合机枪铲形握把！
// =============================================================================
uintptr_t __fastcall Hooked_Ant3Sub50_GetChunkOrigin(void* thisPtr) {
    using PFN_GetChunkOrigin = uintptr_t(__fastcall*)(void*);
    const uintptr_t origVa = g_origAnt3Sub50GetOrigin.load(std::memory_order_acquire);
    if (origVa == 0) {
        return 0;
    }
    const uintptr_t ret = reinterpret_cast<PFN_GetChunkOrigin>(origVa)(thisPtr);

    static thread_local bool t_inAnt3Sub50Hook = false;
    if (t_inAnt3Sub50Hook) {
        return ret;
    }

    const uintptr_t self = reinterpret_cast<uintptr_t>(thisPtr);
    if (self != 0 && self == g_ant3Sub50ShadowTarget.load(std::memory_order_acquire)) {
        t_inAnt3Sub50Hook = true;
        g_ant3Sub50HookHits.fetch_add(1, std::memory_order_relaxed);
        SimMountedBodySnapshot mBody{};
        if (TryReadSimMountedBody(mBody) && mBody.active && mBody.hideBody) {
            ApplyMountedBodyHideOverride(mBody, mBody.ant3EntityPtr, false);
        }
        t_inAnt3Sub50Hook = false;
    }
    return ret;
}

bool CopyOrigVTableToShadow(
    uintptr_t origVtVa,
    size_t hookSlot,
    uintptr_t hookFnVa,
    uintptr_t imgBase,
    ShadowVTableStorage& outStorage,
    uintptr_t& outOrigFnVa) noexcept
{
    if (!IsValidUserPtr(origVtVa) || hookSlot >= kShadowVTableSlots) return false;
    std::memset(outStorage.entries, 0, sizeof(outStorage.entries));

    // 保留 vtable[-1]
    SafeReadMem(origVtVa - sizeof(uintptr_t), &outStorage.entries[0], sizeof(uintptr_t));

    // 逐槽安全复制，避免临近 .rdata 末尾整块读取失败
    for (size_t i = 0; i < kShadowVTableSlots; ++i) {
        uintptr_t slotVal = 0;
        if (!SafeReadMem(origVtVa + i * sizeof(uintptr_t), &slotVal, sizeof(slotVal))) {
            if (i <= hookSlot) return false;
            break;
        }
        outStorage.entries[1 + i] = slotVal;
    }

    const uintptr_t origFn = outStorage.entries[1 + hookSlot];
    if (!IsInBf1ExecSections(origFn, imgBase)) {
        return false;
    }

    outOrigFnVa = origFn;
    outStorage.entries[1 + hookSlot] = hookFnVa;
    return true;
}

void UninstallShadowVTableLocked(
    uintptr_t expectedOrigVt,
    ShadowVTableStorage& storage,
    std::atomic<bool>& installedAtom,
    std::atomic<uintptr_t>& targetAtom,
    const char* label)
{
    const uintptr_t oldTarget = targetAtom.load(std::memory_order_acquire);
    const uintptr_t shadowAddr = storage.VTableAddr();
    if (oldTarget != 0 && installedAtom.load(std::memory_order_acquire)) {
        // 仅当旧实例仍持有我们的影子虚表时才 CAS 还原，防止向已析构/复用堆内存误写
        const bool restored = SafeSwapVPtrAtomic(oldTarget, shadowAddr, expectedOrigVt);
        std::ostringstream oss;
        oss << "[WeaponBridge] ShadowVTable uninstall (" << label << ") obj=0x"
            << std::hex << std::uppercase << oldTarget << " casRestored=" << std::dec << (restored ? 1 : 0);
        bf1vr::Log(oss.str());
    }
    targetAtom.store(0, std::memory_order_release);
    installedAtom.store(false, std::memory_order_release);
}

bool EnsureShadowVTableInstalled(
    uintptr_t imgBase,
    uintptr_t targetObj,
    uintptr_t expectedOrigVtRva,
    size_t hookSlot,
    uintptr_t hookFnVa,
    ShadowVTableStorage& storage,
    std::atomic<bool>& installedAtom,
    std::atomic<uintptr_t>& targetAtom,
    std::atomic<uintptr_t>& origFnAtom,
    const char* label)
{
    if (!imgBase || !IsSafeHeapWriteTarget(targetObj, sizeof(uintptr_t)) || (targetObj & 0x7) != 0) {
        return false;
    }

    // 热路径无锁快速命中：当前目标已挂钩
    const uintptr_t shadowAddr = storage.VTableAddr();
    if (installedAtom.load(std::memory_order_acquire) &&
        targetAtom.load(std::memory_order_acquire) == targetObj)
    {
        uintptr_t curVt = 0;
        if (SafeReadMem(targetObj, &curVt, sizeof(curVt)) && curVt == shadowAddr) {
            return true;
        }
    }

    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    const uintptr_t expectedOrigVt = imgBase + expectedOrigVtRva;

    // 若之前挂钩在另一个旧士兵/组件实例上，先安全卸载旧实例
    const uintptr_t prevTarget = targetAtom.load(std::memory_order_acquire);
    if (prevTarget != 0 && prevTarget != targetObj) {
        UninstallShadowVTableLocked(expectedOrigVt, storage, installedAtom, targetAtom, label);
    }

    uintptr_t curVt = 0;
    if (!SafeReadMem(targetObj, &curVt, sizeof(curVt))) {
        return false;
    }
    if (curVt == shadowAddr) {
        targetAtom.store(targetObj, std::memory_order_release);
        installedAtom.store(true, std::memory_order_release);
        return true;
    }
    if (curVt != expectedOrigVt) {
        return false;
    }

    uintptr_t origFnVa = origFnAtom.load(std::memory_order_acquire);
    if (origFnVa == 0) {
        if (!CopyOrigVTableToShadow(expectedOrigVt, hookSlot, hookFnVa, imgBase, storage, origFnVa)) {
            return false;
        }
        origFnAtom.store(origFnVa, std::memory_order_release);
    }

    targetAtom.store(targetObj, std::memory_order_release);
    installedAtom.store(true, std::memory_order_release);

    if (!SafeSwapVPtrAtomic(targetObj, expectedOrigVt, shadowAddr)) {
        targetAtom.store(0, std::memory_order_release);
        installedAtom.store(false, std::memory_order_release);
        return false;
    }

    std::ostringstream oss;
    oss << "[WeaponBridge] ShadowVTable installed (" << label << ") obj=0x"
        << std::hex << std::uppercase << targetObj
        << " origVt=+0x" << expectedOrigVtRva
        << " slot=" << std::dec << hookSlot
        << " origFn=+0x" << std::hex << (origFnVa - imgBase)
        << " shadowVt=0x" << shadowAddr;
    bf1vr::Log(oss.str());
    return true;
}

void EnsureSoldierFovShadowVTable(uintptr_t imgBase, uintptr_t soldierPtr) {
    EnsureShadowVTableInstalled(
        imgBase,
        soldierPtr,
        kRvaClientSoldierEntityVTable,
        kSlotSolGetFirstPersonFov,
        reinterpret_cast<uintptr_t>(&Hooked_LocalSol_GetFirstPersonWeaponFov),
        g_solShadowStorage,
        g_solShadowInstalled,
        g_solShadowTarget,
        g_origSolGet1pFov,
        "ClientSoldierEntity::vt[119]_Get1pFov");
}

void EnsureSwcUpdateShadowVTable(uintptr_t imgBase, uintptr_t swcPtr) {
    if (g_swcShadowTarget.load(std::memory_order_acquire) != swcPtr) {
        g_swcActiveInstanceTicks.store(0, std::memory_order_relaxed);
    }
    EnsureShadowVTableInstalled(
        imgBase,
        swcPtr,
        kRvaSoldierWeaponsCompVTable,
        kSlotSwcUpdate,
        reinterpret_cast<uintptr_t>(&Hooked_LocalSwc_Update),
        g_swcShadowStorage,
        g_swcShadowInstalled,
        g_swcShadowTarget,
        g_origSwcUpdate,
        "ClientSoldierWeaponsComponent::vt[44]_Update");
}

void EnsureAnt1Sub50ShadowVTable(uintptr_t imgBase, uintptr_t ant1EntityPtr) {
    if (!ant1EntityPtr) return;
    EnsureShadowVTableInstalled(
        imgBase,
        ant1EntityPtr + kOffAnt1Sub50,
        kRvaAnt1Sub50VTable,
        kSlotAnt1Sub50GetChunkOrigin,
        reinterpret_cast<uintptr_t>(&Hooked_Ant1Sub50_GetChunkOrigin),
        g_ant1Sub50ShadowStorage,
        g_ant1Sub50ShadowInstalled,
        g_ant1Sub50ShadowTarget,
        g_origAnt1Sub50GetOrigin,
        "ClientAntAnimatableEntity+0x50::vt[4]_GetChunkOrigin");
}

void EnsureAnt3Sub50ShadowVTable(uintptr_t imgBase, uintptr_t ant3EntityPtr) {
    if (!ant3EntityPtr) return;
    EnsureShadowVTableInstalled(
        imgBase,
        ant3EntityPtr + kOffAnt1Sub50,
        kRvaAnt1Sub50VTable,
        kSlotAnt1Sub50GetChunkOrigin,
        reinterpret_cast<uintptr_t>(&Hooked_Ant3Sub50_GetChunkOrigin),
        g_ant3Sub50ShadowStorage,
        g_ant3Sub50ShadowInstalled,
        g_ant3Sub50ShadowTarget,
        g_origAnt3Sub50GetOrigin,
        "ClientAnt3AnimatableEntity+0x50::vt[4]_MountedBodyHide");
}

void UninstallAnt1Sub50ShadowVTable() {
    EnsureImageBoundsCached();
    if (!g_cachedImgBase) return;
    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    UninstallShadowVTableLocked(
        g_cachedImgBase + kRvaAnt1Sub50VTable,
        g_ant1Sub50ShadowStorage,
        g_ant1Sub50ShadowInstalled,
        g_ant1Sub50ShadowTarget,
        "ClientAntAnimatableEntity+0x50::vt[4]_GetChunkOrigin");
}

void UninstallAnt3Sub50ShadowVTable() {
    ClearSimMountedBody();
    EnsureImageBoundsCached();
    if (!g_cachedImgBase) return;
    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    UninstallShadowVTableLocked(
        g_cachedImgBase + kRvaAnt1Sub50VTable,
        g_ant3Sub50ShadowStorage,
        g_ant3Sub50ShadowInstalled,
        g_ant3Sub50ShadowTarget,
        "ClientAnt3AnimatableEntity+0x50::vt[4]_MountedBodyHide");
}

// =============================================================================
// Wave 4: 固定武器与载具非驾驶炮手位零代码补丁解析、上/下炮过渡检测与 Shadow VTable #5
// =============================================================================
char ToLowerAsciiChar(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool ContainsCaseInsensitive(const std::string& hay, const char* needle) noexcept {
    if (!needle || !needle[0] || hay.empty()) return false;
    const size_t nLen = std::strlen(needle);
    if (nLen > hay.size()) return false;
    for (size_t i = 0; i + nLen <= hay.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < nLen; ++j) {
            if (ToLowerAsciiChar(hay[i + j]) != ToLowerAsciiChar(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool ReadSafeAsciiCString(uintptr_t cstrPtr, std::string& out, size_t maxLen = 96) {
    out.clear();
    if (!IsValidUserPtr(cstrPtr)) return false;
    char buf[128]{};
    const size_t toRead = (std::min)(maxLen, sizeof(buf) - 1);
    if (!SafeReadMem(cstrPtr, buf, toRead)) return false;
    buf[toRead] = '\0';
    size_t len = 0;
    while (len < toRead && buf[len] != '\0') {
        const unsigned char uc = static_cast<unsigned char>(buf[len]);
        if (uc < 0x20 || uc > 0x7E) break;
        ++len;
    }
    if (len == 0) return false;
    out.assign(buf, len);
    return true;
}

bool IsMountedEntryObject(uintptr_t entryPtr, uintptr_t imgBase) noexcept {
    if (!IsValidUserPtr(entryPtr) || (entryPtr & 0x7) != 0) return false;
    uintptr_t vp = 0;
    if (!SafeReadMem(entryPtr, &vp, sizeof(vp))) return false;
    if (vp == imgBase + kRvaDiceShooterVehEntryVTable) return true;
    const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(entryPtr);
    return (infoRva == kInfoRvaDiceShooterVehEntry ||
            infoRva == kInfoRvaClientVehEntry ||
            infoRva == kInfoRvaClientPlayerEntry ||
            infoRva == kInfoRvaClientEntry);
}

bool IsVehicleEntityObject(uintptr_t vehPtr, uintptr_t imgBase) noexcept {
    if (!IsValidUserPtr(vehPtr) || (vehPtr & 0x7) != 0) return false;
    uintptr_t vp = 0;
    if (!SafeReadMem(vehPtr, &vp, sizeof(vp))) return false;
    if (vp == imgBase + kRvaClientVehicleEntityVTable) return true;
    return (FrostbiteTypeProbe::ResolveObjectInfoDataRva(vehPtr) == kInfoRvaClientVehicleEntity);
}

bool IsStationaryVehicleMetadata(
    const std::string& vehCategory,
    const std::string& vehTypeStr,
    const std::string& vehNameSid,
    bool isHeavyStationaryFlag) noexcept
{
    return FrostbiteWeaponBridge::IsAuthoritativeStationaryVehicleMetadata(
        vehCategory.c_str(),
        vehTypeStr.c_str(),
        vehNameSid.c_str(),
        isHeavyStationaryFlag);
}

bool DoesVehicleMetadataIndicateHeavyCannon(
    const std::string& vehTypeStr,
    const std::string& vehNameSid) noexcept
{
    // 快速机枪类显式优先排除，防止误判为阻尼重炮
    if (ContainsCaseInsensitive(vehTypeStr, "vickers") ||
        ContainsCaseInsensitive(vehTypeStr, "maxim") ||
        ContainsCaseInsensitive(vehTypeStr, "hmg") ||
        ContainsCaseInsensitive(vehNameSid, "maxim") ||
        ContainsCaseInsensitive(vehNameSid, "vickers"))
    {
        return false;
    }
    return ContainsCaseInsensitive(vehTypeStr, "fieldgun") ||
           ContainsCaseInsensitive(vehTypeStr, "fk96") ||
           ContainsCaseInsensitive(vehTypeStr, "howitzer") ||
           ContainsCaseInsensitive(vehTypeStr, "artillery") ||
           ContainsCaseInsensitive(vehTypeStr, "coastal") ||
           ContainsCaseInsensitive(vehTypeStr, "cannon") ||
           ContainsCaseInsensitive(vehTypeStr, "siege") ||
           ContainsCaseInsensitive(vehTypeStr, "mortar") ||
           ContainsCaseInsensitive(vehNameSid, "fk96") ||
           ContainsCaseInsensitive(vehNameSid, "fieldgun") ||
           ContainsCaseInsensitive(vehNameSid, "howitzer") ||
           ContainsCaseInsensitive(vehNameSid, "cannon");
}

struct MountedTransitionTracker {
    uintptr_t entryPtr = 0;
    uint64_t  enterTickMs = 0;
    bool      active = false;
};
std::mutex g_mountTransMutex;
MountedTransitionTracker g_mountTransTracker{};
constexpr uint64_t kMountTransitionComfortMs = 850ULL; // ~0.85s 爬上/扶握固定机枪过渡动画保持防晕黑边

// Wave 12.1: 权威判定当前活动相机是否为 AnimatedSoldierCamera (+0x2CE36D8 / InfoRva +0x3EAF298)
//   寒霜铁律：全部可见 3D 枪械与 1P 双手的开放式机枪炮位均使用 AnimatedSoldierCamera 且 Show1pSoldierInEntry==true；
//   全部封闭式/观察窗炮位（无 3D 枪械/双手）均使用 StaticCamera (+0x3E29D88) 或 Show1pSoldierInEntry==false！
bool IsAnimatedSoldierCameraObject(uintptr_t activeCam, uintptr_t imgBase) noexcept {
    if (!imgBase || !IsValidUserPtr(activeCam)) return false;
    uintptr_t camVptr = 0;
    if (!SafeReadMem(activeCam, &camVptr, sizeof(camVptr))) return false;
    if (camVptr == imgBase + kRvaAnimatedSoldierCamVTable) {
        return true;
    }
    if (camVptr == imgBase + kRvaStaticCamVTable ||
        camVptr == imgBase + kRvaVehicleCamVTable ||
        camVptr == imgBase + kRvaChaseCamVTable ||
        camVptr == imgBase + kRvaUavCamVTable)
    {
        return false;
    }
    return FrostbiteTypeProbe::ResolveObjectInfoDataRva(activeCam) == kInfoRvaAnimatedSoldierCamera;
}

// 轻量 O(1) 探测当前活动相机是否挂接于固定武器/载具非驾驶炮手位（绝不劫持移动载具主驾驶位！）
bool ProbeMountedGunnerEntryFromCamera(
    uintptr_t imgBase,
    uintptr_t activeCam,
    uintptr_t& outEntryPtr,
    bool& outIsStationary)
{
    outEntryPtr = 0;
    outIsStationary = false;
    if (!imgBase || !IsValidUserPtr(activeCam)) return false;

    uintptr_t camCb = 0, cbVp = 0;
    if (!SafeReadMem(activeCam + kOffFpsCamCallbackPtr, &camCb, sizeof(camCb)) || !IsValidUserPtr(camCb) ||
        !SafeReadMem(camCb, &cbVp, sizeof(cbVp)) || cbVp != imgBase + kRvaCompTargetCamCallbackVTable)
    {
        return false;
    }

    uintptr_t camComp = 0, ccVp = 0;
    if (!SafeReadMem(camCb + kOffCamCompInTargetCamCb, &camComp, sizeof(camComp)) || !IsValidUserPtr(camComp) ||
        !SafeReadMem(camComp, &ccVp, sizeof(ccVp)))
    {
        return false;
    }
    if (ccVp != imgBase + kRvaClientCameraCompVTable &&
        FrostbiteTypeProbe::ResolveObjectInfoDataRva(camComp) != kInfoRvaClientCameraComponent)
    {
        return false;
    }

    uintptr_t entry = 0;
    if (!SafeReadMem(camComp + kOffEntryInCamComp, &entry, sizeof(entry)) || !IsMountedEntryObject(entry, imgBase)) {
        return false;
    }

    int32_t entryOrder = 0;
    uint8_t show1pSol = 0;
    std::string inputConceptName;
    uintptr_t entryData = 0;
    if (SafeReadMem(entry + kOffEntryDataInEntry, &entryData, sizeof(entryData)) && IsValidUserPtr(entryData)) {
        SafeReadMem(entryData + kOffEntryOrderInEntryData, &entryOrder, sizeof(entryOrder));
        SafeReadMem(entryData + kOffEntryShow1pSoldierInEntry, &show1pSol, 1);
        uintptr_t conceptDefPtr = 0, conceptNamePtr = 0;
        if (SafeReadMem(entryData + kOffEntryInputConceptDefInEntryData, &conceptDefPtr, sizeof(conceptDefPtr)) &&
            IsValidUserPtr(conceptDefPtr) &&
            SafeReadMem(conceptDefPtr + kOffAssetName, &conceptNamePtr, sizeof(conceptNamePtr)))
        {
            ReadSafeAsciiCString(conceptNamePtr, inputConceptName, 96);
        }
    }

    uintptr_t veh = 0;
    if (!SafeReadMem(entry + kOffVehicleInDiceEntry, &veh, sizeof(veh)) || !IsVehicleEntityObject(veh, imgBase)) {
        veh = 0;
        uintptr_t ae = 0;
        if (SafeReadMem(entry + kOffAimEntityInDiceEntry, &ae, sizeof(ae)) && IsValidUserPtr(ae)) {
            uintptr_t aeVeh = 0;
            if (SafeReadMem(ae + kOffVehicleInAimEntity, &aeVeh, sizeof(aeVeh)) && IsVehicleEntityObject(aeVeh, imgBase)) {
                veh = aeVeh;
            }
        }
    }
    if (!veh) return false;

    std::string vehCat, vehType, vehSid;
    int32_t maxPlayers = 0;
    uint8_t isHeavyStatByte = 0;
    uintptr_t vehData = 0;
    if (SafeReadMem(veh + kOffVehicleDataInVehicle, &vehData, sizeof(vehData)) && IsValidUserPtr(vehData)) {
        uintptr_t pCat = 0, pType = 0, pSid = 0;
        if (SafeReadMem(vehData + kOffVehCategoryInVehData, &pCat, sizeof(pCat))) ReadSafeAsciiCString(pCat, vehCat);
        if (SafeReadMem(vehData + kOffVehTypeStrInVehData, &pType, sizeof(pType))) ReadSafeAsciiCString(pType, vehType);
        if (SafeReadMem(vehData + kOffVehNameSidInVehData, &pSid, sizeof(pSid))) ReadSafeAsciiCString(pSid, vehSid);
        SafeReadMem(vehData + kOffVehMaxPlayersInVehData, &maxPlayers, sizeof(maxPlayers));
        SafeReadMem(vehData + kOffVehIsHeavyStationaryInVehData, &isHeavyStatByte, 1);
    }

    const bool isStationary = IsStationaryVehicleMetadata(vehCat, vehType, vehSid, isHeavyStatByte != 0);
    // Wave 13: D4 固定翼飞机/信鸽与 D5 战马骑兵全面放行进入 VehicleOrTurret3D 完整处理管线！
    outEntryPtr = entry;
    outIsStationary = isStationary;
    return true;
}

// Wave 8: O(1) 探测 StaticCamera 是否真正挂载于活跃载具/固定武器/存活士兵回调，
// 防止多人模式 3D 部署大地图 (ClientUIDeploy3DEntity / 未重生 StaticCamera) 被误判为 VehicleOrTurret3D 而阻断 CinemaFlat 激光指针！
void ProbeStaticCameraSpawnContext(
    uintptr_t imgBase,
    uintptr_t activeCam,
    bool& outHasLiveVehicleOrEntryMount,
    bool& outHasLiveSoldierCallback) noexcept
{
    outHasLiveVehicleOrEntryMount = false;
    outHasLiveSoldierCallback = false;
    if (!imgBase || !IsValidUserPtr(activeCam)) return;

    // 仅当 BF1 自身交互光标处于游戏客户区内（且 OpenXR FOCUSED、BF1 前台）时视为 2D 交互界面；
    // OpenXR VISIBLE (SteamVR/VD 浮窗) 或桌面失焦时不误判，保持炮位/载具 3D 立体稳定！
    if (IsInGameMenuCursorActiveForTrackedWindow()) {
        return;
    }

    uintptr_t camCb = 0, cbVp = 0;
    if (!SafeReadMem(activeCam + kOffFpsCamCallbackPtr, &camCb, sizeof(camCb)) || !IsValidUserPtr(camCb) ||
        !SafeReadMem(camCb, &cbVp, sizeof(cbVp)))
    {
        return;
    }

    const uintptr_t curGameCtx = GetVerifiedClientGameContext(imgBase);
    uintptr_t knownLocalPlayer = 0;
    if (curGameCtx != 0 && curGameCtx == g_lastVerifiedGameContext.load(std::memory_order_acquire)) {
        const uintptr_t candLp = g_lastVerifiedLocalPlayer.load(std::memory_order_acquire);
        uintptr_t lpVp = 0;
        if (IsValidUserPtr(candLp) && SafeReadMem(candLp, &lpVp, sizeof(lpVp)) && lpVp == imgBase + kRvaClientPlayerVTable) {
            knownLocalPlayer = candLp;
        }
    }

    uintptr_t sol = 0;
    if (SafeReadMem(camCb + kOffSoldierInCamCallback, &sol, sizeof(sol)) && IsVerifiedSoldierEntity(sol, imgBase)) {
        if (knownLocalPlayer != 0) {
            uintptr_t weakTok = 0, weakRaw = 0;
            if (SafeReadMem(knownLocalPlayer + kOffSoldierWeakPtrInPlayer, &weakTok, sizeof(weakTok)) &&
                IsValidUserPtr(weakTok) &&
                SafeReadMem(weakTok, &weakRaw, sizeof(weakRaw)) &&
                weakRaw >= 0x10008ULL &&
                (weakRaw - 8ULL) == sol)
            {
                outHasLiveSoldierCallback = true;
            }
        } else {
            outHasLiveSoldierCallback = true;
        }
    }

    if (cbVp == imgBase + kRvaCompTargetCamCallbackVTable) {
        uintptr_t camComp = 0, ccVp = 0;
        if (SafeReadMem(camCb + kOffCamCompInTargetCamCb, &camComp, sizeof(camComp)) && IsValidUserPtr(camComp) &&
            SafeReadMem(camComp, &ccVp, sizeof(ccVp)) &&
            (ccVp == imgBase + kRvaClientCameraCompVTable ||
             FrostbiteTypeProbe::ResolveObjectInfoDataRva(camComp) == kInfoRvaClientCameraComponent))
        {
            uintptr_t entry = 0;
            if (SafeReadMem(camComp + kOffEntryInCamComp, &entry, sizeof(entry)) && IsMountedEntryObject(entry, imgBase)) {
                // 必须校验该席位确实有玩家坐入 (entry + 0x190 == valid ClientPlayer*)，且若已识别本地玩家则必须匹配本地玩家！
                // 彻底杜绝多人部署界面上悬停未占用/AI 占用的坦克或装甲车预览 StaticCamera 时误切入 3D VehicleOrTurret3D！
                uintptr_t playerPtr = 0, plVp = 0;
                const bool hasVerifiedOccupant =
                    SafeReadMem(entry + kOffPlayerInEntry, &playerPtr, sizeof(playerPtr)) &&
                    IsValidUserPtr(playerPtr) &&
                    SafeReadMem(playerPtr, &plVp, sizeof(plVp)) &&
                    (plVp == imgBase + kRvaClientPlayerVTable) &&
                    (knownLocalPlayer == 0 || playerPtr == knownLocalPlayer);

                if (hasVerifiedOccupant) {
                    uintptr_t veh = 0;
                    if (SafeReadMem(entry + kOffVehicleInDiceEntry, &veh, sizeof(veh)) && IsVehicleEntityObject(veh, imgBase)) {
                        outHasLiveVehicleOrEntryMount = true;
                    } else {
                        uintptr_t ae = 0, aeVeh = 0;
                        if (SafeReadMem(entry + kOffAimEntityInDiceEntry, &ae, sizeof(ae)) && IsValidUserPtr(ae) &&
                            SafeReadMem(ae + kOffVehicleInAimEntity, &aeVeh, sizeof(aeVeh)) && IsVehicleEntityObject(aeVeh, imgBase))
                        {
                            outHasLiveVehicleOrEntryMount = true;
                        }
                    }
                    if (!outHasLiveVehicleOrEntryMount) {
                        uintptr_t weakTok = 0, weakRaw = 0;
                        if (SafeReadMem(playerPtr + kOffSoldierWeakPtrInPlayer, &weakTok, sizeof(weakTok)) && IsValidUserPtr(weakTok) &&
                            SafeReadMem(weakTok, &weakRaw, sizeof(weakRaw)) && weakRaw >= 0x10008ULL &&
                            IsVerifiedSoldierEntity(weakRaw - 8ULL, imgBase))
                        {
                            outHasLiveVehicleOrEntryMount = true;
                        }
                    }
                }
            }
        }
    }
}

struct LiveMountedWeaponPointers {
    uintptr_t clientGameContext = 0;
    uintptr_t activeCam = 0;
    uintptr_t camCallback = 0;
    uintptr_t cameraComp = 0;
    uintptr_t cameraCompData = 0;
    uintptr_t altViewData = 0;
    uintptr_t altViewMeshPtr = 0;
    uintptr_t altViewMaskBlueprintPtr = 0;
    uintptr_t entryComp = 0;
    uintptr_t entryCompData = 0;
    uintptr_t clientPlayer = 0;
    uintptr_t soldierEntity = 0;
    uintptr_t healthComp = 0;
    uintptr_t weaponsComp = 0;
    uintptr_t ant1Entity = 0;
    uintptr_t ant3Entity = 0;
    uintptr_t vehicleEntity = 0;
    uintptr_t vehicleData = 0;
    uintptr_t aimEntity = 0;
    uintptr_t aimingSim = 0;
    uintptr_t aimingSimData = 0;
    uintptr_t weaponComp = 0;
    uintptr_t weaponCompData = 0;
    uintptr_t clientWeapon = 0;
    uintptr_t weaponCompRepl = 0;
    uintptr_t weaponFiring = 0;
    uintptr_t weaponFiringData = 0;
    uintptr_t firingFuncData = 0;

    int32_t entryOrderNumber = 0;
    int32_t maxPlayersInVehicle = 1;
    float   rateOfFireRpm = 0.0f;
    int32_t magCapacity = -1;

    bool isStationary = false;
    bool isHeavyStationary = false;
    bool canBeRepaired = false;
    bool showSoldierInEntry = false;
    bool show1pSoldierInEntry = false;
    bool activeCamIsAnimated1p = false;
    bool hasVisible1pGunAndHands = false;
    bool seatHasHowitzerWeapon = false;
    bool isFull360RotatingTurret = false;
    bool isGunnerSeat = false;
    bool isDamped = false;
    bool activeWeaponIsCannon = false;
    bool activeWeaponIsIndirectFire = false;
    bool airshipBombSlotActive = false;
    bool isFixedWingAircraft = false;
    bool isWarPigeon3P = false;
    bool aircraftBombSlotActive = false;
    bool cavalryHasLance = false;
    bool inCavalryMeleeWeapon = false;
    bool inCavalryLanceWeapon = false;
    bool inCavalryRifleWeapon = false;
    bool hasOpticalScope = false;
    bool altViewLockMesh = false;
    bool regViewLockMesh = false;
    bool hasRegViewFov = false;
    float regViewFovDeg = 55.0f;
    float altViewFovDeg = 55.0f;
    bool hasDampedRotationBody = false;
    bool mountedHasMultipleWeapons = false;
    int32_t mountedActiveWeaponSlot = 0;
    int32_t seatWeaponCountTotal = 0;
    int32_t vehicleSlotCount = 0;
    char vehicleSlotLabels[4][12]{ {""}, {""}, {""}, {""} };

    VehicleSeatArchetype seatArchetype = VehicleSeatArchetype::None;
    uint8_t humanEnterableSeatMask = 0x01;
    int32_t humanEnterableSeatCount = 1;
    uintptr_t vehicleHealthComp = 0;
    bool hasVehicleHealth = false;
    float vehicleHealth = 100.0f;
    float vehicleMaxHealth = 100.0f;

    bool hasMountBase = false;
    DirectX::XMFLOAT4X4 mountBaseTransform = MakeIdentityFloat4x4();
    bool hasVehicleHullTransform = false;
    DirectX::XMFLOAT4X4 vehicleHullTransform = MakeIdentityFloat4x4();
    bool hasAimTransform = false;
    DirectX::XMFLOAT4X4 aimTransform = MakeIdentityFloat4x4();
    bool hasShootSpace = false;
    DirectX::XMFLOAT4X4 shootSpace = MakeIdentityFloat4x4();

    float minYawRad   = -1.0472f; // -60 deg default for tripod HMG (Wave 4.2 PID 57744 实锤维克斯三脚架水平射界)
    float maxYawRad   =  1.0472f; // +60 deg
    float minPitchRad = -0.4363f; // -25 deg
    float maxPitchRad =  0.7854f; // +45 deg
    bool  wrapYaw360  = false;

    std::string vehCategory;
    std::string vehTypeStr;
    std::string vehNameSid;
    std::string inputConceptName;
    std::string activeWeaponDmgName;
};

// 纯 POD SEH 封装调用 ClientVehicleEntity::vt[26] (+0xCBB810 -> +0x6133890 SpatialEntity::getTransform)
bool TryCallEntityGetTransformSeh(
    uintptr_t entityPtr,
    uintptr_t fnGetTransformVa,
    DirectX::XMFLOAT4X4* outMat) noexcept
{
    if (!entityPtr || !fnGetTransformVa || !outMat) return false;
    __try {
        using PFN_GetTransform = void(__fastcall*)(void*, DirectX::XMFLOAT4X4*);
        reinterpret_cast<PFN_GetTransform>(fnGetTransformVa)(reinterpret_cast<void*>(entityPtr), outMat);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Wave 12.2 修复：
//   1) 优先通过 SEH 调用 ClientVehicleEntity::vt[26] (+0xCBB810 -> +0x6133890 SpatialEntity::getTransform)
//      读取权威实时车体世界 LinearTransform，经 IsPlausibleVehicleWorldTransform 校验（彻底杜绝 A7V / Mark V / 圣沙蒙
//      在 ComponentCollection 命中局部 (0,0,0) Identity 矩阵导致车体偏航永久锁死 0° 世界正北的 Bug！）；
//   2) 仅当 vt[26] 失败时，回退扫描 ComponentCollection：先测 (b9 + 2*bA)*0x20 + 0x10 (bB == 0x37/0x6C)，
//      再按 0x40 步长扫描 0x10 + b9*0x20 起的最多 min(bA*2, 16) 个槽位，取首个通过 IsPlausibleVehicleWorldTransform 的矩阵。
bool ReadVehicleHullWorldTransform(
    uintptr_t vehPtr,
    uintptr_t compCollPtr,
    uintptr_t imgBase,
    DirectX::XMFLOAT4X4& outHullMat,
    const DirectX::XMFLOAT3* refWorldPos = nullptr) noexcept
{
    if (vehPtr && imgBase) {
        uintptr_t vp = 0, fn26 = 0;
        if (SafeReadMem(vehPtr, &vp, sizeof(vp)) &&
            (vp == imgBase + kRvaClientVehicleEntityVTable || IsVehicleEntityObject(vehPtr, imgBase)) &&
            SafeReadMem(vp + kSlotEntityGetTransform * sizeof(uintptr_t), &fn26, sizeof(fn26)) &&
            IsInBf1ExecSections(fn26, imgBase))
        {
            alignas(16) DirectX::XMFLOAT4X4 cand{};
            if (TryCallEntityGetTransformSeh(vehPtr, fn26, &cand) &&
                FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(cand, refWorldPos, 140.0f))
            {
                outHullMat = cand;
                return true;
            }
        }
    }
    if (IsValidUserPtr(compCollPtr)) {
        uint8_t hdr[16]{};
        if (SafeReadMem(compCollPtr, hdr, sizeof(hdr))) {
            const uint8_t b9 = hdr[9];
            const uint8_t bA = hdr[10];
            const uint8_t bB = hdr[11];
            if (bB == 0x37u || bB == 0x6Cu) {
                const size_t hullOff = (static_cast<size_t>(b9) + static_cast<size_t>(bA) * 2u) * 0x20u + 0x10u;
                DirectX::XMFLOAT4X4 cand{};
                if (SafeReadMem(compCollPtr + hullOff, &cand, sizeof(cand)) &&
                    FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(cand, refWorldPos, 140.0f))
                {
                    outHullMat = cand;
                    return true;
                }
            }
            const size_t tableBase = 0x10u + static_cast<size_t>(b9) * 0x20u;
            const size_t maxSlots = (std::min)(static_cast<size_t>(bA) * 2u, static_cast<size_t>(16u));
            for (size_t slot = 0; slot < maxSlots; ++slot) {
                const size_t candOff = tableBase + slot * 0x40u;
                DirectX::XMFLOAT4X4 cand{};
                if (SafeReadMem(compCollPtr + candOff, &cand, sizeof(cand)) &&
                    FrostbiteWeaponBridge::IsPlausibleVehicleWorldTransform(cand, refWorldPos, 140.0f))
                {
                    outHullMat = cand;
                    return true;
                }
            }
        }
    }
    return false;
}

// Wave 12: 仅过滤内部 AI 哑武器，完整保留全部玩家可用战术配备槽 (repair/smoke/pigeon/flare/spotlight/mine/crate/gas/grenade/callin)！
bool IsMountedWeaponIgnoredAiOnly(const std::string& dmgName) noexcept {
    if (dmgName.empty()) return false;
    return ContainsCaseInsensitive(dmgName, "ai ") ||
           ContainsCaseInsensitive(dmgName, " ai") ||
           ContainsCaseInsensitive(dmgName, "_ai") ||
           ContainsCaseInsensitive(dmgName, "ai_") ||
           ContainsCaseInsensitive(dmgName, "dummy");
}

bool ResolveLiveMountedFromActiveCamera(
    uintptr_t imgBase,
    uintptr_t activeCam,
    LiveMountedWeaponPointers& out,
    FrostbiteWeaponBridge::MountedSeatLivenessState& inOutLiveness,
    uintptr_t patchedAltViewPtr = 0,
    uint8_t savedOrigAltLockMesh = 0)
{
    out = LiveMountedWeaponPointers{};
    if (!imgBase || !IsValidUserPtr(activeCam)) return false;

    out.clientGameContext = GetVerifiedClientGameContext(imgBase);
    out.activeCam = activeCam;

    uintptr_t camCb = 0, cbVp = 0;
    if (!SafeReadMem(activeCam + kOffFpsCamCallbackPtr, &camCb, sizeof(camCb)) || !IsValidUserPtr(camCb) ||
        !SafeReadMem(camCb, &cbVp, sizeof(cbVp)) || cbVp != imgBase + kRvaCompTargetCamCallbackVTable)
    {
        return false;
    }
    out.camCallback = camCb;

    uintptr_t camComp = 0, ccVp = 0;
    if (!SafeReadMem(camCb + kOffCamCompInTargetCamCb, &camComp, sizeof(camComp)) || !IsValidUserPtr(camComp) ||
        !SafeReadMem(camComp, &ccVp, sizeof(ccVp)))
    {
        return false;
    }
    if (ccVp != imgBase + kRvaClientCameraCompVTable &&
        FrostbiteTypeProbe::ResolveObjectInfoDataRva(camComp) != kInfoRvaClientCameraComponent)
    {
        return false;
    }
    out.cameraComp = camComp;

    uintptr_t camData = 0;
    if (SafeReadMem(camComp + kOffCamCompDataInCamComp, &camData, sizeof(camData)) && IsValidUserPtr(camData)) {
        out.cameraCompData = camData;
        uint8_t regLock = 0;
        if (SafeReadMem(camData + kOffRegViewLockMeshInCamCompData, &regLock, 1)) {
            out.regViewLockMesh = (regLock != 0);
        }
        float regFov = 55.0f;
        if (SafeReadMem(camData + kOffRegViewFieldOfViewInCamCompData, &regFov, sizeof(regFov)) &&
            std::isfinite(regFov) && regFov >= 4.0f && regFov <= 65.0f)
        {
            out.regViewFovDeg = regFov;
            out.hasRegViewFov = true;
        }
        uintptr_t altView = 0;
        if (SafeReadMem(camData + kOffAltViewInCamCompData, &altView, sizeof(altView)) && IsValidUserPtr(altView)) {
            out.altViewData = altView;
            uintptr_t altMesh = 0, altMask = 0;
            uint8_t altLock = 0, altFade = 0;
            float altFov = 55.0f;
            SafeReadMem(altView + kOffAltViewMesh, &altMesh, sizeof(altMesh));
            SafeReadMem(altView + kOffAltViewMaskBlueprint, &altMask, sizeof(altMask));
            SafeReadMem(altView + kOffAltViewLockMesh, &altLock, 1);
            SafeReadMem(altView + kOffAltViewFadeToBlack, &altFade, 1);
            if (SafeReadMem(altView + kOffAltViewFieldOfView, &altFov, sizeof(altFov)) &&
                std::isfinite(altFov) && altFov >= 4.0f && altFov <= 65.0f)
            {
                out.altViewFovDeg = altFov;
            }
            const bool effectiveAltLock = (altView == patchedAltViewPtr)
                ? (savedOrigAltLockMesh != 0)
                : (altLock != 0);
            out.altViewLockMesh = effectiveAltLock;
            out.altViewMeshPtr = altMesh;
            out.altViewMaskBlueprintPtr = altMask;
            out.hasOpticalScope = FrostbiteWeaponBridge::ClassifyMountedWeaponOpticalScope(
                altMesh, altMask, altFade != 0, effectiveAltLock);
        }
    }

    uintptr_t entry = 0;
    if (!SafeReadMem(camComp + kOffEntryInCamComp, &entry, sizeof(entry)) || !IsMountedEntryObject(entry, imgBase)) {
        return false;
    }
    out.entryComp = entry;

    uintptr_t entryData = 0;
    if (SafeReadMem(entry + kOffEntryDataInEntry, &entryData, sizeof(entryData)) && IsValidUserPtr(entryData)) {
        out.entryCompData = entryData;
        SafeReadMem(entryData + kOffEntryOrderInEntryData, &out.entryOrderNumber, sizeof(out.entryOrderNumber));
        uint8_t showSol = 0, show1pSol = 0;
        if (SafeReadMem(entryData + kOffEntryShowSoldierInEntry, &showSol, 1)) {
            out.showSoldierInEntry = (showSol != 0);
        }
        if (SafeReadMem(entryData + kOffEntryShow1pSoldierInEntry, &show1pSol, 1)) {
            out.show1pSoldierInEntry = (show1pSol != 0);
        }
        uintptr_t conceptDefPtr = 0, conceptNamePtr = 0;
        if (SafeReadMem(entryData + kOffEntryInputConceptDefInEntryData, &conceptDefPtr, sizeof(conceptDefPtr)) &&
            IsValidUserPtr(conceptDefPtr) &&
            SafeReadMem(conceptDefPtr + kOffAssetName, &conceptNamePtr, sizeof(conceptNamePtr)))
        {
            ReadSafeAsciiCString(conceptNamePtr, out.inputConceptName, 96);
        }
    }

    uintptr_t playerPtr = 0, plVp = 0;
    if (SafeReadMem(entry + kOffPlayerInEntry, &playerPtr, sizeof(playerPtr)) && IsValidUserPtr(playerPtr) &&
        SafeReadMem(playerPtr, &plVp, sizeof(plVp)) && plVp == imgBase + kRvaClientPlayerVTable)
    {
        out.clientPlayer = playerPtr;

        // Wave 4.2 活体实锤 (PID 57744): ClientPlayer+0x1D28 WeakPtr -> *tok - 8 = 炮手本地 ClientSoldierEntity*
        //   -> +0x1D0 HealthComponent, +0x698 ClientSoldierWeaponsComponent -> +0x8E0 ant1(159-bone CQ32), +0x8E8 ant3(310-bone WQ32)
        uintptr_t weakTok = 0, weakRaw = 0;
        if (SafeReadMem(playerPtr + kOffSoldierWeakPtrInPlayer, &weakTok, sizeof(weakTok)) && IsValidUserPtr(weakTok) &&
            SafeReadMem(weakTok, &weakRaw, sizeof(weakRaw)) && weakRaw >= 0x10008ULL)
        {
            const uintptr_t sol = weakRaw - 8ULL;
            if (IsVerifiedSoldierEntity(sol, imgBase)) {
                out.soldierEntity = sol;
                uintptr_t hc = 0, hcVp = 0;
                if (SafeReadMem(sol + kOffHealthCompInSoldier, &hc, sizeof(hc)) && IsValidUserPtr(hc) &&
                    SafeReadMem(hc, &hcVp, sizeof(hcVp)) &&
                    (hcVp == imgBase + kRvaBfSoldierHealthCompVTable || hcVp == imgBase + kRvaSoldierHealthCompVTable))
                {
                    out.healthComp = hc;
                }
                uintptr_t swc = 0, swcVp = 0;
                if (SafeReadMem(sol + kOffWeaponsCompInSoldier, &swc, sizeof(swc)) && IsValidUserPtr(swc) &&
                    SafeReadMem(swc, &swcVp, sizeof(swcVp)) && IsAcceptedSwcVTable(swcVp, imgBase))
                {
                    out.weaponsComp = swc;
                    uintptr_t a1 = 0, a1Vp = 0;
                    if (SafeReadMem(swc + kOffAnt1InSwc, &a1, sizeof(a1)) && IsValidUserPtr(a1) &&
                        SafeReadMem(a1, &a1Vp, sizeof(a1Vp)) && a1Vp == imgBase + kRvaClientAntAnimatableVTable)
                    {
                        out.ant1Entity = a1;
                    }
                    uintptr_t a3 = 0, a3Vp = 0;
                    if (SafeReadMem(swc + kOffAnt3InSwc, &a3, sizeof(a3)) && IsValidUserPtr(a3) &&
                        SafeReadMem(a3, &a3Vp, sizeof(a3Vp)) && a3Vp == imgBase + kRvaClientAntAnimatableVTable)
                    {
                        out.ant3Entity = a3;
                    }
                }
                if (!out.ant1Entity || !out.ant3Entity) {
                    for (size_t sOff = 0x40; sOff + 8 <= 0x9E0; sOff += 8) {
                        uintptr_t p = 0, vp = 0;
                        if (!SafeReadMem(sol + sOff, &p, sizeof(p)) || !IsValidUserPtr(p) || (p & 0x7) != 0) continue;
                        if (!SafeReadMem(p, &vp, sizeof(vp)) || vp != imgBase + kRvaClientAntAnimatableVTable) continue;
                        if (!out.ant1Entity) {
                            out.ant1Entity = p;
                        } else if (!out.ant3Entity && p != out.ant1Entity) {
                            out.ant3Entity = p;
                            break;
                        }
                    }
                }
            }
        }
    }

    uintptr_t ae = 0, aeVp = 0;
    if (SafeReadMem(entry + kOffAimEntityInDiceEntry, &ae, sizeof(ae)) && IsValidUserPtr(ae) &&
        SafeReadMem(ae, &aeVp, sizeof(aeVp)) &&
        (aeVp == imgBase + kRvaClientAimEntityVTable || FrostbiteTypeProbe::ResolveObjectInfoDataRva(ae) == kInfoRvaClientAimEntity))
    {
        out.aimEntity = ae;
        DirectX::XMFLOAT4X4 mBase{}, mAim{};
        if (SafeReadMem(ae + kOffBaseTransformInAimEntity, &mBase, sizeof(mBase)) && IsOrthonormal3x3(mBase)) {
            out.mountBaseTransform = mBase;
            out.hasMountBase = true;
        }
        if (SafeReadMem(ae + kOffAimTransformInAimEntity, &mAim, sizeof(mAim)) && IsOrthonormal3x3(mAim)) {
            out.aimTransform = mAim;
            out.hasAimTransform = true;
        }
        uintptr_t sim = 0, simVp = 0;
        if (SafeReadMem(ae + kOffAimSimInAimEntity, &sim, sizeof(sim)) && IsValidUserPtr(sim) &&
            SafeReadMem(sim, &simVp, sizeof(simVp)) && simVp == imgBase + kRvaSoldierAimingSimVTable)
        {
            out.aimingSim = sim;
        }
    }

    uintptr_t aimData = 0;
    if (SafeReadMem(entry + kOffAimSimDataInDiceEntry, &aimData, sizeof(aimData)) && IsValidUserPtr(aimData)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(aimData) == kInfoRvaAimingSimData) {
            out.aimingSimData = aimData;
        }
    }
    if (!out.aimingSimData && out.aimingSim) {
        uintptr_t simD = 0;
        if (SafeReadMem(out.aimingSim + 0x08, &simD, sizeof(simD)) && IsValidUserPtr(simD) &&
            FrostbiteTypeProbe::ResolveObjectInfoDataRva(simD) == kInfoRvaAimingSimData)
        {
            out.aimingSimData = simD;
        }
    }

    uintptr_t veh = 0;
    if (SafeReadMem(entry + kOffVehicleInDiceEntry, &veh, sizeof(veh)) && IsVehicleEntityObject(veh, imgBase)) {
        out.vehicleEntity = veh;
    } else if (out.aimEntity) {
        uintptr_t aeVeh = 0;
        if (SafeReadMem(out.aimEntity + kOffVehicleInAimEntity, &aeVeh, sizeof(aeVeh)) && IsVehicleEntityObject(aeVeh, imgBase)) {
            out.vehicleEntity = aeVeh;
        }
    }
    if (!out.vehicleEntity) return false;

    uintptr_t vehData = 0;
    if (SafeReadMem(out.vehicleEntity + kOffVehicleDataInVehicle, &vehData, sizeof(vehData)) && IsValidUserPtr(vehData)) {
        out.vehicleData = vehData;
        uintptr_t pCat = 0, pType = 0, pSid = 0;
        if (SafeReadMem(vehData + kOffVehCategoryInVehData, &pCat, sizeof(pCat))) ReadSafeAsciiCString(pCat, out.vehCategory);
        if (SafeReadMem(vehData + kOffVehTypeStrInVehData, &pType, sizeof(pType))) ReadSafeAsciiCString(pType, out.vehTypeStr);
        if (SafeReadMem(vehData + kOffVehNameSidInVehData, &pSid, sizeof(pSid))) ReadSafeAsciiCString(pSid, out.vehNameSid);
        SafeReadMem(vehData + kOffVehMaxPlayersInVehData, &out.maxPlayersInVehicle, sizeof(out.maxPlayersInVehicle));
        uint8_t heavyStatByte = 0, canRepairByte = 0;
        if (SafeReadMem(vehData + kOffVehIsHeavyStationaryInVehData, &heavyStatByte, 1)) {
            out.isHeavyStationary = (heavyStatByte != 0);
        }
        if (SafeReadMem(vehData + kOffVehCanBeRepairedInVehData, &canRepairByte, 1)) {
            out.canBeRepaired = (canRepairByte != 0);
        }
    }

    out.isStationary = IsStationaryVehicleMetadata(out.vehCategory, out.vehTypeStr, out.vehNameSid, out.isHeavyStationary);

    // Wave 4.3 / 12: 扫描完整 ClientVehicleEntity::m_components (+0x38, 步长 0x20 起始于 +0x20，上限 255 兼容 Mark V 183 组件！)
    //   1) 读取车体世界变换 (ClientVehicleEntity Hull Transform) 与真实载具车体血量组件 (ClientBFVehicleHealthComponent / ClientVehicleHealthComponent)；
    //   2) 遍历全部 EntryComponent 构建人类可进入席位掩码 humanEnterableSeatMask (剔除 ForbiddenForHuman 与无畏舰空缺槽 2)；
    //   3) 定位当前 entry 所在前序切片 [entryIdx + 1 .. nextEntryIdx - 1]（兼顾固定武器 ownerEntry == entry），
    //      收集本席位全部非 AI 哑武器与战术配备槽（保留 1..4 槽位：火炮/机枪/烟雾/自修/毒气/信号弹/地雷/信鸽/呼叫镜），
    //      并检测 ClientIndirectFireWeapon / IndirectFireWeaponData 曲射火炮！
    DirectX::XMFLOAT4X4 activeCamMat{};
    const bool hasActiveCamPos = TryReadLiveCameraWorldMatrix(imgBase, activeCam, activeCamMat);
    const DirectX::XMFLOAT3 activeCamPos(activeCamMat._41, activeCamMat._42, activeCamMat._43);

    struct SeatWeaponCandidate {
        uintptr_t cwc = 0;
        uintptr_t wcd = 0;
        uintptr_t cw = 0;
        uintptr_t repl = 0;
        uintptr_t wf = 0;
        uintptr_t wfd = 0;
        uintptr_t ffd = 0;
        float     rof = 0.0f;
        int32_t   magCap = -1;
        bool      hasShootSpace = false;
        DirectX::XMFLOAT4X4 shootSpace = MakeIdentityFloat4x4();
        bool      hasStanceFilter = false;
        uint8_t   stanceActive = 0;
        uint32_t  cwcEcMarker = 0;
        bool      cwcActiveFlag = false;
        bool      isCannon = false;
        bool      isIndirectFire = false;
        std::string dmgName;
    };

    bool seatHasAnyCannon = false;
    bool seatHasHowitzer = false;
    std::array<SeatWeaponCandidate, 8> seatWeapons{};
    size_t seatWeaponCount = 0;
    uint8_t scannedHumanMask = 0u;

    DirectX::XMFLOAT3 hullRefPos{};
    const DirectX::XMFLOAT3* pHullRefPos = nullptr;
    if (out.hasMountBase) {
        const float mbx = out.mountBaseTransform._41;
        const float mby = out.mountBaseTransform._42;
        const float mbz = out.mountBaseTransform._43;
        if (std::isfinite(mbx) && std::isfinite(mby) && std::isfinite(mbz) &&
            (mbx * mbx + mby * mby + mbz * mbz) > 0.25f)
        {
            hullRefPos = DirectX::XMFLOAT3(mbx, mby, mbz);
            pHullRefPos = &hullRefPos;
        }
    }
    if (!pHullRefPos && hasActiveCamPos &&
        FrostbiteTypeProbe::ResolveObjectInfoDataRva(activeCam) != kInfoRvaUavCamera &&
        std::isfinite(activeCamPos.x) && std::isfinite(activeCamPos.y) && std::isfinite(activeCamPos.z))
    {
        hullRefPos = activeCamPos;
        pHullRefPos = &hullRefPos;
    }

    uintptr_t compColl = 0;
    const bool hasCompColl =
        SafeReadMem(out.vehicleEntity + kOffCompCollInEntity, &compColl, sizeof(compColl)) &&
        IsValidUserPtr(compColl);
    out.hasVehicleHullTransform = ReadVehicleHullWorldTransform(
        out.vehicleEntity, hasCompColl ? compColl : 0, imgBase, out.vehicleHullTransform, pHullRefPos);
    if (hasCompColl) {

        uint8_t totalCount = 0;
        if (!SafeReadMem(compColl + 0x09, &totalCount, 1) || totalCount == 0) {
            if (!SafeReadMem(compColl + 0x08, &totalCount, 1) || totalCount == 0) {
                totalCount = 64;
            }
        }

        // 先定位当前 entry 在 m_components 中的前序切片 [sliceBegin, sliceEnd)，并顺便构建 humanEnterableSeatMask 与载具血量指针
        int entryIdx = -1;
        int sliceEnd = static_cast<int>(totalCount);
        for (int idx = 0; idx < static_cast<int>(totalCount); ++idx) {
            uintptr_t comp = 0;
            if (!SafeReadMem(compColl + 0x20 + static_cast<size_t>(idx) * 0x20, &comp, sizeof(comp)) ||
                !IsValidUserPtr(comp) || (comp & 0x7) != 0)
            {
                continue;
            }
            if (!out.vehicleHealthComp && IsVehicleHealthComponentObject(comp, imgBase)) {
                out.vehicleHealthComp = comp;
            }
            if (IsMountedEntryObject(comp, imgBase)) {
                uintptr_t eData = 0;
                if (SafeReadMem(comp + kOffEntryDataInEntry, &eData, sizeof(eData)) && IsValidUserPtr(eData)) {
                    int32_t eOrder = -1;
                    uint8_t forbidden = 0;
                    if (SafeReadMem(eData + kOffEntryOrderInEntryData, &eOrder, sizeof(eOrder)) &&
                        eOrder >= 0 && eOrder < 8)
                    {
                        SafeReadMem(eData + kOffEntryForbiddenForHuman, &forbidden, 1);
                        if (forbidden == 0) {
                            scannedHumanMask |= static_cast<uint8_t>(1u << eOrder);
                        }
                    }
                }
                if (entryIdx < 0) {
                    if (comp == entry) {
                        entryIdx = idx;
                    }
                } else if (sliceEnd == static_cast<int>(totalCount)) {
                    sliceEnd = idx;
                }
            }
        }

        auto inspectCandidateCwc = [&](uintptr_t comp, bool hasSf, uint8_t sfActive, SeatWeaponCandidate& cand) -> bool {
            cand = SeatWeaponCandidate{};
            cand.cwc = comp;
            cand.hasStanceFilter = hasSf;
            cand.stanceActive = sfActive;
            SafeReadMem(comp + kOffCwcActiveSlotMarker, &cand.cwcEcMarker, sizeof(cand.cwcEcMarker));
            uint8_t cwcFlags = 0;
            if (SafeReadMem(comp + kOffCwcFlagsInCwc, &cwcFlags, 1)) {
                cand.cwcActiveFlag = ((cwcFlags & 0x04u) != 0);
            }

            uintptr_t wcd = 0;
            if (SafeReadMem(comp + kOffCwcDataInCwc, &wcd, sizeof(wcd))) {
                const uintptr_t wcdCloneAddr = reinterpret_cast<uintptr_t>(&g_mountedWcdClone.bytes[0]);
                wcd = FrostbiteWeaponBridge::UnwrapClonedDataPtr(
                    wcd,
                    wcdCloneAddr,
                    g_mountedWcdOrigPtr.load(std::memory_order_acquire));
            }
            if (IsValidUserPtr(wcd) && wcd != reinterpret_cast<uintptr_t>(&g_mountedWcdClone.bytes[0])) {
                cand.wcd = wcd;
                uintptr_t dmgStrPtr = 0;
                if (SafeReadMem(wcd + kOffWcdDamageGiverName, &dmgStrPtr, sizeof(dmgStrPtr))) {
                    ReadSafeAsciiCString(dmgStrPtr, cand.dmgName, 48);
                }
                uintptr_t wfd = 0;
                if (SafeReadMem(wcd + kOffWcdWeaponFiringData, &wfd, sizeof(wfd)) && IsValidUserPtr(wfd)) {
                    cand.wfd = wfd;
                }
                uintptr_t customWepType = 0;
                if (SafeReadMem(wcd + kOffWcdCustomWeaponType, &customWepType, sizeof(customWepType)) &&
                    IsValidUserPtr(customWepType) &&
                    FrostbiteTypeProbe::ResolveObjectInfoDataRva(customWepType) == kInfoRvaIndirectFireWeaponData)
                {
                    cand.isIndirectFire = true;
                }
            }
            if (IsMountedWeaponIgnoredAiOnly(cand.dmgName)) {
                return false;
            }

            uintptr_t cw = 0;
            bool cwIsIndirect = false;
            if (SafeReadMem(comp + kOffCwcClientWeapon, &cw, sizeof(cw)) &&
                IsClientWeaponOrIndirectObject(cw, imgBase, &cwIsIndirect))
            {
                cand.cw = cw;
                if (cwIsIndirect) {
                    cand.isIndirectFire = true;
                }
                DirectX::XMFLOAT4X4 ss{};
                if (SafeReadMem(cw + kOffShootSpaceInClientWeapon, &ss, sizeof(ss)) && IsOrthonormal3x3(ss)) {
                    cand.shootSpace = ss;
                    cand.hasShootSpace = true;
                }
            }

            if (!cand.isIndirectFire &&
                FrostbiteWeaponBridge::IsIndirectArtilleryMetadata(
                    out.vehTypeStr.c_str(),
                    out.vehNameSid.c_str(),
                    cand.dmgName.c_str(),
                    out.entryOrderNumber))
            {
                // 对于同时带有前机枪和迫击炮槽位的移动载具（如火炮车 / Mark V），仅在武器名本身指示曲射/迫击炮时标记该槽位；
                // 对无畏舰 0/1 号主炮、BL9.2、305mm 岸防炮与装甲列车 0 号位则直接成立！
                const bool isMultiRoleHull =
                    ContainsCaseInsensitive(out.vehTypeStr, "markv") ||
                    ContainsCaseInsensitive(out.vehTypeStr, "piercearrow");
                if (!isMultiRoleHull ||
                    ContainsCaseInsensitive(cand.dmgName, "mortar") ||
                    ContainsCaseInsensitive(cand.dmgName, "indirect"))
                {
                    cand.isIndirectFire = true;
                }
            }

            uintptr_t repl = 0;
            if (SafeReadMem(comp + kOffCwcReplication, &repl, sizeof(repl)) && IsValidUserPtr(repl)) {
                cand.repl = repl;
                uintptr_t wf = 0, wfVp = 0;
                if (SafeReadMem(repl + kOffWeaponFiringInCwcRepl, &wf, sizeof(wf)) && IsValidUserPtr(wf) &&
                    SafeReadMem(wf, &wfVp, sizeof(wfVp)) && wfVp == imgBase + kRvaWeaponFiringVTable)
                {
                    cand.wf = wf;
                    if (!cand.wfd) {
                        uintptr_t wfd2 = 0;
                        if (SafeReadMem(wf + kOffWfdInWeaponFiring, &wfd2, sizeof(wfd2)) && IsValidUserPtr(wfd2)) {
                            cand.wfd = wfd2;
                        }
                    }
                }
            }

            if (cand.wfd) {
                uintptr_t ffd = 0;
                if (SafeReadMem(cand.wfd + kOffWfdPrimaryFire, &ffd, sizeof(ffd)) && IsValidUserPtr(ffd)) {
                    cand.ffd = ffd;
                    float rof = 0.0f;
                    int32_t magCap = -1;
                    if (SafeReadMem(ffd + kOffFfdFireLogicRateOfFire, &rof, sizeof(rof)) &&
                        std::isfinite(rof) && rof > 0.0f && rof < 5000.0f)
                    {
                        cand.rof = rof;
                    }
                    if (SafeReadMem(ffd + kOffFfdAmmoMagCapacity, &magCap, sizeof(magCap))) {
                        cand.magCap = magCap;
                    }
                }
            }

            cand.isCannon = FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon(
                cand.dmgName.c_str(), cand.rof, cand.magCap);
            return true;
        };

        auto appendUniqueSeatWeapon = [&](const SeatWeaponCandidate& cand) {
            for (size_t i = 0; i < seatWeaponCount; ++i) {
                if (seatWeapons[i].cwc == cand.cwc) return;
            }
            if (seatWeaponCount < seatWeapons.size()) {
                seatWeapons[seatWeaponCount++] = cand;
            }
            if (cand.isCannon) {
                seatHasAnyCannon = true;
            }
            if (ContainsCaseInsensitive(cand.dmgName, "howitzer") ||
                ContainsCaseInsensitive(cand.dmgName, "75mm"))
            {
                seatHasHowitzer = true;
            }
        };

        struct SfScope {
            int sfIdx = -1;
            int endIdx = -1;
            uint8_t active = 0;
            bool consumedFallback = false;
        };
        std::array<SfScope, 24> sfScopes{};
        size_t sfScopeCount = 0;
        uintptr_t fallbackActiveCwc = 0;
        uintptr_t fallbackOwnedCwc = 0;

        for (int idx = 0; idx < static_cast<int>(totalCount); ++idx) {
            uintptr_t comp = 0;
            if (!SafeReadMem(compColl + 0x20 + static_cast<size_t>(idx) * 0x20, &comp, sizeof(comp)) ||
                !IsValidUserPtr(comp) || (comp & 0x7) != 0)
            {
                continue;
            }
            uintptr_t cvp = 0;
            if (!SafeReadMem(comp, &cvp, sizeof(cvp))) continue;

            const bool inEntrySlice = (entryIdx >= 0 && idx > entryIdx && idx < sliceEnd);

            // Wave 13: 飞机 (Bristol F2B / Rumpler / DH10) 与战马 (Horse) 的 StanceFilterComponentData 子树位于
            // 载具/车体根节点（[entryIdx, sliceEnd) 之外），必须全表扫描记录 StanceFilter 子树边界！
            if (cvp == imgBase + kRvaStanceFilterCompVTable) {
                uint8_t sfAct = 0;
                if (SafeReadMem(comp + kOffStanceFilterActiveFlag, &sfAct, 1)) {
                    // Wave 5.2 实机实锤 ComponentCollection 条目头 (compColl+0x10+idx*0x20):
                    // byte[2]=parentIdx, byte[3]=subTreeCount (前序子树精确涵盖 [idx+1 .. idx+subTreeCount]!)
                    uint8_t entryHdr[4]{};
                    int endIdx = idx;
                    if (SafeReadMem(compColl + 0x10 + static_cast<size_t>(idx) * 0x20, entryHdr, sizeof(entryHdr)) &&
                        entryHdr[3] > 0u)
                    {
                        endIdx = idx + static_cast<int>(entryHdr[3]);
                    }
                    if (sfScopeCount < sfScopes.size()) {
                        sfScopes[sfScopeCount++] = SfScope{ idx, endIdx, static_cast<uint8_t>(sfAct != 0 ? 1u : 0u), false };
                    }
                }
                continue;
            }

            if (IsAcceptedMountedCwcVTable(cvp, imgBase)) {
                bool matchedSliceSf = false;
                uint8_t matchedSliceSfActive = 0;
                size_t fallbackScopeIdx = sfScopeCount;
                // 优先按 ComponentCollection 精确子树边界匹配最内层 ClientStanceFilterComponent（无论是否位于 entrySlice 内）！
                for (size_t s = sfScopeCount; s > 0; --s) {
                    const auto& sc = sfScopes[s - 1];
                    if (sc.endIdx > sc.sfIdx && idx > sc.sfIdx && idx <= sc.endIdx) {
                        matchedSliceSf = true;
                        matchedSliceSfActive = sc.active;
                        break;
                    }
                }
                // 若该 StanceFilter 为扁平叶子节点 (subCount==0)，仅在 inEntrySlice 内退化为紧邻前驱单次消费，防止跨席位误匹配
                if (!matchedSliceSf && inEntrySlice) {
                    for (size_t s = sfScopeCount; s > 0; --s) {
                        const auto& sc = sfScopes[s - 1];
                        if (sc.endIdx == sc.sfIdx && !sc.consumedFallback &&
                            sc.sfIdx > entryIdx && sc.sfIdx < sliceEnd && idx > sc.sfIdx)
                        {
                            matchedSliceSf = true;
                            matchedSliceSfActive = sc.active;
                            fallbackScopeIdx = s - 1;
                            break;
                        }
                    }
                }
                uintptr_t ownerEntry = 0;
                SafeReadMem(comp + kOffCwcOwningEntry, &ownerEntry, sizeof(ownerEntry));
                const bool belongsToSeat = inEntrySlice || (ownerEntry == entry);
                if (belongsToSeat) {
                    SeatWeaponCandidate cand{};
                    if (inspectCandidateCwc(comp, matchedSliceSf, matchedSliceSfActive, cand)) {
                        if (fallbackScopeIdx < sfScopeCount) {
                            sfScopes[fallbackScopeIdx].consumedFallback = true;
                        }
                        appendUniqueSeatWeapon(cand);
                    } else if (!fallbackOwnedCwc) {
                        fallbackOwnedCwc = comp;
                    }
                } else if (!fallbackActiveCwc) {
                    uint8_t flags = 0;
                    if (SafeReadMem(comp + kOffCwcFlagsInCwc, &flags, 1) && (flags & 0x04u) != 0) {
                        fallbackActiveCwc = comp;
                    }
                }
            } else if (inEntrySlice || out.isStationary) {
                // 仅检查本席位切片（或单席固定火炮）下的阻尼旋转体，防止 Mark V 其它炮塔的 RotationBody 误污染 3/4 号纯机枪席位！
                uintptr_t compData = 0;
                if (SafeReadMem(comp + 0x10, &compData, sizeof(compData)) && IsValidUserPtr(compData)) {
                    const uintptr_t dInfo = FrostbiteTypeProbe::ResolveObjectInfoDataRva(compData);
                    if (dInfo == kInfoRvaRotationBodyData || dInfo == kInfoRvaChildRotationBodyData) {
                        uint8_t useDamp = 0;
                        float dampVal = 0.0f;
                        if (SafeReadMem(compData + kOffRotBodyUseDamping, &useDamp, 1) && useDamp != 0 &&
                            SafeReadMem(compData + kOffRotBodyDamping, &dampVal, sizeof(dampVal)) && dampVal > 0.05f)
                        {
                            out.hasDampedRotationBody = true;
                        }
                    }
                }
            }
        }

        if (seatWeaponCount > 0) {
            std::array<FrostbiteWeaponBridge::MountedSeatSlotCandidate, 8> slotCands{};
            for (size_t i = 0; i < seatWeaponCount; ++i) {
                const SeatWeaponCandidate& c = seatWeapons[i];
                FrostbiteWeaponBridge::MountedSeatSlotCandidate sc{};
                sc.cwc             = c.cwc;
                sc.hasStanceFilter = c.hasStanceFilter;
                sc.stanceActive    = (c.stanceActive != 0);
                sc.cwcActiveFlag   = c.cwcActiveFlag;
                sc.hasShootSpace   = (c.hasShootSpace && hasActiveCamPos);
                if (sc.hasShootSpace) {
                    const float dx = c.shootSpace._41 - activeCamPos.x;
                    const float dy = c.shootSpace._42 - activeCamPos.y;
                    const float dz = c.shootSpace._43 - activeCamPos.z;
                    sc.shootSpaceNearCam = (dx * dx + dy * dy + dz * dz) < 64.0f;
                }
                sc.cwcEcActive      = (c.cwcEcMarker == 0xFFFFFFFFu);
                sc.hasWeaponFiring  = (c.wf != 0);
                sc.isPassiveUtility = FrostbiteWeaponBridge::IsMountedPassiveUtilityWeaponName(c.dmgName.c_str());
                slotCands[i]        = sc;
            }
            // Wave 6: 零延迟席位状态签名刷新 + 唯一 cwcActiveFlag 优先权重 + 后台 vt[44] 存活看门狗兜底
            const size_t bestIdx = FrostbiteWeaponBridge::SelectMountedWeaponSlotZeroLatency(
                entry,
                slotCands.data(),
                seatWeaponCount,
                inOutLiveness);

            const SeatWeaponCandidate& chosen = seatWeapons[bestIdx];
            out.weaponComp                 = chosen.cwc;
            out.weaponCompData             = chosen.wcd;
            out.clientWeapon               = chosen.cw;
            out.hasShootSpace              = chosen.hasShootSpace;
            out.shootSpace                 = chosen.shootSpace;
            out.weaponCompRepl             = chosen.repl;
            out.weaponFiring               = chosen.wf;
            out.weaponFiringData           = chosen.wfd;
            out.firingFuncData             = chosen.ffd;
            out.rateOfFireRpm              = chosen.rof;
            out.magCapacity                = chosen.magCap;
            out.activeWeaponIsCannon       = chosen.isCannon;
            out.activeWeaponIsIndirectFire = chosen.isIndirectFire;
            out.activeWeaponDmgName        = chosen.dmgName;
            out.mountedHasMultipleWeapons  = (seatWeaponCount >= 2u);
            out.mountedActiveWeaponSlot    = static_cast<int32_t>(bestIdx);
            out.seatWeaponCountTotal       = static_cast<int32_t>(seatWeaponCount);
            std::array<size_t, 4> labelIndices{};
            size_t labelCount = 0;
            if (seatWeaponCount > 4u) {
                // Wave 13: 超过 4 个 CWC 时，优先把非被动功能/含 StanceFilter 的主副武器/航弹排入前 4 个 HUD 槽位标签
                for (size_t i = 0; i < seatWeaponCount && labelCount < 4u; ++i) {
                    if (!slotCands[i].isPassiveUtility || slotCands[i].hasStanceFilter) {
                        labelIndices[labelCount++] = i;
                    }
                }
                for (size_t i = 0; i < seatWeaponCount && labelCount < 4u; ++i) {
                    if (slotCands[i].isPassiveUtility && !slotCands[i].hasStanceFilter) {
                        labelIndices[labelCount++] = i;
                    }
                }
            } else {
                for (size_t i = 0; i < seatWeaponCount && labelCount < 4u; ++i) {
                    labelIndices[labelCount++] = i;
                }
            }
            out.vehicleSlotCount = static_cast<int32_t>(labelCount);
            for (size_t si = 0; si < labelCount; ++si) {
                const size_t wi = labelIndices[si];
                if (wi == bestIdx) {
                    out.mountedActiveWeaponSlot = static_cast<int32_t>(si);
                }
                FrostbiteWeaponBridge::FormatVehicleSlotLabel(
                    seatWeapons[wi].dmgName.c_str(),
                    seatWeapons[wi].isCannon,
                    out.isStationary,
                    out.vehicleSlotLabels[si]);
            }
        } else {
            if (!out.weaponComp && fallbackOwnedCwc) {
                out.weaponComp = fallbackOwnedCwc;
            }
            // 仅单席固定武器允许回退至任意活跃 CWC，防止无武装运输驾驶位 (D1) 或步兵乘员位 (W4) 误抓同车其他炮手席位的武器！
            if (!out.weaponComp && out.isStationary && fallbackActiveCwc) {
                out.weaponComp = fallbackActiveCwc;
            }
        }
    }

    // 汇总人类可进入席位掩码 (确保当前玩家所在席位一定置位) 与真实载具车体血量
    if (out.entryOrderNumber >= 0 && out.entryOrderNumber < 8) {
        scannedHumanMask |= static_cast<uint8_t>(1u << out.entryOrderNumber);
    }
    out.humanEnterableSeatMask  = (scannedHumanMask != 0u) ? scannedHumanMask : 0x01u;
    out.humanEnterableSeatCount = FrostbiteWeaponBridge::CountHumanEnterableSeats(out.humanEnterableSeatMask);
    out.hasVehicleHealth = ReadVehicleHullHealth(
        out.vehicleEntity,
        out.vehicleData,
        out.vehicleHealthComp,
        imgBase,
        out.vehicleHealth,
        out.vehicleMaxHealth);

    if (out.weaponComp && seatWeaponCount == 0) {
        uintptr_t wcd = 0;
        if (SafeReadMem(out.weaponComp + kOffCwcDataInCwc, &wcd, sizeof(wcd))) {
            const uintptr_t wcdCloneAddr = reinterpret_cast<uintptr_t>(&g_mountedWcdClone.bytes[0]);
            wcd = FrostbiteWeaponBridge::UnwrapClonedDataPtr(
                wcd,
                wcdCloneAddr,
                g_mountedWcdOrigPtr.load(std::memory_order_acquire));
        }
        if (IsValidUserPtr(wcd) && wcd != reinterpret_cast<uintptr_t>(&g_mountedWcdClone.bytes[0])) {
            out.weaponCompData = wcd;
            uintptr_t dmgStrPtr = 0;
            if (SafeReadMem(wcd + kOffWcdDamageGiverName, &dmgStrPtr, sizeof(dmgStrPtr))) {
                ReadSafeAsciiCString(dmgStrPtr, out.activeWeaponDmgName, 48);
            }
            uintptr_t wfd = 0;
            if (SafeReadMem(wcd + kOffWcdWeaponFiringData, &wfd, sizeof(wfd)) && IsValidUserPtr(wfd)) {
                out.weaponFiringData = wfd;
            }
            uintptr_t customWepType = 0;
            if (SafeReadMem(wcd + kOffWcdCustomWeaponType, &customWepType, sizeof(customWepType)) &&
                IsValidUserPtr(customWepType) &&
                FrostbiteTypeProbe::ResolveObjectInfoDataRva(customWepType) == kInfoRvaIndirectFireWeaponData)
            {
                out.activeWeaponIsIndirectFire = true;
            }
        }

        uintptr_t cw = 0;
        bool cwIsIndirect = false;
        if (SafeReadMem(out.weaponComp + kOffCwcClientWeapon, &cw, sizeof(cw)) &&
            IsClientWeaponOrIndirectObject(cw, imgBase, &cwIsIndirect))
        {
            out.clientWeapon = cw;
            if (cwIsIndirect) {
                out.activeWeaponIsIndirectFire = true;
            }
            DirectX::XMFLOAT4X4 ss{};
            if (SafeReadMem(cw + kOffShootSpaceInClientWeapon, &ss, sizeof(ss)) && IsOrthonormal3x3(ss)) {
                out.shootSpace = ss;
                out.hasShootSpace = true;
            }
        }

        uintptr_t repl = 0;
        if (SafeReadMem(out.weaponComp + kOffCwcReplication, &repl, sizeof(repl)) && IsValidUserPtr(repl)) {
            out.weaponCompRepl = repl;
            uintptr_t wf = 0, wfVp = 0;
            if (SafeReadMem(repl + kOffWeaponFiringInCwcRepl, &wf, sizeof(wf)) && IsValidUserPtr(wf) &&
                SafeReadMem(wf, &wfVp, sizeof(wfVp)) && wfVp == imgBase + kRvaWeaponFiringVTable)
            {
                out.weaponFiring = wf;
                if (!out.weaponFiringData) {
                    uintptr_t wfd2 = 0;
                    if (SafeReadMem(wf + kOffWfdInWeaponFiring, &wfd2, sizeof(wfd2)) && IsValidUserPtr(wfd2)) {
                        out.weaponFiringData = wfd2;
                    }
                }
            }
        }

        if (out.weaponFiringData) {
            uintptr_t ffd = 0;
            if (SafeReadMem(out.weaponFiringData + kOffWfdPrimaryFire, &ffd, sizeof(ffd)) && IsValidUserPtr(ffd)) {
                out.firingFuncData = ffd;
                float rof = 0.0f;
                int32_t magCap = -1;
                if (SafeReadMem(ffd + kOffFfdFireLogicRateOfFire, &rof, sizeof(rof)) && std::isfinite(rof) && rof > 0.0f && rof < 5000.0f) {
                    out.rateOfFireRpm = rof;
                }
                if (SafeReadMem(ffd + kOffFfdAmmoMagCapacity, &magCap, sizeof(magCap))) {
                    out.magCapacity = magCap;
                }
            }
        }
        out.seatWeaponCountTotal = 1;
        out.vehicleSlotCount = 1;
        out.activeWeaponIsCannon = FrostbiteWeaponBridge::ClassifyMountedSeatWeaponIsCannon(
            out.activeWeaponDmgName.c_str(), out.rateOfFireRpm, out.magCapacity);
        FrostbiteWeaponBridge::FormatVehicleSlotLabel(
            out.activeWeaponDmgName.c_str(),
            out.activeWeaponIsCannon,
            out.isStationary,
            out.vehicleSlotLabels[0]);
    }

    if (!out.activeWeaponIsIndirectFire &&
        FrostbiteWeaponBridge::IsIndirectArtilleryMetadata(
            out.vehTypeStr.c_str(),
            out.vehNameSid.c_str(),
            out.activeWeaponDmgName.c_str(),
            out.entryOrderNumber))
    {
        const bool isMultiRoleHull =
            ContainsCaseInsensitive(out.vehTypeStr, "markv") ||
            ContainsCaseInsensitive(out.vehTypeStr, "piercearrow");
        if (!isMultiRoleHull ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "mortar") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "indirect"))
        {
            out.activeWeaponIsIndirectFire = true;
        }
    }

    out.seatHasHowitzerWeapon = seatHasHowitzer ||
        ContainsCaseInsensitive(out.activeWeaponDmgName, "howitzer") ||
        ContainsCaseInsensitive(out.activeWeaponDmgName, "75mm");
    out.activeCamIsAnimated1p = IsAnimatedSoldierCameraObject(activeCam, imgBase);
    out.hasVisible1pGunAndHands = out.activeCamIsAnimated1p && out.show1pSoldierInEntry;
    out.isWarPigeon3P = FrostbiteWeaponBridge::IsWarPigeonVehicle(
        out.vehTypeStr.c_str(),
        out.vehNameSid.c_str());
    out.isFixedWingAircraft = FrostbiteWeaponBridge::IsFixedWingAircraftVehicle(
        out.vehCategory.c_str(),
        out.vehTypeStr.c_str(),
        out.vehNameSid.c_str(),
        out.inputConceptName.c_str());
    // Wave 17: 固定翼飞机航弹 (10Kg/50KG Bomb) 在寒霜 EBX 中携带 IndirectFireWeaponData，严禁误标为曲射迫击炮！
    if (out.isFixedWingAircraft) {
        out.activeWeaponIsIndirectFire = false;
    }

    const bool nameHeavy = DoesVehicleMetadataIndicateHeavyCannon(out.vehTypeStr, out.vehNameSid);
    // Wave 13: 轰炸机/固定阵地敞开式 20mm 贝克尔机炮 (hasVisible1pGunAndHands==true && !hasDampedRotationBody)
    // 不应被 seatHasAnyCannon 强行拉入阻尼炮塔，仅当无 1P 可见握持双手或非固定主驾炮位时强制阻尼！
    const bool cannonForcesDamped =
        seatHasAnyCannon && (!out.hasVisible1pGunAndHands || (out.entryOrderNumber == 0 && !out.isStationary));
    const bool rawDamped = cannonForcesDamped || out.activeWeaponIsIndirectFire ||
        FrostbiteWeaponBridge::ClassifyMountedWeaponDamped(
            out.hasDampedRotationBody, out.rateOfFireRpm, out.magCapacity, nameHeavy);

    out.seatArchetype = FrostbiteWeaponBridge::ClassifyVehicleSeatArchetype(
        out.vehCategory.c_str(),
        out.vehTypeStr.c_str(),
        out.vehNameSid.c_str(),
        out.isHeavyStationary,
        out.entryOrderNumber,
        out.inputConceptName.c_str(),
        out.seatWeaponCountTotal,
        rawDamped,
        out.activeWeaponIsIndirectFire,
        out.maxPlayersInVehicle,
        out.hasVisible1pGunAndHands);

    if (out.seatArchetype == VehicleSeatArchetype::W2_DampedTurret ||
        out.seatArchetype == VehicleSeatArchetype::D2_CombatDriver ||
        out.seatArchetype == VehicleSeatArchetype::D3_HoverAirshipPilot ||
        out.seatArchetype == VehicleSeatArchetype::D4_FixedWingPilot ||
        out.seatArchetype == VehicleSeatArchetype::W3_IndirectArtillery)
    {
        out.isDamped = true;
    } else if (out.seatArchetype == VehicleSeatArchetype::D1_TransportDriver ||
               out.seatArchetype == VehicleSeatArchetype::W4_InfantryPassenger ||
               out.seatArchetype == VehicleSeatArchetype::D5_CavalryRider)
    {
        out.isDamped = false;
    } else {
        out.isDamped = rawDamped;
    }

    out.isFull360RotatingTurret = FrostbiteWeaponBridge::IsFull360RotatingTurretSeat(
        out.seatArchetype,
        out.vehTypeStr.c_str(),
        out.vehNameSid.c_str(),
        out.entryOrderNumber,
        out.mountedActiveWeaponSlot,
        out.activeWeaponDmgName.c_str(),
        out.activeWeaponIsCannon,
        out.activeWeaponIsIndirectFire,
        out.isStationary,
        out.seatHasHowitzerWeapon,
        out.isFixedWingAircraft,
        out.isWarPigeon3P);

    if (out.seatArchetype == VehicleSeatArchetype::D3_HoverAirshipPilot) {
        const bool isNonBombUtility =
            ContainsCaseInsensitive(out.activeWeaponDmgName, "callin") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "barrage") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "binoc") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "camera") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "spot") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "mine") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "repair");
        out.airshipBombSlotActive =
            ContainsCaseInsensitive(out.activeWeaponDmgName, "bomb") ||
            (!isNonBombUtility && (ContainsCaseInsensitive(out.vehTypeStr, "zeppelin") || out.mountedActiveWeaponSlot == 0));
    }

    if (out.seatArchetype == VehicleSeatArchetype::D4_FixedWingPilot && !out.isWarPigeon3P) {
        out.aircraftBombSlotActive = FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon(
            out.activeWeaponDmgName.c_str());
    }

    if (out.seatArchetype == VehicleSeatArchetype::D5_CavalryRider) {
        bool hasLance = ContainsCaseInsensitive(out.activeWeaponDmgName, "lance");
        for (size_t i = 0; i < seatWeaponCount; ++i) {
            if (ContainsCaseInsensitive(seatWeapons[i].dmgName, "lance")) {
                hasLance = true;
                break;
            }
        }
        out.cavalryHasLance = hasLance;
        out.vehicleSlotCount = 4;
        out.mountedHasMultipleWeapons = true;
        auto copySlotLbl = [](char dst[12], const char* src) noexcept {
            size_t k = 0;
            for (; k < 11 && src[k] != '\0'; ++k) {
                dst[k] = src[k];
            }
            dst[k] = '\0';
        };
        copySlotLbl(out.vehicleSlotLabels[0], "RIFLE");
        copySlotLbl(out.vehicleSlotLabels[1], hasLance ? "LANCE" : "SABER");
        copySlotLbl(out.vehicleSlotLabels[2], "MED");
        copySlotLbl(out.vehicleSlotLabels[3], "AMMO");

        if (ContainsCaseInsensitive(out.activeWeaponDmgName, "winchester") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "rifle") ||
            ContainsCaseInsensitive(out.activeWeaponDmgName, "1895"))
        {
            out.mountedActiveWeaponSlot = 0;
        } else if (FrostbiteWeaponBridge::IsCavalryMeleeWeaponName(out.activeWeaponDmgName.c_str())) {
            out.mountedActiveWeaponSlot = 1;
        } else if (ContainsCaseInsensitive(out.activeWeaponDmgName, "bandage") ||
                   ContainsCaseInsensitive(out.activeWeaponDmgName, "med") ||
                   ContainsCaseInsensitive(out.activeWeaponDmgName, "health"))
        {
            out.mountedActiveWeaponSlot = 2;
        } else if (ContainsCaseInsensitive(out.activeWeaponDmgName, "ammo") ||
                   ContainsCaseInsensitive(out.activeWeaponDmgName, "pouch") ||
                   ContainsCaseInsensitive(out.activeWeaponDmgName, "supply"))
        {
            out.mountedActiveWeaponSlot = 3;
        } else {
            out.mountedActiveWeaponSlot = std::clamp(out.mountedActiveWeaponSlot, 0, 3);
        }
        out.inCavalryMeleeWeapon = FrostbiteWeaponBridge::IsCavalryMeleeWeaponName(
            out.activeWeaponDmgName.c_str());
        out.inCavalryLanceWeapon = out.inCavalryMeleeWeapon &&
            ContainsCaseInsensitive(out.activeWeaponDmgName, "lance");
        out.inCavalryRifleWeapon = (out.mountedActiveWeaponSlot == 0 && !out.inCavalryMeleeWeapon) ||
            (!out.inCavalryMeleeWeapon &&
             (ContainsCaseInsensitive(out.activeWeaponDmgName, "winchester") ||
              ContainsCaseInsensitive(out.activeWeaponDmgName, "rifle") ||
              ContainsCaseInsensitive(out.activeWeaponDmgName, "1895")));
    }

    out.isGunnerSeat =
        (out.seatArchetype == VehicleSeatArchetype::W1_OpenPintle ||
         out.seatArchetype == VehicleSeatArchetype::W2_DampedTurret ||
         out.seatArchetype == VehicleSeatArchetype::W3_IndirectArtillery ||
         out.seatArchetype == VehicleSeatArchetype::D1_TransportDriver ||
         out.seatArchetype == VehicleSeatArchetype::D2_CombatDriver ||
         out.seatArchetype == VehicleSeatArchetype::D3_HoverAirshipPilot ||
         out.seatArchetype == VehicleSeatArchetype::D4_FixedWingPilot ||
         out.seatArchetype == VehicleSeatArchetype::D5_CavalryRider);

    // 射界范围：默认三脚架固定机枪 ±60° 水平 / [-25°, +45°] 俯仰；360° 防空炮/球形炮塔、空中环架机枪与战马骑兵全向放开至 ±180°
    if (out.isFixedWingAircraft && !out.isWarPigeon3P &&
        out.seatArchetype == VehicleSeatArchetype::W1_OpenPintle)
    {
        out.minYawRad   = -DirectX::XM_PI;
        out.maxYawRad   =  DirectX::XM_PI;
        out.minPitchRad = -1.2217f; // -70 deg
        out.maxPitchRad =  1.3963f; // +80 deg
        out.wrapYaw360  = true;
    } else if (out.seatArchetype == VehicleSeatArchetype::D5_CavalryRider) {
        out.minYawRad   = -DirectX::XM_PI;
        out.maxYawRad   =  DirectX::XM_PI;
        out.minPitchRad = -0.96f;
        out.maxPitchRad =  1.05f;
        out.wrapYaw360  = true;
    } else if ((out.seatArchetype == VehicleSeatArchetype::W1_OpenPintle && out.isFull360RotatingTurret) ||
               ContainsCaseInsensitive(out.vehTypeStr, "aa_") ||
               ContainsCaseInsensitive(out.vehTypeStr, "flak") ||
               ContainsCaseInsensitive(out.vehTypeStr, "qf1") ||
               ContainsCaseInsensitive(out.vehTypeStr, "turret"))
    {
        out.minYawRad = -DirectX::XM_PI;
        out.maxYawRad =  DirectX::XM_PI;
        out.minPitchRad = -0.5236f; // -30 deg (further clamped by aimingSimData if narrower)
        out.maxPitchRad =  1.4835f; // +85 deg (further clamped by aimingSimData if narrower)
        out.wrapYaw360 = true;
    }
    if (out.aimingSimData) {
        float minPDeg = -85.0f, maxPDeg = 85.0f;
        if (SafeReadMem(out.aimingSimData + kOffAimStandMinPitch, &minPDeg, sizeof(minPDeg)) &&
            SafeReadMem(out.aimingSimData + kOffAimStandMaxPitch, &maxPDeg, sizeof(maxPDeg)) &&
            std::isfinite(minPDeg) && std::isfinite(maxPDeg) && minPDeg < maxPDeg)
        {
            const float minPRad = minPDeg * (DirectX::XM_PI / 180.0f);
            const float maxPRad = maxPDeg * (DirectX::XM_PI / 180.0f);
            out.minPitchRad = (std::max)(out.minPitchRad, minPRad);
            out.maxPitchRad = (std::min)(out.maxPitchRad, maxPRad);
        }
    }

    return true;
}

void WriteMountedAimSimYawPitch(uintptr_t aimingSimPtr, uintptr_t imgBase, float localYawRad, float localPitchRad) noexcept {
    if (!aimingSimPtr || !imgBase) return;
    uintptr_t simVp = 0;
    if (!SafeReadMem(aimingSimPtr, &simVp, sizeof(simVp)) || simVp != imgBase + kRvaSoldierAimingSimVTable) {
        return;
    }
    if (!std::isfinite(localYawRad) || !std::isfinite(localPitchRad)) return;
    SafeWriteFloat(aimingSimPtr + kOffYawInAimSim, localYawRad);
    SafeWriteFloat(aimingSimPtr + kOffPitchInAimSim, localPitchRad);
}

// =============================================================================
// Shadow VTable #5 (Wave 4): ClientWeaponComponent::vt[44] (+0x160, RVA +0x1B02080)
//   运行于拥有 Havok TLS 的仿真线程 TID_Sim：
//   1) 对无阻尼快枪 (!isDamped)：在原版 vt[44] 调用 CWC_helper1 (+0x1B0BA90) 与发弹前，
//      临时改写 WeaponComponentData::Shootspace (+0x90) & OverrideShootspace (+0x15D)=1 并同步
//      ClientSoldierAimingSimulation (m_yaw/m_pitch)，调用后即刻还原 .ebx 数据，并复写 ClientWeapon::m_shootSpace；
//   2) 对阻尼重炮 (isDamped)：保留原生炮塔阻尼物理与 BorderInputNode ConceptYaw/Pitch 驱动，绝不瞬移炮管；
//   3) 同步执行 500m TID_Sim 枪管物理射线检测，为 3D 深度准星提供实时落点！
// =============================================================================
uintptr_t __fastcall Hooked_MountedCwc_Update(void* thisPtr, void* arg1, void* arg2) {
    using PFN_CwcUpdate = uintptr_t(__fastcall*)(void*, void*, void*);
    const uintptr_t origVa = g_origCwcUpdate.load(std::memory_order_acquire);
    if (origVa == 0) {
        return 0;
    }
    auto origFn = reinterpret_cast<PFN_CwcUpdate>(origVa);

    static thread_local bool t_inCwcHook = false;
    if (t_inCwcHook) {
        return origFn(thisPtr, arg1, arg2);
    }

    const uintptr_t self = reinterpret_cast<uintptr_t>(thisPtr);
    SimMountedWeaponSnapshot snap{};
    const bool activeForThisCwc =
        (self != 0) &&
        (self == g_cwcShadowTarget.load(std::memory_order_acquire)) &&
        TryReadSimMountedWeapon(snap) &&
        snap.active &&
        (snap.weaponCompPtr == self);

    if (!activeForThisCwc) {
        return origFn(thisPtr, arg1, arg2);
    }

    t_inCwcHook = true;
    g_mountedCwcHookTicks.fetch_add(1, std::memory_order_relaxed);
    const uintptr_t imgBase = g_cachedImgBase;

    // Wave 4.1: 当 IMouse Shadow VTable #6 已活跃驱动 Client+Server 真实炮塔旋转时，
    // 绝不再覆写 WeaponComponentData::Shootspace / ClientWeapon::m_shootSpace，让真实机械旋转后的枪管作为唯一真相源！
    const bool imouseServoActive =
        g_imouseShadowInstalled.load(std::memory_order_acquire) &&
        (g_mountedMouseHookTicks.load(std::memory_order_relaxed) > 0);

    // Wave 14 (Bug 3): 同样采用私有 16B 对齐 WCD (0x170) 克隆 + 作用域原子 CAS 切换 self+0x10，绝不原地写共享 WeaponComponentData！
    ScopedDataPtrSwapGuard wcdSwapGuard{};
    if (!imouseServoActive && !snap.isDamped && snap.hasTargetPose) {
        if (snap.aimingSimPtr && imgBase) {
            WriteMountedAimSimYawPitch(snap.aimingSimPtr, imgBase, snap.targetSimYawRad, snap.targetSimPitchRad);
        }
        if (snap.weaponCompDataPtr != 0) {
            const uintptr_t cloneAddr = reinterpret_cast<uintptr_t>(&g_mountedWcdClone.bytes[0]);
            uintptr_t curWcd = 0;
            if (SafeReadMem(self + kOffCwcDataInCwc, &curWcd, sizeof(curWcd)) &&
                curWcd != 0 &&
                curWcd != cloneAddr &&
                curWcd == snap.weaponCompDataPtr)
            {
                WcdCloneStorage origWcdSnapshot{};
                if (SafeReadMem(curWcd, origWcdSnapshot.bytes, sizeof(origWcdSnapshot.bytes)) &&
                    FrostbiteWeaponBridge::PatchWcdCloneForOverrideShootspace(
                        origWcdSnapshot.bytes,
                        g_mountedWcdClone.bytes,
                        sizeof(g_mountedWcdClone.bytes),
                        snap.fbShootSpaceMat))
                {
                    g_mountedWcdOrigPtr.store(curWcd, std::memory_order_release);
                    wcdSwapGuard.Engage(self + kOffCwcDataInCwc, curWcd, cloneAddr);
                }
            }
        }
    }

    // 2. 执行原版 ClientWeaponComponent::vt[44] (CWC_helper1 -> ClientWeapon::m_shootSpace -> Replication::vt[1] 发弹)
    const uintptr_t ret = origFn(thisPtr, arg1, arg2);

    // 3. 即刻原子 CAS 还原 self+0x10 -> curWcd（零共享 .ebx 污染）
    wcdSwapGuard.RestoreNow();

    // 4. 仅在 IMouse 伺服尚未接管的极早期帧作为降级巩固；伺服接管后直接读取真实旋转后的 m_shootSpace！
    DirectX::XMFLOAT3 liveRayOrigin = snap.muzzleOriginF;
    DirectX::XMFLOAT3 liveRayDir    = snap.muzzleDirF;
    if (snap.clientWeaponPtr && imgBase) {
        DirectX::XMFLOAT4X4 curShoot{};
        if (IsClientWeaponOrIndirectObject(snap.clientWeaponPtr, imgBase) &&
            SafeReadMem(snap.clientWeaponPtr + kOffShootSpaceInClientWeapon, &curShoot, sizeof(curShoot)) &&
            IsOrthonormalLinearTransformNear(curShoot, snap.hmdPosF, 8.0f))
        {
            if (!imouseServoActive && !snap.isDamped && snap.hasTargetPose) {
                WriteLinearTransformSafe(snap.clientWeaponPtr + kOffShootSpaceInClientWeapon, snap.fbShootSpaceMat);
            } else {
                liveRayOrigin = DirectX::XMFLOAT3(curShoot._41, curShoot._42, curShoot._43);
                const float dl = std::sqrt(curShoot._31 * curShoot._31 + curShoot._32 * curShoot._32 + curShoot._33 * curShoot._33);
                if (dl > 1e-4f) {
                    liveRayDir = DirectX::XMFLOAT3(curShoot._31 / dl, curShoot._32 / dl, curShoot._33 / dl);
                }
            }
        }
    }

    // 5. 在 TID_Sim 上沿真实机械旋转+原生射界钳位后的炮管执行 500m 物理射线检测
    // Wave 5.2: 阻尼重炮/坦克炮塔在 IKeyboard 影子虚表就绪时由 Hooked_IKeyboard_PreFrameUpdate 独占射线写入，
    // 彻底杜绝炮管 m_shootSpace 与观察孔相机双源并发写 g_simRayResData 导致的双准星闪烁！
    if (!(snap.isDamped && g_ikbShadowInstalled.load(std::memory_order_acquire))) {
        RunMountedRaycastOnSimThread(snap, imgBase, &liveRayOrigin, &liveRayDir);
    }

    t_inCwcHook = false;
    return ret;
}

void EnsureMountedCwcShadowVTable(uintptr_t imgBase, uintptr_t cwcPtr) {
    if (!cwcPtr) return;
    EnsureShadowVTableInstalled(
        imgBase,
        cwcPtr,
        kRvaClientWeaponCompVTable,
        kSlotMountedCwcUpdate,
        reinterpret_cast<uintptr_t>(&Hooked_MountedCwc_Update),
        g_cwcShadowStorage,
        g_cwcShadowInstalled,
        g_cwcShadowTarget,
        g_origCwcUpdate,
        "ClientWeaponComponent::vt[44]_MountedUpdate");
}

void UninstallMountedCwcShadowVTable() {
    ClearSimMountedWeapon();
    EnsureImageBoundsCached();
    if (!g_cachedImgBase) return;
    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    UninstallShadowVTableLocked(
        g_cachedImgBase + kRvaClientWeaponCompVTable,
        g_cwcShadowStorage,
        g_cwcShadowInstalled,
        g_cwcShadowTarget,
        "ClientWeaponComponent::vt[44]_MountedUpdate");
}

void UninstallInfantryShadowVTables(bool keepAnt1Sub50 = false) {
    g_vr1pFovOverrideActive.store(false, std::memory_order_release);
    g_swcActiveInstanceTicks.store(0, std::memory_order_relaxed);
    ClearSimWeaponPose();
    ResetAimAssistCalibration();
    EnsureImageBoundsCached();
    if (!g_cachedImgBase) return;

    std::lock_guard<std::mutex> lock(g_shadowVTableMutex);
    UninstallShadowVTableLocked(
        g_cachedImgBase + kRvaClientSoldierEntityVTable,
        g_solShadowStorage,
        g_solShadowInstalled,
        g_solShadowTarget,
        "ClientSoldierEntity::vt[119]_Get1pFov");
    UninstallShadowVTableLocked(
        g_cachedImgBase + kRvaSoldierWeaponsCompVTable,
        g_swcShadowStorage,
        g_swcShadowInstalled,
        g_swcShadowTarget,
        "ClientSoldierWeaponsComponent::vt[44]_Update");
    if (!keepAnt1Sub50) {
        UninstallShadowVTableLocked(
            g_cachedImgBase + kRvaAnt1Sub50VTable,
            g_ant1Sub50ShadowStorage,
            g_ant1Sub50ShadowInstalled,
            g_ant1Sub50ShadowTarget,
            "ClientAntAnimatableEntity+0x50::vt[4]_GetChunkOrigin");
    }
}

void UninstallAllShadowVTables() {
    UninstallInfantryShadowVTables(false);
    UninstallMountedCwcShadowVTable();
    UninstallAnt3Sub50ShadowVTable();
}

// Wave 4 / 4.2 / 4.3 跨帧平滑、双铲形握把锁存、纯车体机枪座位偏航偏置与走离隐藏迟滞状态
DirectX::XMFLOAT3 g_mountedSmoothedFwd{ 0.0f, 0.0f, -1.0f };
bool              g_hasMountedSmoothedFwd = false;
uintptr_t         g_lastMountedEntryPtr = 0;
bool              g_spadeGripHasLatchedBarYaw = false;
float             g_spadeGripLatchedBarYawRad = 0.0f;
bool              g_mountedArmsWalkedAway = false;
bool              g_hasMountedSeatHullYawOffset = false;
float             g_mountedSeatHullYawOffsetRad = 0.0f;
uintptr_t         g_mountedSeatHullOffsetEntry = 0;

// Wave 5: 三脚架杠杆瞄准离合态、载具保底准星距、胸口投雷视线锁窗、步兵临界阻尼后坐力弹簧
DirectX::XMFLOAT3 g_tripodParkedAimDir{ 0.0f, 0.0f, -1.0f };
bool              g_tripodHasParkedAimDir = false;
DirectX::XMFLOAT3 g_tripodVirtualPivot{ 0.0f, 0.0f, 0.0f };
uint8_t           g_tripodPrevGripMask = 0;
uint64_t          g_tripodPrevRecenterEpoch = 0;
float             g_lastMountedRayDist = 60.0f;
uint64_t          g_prevMountedCwcTicks = 0;
// Wave 6: 零延迟坦克切弹种席位状态签名 + 仿真心跳驱动 vt[44] 存活看门狗状态
FrostbiteWeaponBridge::MountedSeatLivenessState g_mountedSeatLiveness{};
// Wave 11: 支援兵迫击炮第一人称跪姿锚点与空中炮弹跟随眨眼黑场过渡状态机
FrostbiteWeaponBridge::MortarRuntimeState       g_mortarRuntime{};
// Wave 13: D1-D4 自动 1P 切回冷却、D4 驾驶舱局部眼位缓存、W1 席位转向增量与 D5 骑兵 1P 马鞍防颠簸滤波状态
float             g_auto1pCameraToggleCooldownSec = 0.0f;
uintptr_t         g_cavalrySaddleEntryPtr = 0;
float             g_cavalrySmoothedSaddleY = 0.0f;
FrostbiteWeaponBridge::CavalryHeadLocalFilterState g_cavalryHeadFilter{};
uintptr_t         g_d4CockpitEntryPtr = 0;
bool              g_hasD4CockpitLocalOffset = false;
DirectX::XMFLOAT3 g_d4CockpitLocalOffset{ 0.0f, 0.79f, 0.68f };
float             g_prevW1RigSnapTurnYaw = 0.0f;
float             g_grenadeHmdAimTimerSec = 0.0f;

struct InfantryRecoilSpringState {
    uintptr_t weaponPtr = 0;
    float pitchRad = 0.0f;
    float pitchVel = 0.0f;
    float yawRad = 0.0f;
    float yawVel = 0.0f;
    float kickBackMeters = 0.0f;
    float kickBackVel = 0.0f;
    uint32_t shotCounter = 0;
};
InfantryRecoilSpringState g_infantryRecoil{};

// Wave 11.1: 全兵种运行时武器变体光学缓存（以 (activeWeapon, soldierWeaponData) 为键，切枪或每 60 Tick 轻量刷新）：
//   1) 读取 SoldierWeaponData + 0x01D0 (SoldierWeaponBlueprint*) -> +0x0010 Asset::Name 作为基础蓝图名兜底；
//   2) 扫描 activeWeapon [0x0038..0x4AE0)、clientWeapon [0x0010..0x0600) 与 aimingSim [0x0008..0x0280) 内的 8B 对齐指针与修饰器向量：
//      捕获已装备变体 SoldierWeaponUnlockAsset (_Sniper / _Marksman / _Optical / _Infantry / _Telescopic / _Suppressive / TrenchPeriscope / FlareGun)、
//      WeaponOwnerModifier、WeaponAimingSimulationModifier、WeaponZoomLevelModifier (SightType / RenderFov / FieldOfView / FadeToBlack / UseWeaponMeshZoom1p)
//      以及最高优先级玩家自定义倍率滑条 WeaponZoomModifier::ZoomRenderFov (2.5x..10.0x)！
struct CachedRuntimeWeaponOptics {
    uintptr_t activeWeaponPtr = 0;
    uintptr_t soldierWeaponDataPtr = 0;
    uint32_t  lastRefreshTick = 0;
    bool      valid = false;

    std::string blueprintName;
    std::string unlockAssetName;
    bool        hasOwnerUnlockName = false;

    uintptr_t modAimingSimData = 0;

    bool    hasCustomZoomRenderFov = false;
    float   customZoomRenderFovDeg = 0.0f;

    bool    hasModZoomLevel = false;
    int32_t modZoomLevelBestIdx = -1;
    bool    hasModSightType = false;
    int32_t modSightType = 0;
    bool    hasModWepRenderFov = false;
    float   modWepRenderFovDeg = 0.0f;
    bool    hasModZoomFieldOfView = false;
    float   modZoomFieldOfViewDeg = 0.0f;
    bool    hasModZoomFlags = false;
    bool    modFadeToBlack = false;
    bool    modUseWeaponMeshZoom1p = true;

    bool    hasAimSimWepZoomData = false;
    int32_t aimSimSightType = 0;
    bool    hasAimSimWepRenderFov = false;
    float   aimSimWepRenderFovDeg = 0.0f;
    bool    hasAimSimZoomFieldOfView = false;
    float   aimSimZoomFieldOfViewDeg = 0.0f;
};
CachedRuntimeWeaponOptics g_cachedWeaponOptics{};

const CachedRuntimeWeaponOptics& RefreshRuntimeWeaponOpticsCache(
    const LiveSoldierPointers& ptrs,
    uint32_t tickCounter)
{
    if (ptrs.activeWeapon == 0 && ptrs.soldierWeaponData == 0) {
        g_cachedWeaponOptics = CachedRuntimeWeaponOptics{};
        return g_cachedWeaponOptics;
    }
    if (g_cachedWeaponOptics.valid &&
        g_cachedWeaponOptics.activeWeaponPtr == ptrs.activeWeapon &&
        g_cachedWeaponOptics.soldierWeaponDataPtr == ptrs.soldierWeaponData &&
        (tickCounter - g_cachedWeaponOptics.lastRefreshTick) < 60u)
    {
        return g_cachedWeaponOptics;
    }

    CachedRuntimeWeaponOptics next{};
    next.activeWeaponPtr = ptrs.activeWeapon;
    next.soldierWeaponDataPtr = ptrs.soldierWeaponData;
    next.lastRefreshTick = tickCounter;
    next.valid = true;

    auto readAssetNameField = [](uintptr_t assetObj, std::string& outStr) -> bool {
        uintptr_t pName = 0;
        if (!SafeReadMem(assetObj + kOffAssetName, &pName, sizeof(pName)) || !IsValidUserPtr(pName)) {
            return false;
        }
        return ReadSafeAsciiCString(pName, outStr, 96);
    };

    if (ptrs.soldierWeaponData) {
        uintptr_t bpPtr = 0;
        if (SafeReadMem(ptrs.soldierWeaponData + kOffSwdWeaponBlueprint, &bpPtr, sizeof(bpPtr)) &&
            IsValidUserPtr(bpPtr) && (bpPtr & 0x7) == 0 &&
            FrostbiteTypeProbe::ResolveObjectInfoDataRva(bpPtr) == kInfoRvaSoldierWeaponBlueprint)
        {
            readAssetNameField(bpPtr, next.blueprintName);
        }
    }

    struct Guid16Pod {
        uint64_t lo = 0;
        uint64_t hi = 0;
        constexpr bool IsNonZero() const noexcept { return (lo != 0u) || (hi != 0u); }
        constexpr bool Equals(const Guid16Pod& o) const noexcept { return lo == o.lo && hi == o.hi; }
    };

    constexpr size_t kMaxActiveUnlockPtrs  = 24;
    constexpr size_t kMaxActiveUnlockGuids = 64;
    uintptr_t activeUnlockPtrs[kMaxActiveUnlockPtrs]{};
    size_t    activeUnlockCount = 0;
    Guid16Pod activeUnlockGuids[kMaxActiveUnlockGuids]{};
    size_t    activeUnlockGuidCount = 0;

    auto recordCandidateGuid = [&](const Guid16Pod& g) noexcept {
        if (!g.IsNonZero()) return;
        // 过滤非 GUID 的全同/小整数伪数据（真实 128-bit Frostbite GUID 高低 64 位均非零且非指针小范围）
        if (g.lo < 0x10000ULL || g.hi < 0x10000ULL) return;
        for (size_t i = 0; i < activeUnlockGuidCount; ++i) {
            if (activeUnlockGuids[i].Equals(g)) return;
        }
        if (activeUnlockGuidCount < kMaxActiveUnlockGuids) {
            activeUnlockGuids[activeUnlockGuidCount++] = g;
        }
    };

    auto recordActiveUnlockAsset = [&](uintptr_t unlockPtr) noexcept {
        if (!IsValidUserPtr(unlockPtr) || (unlockPtr & 0x7) != 0) return;
        for (size_t i = 0; i < activeUnlockCount; ++i) {
            if (activeUnlockPtrs[i] == unlockPtr) return;
        }
        if (activeUnlockCount < kMaxActiveUnlockPtrs) {
            activeUnlockPtrs[activeUnlockCount++] = unlockPtr;
        }

        // (1) Frostbite 3 DataContainer 导出实例负偏移 -0x10 InstanceGuid
        Guid16Pod negGuid{};
        if (unlockPtr > 0x10010ULL && SafeReadMem(unlockPtr - 0x10, &negGuid, sizeof(negGuid))) {
            recordCandidateGuid(negGuid);
        }

        // (2) DatabasePartition (+0x08) 主实例/文件 GUID 槽位
        uintptr_t partPtr = 0;
        if (SafeReadMem(unlockPtr + 0x08, &partPtr, sizeof(partPtr)) && IsValidUserPtr(partPtr) && (partPtr & 0x7) == 0) {
            for (size_t pOff = 0x08; pOff <= 0x30; pOff += 0x08) {
                Guid16Pod pg{};
                if (SafeReadMem(partPtr + pOff, &pg, sizeof(pg))) {
                    recordCandidateGuid(pg);
                }
            }
        }

        // (3) SoldierWeaponUnlockAsset::UnlockToBlueprintBundle (+0x0108, stride 80B, +0x00 = UnlockAssetGuid)
        uintptr_t utbArr = 0;
        uint32_t  utbCnt = 0;
        if (SafeReadMem(unlockPtr + kOffSwUnlockToBlueprintArr, &utbArr, sizeof(utbArr)) &&
            IsValidUserPtr(utbArr) &&
            SafeReadMem(utbArr - 4, &utbCnt, sizeof(utbCnt)) &&
            utbCnt >= 1u && utbCnt <= 32u)
        {
            for (uint32_t j = 0; j < utbCnt; ++j) {
                Guid16Pod ug{};
                if (SafeReadMem(utbArr + static_cast<size_t>(j) * 80u, &ug, sizeof(ug))) {
                    recordCandidateGuid(ug);
                }
            }
        }
    };

    auto inspectResolvedObj = [&](uintptr_t p, uintptr_t infoRva, bool fromAimingSim) {
        if (infoRva == kInfoRvaSoldierWeaponUnlockAsset) {
            recordActiveUnlockAsset(p);
            if (!next.hasOwnerUnlockName && next.unlockAssetName.empty()) {
                readAssetNameField(p, next.unlockAssetName);
            }
        } else if (infoRva == kInfoRvaWeaponOwnerModifier) {
            uintptr_t unlockPtr = 0;
            if (SafeReadMem(p + kOffWepOwnerModUnlock, &unlockPtr, sizeof(unlockPtr)) &&
                IsValidUserPtr(unlockPtr) && (unlockPtr & 0x7) == 0 &&
                FrostbiteTypeProbe::ResolveObjectInfoDataRva(unlockPtr) == kInfoRvaSoldierWeaponUnlockAsset)
            {
                recordActiveUnlockAsset(unlockPtr);
                std::string ownerName;
                if (readAssetNameField(unlockPtr, ownerName) && !ownerName.empty()) {
                    next.unlockAssetName = ownerName;
                    next.hasOwnerUnlockName = true;
                }
            }
        } else if (infoRva == kInfoRvaWeaponAimSimModifier) {
            uintptr_t modAim = 0;
            if (SafeReadMem(p + kOffWepAimSimModAimData, &modAim, sizeof(modAim)) &&
                IsValidUserPtr(modAim) && (modAim & 0x7) == 0 &&
                FrostbiteTypeProbe::ResolveObjectInfoDataRva(modAim) == kInfoRvaAimingSimData)
            {
                next.modAimingSimData = modAim;
            }
        } else if (fromAimingSim && infoRva == kInfoRvaAimingSimData) {
            if (next.modAimingSimData == 0 && p != ptrs.aimingSimData) {
                next.modAimingSimData = p;
            }
        } else if (infoRva == kInfoRvaWeaponZoomModifier) {
            float zrf = 0.0f;
            if (SafeReadMem(p + kOffWepZoomModRenderFov, &zrf, sizeof(zrf)) &&
                std::isfinite(zrf) && zrf >= 3.0f && zrf <= 52.0f)
            {
                next.customZoomRenderFovDeg = zrf;
                next.hasCustomZoomRenderFov = true;
            }
        } else if (infoRva == kInfoRvaWeaponZoomLevelModifier) {
            int32_t zlIdx = -1;
            uintptr_t zlPtr = 0, wzlPtr = 0;
            if (!SafeReadMem(p + kOffWepZoomLevelModIndex, &zlIdx, sizeof(zlIdx)) || zlIdx < 0 || zlIdx > 8) {
                return;
            }
            SafeReadMem(p + kOffWepZoomLevelModZoomData, &zlPtr, sizeof(zlPtr));
            SafeReadMem(p + kOffWepZoomLevelModWepZoomData, &wzlPtr, sizeof(wzlPtr));

            auto rankZoomIdx = [](int32_t idx) noexcept -> int {
                if (idx == 1) return 3;
                if (idx > 1)  return 2;
                if (idx == 0) return 1;
                return 0;
            };
            const int newRank = rankZoomIdx(zlIdx);
            const int curRank = rankZoomIdx(next.modZoomLevelBestIdx);
            if (!next.hasModZoomLevel || newRank >= curRank) {
                const bool higherRank = (!next.hasModZoomLevel || newRank > curRank);
                next.hasModZoomLevel = true;
                if (higherRank) {
                    next.modZoomLevelBestIdx = zlIdx;
                }

                if (IsValidUserPtr(wzlPtr) && (wzlPtr & 0x7) == 0 &&
                    FrostbiteTypeProbe::ResolveObjectInfoDataRva(wzlPtr) == kInfoRvaWeaponZoomLevelData)
                {
                    int32_t st = 0;
                    if (SafeReadMem(wzlPtr + kOffWepZoomSightType, &st, sizeof(st)) && st >= 0 && st <= 16) {
                        if (higherRank || !next.hasModSightType || st != 0) {
                            next.modSightType = st;
                            next.hasModSightType = true;
                        }
                    }
                    float rfov = 0.0f;
                    if (SafeReadMem(wzlPtr + kOffWepZoomRenderFov, &rfov, sizeof(rfov)) &&
                        std::isfinite(rfov) && rfov >= 3.0f && rfov <= 52.0f)
                    {
                        if (higherRank || (zlIdx >= 1 && !next.hasModWepRenderFov) || !next.hasModWepRenderFov) {
                            next.modWepRenderFovDeg = rfov;
                            next.hasModWepRenderFov = true;
                        }
                    }
                }

                if (IsValidUserPtr(zlPtr) && (zlPtr & 0x7) == 0 &&
                    FrostbiteTypeProbe::ResolveObjectInfoDataRva(zlPtr) == kInfoRvaZoomLevelData)
                {
                    float zfov = 0.0f;
                    if (SafeReadMem(zlPtr + kOffZoomLevelFov, &zfov, sizeof(zfov)) &&
                        std::isfinite(zfov) && zfov >= 3.0f && zfov <= 65.0f)
                    {
                        if (higherRank || (zlIdx >= 1 && !next.hasModZoomFieldOfView) ||
                            (!next.hasModZoomFieldOfView && zfov <= 52.0f))
                        {
                            next.modZoomFieldOfViewDeg = zfov;
                            next.hasModZoomFieldOfView = true;
                        }
                    }
                    if (higherRank || !next.hasModZoomFlags) {
                        uint8_t ftb = 0, useMesh = 1;
                        SafeReadMem(zlPtr + kOffZoomLevelFadeToBlack, &ftb, 1);
                        SafeReadMem(zlPtr + kOffZoomLevelUseWeaponMesh1p, &useMesh, 1);
                        next.modFadeToBlack = (ftb != 0);
                        next.modUseWeaponMeshZoom1p = (useMesh != 0);
                        next.hasModZoomFlags = true;
                    }
                }
            }
        } else if (fromAimingSim && infoRva == kInfoRvaWeaponZoomLevelData) {
            int32_t st = 0;
            float rfov = 0.0f;
            SafeReadMem(p + kOffWepZoomSightType, &st, sizeof(st));
            SafeReadMem(p + kOffWepZoomRenderFov, &rfov, sizeof(rfov));
            if (st > 0 && st <= 16 && !next.hasAimSimWepZoomData) {
                next.aimSimSightType = st;
                next.hasAimSimWepZoomData = true;
                if (std::isfinite(rfov) && rfov >= 3.0f && rfov <= 52.0f) {
                    next.aimSimWepRenderFovDeg = rfov;
                    next.hasAimSimWepRenderFov = true;
                }
            }
        } else if (fromAimingSim && infoRva == kInfoRvaZoomLevelData) {
            // 捕获 ClientSoldierAimingSimulation 内挂载的 ADS ZoomLevelData::FieldOfView (< 50° 过滤掉 55° 腰射第 0 级)
            float zfov = 0.0f;
            if (SafeReadMem(p + kOffZoomLevelFov, &zfov, sizeof(zfov)) &&
                std::isfinite(zfov) && zfov >= 3.0f && zfov <= 50.0f)
            {
                if (!next.hasAimSimZoomFieldOfView || zfov < next.aimSimZoomFieldOfViewDeg) {
                    next.aimSimZoomFieldOfViewDeg = zfov;
                    next.hasAimSimZoomFieldOfView = true;
                }
            }
        }
    };

    auto scanRange = [&](uintptr_t objBase, size_t startOff, size_t endOff, bool fromAimingSim) {
        if (!IsValidUserPtr(objBase) || startOff >= endOff) return;
        constexpr size_t kChunkQwords = 256;
        uintptr_t buf[kChunkQwords]{};
        for (size_t baseOff = startOff; baseOff < endOff; baseOff += kChunkQwords * sizeof(uintptr_t)) {
            const size_t bytesRem = endOff - baseOff;
            const size_t qwordsToRead = (std::min)(kChunkQwords, bytesRem / sizeof(uintptr_t));
            if (qwordsToRead == 0) break;
            if (!SafeReadMem(objBase + baseOff, buf, qwordsToRead * sizeof(uintptr_t))) {
                for (size_t q = 0; q < qwordsToRead; ++q) {
                    uintptr_t p = 0;
                    if (!SafeReadMem(objBase + baseOff + q * sizeof(uintptr_t), &p, sizeof(p))) continue;
                    if (!IsValidUserPtr(p) || (p & 0x7) != 0) continue;
                    const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(p);
                    if (infoRva != 0) {
                        inspectResolvedObj(p, infoRva, fromAimingSim);
                    }
                }
                continue;
            }
            for (size_t q = 0; q < qwordsToRead; ++q) {
                const uintptr_t p = buf[q];
                if (!IsValidUserPtr(p) || (p & 0x7) != 0) continue;
                const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(p);
                if (infoRva != 0) {
                    inspectResolvedObj(p, infoRva, fromAimingSim);
                    // 若当前槽位是 SoldierWeaponUnlockAsset*（如 UnlockComponentData: +0x70=UnlockAsset*, +0x78=UnlockAssetGuid），顺带捕获相邻 16B GUID
                    if (infoRva == kInfoRvaSoldierWeaponUnlockAsset) {
                        if (q + 2 < qwordsToRead) {
                            recordCandidateGuid(Guid16Pod{ static_cast<uint64_t>(buf[q + 1]), static_cast<uint64_t>(buf[q + 2]) });
                        }
                        if (q >= 2) {
                            recordCandidateGuid(Guid16Pod{ static_cast<uint64_t>(buf[q - 2]), static_cast<uint64_t>(buf[q - 1]) });
                        }
                    }
                    continue;
                }
                // 同步展开 WeaponModifier 内联 eastl::vector<WeaponZoomLevelModifier*> (mpBegin, mpEnd, mpCapacity)
                if (q + 2 < qwordsToRead) {
                    const uintptr_t pEnd = buf[q + 1];
                    const uintptr_t pCap = buf[q + 2];
                    if (pEnd > p && (pEnd - p) <= 64u && ((pEnd - p) & 0x7) == 0 &&
                        pCap >= pEnd && (pCap - p) <= 256u)
                    {
                        uintptr_t vecElems[8]{};
                        const size_t elemCnt = static_cast<size_t>((pEnd - p) / sizeof(uintptr_t));
                        if (SafeReadMem(p, vecElems, elemCnt * sizeof(uintptr_t))) {
                            for (size_t ei = 0; ei < elemCnt; ++ei) {
                                const uintptr_t ep = vecElems[ei];
                                if (!IsValidUserPtr(ep) || (ep & 0x7) != 0) continue;
                                const uintptr_t eInfo = FrostbiteTypeProbe::ResolveObjectInfoDataRva(ep);
                                if (eInfo != 0) {
                                    inspectResolvedObj(ep, eInfo, fromAimingSim);
                                }
                            }
                        }
                    }
                }
            }
        }
    };

    if (ptrs.activeWeapon) {
        scanRange(ptrs.activeWeapon, 0x0038, 0x4AE0, false);
    }
    if (ptrs.clientWeapon) {
        scanRange(ptrs.clientWeapon, 0x0010, 0x0600, false);
    }
    if (ptrs.soldierClientWeapon && ptrs.soldierClientWeapon != ptrs.clientWeapon) {
        scanRange(ptrs.soldierClientWeapon, 0x0010, 0x0600, false);
    }
    if (ptrs.aimingSim) {
        scanRange(ptrs.aimingSim, 0x0008, 0x0280, true);
    }

    // Wave 11.2: 扫描 SoldierWeaponData::WeaponModifierData (+0x0190 及 +0x0170..+0x0210 邻域数组槽位)，
    // 将引用当前激活 SoldierWeaponUnlockAsset（16B UnlockAssetGuid 匹配 或 Modifiers 内 WeaponOwnerModifier 指针匹配）
    // 的修饰器条目展开，提取存储在 SoldierWeaponData 上的 WeaponZoomLevelModifier (modSightType / modWepRenderFovDeg / modFadeToBlack / modUseWeaponMeshZoom1p)！
    if (ptrs.soldierWeaponData && (activeUnlockCount > 0 || activeUnlockGuidCount > 0)) {
        auto isActiveUnlockPtr = [&](uintptr_t cand) noexcept -> bool {
            if (!cand) return false;
            for (size_t i = 0; i < activeUnlockCount; ++i) {
                if (activeUnlockPtrs[i] == cand) return true;
            }
            return false;
        };
        auto isActiveUnlockGuid = [&](const Guid16Pod& g) noexcept -> bool {
            if (!g.IsNonZero()) return false;
            for (size_t i = 0; i < activeUnlockGuidCount; ++i) {
                if (activeUnlockGuids[i].Equals(g)) return true;
            }
            return false;
        };

        uintptr_t scannedWmdArrs[8]{};
        size_t    scannedWmdArrCount = 0;
        auto tryScanWeaponModifierDataSlot = [&](size_t swdOff) {
            uintptr_t wmdArr = 0;
            uint32_t  wmdCnt = 0;
            if (!SafeReadMem(ptrs.soldierWeaponData + swdOff, &wmdArr, sizeof(wmdArr)) ||
                !IsValidUserPtr(wmdArr) || (wmdArr & 0x7) != 0 ||
                !SafeReadMem(wmdArr - 4, &wmdCnt, sizeof(wmdCnt)) ||
                wmdCnt == 0u || wmdCnt > 128u)
            {
                return;
            }
            for (size_t s = 0; s < scannedWmdArrCount; ++s) {
                if (scannedWmdArrs[s] == wmdArr) return;
            }

            // 验证元素 0 符合 24 字节 WeaponModifierData 结构 (+0x00 Guid16, +0x10 Array<WeaponModifierBase*>)
            uintptr_t firstModsArr = 0;
            uint32_t  firstModsCnt = 0;
            if (!SafeReadMem(wmdArr + 0x10, &firstModsArr, sizeof(firstModsArr)) ||
                !IsValidUserPtr(firstModsArr) || (firstModsArr & 0x7) != 0 ||
                !SafeReadMem(firstModsArr - 4, &firstModsCnt, sizeof(firstModsCnt)) ||
                firstModsCnt > 32u)
            {
                return;
            }
            if (scannedWmdArrCount < 8u) {
                scannedWmdArrs[scannedWmdArrCount++] = wmdArr;
            }

            struct WeaponModifierDataEntryPod {
                Guid16Pod unlockGuid;
                uintptr_t modifiersArr = 0;
            };
            static_assert(sizeof(WeaponModifierDataEntryPod) == 24, "WeaponModifierData must be 24 bytes");

            for (uint32_t k = 0; k < wmdCnt; ++k) {
                WeaponModifierDataEntryPod entry{};
                if (!SafeReadMem(wmdArr + static_cast<size_t>(k) * sizeof(entry), &entry, sizeof(entry))) {
                    continue;
                }
                if (!IsValidUserPtr(entry.modifiersArr) || (entry.modifiersArr & 0x7) != 0) {
                    continue;
                }
                uint32_t modCnt = 0;
                if (!SafeReadMem(entry.modifiersArr - 4, &modCnt, sizeof(modCnt)) || modCnt == 0u || modCnt > 32u) {
                    continue;
                }
                uintptr_t modPtrs[32]{};
                if (!SafeReadMem(entry.modifiersArr, modPtrs, static_cast<size_t>(modCnt) * sizeof(uintptr_t))) {
                    continue;
                }

                bool entryMatchesActiveUnlock =
                    isActiveUnlockGuid(entry.unlockGuid) ||
                    isActiveUnlockPtr(static_cast<uintptr_t>(entry.unlockGuid.lo)) ||
                    isActiveUnlockPtr(static_cast<uintptr_t>(entry.unlockGuid.hi));

                if (!entryMatchesActiveUnlock) {
                    for (uint32_t m = 0; m < modCnt; ++m) {
                        const uintptr_t mp = modPtrs[m];
                        if (!IsValidUserPtr(mp) || (mp & 0x7) != 0) continue;
                        if (isActiveUnlockPtr(mp)) {
                            entryMatchesActiveUnlock = true;
                            break;
                        }
                        const uintptr_t mInfo = FrostbiteTypeProbe::ResolveObjectInfoDataRva(mp);
                        if (mInfo == kInfoRvaWeaponOwnerModifier) {
                            uintptr_t ownerUnlock = 0;
                            if (SafeReadMem(mp + kOffWepOwnerModUnlock, &ownerUnlock, sizeof(ownerUnlock)) &&
                                isActiveUnlockPtr(ownerUnlock))
                            {
                                entryMatchesActiveUnlock = true;
                                break;
                            }
                        }
                    }
                }

                if (entryMatchesActiveUnlock) {
                    for (uint32_t m = 0; m < modCnt; ++m) {
                        const uintptr_t mp = modPtrs[m];
                        if (!IsValidUserPtr(mp) || (mp & 0x7) != 0) continue;
                        const uintptr_t mInfo = FrostbiteTypeProbe::ResolveObjectInfoDataRva(mp);
                        if (mInfo != 0) {
                            inspectResolvedObj(mp, mInfo, false);
                        }
                    }
                }
            }
        };

        tryScanWeaponModifierDataSlot(kOffSwdWeaponModifierData);
        for (size_t off = 0x0170; off <= 0x0210; off += sizeof(uintptr_t)) {
            if (off != kOffSwdWeaponModifierData) {
                tryScanWeaponModifierDataSlot(off);
            }
        }
    }

    g_cachedWeaponOptics = next;
    return g_cachedWeaponOptics;
}

// Wave 5.1: 选择性原版 HUD 隐藏（同时改写 Player 0 实时 ProfileOptionsManager [+0x392A3E0]+0x1C8 与静态模板 +0x34AB520 + ProfileOptionData，
// 并在显隐状态翻转时调用官方 ProfileOptionsManager::apply(pom, 4, 0) (+0xC4D350) 派发 ProfileOptionsApplyMessage 实时通知全体 BFUI 控件！
// 始终保持 UISettings::DrawEnable (+0x48) == 1，让队友头标、目标点、受击方向、字幕与教程提示 100% 保留！）
enum class HudProfileOptKind : uint8_t {
    Float = 0,
    Enum  = 1,
    Bool  = 2,
};

struct HudProfileOptionSpec {
    const char*       uniqueId;
    HudProfileOptKind kind;
    float             hideFloatVal;
    int32_t           hideIntVal;
    bool              overrideMinToZero;
};

constexpr size_t kSelectiveHudOptionCount = 20;
constexpr HudProfileOptionSpec kSelectiveHudSpecs[kSelectiveHudOptionCount] = {
    { "PlayerInfoWidgetVisibility",  HudProfileOptKind::Float, 0.0f, 0, true  },
    { "InventoryVisibility",         HudProfileOptKind::Enum,  0.0f, 2, false }, // 2 = ID_M_OPTIONS_HIDE
    { "MinimapBackgroundVisibility", HudProfileOptKind::Float, 0.0f, 0, true  },
    { "MinimapIconsVisibility",      HudProfileOptKind::Float, 0.0f, 0, true  },
    { "MinimapCompassVisibility",    HudProfileOptKind::Float, 0.0f, 0, true  },
    { "MinimapTextureOpacity",       HudProfileOptKind::Float, 0.0f, 0, true  },
    { "SquadListVisibility",         HudProfileOptKind::Float, 0.0f, 0, false },
    { "CrosshairVisibility",         HudProfileOptKind::Float, 0.0f, 0, false },
    { "CrosshairScale",              HudProfileOptKind::Float, 0.0f, 0, true  },
    { "VehicleWidgetVisibility",     HudProfileOptKind::Float, 0.0f, 0, false },
    { "VehiclePassengersVisibility", HudProfileOptKind::Float, 0.0f, 0, false },
    { "HitIndicatorVisibility",      HudProfileOptKind::Float, 0.0f, 0, false },
    { "HitIndicatorScale",           HudProfileOptKind::Float, 0.0f, 0, true  },
    { "KillLogVisibility",           HudProfileOptKind::Float, 0.0f, 0, false },
    { "KillLogScale",                HudProfileOptKind::Float, 0.0f, 0, true  },
    { "ScoringVisibility",           HudProfileOptKind::Float, 0.0f, 0, true  },
    { "ScoringScale",                HudProfileOptKind::Float, 0.0f, 0, true  },
    { "AwardsWidgetOn",              HudProfileOptKind::Bool,  0.0f, 0, false },
    { "MinimapType",                 HudProfileOptKind::Enum,  0.0f, 0, false }, // 迫击炮操炮期间强制 0=ID_M_SATELLITE 卫星底图，非迫击炮保持玩家原值
    { "MinimapSize",                 HudProfileOptKind::Float, 0.0f, 0, false }, // EBX 默认 [Min=0.0f(100%), Max=1.0f(200%), Value=0.0f]；绝不覆写 m_Min 或低于 m_Min！
};

struct ProfileNodeSlot {
    uintptr_t nodeAddr = 0;
    uintptr_t nodeKeyPtr = 0;
    uint32_t  nodeTypeTag = 0;
    float     origFloat = 1.0f;
    int32_t   origInt = 0;
    bool      bound = false;
};

struct SelectiveHudBoundEntry {
    ProfileNodeSlot livePlayerNode{}; // Player 0 实时 ProfileOptionsManager ([+0x392A3E0]+0x1C8) 节点（真正决定游戏内 BFUI 实时数值！）
    ProfileNodeSlot templateNode{};   // 静态模板 (+0x34AB520) 同步节点

    uintptr_t optDataAddr = 0;
    float     origDataMin = 0.0f;
    float     origDataVal = 1.0f;
    uint8_t   origDataBool = 1;
    bool      hasOptData = false;
};

struct SelectiveHudOverrideState {
    std::mutex mutex;
    bool bound = false;
    bool hiddenApplied = false;
    bool minimapVisibleApplied = false;
    bool uiDrawEnableZeroed = false;
    uintptr_t uiSettingsAddr = 0;
    uint8_t origUiDrawEnable = 1;
    bool loggedBindOnce = false;
    uint32_t boundLiveNodeCount = 0;
    uint32_t boundTemplateNodeCount = 0;
    uint32_t boundDataCount = 0;
    uintptr_t boundPomAddr = 0;
    uintptr_t profileAssetAddr = 0;
    uint8_t origAutoSaveOnQuit = 1;
    bool hasAutoSave = false;
    SelectiveHudBoundEntry entries[kSelectiveHudOptionCount]{};
};

SelectiveHudOverrideState g_selectiveHud{};
std::atomic<bool>         g_profileApplyTripped{ false };

// 纯 POD SEH 封装调用官方 ProfileOptionsManager::apply(pom, cat=4, localPlayerId=0) (+0xC4D350)，
// 在 TID_Client 上安全派发 ProfileOptionsApplyMessage，令全部已实例化 BFUI 控件即刻同步最新 ProfileOptions 值！
bool TryCallProfileOptionsApplySeh(
    uintptr_t pomPtr,
    uintptr_t fnApplyVa,
    uint32_t category,
    uint32_t localPlayerId,
    bool* outCaught) noexcept
{
    if (outCaught) *outCaught = false;
    if (!pomPtr || !fnApplyVa) return false;
    __try {
        using PFN_ProfileOptionsMgrApply = void(__fastcall*)(void*, uint32_t, uint32_t);
        reinterpret_cast<PFN_ProfileOptionsMgrApply>(fnApplyVa)(
            reinterpret_cast<void*>(pomPtr), category, localPlayerId);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (outCaught) *outCaught = true;
        return false;
    }
}

uintptr_t GetVerifiedProfileOptionsManager(uintptr_t imgBase) noexcept {
    if (!imgBase) return 0;
    uintptr_t pom = 0, vt = 0;
    if (SafeReadMem(imgBase + kRvaProfileOptionsManagerPtr, &pom, sizeof(pom)) &&
        IsValidUserPtr(pom) && (pom & 0x7) == 0 &&
        SafeReadMem(pom, &vt, sizeof(vt)) && vt == imgBase + kRvaProfileOptionsManagerVTable)
    {
        return pom;
    }
    return 0;
}

void DispatchHudProfileOptionsApplyLocked(uintptr_t imgBase) noexcept {
    if (!imgBase || g_profileApplyTripped.load(std::memory_order_acquire)) return;
    const uintptr_t pom = GetVerifiedProfileOptionsManager(imgBase);
    if (!pom) return;
    // 确保 ClientGameContext 有效（apply 内部将读取 [imgBase + 0x37F7758] + 0x10 的 MessageManager）
    if (!GetVerifiedClientGameContext(imgBase)) return;
    const uintptr_t fnVa = imgBase + kRvaProfileOptionsMgrApplyFn;
    if (!IsInBf1ExecSections(fnVa, imgBase)) return;

    bool caught = false;
    if (!TryCallProfileOptionsApplySeh(pom, fnVa, kProfileOptionsHudCategory, 0u, &caught) && caught) {
        g_profileApplyTripped.store(true, std::memory_order_release);
        bf1vr::Log("[WeaponBridge WARN] SEH tripped in ProfileOptionsManager::apply -> circuit breaker tripped.");
    }
}

void TryAttachProfileOptionData(
    SelectiveHudBoundEntry& entry,
    const HudProfileOptionSpec& spec,
    uintptr_t optData,
    uintptr_t imgBase) noexcept
{
    if (entry.hasOptData || !IsValidUserPtr(optData)) return;
    uintptr_t vt = 0;
    if (!SafeReadMem(optData, &vt, sizeof(vt))) return;
    uintptr_t expectedVt = imgBase + kRvaProfileOptFloatVTable;
    if (spec.kind == HudProfileOptKind::Enum) expectedVt = imgBase + kRvaProfileOptEnumVTable;
    else if (spec.kind == HudProfileOptKind::Bool) expectedVt = imgBase + kRvaProfileOptBoolVTable;
    if (vt != expectedVt) return;

    entry.optDataAddr = optData;
    if (spec.kind == HudProfileOptKind::Float) {
        float minV = 0.0f, curV = 1.0f;
        if (!SafeReadMem(optData + kOffProfileOptFloatMin, &minV, sizeof(minV)) ||
            !SafeReadMem(optData + kOffProfileOptFloatVal, &curV, sizeof(curV)) ||
            !std::isfinite(minV) || !std::isfinite(curV))
        {
            return;
        }
        entry.origDataMin = minV;
        entry.origDataVal = curV;
    } else if (spec.kind == HudProfileOptKind::Bool) {
        uint8_t bVal = 1;
        if (!SafeReadMem(optData + kOffProfileOptBoolVal, &bVal, 1)) return;
        entry.origDataBool = bVal;
    }
    entry.hasOptData = true;
}

void BindSelectiveHudProfileOptionsLocked(uintptr_t imgBase) {
    for (size_t i = 0; i < kSelectiveHudOptionCount; ++i) {
        g_selectiveHud.entries[i] = SelectiveHudBoundEntry{};
    }
    g_selectiveHud.boundLiveNodeCount = 0;
    g_selectiveHud.boundTemplateNodeCount = 0;
    g_selectiveHud.boundDataCount = 0;
    g_selectiveHud.boundPomAddr = 0;
    g_selectiveHud.profileAssetAddr = 0;
    g_selectiveHud.hasAutoSave = false;
    g_selectiveHud.bound = false;

    if (!imgBase) return;

    auto scanHashMapIntoSlot = [&](uintptr_t mapVa, bool isLivePlayerSlot) {
        uintptr_t buckets = 0, alloc = 0;
        uint32_t bCnt = 0, eCnt = 0;
        float loadFactor = 0.0f;
        if (!SafeReadMem(mapVa + 0x00, &buckets, sizeof(buckets)) || !IsValidUserPtr(buckets) ||
            !SafeReadMem(mapVa + 0x08, &bCnt, sizeof(bCnt)) || bCnt == 0u || bCnt > 4096u ||
            !SafeReadMem(mapVa + 0x0C, &eCnt, sizeof(eCnt)) || eCnt == 0u || eCnt > 4096u ||
            !SafeReadMem(mapVa + 0x10, &loadFactor, sizeof(loadFactor)) || std::fabs(loadFactor - 1.0f) > 0.05f ||
            !SafeReadMem(mapVa + 0x20, &alloc, sizeof(alloc)) || alloc != imgBase + kRvaProfileOptionsAllocator)
        {
            return;
        }

        for (uint32_t b = 0; b < bCnt; ++b) {
            uintptr_t node = 0;
            if (!SafeReadMem(buckets + static_cast<size_t>(b) * sizeof(uintptr_t), &node, sizeof(node))) {
                continue;
            }
            for (int hops = 0; hops < 32 && IsValidUserPtr(node) && (node & 0x7) == 0; ++hops) {
                uintptr_t keyPtr = 0, optData = 0, nextNode = 0;
                uint32_t typeTag = 0;
                if (!SafeReadMem(node + kOffProfileNodeKeyName, &keyPtr, sizeof(keyPtr)) ||
                    !SafeReadMem(node + kOffProfileNodeTypeTag, &typeTag, sizeof(typeTag)) ||
                    !SafeReadMem(node + kOffProfileNodeOptData, &optData, sizeof(optData)) ||
                    !SafeReadMem(node + kOffProfileNodeNext, &nextNode, sizeof(nextNode)))
                {
                    break;
                }
                std::string keyName;
                if (IsValidUserPtr(keyPtr) && ReadSafeAsciiCString(keyPtr, keyName, 64)) {
                    for (size_t i = 0; i < kSelectiveHudOptionCount; ++i) {
                        const auto& spec = kSelectiveHudSpecs[i];
                        auto& entry = g_selectiveHud.entries[i];
                        if (keyName != spec.uniqueId) continue;

                        ProfileNodeSlot& slot = isLivePlayerSlot ? entry.livePlayerNode : entry.templateNode;
                        if (!slot.bound && IsSafeHeapWriteTarget(node + kOffProfileNodeValue, sizeof(float))) {
                            if (spec.kind == HudProfileOptKind::Float && typeTag == 1u) {
                                float curF = 1.0f;
                                if (SafeReadMem(node + kOffProfileNodeValue, &curF, sizeof(curF)) && std::isfinite(curF)) {
                                    slot.nodeAddr = node;
                                    slot.nodeKeyPtr = keyPtr;
                                    slot.nodeTypeTag = typeTag;
                                    slot.origFloat = curF;
                                    slot.bound = true;
                                }
                            } else if (spec.kind != HudProfileOptKind::Float && typeTag == 2u) {
                                int32_t curI = 0;
                                if (SafeReadMem(node + kOffProfileNodeValue, &curI, sizeof(curI)) && curI >= 0 && curI <= 16) {
                                    slot.nodeAddr = node;
                                    slot.nodeKeyPtr = keyPtr;
                                    slot.nodeTypeTag = typeTag;
                                    slot.origInt = curI;
                                    slot.bound = true;
                                }
                            }
                        }
                        TryAttachProfileOptionData(entry, spec, optData, imgBase);
                        break;
                    }
                }
                node = nextNode;
            }
        }
    };

    // 1) 首要绑定活体 Player 0 ProfileOptionsManager ([+0x392A3E0] + 0x1C8, Category 4 = HUD) 实时哈希表！
    const uintptr_t pom = GetVerifiedProfileOptionsManager(imgBase);
    if (pom) {
        g_selectiveHud.boundPomAddr = pom;
        scanHashMapIntoSlot(pom + kOffProfileMgrPlayer0HudMap, true);
    }

    // 2) 同步绑定静态默认模板哈希表 (+0x34AB520)，防止新创建控件从模板回退读出原值
    scanHashMapIntoSlot(imgBase + kRvaProfileOptionsMapPrimary, false);

    // 3) 通过 UISettings + 0x28 -> ProfileOptionsAsset 补充绑定 ProfileOptionData* 与 AutoSaveOnQuit (+0x60)
    const uintptr_t uiSettings = FrostbiteTypeProbe::GetVerifiedUISettings();
    if (uiSettings) {
        uintptr_t profileAsset = 0;
        if (SafeReadMem(uiSettings + kOffUISettingsProfileOptions, &profileAsset, sizeof(profileAsset)) &&
            IsValidUserPtr(profileAsset))
        {
            uint8_t origAutoSave = 1;
            if (SafeReadMem(profileAsset + kOffProfileAssetAutoSaveOnQuit, &origAutoSave, 1)) {
                g_selectiveHud.profileAssetAddr = profileAsset;
                g_selectiveHud.origAutoSaveOnQuit = origAutoSave;
                g_selectiveHud.hasAutoSave = true;
            }

            uintptr_t optArr = 0;
            uint32_t optCount = 0;
            if (SafeReadMem(profileAsset + kOffProfileAssetOptionsArr, &optArr, sizeof(optArr)) &&
                IsValidUserPtr(optArr) &&
                SafeReadMem(optArr - 4, &optCount, sizeof(optCount)) &&
                optCount > 0u && optCount <= 1024u)
            {
                for (uint32_t k = 0; k < optCount; ++k) {
                    uintptr_t optData = 0;
                    if (!SafeReadMem(optArr + static_cast<size_t>(k) * sizeof(uintptr_t), &optData, sizeof(optData)) ||
                        !IsValidUserPtr(optData))
                    {
                        continue;
                    }
                    uintptr_t uidPtr = 0;
                    std::string uid;
                    if (!SafeReadMem(optData + kOffProfileOptUniqueId, &uidPtr, sizeof(uidPtr)) ||
                        !IsValidUserPtr(uidPtr) || !ReadSafeAsciiCString(uidPtr, uid, 64))
                    {
                        continue;
                    }
                    for (size_t i = 0; i < kSelectiveHudOptionCount; ++i) {
                        if (!g_selectiveHud.entries[i].hasOptData && uid == kSelectiveHudSpecs[i].uniqueId) {
                            TryAttachProfileOptionData(g_selectiveHud.entries[i], kSelectiveHudSpecs[i], optData, imgBase);
                            break;
                        }
                    }
                }
            }
        }
    }

    for (size_t i = 0; i < kSelectiveHudOptionCount; ++i) {
        if (g_selectiveHud.entries[i].livePlayerNode.bound) ++g_selectiveHud.boundLiveNodeCount;
        if (g_selectiveHud.entries[i].templateNode.bound) ++g_selectiveHud.boundTemplateNodeCount;
        if (g_selectiveHud.entries[i].hasOptData) ++g_selectiveHud.boundDataCount;
    }
    if (g_selectiveHud.boundLiveNodeCount > 0u || g_selectiveHud.boundTemplateNodeCount > 0u) {
        g_selectiveHud.bound = true;
        if (!g_selectiveHud.loggedBindOnce) {
            g_selectiveHud.loggedBindOnce = true;
            std::ostringstream oss;
            oss << "[WeaponBridge HUD] Wave 5.1 selective ProfileOptions bound: "
                << g_selectiveHud.boundLiveNodeCount << "/" << kSelectiveHudOptionCount << " Player0 live nodes, "
                << g_selectiveHud.boundTemplateNodeCount << "/" << kSelectiveHudOptionCount << " template nodes, "
                << g_selectiveHud.boundDataCount << "/" << kSelectiveHudOptionCount << " data assets"
                << " (pom=0x" << std::hex << std::uppercase << g_selectiveHud.boundPomAddr
                << ", autoSavePtr=0x" << g_selectiveHud.profileAssetAddr
                << ", UISettings::DrawEnable stays 1)";
            bf1vr::Log(oss.str());
        }
    }
}

constexpr size_t kHudOptIdxMinimapBgVis      = 2u;
constexpr size_t kHudOptIdxMinimapIconsVis   = 3u;
constexpr size_t kHudOptIdxMinimapCompassVis = 4u;
constexpr size_t kHudOptIdxMinimapTexOpacity = 5u;
constexpr size_t kHudOptIdxMinimapType       = 18u;
constexpr size_t kHudOptIdxMinimapSize       = 19u;

bool WriteProfileNodeExplicitFloat(const ProfileNodeSlot& slot, float val) noexcept {
    if (!slot.bound || !IsSafeHeapWriteTarget(slot.nodeAddr + kOffProfileNodeValue, sizeof(float))) {
        return false;
    }
    uintptr_t liveKeyPtr = 0;
    if (!SafeReadMem(slot.nodeAddr + kOffProfileNodeKeyName, &liveKeyPtr, sizeof(liveKeyPtr)) ||
        liveKeyPtr != slot.nodeKeyPtr)
    {
        return false;
    }
    return SafeWriteFloat(slot.nodeAddr + kOffProfileNodeValue, val);
}

bool WriteProfileNodeExplicitInt(const ProfileNodeSlot& slot, int32_t val) noexcept {
    if (!slot.bound || !IsSafeHeapWriteTarget(slot.nodeAddr + kOffProfileNodeValue, sizeof(int32_t))) {
        return false;
    }
    uintptr_t liveKeyPtr = 0;
    if (!SafeReadMem(slot.nodeAddr + kOffProfileNodeKeyName, &liveKeyPtr, sizeof(liveKeyPtr)) ||
        liveKeyPtr != slot.nodeKeyPtr)
    {
        return false;
    }
    return SafeWriteMem(slot.nodeAddr + kOffProfileNodeValue, &val, sizeof(val));
}

bool WriteProfileNodeOriginalValue(const ProfileNodeSlot& slot, const HudProfileOptionSpec& spec) noexcept {
    if (spec.kind == HudProfileOptKind::Float) {
        return WriteProfileNodeExplicitFloat(slot, slot.origFloat);
    }
    return WriteProfileNodeExplicitInt(slot, slot.origInt);
}

bool ApplySelectiveHudHiddenLocked(uintptr_t imgBase, bool keepMinimapVisible) noexcept {
    if (!g_selectiveHud.bound || !imgBase) return false;
    const bool wasHidden = g_selectiveHud.hiddenApplied;
    const bool wasMinimapVisible = g_selectiveHud.minimapVisibleApplied;
    uint32_t writtenCount = 0;

    for (size_t i = 0; i < kSelectiveHudOptionCount; ++i) {
        const auto& spec = kSelectiveHudSpecs[i];
        const auto& entry = g_selectiveHud.entries[i];

        if (i == kHudOptIdxMinimapType) {
            // 常规隐藏 HUD 时绝不改动玩家的 MinimapType；仅迫击炮操炮期间强制 0 (圆形原版小地图)
            const int32_t liveTarget = keepMinimapVisible ? 0 : entry.livePlayerNode.origInt;
            const int32_t tmplTarget = keepMinimapVisible ? 0 : entry.templateNode.origInt;
            if (WriteProfileNodeExplicitInt(entry.livePlayerNode, liveTarget)) ++writtenCount;
            if (WriteProfileNodeExplicitInt(entry.templateNode, tmplTarget))   ++writtenCount;
            continue;
        }

        if (i == kHudOptIdxMinimapSize) {
            // 常规隐藏 HUD 时绝不改动玩家的 MinimapSize；迫击炮操炮期间使用原厂默认 100% 尺寸 (origDataVal=0.0f，严格钳制 >= origDataMin 绝不低于 m_Min，且绝不篡改 m_Min！)
            const float mortarDefaultSize = entry.hasOptData
                ? (std::max)(entry.origDataMin, entry.origDataVal)
                : 0.0f;
            const float liveTarget = keepMinimapVisible ? mortarDefaultSize : entry.livePlayerNode.origFloat;
            const float tmplTarget = keepMinimapVisible ? mortarDefaultSize : entry.templateNode.origFloat;
            if (WriteProfileNodeExplicitFloat(entry.livePlayerNode, liveTarget)) ++writtenCount;
            if (WriteProfileNodeExplicitFloat(entry.templateNode, tmplTarget))   ++writtenCount;
            if (entry.hasOptData) {
                uintptr_t vt = 0;
                if (SafeReadMem(entry.optDataAddr, &vt, sizeof(vt)) && vt == imgBase + kRvaProfileOptFloatVTable) {
                    SafeWriteFloat(entry.optDataAddr + kOffProfileOptFloatMin, entry.origDataMin);
                    SafeWriteFloat(
                        entry.optDataAddr + kOffProfileOptFloatVal,
                        keepMinimapVisible ? mortarDefaultSize : entry.origDataVal);
                }
            }
            continue;
        }

        const bool isMortarMinimapVis =
            keepMinimapVisible &&
            (i == kHudOptIdxMinimapBgVis ||
             i == kHudOptIdxMinimapIconsVis ||
             i == kHudOptIdxMinimapCompassVis ||
             i == kHudOptIdxMinimapTexOpacity);

        if (isMortarMinimapVis) {
            // 迫击炮操炮期间强制开启 MinimapBackgroundVisibility = 1.0f / Icons = 1.0f / Compass = 1.0f / MinimapTextureOpacity = 1.0f
            constexpr float forcedVal = 1.0f;
            if (WriteProfileNodeExplicitFloat(entry.livePlayerNode, forcedVal)) ++writtenCount;
            if (WriteProfileNodeExplicitFloat(entry.templateNode, forcedVal))   ++writtenCount;
            if (entry.hasOptData) {
                uintptr_t vt = 0;
                if (SafeReadMem(entry.optDataAddr, &vt, sizeof(vt)) && vt == imgBase + kRvaProfileOptFloatVTable) {
                    if (spec.overrideMinToZero) {
                        SafeWriteFloat(entry.optDataAddr + kOffProfileOptFloatMin, entry.origDataMin);
                    }
                    SafeWriteFloat(entry.optDataAddr + kOffProfileOptFloatVal, forcedVal);
                }
            }
            continue;
        }

        // 其余角落 HUD（及非迫击炮状态下的 4 项 Minimap 可见性）统一写入隐藏值
        if (spec.kind == HudProfileOptKind::Float) {
            if (WriteProfileNodeExplicitFloat(entry.livePlayerNode, spec.hideFloatVal)) ++writtenCount;
            if (WriteProfileNodeExplicitFloat(entry.templateNode, spec.hideFloatVal))   ++writtenCount;
        } else {
            if (WriteProfileNodeExplicitInt(entry.livePlayerNode, spec.hideIntVal)) ++writtenCount;
            if (WriteProfileNodeExplicitInt(entry.templateNode, spec.hideIntVal))   ++writtenCount;
        }

        if (entry.hasOptData) {
            uintptr_t vt = 0;
            if (spec.kind == HudProfileOptKind::Float &&
                SafeReadMem(entry.optDataAddr, &vt, sizeof(vt)) &&
                vt == imgBase + kRvaProfileOptFloatVTable)
            {
                if (spec.overrideMinToZero) {
                    SafeWriteFloat(entry.optDataAddr + kOffProfileOptFloatMin, 0.0f);
                }
                SafeWriteFloat(entry.optDataAddr + kOffProfileOptFloatVal, spec.hideFloatVal);
            } else if (spec.kind == HudProfileOptKind::Bool &&
                SafeReadMem(entry.optDataAddr, &vt, sizeof(vt)) &&
                vt == imgBase + kRvaProfileOptBoolVTable)
            {
                SafeWriteByte(
                    entry.optDataAddr + kOffProfileOptBoolVal,
                    static_cast<uint8_t>(spec.hideIntVal != 0 ? 1u : 0u));
            }
        }
    }

    if (g_selectiveHud.hasAutoSave && IsSafeHeapWriteTarget(g_selectiveHud.profileAssetAddr + kOffProfileAssetAutoSaveOnQuit, 1)) {
        SafeWriteByte(g_selectiveHud.profileAssetAddr + kOffProfileAssetAutoSaveOnQuit, 0u);
    }

    if (writtenCount > 0u) {
        g_selectiveHud.hiddenApplied = true;
        g_selectiveHud.minimapVisibleApplied = keepMinimapVisible;
        if (!wasHidden || (wasMinimapVisible != keepMinimapVisible)) {
            // 在隐藏态跃迁或迫击炮小地图可见性切换帧立即派发一次官方 ProfileOptionsApplyMessage (Category 4 = HUD)！
            DispatchHudProfileOptionsApplyLocked(imgBase);
        }
        return true;
    }
    return false;
}

void RestoreSelectiveHudLocked(uintptr_t imgBase) noexcept {
    if (!g_selectiveHud.hiddenApplied && !g_selectiveHud.bound) return;
    const bool wasHidden = g_selectiveHud.hiddenApplied;

    for (size_t i = 0; i < kSelectiveHudOptionCount; ++i) {
        const auto& spec = kSelectiveHudSpecs[i];
        const auto& entry = g_selectiveHud.entries[i];

        WriteProfileNodeOriginalValue(entry.livePlayerNode, spec);
        WriteProfileNodeOriginalValue(entry.templateNode, spec);

        if (entry.hasOptData && imgBase) {
            uintptr_t vt = 0;
            if (spec.kind == HudProfileOptKind::Float &&
                SafeReadMem(entry.optDataAddr, &vt, sizeof(vt)) &&
                vt == imgBase + kRvaProfileOptFloatVTable)
            {
                if (spec.overrideMinToZero) {
                    SafeWriteFloat(entry.optDataAddr + kOffProfileOptFloatMin, entry.origDataMin);
                }
                SafeWriteFloat(entry.optDataAddr + kOffProfileOptFloatVal, entry.origDataVal);
            } else if (spec.kind == HudProfileOptKind::Bool &&
                SafeReadMem(entry.optDataAddr, &vt, sizeof(vt)) &&
                vt == imgBase + kRvaProfileOptBoolVTable)
            {
                SafeWriteByte(entry.optDataAddr + kOffProfileOptBoolVal, entry.origDataBool);
            }
        }
    }

    if (g_selectiveHud.hasAutoSave && IsSafeHeapWriteTarget(g_selectiveHud.profileAssetAddr + kOffProfileAssetAutoSaveOnQuit, 1)) {
        SafeWriteByte(g_selectiveHud.profileAssetAddr + kOffProfileAssetAutoSaveOnQuit, g_selectiveHud.origAutoSaveOnQuit);
    }

    if (wasHidden) {
        // 仅在隐藏 -> 恢复的状态跃迁帧派发一次官方 ProfileOptionsApplyMessage，令按 X 查看/ESC 菜单瞬时恢复原版 HUD！
        DispatchHudProfileOptionsApplyLocked(imgBase);
    }

    g_selectiveHud.hiddenApplied = false;
    g_selectiveHud.minimapVisibleApplied = false;
    g_selectiveHud.bound = false; // 下次进入战斗前重新捕获玩家在菜单中可能调整过的原始值
}

void ApplyUiDrawEnableZeroLocked() noexcept {
    const uintptr_t uiSettings = FrostbiteTypeProbe::GetVerifiedUISettings();
    if (uiSettings == 0 || !IsSafeHeapWriteTarget(uiSettings + kOffUISettingsDrawEnable, 1)) {
        return;
    }
    const bool wasZeroed = g_selectiveHud.uiDrawEnableZeroed;
    if (!g_selectiveHud.uiDrawEnableZeroed || g_selectiveHud.uiSettingsAddr != uiSettings) {
        uint8_t curByte = 1;
        if (SafeReadMem(uiSettings + kOffUISettingsDrawEnable, &curByte, 1)) {
            g_selectiveHud.origUiDrawEnable = (curByte != 0u) ? curByte : 1u;
        } else {
            g_selectiveHud.origUiDrawEnable = 1u;
        }
        g_selectiveHud.uiSettingsAddr = uiSettings;
    }
    if (SafeWriteByte(uiSettings + kOffUISettingsDrawEnable, 0u)) {
        g_selectiveHud.uiDrawEnableZeroed = true;
        if (!wasZeroed) {
            try {
                bf1vr::Log("[WeaponBridge HUD] Immersive mode active: UISettings::DrawEnable (+0x48) -> 0");
            } catch (...) {}
        }
    }
}

void RestoreUiDrawEnableLocked() noexcept {
    if (!g_selectiveHud.uiDrawEnableZeroed) {
        return;
    }
    uintptr_t uiSettings = FrostbiteTypeProbe::GetVerifiedUISettings();
    if (uiSettings == 0) {
        uiSettings = g_selectiveHud.uiSettingsAddr;
    }
    if (uiSettings != 0 && IsSafeHeapWriteTarget(uiSettings + kOffUISettingsDrawEnable, 1)) {
        const uint8_t restoreByte = (g_selectiveHud.origUiDrawEnable != 0u)
            ? g_selectiveHud.origUiDrawEnable
            : 1u;
        SafeWriteByte(uiSettings + kOffUISettingsDrawEnable, restoreByte);
    }
    g_selectiveHud.uiDrawEnableZeroed = false;
    g_selectiveHud.uiSettingsAddr = 0;
    try {
        bf1vr::Log("[WeaponBridge HUD] Immersive mode restored: UISettings::DrawEnable (+0x48) -> 1");
    } catch (...) {}
}

} // namespace

// =============================================================================
// FrostbiteWeaponBridge 公共方法实现
// =============================================================================
FrostbiteWeaponBridge& FrostbiteWeaponBridge::Instance() {
    static FrostbiteWeaponBridge s_instance;
    return s_instance;
}

FrostbiteWeaponBridge::~FrostbiteWeaponBridge() {
    Shutdown();
}

void FrostbiteWeaponBridge::Initialize() {
    EnsureImageBoundsCached();
    m_initialized = true;
}

void FrostbiteWeaponBridge::Shutdown() {
    ReleaseVehicleSyntheticKeys();
    UninstallIKeyboardShadowVTable();
    UninstallIMouseShadowVTable();
    UninstallBorderInputShadowVTable();
    g_hideAll1pForCurrentRenderPass.store(false, std::memory_order_release);
    g_xinputTurretAuthorityActive.store(false, std::memory_order_release);
    g_latestMountedActiveSlot.store(0, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_switchWatchdogMutex);
        g_switchWatchdogPending = false;
        g_switchWatchdogExpectedOldSlot = 0;
        g_switchWatchdogTicksRemaining = 0;
        g_switchWatchdogRetryStage = 0;
    }
    RestoreWeaponOverrides();
    RestoreVanillaHudDrawEnable();
    ResetAimAssistCalibration();
    ClearLiveForegrip();
    {
        std::lock_guard<std::mutex> lock(g_skelMutex);
        g_boneScratch.reset();
        g_modelPoseData.reset();
        g_skelBinding = Live1pSkeletonBinding{};
    }
    {
        std::lock_guard<std::mutex> lock(g_mountedSkelMutex);
        g_mountedBoneScratch.reset();
        g_mountedSkelBinding = MountedBodyBindingState{};
    }
    ClearLiveCavalryRiderHead();
    g_ikCrossfadeAlpha = 0.0f;
    g_3dGameplaySeconds = 0.0f;
    g_selfTestLoggedThisEntry = false;
    g_loggedFirstOverrideSoldier = 0;
    g_hasMountedSmoothedFwd = false;
    g_lastMountedEntryPtr = 0;
    g_spadeGripHasLatchedBarYaw = false;
    g_spadeGripLatchedBarYawRad = 0.0f;
    g_mountedArmsWalkedAway = false;
    g_hasMountedSeatHullYawOffset = false;
    g_mountedSeatHullYawOffsetRad = 0.0f;
    g_mountedSeatHullOffsetEntry = 0;
    g_tripodParkedAimDir = DirectX::XMFLOAT3(0.0f, 0.0f, -1.0f);
    g_tripodHasParkedAimDir = false;
    g_tripodVirtualPivot = DirectX::XMFLOAT3(0.0f, 0.0f, 0.0f);
    g_tripodPrevGripMask = 0;
    g_tripodPrevRecenterEpoch = 0;
    g_lastMountedRayDist = 60.0f;
    g_prevMountedCwcTicks = 0;
    g_mountedSeatLiveness = FrostbiteWeaponBridge::MountedSeatLivenessState{};
    g_mortarRuntime = FrostbiteWeaponBridge::MortarRuntimeState{};
    g_auto1pCameraToggleCooldownSec = 0.0f;
    g_cavalrySaddleEntryPtr = 0;
    g_cavalrySmoothedSaddleY = 0.0f;
    g_cavalryHeadFilter = FrostbiteWeaponBridge::CavalryHeadLocalFilterState{};
    g_d4CockpitEntryPtr = 0;
    g_hasD4CockpitLocalOffset = false;
    g_d4CockpitLocalOffset = DirectX::XMFLOAT3(0.0f, 0.79f, 0.68f);
    g_prevW1RigSnapTurnYaw = 0.0f;
    g_grenadeHmdAimTimerSec = 0.0f;
    g_infantryRecoil = InfantryRecoilSpringState{};
    g_cachedWeaponOptics = CachedRuntimeWeaponOptics{};
    {
        std::lock_guard<std::mutex> lock(g_mountTransMutex);
        g_mountTransTracker = MountedTransitionTracker{};
    }
    m_initialized = false;
    m_prevAmmoInMag = -1;
    m_prevWeaponPtr = 0;
    m_prevMountedOverheat = 0.0f;
    m_prevMountedWeaponPtr = 0;
    m_wasBarrelBlocked = false;
}

bool FrostbiteWeaponBridge::IsNativeInputHookActive() const noexcept {
    return g_borderShadowInstalled.load(std::memory_order_acquire) &&
           (g_nativeInputTicks.load(std::memory_order_relaxed) > 0);
}

void FrostbiteWeaponBridge::QueueNativeActionPulse(uint32_t actionMask, uint32_t pulseTicks) {
    QueueNativeActionPulseInternal(actionMask, pulseTicks);
}

bool FrostbiteWeaponBridge::IsInProcessKeyboardActive() const noexcept {
    return g_ikbShadowInstalled.load(std::memory_order_acquire) &&
           (g_ikbHookTicks.load(std::memory_order_relaxed) > 0);
}

void FrostbiteWeaponBridge::SetInProcessKeyHold(uint8_t idkScanCode, bool held) noexcept {
    SetInProcessKeyHoldInternal(idkScanCode, held);
}

void FrostbiteWeaponBridge::QueueInProcessKeyPulse(
    uint8_t idkScanCode,
    uint32_t minSimTicks,
    float minDurationSeconds) noexcept
{
    QueueInProcessKeyPulseInternal(idkScanCode, minSimTicks, minDurationSeconds);
}

void FrostbiteWeaponBridge::ReleaseAllInProcessKeys() noexcept {
    ReleaseAllInProcessKeysInternal();
}

void FrostbiteWeaponBridge::SetXInputTurretAuthorityActive(bool active) noexcept {
    g_xinputTurretAuthorityActive.store(active, std::memory_order_release);
}

void FrostbiteWeaponBridge::RequestMountedFireTypeSwitch() noexcept {
    // Wave 5.1: 切弹种改为 VRGamePresenter 单一权威幂等 IdkKey::Num1/Num2 直发，
    // 彻底退役自动看门狗二次补发，杜绝 HE -> LMG -> HE 连续回切！
    std::lock_guard<std::mutex> lock(g_switchWatchdogMutex);
    g_switchWatchdogPending = false;
    g_switchWatchdogTicksRemaining = 0;
    g_switchWatchdogRetryStage = 0;
}

void FrostbiteWeaponBridge::RefreshPostAntSkeletonBeforeRender(bool forceBlocking) noexcept {
    try {
        SimWeaponPoseSnapshot snap{};
        if (TryReadSimWeaponPose(snap) && snap.vr1pActive) {
            ApplyPostAnt1pSkeletonOverride(snap, !forceBlocking);
            return;
        }
        SimMountedBodySnapshot mBody{};
        if (TryReadSimMountedBody(mBody) && mBody.active && mBody.hideBody) {
            ApplyMountedBodyHideOverride(mBody, 0, !forceBlocking);
        }
    } catch (...) {
    }
}

void FrostbiteWeaponBridge::SetHideAll1pForegroundForCurrentPass(bool hide) noexcept {
    g_hideAll1pForCurrentRenderPass.store(hide, std::memory_order_release);
}

bool FrostbiteWeaponBridge::IsHideAll1pForegroundForCurrentPass() const noexcept {
    return g_hideAll1pForCurrentRenderPass.load(std::memory_order_acquire);
}

WeaponBridgeState FrostbiteWeaponBridge::GetLastState() const {
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_lastState;
}

bool FrostbiteWeaponBridge::SetVanillaHudDrawEnable(bool enable, bool keepMinimapVisible, bool hideAllNativeUi) {
    EnsureImageBoundsCached();
    const uintptr_t imgBase = g_cachedImgBase;

    // Wave 5.1 / 11 铁律：常规模式保持 UISettings::DrawEnable (+0x48) == 1，改写 Player 0 实时 ProfileOptionsManager
    // 18 项角落 HUD 开关（迫击炮操炮期间 keepMinimapVisible=true 单独放行 4 项 Minimap 供 3D 悬空战术地图重投影）；
    // 沉浸模式 (hideAllNativeUi=true) 在允许隐藏的战斗态额外将 UISettings::DrawEnable 置 0 以隐藏全部原生 UI。
    std::lock_guard<std::mutex> lock(g_selectiveHud.mutex);
    if (enable) {
        RestoreUiDrawEnableLocked();
        RestoreSelectiveHudLocked(imgBase);
        m_hudOverridden = false;
        return true;
    }

    const uintptr_t livePom = GetVerifiedProfileOptionsManager(imgBase);
    if (!g_selectiveHud.bound || (livePom != 0 && livePom != g_selectiveHud.boundPomAddr)) {
        g_selectiveHud.hiddenApplied = false;
        g_selectiveHud.minimapVisibleApplied = false;
        BindSelectiveHudProfileOptionsLocked(imgBase);
    }
    const bool ok = ApplySelectiveHudHiddenLocked(imgBase, keepMinimapVisible && !hideAllNativeUi);
    if (hideAllNativeUi) {
        ApplyUiDrawEnableZeroLocked();
    } else {
        RestoreUiDrawEnableLocked();
    }
    m_hudOverridden = ok || g_selectiveHud.uiDrawEnableZeroed;
    return m_hudOverridden;
}

void FrostbiteWeaponBridge::RestoreVanillaHudDrawEnable() {
    EnsureImageBoundsCached();
    const uintptr_t imgBase = g_cachedImgBase;

    std::lock_guard<std::mutex> lock(g_selectiveHud.mutex);
    RestoreUiDrawEnableLocked();
    RestoreSelectiveHudLocked(imgBase);
    m_hudOverridden = false;
}

bool FrostbiteWeaponBridge::IsVanillaHudDrawEnabled() const {
    std::lock_guard<std::mutex> lock(g_selectiveHud.mutex);
    return !g_selectiveHud.hiddenApplied && !g_selectiveHud.uiDrawEnableZeroed;
}

bool FrostbiteWeaponBridge::IsWin32MouseCursorVisible() noexcept {
    return IsWin32MouseCursorVisibleInternal();
}

bool FrostbiteWeaponBridge::IsInGameInteractiveMenuCursorActive(HWND gameHwnd, bool xrFocused) noexcept {
    return IsInGameInteractiveMenuCursorActiveInternal(gameHwnd, xrFocused);
}

void FrostbiteWeaponBridge::SetGameWindowAndXrFocus(HWND gameHwnd, bool xrFocused) noexcept {
    g_trackedGameHwnd.store(gameHwnd, std::memory_order_release);
    g_trackedXrFocused.store(xrFocused, std::memory_order_release);
}

HWND FrostbiteWeaponBridge::GetTrackedGameWindow() noexcept {
    return g_trackedGameHwnd.load(std::memory_order_acquire);
}

bool FrostbiteWeaponBridge::IsTrackedXrFocused() noexcept {
    return g_trackedXrFocused.load(std::memory_order_acquire);
}

float FrostbiteWeaponBridge::ReadLiveLocalEyeHeightMeters(uintptr_t renderViewVa, float fallbackMeters) {
    if (!IsValidUserPtr(renderViewVa)) return fallbackMeters;
    float y = 0.0f;
    if (SafeReadMem(renderViewVa + kOffRenderViewLocalEyeY, &y, sizeof(y)) &&
        std::isfinite(y) && y >= 0.15f && y <= 2.30f)
    {
        return y;
    }
    return fallbackMeters;
}

ActiveCameraKind FrostbiteWeaponBridge::ClassifyActiveCamera(CameraClassificationState* outDetails) {
    CameraClassificationState details{};
    EnsureImageBoundsCached();
    const uintptr_t imgBase = g_cachedImgBase;
    if (!imgBase) {
        if (outDetails) *outDetails = details;
        return ActiveCameraKind::NoneOrMenu;
    }

    // 1. 经由 ClientCameraViewManager ([[bf1.exe + 0x3803338]] + 0x208) 零扫描获取当前活动 Camera*
    uintptr_t mgrHolder = 0, camMgr = 0, mgrVptr = 0, activeCam = 0;
    if (!SafeReadMem(imgBase + kRvaCamViewMgrPtr, &mgrHolder, sizeof(mgrHolder)) || !IsValidUserPtr(mgrHolder) ||
        !SafeReadMem(mgrHolder, &camMgr, sizeof(camMgr)) || !IsValidUserPtr(camMgr) ||
        !SafeReadMem(camMgr, &mgrVptr, sizeof(mgrVptr)) || mgrVptr != (imgBase + kRvaCamViewMgrVTable) ||
        !SafeReadMem(camMgr + kOffActiveCameraInMgr, &activeCam, sizeof(activeCam)) || !IsValidUserPtr(activeCam))
    {
        if (outDetails) *outDetails = details;
        return ActiveCameraKind::NoneOrMenu;
    }

    uintptr_t camVptr = 0;
    if (!SafeReadMem(activeCam, &camVptr, sizeof(camVptr)) || camVptr < imgBase) {
        if (outDetails) *outDetails = details;
        return ActiveCameraKind::NoneOrMenu;
    }

    details.activeCameraPtr = activeCam;
    details.activeCameraVTableRva = camVptr - imgBase;

    // 2. 热路径：直接命中全部实机已验证的 Build 3779779 相机 VTable（包含 FrontEnd 哑基类 Camera -> NoneOrMenu）
    if (camVptr == imgBase + kRvaVeniceFpsCamVTable) {
        {
            std::lock_guard<std::mutex> lock(g_mountTransMutex);
            g_mountTransTracker = MountedTransitionTracker{};
        }
        details.kind = ActiveCameraKind::InfantryFirstPerson;
        details.activeCameraInfoDataRva = kInfoRvaVeniceFpsCamera;
    } else if (camVptr == imgBase + kRvaFpsCamVTable) {
        {
            std::lock_guard<std::mutex> lock(g_mountTransMutex);
            g_mountTransTracker = MountedTransitionTracker{};
        }
        details.kind = ActiveCameraKind::InfantryFirstPerson;
        details.activeCameraInfoDataRva = kInfoRvaFpsCamera;
    } else if (camVptr == imgBase + kRvaBaseCameraVTable) {
        {
            std::lock_guard<std::mutex> lock(g_mountTransMutex);
            g_mountTransTracker = MountedTransitionTracker{};
        }
        g_lastVerifiedLocalPlayer.store(0, std::memory_order_release);
        g_lastVerifiedGameContext.store(0, std::memory_order_release);
        details.kind = ActiveCameraKind::NoneOrMenu;
        details.activeCameraInfoDataRva = kInfoRvaCamera;
    } else if (camVptr == imgBase + kRvaTargetCameraVTable) {
        details.kind = ActiveCameraKind::NoneOrMenu;
        details.activeCameraInfoDataRva = kInfoRvaTargetCamera;
    } else if (camVptr == imgBase + kRvaVehicleCamVTable) {
        details.kind = ActiveCameraKind::VehicleOrTurret3D;
        details.activeCameraInfoDataRva = kInfoRvaVehicleCamera;
    } else if (camVptr == imgBase + kRvaStaticCamVTable) {
        // Wave 8: 多人模式 3D 部署大地图使用未挂载于任何载具/席位/存活士兵的 StaticCamera -> 归类为 NoneOrMenu (CinemaFlat)；
        // 真正坐入固定武器/载具驾驶或炮手位的 StaticCamera 保持 VehicleOrTurret3D！
        bool hasVehicleMount = false;
        bool hasSoldierCb = false;
        ProbeStaticCameraSpawnContext(imgBase, activeCam, hasVehicleMount, hasSoldierCb);
        details.kind = ClassifyStaticCameraWithSpawnContext(hasVehicleMount, hasSoldierCb);
        details.activeCameraInfoDataRva = kInfoRvaStaticCamera;
        if (details.kind == ActiveCameraKind::NoneOrMenu) {
            std::lock_guard<std::mutex> lock(g_mountTransMutex);
            g_mountTransTracker = MountedTransitionTracker{};
        }
    } else if (camVptr == imgBase + kRvaChaseCamVTable) {
        details.kind = ActiveCameraKind::VehicleOrTurret3D;
        details.activeCameraInfoDataRva = kInfoRvaChaseCamera;
    } else if (camVptr == imgBase + kRvaUavCamVTable) {
        details.kind = ActiveCameraKind::VehicleOrTurret3D;
        details.activeCameraInfoDataRva = kInfoRvaUavCamera;
    } else if (camVptr == imgBase + kRvaAnimatedSoldierCamVTable) {
        details.activeCameraInfoDataRva = kInfoRvaAnimatedSoldierCamera;
        // Wave 4 活体实锤：固定武器（维克斯/马克沁/野战炮）与部分载具炮手位复用了 AnimatedSoldierCamera (+0x2CE36D8)
        // 并挂接 ClientComponentTargetCameraCallback (+0x2B04978) -> ClientCameraComponent -> ClientDiceShooterVehicleEntryComponent！
        // 上炮前 ~850ms 过渡动画归为 ForcedCutsceneOrDeath3D（开启防晕黑边），稳态操作归为 VehicleOrTurret3D（无黑边真 6DoF）！
        uintptr_t mountedEntry = 0;
        bool mountedStationary = false;
        if (ProbeMountedGunnerEntryFromCamera(imgBase, activeCam, mountedEntry, mountedStationary) && mountedEntry != 0) {
            uint64_t elapsedMs = 0;
            {
                std::lock_guard<std::mutex> lock(g_mountTransMutex);
                const uint64_t nowMs = GetTickCount64();
                if (!g_mountTransTracker.active || g_mountTransTracker.entryPtr != mountedEntry) {
                    g_mountTransTracker.entryPtr = mountedEntry;
                    g_mountTransTracker.enterTickMs = nowMs;
                    g_mountTransTracker.active = true;
                }
                elapsedMs = (nowMs >= g_mountTransTracker.enterTickMs) ? (nowMs - g_mountTransTracker.enterTickMs) : 0ULL;
            }
            details.kind = (elapsedMs < kMountTransitionComfortMs)
                ? ActiveCameraKind::ForcedCutsceneOrDeath3D
                : ActiveCameraKind::VehicleOrTurret3D;
        } else {
            {
                std::lock_guard<std::mutex> lock(g_mountTransMutex);
                g_mountTransTracker = MountedTransitionTracker{};
            }
            details.kind = ActiveCameraKind::ForcedCutsceneOrDeath3D;
        }
    } else if (camVptr == imgBase + kRvaCameraTrackCamVTable) {
        details.kind = ActiveCameraKind::ForcedCutsceneOrDeath3D;
        details.activeCameraInfoDataRva = kInfoRvaCameraTrackCamera;
    } else if (camVptr == imgBase + kRvaSoldierCameraTrackCamVTable) {
        details.kind = ActiveCameraKind::ForcedCutsceneOrDeath3D;
        details.activeCameraInfoDataRva = kInfoRvaSoldierCameraTrackCamera;
    } else {
        // 3. 查询 VTable 分类缓存；未命中时通过 vtable[0] getType() 静态解码精确白名单分类
        bool hitCache = false;
        {
            std::lock_guard<std::mutex> lock(g_camCacheMutex);
            for (size_t i = 0; i < g_camVTableCacheCount; ++i) {
                if (g_camVTableCache[i].vptr == camVptr) {
                    details.kind = g_camVTableCache[i].kind;
                    details.activeCameraInfoDataRva = g_camVTableCache[i].infoDataRva;
                    hitCache = true;
                    break;
                }
            }
        }

        if (!hitCache) {
            const uintptr_t infoRva = FrostbiteTypeProbe::ResolveObjectInfoDataRva(activeCam);
            ActiveCameraKind resolvedKind = infoRva ? ClassifyInfoDataRva(activeCam, infoRva)
                                                    : ActiveCameraKind::NoneOrMenu;
            if (infoRva == kInfoRvaStaticCamera) {
                bool hasVehicleMount = false;
                bool hasSoldierCb = false;
                ProbeStaticCameraSpawnContext(imgBase, activeCam, hasVehicleMount, hasSoldierCb);
                resolvedKind = ClassifyStaticCameraWithSpawnContext(hasVehicleMount, hasSoldierCb);
            }
            details.kind = resolvedKind;
            details.activeCameraInfoDataRva = infoRva;

            if (infoRva != kInfoRvaStaticCamera) {
                std::lock_guard<std::mutex> lock(g_camCacheMutex);
                if (g_camVTableCacheCount < g_camVTableCache.size()) {
                    g_camVTableCache[g_camVTableCacheCount++] = CameraVTableCacheEntry{ camVptr, infoRva, resolvedKind };
                }
            }
        }
    }

    details.requiresComfortVignette = RequiresComfortVignette(details.kind);

    // 4. 读取实时士兵眼高（优先 RenderView::localTransform.y +0x034，回退 VeniceFPSCamera +0x044）
    uintptr_t grPtr = 0, view0Va = 0;
    if (SafeReadMem(imgBase + kRvaGameRendererSingleton, &grPtr, sizeof(grPtr)) && IsValidUserPtr(grPtr) &&
        SafeReadMem(grPtr + kOffViewsBeginInRenderer, &view0Va, sizeof(view0Va)) && IsValidUserPtr(view0Va))
    {
        float rvEyeY = 0.0f;
        if (SafeReadMem(view0Va + kOffRenderViewLocalEyeY, &rvEyeY, sizeof(rvEyeY)) &&
            std::isfinite(rvEyeY) && rvEyeY >= 0.15f && rvEyeY <= 2.30f)
        {
            details.localEyeHeightMeters = rvEyeY;
            details.hasLocalEyeHeight = true;
        }
    }
    if (!details.hasLocalEyeHeight && details.kind == ActiveCameraKind::InfantryFirstPerson) {
        float camEyeY = 0.0f;
        if (SafeReadMem(activeCam + kOffFpsCamLocalEyeY, &camEyeY, sizeof(camEyeY)) &&
            std::isfinite(camEyeY) && camEyeY >= 0.15f && camEyeY <= 2.30f)
        {
            details.localEyeHeightMeters = camEyeY;
            details.hasLocalEyeHeight = true;
        }
    }

    if (outDetails) *outDetails = details;
    return details.kind;
}

void FrostbiteWeaponBridge::RestoreWeaponOverrides() {
    UninstallAllShadowVTables();

    if (m_savedOverrides.aimingDataPatched && IsValidUserPtr(m_savedOverrides.aimingDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.aimingDataPtr) == kInfoRvaAimingSimData) {
            SafeWriteByte(m_savedOverrides.aimingDataPtr + kOffAimDataUpdateCameraFov, m_savedOverrides.origUpdateCameraFov);
        }
        m_savedOverrides.aimingDataPatched = false;
        m_savedOverrides.aimingDataPtr = 0;
    }

    if (m_savedOverrides.firingDataPatched && IsValidUserPtr(m_savedOverrides.firingFuncDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.firingFuncDataPtr) == kInfoRvaFiringFunctionData) {
            SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotForceSpawnToCam, m_savedOverrides.origForceSpawnToCamera);
            SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotActiveForceSpawnToCam, m_savedOverrides.origActiveForceSpawnToCamera);
            SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotSpawnVisualAtBone, m_savedOverrides.origSpawnVisualAtBone);
            SafeWriteMem(m_savedOverrides.firingFuncDataPtr + kOffFfdShotInitialPosition, &m_savedOverrides.origInitialPosition, sizeof(DirectX::XMFLOAT4));
            SafeWriteMem(m_savedOverrides.firingFuncDataPtr + kOffFfdShotInitialDirection, &m_savedOverrides.origInitialDirection, sizeof(DirectX::XMFLOAT4));
        }
        m_savedOverrides.firingDataPatched = false;
        m_savedOverrides.firingFuncDataPtr = 0;
    }

    if (m_savedOverrides.soldierDataPatched && IsValidUserPtr(m_savedOverrides.soldierEntityDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.soldierEntityDataPtr) == kInfoRvaSoldierEntityData) {
            SafeWriteByte(m_savedOverrides.soldierEntityDataPtr + kOffSoldierDataAimFollowEye, m_savedOverrides.origAimFollowEye);
        }
        m_savedOverrides.soldierDataPatched = false;
        m_savedOverrides.soldierEntityDataPtr = 0;
    }

    if (m_savedOverrides.mountedCamDataPatched && IsValidUserPtr(m_savedOverrides.mountedCamCompDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedCamCompDataPtr) == kInfoRvaCameraCompData) {
            SafeWriteByte(m_savedOverrides.mountedCamCompDataPtr + kOffAltViewEnabledInCamCompData, m_savedOverrides.origMountedAltViewEnabled);
        }
        m_savedOverrides.mountedCamDataPatched = false;
        m_savedOverrides.mountedCamCompDataPtr = 0;
    }

    if (m_savedOverrides.mountedAltViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedAltViewDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewDataPtr) == kInfoRvaAltCameraViewData) {
            SafeWriteByte(m_savedOverrides.mountedAltViewDataPtr + kOffAltViewLockMesh, m_savedOverrides.origAltViewLockMesh);
        }
        m_savedOverrides.mountedAltViewLockPatched = false;
        m_savedOverrides.mountedAltViewDataPtr = 0;
    }

    if (m_savedOverrides.mountedRegViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedRegViewCamDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedRegViewCamDataPtr) == kInfoRvaCameraCompData) {
            SafeWriteByte(m_savedOverrides.mountedRegViewCamDataPtr + kOffRegViewLockMeshInCamCompData, m_savedOverrides.origRegViewLockMesh);
        }
        m_savedOverrides.mountedRegViewLockPatched = false;
        m_savedOverrides.mountedRegViewCamDataPtr = 0;
    }

    if (m_savedOverrides.mountedAltViewFadePatched && IsValidUserPtr(m_savedOverrides.mountedAltViewFadeDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewFadeDataPtr) == kInfoRvaAltCameraViewData) {
            SafeWriteByte(m_savedOverrides.mountedAltViewFadeDataPtr + kOffAltViewFadeToBlack, m_savedOverrides.origAltViewFadeToBlack);
        }
        m_savedOverrides.mountedAltViewFadePatched = false;
        m_savedOverrides.mountedAltViewFadeDataPtr = 0;
    }

    if (m_savedOverrides.mountedBombCamMeshPatched && IsValidUserPtr(m_savedOverrides.mountedBombCamMeshDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedBombCamMeshDataPtr) == kInfoRvaCameraCompData) {
            SafeWriteByte(m_savedOverrides.mountedBombCamMeshDataPtr + kOffEnableCamMeshInCamCompData, m_savedOverrides.origEnableCameraMesh);
        }
        m_savedOverrides.mountedBombCamMeshPatched = false;
        m_savedOverrides.mountedBombCamMeshDataPtr = 0;
    }

    RestoreExtraWeaponOverrides();
}

void FrostbiteWeaponBridge::OnSimulationOrRenderTick(const WeaponBridgeInput& input, WeaponBridgeState& outState) {
    using namespace DirectX;
    EnsureImageBoundsCached();
    outState = WeaponBridgeState{};

    // 1. 实时相机分类与士兵眼高
    CameraClassificationState camDetails{};
    const ActiveCameraKind liveCamKind = ClassifyActiveCamera(&camDetails);
    const ActiveCameraKind effectiveCamKind =
        (input.cameraKind != ActiveCameraKind::NoneOrMenu) ? input.cameraKind : liveCamKind;
    outState.cameraKind = effectiveCamKind;
    outState.localEyeHeightMeters = camDetails.hasLocalEyeHeight ? camDetails.localEyeHeightMeters
                                                                 : input.liveLocalEyeHeightMeters;

    // 2. 退出 VR 或处于主菜单/加载时：立即恢复原版 2D HUD 与所有武器覆写，并关闭原生输入注入
    if (!input.vrActive || effectiveCamKind == ActiveCameraKind::NoneOrMenu) {
        g_hideAll1pForCurrentRenderPass.store(false, std::memory_order_release);
        ClearSimInfantryAimServo();
        if (!g_ikbShadowInstalled.load(std::memory_order_acquire)) {
            EnsureBorderInputNodeReady(g_cachedImgBase, input.frameTickCounter);
        }
        NativeContinuousSnapshot offCont{};
        PublishNativeContinuous(offCont);
        ReleaseVehicleSyntheticKeys();
        ResetAimAssistCalibration();
        ClearLiveForegrip();
        g_ikCrossfadeAlpha = 0.0f;
        g_3dGameplaySeconds = 0.0f;
        g_selfTestLoggedThisEntry = false;
        g_hasMountedSmoothedFwd = false;
        g_lastMountedEntryPtr = 0;
        g_spadeGripHasLatchedBarYaw = false;
        g_spadeGripLatchedBarYawRad = 0.0f;
        g_mountedArmsWalkedAway = false;
        g_hasMountedSeatHullYawOffset = false;
        g_mountedSeatHullYawOffsetRad = 0.0f;
        g_mountedSeatHullOffsetEntry = 0;
        g_tripodParkedAimDir = XMFLOAT3(0.0f, 0.0f, -1.0f);
        g_tripodHasParkedAimDir = false;
        g_tripodVirtualPivot = XMFLOAT3(0.0f, 0.0f, 0.0f);
        g_tripodPrevGripMask = 0;
        g_tripodPrevRecenterEpoch = 0;
        g_lastMountedRayDist = 60.0f;
        g_prevMountedCwcTicks = 0;
        g_mountedSeatLiveness = FrostbiteWeaponBridge::MountedSeatLivenessState{};
        g_mortarRuntime = FrostbiteWeaponBridge::MortarRuntimeState{};
        g_auto1pCameraToggleCooldownSec = 0.0f;
        g_cavalrySaddleEntryPtr = 0;
        g_cavalrySmoothedSaddleY = 0.0f;
        g_cavalryHeadFilter = FrostbiteWeaponBridge::CavalryHeadLocalFilterState{};
        ClearLiveCavalryRiderHead();
        g_d4CockpitEntryPtr = 0;
        g_hasD4CockpitLocalOffset = false;
        g_d4CockpitLocalOffset = XMFLOAT3(0.0f, 0.79f, 0.68f);
        g_prevW1RigSnapTurnYaw = 0.0f;
        g_grenadeHmdAimTimerSec = 0.0f;
        g_infantryRecoil = InfantryRecoilSpringState{};
        g_cachedWeaponOptics = CachedRuntimeWeaponOptics{};
        {
            std::lock_guard<std::mutex> lock(g_switchWatchdogMutex);
            g_switchWatchdogPending = false;
        }
        m_prevMountedOverheat = 0.0f;
        m_prevMountedWeaponPtr = 0;
        RestoreVanillaHudDrawEnable();
        RestoreWeaponOverrides();
        outState.vanillaHudHidden = false;
        outState.nativeBorderInputActive = IsNativeInputHookActive();
        outState.nativeInputTicks = g_nativeInputTicks.load(std::memory_order_relaxed);
        outState.nativePulseCount = g_nativePulseCount.load(std::memory_order_relaxed);
        outState.inProcessKeyboardActive = IsInProcessKeyboardActive();
        outState.inProcessKeyboardTicks  = g_ikbHookTicks.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_lastState = outState;
        return;
    }

    // 2a. Wave 2.3: 提取 HMD 与士兵原生未覆写相机水平 XZ 基底（供 TransformHmdStickToSoldierBody 精确 2D 点积投影）
    XMFLOAT4X4 effectiveIncomingCamMat{};
    bool hasEffectiveIncomingCam = false;
    if (input.hasIncomingCameraWorldMatrix && IsOrthonormal3x3(input.incomingCameraWorldMatrix)) {
        effectiveIncomingCamMat = input.incomingCameraWorldMatrix;
        hasEffectiveIncomingCam = true;
    } else {
        hasEffectiveIncomingCam = TryReadLiveCameraWorldMatrix(g_cachedImgBase, camDetails.activeCameraPtr, effectiveIncomingCamMat);
    }

    XMFLOAT2 hmdRightXZ{ 1.0f, 0.0f }, hmdFwdXZ{ 0.0f, -1.0f };
    XMFLOAT2 bodyRightXZ{ 1.0f, 0.0f }, bodyFwdXZ{ 0.0f, -1.0f };
    const bool hasHmdBasis = ExtractHorizBasisXZ(input.hmdWorldMatrix, hmdRightXZ, hmdFwdXZ);
    const bool hasBodyBasis = hasEffectiveIncomingCam && ExtractHorizBasisXZ(effectiveIncomingCamMat, bodyRightXZ, bodyFwdXZ);
    if (hasHmdBasis) {
        outState.hmdRightXZ = hmdRightXZ;
        outState.hmdFwdXZ = hmdFwdXZ;
    }
    if (hasHmdBasis && hasBodyBasis) {
        outState.bodyRightXZ = bodyRightXZ;
        outState.bodyFwdXZ = bodyFwdXZ;
        const float hmdFwdInBodyRight = hmdFwdXZ.x * bodyRightXZ.x + hmdFwdXZ.y * bodyRightXZ.y;
        const float hmdFwdInBodyFwd   = hmdFwdXZ.x * bodyFwdXZ.x   + hmdFwdXZ.y * bodyFwdXZ.y;
        outState.hmdToBodyForwardXZ   = XMFLOAT2(hmdFwdInBodyRight, hmdFwdInBodyFwd);
        outState.bodyToHmdYawDeltaRad = std::atan2(hmdFwdInBodyRight, hmdFwdInBodyFwd);
        outState.hasBodyBasisXZ       = true;
    }

    // 2b. Wave 2 / 12: 自发现并挂钩 BorderInputNode::preFrameUpdate 堆影子虚表，并发布当前帧原生动作输入
    EnsureBorderInputNodeReady(g_cachedImgBase, input.frameTickCounter);
    {
        NativeContinuousSnapshot cont{};
        cont.active = input.nativeInput.active;
        cont.moveFB = std::clamp(input.nativeInput.moveFB, -1.0f, 1.0f);
        cont.moveLR = std::clamp(input.nativeInput.moveLR, -1.0f, 1.0f);
        cont.moveAlreadyInBodySpace = input.nativeInput.moveAlreadyInBodySpace;
        cont.hasBodyBasisXZ = outState.hasBodyBasisXZ;
        cont.hmdRightXZ     = outState.hmdRightXZ;
        cont.hmdFwdXZ       = outState.hmdFwdXZ;
        cont.bodyRightXZ    = outState.bodyRightXZ;
        cont.bodyFwdXZ      = outState.bodyFwdXZ;
        cont.fire   = input.nativeInput.fire;
        cont.zoom   = input.nativeInput.zoom;
        cont.sprint = input.nativeInput.sprint;
        cont.crouch = input.nativeInput.crouch;
        cont.jump   = input.nativeInput.jump;
        cont.selfRepairHeld      = input.vehicleSelfRepairHeld || input.nativeInput.selfRepairHeld;
        cont.airshipAltitudeAxis = (std::fabs(input.airshipAltitudeAxis) > 0.01f)
            ? input.airshipAltitudeAxis
            : input.nativeInput.airshipAltitudeAxis;
        PublishNativeContinuous(cont);
        if (input.nativeInput.discreteTriggerMask != 0) {
            QueueNativeActionPulseInternal(input.nativeInput.discreteTriggerMask, 4u);
        }
    }

    // 2c. Wave 12: 若为 VehicleOrTurret3D，提前一次探测载具席位上下文（零重复遍历，同时支持 W4 步兵乘员位直通完整 6DoF 枪械/扳手管线！）
    LiveMountedWeaponPointers earlyMounted{};
    const bool hasEarlyMounted =
        (effectiveCamKind == ActiveCameraKind::VehicleOrTurret3D) &&
        ResolveLiveMountedFromActiveCamera(
            g_cachedImgBase,
            camDetails.activeCameraPtr,
            earlyMounted,
            g_mountedSeatLiveness,
            m_savedOverrides.mountedAltViewLockPatched ? m_savedOverrides.mountedAltViewDataPtr : 0,
            m_savedOverrides.origAltViewLockMesh);
    const bool isW4PassengerFromCam =
        hasEarlyMounted &&
        (earlyMounted.seatArchetype == VehicleSeatArchetype::W4_InfantryPassenger);

    // 3. 解析并逐帧 SEH+TypeInfo 重校验本地士兵、血量、武器与 IK 组件（免疫阵亡切人与读档崩溃 A10）
    LiveSoldierPointers ptrs{};
    const bool hasSoldier = ResolveLiveSoldierAndWeapon(
        g_cachedImgBase,
        input.frameTickCounter,
        ptrs,
        isW4PassengerFromCam ? earlyMounted.soldierEntity : 0);
    outState.validSoldier = hasSoldier;
    outState.localSoldierPtr = ptrs.soldier;
    outState.activeWeaponPtr = ptrs.activeWeapon;

    // 读取血量
    if (ptrs.healthComp) {
        float hp = 0.0f, maxHp = 0.0f;
        if (SafeReadMem(ptrs.healthComp + 0x20, &hp, sizeof(hp)) &&
            SafeReadMem(ptrs.healthComp + 0x24, &maxHp, sizeof(maxHp)) &&
            std::isfinite(hp) && std::isfinite(maxHp) && maxHp >= 10.0f && maxHp <= 10000.0f)
        {
            outState.health = std::clamp(hp, 0.0f, maxHp);
            outState.maxHealth = maxHp;
            outState.isAlive = (outState.health > 0.01f);
        }
    } else if (hasSoldier) {
        outState.isAlive = true;
    }

    // Wave 12: W4 步兵乘员/维修位（摩托挎斗/侦察车 3 号位/重轰炸机 4 号维修位）同时兼容 VehicleOrTurret3D 与 VeniceFPSCamera：
    //   保持 inMountedWeapon=false、inVehiclePassenger6DoF=true，保留完整步兵 6DoF 枪械/护木/双骨 IK 与维修扳手，
    //   同时导出车体三维姿态 mountBaseWorldMatrix、载具真实血量、人类席位掩码并封锁 3P 视角切换！
    auto extractCamHorizYawTop = [](const XMFLOAT4X4& camM) noexcept -> float {
        const float hLenSq = camM._31 * camM._31 + camM._33 * camM._33;
        return (hLenSq > 1e-4f) ? std::atan2(camM._31, camM._33) : std::atan2(-camM._13, camM._11);
    };
    if (isW4PassengerFromCam) {
        outState.seatArchetype           = VehicleSeatArchetype::W4_InfantryPassenger;
        outState.inVehiclePassenger6DoF  = true;
        outState.inFixedWingAirframe     = earlyMounted.isFixedWingAircraft && !earlyMounted.isWarPigeon3P;
        outState.inMountedWeapon         = false;
        outState.inVehicleDriver         = false;
        outState.mountedEntryPtr         = earlyMounted.entryComp;
        outState.currentEntryOrder       = earlyMounted.entryOrderNumber;
        outState.humanEnterableSeatMask  = earlyMounted.humanEnterableSeatMask;
        outState.humanEnterableSeatCount = earlyMounted.humanEnterableSeatCount;
        outState.hasVehicleHealth        = earlyMounted.hasVehicleHealth;
        outState.vehicleHealth           = earlyMounted.vehicleHealth;
        outState.vehicleMaxHealth        = earlyMounted.vehicleMaxHealth;
        if (earlyMounted.hasVehicleHullTransform || hasEffectiveIncomingCam) {
            XMFLOAT4X4 w4Mat = earlyMounted.hasVehicleHullTransform
                ? ConvertFrostbiteLinearToCameraMatrix(earlyMounted.vehicleHullTransform)
                : effectiveIncomingCamMat;
            if (hasEffectiveIncomingCam) {
                w4Mat._41 = effectiveIncomingCamMat._41;
                w4Mat._42 = effectiveIncomingCamMat._42;
                w4Mat._43 = effectiveIncomingCamMat._43;
                w4Mat._44 = 1.0f;
            }
            outState.mountBaseWorldMatrix  = w4Mat;
            outState.hasMountHullTransform = true;
            outState.hasVehicleFullAttitude = true;
            outState.mountHullYawRad       = extractCamHorizYawTop(w4Mat);
            outState.mountAnchorWorldPos   = XMFLOAT3(w4Mat._41, w4Mat._42, w4Mat._43);
            ExtractPitchRollFromCameraMatrix(w4Mat, outState.vehicleHullPitchRad, outState.vehicleHullRollRad);
        }
        NativeContinuousSnapshot cont{};
        if (TryReadNativeContinuous(cont)) {
            cont.blockToggleCamera = true;
            PublishNativeContinuous(cont);
        }
    } else if (effectiveCamKind == ActiveCameraKind::InfantryFirstPerson && hasSoldier && ptrs.localPlayer != 0) {
        uintptr_t attachedVeh = 0;
        if (SafeReadMem(ptrs.localPlayer + kOffAttachedControllableInPlayer, &attachedVeh, sizeof(attachedVeh)) &&
            IsVehicleEntityObject(attachedVeh, g_cachedImgBase))
        {
            int32_t attEntryId = -1;
            SafeReadMem(ptrs.localPlayer + kOffAttachedEntryIdInPlayer, &attEntryId, sizeof(attEntryId));

            uintptr_t vehData = 0, compColl = 0, vehHc = 0;
            const bool hasAttCompColl =
                SafeReadMem(attachedVeh + kOffCompCollInEntity, &compColl, sizeof(compColl)) &&
                IsValidUserPtr(compColl);

            // Wave 13.2 活体占座硬校验：必须校验 attEntryId >= 0 且 attachedVeh 内确实存在 entry + 0x190 == ptrs.localPlayer 的席位！
            // 彻底杜绝从马上下来 / 从敞篷乘员位下车后 ClientPlayer::m_attachedControllable (+0x1D38) 残留指针把徒步步兵锁死在马背/车体局部移动系！
            uintptr_t verifiedOccupantEntry = 0;
            int32_t verifiedEntryOrder = attEntryId;
            if (attEntryId >= 0 && attEntryId < 8 && hasAttCompColl) {
                uint8_t totalCount = 0;
                if (!SafeReadMem(compColl + 0x09, &totalCount, 1) || totalCount == 0) {
                    SafeReadMem(compColl + 0x08, &totalCount, 1);
                }
                const int maxScan = (std::min)(static_cast<int>(totalCount), 128);
                for (int idx = 0; idx < maxScan; ++idx) {
                    uintptr_t comp = 0;
                    if (!SafeReadMem(compColl + 0x20 + static_cast<size_t>(idx) * 0x20, &comp, sizeof(comp)) ||
                        !IsValidUserPtr(comp) || (comp & 0x7) != 0)
                    {
                        continue;
                    }
                    if (!vehHc && IsVehicleHealthComponentObject(comp, g_cachedImgBase)) {
                        vehHc = comp;
                    }
                    if (!IsMountedEntryObject(comp, g_cachedImgBase)) {
                        continue;
                    }
                    uintptr_t entryPlayer = 0;
                    if (SafeReadMem(comp + kOffPlayerInEntry, &entryPlayer, sizeof(entryPlayer)) &&
                        entryPlayer == ptrs.localPlayer)
                    {
                        verifiedOccupantEntry = comp;
                        uintptr_t eData = 0;
                        int32_t eOrder = -1;
                        if (SafeReadMem(comp + kOffEntryDataInEntry, &eData, sizeof(eData)) &&
                            IsValidUserPtr(eData) &&
                            SafeReadMem(eData + kOffEntryOrderInEntryData, &eOrder, sizeof(eOrder)) &&
                            eOrder >= 0 && eOrder < 8)
                        {
                            verifiedEntryOrder = eOrder;
                        }
                    }
                }
            }

            if (verifiedOccupantEntry != 0) {
                std::string attVehCat, attVehType, attVehSid;
                uint8_t attHeavyStat = 0;
                if (SafeReadMem(attachedVeh + kOffVehicleDataInVehicle, &vehData, sizeof(vehData)) && IsValidUserPtr(vehData)) {
                    uintptr_t pCat = 0, pType = 0, pSid = 0;
                    if (SafeReadMem(vehData + kOffVehCategoryInVehData, &pCat, sizeof(pCat))) ReadSafeAsciiCString(pCat, attVehCat);
                    if (SafeReadMem(vehData + kOffVehTypeStrInVehData, &pType, sizeof(pType))) ReadSafeAsciiCString(pType, attVehType);
                    if (SafeReadMem(vehData + kOffVehNameSidInVehData, &pSid, sizeof(pSid))) ReadSafeAsciiCString(pSid, attVehSid);
                    SafeReadMem(vehData + kOffVehIsHeavyStationaryInVehData, &attHeavyStat, 1);
                }

                const bool isAttachedHorse =
                    ContainsCaseInsensitive(attVehCat, "horse") ||
                    ContainsCaseInsensitive(attVehType, "horse") ||
                    ContainsCaseInsensitive(attVehSid, "horse");
                const bool isAttachedStationary =
                    IsStationaryVehicleMetadata(attVehCat, attVehType, attVehSid, attHeavyStat != 0);

                const XMFLOAT3 refPos = hasEffectiveIncomingCam
                    ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                    : input.soldierBaseWorldPos;
                const XMFLOAT3* pRefPos =
                    (std::isfinite(refPos.x) && std::isfinite(refPos.y) && std::isfinite(refPos.z))
                    ? &refPos
                    : nullptr;

                auto isWithinHullProximity = [&](const XMFLOAT4X4& hullM) noexcept -> bool {
                    if (!pRefPos) return true;
                    const float dx = hullM._41 - pRefPos->x;
                    const float dz = hullM._43 - pRefPos->z;
                    return (dx * dx + dz * dz) <= (6.0f * 6.0f);
                };

                if (isAttachedHorse) {
                    XMFLOAT4X4 horseHullFb{};
                    const bool hasHorseHull = ReadVehicleHullWorldTransform(
                        attachedVeh, hasAttCompColl ? compColl : 0, g_cachedImgBase, horseHullFb, pRefPos);
                    if (!hasHorseHull || isWithinHullProximity(horseHullFb)) {
                        // 战马骑兵在非 VehicleOrTurret3D 过渡帧绝不误归类为 W4_InfantryPassenger，同时保持马鞍 +2.25m 眼位防单帧掉地！
                        outState.seatArchetype          = VehicleSeatArchetype::D5_CavalryRider;
                        outState.inCavalryRider         = true;
                        outState.inVehiclePassenger6DoF = false;
                        outState.hasVehicleFullAttitude = false;
                        outState.mountedEntryPtr        = verifiedOccupantEntry;
                        outState.currentEntryOrder      = 0;
                        outState.hasCavalryAimYaw       = true;
                        outState.cavalryAimYawRad       = extractCamHorizYawTop(input.hmdWorldMatrix);
                        outState.hasVehicleHealth = ReadVehicleHullHealth(
                            attachedVeh, vehData, vehHc, g_cachedImgBase,
                            outState.vehicleHealth, outState.vehicleMaxHealth);

                        if (hasHorseHull) {
                            const float hLenSq = horseHullFb._31 * horseHullFb._31 + horseHullFb._33 * horseHullFb._33;
                            const float horseYaw = (hLenSq > 1e-4f)
                                ? std::atan2(-horseHullFb._31, -horseHullFb._33)
                                : std::atan2(horseHullFb._13, -horseHullFb._11);
                            const bool resetTransientY = (g_cavalrySaddleEntryPtr != verifiedOccupantEntry) || !g_cavalryHeadFilter.initialized;
                            if (g_cavalrySaddleEntryPtr != verifiedOccupantEntry) {
                                g_cavalrySaddleEntryPtr = verifiedOccupantEntry;
                            }
                            LiveCavalryRiderHeadSnapshot liveHead{};
                            const bool hasLiveHead = TryReadLiveCavalryRiderHead(liveHead) &&
                                liveHead.valid &&
                                (liveHead.soldierPtr == ptrs.soldier);
                            float horsePitchRad = 0.0f;
                            const XMFLOAT3 saddleEyePos = ComputeCavalryRiderHeadBoundEyeWorldPos(
                                true,
                                horseHullFb,
                                hasLiveHead,
                                liveHead.headWorldPos,
                                liveHead.isNeckFallback,
                                input.deltaTimeSeconds,
                                resetTransientY,
                                g_cavalryHeadFilter,
                                &horsePitchRad);
                            g_cavalrySmoothedSaddleY = saddleEyePos.y;
                            outState.hasCavalryLiveHeadBone = hasLiveHead;
                            outState.vehicleHullPitchRad = horsePitchRad;
                            XMFLOAT4X4 flatHorseMat{};
                            XMStoreFloat4x4(&flatHorseMat, XMMatrixRotationY(horseYaw));
                            flatHorseMat._41 = saddleEyePos.x;
                            flatHorseMat._42 = saddleEyePos.y;
                            flatHorseMat._43 = saddleEyePos.z;
                            flatHorseMat._44 = 1.0f;
                            outState.hasMountHullTransform = true;
                            outState.mountHullYawRad       = horseYaw;
                            outState.mountAnchorWorldPos   = saddleEyePos;
                            outState.mountBaseWorldMatrix  = flatHorseMat;
                        }
                        if (ptrs.soldier && (ptrs.ant1Entity || ptrs.ant3Entity)) {
                            EnsureMountedGunnerBodyBound(
                                ptrs.soldier,
                                ptrs.ant1Entity,
                                ptrs.ant3Entity,
                                g_cachedImgBase,
                                input.frameTickCounter);
                            if (ptrs.ant3Entity) {
                                EnsureAnt3Sub50ShadowVTable(g_cachedImgBase, ptrs.ant3Entity);
                            }
                            XMFLOAT3 hmdPosF(input.hmdWorldMatrix._41, input.hmdWorldMatrix._42, input.hmdWorldMatrix._43);
                            XMFLOAT3 hmdRightF(input.hmdWorldMatrix._11, input.hmdWorldMatrix._12, input.hmdWorldMatrix._13);
                            XMFLOAT3 hmdUpF(input.hmdWorldMatrix._21, input.hmdWorldMatrix._22, input.hmdWorldMatrix._23);
                            XMFLOAT3 hmdBackXZ(input.hmdWorldMatrix._31, 0.0f, input.hmdWorldMatrix._33);
                            const float hbLen = std::sqrt(hmdBackXZ.x * hmdBackXZ.x + hmdBackXZ.z * hmdBackXZ.z);
                            if (hbLen > 1e-4f) { hmdBackXZ.x /= hbLen; hmdBackXZ.z /= hbLen; }
                            else { hmdBackXZ = XMFLOAT3(0.0f, 0.0f, 1.0f); }
                            SimMountedBodySnapshot transBodySnap{};
                            transBodySnap.active = true;
                            transBodySnap.hideBody = true;
                            transBodySnap.isCavalryRider = true;
                            transBodySnap.cavalry6DofHandsActive = input.enable1pArmIk;
                            transBodySnap.isRightHandTracked = input.isRightHandTracked;
                            transBodySnap.isLeftHandTracked = input.isLeftHandTracked;
                            transBodySnap.soldierPtr = ptrs.soldier;
                            transBodySnap.ant1EntityPtr = ptrs.ant1Entity;
                            transBodySnap.ant3EntityPtr = ptrs.ant3Entity;
                            transBodySnap.hmdPosF = hmdPosF;
                            transBodySnap.hmdRightF = hmdRightF;
                            transBodySnap.hmdUpF = hmdUpF;
                            transBodySnap.hmdBackXZF = hmdBackXZ;
                            transBodySnap.neckTuckWorldF = XMFLOAT3(
                                hmdPosF.x + 0.42f * hmdBackXZ.x,
                                hmdPosF.y - 0.48f,
                                hmdPosF.z + 0.42f * hmdBackXZ.z);
                            transBodySnap.hasHorseHullOrigin = hasHorseHull;
                            transBodySnap.horseHullOriginF = hasHorseHull
                                ? XMFLOAT3(horseHullFb._41, horseHullFb._42, horseHullFb._43)
                                : XMFLOAT3(0.0f, 0.0f, 0.0f);
                            transBodySnap.fbWeaponWorldMat = ConvertOpenXrToFrostbiteWeaponMatrix(input.rightHandWorldMatrix);
                            transBodySnap.leftHandWorldMat = input.leftHandWorldMatrix;
                            PublishSimMountedBody(transBodySnap);
                            ApplyMountedBodyHideOverride(transBodySnap, 0, false);
                        }
                    }
                } else if (!isAttachedStationary && verifiedEntryOrder > 0 && verifiedEntryOrder < 8) {
                    XMFLOAT4X4 hullFb{};
                    const bool hasHull = ReadVehicleHullWorldTransform(
                        attachedVeh, hasAttCompColl ? compColl : 0, g_cachedImgBase, hullFb, pRefPos);
                    if (!hasHull || isWithinHullProximity(hullFb)) {
                        outState.seatArchetype          = VehicleSeatArchetype::W4_InfantryPassenger;
                        outState.inVehiclePassenger6DoF = true;
                        outState.inFixedWingAirframe    = IsFixedWingAircraftVehicle(
                            attVehCat.c_str(), attVehType.c_str(), attVehSid.c_str(), nullptr);
                        outState.mountedEntryPtr        = verifiedOccupantEntry;
                        outState.currentEntryOrder      = verifiedEntryOrder;

                        uint8_t seatMask = static_cast<uint8_t>(1u << verifiedEntryOrder);
                        if (hasAttCompColl) {
                            uint8_t totalCount = 0;
                            if (!SafeReadMem(compColl + 0x09, &totalCount, 1) || totalCount == 0) {
                                SafeReadMem(compColl + 0x08, &totalCount, 1);
                            }
                            const int maxScan = (std::min)(static_cast<int>(totalCount), 128);
                            for (int idx = 0; idx < maxScan; ++idx) {
                                uintptr_t comp = 0;
                                if (!SafeReadMem(compColl + 0x20 + static_cast<size_t>(idx) * 0x20, &comp, sizeof(comp)) ||
                                    !IsValidUserPtr(comp) || (comp & 0x7) != 0)
                                {
                                    continue;
                                }
                                if (IsMountedEntryObject(comp, g_cachedImgBase)) {
                                    uintptr_t eData = 0;
                                    int32_t eOrder = -1;
                                    uint8_t forbidden = 0;
                                    if (SafeReadMem(comp + kOffEntryDataInEntry, &eData, sizeof(eData)) && IsValidUserPtr(eData) &&
                                        SafeReadMem(eData + kOffEntryOrderInEntryData, &eOrder, sizeof(eOrder)) &&
                                        eOrder >= 0 && eOrder < 8)
                                    {
                                        SafeReadMem(eData + kOffEntryForbiddenForHuman, &forbidden, 1);
                                        if (forbidden == 0) {
                                            seatMask |= static_cast<uint8_t>(1u << eOrder);
                                        }
                                    }
                                }
                            }
                        }
                        outState.humanEnterableSeatMask  = seatMask;
                        outState.humanEnterableSeatCount = CountHumanEnterableSeats(seatMask);
                        outState.hasVehicleHealth = ReadVehicleHullHealth(
                            attachedVeh, vehData, vehHc, g_cachedImgBase,
                            outState.vehicleHealth, outState.vehicleMaxHealth);
                        if (hasHull || hasEffectiveIncomingCam) {
                            XMFLOAT4X4 w4Mat = hasHull ? ConvertFrostbiteLinearToCameraMatrix(hullFb) : effectiveIncomingCamMat;
                            if (hasEffectiveIncomingCam) {
                                w4Mat._41 = effectiveIncomingCamMat._41;
                                w4Mat._42 = effectiveIncomingCamMat._42;
                                w4Mat._43 = effectiveIncomingCamMat._43;
                                w4Mat._44 = 1.0f;
                            }
                            outState.mountBaseWorldMatrix   = w4Mat;
                            outState.hasMountHullTransform  = true;
                            outState.hasVehicleFullAttitude = hasHull;
                            outState.mountHullYawRad        = extractCamHorizYawTop(w4Mat);
                            outState.mountAnchorWorldPos    = XMFLOAT3(w4Mat._41, w4Mat._42, w4Mat._43);
                            if (hasHull) {
                                ExtractPitchRollFromCameraMatrix(w4Mat, outState.vehicleHullPitchRad, outState.vehicleHullRollRad);
                            }
                        }
                        NativeContinuousSnapshot cont{};
                        if (TryReadNativeContinuous(cont)) {
                            cont.blockToggleCamera = true;
                            PublishNativeContinuous(cont);
                        }
                    }
                }
            }
        }
    }

    // Wave 13.2: 徒步步兵优先从真实物理移动朝向源 AimAssist (m_fpsAimer = *(aimSim+0x28), +0x20) 提取水平移动基底！
    //   即便处于医疗兵扎针复活起身、上下马/上下车、翻越等强制动画过渡帧（此时 VeniceFPSCamera 已被 sim+0x30 旋转而 m_fpsAimer 尚未完全跟上），
    //   TransformHmdStickToSoldierBody 依然能精确投影 HMD 朝向到真实士兵物理前进轴，彻底根除移动正方向锁死！
    if (effectiveCamKind == ActiveCameraKind::InfantryFirstPerson &&
        !outState.inCavalryRider &&
        !outState.inVehiclePassenger6DoF &&
        hasSoldier &&
        hasHmdBasis &&
        ptrs.aimingSim != 0)
    {
        uintptr_t simVp = 0, fpsAimer = 0;
        float aimAssistYaw = 0.0f;
        XMFLOAT2 aimRightXZ{}, aimFwdXZ{};
        if (SafeReadMem(ptrs.aimingSim, &simVp, sizeof(simVp)) &&
            simVp == g_cachedImgBase + kRvaSoldierAimingSimVTable &&
            SafeReadMem(ptrs.aimingSim + 0x28, &fpsAimer, sizeof(fpsAimer)) &&
            IsValidUserPtr(fpsAimer) && (fpsAimer & 0x7) == 0 && fpsAimer != ptrs.aimingSim &&
            SafeReadMem(fpsAimer + 0x20, &aimAssistYaw, sizeof(aimAssistYaw)) &&
            ComputeFrostbiteAimSimBodyBasisXZ(aimAssistYaw, aimRightXZ, aimFwdXZ))
        {
            outState.bodyRightXZ = aimRightXZ;
            outState.bodyFwdXZ   = aimFwdXZ;
            const float hmdFwdInBodyRight = hmdFwdXZ.x * aimRightXZ.x + hmdFwdXZ.y * aimRightXZ.y;
            const float hmdFwdInBodyFwd   = hmdFwdXZ.x * aimFwdXZ.x   + hmdFwdXZ.y * aimFwdXZ.y;
            outState.hmdToBodyForwardXZ   = XMFLOAT2(hmdFwdInBodyRight, hmdFwdInBodyFwd);
            outState.bodyToHmdYawDeltaRad = std::atan2(hmdFwdInBodyRight, hmdFwdInBodyFwd);
            outState.hasBodyBasisXZ       = true;

            NativeContinuousSnapshot cont{};
            if (TryReadNativeContinuous(cont)) {
                cont.hasBodyBasisXZ = true;
                cont.bodyRightXZ    = aimRightXZ;
                cont.bodyFwdXZ      = aimFwdXZ;
                PublishNativeContinuous(cont);
            }
        }
    }

    // 3b. 菜单安全 UISettings::DrawEnable (+0x48) 策略：
    //     仅在 VR 激活 + (步兵第一人称存活 或 W4 步兵乘员位) + 未按 X 键查看 HUD + 游戏内归属鼠标光标不可见时才隐藏原版 2D HUD；
    //     主菜单、ESC 暂停菜单（BF1 归属光标可见）、大地图、过场/阵亡引言、未接管载具一律立即恢复原版 HUD！
    const bool cursorVisible = IsInGameMenuCursorActiveForTrackedWindow();
    const bool keepMortarMinimapGrace = (g_mortarRuntime.latchedAnchor && g_mortarRuntime.entryGraceTimerSec > 0.0f);
    const bool shouldHideHud = ShouldHideVanillaHud(
        input.vrActive,
        effectiveCamKind,
        hasSoldier && outState.isAlive,
        input.allowVanillaHudPeek,
        cursorVisible,
        isW4PassengerFromCam,
        false);
    if (shouldHideHud) {
        outState.vanillaHudHidden = SetVanillaHudDrawEnable(
            false,
            keepMortarMinimapGrace && !input.immersiveMode,
            input.immersiveMode);
    } else if (effectiveCamKind == ActiveCameraKind::InfantryFirstPerson || isW4PassengerFromCam) {
        RestoreVanillaHudDrawEnable();
        outState.vanillaHudHidden = false;
    }

    // 读取武器静态属性与运行时变体修饰器分类（Wave 11 / 11.1 全兵种光学倍镜 / 玩家自定义倍率 / 战壕潜望镜 / 望远镜反射分类）
    const CachedRuntimeWeaponOptics& runtimeOptics = RefreshRuntimeWeaponOpticsCache(ptrs, input.frameTickCounter);
    if (runtimeOptics.modAimingSimData != 0) {
        ptrs.aimingSimData = runtimeOptics.modAimingSimData;
    }

    int32_t animBaseSet = -1;
    int32_t weaponClassEnum = -1;
    int32_t fireLogicType = 0;
    uint32_t bulletsPerShell = 1;
    std::string swdPersistenceId;
    std::string swdDamageGiverName;
    int32_t baseZoomSightType = 0;
    bool hasBaseWepRenderFov = false;
    float baseWepRenderFovDeg = 55.0f;
    bool enableBreathControl = false;
    bool fadeToBlackInZoom = false;
    bool useWeaponMeshZoom1p = true;
    bool allowPeekOverCover = false;
    bool useDetailedRangeQuery = false;
    float maxRangeMeterDist = 0.0f;
    if (ptrs.soldierWeaponData) {
        uint8_t oneHanded = 0, breathByte = 0, peekByte = 0, rangeByte = 0;
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdIsOneHanded, &oneHanded, 1);
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdAnimBaseSet, &animBaseSet, sizeof(animBaseSet));
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdWeaponClass, &weaponClassEnum, sizeof(weaponClassEnum));
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdEnableBreathControl, &breathByte, 1);
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdAllowPeekOverCover, &peekByte, 1);
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdUseDetailedRangeQuery, &rangeByte, 1);
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdMaxRangeMeterDistance, &maxRangeMeterDist, sizeof(maxRangeMeterDist));
        enableBreathControl = (breathByte != 0);
        allowPeekOverCover = (peekByte != 0);
        useDetailedRangeQuery = (rangeByte != 0);
        if (!std::isfinite(maxRangeMeterDist)) maxRangeMeterDist = 0.0f;

        uintptr_t pPersist = 0, pDmg = 0;
        if (SafeReadMem(ptrs.soldierWeaponData + kOffSwdPersistenceId, &pPersist, sizeof(pPersist)) && IsValidUserPtr(pPersist)) {
            ReadSafeAsciiCString(pPersist, swdPersistenceId, 96);
        }
        if (SafeReadMem(ptrs.soldierWeaponData + kOffSwdDamageGiverName, &pDmg, sizeof(pDmg)) && IsValidUserPtr(pDmg)) {
            ReadSafeAsciiCString(pDmg, swdDamageGiverName, 96);
        }

        uintptr_t wzArr = 0;
        uint32_t wzCnt = 0;
        if (SafeReadMem(ptrs.soldierWeaponData + kOffSwdZoomLevelsArr, &wzArr, sizeof(wzArr)) &&
            IsValidUserPtr(wzArr) &&
            SafeReadMem(wzArr - 4, &wzCnt, sizeof(wzCnt)) &&
            wzCnt >= 1u && wzCnt <= 8u)
        {
            const uint32_t targetIdx = (wzCnt >= 2u) ? 1u : 0u;
            uintptr_t wzData = 0;
            if (SafeReadMem(wzArr + static_cast<size_t>(targetIdx) * sizeof(uintptr_t), &wzData, sizeof(wzData)) &&
                IsValidUserPtr(wzData))
            {
                SafeReadMem(wzData + kOffWepZoomSightType, &baseZoomSightType, sizeof(baseZoomSightType));
                float wRenderFov = 0.0f;
                if (SafeReadMem(wzData + kOffWepZoomRenderFov, &wRenderFov, sizeof(wRenderFov)) &&
                    std::isfinite(wRenderFov) && wRenderFov >= 3.0f && wRenderFov <= 52.0f)
                {
                    baseWepRenderFovDeg = wRenderFov;
                    hasBaseWepRenderFov = true;
                }
            }
        }

        // Wave 3.2: M1911 等副武器 IsOneHanded(+0x216)==0 但 AnimBaseSet==1 (wabsPstl)，统一识别为纯单手手枪！
        outState.isOneHandedWeapon = IsPureOneHandedWeapon(oneHanded != 0, animBaseSet);
    }

    bool hasAdsAimDataFov = false;
    float adsAimDataFovDeg = 55.0f;
    if (ptrs.aimingSimData) {
        uintptr_t zlArr = 0;
        uint32_t zlCnt = 0;
        if (SafeReadMem(ptrs.aimingSimData + kOffAimDataZoomLevelsArr, &zlArr, sizeof(zlArr)) &&
            IsValidUserPtr(zlArr) &&
            SafeReadMem(zlArr - 4, &zlCnt, sizeof(zlCnt)) &&
            zlCnt >= 1u && zlCnt <= 8u)
        {
            const uint32_t primaryAdsIdx = (zlCnt >= 2u) ? 1u : 0u;
            uintptr_t adsZlPtr = 0;
            if (SafeReadMem(zlArr + static_cast<size_t>(primaryAdsIdx) * sizeof(uintptr_t), &adsZlPtr, sizeof(adsZlPtr)) &&
                IsValidUserPtr(adsZlPtr))
            {
                float fovVal = 0.0f;
                if (SafeReadMem(adsZlPtr + kOffZoomLevelFov, &fovVal, sizeof(fovVal)) &&
                    std::isfinite(fovVal) && fovVal >= 3.0f && fovVal <= 65.0f)
                {
                    adsAimDataFovDeg = fovVal;
                    hasAdsAimDataFov = true;
                }
                uint8_t ftb = 0, useMesh = 1;
                if (SafeReadMem(adsZlPtr + kOffZoomLevelFadeToBlack, &ftb, 1)) {
                    fadeToBlackInZoom = (ftb != 0);
                }
                if (SafeReadMem(adsZlPtr + kOffZoomLevelUseWeaponMesh1p, &useMesh, 1)) {
                    useWeaponMeshZoom1p = (useMesh != 0);
                }
            }
        }
    }

    const std::string& effectiveAssetName = !runtimeOptics.unlockAssetName.empty()
        ? runtimeOptics.unlockAssetName
        : (!swdPersistenceId.empty() ? swdPersistenceId : runtimeOptics.blueprintName);

    int32_t zoomSightType = baseZoomSightType;
    if (runtimeOptics.hasModSightType && (runtimeOptics.modSightType != 0 || runtimeOptics.modZoomLevelBestIdx >= 1)) {
        zoomSightType = runtimeOptics.modSightType;
    } else if (zoomSightType == 0 && runtimeOptics.hasAimSimWepZoomData && runtimeOptics.aimSimSightType != 0) {
        zoomSightType = runtimeOptics.aimSimSightType;
    }

    if (runtimeOptics.hasModZoomFlags) {
        fadeToBlackInZoom = runtimeOptics.modFadeToBlack;
        useWeaponMeshZoom1p = runtimeOptics.modUseWeaponMeshZoom1p;
    }

    // Wave 11.3 修正开镜真实世界视场角优先级：
    //   实机日志实锤 WeaponZoomModifier::ZoomRenderFov / WeaponZoomLevelData::RenderFov (8.0° / 10.0°) 是 1P 枪械前景网格渲染 FOV，
    //   并非 3D 世界相机光学放大视场角（曾导致 M1917 压制 3.5x 被误算为 6.0x、莫辛纳甘神射手 4.0x 被误算为 7.4x）！
    //   真正的 3D 世界光学倍率（含玩家配装倍率滑条解锁）存储在 ZoomLevelData::FieldOfView (+0x10)：
    //     (1) 激活变体/倍率解锁 WeaponZoomLevelModifier(idx>=1)->ZoomLevel->FieldOfView (<= 50.0°)
    //     (2) 实时 ClientSoldierAimingSimulation 挂载的 ADS ZoomLevelData::FieldOfView (<= 50.0°)
    //     (3) 变体/基础 SoldierAimingSimulationData::ZoomLevels[1]->FieldOfView (<= 50.0°)
    //     (4) 单级特殊测距配备 (如战壕潜望镜/望远镜) 的 ZoomLevels[0]->FieldOfView 或 *RenderFov 兜底
    const bool hasRuntimeZoomOverride =
        (runtimeOptics.hasModZoomLevel && runtimeOptics.modZoomLevelBestIdx >= 1) ||
        (runtimeOptics.modAimingSimData != 0);
    float effectiveZoomFovDeg = 55.0f;
    if (runtimeOptics.hasModZoomFieldOfView && runtimeOptics.modZoomFieldOfViewDeg <= 50.0f) {
        effectiveZoomFovDeg = runtimeOptics.modZoomFieldOfViewDeg;
    } else if (runtimeOptics.hasAimSimZoomFieldOfView && runtimeOptics.aimSimZoomFieldOfViewDeg <= 50.0f) {
        effectiveZoomFovDeg = runtimeOptics.aimSimZoomFieldOfViewDeg;
    } else if (hasAdsAimDataFov && adsAimDataFovDeg <= 50.0f) {
        effectiveZoomFovDeg = adsAimDataFovDeg;
    } else if (runtimeOptics.hasModZoomFieldOfView && runtimeOptics.modZoomFieldOfViewDeg <= 53.0f) {
        effectiveZoomFovDeg = runtimeOptics.modZoomFieldOfViewDeg;
    } else if (hasAdsAimDataFov && adsAimDataFovDeg <= 53.0f) {
        effectiveZoomFovDeg = adsAimDataFovDeg;
    } else if (runtimeOptics.hasCustomZoomRenderFov) {
        effectiveZoomFovDeg = runtimeOptics.customZoomRenderFovDeg;
    } else if (runtimeOptics.hasModWepRenderFov) {
        effectiveZoomFovDeg = runtimeOptics.modWepRenderFovDeg;
    } else if (runtimeOptics.hasAimSimWepRenderFov) {
        effectiveZoomFovDeg = runtimeOptics.aimSimWepRenderFovDeg;
    } else if (!hasRuntimeZoomOverride && hasBaseWepRenderFov) {
        effectiveZoomFovDeg = baseWepRenderFovDeg;
    } else if (runtimeOptics.hasModZoomFieldOfView) {
        effectiveZoomFovDeg = runtimeOptics.modZoomFieldOfViewDeg;
    } else if (hasAdsAimDataFov) {
        effectiveZoomFovDeg = adsAimDataFovDeg;
    } else if (hasBaseWepRenderFov) {
        effectiveZoomFovDeg = baseWepRenderFovDeg;
    }
    if (ptrs.firingFuncData) {
        SafeReadMem(ptrs.firingFuncData + kOffFfdShotBulletsPerShell, &bulletsPerShell, sizeof(bulletsPerShell));
        SafeReadMem(ptrs.firingFuncData + kOffFfdFireLogicType, &fireLogicType, sizeof(fireLogicType));
        int32_t magCap = 0;
        if (SafeReadMem(ptrs.firingFuncData + kOffFfdAmmoMagCapacity, &magCap, sizeof(magCap)) &&
            magCap > 0 && magCap <= 500)
        {
            outState.ammoMagCapacity = magCap;
        }
        // Wave 5.1: 多弹丸霰弹枪物理弹丸散布锥 (ShotConfigData::NumberOfBulletsPerShell > 1 + WeaponDispersion)
        if (bulletsPerShell > 1u && bulletsPerShell <= 128u) {
            outState.isMultiPelletShotgun = true;
            outState.bulletsPerShell = bulletsPerShell;
            const size_t dispOff = (outState.localEyeHeightMeters < 0.70f)
                ? kOffFfdWeaponDispProneMin
                : ((outState.localEyeHeightMeters < 1.32f) ? kOffFfdWeaponDispCrouchMin : kOffFfdWeaponDispStandMin);
            float minDeg = 0.0f, maxDeg = 0.0f;
            SafeReadMem(ptrs.firingFuncData + dispOff, &minDeg, sizeof(minDeg));
            SafeReadMem(ptrs.firingFuncData + dispOff + sizeof(float), &maxDeg, sizeof(maxDeg));
            const float pelletDeg = (std::isfinite(minDeg) && minDeg > 0.15f && minDeg <= 25.0f)
                ? minDeg
                : ((std::isfinite(maxDeg) && maxDeg > 0.15f && maxDeg <= 25.0f) ? maxDeg : 3.2f);
            outState.shotgunPelletConeRad = pelletDeg * (XM_PI / 180.0f);
        } else {
            outState.isMultiPelletShotgun = false;
            outState.bulletsPerShell = 1u;
            outState.shotgunPelletConeRad = 0.0f;
        }
    }
    outState.validWeapon = (ptrs.activeWeapon != 0);
    outState.rawWeaponClass = weaponClassEnum;
    outState.animBaseSet = animBaseSet;
    {
        const bool isNonFirearm =
            (animBaseSet == 2 /*wabsHgr*/ || animBaseSet == 6 /*wabsBag*/ ||
             weaponClassEnum == 3 /*wcAT: AT Rocket Gun bipod ADS / Dynamite detonate*/ ||
             (weaponClassEnum >= 22 && weaponClassEnum <= 39));
        outState.isFirearmWeapon = !isNonFirearm;
    }
    outState.weaponClass = ClassifyWeaponHaptic(
        outState.isOneHandedWeapon, animBaseSet, weaponClassEnum, fireLogicType, bulletsPerShell);
    {
        const InfantryOpticsClassification optics = ClassifyInfantryWeaponOptics(
            outState.isFirearmWeapon,
            outState.isOneHandedWeapon,
            outState.isMultiPelletShotgun,
            outState.rawWeaponClass,
            outState.ammoMagCapacity,
            effectiveAssetName.c_str(),
            swdDamageGiverName.c_str(),
            zoomSightType,
            effectiveZoomFovDeg,
            enableBreathControl,
            fadeToBlackInZoom,
            allowPeekOverCover,
            useDetailedRangeQuery,
            maxRangeMeterDist,
            useWeaponMeshZoom1p);
        outState.hasMagnifiedRifleScope       = optics.hasMagnifiedRifleScope;
        outState.isTrenchPeriscopeOrBinoculars = optics.isTrenchPeriscopeOrBinoculars;
        outState.isElevatedTrenchPeriscope    = optics.isElevatedTrenchPeriscope;
        outState.opticalSightType             = optics.sightType;
        outState.opticalZoomFovDeg            = optics.zoomFovDeg;
        outState.opticalMagnification         = optics.magnification;
        if (outState.isTrenchPeriscopeOrBinoculars) {
            outState.isFirearmWeapon = false;
        }
    }

    // 读取实时弹药与换弹/拉栓/切枪状态 (活体实锤：WeaponFiring +0x220 loaded / +0x224 reserve / +0x158 state)
    if (ptrs.weaponFiring) {
        int32_t loaded = 0, reserve = 0, wState = 0;
        if (SafeReadMem(ptrs.weaponFiring + kOffAmmoLoadedInWeaponFiring, &loaded, sizeof(loaded)) &&
            SafeReadMem(ptrs.weaponFiring + kOffAmmoReserveInWeaponFiring, &reserve, sizeof(reserve)) &&
            loaded >= 0 && loaded <= 1000 && reserve >= 0 && reserve <= 5000)
        {
            outState.ammoInMag = loaded;
            outState.ammoReserve = reserve;
            if (ptrs.activeWeapon == m_prevWeaponPtr && m_prevAmmoInMag >= 0 && loaded < m_prevAmmoInMag) {
                outState.firedShotThisTick = true;
            }
            m_prevAmmoInMag = loaded;
            m_prevWeaponPtr = ptrs.activeWeapon;
        }
        if (SafeReadMem(ptrs.weaponFiring + kOffWeaponStateInWeaponFiring, &wState, sizeof(wState))) {
            outState.isReloadingOrForcedAnim =
                (wState == 0 || wState == 1 || wState == 7 || wState == 8 ||
                 wState == 10 || wState == 11 || wState == 12);
        }
    } else {
        m_prevAmmoInMag = -1;
        m_prevWeaponPtr = 0;
    }

    // 节流实机遥测证明日志（士兵/武器切换或每 300 帧打印一次）
    static uintptr_t s_lastLoggedSoldier = 0;
    static uintptr_t s_lastLoggedWeapon = 0;
    static uint32_t  s_liveLogCounter = 0;
    ++s_liveLogCounter;
    if (hasSoldier &&
        (ptrs.soldier != s_lastLoggedSoldier || ptrs.activeWeapon != s_lastLoggedWeapon || (s_liveLogCounter % 300 == 1)))
    {
        s_lastLoggedSoldier = ptrs.soldier;
        s_lastLoggedWeapon = ptrs.activeWeapon;
        uint8_t dbgFc = 0, dbgSb = 0, dbgActFc = 0;
        XMFLOAT4 dbgInitDir{}, dbgInitSpd{};
        if (ptrs.firingFuncData) {
            SafeReadMem(ptrs.firingFuncData + kOffFfdShotForceSpawnToCam, &dbgFc, 1);
            SafeReadMem(ptrs.firingFuncData + kOffFfdShotSpawnVisualAtBone, &dbgSb, 1);
            SafeReadMem(ptrs.firingFuncData + kOffFfdShotActiveForceSpawnToCam, &dbgActFc, 1);
            SafeReadMem(ptrs.firingFuncData + kOffFfdShotInitialDirection, &dbgInitDir, sizeof(dbgInitDir));
            SafeReadMem(ptrs.firingFuncData + kOffFfdShotInitialSpeed, &dbgInitSpd, sizeof(dbgInitSpd));
        }
        std::ostringstream oss;
        oss << "[WeaponBridge LIVE] soldier=0x" << std::hex << std::uppercase << ptrs.soldier
            << " HP=" << std::dec << std::fixed << std::setprecision(1) << outState.health << "/" << outState.maxHealth
            << " weapon=0x" << std::hex << ptrs.activeWeapon
            << ", ammo=" << std::dec << outState.ammoInMag << "/" << outState.ammoReserve
            << " (cap=" << outState.ammoMagCapacity << ", oneHanded=" << (outState.isOneHandedWeapon ? 1 : 0)
            << ", anim=" << animBaseSet << ", cls=" << weaponClassEnum
            << ", reload=" << (outState.isReloadingOrForcedAnim ? 1 : 0)
            << ", pid=\"" << effectiveAssetName << "\""
            << ", shot=(fc=" << static_cast<int>(dbgFc) << ",afc=" << static_cast<int>(dbgActFc)
            << ",sb=" << static_cast<int>(dbgSb)
            << ",dir=(" << dbgInitDir.x << "," << dbgInitDir.y << "," << dbgInitDir.z << ")"
            << ",spd=(" << dbgInitSpd.x << "," << dbgInitSpd.y << "," << dbgInitSpd.z << "))"
            << ", optics=" << (outState.hasMagnifiedRifleScope ? "SCOPE" : (outState.isTrenchPeriscopeOrBinoculars ? (outState.isElevatedTrenchPeriscope ? "PERISCOPE" : "BINOC") : "IRON"))
            << "(st=" << outState.opticalSightType << ",fov=" << std::setprecision(1) << outState.opticalZoomFovDeg << ",mag=" << outState.opticalMagnification << "x)"
            << ", shootSpaceCW=0x" << std::hex << ptrs.clientWeapon
            << ", rayOk=" << std::dec << (g_rayCaster.verified ? 1 : 0)
            << ", solHook=" << (g_solShadowInstalled.load(std::memory_order_relaxed) ? 1 : 0)
            << "(hits=" << g_solFovHookHits.load(std::memory_order_relaxed) << ")"
            << ", swcHook=" << (g_swcShadowInstalled.load(std::memory_order_relaxed) ? 1 : 0)
            << "(ticks=" << g_swcHookTicks.load(std::memory_order_relaxed)
            << ",setXf=" << g_swcSetTransformCalls.load(std::memory_order_relaxed) << ")"
            << ", skel=" << (g_torsoHiddenActive.load(std::memory_order_relaxed) ? 1 : 0)
            << "/" << (g_armIkActive.load(std::memory_order_relaxed) ? 1 : 0)
            << "/" << (g_weaponBoneOverrideActive.load(std::memory_order_relaxed) ? 1 : 0)
            << ", ant50Hook=" << (g_ant1Sub50ShadowInstalled.load(std::memory_order_relaxed) ? 1 : 0)
            << "(hits=" << g_ant1Sub50HookHits.load(std::memory_order_relaxed)
            << ",skin48=" << g_skin48WriteTicks.load(std::memory_order_relaxed) << ")"
            << ", nativeIn=" << (IsNativeInputHookActive() ? 1 : 0)
            << "(t=" << g_nativeInputTicks.load(std::memory_order_relaxed)
            << ",p=" << g_nativePulseCount.load(std::memory_order_relaxed) << "))";
        bf1vr::Log(oss.str());
    }

    // 若为强制运镜/阵亡/载具与固定武器相机（不含 W4 步兵乘员位），步兵手持武器逻辑退出；
    // 若为 Phase 1 固定武器或全量陆海空悬停载具席位 (W1-W3 / D1-D3)，则进入零代码补丁载具/炮手位接管分支！
    if (effectiveCamKind != ActiveCameraKind::InfantryFirstPerson && !isW4PassengerFromCam) {
        const bool keepAnt1ForMounted = (effectiveCamKind == ActiveCameraKind::VehicleOrTurret3D);
        UninstallInfantryShadowVTables(keepAnt1ForMounted);
        ClearSimInfantryAimServo();
        RestoreExtraWeaponOverrides();
        if (m_savedOverrides.soldierDataPatched && IsValidUserPtr(m_savedOverrides.soldierEntityDataPtr)) {
            if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.soldierEntityDataPtr) == kInfoRvaSoldierEntityData) {
                SafeWriteByte(m_savedOverrides.soldierEntityDataPtr + kOffSoldierDataAimFollowEye, m_savedOverrides.origAimFollowEye);
            }
            m_savedOverrides.soldierDataPatched = false;
            m_savedOverrides.soldierEntityDataPtr = 0;
        }
        if (m_savedOverrides.firingDataPatched && IsValidUserPtr(m_savedOverrides.firingFuncDataPtr)) {
            if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.firingFuncDataPtr) == kInfoRvaFiringFunctionData) {
                SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotForceSpawnToCam, m_savedOverrides.origForceSpawnToCamera);
                SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotActiveForceSpawnToCam, m_savedOverrides.origActiveForceSpawnToCamera);
                SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotSpawnVisualAtBone, m_savedOverrides.origSpawnVisualAtBone);
                SafeWriteMem(m_savedOverrides.firingFuncDataPtr + kOffFfdShotInitialPosition, &m_savedOverrides.origInitialPosition, sizeof(XMFLOAT4));
                SafeWriteMem(m_savedOverrides.firingFuncDataPtr + kOffFfdShotInitialDirection, &m_savedOverrides.origInitialDirection, sizeof(XMFLOAT4));
            }
            m_savedOverrides.firingDataPatched = false;
            m_savedOverrides.firingFuncDataPtr = 0;
        }
        m_wasBarrelBlocked = false;

        const LiveMountedWeaponPointers& mounted = earlyMounted;
        const bool hasMounted = hasEarlyMounted && mounted.isGunnerSeat;

        if (!hasMounted) {
            UninstallMountedCwcShadowVTable();
            UninstallAnt1Sub50ShadowVTable();
            UninstallAnt3Sub50ShadowVTable();
            ReleaseVehicleSyntheticKeys();
            if (m_savedOverrides.mountedCamDataPatched && IsValidUserPtr(m_savedOverrides.mountedCamCompDataPtr)) {
                if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedCamCompDataPtr) == kInfoRvaCameraCompData) {
                    SafeWriteByte(m_savedOverrides.mountedCamCompDataPtr + kOffAltViewEnabledInCamCompData, m_savedOverrides.origMountedAltViewEnabled);
                }
                m_savedOverrides.mountedCamDataPatched = false;
                m_savedOverrides.mountedCamCompDataPtr = 0;
            }
            if (m_savedOverrides.mountedAltViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedAltViewDataPtr)) {
                if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewDataPtr) == kInfoRvaAltCameraViewData) {
                    SafeWriteByte(m_savedOverrides.mountedAltViewDataPtr + kOffAltViewLockMesh, m_savedOverrides.origAltViewLockMesh);
                }
                m_savedOverrides.mountedAltViewLockPatched = false;
                m_savedOverrides.mountedAltViewDataPtr = 0;
            }
            if (m_savedOverrides.mountedRegViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedRegViewCamDataPtr)) {
                if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedRegViewCamDataPtr) == kInfoRvaCameraCompData) {
                    SafeWriteByte(m_savedOverrides.mountedRegViewCamDataPtr + kOffRegViewLockMeshInCamCompData, m_savedOverrides.origRegViewLockMesh);
                }
                m_savedOverrides.mountedRegViewLockPatched = false;
                m_savedOverrides.mountedRegViewCamDataPtr = 0;
            }
            if (m_savedOverrides.mountedBombCamMeshPatched && IsValidUserPtr(m_savedOverrides.mountedBombCamMeshDataPtr)) {
                if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedBombCamMeshDataPtr) == kInfoRvaCameraCompData) {
                    SafeWriteByte(m_savedOverrides.mountedBombCamMeshDataPtr + kOffEnableCamMeshInCamCompData, m_savedOverrides.origEnableCameraMesh);
                }
                m_savedOverrides.mountedBombCamMeshPatched = false;
                m_savedOverrides.mountedBombCamMeshDataPtr = 0;
            }
            if (m_savedOverrides.aimingDataPatched && IsValidUserPtr(m_savedOverrides.aimingDataPtr)) {
                if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.aimingDataPtr) == kInfoRvaAimingSimData) {
                    SafeWriteByte(m_savedOverrides.aimingDataPtr + kOffAimDataUpdateCameraFov, m_savedOverrides.origUpdateCameraFov);
                }
                m_savedOverrides.aimingDataPatched = false;
                m_savedOverrides.aimingDataPtr = 0;
            }
            RestoreVanillaHudDrawEnable();
            outState.vanillaHudHidden = false;
            g_hasMountedSmoothedFwd = false;
            g_lastMountedEntryPtr = 0;
            g_spadeGripHasLatchedBarYaw = false;
            g_spadeGripLatchedBarYawRad = 0.0f;
            g_mountedArmsWalkedAway = false;
            g_hasMountedSeatHullYawOffset = false;
            g_mountedSeatHullYawOffsetRad = 0.0f;
            g_mountedSeatHullOffsetEntry = 0;
            g_tripodParkedAimDir = XMFLOAT3(0.0f, 0.0f, -1.0f);
            g_tripodHasParkedAimDir = false;
            g_tripodVirtualPivot = XMFLOAT3(0.0f, 0.0f, 0.0f);
            g_tripodPrevGripMask = 0;
            g_tripodPrevRecenterEpoch = 0;
            g_lastMountedRayDist = 60.0f;
            g_prevMountedCwcTicks = 0;
            g_mountedSeatLiveness = FrostbiteWeaponBridge::MountedSeatLivenessState{};
            g_auto1pCameraToggleCooldownSec = 0.0f;
            g_cavalrySaddleEntryPtr = 0;
            g_cavalrySmoothedSaddleY = 0.0f;
            g_cavalryHeadFilter = FrostbiteWeaponBridge::CavalryHeadLocalFilterState{};
            ClearLiveCavalryRiderHead();
            g_d4CockpitEntryPtr = 0;
            g_hasD4CockpitLocalOffset = false;
            g_d4CockpitLocalOffset = XMFLOAT3(0.0f, 0.79f, 0.68f);
            g_prevW1RigSnapTurnYaw = 0.0f;
            const bool isUavOrProjectileCamera = (camDetails.activeCameraInfoDataRva == kInfoRvaUavCamera);
            if (isUavOrProjectileCamera && g_mortarRuntime.latchedAnchor) {
                const XMFLOAT3 uavCamPos = hasEffectiveIncomingCam
                    ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                    : g_mortarRuntime.baseWorldPos;
                StepMortarShellCameraAndBlinkState(
                    g_mortarRuntime,
                    g_mortarRuntime.entryPtr,
                    true,
                    false,
                    uavCamPos,
                    g_mortarRuntime.baseWorldPos,
                    g_mortarRuntime.baseYawRad,
                    input.deltaTimeSeconds,
                    true,
                    true);
                outState.inMortarShellCamera  = g_mortarRuntime.inShellCamera;
                outState.mortarBlinkFadeAlpha = g_mortarRuntime.blinkFadeAlpha;
            } else {
                StepMortarShellCameraAndBlinkState(
                    g_mortarRuntime, 0, false, false, XMFLOAT3{}, XMFLOAT3{}, 0.0f, input.deltaTimeSeconds, isUavOrProjectileCamera);
                outState.inMortarShellCamera  = g_mortarRuntime.inShellCamera;
                outState.mortarBlinkFadeAlpha = g_mortarRuntime.blinkFadeAlpha;
            }
            g_grenadeHmdAimTimerSec = 0.0f;
            g_infantryRecoil = InfantryRecoilSpringState{};
            {
                std::lock_guard<std::mutex> lock(g_switchWatchdogMutex);
                g_switchWatchdogPending = false;
            }
            m_prevMountedOverheat = 0.0f;
            m_prevMountedWeaponPtr = 0;
            outState.nativeBorderInputActive = IsNativeInputHookActive();
            outState.nativeInputTicks = g_nativeInputTicks.load(std::memory_order_relaxed);
            outState.nativePulseCount = g_nativePulseCount.load(std::memory_order_relaxed);
            outState.inProcessKeyboardActive = IsInProcessKeyboardActive();
            outState.inProcessKeyboardTicks  = g_ikbHookTicks.load(std::memory_order_relaxed);
            outState.rayCasterActive = g_rayCaster.verified;
            std::lock_guard<std::mutex> lock(m_stateMutex);
            m_lastState = outState;
            return;
        }

        // ---- Wave 4 / 5 / 12 / 13: 全量载具驾驶位 (D1-D5) 与固定/载具武器炮手位 (W1-W3) 实时接管 ----
        g_grenadeHmdAimTimerSec = 0.0f;
        g_infantryRecoil = InfantryRecoilSpringState{};
        const bool isWarPigeon = mounted.isWarPigeon3P;
        const bool isFixedWingPilot = (mounted.seatArchetype == VehicleSeatArchetype::D4_FixedWingPilot);
        const bool isCavalryRider = (mounted.seatArchetype == VehicleSeatArchetype::D5_CavalryRider);
        const bool isAirborneFixedWingW1 =
            mounted.isFixedWingAircraft &&
            !isWarPigeon &&
            (mounted.seatArchetype == VehicleSeatArchetype::W1_OpenPintle);
        const bool isDriverArchetype =
            (mounted.seatArchetype == VehicleSeatArchetype::D1_TransportDriver ||
             mounted.seatArchetype == VehicleSeatArchetype::D2_CombatDriver ||
             mounted.seatArchetype == VehicleSeatArchetype::D3_HoverAirshipPilot ||
             isFixedWingPilot ||
             isCavalryRider);

        bool hasRegViewMesh = false;
        if (isFixedWingPilot && !isWarPigeon && mounted.cameraCompData) {
            uintptr_t regMesh = 0;
            if (SafeReadMem(mounted.cameraCompData + kOffRegViewMeshInCamCompData, &regMesh, sizeof(regMesh)) &&
                regMesh != 0)
            {
                hasRegViewMesh = true;
            }
        }
        const XMFLOAT4X4 d4HullCam = (isFixedWingPilot && !isWarPigeon)
            ? (mounted.hasVehicleHullTransform
                ? ConvertFrostbiteLinearToCameraMatrix(mounted.vehicleHullTransform)
                : (hasEffectiveIncomingCam ? effectiveIncomingCamMat : MakeIdentityFloat4x4()))
            : MakeIdentityFloat4x4();
        const bool isBellyBombCam = (isFixedWingPilot && !isWarPigeon) &&
            IsAircraftBellyBombCameraActive(
                hasRegViewMesh,
                d4HullCam,
                hasEffectiveIncomingCam,
                effectiveIncomingCamMat);

        outState.seatArchetype                = mounted.seatArchetype;
        outState.inVehicleDriver              = isDriverArchetype;
        outState.inHoverAirshipPilot          = (mounted.seatArchetype == VehicleSeatArchetype::D3_HoverAirshipPilot);
        outState.inFixedWingPilot             = isFixedWingPilot;
        outState.isWarPigeon3P                = isWarPigeon;
        outState.inFixedWingAirframe          =
            !isWarPigeon &&
            mounted.isFixedWingAircraft &&
            (isFixedWingPilot || isAirborneFixedWingW1);
        outState.aircraftBombSlotActive       = (isFixedWingPilot && !isWarPigeon)
            ? (FrostbiteWeaponBridge::IsAircraftDownwardBombWeapon(mounted.activeWeaponDmgName.c_str()) || isBellyBombCam)
            : false;
        outState.isAircraftBellyBombCamActive = isBellyBombCam;
        outState.inCavalryRider               = isCavalryRider;
        outState.inCavalryMeleeWeapon         = isCavalryRider ? mounted.inCavalryMeleeWeapon : false;
        outState.inCavalryLanceWeapon         = isCavalryRider ? mounted.inCavalryLanceWeapon : false;
        outState.inCavalryRifleWeapon         = isCavalryRider ? mounted.inCavalryRifleWeapon : false;
        outState.inMountedWeapon              = !isDriverArchetype;
        outState.inVehiclePassenger6DoF       = false;
        outState.airshipBombSlotActive        = mounted.airshipBombSlotActive;
        outState.isMountedWeaponDamped        = isCavalryRider ? false : (isFixedWingPilot ? true : mounted.isDamped);
        outState.isFull360RotatingTurret      = mounted.isFull360RotatingTurret;
        outState.mountedHasRealOpticalMask    = (!isWarPigeon && !isCavalryRider) &&
            ((mounted.altViewMeshPtr != 0) || (mounted.altViewMaskBlueprintPtr != 0));

        if (isWarPigeon || isCavalryRider) {
            outState.mountedWeaponHasOpticalScope = false;
            outState.vehicleOpticalZoomFovDeg     = 55.0f;
            outState.vehicleOpticalSightShape     = VehicleOpticalSightShape::None;
            outState.mountedOpticalScopeActive    = false;
        } else if (isFixedWingPilot) {
            outState.mountedWeaponHasOpticalScope = true;
            if (outState.aircraftBombSlotActive) {
                if (isBellyBombCam && mounted.hasRegViewFov && mounted.regViewFovDeg >= 4.0f && mounted.regViewFovDeg <= 55.0f) {
                    outState.vehicleOpticalZoomFovDeg = mounted.regViewFovDeg;
                } else if (mounted.hasOpticalScope && mounted.altViewFovDeg >= 4.0f && mounted.altViewFovDeg < 50.0f) {
                    outState.vehicleOpticalZoomFovDeg = mounted.altViewFovDeg;
                } else {
                    outState.vehicleOpticalZoomFovDeg = 40.0f;
                }
                outState.vehicleOpticalSightShape  = VehicleOpticalSightShape::DownwardBombSight;
                outState.mountedOpticalScopeActive = input.aircraftDownwardBombSightActive;
            } else {
                outState.vehicleOpticalZoomFovDeg  = (mounted.hasOpticalScope && mounted.altViewFovDeg >= 4.0f && mounted.altViewFovDeg < 50.0f)
                    ? mounted.altViewFovDeg : 32.0f;
                outState.vehicleOpticalSightShape  = ClassifyVehicleOpticalSightShape(
                    mounted.seatArchetype,
                    true,
                    outState.vehicleOpticalZoomFovDeg,
                    mounted.vehTypeStr.c_str(),
                    mounted.activeWeaponDmgName.c_str(),
                    false);
                outState.mountedOpticalScopeActive = input.opticalScopeActive;
            }
        } else {
            outState.mountedWeaponHasOpticalScope = mounted.hasOpticalScope;
            outState.vehicleOpticalZoomFovDeg     = mounted.altViewFovDeg;
            outState.vehicleOpticalSightShape     = ClassifyVehicleOpticalSightShape(
                mounted.seatArchetype,
                mounted.hasOpticalScope || outState.inHoverAirshipPilot,
                mounted.altViewFovDeg,
                mounted.vehTypeStr.c_str(),
                mounted.activeWeaponDmgName.c_str(),
                outState.airshipBombSlotActive);
            outState.mountedOpticalScopeActive    =
                (mounted.hasOpticalScope && input.opticalScopeActive) ||
                (outState.inHoverAirshipPilot && input.airshipDownwardBombSightActive);
        }
        // Wave 4.4: 仅开放式无阻尼固定机枪在瞄具旁 3D 锚定 HUD；全部载具席位与阻尼重炮一律切至 HMD 右下甜区悬浮 HUD！
        outState.mountedWeaponMeshVisible     = mounted.isStationary && !mounted.isDamped;
        outState.isStationaryMount            = isCavalryRider ? false : mounted.isStationary;
        outState.mountedHasMultipleWeapons    = mounted.mountedHasMultipleWeapons;
        outState.mountedActiveWeaponSlot      = mounted.mountedActiveWeaponSlot;
        outState.mountedEntryPtr              = mounted.entryComp;
        outState.currentEntryOrder            = mounted.entryOrderNumber;
        outState.humanEnterableSeatMask       = mounted.humanEnterableSeatMask;
        outState.humanEnterableSeatCount      = mounted.humanEnterableSeatCount;
        outState.hasVehicleHealth             = mounted.hasVehicleHealth;
        outState.vehicleHealth                = mounted.vehicleHealth;
        outState.vehicleMaxHealth             = mounted.vehicleMaxHealth;
        outState.vehicleSlotCount             = mounted.vehicleSlotCount;
        for (int si = 0; si < 4; ++si) {
            std::memcpy(outState.vehicleSlotLabels[si], mounted.vehicleSlotLabels[si], sizeof(outState.vehicleSlotLabels[si]));
        }
        {
            const bool isNoSelfRepairTransport =
                ContainsCaseInsensitive(mounted.vehTypeStr, "scoutcar") ||
                ContainsCaseInsensitive(mounted.vehTypeStr, "m30") ||
                ContainsCaseInsensitive(mounted.vehTypeStr, "kft") ||
                ContainsCaseInsensitive(mounted.vehTypeStr, "37-95") ||
                ContainsCaseInsensitive(mounted.vehTypeStr, "motorcycle") ||
                ContainsCaseInsensitive(mounted.vehTypeStr, "mc18") ||
                ContainsCaseInsensitive(mounted.vehTypeStr, "sidecar");
            outState.vehicleCanSelfRepair =
                isDriverArchetype &&
                !isCavalryRider &&
                !isWarPigeon &&
                !mounted.isStationary &&
                !isNoSelfRepairTransport &&
                (mounted.canBeRepaired || mounted.seatArchetype == VehicleSeatArchetype::D2_CombatDriver);
        }
        outState.validWeapon                  = (mounted.weaponComp != 0 || mounted.clientWeapon != 0);
        outState.isAlive                      = true;
        outState.weaponClass                  =
            (mounted.activeWeaponIsCannon || mounted.activeWeaponIsIndirectFire)
                ? WeaponHapticClass::Shotgun
                : (isCavalryRider
                    ? (outState.inCavalryMeleeWeapon ? WeaponHapticClass::MeleeOrGadget : WeaponHapticClass::BoltRifle)
                    : WeaponHapticClass::LMG);
        if (isCavalryRider) {
            const char* cavLabel = "RIFLE";
            if (ContainsCaseInsensitive(mounted.activeWeaponDmgName, "grenade") ||
                ContainsCaseInsensitive(mounted.activeWeaponDmgName, "at_gren") ||
                ContainsCaseInsensitive(mounted.activeWeaponDmgName, "antitank"))
            {
                cavLabel = "AT GREN";
            } else if (ContainsCaseInsensitive(mounted.activeWeaponDmgName, "lance")) {
                cavLabel = "LANCE";
            } else if (IsCavalryMeleeWeaponName(mounted.activeWeaponDmgName.c_str())) {
                cavLabel = "SABER";
            } else if (ContainsCaseInsensitive(mounted.activeWeaponDmgName, "bandage") ||
                       ContainsCaseInsensitive(mounted.activeWeaponDmgName, "med") ||
                       ContainsCaseInsensitive(mounted.activeWeaponDmgName, "health"))
            {
                cavLabel = "MED";
            } else if (ContainsCaseInsensitive(mounted.activeWeaponDmgName, "ammo") ||
                       ContainsCaseInsensitive(mounted.activeWeaponDmgName, "pouch") ||
                       ContainsCaseInsensitive(mounted.activeWeaponDmgName, "supply"))
            {
                cavLabel = "AMMO";
            }
            size_t ci = 0;
            for (; ci < 11 && cavLabel[ci] != '\0'; ++ci) {
                outState.mountedFireTypeLabel[ci] = cavLabel[ci];
            }
            outState.mountedFireTypeLabel[ci] = '\0';
        } else {
            FormatVehicleSlotLabel(
                mounted.activeWeaponDmgName.c_str(),
                mounted.activeWeaponIsCannon,
                mounted.isStationary,
                outState.mountedFireTypeLabel);
        }
        g_latestMountedActiveSlot.store(mounted.mountedActiveWeaponSlot, std::memory_order_release);

        // Wave 5.1: 切弹种已改由 VRGamePresenter 单一权威幂等 IdkKey::Num1..4 直发，严禁看门狗秘密二次补发！
        {
            std::lock_guard<std::mutex> lock(g_switchWatchdogMutex);
            g_switchWatchdogPending = false;
        }
        if (mounted.soldierEntity) {
            outState.validSoldier = true;
            outState.localSoldierPtr = mounted.soldierEntity;
        }
        if (mounted.healthComp) {
            float hp = 0.0f, maxHp = 0.0f;
            if (SafeReadMem(mounted.healthComp + kOffHealthCurInHealthComp, &hp, sizeof(hp)) &&
                SafeReadMem(mounted.healthComp + kOffHealthMaxInHealthComp, &maxHp, sizeof(maxHp)) &&
                std::isfinite(hp) && std::isfinite(maxHp) && maxHp >= 10.0f && maxHp <= 10000.0f)
            {
                outState.health = std::clamp(hp, 0.0f, maxHp);
                outState.maxHealth = maxHp;
                outState.isAlive = (outState.health > 0.01f);
            }
        }
        if (mounted.magCapacity > 0 && mounted.magCapacity <= 500) {
            outState.ammoMagCapacity = mounted.magCapacity;
        }

        const bool isSupportMortar =
            mounted.isStationary &&
            IsDeployedMortarMetadata(
                mounted.vehTypeStr.c_str(),
                mounted.vehNameSid.c_str(),
                mounted.activeWeaponDmgName.c_str()) &&
            !ContainsCaseInsensitive(mounted.vehTypeStr, "bl9") &&
            !ContainsCaseInsensitive(mounted.vehTypeStr, "ru_dago");
        const bool isAircraftOrAirship =
            mounted.isFixedWingAircraft ||
            isFixedWingPilot ||
            (mounted.seatArchetype == VehicleSeatArchetype::D3_HoverAirshipPilot) ||
            isWarPigeon ||
            isCavalryRider;
        const bool isIndirectArtillery =
            !isAircraftOrAirship &&
            (mounted.activeWeaponIsIndirectFire ||
             isSupportMortar ||
             (mounted.seatArchetype == VehicleSeatArchetype::W3_IndirectArtillery));
        outState.inDeployedMortar    = isSupportMortar;
        outState.inIndirectArtillery = isIndirectArtillery;

        // 4-1. Wave 12 HUD 策略：全部 Phase 1 载具/固定武器（含光学开镜态，杜绝 20 项平面 2D HUD 泄漏！）隐藏原版 2D HUD；
        //      凡支援兵迫击炮或任意 W3/D2 曲射火炮（BL9.2/305mm/无畏舰/装甲列车/迫击炮车/Mark V 迫击炮槽）均放行 4 项 Minimap 供 3D 512x512 战术地图圆盘重投影！
        const bool hideHudMounted = ShouldHideVanillaHud(
            input.vrActive,
            effectiveCamKind,
            true,
            input.allowVanillaHudPeek,
            cursorVisible,
            true,
            outState.mountedOpticalScopeActive);
        if (hideHudMounted) {
            outState.vanillaHudHidden = SetVanillaHudDrawEnable(
                false,
                (isSupportMortar || isIndirectArtillery) && !input.immersiveMode,
                input.immersiveMode);
        } else {
            RestoreVanillaHudDrawEnable();
            outState.vanillaHudHidden = false;
        }

        // 4-2. 开放照门禁用引擎 22° FOV 强缩；光学瞄具/D3 飞艇/D4 固定翼恢复原版 AlternateViewEnabled 与 UpdateCameraFOV；
        //      Wave 17: 按住 LT 进入飞机/飞艇投弹镜或任意载具光学镜时，100% 恢复原版 AlternateView、LockMeshToRenderView 与 EnableCameraMesh，
        //               直接渲染寒霜原版 3D 光学镜框与分划网格；仅未按 LT 飞行时屏蔽机腹投弹镜遮罩。
        const bool vehicleOpticalSightActive =
            !isWarPigeon &&
            !isCavalryRider &&
            ((isFixedWingPilot && outState.aircraftBombSlotActive && input.aircraftDownwardBombSightActive) ||
             (isFixedWingPilot && !outState.aircraftBombSlotActive && input.opticalScopeActive) ||
             (outState.inHoverAirshipPilot && (input.airshipDownwardBombSightActive || (mounted.hasOpticalScope && input.opticalScopeActive))) ||
             (!isFixedWingPilot && !outState.inHoverAirshipPilot && mounted.hasOpticalScope && input.opticalScopeActive));

        const bool allowEngineAltView =
            (mounted.hasOpticalScope || outState.inHoverAirshipPilot || outState.inFixedWingPilot) &&
            !(isFixedWingPilot && !isWarPigeon && outState.aircraftBombSlotActive && !input.aircraftDownwardBombSightActive);
        if (!allowEngineAltView) {
            if (mounted.aimingSimData) {
                if (!m_savedOverrides.aimingDataPatched || m_savedOverrides.aimingDataPtr != mounted.aimingSimData) {
                    if (m_savedOverrides.aimingDataPatched && IsValidUserPtr(m_savedOverrides.aimingDataPtr)) {
                        SafeWriteByte(m_savedOverrides.aimingDataPtr + kOffAimDataUpdateCameraFov, m_savedOverrides.origUpdateCameraFov);
                    }
                    uint8_t origFov = 1;
                    if (SafeReadMem(mounted.aimingSimData + kOffAimDataUpdateCameraFov, &origFov, 1)) {
                        m_savedOverrides.aimingDataPtr = mounted.aimingSimData;
                        m_savedOverrides.origUpdateCameraFov = origFov;
                        m_savedOverrides.aimingDataPatched = true;
                    }
                }
                SafeWriteByte(mounted.aimingSimData + kOffAimDataUpdateCameraFov, 0);
            }
            if (mounted.cameraCompData) {
                if (!m_savedOverrides.mountedCamDataPatched || m_savedOverrides.mountedCamCompDataPtr != mounted.cameraCompData) {
                    if (m_savedOverrides.mountedCamDataPatched && IsValidUserPtr(m_savedOverrides.mountedCamCompDataPtr)) {
                        SafeWriteByte(m_savedOverrides.mountedCamCompDataPtr + kOffAltViewEnabledInCamCompData, m_savedOverrides.origMountedAltViewEnabled);
                    }
                    uint8_t origAlt = 1;
                    if (SafeReadMem(mounted.cameraCompData + kOffAltViewEnabledInCamCompData, &origAlt, 1)) {
                        m_savedOverrides.mountedCamCompDataPtr = mounted.cameraCompData;
                        m_savedOverrides.origMountedAltViewEnabled = origAlt;
                        m_savedOverrides.mountedCamDataPatched = true;
                    }
                }
                SafeWriteByte(mounted.cameraCompData + kOffAltViewEnabledInCamCompData, 0);
            }
        } else {
            if (m_savedOverrides.mountedCamDataPatched && IsValidUserPtr(m_savedOverrides.mountedCamCompDataPtr)) {
                SafeWriteByte(m_savedOverrides.mountedCamCompDataPtr + kOffAltViewEnabledInCamCompData, m_savedOverrides.origMountedAltViewEnabled);
                m_savedOverrides.mountedCamDataPatched = false;
                m_savedOverrides.mountedCamCompDataPtr = 0;
            }
            if (m_savedOverrides.aimingDataPatched && IsValidUserPtr(m_savedOverrides.aimingDataPtr)) {
                SafeWriteByte(m_savedOverrides.aimingDataPtr + kOffAimDataUpdateCameraFov, m_savedOverrides.origUpdateCameraFov);
                m_savedOverrides.aimingDataPatched = false;
                m_savedOverrides.aimingDataPtr = 0;
            }
        }

        // 4-2b. Wave 17: 按住 LT 激活载具光学镜/投弹镜时，100% 恢复原版 AlternateView & RegularView LockMeshToRenderView，
        //       确保原版 3D 光学镜分划网格严格锁定在 RenderView 光轴正中，零黑墙遮挡！
        //       仅在未开镜的常态 1P 飞行/舱内视角下抑制 LockMeshToRenderView。
        if (!isWarPigeon && !vehicleOpticalSightActive && mounted.altViewData) {
            if (!m_savedOverrides.mountedAltViewLockPatched || m_savedOverrides.mountedAltViewDataPtr != mounted.altViewData) {
                if (m_savedOverrides.mountedAltViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedAltViewDataPtr)) {
                    if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewDataPtr) == kInfoRvaAltCameraViewData) {
                        SafeWriteByte(m_savedOverrides.mountedAltViewDataPtr + kOffAltViewLockMesh, m_savedOverrides.origAltViewLockMesh);
                    }
                }
                uint8_t origLock = 0;
                if (SafeReadMem(mounted.altViewData + kOffAltViewLockMesh, &origLock, 1)) {
                    m_savedOverrides.mountedAltViewDataPtr = mounted.altViewData;
                    m_savedOverrides.origAltViewLockMesh = origLock;
                    m_savedOverrides.mountedAltViewLockPatched = true;
                }
            }
            SafeWriteByte(mounted.altViewData + kOffAltViewLockMesh, 0);
        } else if (m_savedOverrides.mountedAltViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedAltViewDataPtr)) {
            if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewDataPtr) == kInfoRvaAltCameraViewData) {
                SafeWriteByte(m_savedOverrides.mountedAltViewDataPtr + kOffAltViewLockMesh, m_savedOverrides.origAltViewLockMesh);
            }
            m_savedOverrides.mountedAltViewLockPatched = false;
            m_savedOverrides.mountedAltViewDataPtr = 0;
        }
        if (!isWarPigeon && !isCavalryRider && !vehicleOpticalSightActive && mounted.cameraCompData) {
            if (!m_savedOverrides.mountedRegViewLockPatched || m_savedOverrides.mountedRegViewCamDataPtr != mounted.cameraCompData) {
                if (m_savedOverrides.mountedRegViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedRegViewCamDataPtr)) {
                    if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedRegViewCamDataPtr) == kInfoRvaCameraCompData) {
                        SafeWriteByte(m_savedOverrides.mountedRegViewCamDataPtr + kOffRegViewLockMeshInCamCompData, m_savedOverrides.origRegViewLockMesh);
                    }
                }
                uint8_t origRegLock = 0;
                if (SafeReadMem(mounted.cameraCompData + kOffRegViewLockMeshInCamCompData, &origRegLock, 1)) {
                    m_savedOverrides.mountedRegViewCamDataPtr = mounted.cameraCompData;
                    m_savedOverrides.origRegViewLockMesh = origRegLock;
                    m_savedOverrides.mountedRegViewLockPatched = true;
                }
            }
            SafeWriteByte(mounted.cameraCompData + kOffRegViewLockMeshInCamCompData, 0);
        } else if (m_savedOverrides.mountedRegViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedRegViewCamDataPtr)) {
            if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedRegViewCamDataPtr) == kInfoRvaCameraCompData) {
                SafeWriteByte(m_savedOverrides.mountedRegViewCamDataPtr + kOffRegViewLockMeshInCamCompData, m_savedOverrides.origRegViewLockMesh);
            }
            m_savedOverrides.mountedRegViewLockPatched = false;
            m_savedOverrides.mountedRegViewCamDataPtr = 0;
        }

        // 4-2b2. Wave 17: 抑制 AlternateCameraViewData::FadeToBlack (+0x76)，使按住/松开 LT 进出原版光学镜/投弹镜零黑屏过渡！
        if (!isWarPigeon && !isCavalryRider && mounted.altViewData) {
            if (!m_savedOverrides.mountedAltViewFadePatched || m_savedOverrides.mountedAltViewFadeDataPtr != mounted.altViewData) {
                if (m_savedOverrides.mountedAltViewFadePatched && IsValidUserPtr(m_savedOverrides.mountedAltViewFadeDataPtr)) {
                    if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewFadeDataPtr) == kInfoRvaAltCameraViewData) {
                        SafeWriteByte(m_savedOverrides.mountedAltViewFadeDataPtr + kOffAltViewFadeToBlack, m_savedOverrides.origAltViewFadeToBlack);
                    }
                }
                uint8_t origFade = 0;
                if (SafeReadMem(mounted.altViewData + kOffAltViewFadeToBlack, &origFade, 1)) {
                    m_savedOverrides.mountedAltViewFadeDataPtr = mounted.altViewData;
                    m_savedOverrides.origAltViewFadeToBlack = origFade;
                    m_savedOverrides.mountedAltViewFadePatched = true;
                }
            }
            SafeWriteByte(mounted.altViewData + kOffAltViewFadeToBlack, 0);
        } else if (m_savedOverrides.mountedAltViewFadePatched && IsValidUserPtr(m_savedOverrides.mountedAltViewFadeDataPtr)) {
            if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewFadeDataPtr) == kInfoRvaAltCameraViewData) {
                SafeWriteByte(m_savedOverrides.mountedAltViewFadeDataPtr + kOffAltViewFadeToBlack, m_savedOverrides.origAltViewFadeToBlack);
            }
            m_savedOverrides.mountedAltViewFadePatched = false;
            m_savedOverrides.mountedAltViewFadeDataPtr = 0;
        }

        // 4-2c. Wave 17: 仅在固定翼未按住 LT 的常态 1P 座舱态抑制 #56 机腹相机遮罩 (EnableCameraMesh = 0)；
        //       按住 LT 进入投弹镜或切出/离机/Shutdown 时 100% 恢复原值 EnableCameraMesh = 1！
        const bool suppressBombCamMesh = FrostbiteWeaponBridge::ShouldSuppressBombSightCameraMesh(
            isFixedWingPilot,
            isWarPigeon,
            isBellyBombCam,
            input.aircraftDownwardBombSightActive,
            outState.inHoverAirshipPilot,
            input.airshipDownwardBombSightActive);
        if (suppressBombCamMesh && mounted.cameraCompData) {
            if (!m_savedOverrides.mountedBombCamMeshPatched || m_savedOverrides.mountedBombCamMeshDataPtr != mounted.cameraCompData) {
                if (m_savedOverrides.mountedBombCamMeshPatched && IsValidUserPtr(m_savedOverrides.mountedBombCamMeshDataPtr)) {
                    if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedBombCamMeshDataPtr) == kInfoRvaCameraCompData) {
                        SafeWriteByte(m_savedOverrides.mountedBombCamMeshDataPtr + kOffEnableCamMeshInCamCompData, m_savedOverrides.origEnableCameraMesh);
                    }
                }
                uint8_t origEnableMesh = 1;
                if (SafeReadMem(mounted.cameraCompData + kOffEnableCamMeshInCamCompData, &origEnableMesh, 1)) {
                    m_savedOverrides.mountedBombCamMeshDataPtr = mounted.cameraCompData;
                    m_savedOverrides.origEnableCameraMesh = origEnableMesh;
                    m_savedOverrides.mountedBombCamMeshPatched = true;
                }
            }
            SafeWriteByte(mounted.cameraCompData + kOffEnableCamMeshInCamCompData, 0);
        } else if (m_savedOverrides.mountedBombCamMeshPatched && IsValidUserPtr(m_savedOverrides.mountedBombCamMeshDataPtr)) {
            if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedBombCamMeshDataPtr) == kInfoRvaCameraCompData) {
                SafeWriteByte(m_savedOverrides.mountedBombCamMeshDataPtr + kOffEnableCamMeshInCamCompData, m_savedOverrides.origEnableCameraMesh);
            }
            m_savedOverrides.mountedBombCamMeshPatched = false;
            m_savedOverrides.mountedBombCamMeshDataPtr = 0;
        }

        // 4-3. Wave 4.3 / 12 全三维姿态与水平基准基底 (OpenXR/相机约定: row0=+Right, row1=+Up, row2=+Back/-Fwd):
        //   - 固定阵地武器 (isStationary==true)：保持严格水平地平线锁定 (hasVehicleFullAttitude=false)；
        //   - 移动运输/飞艇主驾 (D1/D3)：锁定车体完整三维姿态 (vehicleHullTransform -> Camera 基底)，解耦鼠标自由观望漂移；
        //   - 移动重型炮塔/主战坦克驾驶位 (D2/W2/W3)：使用 1P 炮塔相机完整三维姿态（自动包含车体纵坡俯仰+侧倾+炮塔偏航，并兼容普季洛夫 2 号槽 180° 后炮塔翻转）；
        //   - 移动敞开机枪炮手位 (W1)：锁定炮座/车体完整三维姿态 + 进座偏置，彻底解耦自由枪管挥动！
        auto extractCamHorizYaw = [](const XMFLOAT4X4& camM) noexcept -> float {
            const float hLenSq = camM._31 * camM._31 + camM._33 * camM._33;
            return (hLenSq > 1e-4f) ? std::atan2(camM._31, camM._33) : std::atan2(-camM._13, camM._11);
        };
        auto extractFbLinHorizYaw = [](const XMFLOAT4X4& fbM) noexcept -> float {
            const float hLenSq = fbM._31 * fbM._31 + fbM._33 * fbM._33;
            return (hLenSq > 1e-4f) ? std::atan2(-fbM._31, -fbM._33) : std::atan2(fbM._13, -fbM._11);
        };
        auto makeFlatCamMat = [](float yawRad, const XMFLOAT3& pos) noexcept -> XMFLOAT4X4 {
            XMFLOAT4X4 m{};
            XMStoreFloat4x4(&m, XMMatrixRotationY(yawRad));
            m._41 = pos.x; m._42 = pos.y; m._43 = pos.z; m._44 = 1.0f;
            return m;
        };

        const bool isPutilovDriver =
            (mounted.seatArchetype == VehicleSeatArchetype::D2_CombatDriver) &&
            IsPutilovGarfordVehicle(mounted.vehTypeStr.c_str(), mounted.vehNameSid.c_str());
        const bool isPutilovRearCannonActive =
            isPutilovDriver &&
            (mounted.mountedActiveWeaponSlot == 1 || mounted.activeWeaponIsCannon);

        float liveMountedSimYawRad = 0.0f;
        const bool hasLiveMountedSimYaw =
            mounted.aimingSim != 0 &&
            SafeReadMem(mounted.aimingSim + kOffYawInAimSim, &liveMountedSimYawRad, sizeof(liveMountedSimYawRad)) &&
            std::isfinite(liveMountedSimYawRad);

        // Wave 16.2: 对带 ClientAimEntity 的 360° W1 支架/防空炮/机载环架，优先由静态炮座 m_baseTransform + 零仰角 liveSimYaw
        // 构造纯水平方位参考相机矩阵——彻底免疫 +80°..+85° 高仰角对空连射时 AnimatedSoldierCamera 后坐力抖动引起的 1/cos(pitch) 水平晃动，且完全剥离垂直仰角！
        auto resolveZeroPitchTurretAzimuthCam = [&](const XMFLOAT3& eyeWorldPos, XMFLOAT4X4& outTurretCam) noexcept -> bool {
            if (!mounted.hasMountBase || !hasLiveMountedSimYaw) {
                return false;
            }
            const XMFLOAT4X4 zeroPitchShoot = ComposeMountedShootSpaceFromAngles(
                mounted.mountBaseTransform,
                eyeWorldPos,
                -liveMountedSimYawRad,
                0.0f);
            const XMFLOAT4X4 synthCam = ConvertFrostbiteLinearToCameraMatrix(zeroPitchShoot);
            if (hasEffectiveIncomingCam) {
                const float camHorizSq =
                    effectiveIncomingCamMat._31 * effectiveIncomingCamMat._31 +
                    effectiveIncomingCamMat._33 * effectiveIncomingCamMat._33;
                if (camHorizSq >= 0.25f) {
                    const float yawDiff = WrapAngleSignedPi(
                        extractCamHorizYaw(synthCam) - extractCamHorizYaw(effectiveIncomingCamMat));
                    if (std::fabs(yawDiff) > 0.40f) {
                        return false;
                    }
                }
            }
            outTurretCam = synthCam;
            return true;
        };

        if (mounted.isStationary) {
            if ((mounted.isDamped || mounted.isFull360RotatingTurret) &&
                (hasEffectiveIncomingCam || (mounted.isFull360RotatingTurret && mounted.hasMountBase && hasLiveMountedSimYaw)))
            {
                const XMFLOAT3 eyePos = hasEffectiveIncomingCam
                    ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                    : XMFLOAT3(mounted.mountBaseTransform._41, mounted.mountBaseTransform._42, mounted.mountBaseTransform._43);
                XMFLOAT4X4 synthAzCam{};
                const float horizTurretYaw = (!mounted.isDamped && resolveZeroPitchTurretAzimuthCam(eyePos, synthAzCam))
                    ? extractCamHorizYaw(synthAzCam)
                    : extractCamHorizYaw(effectiveIncomingCamMat);
                outState.hasMountHullTransform = true;
                outState.mountHullYawRad       = horizTurretYaw;
                outState.mountAnchorWorldPos   = eyePos;
            } else if (mounted.hasMountBase) {
                outState.hasMountHullTransform = true;
                outState.mountHullYawRad       = extractFbLinHorizYaw(mounted.mountBaseTransform);
                outState.mountAnchorWorldPos   = XMFLOAT3(
                    mounted.mountBaseTransform._41, mounted.mountBaseTransform._42, mounted.mountBaseTransform._43);
            } else if (mounted.hasVehicleHullTransform) {
                outState.hasMountHullTransform = true;
                outState.mountHullYawRad       = extractFbLinHorizYaw(mounted.vehicleHullTransform);
                outState.mountAnchorWorldPos   = hasEffectiveIncomingCam
                    ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                    : XMFLOAT3(mounted.vehicleHullTransform._41, mounted.vehicleHullTransform._42, mounted.vehicleHullTransform._43);
            } else if (hasEffectiveIncomingCam) {
                outState.hasMountHullTransform = true;
                outState.mountHullYawRad       = extractCamHorizYaw(effectiveIncomingCamMat);
                outState.mountAnchorWorldPos   = XMFLOAT3(
                    effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43);
            }
            outState.hasVehicleFullAttitude = false;
            outState.mountBaseWorldMatrix   = makeFlatCamMat(outState.mountHullYawRad, outState.mountAnchorWorldPos);
            outState.vehicleHullPitchRad    = 0.0f;
            outState.vehicleHullRollRad     = 0.0f;
        } else if (isWarPigeon) {
            // Wave 13: 原版 3P 飞行信鸽严格保持原版第三人称跟随相机位置与地平线水平偏航，绝不强切第一人称！
            const XMFLOAT3 pigeonCamPos = hasEffectiveIncomingCam
                ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                : (mounted.hasVehicleHullTransform
                    ? XMFLOAT3(mounted.vehicleHullTransform._41, mounted.vehicleHullTransform._42, mounted.vehicleHullTransform._43)
                    : XMFLOAT3(0.0f, 0.0f, 0.0f));
            const float pigeonYaw = hasEffectiveIncomingCam
                ? extractCamHorizYaw(effectiveIncomingCamMat)
                : (mounted.hasVehicleHullTransform ? extractFbLinHorizYaw(mounted.vehicleHullTransform) : 0.0f);
            outState.hasVehicleFullAttitude = false;
            outState.hasMountHullTransform  = hasEffectiveIncomingCam;
            outState.mountHullYawRad        = pigeonYaw;
            outState.mountAnchorWorldPos    = pigeonCamPos;
            outState.mountBaseWorldMatrix   = makeFlatCamMat(pigeonYaw, pigeonCamPos);
            outState.vehicleHullPitchRad    = 0.0f;
            outState.vehicleHullRollRad     = 0.0f;
        } else if (isCavalryRider) {
            // Wave 13: D5 战马骑兵第一人称防奔跑颠簸马鞍眼位 (+2.25m) + 严格地平线水平马身偏航基底 + 活跃瞄准偏航导出
            const float horseYawRad = mounted.hasVehicleHullTransform
                ? extractFbLinHorizYaw(mounted.vehicleHullTransform)
                : (mounted.hasMountBase
                    ? extractFbLinHorizYaw(mounted.mountBaseTransform)
                    : (hasEffectiveIncomingCam ? extractCamHorizYaw(effectiveIncomingCamMat) : 0.0f));
            const bool resetCavalryY = (mounted.entryComp != g_cavalrySaddleEntryPtr) || !g_cavalryHeadFilter.initialized;
            if (mounted.entryComp != g_cavalrySaddleEntryPtr) {
                g_cavalrySaddleEntryPtr = mounted.entryComp;
            }
            const bool hasHorse3D = mounted.hasVehicleHullTransform || mounted.hasMountBase;
            const XMFLOAT4X4& horse3DMat = mounted.hasVehicleHullTransform
                ? mounted.vehicleHullTransform
                : mounted.mountBaseTransform;
            LiveCavalryRiderHeadSnapshot liveHead{};
            const bool hasLiveHead = TryReadLiveCavalryRiderHead(liveHead) &&
                liveHead.valid &&
                (liveHead.soldierPtr == mounted.soldierEntity);
            float horsePitchRad = 0.0f;
            const XMFLOAT3 saddleEyePos = ComputeCavalryRiderHeadBoundEyeWorldPos(
                hasHorse3D,
                horse3DMat,
                hasLiveHead,
                liveHead.headWorldPos,
                liveHead.isNeckFallback,
                input.deltaTimeSeconds,
                resetCavalryY,
                g_cavalryHeadFilter,
                &horsePitchRad);
            g_cavalrySmoothedSaddleY = saddleEyePos.y;
            outState.hasMountHullTransform  = hasHorse3D;
            outState.hasVehicleFullAttitude = false;
            outState.hasCavalryLiveHeadBone = hasLiveHead;
            outState.mountHullYawRad        = horseYawRad;
            outState.mountAnchorWorldPos    = saddleEyePos;
            outState.mountBaseWorldMatrix   = makeFlatCamMat(horseYawRad, saddleEyePos);
            outState.vehicleHullPitchRad    = horsePitchRad;
            outState.vehicleHullRollRad     = 0.0f;

            // 导出当前 ClientAimEntity 水平瞄准偏航（优先 3pstatichorsecamera 精确实时偏航，回退 horseYaw - simYaw）
            if (hasEffectiveIncomingCam) {
                const float camAimYaw = extractCamHorizYaw(effectiveIncomingCamMat);
                if (std::isfinite(camAimYaw)) {
                    outState.hasCavalryAimYaw = true;
                    outState.cavalryAimYawRad = camAimYaw;
                }
            } else if (mounted.aimingSim) {
                float curSimYaw = 0.0f;
                if (SafeReadMem(mounted.aimingSim + kOffYawInAimSim, &curSimYaw, sizeof(curSimYaw)) &&
                    std::isfinite(curSimYaw))
                {
                    outState.hasCavalryAimYaw = true;
                    outState.cavalryAimYawRad = WrapAngleSignedPi(horseYawRad - curSimYaw);
                }
            }
        } else if (mounted.seatArchetype == VehicleSeatArchetype::D1_TransportDriver ||
                   mounted.seatArchetype == VehicleSeatArchetype::D3_HoverAirshipPilot ||
                   (mounted.seatArchetype == VehicleSeatArchetype::D4_FixedWingPilot && !isWarPigeon))
        {
            XMFLOAT4X4 basisMat = mounted.hasVehicleHullTransform
                ? ConvertFrostbiteLinearToCameraMatrix(mounted.vehicleHullTransform)
                : (hasEffectiveIncomingCam ? effectiveIncomingCamMat : MakeIdentityFloat4x4());
            if (hasEffectiveIncomingCam) {
                basisMat._41 = effectiveIncomingCamMat._41;
                basisMat._42 = effectiveIncomingCamMat._42;
                basisMat._43 = effectiveIncomingCamMat._43;
                basisMat._44 = 1.0f;
            }
            if (isFixedWingPilot && !isWarPigeon) {
                if (hasEffectiveIncomingCam) {
                    outState.hasBombSightEyeWorldPos = true;
                    outState.bombSightEyeWorldPos = XMFLOAT3(
                        effectiveIncomingCamMat._41,
                        effectiveIncomingCamMat._42,
                        effectiveIncomingCamMat._43);
                }
                if (!isBellyBombCam && mounted.hasVehicleHullTransform && hasEffectiveIncomingCam) {
                    XMFLOAT3 localPt = ExtractVehicleLocalPoint(
                        d4HullCam,
                        XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43));
                    if (std::isfinite(localPt.x) && std::isfinite(localPt.y) && std::isfinite(localPt.z)) {
                        localPt.x = std::clamp(localPt.x, -1.5f, 1.5f);
                        localPt.y = std::clamp(localPt.y, -0.5f, 3.0f);
                        localPt.z = std::clamp(localPt.z, -6.0f, 6.0f);
                        g_d4CockpitLocalOffset = localPt;
                        g_d4CockpitEntryPtr = mounted.entryComp;
                        g_hasD4CockpitLocalOffset = true;
                    }
                }
                if (outState.aircraftBombSlotActive && !input.aircraftDownwardBombSightActive && mounted.hasVehicleHullTransform) {
                    const XMFLOAT3 localOff = (g_hasD4CockpitLocalOffset && g_d4CockpitEntryPtr == mounted.entryComp)
                        ? g_d4CockpitLocalOffset
                        : XMFLOAT3(0.0f, 0.79f, 0.68f);
                    const XMFLOAT3 cockpitWorldPos = TransformVehicleLocalPointToWorld(d4HullCam, localOff);
                    basisMat._41 = cockpitWorldPos.x;
                    basisMat._42 = cockpitWorldPos.y;
                    basisMat._43 = cockpitWorldPos.z;
                    basisMat._44 = 1.0f;
                    outState.overrideVehicleEyeWorldPos = true;
                }
            }
            outState.hasMountHullTransform  = (mounted.hasVehicleHullTransform || hasEffectiveIncomingCam);
            outState.hasVehicleFullAttitude = outState.hasMountHullTransform;
            outState.mountBaseWorldMatrix   = basisMat;
            outState.mountHullYawRad        = extractCamHorizYaw(basisMat);
            outState.mountAnchorWorldPos    = XMFLOAT3(basisMat._41, basisMat._42, basisMat._43);
            ExtractPitchRollFromCameraMatrix(basisMat, outState.vehicleHullPitchRad, outState.vehicleHullRollRad);
        } else if (mounted.isDamped) {
            // Wave 12 / 12.1 防晕与固定观察窗锁向铁律：
            //   1) 仅物理可 360°（或宽角穹顶）旋转炮塔席位 (mounted.isFull360RotatingTurret == true) 才叠加实时炮塔方位角，
            //      并严格以车体三维平面 (hullCam) 合成，彻底剔除炮管高仰角 (+45°..+85°) 对 VR 地平线的倾转；
            //   2) 全部固定观察窗/限定射界炮廓与车体机枪口席位 (mounted.isFull360RotatingTurret == false：A7V/Mark V/圣沙蒙全席、
            //      装甲车侧口、火炮车/普季洛夫 1 号驾驶室、Char 2C 车体机枪等) 严禁把右摇杆瞄准引起的 incomingCam 实时偏航喂入 VR 舱室！
            //      - entryOrder == 0 主驾/固定炮廓：固定 0.0f（直视正前方驾驶观察缝）；
            //      - entryOrder > 0 固定侧炮/舷窗机枪：优先从静态 ClientAimEntity::m_baseTransform（若与入座初始观察方向夹角 <= 40°），
            //        否则在入座首帧锁存一次初始炮窗相对车体偏航，整个在座期间保持绝对恒定！
            XMFLOAT4X4 basisMat = MakeIdentityFloat4x4();
            bool hasBasis = false;
            bool hasFull3DHull = false;
            const XMFLOAT3 eyePos = hasEffectiveIncomingCam
                ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                : XMFLOAT3(0.0f, 0.0f, 0.0f);
            const XMFLOAT3* pEyePos = hasEffectiveIncomingCam ? &eyePos : nullptr;

            if (mounted.hasVehicleHullTransform) {
                const XMFLOAT4X4 hullCam = ConvertFrostbiteLinearToCameraMatrix(mounted.vehicleHullTransform);
                if (mounted.isFull360RotatingTurret) {
                    if (hasEffectiveIncomingCam) {
                        basisMat = ComposeHullAttitudeWithTurretAzimuth(
                            hullCam,
                            effectiveIncomingCamMat,
                            isPutilovDriver,
                            isPutilovRearCannonActive);
                    } else {
                        basisMat = ComputePutilovRearTurretMountBase(
                            hullCam,
                            isPutilovDriver,
                            isPutilovRearCannonActive);
                    }
                } else {
                    float seatFixedHullRelYawRad = 0.0f;
                    if (mounted.entryOrderNumber > 0) {
                        if (!g_hasMountedSeatHullYawOffset || g_mountedSeatHullOffsetEntry != mounted.entryComp) {
                            bool resolvedFixedYaw = false;
                            float initCamRelYaw = 0.0f;
                            if (hasEffectiveIncomingCam) {
                                initCamRelYaw = ExtractHullRelativeYawRad(hullCam, effectiveIncomingCamMat);
                            }
                            if (mounted.hasMountBase) {
                                const XMFLOAT4X4 mountBaseCam = ConvertFrostbiteLinearToCameraMatrix(mounted.mountBaseTransform);
                                const float mountBaseRelYaw = ExtractHullRelativeYawRad(hullCam, mountBaseCam);
                                if (!hasEffectiveIncomingCam ||
                                    std::fabs(WrapAngleSignedPi(initCamRelYaw - mountBaseRelYaw)) <= 0.70f)
                                {
                                    seatFixedHullRelYawRad = mountBaseRelYaw;
                                    resolvedFixedYaw = true;
                                }
                            }
                            if (!resolvedFixedYaw && hasEffectiveIncomingCam) {
                                seatFixedHullRelYawRad = initCamRelYaw;
                                resolvedFixedYaw = true;
                            }
                            if (resolvedFixedYaw) {
                                g_mountedSeatHullYawOffsetRad = seatFixedHullRelYawRad;
                                g_mountedSeatHullOffsetEntry  = mounted.entryComp;
                                g_hasMountedSeatHullYawOffset = true;
                            }
                        } else {
                            seatFixedHullRelYawRad = g_mountedSeatHullYawOffsetRad;
                        }
                    }
                    basisMat = ComposeHullAttitudeWithFixedYawOffset(hullCam, seatFixedHullRelYawRad, pEyePos);
                }
                hasBasis = true;
                hasFull3DHull = true;
                ExtractPitchRollFromCameraMatrix(hullCam, outState.vehicleHullPitchRad, outState.vehicleHullRollRad);
            } else if (!mounted.isFull360RotatingTurret && mounted.hasMountBase) {
                // Wave 12.2: ClientAimEntity::m_baseTransform 挂接车体且不受右摇杆炮口瞄准影响，可作为完整 3D 车体姿态基底
                basisMat = ConvertFrostbiteLinearToCameraMatrix(mounted.mountBaseTransform);
                if (hasEffectiveIncomingCam) {
                    basisMat._41 = eyePos.x;
                    basisMat._42 = eyePos.y;
                    basisMat._43 = eyePos.z;
                    basisMat._44 = 1.0f;
                }
                hasBasis = true;
                hasFull3DHull = true;
                ExtractPitchRollFromCameraMatrix(basisMat, outState.vehicleHullPitchRad, outState.vehicleHullRollRad);
            } else if (hasEffectiveIncomingCam) {
                // 极少数未读到车体矩阵的兜底：严格剥离炮管俯仰/滚转；固定观察窗席位同样锁存首帧水平偏航！
                float flatYaw = extractCamHorizYaw(effectiveIncomingCamMat);
                if (!mounted.isFull360RotatingTurret) {
                    if (mounted.hasMountBase) {
                        flatYaw = extractFbLinHorizYaw(mounted.mountBaseTransform);
                    } else if (!g_hasMountedSeatHullYawOffset || g_mountedSeatHullOffsetEntry != mounted.entryComp) {
                        g_mountedSeatHullYawOffsetRad = flatYaw;
                        g_mountedSeatHullOffsetEntry  = mounted.entryComp;
                        g_hasMountedSeatHullYawOffset = true;
                    } else {
                        flatYaw = g_mountedSeatHullYawOffsetRad;
                    }
                }
                basisMat = makeFlatCamMat(flatYaw, eyePos);
                hasBasis = true;
                hasFull3DHull = false;
                outState.vehicleHullPitchRad = 0.0f;
                outState.vehicleHullRollRad  = 0.0f;
            }
            outState.hasMountHullTransform  = hasBasis;
            outState.hasVehicleFullAttitude = hasFull3DHull;
            outState.mountBaseWorldMatrix   = basisMat;
            outState.mountHullYawRad        = hasBasis ? extractCamHorizYaw(basisMat) : 0.0f;
            outState.mountAnchorWorldPos    = XMFLOAT3(basisMat._41, basisMat._42, basisMat._43);
        } else {
            // 移动载具 W1 敞开枢轴机枪：
            //   - Wave 16.2: 360° 全向旋转环架/立柱/防空炮座 (mounted.isFull360RotatingTurret == true：如双座攻击机/轰炸机 1 号斯卡夫环架、
            //     侦察车后座 HMG、装甲车顶部机枪塔、飞艇/舰船/列车防空位) 采用车体/机身三维姿态基底 + 实时炮塔水平方位角合成
            //     (ComposeHullAttitudeWithTurretAzimuth)，水平旋转视角同步跟随，垂直俯仰瞄准 (-70°..+85°) 彻底剥离绝不带动视角起伏！
            //   - 有限射界 W1 支架机枪 (!mounted.isFull360RotatingTurret) 保持炮座/机身固定偏航基底。
            XMFLOAT4X4 basisMat = MakeIdentityFloat4x4();
            bool hasBasis = false;
            const XMFLOAT3 w1FallbackEyePos = hasEffectiveIncomingCam
                ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                : (mounted.hasVehicleHullTransform
                    ? XMFLOAT3(mounted.vehicleHullTransform._41, mounted.vehicleHullTransform._42, mounted.vehicleHullTransform._43)
                    : XMFLOAT3(mounted.mountBaseTransform._41, mounted.mountBaseTransform._42, mounted.mountBaseTransform._43));

            if (mounted.isFull360RotatingTurret &&
                (mounted.hasVehicleHullTransform || mounted.hasMountBase) &&
                (hasEffectiveIncomingCam || (mounted.hasMountBase && hasLiveMountedSimYaw)))
            {
                const XMFLOAT4X4 hullCam = mounted.hasVehicleHullTransform
                    ? ConvertFrostbiteLinearToCameraMatrix(mounted.vehicleHullTransform)
                    : ConvertFrostbiteLinearToCameraMatrix(mounted.mountBaseTransform);
                XMFLOAT4X4 azRefCam = effectiveIncomingCamMat;
                XMFLOAT4X4 synthAzCam{};
                if (resolveZeroPitchTurretAzimuthCam(w1FallbackEyePos, synthAzCam)) {
                    azRefCam = synthAzCam;
                }
                azRefCam._41 = w1FallbackEyePos.x;
                azRefCam._42 = w1FallbackEyePos.y;
                azRefCam._43 = w1FallbackEyePos.z;
                azRefCam._44 = 1.0f;
                basisMat = ComposeHullAttitudeWithTurretAzimuth(hullCam, azRefCam);
                hasBasis = true;
            } else if (isAirborneFixedWingW1 && mounted.hasVehicleHullTransform) {
                const XMFLOAT4X4 hullCam = ConvertFrostbiteLinearToCameraMatrix(mounted.vehicleHullTransform);
                if (!g_hasMountedSeatHullYawOffset || g_mountedSeatHullOffsetEntry != mounted.entryComp) {
                    bool resolvedFixedYaw = false;
                    float initCamRelYaw = 0.0f;
                    if (hasEffectiveIncomingCam) {
                        initCamRelYaw = ExtractHullRelativeYawRad(hullCam, effectiveIncomingCamMat);
                    }
                    if (mounted.hasMountBase) {
                        const XMFLOAT4X4 mountBaseCam = ConvertFrostbiteLinearToCameraMatrix(mounted.mountBaseTransform);
                        const float mountBaseRelYaw = ExtractHullRelativeYawRad(hullCam, mountBaseCam);
                        if (!hasEffectiveIncomingCam ||
                            std::fabs(WrapAngleSignedPi(initCamRelYaw - mountBaseRelYaw)) <= 0.70f)
                        {
                            g_mountedSeatHullYawOffsetRad = mountBaseRelYaw;
                            resolvedFixedYaw = true;
                        }
                    }
                    if (!resolvedFixedYaw && hasEffectiveIncomingCam) {
                        g_mountedSeatHullYawOffsetRad = initCamRelYaw;
                        resolvedFixedYaw = true;
                    }
                    if (!resolvedFixedYaw) {
                        g_mountedSeatHullYawOffsetRad = 0.0f;
                    }
                    g_mountedSeatHullOffsetEntry  = mounted.entryComp;
                    g_hasMountedSeatHullYawOffset = true;
                }
                const XMFLOAT3 w1EyePos = hasEffectiveIncomingCam
                    ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                    : XMFLOAT3(mounted.vehicleHullTransform._41, mounted.vehicleHullTransform._42, mounted.vehicleHullTransform._43);
                basisMat = ComposeHullAttitudeWithFixedYawOffset(hullCam, g_mountedSeatHullYawOffsetRad, &w1EyePos);
                hasBasis = true;
            } else if (mounted.hasMountBase) {
                basisMat = ConvertFrostbiteLinearToCameraMatrix(mounted.mountBaseTransform);
                if (hasEffectiveIncomingCam) {
                    basisMat._41 = effectiveIncomingCamMat._41;
                    basisMat._42 = effectiveIncomingCamMat._42;
                    basisMat._43 = effectiveIncomingCamMat._43;
                    basisMat._44 = 1.0f;
                }
                hasBasis = true;
            } else if (mounted.hasVehicleHullTransform) {
                const XMFLOAT4X4 hullCam = ConvertFrostbiteLinearToCameraMatrix(mounted.vehicleHullTransform);
                if (!g_hasMountedSeatHullYawOffset || g_mountedSeatHullOffsetEntry != mounted.entryComp) {
                    g_mountedSeatHullYawOffsetRad = hasEffectiveIncomingCam
                        ? ExtractHullRelativeYawRad(hullCam, effectiveIncomingCamMat)
                        : 0.0f;
                    g_mountedSeatHullOffsetEntry  = mounted.entryComp;
                    g_hasMountedSeatHullYawOffset = true;
                }
                const XMFLOAT3 w1EyePos = hasEffectiveIncomingCam
                    ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                    : XMFLOAT3(mounted.vehicleHullTransform._41, mounted.vehicleHullTransform._42, mounted.vehicleHullTransform._43);
                basisMat = ComposeHullAttitudeWithFixedYawOffset(hullCam, g_mountedSeatHullYawOffsetRad, &w1EyePos);
                hasBasis = true;
            } else if (hasEffectiveIncomingCam) {
                basisMat = effectiveIncomingCamMat;
                hasBasis = true;
            }
            outState.hasMountHullTransform  = hasBasis;
            outState.hasVehicleFullAttitude = hasBasis;
            outState.mountBaseWorldMatrix   = basisMat;
            outState.mountHullYawRad        = hasBasis ? extractCamHorizYaw(basisMat) : 0.0f;
            outState.mountAnchorWorldPos    = XMFLOAT3(basisMat._41, basisMat._42, basisMat._43);
            if (hasBasis) {
                ExtractPitchRollFromCameraMatrix(basisMat, outState.vehicleHullPitchRad, outState.vehicleHullRollRad);
            }
        }

        // 4-4. 实时读取过热值、弹药与实弹发射边沿脉冲 (WeaponFiring +0x220/+0x224/+0x22E/+0x230/+0x2C4)
        if (mounted.weaponFiring) {
            uint8_t usesOh = 0, isOh = 0;
            float ohVal = 0.0f;
            int32_t loaded = -1, reserve = -1;
            if (SafeReadMem(mounted.weaponFiring + kOffUsesOverheatInWeaponFiring, &usesOh, 1)) {
                outState.mountedUsesOverheat = ResolveMountedWeaponUsesOverheat(
                    usesOh != 0, mounted.activeWeaponIsCannon, mounted.magCapacity);
            } else {
                outState.mountedUsesOverheat = ResolveMountedWeaponUsesOverheat(
                    false, mounted.activeWeaponIsCannon, mounted.magCapacity);
            }
            if (SafeReadMem(mounted.weaponFiring + kOffOverheatedInWeaponFiring, &isOh, 1)) {
                outState.mountedIsOverheated = (isOh != 0);
            }
            if (SafeReadMem(mounted.weaponFiring + kOffOverheatInWeaponFiring, &ohVal, sizeof(ohVal)) &&
                std::isfinite(ohVal))
            {
                outState.mountedOverheat = std::clamp(ohVal, 0.0f, 1.0f);
            }
            if (SafeReadMem(mounted.weaponFiring + kOffAmmoLoadedInWeaponFiring, &loaded, sizeof(loaded)) &&
                loaded >= 0 && loaded <= 1000)
            {
                outState.ammoInMag = loaded;
            }
            if (SafeReadMem(mounted.weaponFiring + kOffAmmoReserveInWeaponFiring, &reserve, sizeof(reserve)) &&
                reserve >= 0 && reserve <= 5000)
            {
                outState.ammoReserve = reserve;
            }
            if (!outState.mountedUsesOverheat && outState.ammoMagCapacity >= 1 && outState.ammoInMag <= 0) {
                outState.isReloadingOrForcedAnim = true;
            }

            if (mounted.weaponFiring == m_prevMountedWeaponPtr) {
                const bool overheatShot =
                    outState.mountedUsesOverheat && (outState.mountedOverheat > m_prevMountedOverheat + 0.002f);
                const bool ammoShot =
                    (loaded >= 0 && m_prevAmmoInMag >= 0 && loaded < m_prevAmmoInMag);
                if (overheatShot || ammoShot) {
                    outState.firedShotThisTick = true;
                }
            }
            m_prevMountedWeaponPtr = mounted.weaponFiring;
            m_prevMountedOverheat  = outState.mountedOverheat;
            m_prevAmmoInMag        = loaded;
        } else {
            m_prevMountedWeaponPtr = 0;
            m_prevMountedOverheat  = 0.0f;
        }

        // 4-4b. Wave 11 / 12 / 12.2: 支援兵迫击炮（1P 跪姿公转眼位 + 空中跟弹虹膜）与全部陆海载具/重炮曲射火炮空中炮弹跟随镜头虹膜过渡状态机
        const bool isUavOrProjectileCamera = (camDetails.activeCameraInfoDataRva == kInfoRvaUavCamera);
        const bool isVehicleMortarActive =
            !isSupportMortar &&
            (outState.inIndirectArtillery ||
             (g_mortarRuntime.latchedAnchor &&
              mounted.entryComp != 0 &&
              g_mortarRuntime.entryPtr == mounted.entryComp &&
              (g_mortarRuntime.inShellCamera || g_mortarRuntime.blinkFadeAlpha > 0.001f)));
        if (isSupportMortar || isVehicleMortarActive) {
            const XMFLOAT3 incomingCamPos = hasEffectiveIncomingCam
                ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                : outState.mountAnchorWorldPos;
            XMFLOAT3 mortarGroundBasePos = incomingCamPos;
            if (mounted.hasVehicleHullTransform) {
                mortarGroundBasePos = XMFLOAT3(
                    mounted.vehicleHullTransform._41,
                    mounted.vehicleHullTransform._42,
                    mounted.vehicleHullTransform._43);
            } else if (mounted.hasMountBase) {
                mortarGroundBasePos = XMFLOAT3(
                    mounted.mountBaseTransform._41,
                    mounted.mountBaseTransform._42,
                    mounted.mountBaseTransform._43);
            } else if (g_mortarRuntime.latchedAnchor && mounted.entryComp != 0 &&
                       g_mortarRuntime.entryPtr == mounted.entryComp && g_mortarRuntime.inShellCamera)
            {
                mortarGroundBasePos = g_mortarRuntime.baseWorldPos;
            } else {
                mortarGroundBasePos.y -= 1.45f;
            }
            const float mortarLiveYawRad = hasEffectiveIncomingCam
                ? extractCamHorizYaw(effectiveIncomingCamMat)
                : (mounted.hasVehicleHullTransform
                    ? extractFbLinHorizYaw(mounted.vehicleHullTransform)
                    : g_mortarRuntime.baseYawRad);

            StepMortarShellCameraAndBlinkState(
                g_mortarRuntime,
                mounted.entryComp,
                /*inDeployedMortar=*/true,
                outState.firedShotThisTick,
                incomingCamPos,
                mortarGroundBasePos,
                mortarLiveYawRad,
                input.deltaTimeSeconds,
                isUavOrProjectileCamera,
                /*isVehicleIndirectArtillery=*/!isSupportMortar);

            outState.inMortarShellCamera  = g_mortarRuntime.inShellCamera;
            outState.mortarBlinkFadeAlpha = g_mortarRuntime.blinkFadeAlpha;

            if (isSupportMortar) {
                outState.hasMortar1pAnchor       = g_mortarRuntime.latchedAnchor;
                outState.mortarTubeBaseWorldPos  = g_mortarRuntime.baseWorldPos;
                outState.mortar1pBaseYawRad      = g_mortarRuntime.baseYawRad;
                outState.mortar1pEyeWorldPos     = ComputeMortar1pKneelingEyePos(
                    g_mortarRuntime.baseWorldPos, g_mortarRuntime.baseYawRad);

                if (!outState.inMortarShellCamera && outState.hasMortar1pAnchor) {
                    outState.hasMountHullTransform = true;
                    outState.mountHullYawRad       = outState.mortar1pBaseYawRad;
                    outState.mountAnchorWorldPos   = outState.mortar1pEyeWorldPos;
                    outState.mountBaseWorldMatrix  = makeFlatCamMat(outState.mountHullYawRad, outState.mountAnchorWorldPos);
                }
            }
        } else {
            StepMortarShellCameraAndBlinkState(
                g_mortarRuntime, 0, false, false, XMFLOAT3{}, XMFLOAT3{}, 0.0f, input.deltaTimeSeconds, isUavOrProjectileCamera);
            outState.inMortarShellCamera  = g_mortarRuntime.inShellCamera;
            outState.mortarBlinkFadeAlpha = g_mortarRuntime.blinkFadeAlpha;
        }

        // 4-4c. Wave 12 / 13: 载具统一输入路由（D1-D4 自动 1P 切回与 1P 锁定、车体局部驾驶、自修 X、1..4 槽位直选、D3/D4 投弹镜 Zoom 与 D5 骑兵左右挥刀闭环同步）
        const float safeDtMount = std::clamp(
            std::isfinite(input.deltaTimeSeconds) ? input.deltaTimeSeconds : 0.0111f,
            0.001f, 0.10f);
        if (g_auto1pCameraToggleCooldownSec > 0.0f) {
            g_auto1pCameraToggleCooldownSec = (std::max)(0.0f, g_auto1pCameraToggleCooldownSec - safeDtMount);
        }

        const bool allowAuto1pChaseRecovery =
            !isWarPigeon &&
            !isCavalryRider &&
            (mounted.seatArchetype == VehicleSeatArchetype::D1_TransportDriver ||
             mounted.seatArchetype == VehicleSeatArchetype::D2_CombatDriver ||
             mounted.seatArchetype == VehicleSeatArchetype::D3_HoverAirshipPilot ||
             mounted.seatArchetype == VehicleSeatArchetype::D4_FixedWingPilot);
        const bool recoveringFromChaseCam =
            allowAuto1pChaseRecovery && (camDetails.activeCameraInfoDataRva == kInfoRvaChaseCamera);
        if (recoveringFromChaseCam && g_auto1pCameraToggleCooldownSec <= 0.0f) {
            QueueInProcessKeyPulseInternal(IdkKey::C, 3u, 0.060f);
            g_auto1pCameraToggleCooldownSec = 0.45f;
        }

        const bool effSelfRepairHeld =
            (!isCavalryRider && !isWarPigeon) &&
            (input.vehicleSelfRepairHeld || input.nativeInput.selfRepairHeld);
        const float effAirshipAltAxis = outState.inHoverAirshipPilot
            ? std::clamp(
                (std::fabs(input.airshipAltitudeAxis) > 0.01f) ? input.airshipAltitudeAxis : input.nativeInput.airshipAltitudeAxis,
                -1.0f, 1.0f)
            : 0.0f;
        const bool allowDampedAim =
            !isCavalryRider &&
            mounted.isDamped &&
            (!outState.inHoverAirshipPilot || input.opticalScopeActive);

        if (effSelfRepairHeld != g_prevVehicleSelfRepairHeld) {
            SetInProcessKeyHoldInternal(IdkKey::X, effSelfRepairHeld);
            g_prevVehicleSelfRepairHeld = effSelfRepairHeld;
        }
        const bool wantAirshipUp   = outState.inHoverAirshipPilot && (effAirshipAltAxis > 0.15f);
        const bool wantAirshipDown = outState.inHoverAirshipPilot && (effAirshipAltAxis < -0.15f);
        if (wantAirshipUp != g_prevAirshipAltUpHeld) {
            SetInProcessKeyHoldInternal(IdkKey::Space, wantAirshipUp);
            g_prevAirshipAltUpHeld = wantAirshipUp;
        }
        if (wantAirshipDown != g_prevAirshipAltDownHeld) {
            SetInProcessKeyHoldInternal(IdkKey::LeftCtrl, wantAirshipDown);
            g_prevAirshipAltDownHeld = wantAirshipDown;
        }

        if (input.requestedVehicleSlot >= 0 && input.requestedVehicleSlot <= 3) {
            if (input.requestedVehicleSlot != g_prevRequestedVehicleSlot) {
                static constexpr uint32_t kSlotNativeBits[4] = {
                    kNativeActVehicleSlot1,
                    kNativeActVehicleSlot2,
                    kNativeActVehicleSlot3,
                    kNativeActVehicleSlot4,
                };
                static constexpr uint8_t kSlotIdkKeys[4] = {
                    IdkKey::Num1,
                    IdkKey::Num2,
                    IdkKey::Num3,
                    IdkKey::Num4,
                };
                QueueNativeActionPulseInternal(kSlotNativeBits[input.requestedVehicleSlot], 4u);
                QueueInProcessKeyPulseInternal(kSlotIdkKeys[input.requestedVehicleSlot], 4u, 0.070f);
                g_prevRequestedVehicleSlot = input.requestedVehicleSlot;
            }
        } else {
            g_prevRequestedVehicleSlot = -1;
        }

        {
            NativeContinuousSnapshot cont{};
            TryReadNativeContinuous(cont);
            cont.active = true;
            cont.moveAlreadyInBodySpace = true;
            cont.blockToggleCamera      = !isWarPigeon && !recoveringFromChaseCam;
            cont.selfRepairHeld         = effSelfRepairHeld;
            cont.airshipAltitudeAxis    = effAirshipAltAxis;
            if (isCavalryRider && (input.cavalrySprintHeld || input.cavalryLanceChargeActive)) {
                cont.sprint = true;
            }
            if (isCavalryRider && (input.nativeInput.zoom || input.cavalryLanceChargeActive)) {
                cont.zoom = true;
            }
            if (outState.inHoverAirshipPilot &&
                (input.airshipDownwardBombSightActive || (mounted.hasOpticalScope && input.opticalScopeActive)))
            {
                cont.zoom = true;
            } else if (isFixedWingPilot && !isWarPigeon) {
                if (outState.aircraftBombSlotActive) {
                    // Wave 17: 按住 LT 时向引擎发送原生 ConceptZoom，直接启用寒霜原版投弹镜相机与 3D 原版分划网格！
                    cont.zoom = input.aircraftDownwardBombSightActive;
                } else if (input.opticalScopeActive) {
                    cont.zoom = true;
                }
            }
            cont.dampedTurretAimActive = allowDampedAim;
            cont.turretAimStickX       = allowDampedAim ? std::clamp(input.turretAimStick.x, -1.0f, 1.0f) : 0.0f;
            cont.turretAimStickY       = allowDampedAim ? std::clamp(input.turretAimStick.y, -1.0f, 1.0f) : 0.0f;
            if (isCavalryRider && outState.hasCavalryAimYaw) {
                float adjLR = cont.moveLR;
                float adjFB = cont.moveFB;
                TransformCavalryStickToAimRelative(
                    cont.moveLR,
                    cont.moveFB,
                    outState.mountHullYawRad,
                    outState.cavalryAimYawRad,
                    adjLR,
                    adjFB);
                cont.moveLR = adjLR;
                cont.moveFB = adjFB;
            }
            PublishNativeContinuous(cont);
        }

        // 4-5. 挂载 Shadow VTable #5 (ClientWeaponComponent::vt[44]) 并驱动炮塔瞄准
        if (mounted.weaponComp) {
            EnsureMountedCwcShadowVTable(g_cachedImgBase, mounted.weaponComp);
        }

        const XMFLOAT3 hmdPosF(input.hmdWorldMatrix._41, input.hmdWorldMatrix._42, input.hmdWorldMatrix._43);
        const XMFLOAT3 boreRefPos = (isCavalryRider && outState.hasMountHullTransform)
            ? outState.mountAnchorWorldPos
            : (hasEffectiveIncomingCam
                ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                : hmdPosF);
        bool shootSpaceNearSeat = false;
        if (mounted.hasShootSpace) {
            const float sdx = mounted.shootSpace._41 - boreRefPos.x;
            const float sdy = mounted.shootSpace._42 - boreRefPos.y;
            const float sdz = mounted.shootSpace._43 - boreRefPos.z;
            shootSpaceNearSeat = (sdx * sdx + sdy * sdy + sdz * sdz) <= (6.0f * 6.0f);
        }
        const uint64_t curCwcTicks = g_mountedCwcHookTicks.load(std::memory_order_relaxed);
        g_prevMountedCwcTicks = curCwcTicks;

        // Wave 6: 仿真心跳驱动的 vt[44] 存活看门狗（仅当 TID_Sim 实际推进时计数，4 次仿真步进 ~0.08s 兜底降权，
        // 免疫暂停菜单/渲染掉帧误触发；常规切弹种已由 SelectMountedWeaponSlotZeroLatency 签名刷新实现第 0 帧零延迟切换！）
        const uint64_t ikbTicks = g_ikbHookTicks.load(std::memory_order_relaxed);
        const uint64_t simHeartbeatTicks = (ikbTicks > 0)
            ? ikbTicks
            : g_mountedMouseHookTicks.load(std::memory_order_relaxed);
        FrostbiteWeaponBridge::UpdateMountedCwcLivenessWatchdog(
            mounted.weaponComp,
            mounted.mountedHasMultipleWeapons,
            curCwcTicks,
            simHeartbeatTicks,
            g_mountedSeatLiveness,
            4u);

        XMFLOAT4X4 effectiveShootSpace = shootSpaceNearSeat
            ? mounted.shootSpace
            : (hasEffectiveIncomingCam
                ? ConvertOpenXrToFrostbiteWeaponMatrix(effectiveIncomingCamMat)
                : (mounted.hasAimTransform ? mounted.aimTransform : mounted.mountBaseTransform));

        // Wave 5.2 实机根因修复：阻尼重炮/坦克炮塔 100% 无条件使用引擎原版刚性绑定旋转炮塔的炮口观察相机
        // effectiveIncomingCamMat 作为 effectiveShootSpace 与唯一 500m 射线源，彻底消除按 cwcTickAdvanced 切换导致的双准星闪烁！
        bool useLiveCamForDampedBore = false;
        if (mounted.isDamped && hasEffectiveIncomingCam) {
            effectiveShootSpace = ConvertOpenXrToFrostbiteWeaponMatrix(effectiveIncomingCamMat);
            useLiveCamForDampedBore = true;
        }

        SimMountedWeaponSnapshot mSnap{};
        mSnap.active              = true;
        mSnap.isDamped            = allowDampedAim;
        mSnap.wrapYaw360          = mounted.wrapYaw360;
        mSnap.preferSnapMuzzleRay = useLiveCamForDampedBore;
        mSnap.clientGameContext   = mounted.clientGameContext;
        mSnap.weaponCompPtr     = mounted.weaponComp;
        mSnap.weaponCompDataPtr = mounted.weaponCompData;
        mSnap.clientWeaponPtr   = mounted.clientWeapon;
        mSnap.aimingSimPtr      = mounted.aimingSim;
        mSnap.turretAimStickX   = allowDampedAim ? std::clamp(input.turretAimStick.x, -1.0f, 1.0f) : 0.0f;
        mSnap.turretAimStickY   = allowDampedAim ? std::clamp(input.turretAimStick.y, -1.0f, 1.0f) : 0.0f;
        mSnap.hmdPosF           = hmdPosF;
        mSnap.frameTickCounter  = input.frameTickCounter;

        const bool imouseServoActive =
            g_imouseShadowInstalled.load(std::memory_order_acquire) &&
            (g_mountedMouseHookTicks.load(std::memory_order_relaxed) > 0);
        float loggedTargetSimYaw = 0.0f, loggedTargetSimPitch = 0.0f;

        const bool useOpenPintleHandLever =
            !mounted.isDamped && (mounted.seatArchetype == VehicleSeatArchetype::W1_OpenPintle);
        const bool use360DecoupledOpenPintle =
            useOpenPintleHandLever && mounted.isFull360RotatingTurret;
        outState.allowSeatRigSnapTurn  = useOpenPintleHandLever && !use360DecoupledOpenPintle;
        outState.seatSnapTurnWrap360   = mounted.wrapYaw360 || ((mounted.maxYawRad - mounted.minYawRad) >= 6.10f);
        outState.seatSnapTurnMinYawRad = -mounted.maxYawRad;
        outState.seatSnapTurnMaxYawRad = -mounted.minYawRad;

        if (useOpenPintleHandLever &&
            (input.isRightHandTracked || input.isLeftHandTracked || g_tripodHasParkedAimDir) &&
            (mounted.hasMountBase || shootSpaceNearSeat || hasEffectiveIncomingCam))
        {
            // Wave 5 / 13: W1 敞开枢轴机枪炮座局部空间 (Mount-Local) 真实枪尾杠杆瞄准 + 右摇杆席位转向同步
            //   - 首次进入该炮位时，将炮管原生前向 effectiveShootSpace.row2 投影至 Mount-Local Space 初始化 g_tripodParkedAimDir；
            //   - 虚拟支点与停放朝向严格保持在炮座/机身局部系内，彻底免疫 60 m/s 飞行航速甩离；
            //   - 玩家在 W1 席位用右摇杆转向 VR 视角时，同步旋转局部停放朝向与虚拟支点，360° 与受限射界无缝衔接！
            XMFLOAT3 pivotWorld(effectiveShootSpace._41, effectiveShootSpace._42, effectiveShootSpace._43);
            if (mounted.hasMountBase) {
                const float bdx = mounted.mountBaseTransform._41 - hmdPosF.x;
                const float bdy = mounted.mountBaseTransform._42 - hmdPosF.y;
                const float bdz = mounted.mountBaseTransform._43 - hmdPosF.z;
                if ((bdx * bdx + bdy * bdy + bdz * bdz) <= (3.0f * 3.0f)) {
                    pivotWorld = XMFLOAT3(
                        mounted.mountBaseTransform._41,
                        mounted.mountBaseTransform._42,
                        mounted.mountBaseTransform._43);
                }
            }

            XMFLOAT4X4 mountRefFbMat = mounted.hasMountBase
                ? mounted.mountBaseTransform
                : ConvertOpenXrToFrostbiteWeaponMatrix(outState.mountBaseWorldMatrix);
            mountRefFbMat._41 = pivotWorld.x;
            mountRefFbMat._42 = pivotWorld.y;
            mountRefFbMat._43 = pivotWorld.z;
            mountRefFbMat._44 = 1.0f;

            if (mounted.entryComp != g_lastMountedEntryPtr) {
                g_hasMountedSmoothedFwd = false;
                g_spadeGripHasLatchedBarYaw = false;
                g_spadeGripLatchedBarYawRad = 0.0f;
                g_mountedArmsWalkedAway = false;
                g_lastMountedEntryPtr = mounted.entryComp;
                g_tripodPrevGripMask = 0;
                g_tripodPrevRecenterEpoch = input.recenterEpoch;
                g_lastMountedRayDist = 60.0f;
                g_prevW1RigSnapTurnYaw = std::isfinite(input.seatRigSnapTurnYawRad) ? input.seatRigSnapTurnYawRad : 0.0f;

                auto norm3Init = [](float x, float y, float z, XMFLOAT3 fallback) noexcept -> XMFLOAT3 {
                    const float len = std::sqrt(x * x + y * y + z * z);
                    if (!std::isfinite(len) || len < 1e-4f) return fallback;
                    return XMFLOAT3(x / len, y / len, z / len);
                };
                const XMFLOAT3 L = norm3Init(
                    mountRefFbMat._11, mountRefFbMat._12, mountRefFbMat._13, { -1.0f, 0.0f, 0.0f });
                const float dotUL =
                    mountRefFbMat._21 * L.x + mountRefFbMat._22 * L.y + mountRefFbMat._23 * L.z;
                const XMFLOAT3 U = norm3Init(
                    mountRefFbMat._21 - dotUL * L.x,
                    mountRefFbMat._22 - dotUL * L.y,
                    mountRefFbMat._23 - dotUL * L.z,
                    { 0.0f, 1.0f, 0.0f });
                XMFLOAT3 F = norm3Init(
                    L.y * U.z - L.z * U.y,
                    L.z * U.x - L.x * U.z,
                    L.x * U.y - L.y * U.x,
                    { 0.0f, 0.0f, 1.0f });
                const float dotFRow2 =
                    F.x * mountRefFbMat._31 + F.y * mountRefFbMat._32 + F.z * mountRefFbMat._33;
                if (std::isfinite(dotFRow2) && dotFRow2 < -1e-4f) {
                    F.x = -F.x; F.y = -F.y; F.z = -F.z;
                }

                const XMFLOAT3 initWorldFwd = norm3Init(
                    effectiveShootSpace._31, effectiveShootSpace._32, effectiveShootSpace._33, F);
                const float lx = initWorldFwd.x * L.x + initWorldFwd.y * L.y + initWorldFwd.z * L.z;
                const float ly = initWorldFwd.x * U.x + initWorldFwd.y * U.y + initWorldFwd.z * U.z;
                const float lz = initWorldFwd.x * F.x + initWorldFwd.y * F.y + initWorldFwd.z * F.z;
                g_tripodParkedAimDir = norm3Init(lx, ly, lz, { 0.0f, 0.0f, 1.0f });
                g_tripodHasParkedAimDir = true;
            }

            const XMFLOAT3 rightHandWorldPos(
                input.rightHandWorldMatrix._41,
                input.rightHandWorldMatrix._42,
                input.rightHandWorldMatrix._43);
            const XMFLOAT3 leftHandWorldPos(
                input.leftHandWorldMatrix._41,
                input.leftHandWorldMatrix._42,
                input.leftHandWorldMatrix._43);
            const bool rightGrip = input.mountedRightGripHeld && input.isRightHandTracked;
            const bool leftGrip  = input.mountedLeftGripHeld  && input.isLeftHandTracked;
            // Wave 14: 提高双手常态跟手带宽 (>= 18 Hz) 消除重机枪拖滞感；按住 LT 精细稳枪时平滑降至 6.5 Hz；
            //          统一透传启动器可调灵敏度 tripodAimSensitivity ([0.25, 4.00])！
            const float cfgTwoHandHz = std::clamp(
                std::isfinite(input.tripodTwoHandSmoothHz) ? input.tripodTwoHandSmoothHz : 8.5f,
                2.0f,
                45.0f);
            const float effSmoothHz = input.stabilizeAimHeld
                ? (std::min)(cfgTwoHandHz, 6.5f)
                : (std::max)(cfgTwoHandHz, 18.0f);
            const float effTripodSens = std::clamp(
                std::isfinite(input.tripodAimSensitivity) ? input.tripodAimSensitivity : 1.0f,
                FrostbiteWeaponBridge::kMinTripodAimSensitivity,
                FrostbiteWeaponBridge::kMaxTripodAimSensitivity);

            const float curRigSnapYaw = std::isfinite(input.seatRigSnapTurnYawRad) ? input.seatRigSnapTurnYawRad : 0.0f;
            const float deltaRigSnapYaw = WrapAngleSignedPi(curRigSnapYaw - g_prevW1RigSnapTurnYaw);
            g_prevW1RigSnapTurnYaw = curRigSnapYaw;

            const XMFLOAT3 desiredFwd = (use360DecoupledOpenPintle && input.hasRigLocalHandPoses)
                ? FrostbiteWeaponBridge::ComputeStageDecoupled360PintleAimDirection(
                      mountRefFbMat,
                      input.rightHandRigLocalPos,
                      input.leftHandRigLocalPos,
                      rightGrip,
                      leftGrip,
                      input.deltaTimeSeconds,
                      effSmoothHz,
                      mounted.minPitchRad,
                      mounted.maxPitchRad,
                      input.recenterEpoch,
                      g_tripodParkedAimDir,
                      g_tripodHasParkedAimDir,
                      g_tripodVirtualPivot,
                      g_tripodPrevGripMask,
                      g_tripodPrevRecenterEpoch,
                      effTripodSens)
                : ComputeMountLocalTripodPivotLeverAimDirection(
                      mountRefFbMat,
                      rightHandWorldPos,
                      leftHandWorldPos,
                      rightGrip,
                      leftGrip,
                      input.deltaTimeSeconds,
                      effSmoothHz,
                      deltaRigSnapYaw,
                      g_tripodParkedAimDir,
                      g_tripodHasParkedAimDir,
                      g_tripodVirtualPivot,
                      g_tripodPrevGripMask,
                      effTripodSens);

            g_mountedSmoothedFwd = desiredFwd;
            g_hasMountedSmoothedFwd = true;

            if (mounted.hasMountBase) {
                float targetSimYaw = 0.0f, targetSimPitch = 0.0f;
                if (ComputeClientAimEntityLocalYawPitch(
                        mounted.mountBaseTransform,
                        desiredFwd,
                        mounted.minYawRad,
                        mounted.maxYawRad,
                        mounted.minPitchRad,
                        mounted.maxPitchRad,
                        targetSimYaw,
                        targetSimPitch))
                {
                    // Wave 14 防机械止挡死区积累：当枪口顶到射界偏航/俯仰限位时，将钳位后的局部朝向同步回 g_tripodParkedAimDir，
                    // 确保玩家反方向拉手第 1 毫米即刻跟手回摆，绝不产生越界空行程！
                    {
                        const float cp = std::cos(targetSimPitch);
                        const float sp = std::sin(targetSimPitch);
                        const float sy = std::sin(targetSimYaw);
                        const float cy = std::cos(targetSimYaw);
                        const XMFLOAT3 clampedLocal(-cp * sy, sp, cp * cy);
                        const float alignDot =
                            clampedLocal.x * g_tripodParkedAimDir.x +
                            clampedLocal.y * g_tripodParkedAimDir.y +
                            clampedLocal.z * g_tripodParkedAimDir.z;
                        if (std::isfinite(alignDot) && alignDot < 0.9999f) {
                            g_tripodParkedAimDir = clampedLocal;
                        }
                    }

                    loggedTargetSimYaw = targetSimYaw;
                    loggedTargetSimPitch = targetSimPitch;

                    const XMFLOAT3 muzzlePivot(effectiveShootSpace._41, effectiveShootSpace._42, effectiveShootSpace._43);
                    // 注意：ComposeMountedShootSpaceFromAngles 采用 +yaw=左转(CCW)，而 ClientAimEntity simYaw 采用 +yaw=右转(CW)
                    const XMFLOAT4X4 synthShootSpace = ComposeMountedShootSpaceFromAngles(
                        mounted.mountBaseTransform, muzzlePivot, -targetSimYaw, targetSimPitch);

                    mSnap.hasTargetPose       = true;
                    mSnap.targetLocalYawRad   = -targetSimYaw;
                    mSnap.targetLocalPitchRad = targetSimPitch;
                    mSnap.targetSimYawRad     = targetSimYaw;
                    mSnap.targetSimPitchRad   = targetSimPitch;
                    mSnap.fbShootSpaceMat     = synthShootSpace;

                    // 仅当 IMouse 闭环伺服尚未激活时使用合成发射矩阵兜底；伺服激活后严格读取真实旋转+钳位后的 m_shootSpace！
                    if (!imouseServoActive) {
                        effectiveShootSpace = synthShootSpace;
                        if (use360DecoupledOpenPintle) {
                            const XMFLOAT4X4 zeroPitchFallback = ComposeMountedShootSpaceFromAngles(
                                mounted.mountBaseTransform, outState.mountAnchorWorldPos, -targetSimYaw, 0.0f);
                            const XMFLOAT4X4 zeroPitchCam = ConvertFrostbiteLinearToCameraMatrix(zeroPitchFallback);
                            if (mounted.isStationary) {
                                outState.mountHullYawRad = extractCamHorizYaw(zeroPitchCam);
                                outState.mountBaseWorldMatrix = makeFlatCamMat(outState.mountHullYawRad, outState.mountAnchorWorldPos);
                            } else if (mounted.hasVehicleHullTransform || mounted.hasMountBase) {
                                const XMFLOAT4X4 hullCam = mounted.hasVehicleHullTransform
                                    ? ConvertFrostbiteLinearToCameraMatrix(mounted.vehicleHullTransform)
                                    : ConvertFrostbiteLinearToCameraMatrix(mounted.mountBaseTransform);
                                outState.mountBaseWorldMatrix = ComposeHullAttitudeWithTurretAzimuth(hullCam, zeroPitchCam);
                                outState.mountHullYawRad = extractCamHorizYaw(outState.mountBaseWorldMatrix);
                            }
                        }
                        if (g_mountedCwcHookTicks.load(std::memory_order_relaxed) == 0) {
                            if (mounted.aimingSim) {
                                WriteMountedAimSimYawPitch(mounted.aimingSim, g_cachedImgBase, targetSimYaw, targetSimPitch);
                            }
                            if (mounted.clientWeapon) {
                                WriteLinearTransformSafe(mounted.clientWeapon + kOffShootSpaceInClientWeapon, synthShootSpace);
                            }
                        }
                    }
                }
            } else {
                // Wave 4.3: 无 ClientAimEntity 的载具纯机枪席位（Mark V 3/4 号舱侧机枪）：直接枪管闭环伺服！
                mSnap.useDirectBarrelServo = true;
                mSnap.hasTargetPose        = true;
                mSnap.desiredWorldFwdF     = desiredFwd;
                ComputeDirectBarrelLocalErrorYawPitch(
                    effectiveShootSpace, desiredFwd, loggedTargetSimYaw, loggedTargetSimPitch);
            }
        } else if (isCavalryRider && input.isRightHandTracked) {
            // Wave 13 / 15: D5 骑兵 360° 空间指向闭环伺服 (IMouse::vt[3])（Winchester 马枪双手握持时同步采用双手护木枪轴！）
            const bool useTwoHandCavRifle =
                outState.inCavalryRifleWeapon &&
                input.isTwoHandedGripping &&
                input.hasPrecomputedTwoHandedMatrix;
            const XMFLOAT4X4& cavAimSourceMat = useTwoHandCavRifle
                ? input.twoHandedWeaponWorldMatrix
                : input.rightHandWorldMatrix;
            XMFLOAT3 desiredFwd = outState.inCavalryLanceWeapon
                ? FrostbiteWeaponBridge::ComputeCavalryLanceTipDirectionFromOpenXrWeaponMat(cavAimSourceMat)
                : XMFLOAT3(-cavAimSourceMat._31, -cavAimSourceMat._32, -cavAimSourceMat._33);
            const float dLen = std::sqrt(
                desiredFwd.x * desiredFwd.x + desiredFwd.y * desiredFwd.y + desiredFwd.z * desiredFwd.z);
            if (std::isfinite(dLen) && dLen > 1e-4f) {
                desiredFwd.x /= dLen;
                desiredFwd.y /= dLen;
                desiredFwd.z /= dLen;

                const XMFLOAT3 saddleFallbackPos = outState.hasMountHullTransform
                    ? outState.mountAnchorWorldPos
                    : hmdPosF;
                if (!shootSpaceNearSeat) {
                    const XMFLOAT4X4 baseCavFbMat = ConvertOpenXrToFrostbiteWeaponMatrix(cavAimSourceMat);
                    if (outState.inCavalryLanceWeapon) {
                        const XMFLOAT4X4 lanceFbMat =
                            FrostbiteWeaponBridge::BuildCavalryLanceFrostbiteWeaponMatrix(baseCavFbMat);
                        // ShootSpace 以 row2 (+Z) 为瞄准射线前向，将长枪 row1 (枪尖轴) 赋予 ShootSpace.row2 供 3D 准星与冲刺圆环使用
                        effectiveShootSpace = baseCavFbMat;
                        effectiveShootSpace._21 = -lanceFbMat._31;
                        effectiveShootSpace._22 = -lanceFbMat._32;
                        effectiveShootSpace._23 = -lanceFbMat._33;
                        effectiveShootSpace._31 =  lanceFbMat._21;
                        effectiveShootSpace._32 =  lanceFbMat._22;
                        effectiveShootSpace._33 =  lanceFbMat._23;
                    } else {
                        effectiveShootSpace = baseCavFbMat;
                    }
                    effectiveShootSpace._41 = saddleFallbackPos.x;
                    effectiveShootSpace._42 = saddleFallbackPos.y;
                    effectiveShootSpace._43 = saddleFallbackPos.z;
                    effectiveShootSpace._44 = 1.0f;
                }

                if (mounted.hasMountBase && mounted.aimingSim) {
                    float targetSimYaw = 0.0f, targetSimPitch = 0.0f;
                    if (ComputeClientAimEntityLocalYawPitch(
                            mounted.mountBaseTransform,
                            desiredFwd,
                            mounted.minYawRad,
                            mounted.maxYawRad,
                            mounted.minPitchRad,
                            mounted.maxPitchRad,
                            targetSimYaw,
                            targetSimPitch))
                    {
                        loggedTargetSimYaw   = targetSimYaw;
                        loggedTargetSimPitch = targetSimPitch;

                        const XMFLOAT3 muzzlePivot(
                            effectiveShootSpace._41, effectiveShootSpace._42, effectiveShootSpace._43);
                        const XMFLOAT4X4 synthShootSpace = ComposeMountedShootSpaceFromAngles(
                            mounted.mountBaseTransform, muzzlePivot, -targetSimYaw, targetSimPitch);

                        mSnap.hasTargetPose       = true;
                        mSnap.wrapYaw360          = true;
                        mSnap.targetLocalYawRad   = -targetSimYaw;
                        mSnap.targetLocalPitchRad = targetSimPitch;
                        mSnap.targetSimYawRad     = targetSimYaw;
                        mSnap.targetSimPitchRad   = targetSimPitch;
                        mSnap.fbShootSpaceMat     = synthShootSpace;

                        if (!imouseServoActive) {
                            if (shootSpaceNearSeat) {
                                effectiveShootSpace = synthShootSpace;
                            }
                            if (g_mountedCwcHookTicks.load(std::memory_order_relaxed) == 0) {
                                WriteMountedAimSimYawPitch(mounted.aimingSim, g_cachedImgBase, targetSimYaw, targetSimPitch);
                                if (mounted.clientWeapon) {
                                    WriteLinearTransformSafe(mounted.clientWeapon + kOffShootSpaceInClientWeapon, synthShootSpace);
                                }
                            }
                        }
                    }
                } else {
                    mSnap.useDirectBarrelServo = true;
                    mSnap.hasTargetPose        = true;
                    mSnap.desiredWorldFwdF     = desiredFwd;
                    ComputeDirectBarrelLocalErrorYawPitch(
                        effectiveShootSpace, desiredFwd, loggedTargetSimYaw, loggedTargetSimPitch);
                }
            }
        } else if (allowDampedAim) {
            if (!imouseServoActive && mounted.aimingSim &&
                (std::fabs(input.turretAimStick.x) > 0.01f || std::fabs(input.turretAimStick.y) > 0.01f))
            {
                float curYaw = 0.0f, curPitch = 0.0f;
                if (SafeReadMem(mounted.aimingSim + kOffYawInAimSim, &curYaw, sizeof(curYaw)) &&
                    SafeReadMem(mounted.aimingSim + kOffPitchInAimSim, &curPitch, sizeof(curPitch)) &&
                    std::isfinite(curYaw) && std::isfinite(curPitch))
                {
                    float nextYaw = curYaw, nextPitch = curPitch;
                    // simYaw +右转 -> 传 -stickX 使 IntegrateDampedTurretAngles (+yaw=左转) 反向叠加 +stickX
                    IntegrateDampedTurretAngles(
                        curYaw, curPitch,
                        -input.turretAimStick.x, input.turretAimStick.y,
                        input.deltaTimeSeconds,
                        0.65f, 0.45f,
                        mounted.minYawRad, mounted.maxYawRad,
                        mounted.minPitchRad, mounted.maxPitchRad,
                        nextYaw, nextPitch);
                    WriteMountedAimSimYawPitch(mounted.aimingSim, g_cachedImgBase, nextYaw, nextPitch);
                }
            }
        }

        const XMFLOAT3 muzzleOrigin(effectiveShootSpace._41, effectiveShootSpace._42, effectiveShootSpace._43);
        XMFLOAT3 muzzleDir(effectiveShootSpace._31, effectiveShootSpace._32, effectiveShootSpace._33);
        const float mLen = std::sqrt(muzzleDir.x * muzzleDir.x + muzzleDir.y * muzzleDir.y + muzzleDir.z * muzzleDir.z);
        if (mLen > 1e-4f) {
            muzzleDir.x /= mLen;
            muzzleDir.y /= mLen;
            muzzleDir.z /= mLen;
        }
        mSnap.muzzleOriginF = muzzleOrigin;
        mSnap.muzzleDirF    = muzzleDir;
        PublishSimMountedWeapon(mSnap);

        // 4-5b. Wave 4.2 / 11.1 / 12 / 13 炮手、敞篷驾驶位 (D1) 与 D5 骑兵马鞍躯干/头部隐藏（保留双臂，原版 3P 信鸽严禁隐藏身体骨骼！）
        if (!isWarPigeon &&
            (input.hide1pTorsoMesh || outState.inDeployedMortar ||
             mounted.seatArchetype == VehicleSeatArchetype::D1_TransportDriver ||
             isCavalryRider ||
             mounted.showSoldierInEntry || mounted.show1pSoldierInEntry) &&
            mounted.soldierEntity &&
            (mounted.ant1Entity || mounted.ant3Entity))
        {
            EnsureMountedGunnerBodyBound(
                mounted.soldierEntity,
                mounted.ant1Entity,
                mounted.ant3Entity,
                g_cachedImgBase,
                input.frameTickCounter);
            if (mounted.ant1Entity) {
                EnsureAnt1Sub50ShadowVTable(g_cachedImgBase, mounted.ant1Entity);
            }
            if (mounted.ant3Entity) {
                EnsureAnt3Sub50ShadowVTable(g_cachedImgBase, mounted.ant3Entity);
            }

            XMFLOAT3 seatAnchorPos = (outState.inDeployedMortar && !outState.inMortarShellCamera && outState.hasMortar1pAnchor)
                ? outState.mortar1pEyeWorldPos
                : ((isCavalryRider && outState.hasMountHullTransform)
                    ? outState.mountAnchorWorldPos
                    : (hasEffectiveIncomingCam
                        ? XMFLOAT3(effectiveIncomingCamMat._41, effectiveIncomingCamMat._42, effectiveIncomingCamMat._43)
                        : (outState.hasMountHullTransform ? outState.mountAnchorWorldPos : hmdPosF)));
            if (mounted.isStationary && mounted.isFull360RotatingTurret &&
                std::isfinite(seatAnchorPos.y) && std::isfinite(hmdPosF.y) &&
                std::fabs(seatAnchorPos.y - hmdPosF.y) < 0.45f)
            {
                // Wave 16.2: 360° 固定防空炮 (GBR_QF1) 垂直眼高锁定不随高仰角炮尾动画下蹲浮动，消除 <=0.45m 动画高差误触发 armsAway=1 隐藏双手
                seatAnchorPos.y = hmdPosF.y;
            }
            g_mountedArmsWalkedAway = isCavalryRider
                ? false
                : ComputeMountedWalkAwayHideArms(hmdPosF, seatAnchorPos, g_mountedArmsWalkedAway, 0.48f, 0.40f);

            XMFLOAT3 hmdRightF(input.hmdWorldMatrix._11, input.hmdWorldMatrix._12, input.hmdWorldMatrix._13);
            XMFLOAT3 hmdUpF(input.hmdWorldMatrix._21, input.hmdWorldMatrix._22, input.hmdWorldMatrix._23);
            XMFLOAT3 hmdBackXZ(input.hmdWorldMatrix._31, 0.0f, input.hmdWorldMatrix._33);
            const float hbLen = std::sqrt(hmdBackXZ.x * hmdBackXZ.x + hmdBackXZ.z * hmdBackXZ.z);
            if (hbLen > 1e-4f) { hmdBackXZ.x /= hbLen; hmdBackXZ.z /= hbLen; }
            else { hmdBackXZ = XMFLOAT3(0.0f, 0.0f, 1.0f); }

            const bool downwardBombSightHideAll =
                (isFixedWingPilot && outState.aircraftBombSlotActive && input.aircraftDownwardBombSightActive) ||
                (outState.inHoverAirshipPilot && input.airshipDownwardBombSightActive);
            SimMountedBodySnapshot mBodySnap{};
            mBodySnap.active = true;
            mBodySnap.hideBody = true;
            mBodySnap.hideAllBonesIncludingArms = outState.inDeployedMortar || downwardBombSightHideAll;
            mBodySnap.hideArmsWalkedAway = mBodySnap.hideAllBonesIncludingArms ? true : g_mountedArmsWalkedAway;
            mBodySnap.isCavalryRider = isCavalryRider;
            mBodySnap.cavalry6DofHandsActive = isCavalryRider && input.enable1pArmIk;
            mBodySnap.isRightHandTracked = input.isRightHandTracked;
            mBodySnap.isLeftHandTracked = input.isLeftHandTracked;
            mBodySnap.isTwoHandedGripping =
                isCavalryRider &&
                outState.inCavalryRifleWeapon &&
                input.isTwoHandedGripping &&
                input.hasPrecomputedTwoHandedMatrix;
            mBodySnap.soldierPtr = mounted.soldierEntity;
            mBodySnap.ant1EntityPtr = mounted.ant1Entity;
            mBodySnap.ant3EntityPtr = mounted.ant3Entity;
            mBodySnap.hmdPosF = hmdPosF;
            mBodySnap.hmdRightF = hmdRightF;
            mBodySnap.hmdUpF = hmdUpF;
            mBodySnap.hmdBackXZF = hmdBackXZ;
            mBodySnap.neckTuckWorldF = isCavalryRider
                ? XMFLOAT3(
                      hmdPosF.x + 0.42f * hmdBackXZ.x,
                      hmdPosF.y - 0.48f,
                      hmdPosF.z + 0.42f * hmdBackXZ.z)
                : XMFLOAT3(
                      hmdPosF.x + 0.35f * hmdBackXZ.x,
                      hmdPosF.y - 0.22f,
                      hmdPosF.z + 0.35f * hmdBackXZ.z);
            if (isCavalryRider) {
                const bool hasHullOrg = mounted.hasVehicleHullTransform || mounted.hasMountBase;
                const XMFLOAT4X4& orgMat = mounted.hasVehicleHullTransform
                    ? mounted.vehicleHullTransform
                    : mounted.mountBaseTransform;
                mBodySnap.hasHorseHullOrigin = hasHullOrg;
                if (hasHullOrg) {
                    mBodySnap.horseHullOriginF = XMFLOAT3(orgMat._41, orgMat._42, orgMat._43);
                }
                const XMFLOAT4X4& cavHandXrMat = mBodySnap.isTwoHandedGripping
                    ? input.twoHandedWeaponWorldMatrix
                    : input.rightHandWorldMatrix;
                const XMFLOAT4X4 baseCavFbWepMat = ConvertOpenXrToFrostbiteWeaponMatrix(cavHandXrMat);
                mBodySnap.fbWeaponWorldMat = outState.inCavalryLanceWeapon
                    ? FrostbiteWeaponBridge::BuildCavalryLanceFrostbiteWeaponMatrix(baseCavFbWepMat)
                    : baseCavFbWepMat;
                mBodySnap.leftHandWorldMat = input.leftHandWorldMatrix;
            }
            PublishSimMountedBody(mBodySnap);
            ApplyMountedBodyHideOverride(mBodySnap, 0, false);
        } else {
            ClearSimMountedBody();
            UninstallAnt3Sub50ShadowVTable();
        }
        outState.mountedBodyHiddenActive       = g_mountedBodyHiddenActive.load(std::memory_order_relaxed);
        outState.mountedArmsWalkedAwayHidden   = g_mountedArmsWalkedAwayHidden.load(std::memory_order_relaxed);

        // 4-6. 实时 500m 炮管物理射线（来自 TID_Sim）与照门侧方 3D 浮动过热/弹药锚点（严格锚定于真实旋转+钳位后的炮管！）
        outState.muzzleOriginWorld     = muzzleOrigin;
        outState.muzzleDirectionWorld  = muzzleDir;
        outState.mountedSightWorldPos  = ComputeMountedSightAnchorPos(effectiveShootSpace);
        outState.hasMountedSightAnchor = true;

        SimRayResultSnapshot simRay{};
        if (TryReadSimRayResult(simRay) && simRay.rayCasterReady && simRay.hasMuzzleHit) {
            outState.hasReticleHit      = true;
            outState.reticleHitDistance = std::clamp(simRay.muzzleHitDist, 0.50f, kMaxReticleRaycastMeters);
            g_lastMountedRayDist        = outState.reticleHitDistance;
        } else {
            outState.hasReticleHit      = false;
            outState.reticleHitDistance = std::clamp(g_lastMountedRayDist, 5.0f, kMaxReticleRaycastMeters);
        }
        // Wave 5: 始终沿本帧实时炮管向量 (muzzleOrigin + muzzleDir * dist) 投影 3D 准星，
        // 即使瞄向天空或切至同轴 LMG 也绝不冻结在旧世界坐标！
        outState.reticleWorldPoint = XMFLOAT3(
            muzzleOrigin.x + muzzleDir.x * outState.reticleHitDistance,
            muzzleOrigin.y + muzzleDir.y * outState.reticleHitDistance,
            muzzleOrigin.z + muzzleDir.z * outState.reticleHitDistance);

        outState.mountedCwcHookTicks     = g_mountedCwcHookTicks.load(std::memory_order_relaxed);
        outState.mountedMouseHookTicks   = g_mountedMouseHookTicks.load(std::memory_order_relaxed);
        outState.nativeBorderInputActive = IsNativeInputHookActive();
        outState.nativeInputTicks        = g_nativeInputTicks.load(std::memory_order_relaxed);
        outState.nativePulseCount        = g_nativePulseCount.load(std::memory_order_relaxed);
        outState.inProcessKeyboardActive = IsInProcessKeyboardActive();
        outState.inProcessKeyboardTicks  = g_ikbHookTicks.load(std::memory_order_relaxed);
        outState.rayCasterActive         = g_rayCaster.verified;

        static uintptr_t s_lastLoggedMountedEntry = 0;
        static uint32_t  s_mountedLogCounter = 0;
        ++s_mountedLogCounter;
        if (mounted.entryComp != s_lastLoggedMountedEntry || (s_mountedLogCounter % 300 == 1)) {
            s_lastLoggedMountedEntry = mounted.entryComp;
            float liveSimY = 0.0f, liveSimP = 0.0f;
            if (mounted.aimingSim) {
                SafeReadMem(mounted.aimingSim + kOffYawInAimSim, &liveSimY, sizeof(liveSimY));
                SafeReadMem(mounted.aimingSim + kOffPitchInAimSim, &liveSimP, sizeof(liveSimP));
            }
            std::ostringstream oss;
            oss << "[WeaponBridge MOUNTED LIVE] arch=" << static_cast<int>(outState.seatArchetype)
                << " entry=0x" << std::hex << std::uppercase << mounted.entryComp
                << " veh=0x" << mounted.vehicleEntity
                << " cwc=0x" << mounted.weaponComp
                << " wf=0x" << mounted.weaponFiring
                << " type=\"" << mounted.vehTypeStr << "\""
                << " dmg=\"" << mounted.activeWeaponDmgName << "\""
                << " label=\"" << outState.mountedFireTypeLabel << "\""
                << " slot=" << std::dec << outState.mountedActiveWeaponSlot << "/" << outState.vehicleSlotCount
                << " seat=" << outState.currentEntryOrder << "/" << outState.humanEnterableSeatCount
                << "(mask=0x" << std::hex << static_cast<unsigned>(outState.humanEnterableSeatMask) << std::dec << ")"
                << " hullHP=" << std::fixed << std::setprecision(0) << outState.vehicleHealth << "/" << outState.vehicleMaxHealth
                << "(ok=" << (outState.hasVehicleHealth ? 1 : 0) << ")"
                << " ikb=" << (outState.inProcessKeyboardActive ? 1 : 0) << "(t=" << outState.inProcessKeyboardTicks << ")"
                << " stationary=" << (mounted.isStationary ? 1 : 0)
                << " damped=" << (mounted.isDamped ? 1 : 0)
                << " vis1p=" << (mounted.hasVisible1pGunAndHands ? 1 : 0)
                << " turret360=" << (mounted.isFull360RotatingTurret ? 1 : 0)
                << " indirect=" << (outState.inIndirectArtillery ? 1 : 0)
                << " directServo=" << (mSnap.useDirectBarrelServo ? 1 : 0)
                << " hull=" << (mounted.hasVehicleHullTransform ? 1 : 0)
                << " fullAtt=" << (outState.hasVehicleFullAttitude ? 1 : 0)
                << " airframe=" << (outState.inFixedWingAirframe ? 1 : 0)
                << " pigeon=" << (outState.isWarPigeon3P ? 1 : 0)
                << " bomb=" << (outState.aircraftBombSlotActive ? 1 : 0)
                << "(ovEye=" << (outState.overrideVehicleEyeWorldPos ? 1 : 0) << ")"
                << " cav=" << (outState.inCavalryRider ? 1 : 0)
                << "(melee=" << (outState.inCavalryMeleeWeapon ? 1 : 0)
                << ",lance=" << (outState.inCavalryLanceWeapon ? 1 : 0)
                << ",rifle=" << (outState.inCavalryRifleWeapon ? 1 : 0)
                << ",head=" << (outState.hasCavalryLiveHeadBone ? 1 : 0)
                << ",aimYaw=" << std::setprecision(2) << outState.cavalryAimYawRad << ")"
                << " optical=" << (outState.mountedWeaponHasOpticalScope ? 1 : 0)
                << "(shape=" << static_cast<int>(outState.vehicleOpticalSightShape)
                << ",fov=" << std::setprecision(1) << outState.vehicleOpticalZoomFovDeg
                << ",mask=" << (outState.mountedHasRealOpticalMask ? 1 : 0) << ")"
                << " rof=" << std::fixed << std::setprecision(1) << mounted.rateOfFireRpm
                << " oh=" << std::setprecision(2) << outState.mountedOverheat
                << "(uses=" << (outState.mountedUsesOverheat ? 1 : 0)
                << ",hot=" << (outState.mountedIsOverheated ? 1 : 0) << ")"
                << " ammo=" << outState.ammoInMag << "/" << outState.ammoReserve
                << " cwcTicks=" << outState.mountedCwcHookTicks
                << " imouse=" << (g_imouseShadowInstalled.load(std::memory_order_relaxed) ? 1 : 0)
                << "(t=" << outState.mountedMouseHookTicks
                << ",dx=" << g_lastInjectedMouseDx.load(std::memory_order_relaxed)
                << ",dy=" << g_lastInjectedMouseDy.load(std::memory_order_relaxed)
                << ",sc=" << std::setprecision(2) << g_imouseOnlineScaleDiag.load(std::memory_order_relaxed) << ")"
                << " simYP=(" << std::setprecision(3) << liveSimY << "/" << WrapAngleSignedPi(liveSimY) << "," << liveSimP << ")"
                << " tgtYP=(" << loggedTargetSimYaw << "," << loggedTargetSimPitch << ")"
                << " bodyHide=" << (outState.mountedBodyHiddenActive ? 1 : 0)
                << "(armsAway=" << (outState.mountedArmsWalkedAwayHidden ? 1 : 0)
                << ",a1=" << g_ant1Sub50HookHits.load(std::memory_order_relaxed)
                << ",a3=" << g_ant3Sub50HookHits.load(std::memory_order_relaxed) << ")"
                << " rayOk=" << (g_rayCaster.verified ? 1 : 0);
            bf1vr::Log(oss.str());
        }

        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_lastState = outState;
        return;
    }

    // 步兵模式（含 W4 步兵乘员位）：确保固定武器 Shadow VTable #5 & #7 已安全卸载并恢复固定武器相机覆写与载具合成按键；
    // 若当前处于骑马上下马切换至/脱离 3pstatichorsecamera 的短暂步兵帧 (outState.inCavalryRider == true)，保留 ant3 隐藏与头部滤波器！
    UninstallMountedCwcShadowVTable();
    if (!outState.inCavalryRider) {
        UninstallAnt3Sub50ShadowVTable();
        ClearSimMountedBody();
    }
    ReleaseVehicleSyntheticKeys();
    if (m_savedOverrides.mountedCamDataPatched && IsValidUserPtr(m_savedOverrides.mountedCamCompDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedCamCompDataPtr) == kInfoRvaCameraCompData) {
            SafeWriteByte(m_savedOverrides.mountedCamCompDataPtr + kOffAltViewEnabledInCamCompData, m_savedOverrides.origMountedAltViewEnabled);
        }
        m_savedOverrides.mountedCamDataPatched = false;
        m_savedOverrides.mountedCamCompDataPtr = 0;
    }
    if (m_savedOverrides.mountedAltViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedAltViewDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewDataPtr) == kInfoRvaAltCameraViewData) {
            SafeWriteByte(m_savedOverrides.mountedAltViewDataPtr + kOffAltViewLockMesh, m_savedOverrides.origAltViewLockMesh);
        }
        m_savedOverrides.mountedAltViewLockPatched = false;
        m_savedOverrides.mountedAltViewDataPtr = 0;
    }
    if (m_savedOverrides.mountedRegViewLockPatched && IsValidUserPtr(m_savedOverrides.mountedRegViewCamDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedRegViewCamDataPtr) == kInfoRvaCameraCompData) {
            SafeWriteByte(m_savedOverrides.mountedRegViewCamDataPtr + kOffRegViewLockMeshInCamCompData, m_savedOverrides.origRegViewLockMesh);
        }
        m_savedOverrides.mountedRegViewLockPatched = false;
        m_savedOverrides.mountedRegViewCamDataPtr = 0;
    }
    if (m_savedOverrides.mountedAltViewFadePatched && IsValidUserPtr(m_savedOverrides.mountedAltViewFadeDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedAltViewFadeDataPtr) == kInfoRvaAltCameraViewData) {
            SafeWriteByte(m_savedOverrides.mountedAltViewFadeDataPtr + kOffAltViewFadeToBlack, m_savedOverrides.origAltViewFadeToBlack);
        }
        m_savedOverrides.mountedAltViewFadePatched = false;
        m_savedOverrides.mountedAltViewFadeDataPtr = 0;
    }
    if (m_savedOverrides.mountedBombCamMeshPatched && IsValidUserPtr(m_savedOverrides.mountedBombCamMeshDataPtr)) {
        if (FrostbiteTypeProbe::ResolveObjectInfoDataRva(m_savedOverrides.mountedBombCamMeshDataPtr) == kInfoRvaCameraCompData) {
            SafeWriteByte(m_savedOverrides.mountedBombCamMeshDataPtr + kOffEnableCamMeshInCamCompData, m_savedOverrides.origEnableCameraMesh);
        }
        m_savedOverrides.mountedBombCamMeshPatched = false;
        m_savedOverrides.mountedBombCamMeshDataPtr = 0;
    }
    g_hasMountedSmoothedFwd = false;
    g_lastMountedEntryPtr = 0;
    g_spadeGripHasLatchedBarYaw = false;
    g_spadeGripLatchedBarYawRad = 0.0f;
    g_mountedArmsWalkedAway = false;
    g_hasMountedSeatHullYawOffset = false;
    g_mountedSeatHullYawOffsetRad = 0.0f;
    g_mountedSeatHullOffsetEntry = 0;
    g_tripodParkedAimDir = XMFLOAT3(0.0f, 0.0f, -1.0f);
    g_tripodHasParkedAimDir = false;
    g_tripodVirtualPivot = XMFLOAT3(0.0f, 0.0f, 0.0f);
    g_tripodPrevGripMask = 0;
    g_tripodPrevRecenterEpoch = 0;
    g_lastMountedRayDist = 60.0f;
    g_prevMountedCwcTicks = 0;
    g_mountedSeatLiveness = FrostbiteWeaponBridge::MountedSeatLivenessState{};
    g_auto1pCameraToggleCooldownSec = 0.0f;
    if (!outState.inCavalryRider) {
        g_cavalrySaddleEntryPtr = 0;
        g_cavalrySmoothedSaddleY = 0.0f;
        g_cavalryHeadFilter = FrostbiteWeaponBridge::CavalryHeadLocalFilterState{};
        ClearLiveCavalryRiderHead();
    }
    g_d4CockpitEntryPtr = 0;
    g_hasD4CockpitLocalOffset = false;
    g_d4CockpitLocalOffset = XMFLOAT3(0.0f, 0.79f, 0.68f);
    g_prevW1RigSnapTurnYaw = 0.0f;
    {
        std::lock_guard<std::mutex> lock(g_switchWatchdogMutex);
        g_switchWatchdogPending = false;
    }
    m_prevMountedOverheat = 0.0f;
    m_prevMountedWeaponPtr = 0;

    const float dtClamped = std::clamp(input.deltaTimeSeconds, 0.001f, 0.05f);
    StepMortarShellCameraAndBlinkState(
        g_mortarRuntime,
        0,
        false,
        false,
        XMFLOAT3{},
        XMFLOAT3{},
        0.0f,
        dtClamped,
        camDetails.activeCameraInfoDataRva == kInfoRvaUavCamera);
    outState.mortarBlinkFadeAlpha = g_mortarRuntime.blinkFadeAlpha;

    // Wave 5 / 16: 仅胸口快捷拉雷开启 0.70s 头显视线中心投掷窗口；手持抛物线道具 (十字弓/反坦克手雷/手雷) 严格跟随右手准星！
    if (input.grenadeQuickThrowTriggered) {
        g_grenadeHmdAimTimerSec = 0.70f;
    } else if (g_grenadeHmdAimTimerSec > 0.0f) {
        g_grenadeHmdAimTimerSec = (std::max)(0.0f, g_grenadeHmdAimTimerSec - dtClamped);
    }
    const bool grenadeHmdAimActive = (g_grenadeHmdAimTimerSec > 0.0f);

    // Wave 5: 实时读取 GunSway (+0x50, vt=+0x2C7F768) 散布半角（含姿态/移动/连发扩散，供纯白圆圈准星实时缩放）
    {
        constexpr float kDegToRad = XM_PI / 180.0f;
        bool readLiveGunSway = false;
        if (ptrs.weaponFiring && g_cachedImgBase) {
            uintptr_t gsPtr = 0, gsVt = 0;
            if (SafeReadMem(ptrs.weaponFiring + kOffGunSwayInWeaponFiring, &gsPtr, sizeof(gsPtr)) &&
                IsValidUserPtr(gsPtr) && (gsPtr & 0x7) == 0 &&
                SafeReadMem(gsPtr, &gsVt, sizeof(gsVt)) &&
                gsVt == g_cachedImgBase + kRvaGunSwayVTable)
            {
                float minDispDeg = 0.0f, curDispDeg = 0.0f;
                if (SafeReadMem(gsPtr + kOffGunSwayMinDispDeg, &minDispDeg, sizeof(minDispDeg)) &&
                    SafeReadMem(gsPtr + kOffGunSwayCurDispDeg, &curDispDeg, sizeof(curDispDeg)) &&
                    std::isfinite(minDispDeg) && std::isfinite(curDispDeg) &&
                    curDispDeg >= 0.05f && curDispDeg <= 35.0f)
                {
                    outState.liveDispersionAngleRad  = std::clamp(curDispDeg * kDegToRad, 0.003f, 0.22f);
                    outState.liveHipMinDispersionRad = std::clamp(
                        (minDispDeg >= 0.05f && minDispDeg <= 35.0f ? minDispDeg : curDispDeg) * kDegToRad,
                        0.003f, 0.22f);
                    readLiveGunSway = true;
                }
            }
        }
        if (!readLiveGunSway && g_extraOverrides.gunSwaySaved && g_extraOverrides.gunSwayPtr == ptrs.gunSwayData) {
            const float fallbackDeg = input.isTwoHandedGripping
                ? g_extraOverrides.origStandZoom.baseValue.minAngle
                : g_extraOverrides.origStandNoZoom.baseValue.minAngle;
            if (std::isfinite(fallbackDeg) && fallbackDeg >= 0.05f && fallbackDeg <= 35.0f) {
                const float fallbackRad = std::clamp(fallbackDeg * kDegToRad, 0.003f, 0.22f);
                outState.liveDispersionAngleRad  = fallbackRad;
                outState.liveHipMinDispersionRad = fallbackRad;
            }
        }
    }

    // 4. 计算 6DoF 武器基准世界矩阵（右手主握把 或 双手护木连线）与护木锚点
    XMMATRIX rightHandMat = XMLoadFloat4x4(&input.rightHandWorldMatrix);
    XMMATRIX leftHandMat  = XMLoadFloat4x4(&input.leftHandWorldMatrix);
    XMMATRIX hmdMat       = XMLoadFloat4x4(&input.hmdWorldMatrix);

    outState.foregripOffsetLocal = outState.isOneHandedWeapon
        ? XMFLOAT3(0.0f, 0.00f, -0.10f)
        : XMFLOAT3(0.0f, 0.02f, -0.28f);
    if (input.isRightHandTracked) {
        const XMVECTOR localFg = XMVectorSet(
            outState.foregripOffsetLocal.x,
            outState.foregripOffsetLocal.y,
            outState.foregripOffsetLocal.z,
            1.0f);
        XMStoreFloat3(&outState.foregripAnchorWorld, XMVector4Transform(localFg, rightHandMat));
        outState.hasForegripAnchor = true;

        // Wave 3.2: 优先使用实机 1P 骨架实时发布的 IK_Joint_LeftHand (138) 世界护木坐标，
        //           并同步回填每把枪真实的 foregripOffsetLocal 供 VRGamePresenter 投影到 Stage 空间！
        LiveForegripSnapshot liveFg{};
        if (hasSoldier && TryReadLiveForegrip(liveFg) && liveFg.valid && liveFg.soldierPtr == ptrs.soldier) {
            XMFLOAT3 rPos{};
            XMStoreFloat3(&rPos, rightHandMat.r[3]);
            const float dx = liveFg.pos.x - rPos.x;
            const float dy = liveFg.pos.y - rPos.y;
            const float dz = liveFg.pos.z - rPos.z;
            const float dSq = dx * dx + dy * dy + dz * dz;
            if (dSq >= 0.04f * 0.04f && dSq <= 1.10f * 1.10f) {
                outState.foregripAnchorWorld = liveFg.pos;
                if (!input.isTwoHandedGripping) {
                    XMVECTOR det{};
                    const XMMATRIX invRight = XMMatrixInverse(&det, rightHandMat);
                    if (std::fabs(XMVectorGetX(det)) > 1e-4f) {
                        const XMVECTOR fgWorldV = XMVectorSet(liveFg.pos.x, liveFg.pos.y, liveFg.pos.z, 1.0f);
                        XMFLOAT3 locFg{};
                        XMStoreFloat3(&locFg, XMVector4Transform(fgWorldV, invRight));
                        if (std::isfinite(locFg.x) && std::isfinite(locFg.y) && std::isfinite(locFg.z) &&
                            std::fabs(locFg.x) < 0.50f && std::fabs(locFg.y) < 0.50f && std::fabs(locFg.z) < 1.10f)
                        {
                            outState.foregripOffsetLocal = locFg;
                        }
                    }
                } else {
                    outState.foregripOffsetLocal = XMFLOAT3(0.0f, 0.0f, -std::sqrt(dSq));
                }
            }
        }
    }

    XMMATRIX weaponWorldMat = rightHandMat;
    if (input.isTwoHandedGripping && input.isRightHandTracked && input.isLeftHandTracked) {
        if (input.hasPrecomputedTwoHandedMatrix) {
            weaponWorldMat = XMLoadFloat4x4(&input.twoHandedWeaponWorldMatrix);
        } else {
            XMFLOAT3 leftPos{};
            XMStoreFloat3(&leftPos, leftHandMat.r[3]);
            weaponWorldMat = ComputeTwoHandedWeaponMatrix(rightHandMat, leftPos);
        }
    }

    // 5. Wave 5: 原版自然后坐力（彻底移除鬼畜白噪声随机抖动，改由 GunSwayRecoilData 驱动二阶临界阻尼弹簧上跳/微摆/后坐）
    outState.currentDispersionMultiplier = 1.0f;
    outState.appliedJitterPitchRad = 0.0f;
    outState.appliedJitterYawRad = 0.0f;

    if (ptrs.activeWeapon == 0 || ptrs.activeWeapon != g_infantryRecoil.weaponPtr) {
        g_infantryRecoil = InfantryRecoilSpringState{};
        g_infantryRecoil.weaponPtr = ptrs.activeWeapon;
    }

    GunSwayRecoilFullPod activeRecoil{};
    bool hasActiveRecoil = false;
    if (g_extraOverrides.gunSwaySaved && g_extraOverrides.gunSwayPtr == ptrs.gunSwayData) {
        activeRecoil = input.isTwoHandedGripping
            ? g_extraOverrides.origStandZoom.recoil
            : g_extraOverrides.origStandNoZoom.recoil;
        hasActiveRecoil = true;
    } else if (ptrs.gunSwayData) {
        const size_t recOff = input.isTwoHandedGripping
            ? (kOffGunSwayStandZoom + 0x60)
            : kOffGunSwayStandNoZoomRecoil;
        hasActiveRecoil = SafeReadMem(ptrs.gunSwayData + recOff, &activeRecoil, sizeof(activeRecoil));
    }

    const float decFactor = (hasActiveRecoil && std::isfinite(activeRecoil.decreaseFactor) && activeRecoil.decreaseFactor > 0.1f)
        ? activeRecoil.decreaseFactor
        : 6.0f;
    const float recoilOmega = std::clamp(11.0f + decFactor * 0.65f, 13.0f, 19.0f);

    if (outState.firedShotThisTick && outState.isFirearmWeapon) {
        constexpr float kDegToRad = XM_PI / 180.0f;
        ++g_infantryRecoil.shotCounter;
        const bool twoHanded = input.isTwoHandedGripping;

        float kickPitchRad = twoHanded ? 0.011f : 0.018f;
        if (hasActiveRecoil && std::isfinite(activeRecoil.amplitudeIncPerShot) && activeRecoil.amplitudeIncPerShot > 0.02f) {
            const float gripScale = twoHanded ? 1.15f : 1.65f;
            kickPitchRad = std::clamp(activeRecoil.amplitudeIncPerShot * kDegToRad * gripScale, 0.006f, 0.055f);
        }

        float kickYawRad = 0.0f;
        if (hasActiveRecoil &&
            std::isfinite(activeRecoil.horizIncMin) && std::isfinite(activeRecoil.horizIncMax) &&
            (std::fabs(activeRecoil.horizIncMin) > 1e-4f || std::fabs(activeRecoil.horizIncMax) > 1e-4f))
        {
            const float lo = (std::min)(activeRecoil.horizIncMin, activeRecoil.horizIncMax);
            const float hi = (std::max)(activeRecoil.horizIncMin, activeRecoil.horizIncMax);
            // 确定性低差异混合（避免白噪声鬼畜，同时还原 BF1 左右非对称横跳特性）
            uint32_t h = g_infantryRecoil.shotCounter * 0x9E3779B9u;
            h = (h ^ (h >> 16)) * 0x85EBCA6Bu;
            const float u = static_cast<float>((h >> 8) & 0xFFFFu) / 65535.0f;
            const float rawHorizDeg = lo + (hi - lo) * u;
            kickYawRad = std::clamp(rawHorizDeg * kDegToRad * (twoHanded ? 0.85f : 1.25f), -0.025f, 0.025f);
        } else {
            const float altSign = ((g_infantryRecoil.shotCounter & 1u) != 0u) ? 1.0f : -1.0f;
            kickYawRad = altSign * (twoHanded ? 0.0020f : 0.0038f);
        }

        float classKickScale = 1.0f;
        switch (outState.weaponClass) {
        case WeaponHapticClass::Shotgun:   classKickScale = 1.65f; break;
        case WeaponHapticClass::BoltRifle: classKickScale = 1.45f; break;
        case WeaponHapticClass::LMG:       classKickScale = 1.10f; break;
        case WeaponHapticClass::SMG:       classKickScale = 0.85f; break;
        case WeaponHapticClass::Pistol:    classKickScale = 0.80f; break;
        default:                           classKickScale = 1.00f; break;
        }
        const float kickBackM = (twoHanded ? 0.012f : 0.022f) * classKickScale;

        const float maxPitchRad = (hasActiveRecoil && std::isfinite(activeRecoil.amplitudeMax) && activeRecoil.amplitudeMax > 1.0f)
            ? std::clamp(activeRecoil.amplitudeMax * kDegToRad, 0.06f, 0.22f)
            : 0.16f;
        const float maxKickM = twoHanded ? 0.045f : 0.065f;

        g_infantryRecoil.pitchRad       = std::clamp(g_infantryRecoil.pitchRad + 0.35f * kickPitchRad, 0.0f, maxPitchRad);
        g_infantryRecoil.pitchVel      += 1.65f * recoilOmega * kickPitchRad;
        g_infantryRecoil.yawRad         = std::clamp(g_infantryRecoil.yawRad + 0.35f * kickYawRad, -0.10f, 0.10f);
        g_infantryRecoil.yawVel        += 1.65f * recoilOmega * kickYawRad;
        g_infantryRecoil.kickBackMeters = std::clamp(g_infantryRecoil.kickBackMeters + 0.40f * kickBackM, 0.0f, maxKickM);
        g_infantryRecoil.kickBackVel   += 1.50f * recoilOmega * kickBackM;
    }

    StepCriticallyDampedRecoilAxis(g_infantryRecoil.pitchRad, g_infantryRecoil.pitchVel, recoilOmega, dtClamped);
    StepCriticallyDampedRecoilAxis(g_infantryRecoil.yawRad, g_infantryRecoil.yawVel, recoilOmega * 1.10f, dtClamped);
    StepCriticallyDampedRecoilAxis(g_infantryRecoil.kickBackMeters, g_infantryRecoil.kickBackVel, recoilOmega * 1.25f, dtClamped);

    g_infantryRecoil.pitchRad       = std::clamp(g_infantryRecoil.pitchRad, 0.0f, 0.22f);
    g_infantryRecoil.yawRad         = std::clamp(g_infantryRecoil.yawRad, -0.10f, 0.10f);
    g_infantryRecoil.kickBackMeters = std::clamp(g_infantryRecoil.kickBackMeters, 0.0f, 0.065f);

    outState.appliedRecoilPitchRad       = g_infantryRecoil.pitchRad;
    outState.appliedRecoilYawRad         = g_infantryRecoil.yawRad;
    outState.appliedRecoilKickBackMeters = g_infantryRecoil.kickBackMeters;

    if (outState.appliedRecoilPitchRad > 1e-5f ||
        std::fabs(outState.appliedRecoilYawRad) > 1e-5f ||
        outState.appliedRecoilKickBackMeters > 1e-5f)
    {
        const XMVECTOR origPos = weaponWorldMat.r[3];
        XMMATRIX rotOnly = weaponWorldMat;
        rotOnly.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
        // 在 DirectXMath 行向量矩阵 (row2 = +Back = -Forward) 下，+pitchRad 使枪口自然向上抬升
        const XMMATRIX localRecoil = XMMatrixRotationRollPitchYaw(
            outState.appliedRecoilPitchRad,
            outState.appliedRecoilYawRad,
            0.0f);
        weaponWorldMat = localRecoil * rotOnly;
        const XMVECTOR recoilBack = XMVector3Normalize(XMVectorSetW(weaponWorldMat.r[2], 0.0f));
        weaponWorldMat.r[3] = XMVectorSetW(
            XMVectorAdd(origPos, XMVectorScale(recoilBack, outState.appliedRecoilKickBackMeters)),
            1.0f);
    }

    // 提取单位正交基 (Right, Up, Back=-Forward) 与握把位置
    const XMVECTOR wRight   = XMVector3Normalize(XMVectorSetW(weaponWorldMat.r[0], 0.0f));
    const XMVECTOR wUp      = XMVector3Normalize(XMVectorSetW(weaponWorldMat.r[1], 0.0f));
    const XMVECTOR wBack    = XMVector3Normalize(XMVector3Cross(wRight, wUp));
    const XMVECTOR wForward = XMVectorNegate(wBack);
    XMVECTOR gripPos        = XMVectorSetW(weaponWorldMat.r[3], 1.0f);

    XMFLOAT3 gripOriginF{}, muzzleDirF{}, hmdPosF{};
    XMStoreFloat3(&gripOriginF, gripPos);
    XMStoreFloat3(&muzzleDirF, wForward);
    XMStoreFloat3(&hmdPosF, hmdMat.r[3]);

    // 6. 物理射线检测（由仿真线程 TID_Sim 执行以拥有 Havok TLS 与 16B 对齐，无锁读取最新结果）
    // Wave 11: 战壕潜望镜开启时，将 500m 测距/索敌射线起点垂直抬高 +0.38m 至顶部棱镜（保持手持 1P 模型位置不变！）
    const bool liftPeriscopePrism =
        outState.isTrenchPeriscopeOrBinoculars &&
        outState.isElevatedTrenchPeriscope &&
        input.elevatedPeriscopeActive;
    const float prismLiftY = liftPeriscopePrism ? std::clamp(input.elevatedPeriscopeLiftMeters, 0.0f, 0.65f) : 0.0f;
    const XMFLOAT3 rayQueryOriginF(gripOriginF.x, gripOriginF.y + prismLiftY, gripOriginF.z);

    const bool isParabolicThrowable =
        FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            animBaseSet, weaponClassEnum, effectiveAssetName.c_str()) ||
        FrostbiteWeaponBridge::IsParabolicWeaponOrThrowable(
            animBaseSet, weaponClassEnum, swdDamageGiverName.c_str());

    const float baseBarrelLen = (input.barrelLengthMeters > 0.1f) ? input.barrelLengthMeters : 0.65f;
    const float effectiveBarrelLen = isParabolicThrowable
        ? (std::max)(baseBarrelLen, 0.60f)
        : (outState.isOneHandedWeapon ? (std::min)(input.barrelLengthMeters, 0.26f) : baseBarrelLen);

    SimRayResultSnapshot simRay{};
    const bool haveSimRay = TryReadSimRayResult(simRay);

    float rayHitDist = kDefaultReticleDistanceMeters;
    XMFLOAT3 rayHitPt{
        rayQueryOriginF.x + muzzleDirF.x * kDefaultReticleDistanceMeters,
        rayQueryOriginF.y + muzzleDirF.y * kDefaultReticleDistanceMeters,
        rayQueryOriginF.z + muzzleDirF.z * kDefaultReticleDistanceMeters
    };
    bool hasRayHit = false;
    if (haveSimRay && simRay.rayCasterReady && simRay.hasMuzzleHit && input.isRightHandTracked) {
        hasRayHit = true;
        rayHitDist = simRay.muzzleHitDist;
        rayHitPt = simRay.muzzleHitPoint;
    }

    if (hasRayHit) {
        outState.hasReticleHit = true;
        outState.reticleHitDistance = std::clamp(rayHitDist, 0.10f, kMaxReticleRaycastMeters);
        // Wave 5 / 11: 沿本帧实时枪口/潜望棱镜射线投影 3D 准星与测距落点
        outState.reticleWorldPoint = XMFLOAT3(
            rayQueryOriginF.x + muzzleDirF.x * outState.reticleHitDistance,
            rayQueryOriginF.y + muzzleDirF.y * outState.reticleHitDistance,
            rayQueryOriginF.z + muzzleDirF.z * outState.reticleHitDistance);

        const float pushback = outState.isTrenchPeriscopeOrBinoculars
            ? 0.0f
            : ComputeBarrelWallPushback(effectiveBarrelLen, rayHitDist, true, 0.04f);
        outState.barrelWallPushbackMeters = pushback;
        outState.barrelBlockedByWall = (pushback > 0.005f);
        outState.wallBumpHapticTriggered = (outState.barrelBlockedByWall && !m_wasBarrelBlocked);
        m_wasBarrelBlocked = outState.barrelBlockedByWall;
    } else {
        outState.hasReticleHit = false;
        outState.reticleHitDistance = kDefaultReticleDistanceMeters;
        outState.reticleWorldPoint = rayHitPt;
        outState.barrelWallPushbackMeters = 0.0f;
        outState.barrelBlockedByWall = false;
        outState.wallBumpHapticTriggered = false;
        m_wasBarrelBlocked = false;
    }

    // 叠加枪管碰墙弹性后缩位移（沿 +Back = -Forward 后退）
    if (outState.barrelWallPushbackMeters > 0.0f) {
        gripPos = XMVectorAdd(gripPos, XMVectorScale(wBack, outState.barrelWallPushbackMeters));
        weaponWorldMat.r[3] = XMVectorSetW(gripPos, 1.0f);
        XMStoreFloat3(&gripOriginF, gripPos);
    }

    // 计算最终有效枪口起点（若碰墙，严格钳制在墙面之前，杜绝穿墙射击；潜望镜附加顶部棱镜高度偏置）
    const float safeMuzzleAdvance = outState.isTrenchPeriscopeOrBinoculars
        ? 0.18f
        : (outState.barrelBlockedByWall
            ? (std::max)(0.0f, rayHitDist - 0.05f - outState.barrelWallPushbackMeters)
            : effectiveBarrelLen);
    outState.muzzleOriginWorld = XMFLOAT3(
        gripOriginF.x + muzzleDirF.x * safeMuzzleAdvance,
        gripOriginF.y + prismLiftY + muzzleDirF.y * safeMuzzleAdvance,
        gripOriginF.z + muzzleDirF.z * safeMuzzleAdvance);
    outState.muzzleDirectionWorld = muzzleDirF;
    XMStoreFloat4x4(&outState.effectiveWeaponWorldMatrix, weaponWorldMat);

    // 6b. 头部探身入墙射线与头显正下方实时地面高度结果（来自 TID_Sim）
    if (haveSimRay && simRay.rayCasterReady) {
        if (simRay.hasHeadWallHit && simRay.headWallChestToHmd > 0.05f) {
            constexpr float kHeadFadeStartMargin = 0.14f;
            constexpr float kHeadFullBlackMargin = 0.03f;
            const float wallAlpha = ComputeHeadWallFadeAlpha(
                simRay.headWallChestToHmd, simRay.headWallHitDist, true, kHeadFadeStartMargin, kHeadFullBlackMargin);
            outState.headWallFadeAlpha = (std::max)(outState.headWallFadeAlpha, wallAlpha);
        }
        if (simRay.hasGroundHitUnderHmd && std::isfinite(simRay.groundYUnderHmd)) {
            outState.hasGroundHeightUnderHmd = true;
            outState.groundHeightUnderHmd = simRay.groundYUnderHmd;
        }
    }

    // 7. 寒霜底层弹道解耦、禁用开镜 FOV 缩放、剥离头显相机后坐力与 6DoF 武器/左手 IK 写入
    // 7a. 禁用 SoldierAimingSimulationData::UpdateCameraFOV (+0x00A9)
    if (ptrs.aimingSimData) {
        if (!m_savedOverrides.aimingDataPatched || m_savedOverrides.aimingDataPtr != ptrs.aimingSimData) {
            if (m_savedOverrides.aimingDataPatched && IsValidUserPtr(m_savedOverrides.aimingDataPtr)) {
                SafeWriteByte(m_savedOverrides.aimingDataPtr + kOffAimDataUpdateCameraFov, m_savedOverrides.origUpdateCameraFov);
            }
            uint8_t origFovFlag = 1;
            if (SafeReadMem(ptrs.aimingSimData + kOffAimDataUpdateCameraFov, &origFovFlag, 1)) {
                m_savedOverrides.aimingDataPtr = ptrs.aimingSimData;
                m_savedOverrides.origUpdateCameraFov = origFovFlag;
                m_savedOverrides.aimingDataPatched = true;
            }
        }
        SafeWriteByte(ptrs.aimingSimData + kOffAimDataUpdateCameraFov, 0);
    }

    // 7b. Wave 3.2: 剥离强制头显相机后坐力 + 全姿态 (Stand/Crouch/Prone + Dispersion[24]/Recoil[6])
    //     100% 原版 RMB ADS (Zoom) 散布与后坐力接管（纯单手手枪 或 双手握持长枪 = 100% 精准原版右键开镜；长枪单手 = 增大散布+零爬升）
    if (ptrs.gunSwayData) {
        if (!g_extraOverrides.gunSwaySaved || g_extraOverrides.gunSwayPtr != ptrs.gunSwayData) {
            if (g_extraOverrides.gunSwaySaved && IsValidUserPtr(g_extraOverrides.gunSwayPtr)) {
                RestoreExtraGunSwayOverride();
            }
            uint8_t origCamRec = 1;
            GunSwayBaseMoveJumpPod stNoZ{}, stZ{};
            GunSwayBaseMovePod     crNoZ{}, crZ{}, prNoZ{}, prZ{};
            float fsNoZ = 1.0f, fsZ = 1.0f;
            if (SafeReadMem(ptrs.gunSwayData + kOffGunSwayCameraRecoilWhenZoomed, &origCamRec, 1) &&
                SafeReadMem(ptrs.gunSwayData + kOffGunSwayStandNoZoom, &stNoZ, sizeof(stNoZ)) &&
                SafeReadMem(ptrs.gunSwayData + kOffGunSwayStandZoom, &stZ, sizeof(stZ)) &&
                SafeReadMem(ptrs.gunSwayData + kOffGunSwayCrouchNoZoom, &crNoZ, sizeof(crNoZ)) &&
                SafeReadMem(ptrs.gunSwayData + kOffGunSwayCrouchZoom, &crZ, sizeof(crZ)) &&
                SafeReadMem(ptrs.gunSwayData + kOffGunSwayProneNoZoom, &prNoZ, sizeof(prNoZ)) &&
                SafeReadMem(ptrs.gunSwayData + kOffGunSwayProneZoom, &prZ, sizeof(prZ)) &&
                SafeReadMem(ptrs.gunSwayData + kOffGunSwayFirstShotNoZoomDispMult, &fsNoZ, sizeof(fsNoZ)) &&
                SafeReadMem(ptrs.gunSwayData + kOffGunSwayFirstShotZoomDispMult, &fsZ, sizeof(fsZ)))
            {
                g_extraOverrides.gunSwayPtr = ptrs.gunSwayData;
                g_extraOverrides.origCamRecoilWhenZoomed = origCamRec;
                g_extraOverrides.origStandNoZoom = stNoZ;
                g_extraOverrides.origStandZoom = stZ;
                g_extraOverrides.origCrouchNoZoom = crNoZ;
                g_extraOverrides.origCrouchZoom = crZ;
                g_extraOverrides.origProneNoZoom = prNoZ;
                g_extraOverrides.origProneZoom = prZ;
                g_extraOverrides.origFirstShotNoZoomDispMult = fsNoZ;
                g_extraOverrides.origFirstShotZoomDispMult = fsZ;
                g_extraOverrides.hasDispArr = false;
                g_extraOverrides.dispArrPtr = 0;
                g_extraOverrides.hasRecArr = false;
                g_extraOverrides.recArrPtr = 0;
                g_extraOverrides.lastSwayMode = 0;

                uintptr_t dArr = 0;
                uint32_t dCnt = 0;
                if (SafeReadMem(ptrs.gunSwayData + kOffGunSwayDispersionArr, &dArr, sizeof(dArr)) &&
                    IsSafeHeapWriteTarget(dArr, sizeof(g_extraOverrides.origDispArr)) &&
                    SafeReadMem(dArr - 4, &dCnt, sizeof(dCnt)) && dCnt == 24u &&
                    SafeReadMem(dArr, g_extraOverrides.origDispArr, sizeof(g_extraOverrides.origDispArr)))
                {
                    g_extraOverrides.dispArrPtr = dArr;
                    g_extraOverrides.hasDispArr = true;
                }

                uintptr_t rArr = 0;
                uint32_t rCnt = 0;
                if (SafeReadMem(ptrs.gunSwayData + kOffGunSwayRecoilArr, &rArr, sizeof(rArr)) &&
                    IsSafeHeapWriteTarget(rArr, sizeof(g_extraOverrides.origRecArr)) &&
                    SafeReadMem(rArr - 4, &rCnt, sizeof(rCnt)) && rCnt == 6u &&
                    SafeReadMem(rArr, g_extraOverrides.origRecArr, sizeof(g_extraOverrides.origRecArr)))
                {
                    g_extraOverrides.recArrPtr = rArr;
                    g_extraOverrides.hasRecArr = true;
                }

                g_extraOverrides.gunSwaySaved = true;
            }
        }

        SafeWriteByte(ptrs.gunSwayData + kOffGunSwayCameraRecoilWhenZoomed, 0);

        if (g_extraOverrides.gunSwaySaved && g_extraOverrides.gunSwayPtr == ptrs.gunSwayData) {
            // Wave 5 / 11: 双手握持或高倍光学狙击镜开镜 -> 原版 RMB ADS (Zoom) 精准散布与后坐力；单手腰射 -> 原版 NoZoom 散布与后坐力！
            const bool useVanillaZoomAds =
                input.isTwoHandedGripping ||
                (outState.hasMagnifiedRifleScope && input.infantryOpticalScopeActive);
            const int desiredMode = useVanillaZoomAds ? 1 : 2;
            if (g_extraOverrides.lastSwayMode != desiredMode) {
                if (useVanillaZoomAds) {
                    // 100% 原版 RMB ADS (Zoom) 散布与后坐力复制到 Stand/Crouch/Prone NoZoom + Dispersion[24] + Recoil[6]！
                    SafeWriteMem(ptrs.gunSwayData + kOffGunSwayStandNoZoom,
                                 &g_extraOverrides.origStandZoom, sizeof(GunSwayBaseMoveJumpPod));
                    SafeWriteMem(ptrs.gunSwayData + kOffGunSwayCrouchNoZoom,
                                 &g_extraOverrides.origCrouchZoom, sizeof(GunSwayBaseMovePod));
                    SafeWriteMem(ptrs.gunSwayData + kOffGunSwayProneNoZoom,
                                 &g_extraOverrides.origProneZoom, sizeof(GunSwayBaseMovePod));
                    SafeWriteFloat(ptrs.gunSwayData + kOffGunSwayFirstShotNoZoomDispMult,
                                   g_extraOverrides.origFirstShotZoomDispMult);

                    if (g_extraOverrides.hasDispArr) {
                        GunSwayDispersionFullPod adsDisp[24]{};
                        std::memcpy(adsDisp, g_extraOverrides.origDispArr, sizeof(adsDisp));
                        // Stand [0..3] <- Zoom [4..7], Crouch [8..11] <- Zoom [12..15], Prone [16..19] <- Zoom [20..23]
                        for (int k = 0; k < 4; ++k) {
                            adsDisp[0 + k]  = g_extraOverrides.origDispArr[4 + k];
                            adsDisp[8 + k]  = g_extraOverrides.origDispArr[12 + k];
                            adsDisp[16 + k] = g_extraOverrides.origDispArr[20 + k];
                        }
                        SafeWriteMem(g_extraOverrides.dispArrPtr, adsDisp, sizeof(adsDisp));
                    }
                    if (g_extraOverrides.hasRecArr) {
                        GunSwayRecoilFullPod adsRec[6]{};
                        std::memcpy(adsRec, g_extraOverrides.origRecArr, sizeof(adsRec));
                        // Stand [0] <- Zoom [1], Crouch [2] <- Zoom [3], Prone [4] <- Zoom [5]
                        adsRec[0] = g_extraOverrides.origRecArr[1];
                        adsRec[2] = g_extraOverrides.origRecArr[3];
                        adsRec[4] = g_extraOverrides.origRecArr[5];
                        SafeWriteMem(g_extraOverrides.recArrPtr, adsRec, sizeof(adsRec));
                    }
                } else {
                    // 单手握持：原封不动还原原版 NoZoom 散布与后坐力（不再抹零 amplitudeIncPerShot，不再额外叠加 2.25x 惩罚！）
                    SafeWriteMem(ptrs.gunSwayData + kOffGunSwayStandNoZoom,
                                 &g_extraOverrides.origStandNoZoom, sizeof(GunSwayBaseMoveJumpPod));
                    SafeWriteMem(ptrs.gunSwayData + kOffGunSwayCrouchNoZoom,
                                 &g_extraOverrides.origCrouchNoZoom, sizeof(GunSwayBaseMovePod));
                    SafeWriteMem(ptrs.gunSwayData + kOffGunSwayProneNoZoom,
                                 &g_extraOverrides.origProneNoZoom, sizeof(GunSwayBaseMovePod));
                    SafeWriteFloat(ptrs.gunSwayData + kOffGunSwayFirstShotNoZoomDispMult,
                                   g_extraOverrides.origFirstShotNoZoomDispMult);

                    if (g_extraOverrides.hasDispArr) {
                        SafeWriteMem(g_extraOverrides.dispArrPtr,
                                     g_extraOverrides.origDispArr, sizeof(g_extraOverrides.origDispArr));
                    }
                    if (g_extraOverrides.hasRecArr) {
                        SafeWriteMem(g_extraOverrides.recArrPtr,
                                     g_extraOverrides.origRecArr, sizeof(g_extraOverrides.origRecArr));
                    }
                }
                g_extraOverrides.lastSwayMode = desiredMode;
                g_extraOverrides.lastPenaltyMult = 1.0f;
            }
        }
    }

    // 7c/7d. 先保存原版 SoldierEntityData 与 ShotConfigData 快照，再统一按抛物线/直射策略写入：
    //   - 常规枪械 (BulletEntity)：AimFollowEyeTransform=0, ForceSpawnToCamera=0, SpawnVisualAtWeaponBone=1 + 客户端 m_shootSpace 直出；
    //   - 抛物线武器与胸口快捷投雷 (GhostedProjectileEntityData / ServerGrenadeEntity)：恢复原版 ForceSpawnToCamera=1 与 AimFollowEyeTransform=1，
    //     令同进程本地 Server 按同步后的右手武器偏航+俯仰（或胸口快捷雷 HMD 视线）权威发射原版抛物线，杜绝服务端回退至 3P 动画骨骼及高仰角撞胶囊体砸地！
    if (ptrs.soldierData) {
        if (!m_savedOverrides.soldierDataPatched || m_savedOverrides.soldierEntityDataPtr != ptrs.soldierData) {
            uint8_t origAimFollow = 1;
            if (SafeReadMem(ptrs.soldierData + kOffSoldierDataAimFollowEye, &origAimFollow, 1)) {
                m_savedOverrides.soldierEntityDataPtr = ptrs.soldierData;
                m_savedOverrides.origAimFollowEye = origAimFollow;
                m_savedOverrides.soldierDataPatched = true;
            }
        }
    }

    if (ptrs.firingFuncData) {
        if (!m_savedOverrides.firingDataPatched || m_savedOverrides.firingFuncDataPtr != ptrs.firingFuncData) {
            if (m_savedOverrides.firingDataPatched && IsValidUserPtr(m_savedOverrides.firingFuncDataPtr)) {
                SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotForceSpawnToCam, m_savedOverrides.origForceSpawnToCamera);
                SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotActiveForceSpawnToCam, m_savedOverrides.origActiveForceSpawnToCamera);
                SafeWriteByte(m_savedOverrides.firingFuncDataPtr + kOffFfdShotSpawnVisualAtBone, m_savedOverrides.origSpawnVisualAtBone);
                SafeWriteMem(m_savedOverrides.firingFuncDataPtr + kOffFfdShotInitialPosition, &m_savedOverrides.origInitialPosition, sizeof(XMFLOAT4));
                SafeWriteMem(m_savedOverrides.firingFuncDataPtr + kOffFfdShotInitialDirection, &m_savedOverrides.origInitialDirection, sizeof(XMFLOAT4));
            }
            uint8_t origForce = 1, origActiveForce = 1, origSpawnAtBone = 0;
            XMFLOAT4 origPos{}, origDir{};
            if (SafeReadMem(ptrs.firingFuncData + kOffFfdShotForceSpawnToCam, &origForce, 1) &&
                SafeReadMem(ptrs.firingFuncData + kOffFfdShotActiveForceSpawnToCam, &origActiveForce, 1) &&
                SafeReadMem(ptrs.firingFuncData + kOffFfdShotSpawnVisualAtBone, &origSpawnAtBone, 1) &&
                SafeReadMem(ptrs.firingFuncData + kOffFfdShotInitialPosition, &origPos, sizeof(origPos)) &&
                SafeReadMem(ptrs.firingFuncData + kOffFfdShotInitialDirection, &origDir, sizeof(origDir)))
            {
                m_savedOverrides.firingFuncDataPtr = ptrs.firingFuncData;
                m_savedOverrides.origForceSpawnToCamera = origForce;
                m_savedOverrides.origActiveForceSpawnToCamera = origActiveForce;
                m_savedOverrides.origSpawnVisualAtBone = origSpawnAtBone;
                m_savedOverrides.origInitialPosition = origPos;
                m_savedOverrides.origInitialDirection = origDir;
                m_savedOverrides.firingDataPatched = true;
            }
        }
    }

    uint8_t desiredForceCam = 0u, desiredActiveForceCam = 0u, desiredSpawnBone = 1u;
    bool policyUseHmdAim = false, syncAimYawToWeapon = false, policyRestoreAimFollowEye = false;
    FrostbiteWeaponBridge::ResolveInfantryShotConfigPolicy(
        grenadeHmdAimActive,
        isParabolicThrowable,
        m_savedOverrides.origSpawnVisualAtBone,
        desiredForceCam,
        desiredActiveForceCam,
        desiredSpawnBone,
        policyUseHmdAim,
        syncAimYawToWeapon,
        &policyRestoreAimFollowEye,
        m_savedOverrides.origForceSpawnToCamera,
        m_savedOverrides.origActiveForceSpawnToCamera);
    (void)policyUseHmdAim;

    if (ptrs.soldierData) {
        const uint8_t desiredAimFollowEye = policyRestoreAimFollowEye
            ? ((m_savedOverrides.origAimFollowEye != 0u) ? m_savedOverrides.origAimFollowEye : 1u)
            : 0u;
        SafeWriteByte(ptrs.soldierData + kOffSoldierDataAimFollowEye, desiredAimFollowEye);
    }
    if (ptrs.firingFuncData) {
        SafeWriteByte(ptrs.firingFuncData + kOffFfdShotForceSpawnToCam, desiredForceCam);
        SafeWriteByte(ptrs.firingFuncData + kOffFfdShotActiveForceSpawnToCam, desiredActiveForceCam);
        SafeWriteByte(ptrs.firingFuncData + kOffFfdShotSpawnVisualAtBone, desiredSpawnBone);
    }

    // 7e. 挂载堆实例影子虚表 (Bug B: swc::vt[44] 精确仿真帧接管 + Bug C: sol::vt[119] 解除 45° 1P FOV 覆盖)
    //     绑定 1P 骨架，对齐拾取交互锥角 (Wave 5.2)，更新换弹平滑淡入淡出系数 (~0.12s)，发布无锁 6DoF 快照！
    if (hasSoldier && ptrs.soldier != 0) {
        EnsurePickupInteractionDataPatched(ptrs.soldier, g_cachedImgBase);
        EnsureSoldierFovShadowVTable(g_cachedImgBase, ptrs.soldier);
        g_vr1pFovOverrideActive.store(true, std::memory_order_release);
        if (ptrs.weaponsComp != 0) {
            EnsureSwcUpdateShadowVTable(g_cachedImgBase, ptrs.weaponsComp);
        }
        EnsureLive1pSkeletonBound(ptrs, hmdPosF, input.fgOriginWorld, input.hasFgOriginWorld, input.frameTickCounter);
        if (ptrs.ant1Entity != 0) {
            EnsureAnt1Sub50ShadowVTable(g_cachedImgBase, ptrs.ant1Entity);
        }
    } else {
        UninstallAllShadowVTables();
    }

    // 7e-0. Wave 2.3: 在首次写入任何瞄准角前，对新的 aimingSimPtr 执行无损自动校准 (4种偏航公式 + m_fpsAimer 子指针扫描)
    if (hasSoldier && ptrs.aimingSim) {
        CalibrateAimingSimAndFpsAimer(
            ptrs.aimingSim,
            g_cachedImgBase,
            camDetails.activeCameraPtr,
            effectiveIncomingCamMat,
            hasEffectiveIncomingCam);
    }

    // 换弹/切枪/拉栓与 VR 6DoF+双骨 IK 之间 ~0.12s 平滑过渡，防止手臂瞬移弹跳
    const float targetIkAlpha = (!outState.isReloadingOrForcedAnim && input.isRightHandTracked) ? 1.0f : 0.0f;
    const float maxStep = dtClamped / 0.12f;
    if (targetIkAlpha > g_ikCrossfadeAlpha) {
        g_ikCrossfadeAlpha = (std::min)(targetIkAlpha, g_ikCrossfadeAlpha + maxStep);
    } else {
        g_ikCrossfadeAlpha = (std::max)(targetIkAlpha, g_ikCrossfadeAlpha - maxStep);
    }

    const float hmdHorizYawRad = ComputeFrostbiteHorizontalYawFromHmd(input.hmdWorldMatrix);
    const XMFLOAT4X4 fbWeaponMat = ConvertOpenXrToFrostbiteWeaponMatrix(outState.effectiveWeaponWorldMatrix);
    // Wave 11.3: U_TrPeriscope / 望远镜的 Wep_Root(+Z) 原生指向目镜（与枪械 +Z=枪口 相差 180°），
    //   仅翻转 1P 视觉与骨骼矩阵 fbVisualWeaponMat 绕局部 +Y 旋转 180°（纠正手腕外翻 180° 与目镜/物镜前后倒置），
    //   同时保持 fbMuzzleMat / m_shootSpace 前向不变以确保索敌射线与光学相机朝正前方观察！
    const XMFLOAT4X4 fbVisualWeaponMat = outState.isTrenchPeriscopeOrBinoculars
        ? FlipFrostbiteWeaponMatrixYaw180(fbWeaponMat)
        : fbWeaponMat;
    XMFLOAT4X4 fbMuzzleMat = fbWeaponMat;
    fbMuzzleMat._41 = outState.muzzleOriginWorld.x;
    fbMuzzleMat._42 = outState.muzzleOriginWorld.y;
    fbMuzzleMat._43 = outState.muzzleOriginWorld.z;

    // Wave 5: 胸口快捷投雷 / 手持手雷窗口内，将发射射线/发射矩阵/AimingSimulation 俯仰严格对齐 HMD 视线中心！
    // Wave 5.2: 0.00s 地面拾取预对准 (worldPickupPreAlignHand != 0 || worldPickupHoldActive) 且未开火期间：
    //           同时对齐 AimingSimulation 偏航与俯仰（低头注视提示 hmdFwd.y < -0.15 时优先对齐 HMD 视线；
    //           平视且伸手指向地面 handFwd.y < hmdFwd.y - 0.10 时对齐发起拾取的手部指向），不动 1P 枪械骨骼也不开 ForceSpawnToCamera！
    XMFLOAT3 simMuzzleDirF    = muzzleDirF;
    XMFLOAT3 simMuzzleOriginF = outState.muzzleOriginWorld;
    XMFLOAT4X4 simFbMuzzleMat = fbMuzzleMat;
    float simAimHorizYawRad =
        ((outState.isTrenchPeriscopeOrBinoculars && input.infantryOpticalScopeActive) ||
         (syncAimYawToWeapon && input.isRightHandTracked))
            ? ComputeFrostbiteHorizontalYawFromHmd(outState.effectiveWeaponWorldMatrix)
            : hmdHorizYawRad;
    float simAimPitchDirY     = muzzleDirF.y;
    const bool pickupPreAlignActive =
        !grenadeHmdAimActive &&
        !input.isFiring &&
        (input.worldPickupPreAlignHand != 0u || input.worldPickupHoldActive);
    if (grenadeHmdAimActive || pickupPreAlignActive) {
        auto extractNormFwd = [](const XMFLOAT4X4& m) noexcept -> XMFLOAT3 {
            XMFLOAT3 f(-m._31, -m._32, -m._33);
            const float len = std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z);
            if (std::isfinite(len) && len > 1e-4f) {
                return XMFLOAT3(f.x / len, f.y / len, f.z / len);
            }
            return XMFLOAT3(0.0f, 0.0f, -1.0f);
        };

        const XMFLOAT3 hmdFwd = extractNormFwd(input.hmdWorldMatrix);
        if (grenadeHmdAimActive) {
            simAimHorizYawRad = hmdHorizYawRad;
            simAimPitchDirY   = hmdFwd.y;
            simMuzzleDirF     = hmdFwd;
            simMuzzleOriginF  = XMFLOAT3(
                hmdPosF.x + hmdFwd.x * 0.25f,
                hmdPosF.y + hmdFwd.y * 0.25f,
                hmdPosF.z + hmdFwd.z * 0.25f);
            simFbMuzzleMat = ConvertOpenXrToFrostbiteWeaponMatrix(input.hmdWorldMatrix);
            simFbMuzzleMat._41 = simMuzzleOriginF.x;
            simFbMuzzleMat._42 = simMuzzleOriginF.y;
            simFbMuzzleMat._43 = simMuzzleOriginF.z;
        } else {
            // 默认优先 HMD 视线（低头看屏幕提示 hmdFwd.y < -0.15 时 100% 命中注视武器）
            simAimHorizYawRad = hmdHorizYawRad;
            simAimPitchDirY   = hmdFwd.y;
            if (hmdFwd.y >= -0.15f) {
                const bool preferLeft = (input.worldPickupPreAlignHand == 2u) && input.isLeftHandTracked;
                const bool useRight   = (!preferLeft) && input.isRightHandTracked;
                if (preferLeft || useRight) {
                    const XMFLOAT4X4& handMat = preferLeft ? input.leftHandWorldMatrix : input.rightHandWorldMatrix;
                    const XMFLOAT3 handFwd = extractNormFwd(handMat);
                    if (handFwd.y < hmdFwd.y - 0.10f) {
                        simAimHorizYawRad = ComputeFrostbiteHorizontalYawFromHmd(handMat);
                        simAimPitchDirY   = handFwd.y;
                    }
                }
            }
        }
    }

    const bool infantryImouseServoActive =
        g_imouseShadowInstalled.load(std::memory_order_acquire) &&
        (g_mountedMouseHookTicks.load(std::memory_order_relaxed) > 0);

    if (hasSoldier && outState.isAlive && !outState.inCavalryRider && ptrs.aimingSim) {
        const float servoPitchDirY =
            (grenadeHmdAimActive || pickupPreAlignActive || isParabolicThrowable ||
             (outState.isTrenchPeriscopeOrBinoculars && input.infantryOpticalScopeActive))
                ? simAimPitchDirY
                : std::clamp(-input.hmdWorldMatrix._32, -0.985f, 0.985f);
        SimInfantryAimServoSnapshot infAimSnap{};
        infAimSnap.active         = true;
        infAimSnap.soldierPtr     = ptrs.soldier;
        infAimSnap.aimingSimPtr   = ptrs.aimingSim;
        infAimSnap.targetYawRad   = simAimHorizYawRad;
        infAimSnap.targetPitchRad = std::asin(std::clamp(servoPitchDirY, -0.985f, 0.985f));
        PublishSimInfantryAimServo(infAimSnap);
    } else {
        ClearSimInfantryAimServo();
    }

    if (!infantryImouseServoActive && hasSoldier && outState.isAlive && ptrs.aimingSim) {
        const float expectedCamPitchDirY = (input.isRightHandTracked || grenadeHmdAimActive || pickupPreAlignActive)
            ? simAimPitchDirY
            : std::clamp(-input.hmdWorldMatrix._32, -0.985f, 0.985f);
        VerifyAndAutoCorrectAimPitchPolarity(
            ptrs.aimingSim,
            expectedCamPitchDirY,
            effectiveIncomingCamMat,
            hasEffectiveIncomingCam,
            outState.isReloadingOrForcedAnim);
    }

    SimWeaponPoseSnapshot snap{};
    if (hasSoldier && ptrs.weaponsComp != 0) {
        snap.vr1pActive              = true;
        snap.poseValid               = input.isRightHandTracked || grenadeHmdAimActive;
        snap.isReloading             = outState.isReloadingOrForcedAnim;
        snap.hide1pTorsoMesh         = input.hide1pTorsoMesh;
        snap.enable1pArmIk           = input.enable1pArmIk;
        snap.isTwoHandedGripping              = input.isTwoHandedGripping;
        snap.isLeftHandTracked                = input.isLeftHandTracked;
        snap.isTrenchPeriscopeOrBinoculars    = outState.isTrenchPeriscopeOrBinoculars;
        snap.bypassClientExternalAimDir       = (desiredForceCam != 0u) || isParabolicThrowable || grenadeHmdAimActive;
        snap.useImouseNativeAim               = infantryImouseServoActive;
        snap.ikCrossfadeAlpha                 = g_ikCrossfadeAlpha;
        snap.clientGameContext       = ptrs.clientGameContext;
        snap.soldierPtr              = ptrs.soldier;
        snap.swcPtr                  = ptrs.weaponsComp;
        snap.swcdPtr                 = ptrs.weaponsCompData;
        snap.activeWeaponPtr         = ptrs.activeWeapon;
        snap.clientWeaponPtr         = ptrs.clientWeapon;
        snap.soldierClientWeaponPtr  = ptrs.soldierClientWeapon;
        snap.ant1EntityPtr           = ptrs.ant1Entity;
        snap.ant1AnchorObj           = ptrs.ant1AnchorObj;
        snap.ragdollCompPtr          = ptrs.ragdollComp;
        snap.aimingSimPtr            = ptrs.aimingSim;
        snap.hmdWorldMat             = input.hmdWorldMatrix;
        snap.effectiveWeaponWorldMat = outState.effectiveWeaponWorldMatrix;
        snap.leftHandWorldMat        = input.leftHandWorldMatrix;
        snap.fbWeaponMat             = fbVisualWeaponMat;
        snap.fbMuzzleMat             = simFbMuzzleMat;
        snap.hmdPosF                 = hmdPosF;
        snap.gripOriginF             = XMFLOAT3(gripOriginF.x, gripOriginF.y + prismLiftY, gripOriginF.z);
        snap.muzzleDirF              = simMuzzleDirF;
        snap.muzzleOriginF           = simMuzzleOriginF;
        snap.foregripAnchorF         = outState.foregripAnchorWorld;
        snap.soldierBasePosF         = input.soldierBaseWorldPos;
        snap.fgOriginF               = input.fgOriginWorld;
        snap.hasFgOrigin             = input.hasFgOriginWorld;
        snap.localEyeHeightMeters    = outState.localEyeHeightMeters;
        snap.hmdFwdY                 = std::clamp(-input.hmdWorldMatrix._32, -0.985f, 0.985f);
        snap.muzzleDirY              = simAimPitchDirY;
        snap.hmdHorizYawRad          = simAimHorizYawRad;
        snap.frameTickCounter        = input.frameTickCounter;
        PublishSimWeaponPose(snap);
    } else {
        ClearSimWeaponPose();
    }

    // 同步于 PrepareViews 刷新堆上热矩阵（Wave 3 Branch 2/4: 换弹期间仍保持 6DoF 武器跟随右手；SWCD .ebx 仅在仿真线程 vt[44] 内临时改写并即刻还原！）
    if (input.isRightHandTracked || grenadeHmdAimActive) {
        // 1) ClientSoldierWeaponsComponent::m_weaponTransform (+0x00F0, 活体实锤 dist=0.28m 1P 武器世界矩阵)
        if (input.isRightHandTracked && ptrs.weaponsComp) {
            XMFLOAT4X4 curWp{};
            if (SafeReadMem(ptrs.weaponsComp + kOffWeaponTransformInSwc, &curWp, sizeof(curWp)) &&
                IsOrthonormalLinearTransformNear(curWp, hmdPosF, 4.0f))
            {
                WriteLinearTransformSafe(ptrs.weaponsComp + kOffWeaponTransformInSwc, fbVisualWeaponMat);
            }
        }

        // 2) ClientWeapon::m_shootSpace (+0x0040, 活体实锤弹丸发射矩阵，同步写 csw+0x4A30 与 soldier+0x488；抛物线 ForceSpawnToCamera=1 时跳过以与服务端保持 100% 同源)
        if (!snap.bypassClientExternalAimDir) {
            auto writeShootSpace = [&](uintptr_t cwPtr) {
                if (!cwPtr) return;
                XMFLOAT4X4 curShoot{};
                if (SafeReadMem(cwPtr + kOffShootSpaceInClientWeapon, &curShoot, sizeof(curShoot)) &&
                    IsOrthonormalLinearTransformNear(curShoot, hmdPosF, 4.0f))
                {
                    WriteLinearTransformSafe(cwPtr + kOffShootSpaceInClientWeapon, simFbMuzzleMat);
                }
            };
            writeShootSpace(ptrs.clientWeapon);
            if (ptrs.soldierClientWeapon && ptrs.soldierClientWeapon != ptrs.clientWeapon) {
                writeShootSpace(ptrs.soldierClientWeapon);
            }
        }

        // 3) 1P ClientAntAnimatableEntity 武器骨骼锚点 (ant1+0x1A0 -> +0x0B0，实机验证同为寒霜武器基 +Z=Fwd / +X=Left)
        if (input.isRightHandTracked && ptrs.ant1AnchorObj) {
            XMFLOAT4X4 curAnc{};
            if (SafeReadMem(ptrs.ant1AnchorObj + 0x0B0, &curAnc, sizeof(curAnc)) &&
                IsOrthonormalLinearTransformNear(curAnc, hmdPosF, 4.0f))
            {
                WriteLinearTransformSafe(ptrs.ant1AnchorObj + 0x0B0, fbVisualWeaponMat);
            }
        }
    }

    // 4) Wave 17: 仅当 IMouse 原生伺服尚未激活时才回退直接写 aimSim；一旦 IMouse::vt[3] 已活跃接管，
    //    绝不再绕过 EntryInputState 直接改写 ClientSoldierAimingSimulation！
    if (!infantryImouseServoActive && ptrs.aimingSim && g_swcActiveInstanceTicks.load(std::memory_order_relaxed) == 0) {
        const float fallbackPitchDirY = (input.isRightHandTracked || grenadeHmdAimActive)
            ? simAimPitchDirY
            : std::clamp(-input.hmdWorldMatrix._32, -0.985f, 0.985f);
        SyncSoldierAimYawAndPitch(ptrs.aimingSim, g_cachedImgBase, simAimHorizYawRad, fallbackPitchDirY);
    }

    // 7e-2. Wave 2: PrepareViews 渲染提交前最终覆写 Post-Ant 1P 骨架（躯干隐藏 + 6DoF 武器子树 + 双骨手臂 IK）
    if (snap.vr1pActive) {
        ApplyPostAnt1pSkeletonOverride(snap, false);
    }

    // 7f. Wave 14 (Bug 3): 严禁向多核共享 .ebx IKComponentData (ptrs.ikLeftHandData) 写入本地左手世界坐标（避免把 63 名 AI 的左手拉向本地玩家）；
    //     1P 双骨手臂与左手握持 IK 已由每实例独享的 Post-Ant 159 骨骼 m_50/m_48 覆写 (7e-2) 100% 驱动！

    // 7g. 汇总 Wave 2 子系统状态、骨骼遥测与进入 3D 战场 3 秒后的结构化自检报告
    outState.torsoHiddenActive        = g_torsoHiddenActive.load(std::memory_order_relaxed);
    outState.armIkActive              = g_armIkActive.load(std::memory_order_relaxed);
    outState.weaponBoneOverrideActive = g_weaponBoneOverrideActive.load(std::memory_order_relaxed);
    outState.nativeBorderInputActive  = IsNativeInputHookActive();
    outState.rayCasterActive          = g_rayCaster.verified;
    outState.ikCrossfadeAlpha         = g_ikCrossfadeAlpha;
    outState.nativeInputTicks         = g_nativeInputTicks.load(std::memory_order_relaxed);
    outState.nativePulseCount         = g_nativePulseCount.load(std::memory_order_relaxed);
    outState.inProcessKeyboardActive  = IsInProcessKeyboardActive();
    outState.inProcessKeyboardTicks   = g_ikbHookTicks.load(std::memory_order_relaxed);
    outState.skeletonHookTicks        = g_skeletonHookTicks.load(std::memory_order_relaxed);
    outState.solFovHookHits           = g_solFovHookHits.load(std::memory_order_relaxed);
    outState.swcHookTicks             = g_swcHookTicks.load(std::memory_order_relaxed);
    outState.ant1Sub50HookHits        = g_ant1Sub50HookHits.load(std::memory_order_relaxed);
    outState.skin48WriteTicks         = g_skin48WriteTicks.load(std::memory_order_relaxed);
    TryReadBoneTelemetry(outState.boneTelemetry);

    if (hasSoldier && !g_selfTestLoggedThisEntry) {
        g_3dGameplaySeconds += dtClamped;
        if (g_3dGameplaySeconds >= 3.0f) {
            g_selfTestLoggedThisEntry = true;
            LogStructuredSelfTestReport(outState, ptrs);
        }
    }

    // 8. 发布线程安全快照给 TID_Dx (VRHudOverlay / VRGamePresenter / VRTelemetryServer)
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_lastState = outState;
    }
}

bool FrostbiteWeaponBridge::CaptureReadOnlyDiagnostics(WeaponBridgeDiagnostics& outDiag) {
    outDiag = WeaponBridgeDiagnostics{};
    EnsureImageBoundsCached();
    ClassifyActiveCamera(&outDiag.camera);

    outDiag.uiSettingsPtr = FrostbiteTypeProbe::GetVerifiedUISettings();
    if (outDiag.uiSettingsPtr) {
        SafeReadMem(outDiag.uiSettingsPtr + kOffUISettingsDrawEnable, &outDiag.uiDrawEnableByte, 1);
    }

    LiveSoldierPointers ptrs{};
    if (!ResolveLiveSoldierAndWeapon(g_cachedImgBase, 0, ptrs)) {
        return false;
    }

    outDiag.clientGameContextPtr = ptrs.clientGameContext;
    outDiag.clientPlayerManagerPtr = ptrs.clientPlayerManager;
    outDiag.localPlayerPtr = ptrs.localPlayer;
    outDiag.localSoldierPtr = ptrs.soldier;
    outDiag.healthComponentPtr = ptrs.healthComp;
    outDiag.weaponsComponentPtr = ptrs.weaponsComp;
    outDiag.activeWeaponPtr = ptrs.activeWeapon;
    outDiag.weaponFiringPtr = ptrs.weaponFiring;
    outDiag.weaponFiringDataPtr = ptrs.weaponFiringData;
    outDiag.firingFunctionDataPtr = ptrs.firingFuncData;
    outDiag.soldierWeaponDataPtr = ptrs.soldierWeaponData;
    outDiag.aimingSimulationPtr = ptrs.aimingSim;
    outDiag.aimingSimulationDataPtr = ptrs.aimingSimData;
    outDiag.ikComponentPtr = ptrs.ikLeftHandComp;
    outDiag.physicsRayCasterPtr = g_rayCaster.verified ? g_rayCaster.rayCasterPtr : 0;

    if (ptrs.healthComp) {
        SafeReadMem(ptrs.healthComp + kOffHealthCurInHealthComp, &outDiag.health, sizeof(outDiag.health));
        SafeReadMem(ptrs.healthComp + kOffHealthMaxInHealthComp, &outDiag.maxHealth, sizeof(outDiag.maxHealth));
    }
    if (ptrs.weaponFiring) {
        SafeReadMem(ptrs.weaponFiring + kOffAmmoLoadedInWeaponFiring, &outDiag.ammoInMag, sizeof(outDiag.ammoInMag));
        SafeReadMem(ptrs.weaponFiring + kOffAmmoReserveInWeaponFiring, &outDiag.ammoReserve, sizeof(outDiag.ammoReserve));
    }
    if (ptrs.soldierWeaponData) {
        uint8_t oh = 0;
        int32_t animBase = -1;
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdIsOneHanded, &oh, 1);
        SafeReadMem(ptrs.soldierWeaponData + kOffSwdAnimBaseSet, &animBase, sizeof(animBase));
        outDiag.isOneHanded = IsPureOneHandedWeapon(oh != 0, animBase);
    }
    return true;
}

std::string FrostbiteWeaponBridge::Capture1pDeepDumpJson() {
    EnsureImageBoundsCached();
    const uintptr_t imgBase = g_cachedImgBase;

    Live1pSkeletonBinding bindCopy{};
    {
        std::lock_guard<std::mutex> lock(g_skelMutex);
        bindCopy = g_skelBinding;
    }

    SimWeaponPoseSnapshot snap{};
    const bool hasSnap = TryReadSimWeaponPose(snap);

    auto hexStr = [](uintptr_t v) -> std::string {
        std::ostringstream o;
        o << "\"0x" << std::hex << std::uppercase << v << "\"";
        return o.str();
    };
    auto safeF = [](float v) -> float {
        return std::isfinite(v) ? v : 0.0f;
    };
    auto escJson = [](const std::string& s) -> std::string {
        std::string out;
        out.reserve(s.size() + 4);
        for (char c : s) {
            if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
            else if (static_cast<unsigned char>(c) >= 32 && static_cast<unsigned char>(c) < 127) { out.push_back(c); }
        }
        return out;
    };

    std::ostringstream js;
    js << std::fixed << std::setprecision(4);
    js << "{";
    js << "\"soldier\":" << hexStr(bindCopy.soldierPtr)
       << ",\"ant1\":" << hexStr(bindCopy.ant1EntityPtr)
       << ",\"ant1_180\":" << hexStr(bindCopy.ant1Sub180Ptr)
       << ",\"ant1_1A0\":" << hexStr(bindCopy.ant1AnchorPtr)
       << ",\"bodyComp\":" << hexStr(bindCopy.soldierBodyPtr)
       << ",\"activeWeapon\":" << hexStr(bindCopy.activeWeaponPtr)
       << ",\"weaponAnt\":" << hexStr(bindCopy.weaponAntPtr)
       << ",\"ragdollComp\":" << hexStr(bindCopy.ragdollCompPtr);

    js << ",\"hasFgOrigin\":" << (hasSnap && snap.hasFgOrigin ? "true" : "false")
       << ",\"fgOrigin\":[" << safeF(snap.fgOriginF.x) << "," << safeF(snap.fgOriginF.y) << "," << safeF(snap.fgOriginF.z) << "]"
       << ",\"hmdPos\":[" << safeF(snap.hmdPosF.x) << "," << safeF(snap.hmdPosF.y) << "," << safeF(snap.hmdPosF.z) << "]";

    js << ",\"skeletonAsset\":" << hexStr(bindCopy.skeletonAssetPtr)
       << ",\"weaponSkeletonAsset\":" << hexStr(bindCopy.weaponSkeletonAssetPtr)
       << ",\"boneCount\":" << bindCopy.boneCount
       << ",\"is1p159Skeleton\":" << (bindCopy.is1p159Skeleton ? "true" : "false")
       << ",\"cq32Active\":" << (bindCopy.cq32Active ? "true" : "false")
       << ",\"originChunk\":[" << safeF(bindCopy.lastOriginChunk.x) << "," << safeF(bindCopy.lastOriginChunk.y) << "," << safeF(bindCopy.lastOriginChunk.z) << "]"
       << ",\"ant1Sub50HookInstalled\":" << (g_ant1Sub50ShadowInstalled.load(std::memory_order_relaxed) ? "true" : "false")
       << ",\"ant1Sub50HookHits\":" << g_ant1Sub50HookHits.load(std::memory_order_relaxed)
       << ",\"skin48WriteTicks\":" << g_skin48WriteTicks.load(std::memory_order_relaxed)
       << ",\"hasModelPose\":" << (bindCopy.hasModelPose ? "true" : "false")
       << ",\"keyIndices\":{"
       << "\"head\":" << bindCopy.idxHead
       << ",\"neck\":" << bindCopy.idxNeck
       << ",\"lSh\":" << bindCopy.idxLeftShoulder
       << ",\"lArm\":" << bindCopy.idxLeftArm
       << ",\"lFore\":" << bindCopy.idxLeftForeArm
       << ",\"lHand\":" << bindCopy.idxLeftHand
       << ",\"rSh\":" << bindCopy.idxRightShoulder
       << ",\"rArm\":" << bindCopy.idxRightArm
       << ",\"rFore\":" << bindCopy.idxRightForeArm
       << ",\"rHand\":" << bindCopy.idxRightHand
       << ",\"wepRoot\":" << bindCopy.idxWeaponRoot
       << ",\"ikLeftHand\":" << bindCopy.idxIkLeftHand
       << ",\"ikRightHand\":" << bindCopy.idxIkRightHand
       << "}";

    // 1. Bound slots + locate primary CQ32 / linear64 slot for raw bone dump
    uintptr_t ant1DumpArr = 0;
    BoneArrayFormat ant1DumpFmt = BoneArrayFormat::None;
    uintptr_t cq32DumpArr = 0;
    js << ",\"boundSlots\":[";
    for (uint32_t i = 0; i < bindCopy.boundSlotCount; ++i) {
        const BoundBoneSlot& s = bindCopy.boundSlots[i];
        uintptr_t liveArr = 0;
        SafeReadMem(s.ptrSlotAddr, &liveArr, sizeof(liveArr));
        if (i > 0) js << ",";
        js << "{\"sourceTag\":\"" << escJson(s.sourceTag ? s.sourceTag : "") << "\""
           << ",\"format\":\"" << BoneFormatTag(s.format) << "\""
           << ",\"slotAddr\":" << hexStr(s.ptrSlotAddr)
           << ",\"fieldOff\":" << hexStr(s.fieldOff)
           << ",\"subFieldOff\":" << hexStr(s.subFieldOff)
           << ",\"arrPtr\":" << hexStr(liveArr)
           << ",\"nBones\":" << s.lastNBones
           << ",\"standaloneWeapon\":" << (s.isStandaloneWeaponRig ? "true" : "false")
           << "}";
        if (liveArr && IsChunkOriginFormat(s.format) && !cq32DumpArr) {
            cq32DumpArr = liveArr;
        }
        if (liveArr && IsLinear64Format(s.format)) {
            if (!ant1DumpArr || (s.sourceTag && std::strcmp(s.sourceTag, "Ant1") == 0)) {
                ant1DumpArr = liveArr;
                ant1DumpFmt = s.format;
            }
        }
    }
    js << "]";

    // 1b. Wave 3.1 CQ32 159-bone raw sample dump (0,5,33,34,36,39,71,79,80,82,85,115,138,139,150)
    {
        DirectX::XMFLOAT3 dumpChunk = bindCopy.lastOriginChunk;
        if (cq32DumpArr) {
            FbQuatTransform b0{};
            if (SafeReadMem(cq32DumpArr, &b0, sizeof(b0))) {
                dumpChunk = DirectX::XMFLOAT3(b0.transAndScale.x, b0.transAndScale.y, b0.transAndScale.z);
            }
        }
        js << ",\"cq32RawBones\":{\"arrPtr\":" << hexStr(cq32DumpArr)
           << ",\"originChunk\":[" << safeF(dumpChunk.x) << "," << safeF(dumpChunk.y) << "," << safeF(dumpChunk.z) << "]"
           << ",\"bones\":[";
        static constexpr uint32_t kCq32DumpIndices[] = { 0, 5, 33, 34, 36, 39, 71, 79, 80, 82, 85, 115, 138, 139, 150 };
        for (size_t di = 0; di < sizeof(kCq32DumpIndices) / sizeof(kCq32DumpIndices[0]); ++di) {
            const uint32_t idx = kCq32DumpIndices[di];
            if (di > 0) js << ",";
            FbQuatTransform qt{};
            bool readOk = false, unitQ = false;
            if (cq32DumpArr && idx < bindCopy.boneCount &&
                IsValidUserPtr(cq32DumpArr + static_cast<size_t>(idx) * sizeof(FbQuatTransform)))
            {
                readOk = SafeReadMem(cq32DumpArr + static_cast<size_t>(idx) * sizeof(FbQuatTransform), &qt, sizeof(qt));
                if (readOk) unitQ = IsUnitQuat(qt.rotation);
            }
            const float rx = readOk ? safeF(qt.transAndScale.x) : 0.0f;
            const float ry = readOk ? safeF(qt.transAndScale.y) : 0.0f;
            const float rz = readOk ? safeF(qt.transAndScale.z) : 0.0f;
            const float wx = (idx == 0) ? rx : safeF(dumpChunk.x + rx);
            const float wy = (idx == 0) ? ry : safeF(dumpChunk.y + ry);
            const float wz = (idx == 0) ? rz : safeF(dumpChunk.z + rz);
            js << "{\"index\":" << idx
               << ",\"readOk\":" << (readOk ? "true" : "false")
               << ",\"unitQuat\":" << (unitQ ? "true" : "false")
               << ",\"scale\":" << (readOk ? safeF(qt.transAndScale.w) : 0.0f)
               << ",\"relPos\":[" << rx << "," << ry << "," << rz << "]"
               << ",\"worldPos\":[" << wx << "," << wy << "," << wz << "]"
               << "}";
        }
        js << "]}";
    }

    // 1c. Wave 3.2 ant1_1A0+0x48 (159*48B 1P 手臂 GPU 蒙皮调色板) 抽样验证
    {
        uintptr_t skin48DumpArr = 0;
        if (bindCopy.ant1AnchorPtr) {
            SafeReadMem(bindCopy.ant1AnchorPtr + kOffAnt1_1A0Skin48, &skin48DumpArr, sizeof(skin48DumpArr));
        }
        js << ",\"skin48RawBones\":{\"arrPtr\":" << hexStr(skin48DumpArr) << ",\"bones\":[";
        static constexpr uint32_t kSkin48DumpIndices[] = { 0, 39, 85, 115 };
        for (size_t di = 0; di < sizeof(kSkin48DumpIndices) / sizeof(kSkin48DumpIndices[0]); ++di) {
            const uint32_t idx = kSkin48DumpIndices[di];
            if (di > 0) js << ",";
            float m48[12]{};
            bool readOk = false;
            if (skin48DumpArr && idx < bindCopy.boneCount &&
                IsValidUserPtr(skin48DumpArr + static_cast<size_t>(idx) * 48u))
            {
                readOk = SafeReadMem(skin48DumpArr + static_cast<size_t>(idx) * 48u, m48, sizeof(m48));
            }
            js << "{\"index\":" << idx
               << ",\"readOk\":" << (readOk ? "true" : "false")
               << ",\"col3\":[" << safeF(m48[3]) << "," << safeF(m48[7]) << "," << safeF(m48[11]) << "]"
               << ",\"row0\":[" << safeF(m48[0]) << "," << safeF(m48[1]) << "," << safeF(m48[2]) << "]"
               << "}";
        }
        js << "]}";
    }

    // 2. Ant1:WL64 raw sample bones (#0, #16, #26, #27, #28, #165, #171, #198)
    js << ",\"ant1Wl64RawBones\":{\"arrPtr\":" << hexStr(ant1DumpArr)
       << ",\"format\":\"" << BoneFormatTag(ant1DumpFmt) << "\",\"bones\":[";
    static constexpr uint32_t kDumpIndices[] = { 0, 16, 26, 27, 28, 165, 171, 198 };
    for (size_t di = 0; di < sizeof(kDumpIndices) / sizeof(kDumpIndices[0]); ++di) {
        const uint32_t idx = kDumpIndices[di];
        if (di > 0) js << ",";
        DirectX::XMFLOAT4X4 m{};
        bool readOk = false, orthoOk = false, isZero = false;
        if (ant1DumpArr && IsValidUserPtr(ant1DumpArr + static_cast<size_t>(idx) * sizeof(m))) {
            readOk = SafeReadMem(ant1DumpArr + static_cast<size_t>(idx) * sizeof(m), &m, sizeof(m));
            if (readOk) {
                orthoOk = IsOrthonormalOrZeroScale3x3(m, isZero);
            }
        }
        const float l0 = readOk ? std::sqrt(std::fabs(m._11 * m._11 + m._12 * m._12 + m._13 * m._13)) : 0.0f;
        const float l1 = readOk ? std::sqrt(std::fabs(m._21 * m._21 + m._22 * m._22 + m._23 * m._23)) : 0.0f;
        const float l2 = readOk ? std::sqrt(std::fabs(m._31 * m._31 + m._32 * m._32 + m._33 * m._33)) : 0.0f;
        js << "{\"index\":" << idx
           << ",\"readOk\":" << (readOk ? "true" : "false")
           << ",\"valid\":" << (orthoOk ? "true" : "false")
           << ",\"zeroScale\":" << (isZero ? "true" : "false")
           << ",\"pos\":[" << safeF(m._41) << "," << safeF(m._42) << "," << safeF(m._43) << "]"
           << ",\"rowLens\":[" << safeF(l0) << "," << safeF(l1) << "," << safeF(l2) << "]"
           << ",\"wCol\":[" << safeF(m._14) << "," << safeF(m._24) << "," << safeF(m._34) << "," << safeF(m._44) << "]"
           << "}";
    }
    js << "]}";

    // 3. Rejected candidate bone arrays recorded during 1P bind scan
    js << ",\"rejectedCandidates\":[";
    for (uint32_t i = 0; i < bindCopy.rejectedCandidateCount; ++i) {
        const RejectedBoneCandidate& rc = bindCopy.rejectedCandidates[i];
        if (i > 0) js << ",";
        js << "{\"sourceTag\":\"" << escJson(rc.sourceTag ? rc.sourceTag : "") << "\""
           << ",\"off\":" << hexStr(rc.off)
           << ",\"subOff\":" << hexStr(rc.subOff)
           << ",\"arrPtr\":" << hexStr(rc.arrPtr)
           << ",\"isLinear64\":" << (rc.isLinear64 ? "true" : "false")
           << ",\"b0\":[" << safeF(rc.b0.x) << "," << safeF(rc.b0.y) << "," << safeF(rc.b0.z) << "]"
           << ",\"b8\":[" << safeF(rc.b8.x) << "," << safeF(rc.b8.y) << "," << safeF(rc.b8.z) << "]"
           << ",\"b15\":[" << safeF(rc.b15.x) << "," << safeF(rc.b15.y) << "," << safeF(rc.b15.z) << "]"
           << "}";
    }
    js << "]";

    // 4. Up to 12 discovered child VTables / objects across Ant1+180 (0x600) and ActiveWeapon (0x4AE0)
    js << ",\"discoveredChildren\":[";
    uint32_t childCount = 0;
    uintptr_t seenChildren[16]{};
    auto scanChildren = [&](uintptr_t parentObj, size_t maxBytes, const char* parentTag) {
        if (!IsValidUserPtr(parentObj) || !imgBase || childCount >= 12u) return;
        for (size_t off = 0x08; off + 8 <= maxBytes && childCount < 12u; off += 8) {
            uintptr_t child = 0;
            if (!SafeReadMem(parentObj + off, &child, sizeof(child)) || !IsValidUserPtr(child) || (child & 0x7) != 0) {
                continue;
            }
            bool dup = false;
            for (uint32_t k = 0; k < childCount; ++k) {
                if (seenChildren[k] == child) { dup = true; break; }
            }
            if (dup) continue;
            uintptr_t vt = 0;
            if (!SafeReadMem(child, &vt, sizeof(vt)) || vt < imgBase + kRvaRdataSecBegin || vt >= imgBase + kRvaRdataSecEnd) {
                continue;
            }
            std::string tName;
            FrostbiteTypeProbe::ReadObjectTypeName(child, tName);
            seenChildren[childCount] = child;
            if (childCount > 0) js << ",";
            js << "{\"parent\":\"" << parentTag << "\""
               << ",\"off\":" << hexStr(off)
               << ",\"ptr\":" << hexStr(child)
               << ",\"vtRva\":" << hexStr(vt - imgBase)
               << ",\"typeName\":\"" << escJson(tName) << "\""
               << "}";
            ++childCount;
        }
    };
    scanChildren(bindCopy.ant1Sub180Ptr, 0x600, "Ant1+180");
    scanChildren(bindCopy.activeWeaponPtr, 0x4AE0, "ActiveWep");
    js << "]";

    js << "}";
    return js.str();
}

} // namespace bf1vr::bf1

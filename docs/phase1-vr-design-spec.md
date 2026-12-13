# Battlefield 1 VR Mod — 阶段 1 核心体验与交互设计定稿 (`docs/phase1-vr-design-spec.md`)

- **对齐日期**：2026-12-12
- **状态**：已通过 `/grill-me` 逐分支与开发者对齐定稿（Single Source of Truth）
- **基线前提**：离线沙盒 `Build 3779779` 零代码补丁（Shadow VTable + 堆设置 + DXGI/D3D11 Hook）同仿真 Tick 真双目立体渲染已跑通验证。

---

## 1. 渲染管线升级与画质收口（P10 深化）

1. **VR 渲染分辨率与桌面窗口彻底解耦（同步 SteamVR 正方形单眼分辨率）**
   - 寒霜内部 3D 渲染目标尺寸不再绑定桌面 `16:9` 窗口分辨率，而是与 SteamVR OpenXR 返回的推荐单眼近似 `1:1` 正方形分辨率（含非对称包络比例，随用户 SteamVR 分辨率滑块实时联动）完全同步，喂满头显纵向清晰度。
   - 桌面窗口仅通过轻量缩放/裁切 Blit 输出单眼预览画面。
2. **阴影闪烁抖动修复与无鬼影抗锯齿**
   - 关闭跨眼共享的阴影累积缓存复用与体积光时域累积（`ShadowmapAccumReuseEnable = false`、`VolumetricLightingTemporalAAEnable = false`）；
   - 开启级联阴影纹素步进锁定（`ShadowmapFixedMovementEnable = true`）；
   - 消除残余 TAA 帧间亚像素投影抖动（切换为非时域无鬼影 SMAA）。

---

## 2. 6DoF 持枪、双手协同握持与第一人称左手表现（P11）

1. **主手 + 原版护木握点双手吸附协同**
   - **主手（右手）**：6DoF 实时控制武器握把基准位置与朝向。
   - **副手（左手）护木吸附**：读取原版武器双手持枪时的左手护木握持点作为锚点；当左手 VR 手柄靠近护木区域并按住**左侧握键（Left Grip）**时，将第一人称左手位置与姿态对齐至原版双手握持姿态，并由**左右手空间连线**共同驱动枪管俯仰与偏航。
2. **松开护木时的左手骨骼追踪**
   - 松开左侧握键（单手右手持枪）时，驱动寒霜第一人称左臂/左手骨骼（`ClientIKComponent` / `IKLeftHand`）实时跟随左手 VR 手柄自由移动。
   - 当触发换弹、拉栓、切枪等强制动画时，临时将手臂交还原版动画系统播放，动画结束后平滑恢复 VR 追踪。
3. **阶段 1 战术动作动画边界**
   - 换弹、切枪、近战、投雷在阶段 1 统一通过手柄输入/身体空间分区触发原版高质量动画，确保一战全武器库 100% 稳定兼容（手搓弹匣等体感换弹留待阶段 2）。

---

## 3. 真实弹道解耦、瞄准（ADS）、后坐力与物理防穿模（P11 / P12）

1. **瞄准（ADS）与 3D 深度动态准星**
   - 关闭原版 2D 屏幕中心无穷远准星，禁止开镜时缩放全局头显相机 FOV（`SoldierAimingSimulationData::UpdateCameraFOV = false`）。
   - 以双手/单手物理举枪贴眼、通过枪模真实 3D 机械照门与准星三点一线瞄准为主。
   - 提供可开关的 **3D 空间动态准星**：沿枪口真实发射射线检测实际命中距离，在真实目标深度处绘制双目可自然融合的 3D 准星点（支持一键切换纯硬核无准星模式）。
2. **真实弹道解耦**
   - 接管底层士兵瞄准射线与弹丸发射变换（`ShotConfigData` / `BulletSpawnTransform` / `AimDir`），使子弹实际发射起点和方向严格跟随 VR 3D 枪口指向，转头观察绝不改变弹着点。
3. **单/双手差异化散布、后坐力与武器分类震动**
   - **剥离头显强转**：彻底移除开火后坐力对头显相机的强制俯仰/偏航旋转。
   - **原版单手武器（`SoldierWeaponData::IsOneHanded == true`，如手枪）**：单手握持直接保持原版散布与后坐力表现。
   - **双手长枪单手握持时**：增大武器散布，且**不做单向向上爬升的上跳**，改为围绕手柄指向中心的**均匀随机散布式枪口跳动**，确保单手腰射/扫射时的中心指向性始终准确。
   - **双手吸附握持护木时**：即刻恢复该武器原版的后坐力、散布与抖动表现。
   - **触觉震动**：接入 OpenXR `xrApplyHapticFeedback`，按枪械类型（手枪、栓动步枪、冲锋枪、轻重机枪、霰弹枪等）区分震动振幅、频率与时长。
4. **战壕近墙防穿模（A08 / A11）**
   - **头部探身入墙**：当头部进入墙体碰撞阈值时视野平滑渐黑遮罩防透视，绝不反向强推头显视角防晕。
   - **枪管碰墙阻挡**：基于场景碰撞射线检测对枪管施加**虚拟刚体阻挡弹性后缩 + 轻微碰墙触觉震动**，还原狭窄战壕内长枪受阻的空间体积感，并严格在墙前阻挡弹道（杜绝穿墙射击）。

---

## 4. 移动、姿态、身体空间装具分区与完整键位表（P13）

1. **移动、冲刺、转向与物理蹲伏**
   - **左摇杆移动**：以**头显水平朝向（HMD Yaw）**为正前方基准；左摇杆推满外圈（`>88%` 且未贴眼瞄准时）触发**自动冲刺**（冲刺中短按 `L3` 自然衔接**刺刀冲锋**）。
   - **右摇杆左右**：防晕眩**分段快转（Snap Turn）**。
   - **站 / 蹲 / 趴**：`R3`（右摇杆按下）短按切换蹲伏、长按趴下；同时启用**物理身高联动下蹲**（现实屈膝低于阈值自动触发游戏内下蹲碰撞体，并扣除寒霜姿态降高量避免视觉二次下沉）。

2. **右手侧握键（`Right Grip`）身体空间装具分区**

| 右手空间位置 / 指向目标 | 按下 `Right Grip` 触发行为 |
| :--- | :--- |
| **右肩后方区域** | 切换**主武器** |
| **左腰或右腰双侧枪套区** | 拔出**副武器（手枪）**（支持顺手直拔与交叉拔枪） |
| **胸前区域（直按）** | 掏出 / 投掷**手雷** |
| **胸前区域 + 右摇杆上推** | 切换**兵种配备 1** |
| **胸前区域 + 右摇杆下拉** | 切换**兵种配备 2** |
| **面部 / 眼前区域** | 佩戴 / 摘下**防毒面具** |
| **指向地面掉落武器 / 交互点 / 载具 / 固定武器** | **拾取掉落装备 / 场景交互 / 进入载具或固定武器**（在载具/固定武器中**长按 `Right Grip`** 脱离退出） |

3. **PICO 4 Pro 双手柄其余按键总表**

| 手柄 | 输入控件 | 短按 / 常规功能 | 长按 / 扩展功能 |
| :--- | :--- | :--- | :--- |
| **右手** | 右扳机 (`Right Trigger`) | 开火 / 使用手持配备 | 连发保持 |
| **右手** | `A` 键 | 跳跃 / 翻越掩体 | — |
| **右手** | `B` 键 | 换弹 (`Reload`) | 切换武器射击模式 / 归零 |
| **右手** | 右摇杆上推（未按握持键） | 索敌标记 / 望远镜标记 (`Q`) | — |
| **右手** | 右摇杆按下 (`R3`) | 切换蹲伏 (`Crouch`) | 趴下 (`Prone`) |
| **左手** | 左侧握键 (`Left Grip`) | 靠近护木按住 = 双手协同持枪 | 松开恢复单手持枪 |
| **左手** | 左扳机 (`Left Trigger`) | 稳定武器瞄准 / 特殊配备右键功能（如投掷炸药） | 屏息稳瞄保持 |
| **左手** | 左摇杆按下 (`L3`) | 近战肉搏攻击（冲刺中触发刺刀冲锋） | 拔出并保持近战武器 |
| **左手** | `X` 键 | 临时浮现查看当前完整 HUD 状态 | 打开大地图 |
| **左手** | `Y` 键 | 打开游戏 `ESC` 暂停菜单 | 长按 1.5s（或在暂停菜单内）重定位 VR 视角与基准身高 |

---

## 5. 沉浸式空间 HUD 与全实时 3D 镜头防晕策略（P14）

1. **默认无全屏 HUD + 手腕/枪侧 3D 战术微件**
   - 战斗中默认通过 `UISettings::DrawEnable` 隐藏原版贴边 2D HUD；
   - 在**左手腕 / 枪身侧面**自绘双目 3D 核心血量与弹药状态微件；
   - 按下左手 `X` 键或收到关键任务目标/字幕提示时临时浮现完整 HUD。
2. **全实时 3D 双目镜头 + 强制运镜防晕黑边（Comfort Vignette）**
   - 仅 2D 前端菜单与 Bink 预渲染视频使用 `CinemaFlat` 悬浮巨幕；
   - **所有实时 3D 镜头**（步兵、固定马克沁重机枪、坦克载具、实时引擎过场、阵亡俯冲切换士兵、近战处决动画）**全部保留真双目 3D 立体渲染**；
   - 当处于过场动画、阵亡俯冲切人或近战处决等强制运镜相机（`AnimatedSoldierCamera` / `CameraTrackCamera`）时，自动在双目视野外围叠加一圈平滑防晕**黑边暗角（Comfort Vignette）**限制边缘光流（支持在设置中关闭）。

---

## 6. Wave 2 深度体验升级：1P 骨骼 IK、引擎原生输入、人体工学标定与实时双向遥测（已对齐定稿）

1. **后 `Ant` 1P 骨骼接管、无头躯干防穿模隐藏与双臂解析 2-Bone IK**
   - **隐藏 1P 无头躯干/衣领（`hide1pTorsoMesh = true`）**：折叠隐藏 1P 躯干、胸口、衣领、披风与下半身骨骼，保留双臂与 1P 武器完整骨骼，彻底杜绝低头或侧倾时无头衣领遮挡视野。
   - **6DoF 1P 武器子树 + 双臂分离 2-Bone IK（`enable1pArmIk = true`）**：基于 HMD 水平偏航锚定左右虚拟肩关节（`±0.18m Right, -0.23m Up, +0.03m Back`），通过相对变化矩阵 `DeltaWeapon` 整体驱动 1P 武器骨骼树（保留枪栓/弹匣/扳机相对运动）；单手持枪时将左臂/左手完整分离并实时解算 2-Bone IK 追踪左手手柄，双手吸附护木时锁定至护木握点，换弹/近战强制动画期间平滑淡出（`~0.12s`）交还原版 `Ant` 动画。
   - **右手 `AimPose` 优先与人体工学微调**：优先采用 OpenXR `AimPose`（无有效位姿时回退 `GripPose`），并支持通过 `bf1vr.ini` 或实时热调命令调节 `weaponAimPitch/Yaw/RollOffsetDeg` 与 `weaponPosOffsetRight/Up/Forward`。
   - **权威解耦 VR 水平基准偏航**：在进入步兵第一人称、切换/重生士兵或 HMD 重定位时锁存 `g_authoritativeRigBaseYaw`，使引擎同步 `aimSim.m_yaw` 绝不引起头显相机自旋。
2. **引擎原生 `BorderInputNode` 输入注入 + 多帧 ScanCode 兜底队列**
   - 通过零代码补丁堆 Shadow VTable 挂钩 `BorderInputNode::preFrameUpdate`，直接向 `InputCache::flValues[279]` 写入模拟移动轴、持续动作与 **4 仿真 Tick 脉冲**的 15 项离散战术动作（彻底免疫窗口失焦与 `SendKeyTap` 丢键）。
   - `ESC` / `M` 等系统菜单键与原生输入未就绪时的自动降级路径统一采用 **≥4 帧且 ≥65ms** 的硬件 `SendInput(KEYEVENTF_SCANCODE)` 脉冲队列。
   - 接入 `XR_BD_controller_interaction` / `bytedance/pico4_controller` 与 `xrGetCurrentInteractionProfile` 实时查询，按运行态真实手柄配置诊断输入绑定。
3. **空间装具悬停提示与护木接近引导**
   - 左手接近护木 `foregripHintRadiusMeters`（默认 `0.25m`）内且未握持时，在护木锚点绘制半透明 3D 接近提示环；
   - 右手进入任意非 `WorldPointing` 身体装具分区时触发上升沿轻微触觉提示（`BodyZoneHover`，`0.12` 振幅 / `165Hz` / `14ms`）；
   - 按住左手侧握键（未双手持枪）并短按 `X` 键切换**头显内 3D 微型调试卡片（`showInHmdDebugPanel`）**，实时展示 OpenXR Profile、焦点状态、`NATV/SCAN` 输入通道、`IK/ANM` 状态、按键点亮矩阵与摇杆读数。
4. **实时双向遥测管道、黑匣子抓取与零重启热调工具 (`tools/bf1vr_probe.py`)**
   - 通过命名管道 `\\.\pipe\BF1VR_Telemetry`、无锁 Seqlock 共享内存 `Local\BF1VR_SharedState`（332B）与 450 帧（5 秒）环形缓冲区暴露全链路状态、骨骼坐标与 `[BF1VR SELF-TEST]` 子系统自检结果；
   - 支持 CLI 命令 `status`、`ring [N]`、`bones`、`capture`（同步落盘 `left_eye.png`、`right_eye.png` 与 `snapshot.json` 到 `<GameDir>\captures\`）、`set <key> <val>` + `save`（零重启热调参数）、`action <name>`（远程触发动作），并支持游戏内 `L3+R3` 或 `F8` 一键黑匣子抓包。

---

## 7. Wave 3 核心枪械手感与 1P 渲染管线突破（已对齐定稿）

1. **6 格式真 1P 骨骼与蒙皮管线（告别 3P `Ragdoll` 误绑）**
   - 停止为 1P 覆盖绑定 3P `Ragdoll`/`BoneColl`（仅在 0 个 1P 槽位时回退）；优先从 `Ant1` / `Ant1+0x180` / `BodyComp` 解析 1P `SkeletonAsset` 并缓存 `ModelPose (+0x38)` 与 `InvModelPose`。
   - 容忍寒霜 1P 隐藏骨的零缩放矩阵（`IsOrthonormalOrZeroScale3x3`），使 `Ant1:WL64` 不再在 `k=27` 处中断，直达全部 `310` 根骨骼（含 `RightArm=165`、`WepRoot=198`）。
   - 统一支持 6 种已校验格式：`WQ32`、`WL64`（世界空间）、`FQ32`、`FL64`（`fgOrigin` 相对空间）、`WS64`、`FS64`（基于 `ModelPose` 还原与 `InvModelPose` 回写的蒙皮矩阵空间），并支持独立 `ActiveWep`/`WepAnt` 8–64 骨武器骨架及 `python tools/bf1vr_probe.py 1p-dump` 深度诊断。
2. **枪随右手 6DoF 的枪身相对换弹**
   - 换弹/拉栓期间右手 6DoF 武器位姿与右臂 IK 始终保持 1:1 握持在手；仅左臂通过 `ikCrossfadeAlpha`（`~0.12s`）平滑在 `origLeftHandM * deltaWep`（贴合右手 6DoF 枪身完成装弹/拉栓）与左手 VR 控制器之间过渡。
3. **单手长枪物理惯性手感（`oneHandedWeightDamping = 1.0f`）**
   - 双手长枪单手握持时按武器类型质量系数（`LMG 1.45x`、`Sniper/AT 1.25x`、`SMG 0.72x`、步枪/霰弹 `1.00x`）施加帧率无关指数旋转与位移惯性阻尼（*Boneworks / Into the Radius* 手感）；单手手枪或双手吸附护木时即刻恢复 1:1 零延迟响应。
4. **左扳机纯 VR 虚拟枪托稳瞄（`virtualGunstockStrength = 0.75f`）**
   - 手持枪械且不在载具内按住左扳机时激活纯 VR 虚拟枪托低通滤抖（同时作用于单手姿态与双手护木连线），并拦截发往寒霜引擎的右键 `Zoom` 信号，彻底杜绝原版胸口居中 ADS 动画与 2D 黑色狙击镜遮罩；手持炸药等非枪械配备或身处载具时仍正常透传右键副功能。

---

## 8. Wave 3.1 / 3.2 实机 159-骨 1P 手臂与武器 GPU 蒙皮定稿（`/grill-me` 决策闭环）

1. **实机 159-骨 1P `SkeletonAsset`、`CQ32` 与 `ant1_1A0+0x48` 1P 手臂 `Skin48` GPU 调色板同步**
   - 确定性解析 159-骨 1P `SkeletonAsset`（`*(*(ant1_1A0 + 0x1A8) + 0x00)`，备选 `*(ant1 + 0x648)`），直接绑定 `ant1_1A0 + 0x50`（`ChunkOriginQuat32 / CQ32`，`bone[0]` 为整数对齐世界块原点 `originChunk`，**严禁修改 `bone[0]`**）并跳过启发式误绑；对跨块移动（`>15m`）与出生竞争窗口完成加固。
   - 零代码补丁堆 Shadow VTable #4 挂钩 `ant1 + 0x50::vt[4]`（`+0xBD6E00 GetChunkOrigin`，保留 `vtable[-1] = +0xBDDCD0` RTTI）与写指纹哨兵幂等缓存，在 `Ant` 完成后、1P 挂件/武器/手臂消费前精确覆写。
   - **Wave 3.2 实锤突破（`PID 5960` 反汇编）**：1P 士兵手臂渲染管线（`SoldierMeshRenderer::vt[15] -> FillArmsMeshCmd (+0x606CE00) -> ant1+0x50::vt[1]`）直接从 **`*(ant1_1A0 + 0x48)`** 拷贝 `159 × 48B` 转置 `3×4` GPU 蒙皮调色板（`S = InvModelPose[i] * (Scale(w) * Rot(q) * Trans(outPos - originChunk))`，经 `PackTransposedSkin48` 打包，`maxErr == 0.000000`）。每次覆写同步回写 `m_50` (`CQ32`) 与 `m_48` (`Skin48`)，实现 **1P 手臂、手指、枪身与瞄具/挂件 100% 同步胶合**。
2. **零扭曲握把枢轴 + 肩部前伸（Shoulder Protraction）+ 掌心锚定 `GripPose`**
   - 武器子树以 `IK_Joint_RightHand (139)` 为刚体枢轴计算 `deltaWep`，实时发布 `IK_Joint_LeftHand (138) * deltaWep` 作为逐武器真实护木锚点；右臂追踪 `orig[RightHand(85)] * deltaWep`，左臂在单手松开时按实锤 `det=+1` 基底（`row0=-L.row2, row1=+L.row0, row2=-L.row1`）物理脱离枪身零扭曲自由活动。
   - 武器锁定手臂启用 `ComputeProtractedShoulderPos`（超出 `0.995 * (L1 + L2)` 时沿肩-腕连线前移虚拟肩），保证腕部与枪把/护木误差 `< 0.01 mm` 绝不脱枪。
   - 右手武器空间原点严格锚定于 **`GripPose` 掌心中心**（`VRInputMapper::BuildBaseRightWeaponPose`，彻底消除 `AimPose` 6–8 cm 追踪环偏心与转腕摆臂弧），朝向取自 `AimPose` 自然枪管轴（无 `AimPose` 时自动应用 `-38°` 俯仰预设）。
3. **宽松护木抓取（`0.38m`）+ 零强制脱手 + 纯单手手枪识别 + 100% 原版 RMB ADS 弹道/后坐力**
   - 默认参数升级为 `foregripSnapRadiusMeters = 0.38m`、`foregripHintRadiusMeters = 0.40m`、`foregripReleaseRadiusMeters = 0.48m`；**一旦双手吸附护木，无论两手距离或夹角多大均绝不因距离强制脱手**，仅在松开 `Left Grip (< 0.35)`、切枪至不允许双手握持武器或丢失追踪时释放。
   - `IsPureOneHandedWeapon(swdIsOneHanded, animBaseSet)` 兼容 `AnimBaseSet == 1 (wabsPstl)`（修复 M1911 等副武器 `IsOneHanded == 0`），手枪严格归类为纯单手武器（禁止护木误吸、零重量延迟、零单手抖动）。
   - **完整 `GunSwayData` (`Stand`/`Crouch`/`Prone` + `FirstShot` + `Dispersion[24]` + `Recoil[6]`) 原版 ADS 锁齐**：双手稳握长枪或持纯单手手枪时，将未篡改原版 `Zoom`（右键开镜 ADS）散布与后坐力参数完整同步至 `NoZoom`（并清零额外抖动），提供 **100% 等同原版 BF1 右键开镜的精准弹道与后坐力**；仅当单手举持双手长枪时才恢复 `NoZoom` 基线并施加单手散布惩罚与零均值各向同性枪口抖动（切换武器/退出 VR/`Shutdown()` 完整还原原始内存）。

---

## 9. Wave 4 固定武器与载具非驾驶炮手位完整 VR 化定稿（`/grill-me` 决策闭环）

1. **适用范围与零眩晕炮手位镜头（地平线锁定 + 上/下枪过渡黑边）**
   - 完整覆盖**所有固定武器**（维克斯/马克沁重机枪、高射炮/AA 机枪、野战炮 FK96 等，`entryOrder == 0` 即武器席位）与**载具非驾驶武器炮手位**（坦克副机枪/侧舷炮/后座炮手等；本轮显式跳过纯移动载具驾驶员位 `entryOrder == 0`）。
   - **约 0.85s 上/下枪位过渡动画** 自动归类为 `ForcedCutsceneOrDeath3D`（锁定引擎过渡运镜 + 启用外围 `Comfort Vignette` 防晕黑边）；进入稳态操作后自动切换为 `VehicleOrTurret3D`（关闭黑边，全自由 6DoF 头部环顾）。
   - **地平线绝对水平锁定**：`DecoupledRigYawState::UpdateForCamera` 将水平 `baseYaw` 锁定于炮座/载具车体基底 `ClientAimEntity::m_baseTransform`（完全剥离地形俯仰/横滚倾斜，跟随车体转向或野战炮 `A`/`D` 车架转动，绝不因手柄摆动枪管产生相机自旋）；无阻尼固定机枪锚定中立眼高枢轴（`ResolveMountedCameraBasePos`），挥动手柄不引发头显水平侧滑。
2. **双模式自动分类瞄准与零代码补丁炮塔驱动（Shadow VTable #5 / #6 / #7）**
   - **快速无阻尼武器（维克斯/马克沁重机枪、AA、坦克副机枪：`isMountedWeaponDamped = false`）**：
     - 启用 **1:1 零阻尼 VR 手柄指向跟踪**（经 Shadow VTable #6 `IMouse::vt[3/4]` 闭环注入 `RawInputMouseDevice (+0xB0/+0xB4)` 同步驱动客户端 3D 机枪骨骼与本地服务端实弹）：
       - 统一通过 `WrapAngleSignedPi` 解包寒霜 `[0, 2π)` 偏航角，彻底杜绝有限射界三脚架左锁死，固定三脚架默认射界钳位 `±60°` / `[-25°, +45°]`；
       - 解析单 Tick 比例伺服增益 `kPropGain = 1.0f`、`countsPerRad = 25.0f / sens`（叠加有界 `[0.65x, 1.55x]` 1-Tick 在线闭环自校准与机械止挡防风偏），`Left Trigger` 未按住时 0% 平滑滞后；按住 `Left Trigger` 时仅启用纯 VR 精细稳瞄（`alpha = 0.25f`），绝不触发头显视角缩放；
       - **并排双铲形握把双手模式（Wave 4.2）**：按住 `Left Grip` 双手握持固定机枪时严格忽略步枪前后护木矩阵，改用 `ComputeMountedSpadeGripAimDirection` 合成双腕平均朝向并叠加相对握持瞬间锁存双手连线的推拉偏航转向（右手前推/左手后拉 = 向左转、左手前推/右手后拉 = 向右转），符合维克斯/马克沁物理双握把力学；
       - `500m` 真实枪管射线驱动 3D 深度动态准星；开放式机械瞄具锁定 1:1 VR FOV（`UpdateCameraFOV = 0`、`AlternateViewEnabled = 0`）；右摇杆保留 `±45°` 快速转身与上推标记。
   - **固定武器炮手身体隐藏与 Roomscale 走离保护（Wave 4.2，Shadow VTable #4 + #7）**：
     - 经 `ClientPlayer + 0x1D28` (`WeakPtr`) 解析炮手本地 `ClientSoldierEntity`，同时在 `ant1_159` (`CQ32`) 与 `ant3_310` (`WQ32`) 的 `m_50`/`m_48` 上以非奇异微缩放 `0.002f` 收束躯干/领口/肩垫/头颈/骨盆/下肢，**保留 `LeftArm` & `RightArm` 双臂 100% 原生动画握持铲形握把**；
     - 当玩家 Roomscale 走离炮座水平距离 `> 0.48m` 时自动同步隐藏双臂避免空中悬停假手，回到 `< 0.40m` 时自动平滑恢复原生双臂；下炮/切回步兵/`Shutdown()` 原子卸载并 100% 恢复。
   - **阻尼重型武器与坦克火炮席位（Mark V 侧炮、野战炮 FK96、重型主炮：`isMountedWeaponDamped = true`）**：
     - 全席位多武器切片统一分类（只要本席位含任一火炮/单发炮弹即整席锁定右摇杆模式，按 `A` 切换主炮/同轴机枪绝不跳回手柄模式）；
     - 自动切换为 **右摇杆持续瞄准**（满偏 `850 counts/sec * (0.07/sens)` 顺畅跟上炮塔最大转速；按住 `Left Trigger` 叠加 `0.45x` 精细调炮倍率，同时抑制右摇杆快速转身与上推标记），通过 `IMouse` + `BorderInputNode` 驱动物理阻尼炮塔；
     - **固定炮管轴线 3D 准星 + `0.18m` 物理防穿舱拉回**：相机锚定于炮口观察窗内侧并水平锁定，射线沿真实炮管轴线（前移 `1.20m` 越过装甲炮盾）投射 3D 深度准星，HMD 位移超过 `0.18m` 时自动仅重置位置（保留凝视偏航角）拉回炮口观察窗中心；
     - **纯坦克机枪席位（如 Mark V 3/4 号舱侧机枪，`!isDamped && !hasMountBase`）**：直接读取 `ClientVehicleEntity` 车体变换 + 进座局部偏置实现地平线绝对水平锁定（摆枪绝不自旋），并经 `ComputeDirectBarrelLocalErrorYawPitch` 相对实时 `ClientWeapon::m_shootSpace` 实现 1:1 手柄指向（单手或并排双铲形握把，左右手柄统一 `-45°` 自然枪管俯仰角）；
     - 光学瞄具/潜望镜席位（`mountedWeaponHasOpticalScope = true`）按住 `Left Trigger` 激活原版光学缩放并自动临时放行原版光学分划 HUD（`allowVanillaHudPeek`），同时叠加**圆形光学潜望镜视野暗角管**（`innerRadius = 0.24`, `outerRadius = 0.33`, `strength = 0.97`）并自动隐藏程序化 3D 准星。
   - **座位局部左摇杆与炮手位专属按键（Wave 4.3 修订）**：
     - 左摇杆保持 100% **炮座局部 `A`/`D`**（不随头部转头重投影，确保转头观察侧翼时仍可稳定推摇杆转动野战炮车架）；
     - `A` 短按 = 切换副武器/弹种（`SwitchVehicleFireType`，确定性切换 `'1'` <-> `'2'`）；`L3` 短按 = 标记（`Q`，抑制炮手位误触近战）；`B` 短按 = 换弹（`R`）、长按（`≥0.45s`）= 切副装备（`3`）；`R3` 短按 = 切换载具席位（原生 `kNativeActCycleVehicleSeat` / 兜底循环 `F2..F6..F1`，同时抑制下蹲/趴下与物理屈膝补偿）；`Right Grip` 任意区域长按（`≥0.55s`）= 持续 `~0.60s` 按住 `'E'` 稳定离开炮位/坦克（`FaceMask` 区仅在 `<0.55s` 短按松手时切换防毒面具，绝不阻塞出舱）。
3. **战地 1 原味 3D 瞄具侧 / VR 清晰区过热与炮弹 HUD + 专属分类触觉**
   - 处于固定武器/炮手位时自动隐藏步兵左手腕 HUD 与步兵枪侧弹匣条（保留可切换的悬浮微型调试卡）。
   - 通过本帧精确 `stageToWorldMatrix` 逆变换世界空间 `mountedSightWorldPos` 与 `reticleWorldPoint` 至 OpenXR Stage 空间：
     - **模式 A（枪身可见且瞄具锚点有效）**：在瞄具一侧 3D 空间锚定并朝向 HMD 渲染（随眼距平滑缩放，永不遮挡照门准星）；
     - **模式 B（封闭车内/潜望镜无可见枪身兜底）**：锚定于 HMD 中心光学清晰甜区右下方（`-1.15m` 深度、`+0.24m` 右 `~12°`、`-0.18m` 下 `~9°`）。
   - **过热型机枪**绘制战地 1 原味 **270° 马蹄形 24 段过热圆弧表盘**（冷态暖白微透明 -> 中热琥珀橙 -> 高热/锁枪脉动猩红 + `HEAT`/`OVER` 警示 + 底部紧凑血条）；**炮弹型重炮**绘制大号 `弹膛/备弹` 计数器、`LOAD` 装填进度条与底部血条。
   - 接入 3 档固定武器专属 OpenXR 震动：`MountedMgShot`（重机枪双/单手连射重击）、`MountedMgOverheatWarning`（高热/锁枪 ~9Hz 高频热颤警示）、`MountedCannonShot`（重炮双手深沉炮击震动）。

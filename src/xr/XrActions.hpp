#pragma once

#include <openxr/openxr.h>
#include <cstdint>
#include <string>
#include <vector>

namespace bf1vr::xr {

enum class HandIndex {
    Left = 0,
    Right = 1,
    Count = 2
};

enum class WeaponHapticKind {
    Pistol = 0,
    BoltRifle,
    SMG,
    LMG,
    Shotgun,
    MountedMgShot,
    MountedMgOverheatWarning,
    MountedCannonShot,
    ForegripSnap,
    ForegripRelease,
    BodyZoneSelect,
    BodyZoneHover,
    WallBump
};

struct HapticProfile {
    float amplitude = 0.0f;       // Normalized [0.0 .. 1.0]
    float frequencyHz = 0.0f;     // Hz (0.0f => XR_FREQUENCY_UNSPECIFIED)
    float durationSeconds = 0.0f; // Seconds
};

struct HandPoseState {
    bool isActive = false;
    bool isPoseValid = false;
    XrPosef pose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    float naturalBarrelPitchDeg = -45.0f; // Calibrated preset base pitch for active (runtime, interactionProfile)
};

struct ControllerInputState {
    float trigger = 0.0f;
    float grip = 0.0f;
    XrVector2f thumbstick{ 0.0f, 0.0f };
    bool thumbstickClick = false;
    bool primaryButton = false;   // X (左) / A (右)
    bool secondaryButton = false; // Y (左) / B (右)
    bool menuButton = false;
    float naturalBarrelPitchDeg = -45.0f; // Calibrated preset base pitch for active (runtime, interactionProfile)
};

class XrActions {
public:
    XrActions() = default;
    ~XrActions();

    // 初始化 ActionSet、Action、绑定并附着到 Session
    bool Initialize(XrInstance instance, XrSession session, XrSpace appSpace);

    // 每一帧同步动作输入并定位手部姿态空间
    bool Sync(XrSession session, XrSpace appSpace, XrTime predictedDisplayTime);

    // 获取左右手 Grip (握持) 和 Aim (瞄准轴线) 姿态
    const HandPoseState& GetGripPose(HandIndex hand) const {
        return m_gripPoseStates[static_cast<size_t>(hand)];
    }
    const HandPoseState& GetAimPose(HandIndex hand) const {
        return m_aimPoseStates[static_cast<size_t>(hand)];
    }

    // 获取左右手控制器按键与摇杆状态
    const ControllerInputState& GetInputState(HandIndex hand) const {
        return m_inputStates[static_cast<size_t>(hand)];
    }

    // 查询并缓存指定手部当前激活的 OpenXR Interaction Profile 路径
    // (例如 "/interaction_profiles/bytedance/pico4_controller" 或 "/interaction_profiles/oculus/touch_controller")
    void RefreshActiveInteractionProfiles();
    std::string GetActiveInteractionProfile(HandIndex hand) const;
    const std::string& GetRuntimeName() const { return m_runtimeName; }
    float GetActiveNaturalBarrelPitchDeg(HandIndex hand) const;

    // 按 (OpenXR 运行时名, 活跃手柄 Interaction Profile) 计算人体工学基准枪口俯仰角（单位：度，围绕 /input/grip/pose 局部 +X）
    // 符号约定与 VRInputMapper::kDefaultNaturalBarrelPitchDeg (-45.0f) 保持一致
    static float ComputeNaturalBarrelPitchPresetDeg(
        const std::string& runtimeName,
        const std::string& interactionProfile) noexcept;

    // HTC Vive Wand 触控板分区映射：点击触控板下方区域触发 primaryButton（右 A 跳跃 / 左 X 地图），避免与 R3/L3 冲突
    static void ApplyViveWandTrackpadPartition(ControllerInputState& inOutState) noexcept;

    // 发送单手 OpenXR 触觉震动脉冲 (xrApplyHapticFeedback)
    bool ApplyHapticPulse(HandIndex hand, float amplitude, float frequencyHz, float durationSeconds);

    // 停止指定手部的当前触觉震动
    bool StopHaptic(HandIndex hand);

    // 按武器类型/交互事件发送差异化震动：
    //   - 双手持握 (twoHanded == true) 时，主手 100% + 副手 55% 协同反馈
    //   - strengthScale 通常传入 VRConfig::hapticsStrength
    bool TriggerWeaponHaptic(WeaponHapticKind kind, bool twoHanded, float strengthScale = 1.0f);

    // 获取指定武器/交互类型的基础触觉参数（纯函数，便于单测与调参）
    static HapticProfile GetWeaponHapticProfile(WeaponHapticKind kind);

    // 双手持握时的副手振幅比例系数 (55%)
    static constexpr float kTwoHandedOffhandScale = 0.55f;

    void Shutdown();

private:
    XrPath StringToPath(XrInstance instance, const std::string& pathStr);
    std::string PathToString(XrInstance instance, XrPath path) const;

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSession m_session = XR_NULL_HANDLE;
    XrActionSet m_actionSet = XR_NULL_HANDLE;

    // 姿态 Action 与对应的 Space
    XrAction m_aimPoseAction = XR_NULL_HANDLE;
    XrAction m_gripPoseAction = XR_NULL_HANDLE;
    XrSpace m_aimSpaces[2]{ XR_NULL_HANDLE, XR_NULL_HANDLE };
    XrSpace m_gripSpaces[2]{ XR_NULL_HANDLE, XR_NULL_HANDLE };

    // 交互 Action
    XrAction m_triggerAction = XR_NULL_HANDLE;
    XrAction m_squeezeAction = XR_NULL_HANDLE;
    XrAction m_thumbstickAction = XR_NULL_HANDLE;
    XrAction m_thumbstickClickAction = XR_NULL_HANDLE;
    XrAction m_primaryButtonAction = XR_NULL_HANDLE;
    XrAction m_secondaryButtonAction = XR_NULL_HANDLE;
    XrAction m_menuButtonAction = XR_NULL_HANDLE;

    // 触觉震动输出 Action (/actions/main/out/haptic)
    XrAction m_hapticAction = XR_NULL_HANDLE;

    // 左右手 Subaction Path
    XrPath m_handSubactionPaths[2]{ XR_NULL_PATH, XR_NULL_PATH };

    // 每帧缓存的状态与当前交互配置路径
    HandPoseState m_gripPoseStates[2];
    HandPoseState m_aimPoseStates[2];
    ControllerInputState m_inputStates[2];
    std::string m_runtimeName;
    std::string m_activeInteractionProfiles[2]{ "<none>", "<none>" };
    float m_activeNaturalBarrelPitchDeg[2]{ -45.0f, -45.0f };
    uint32_t m_syncCounter = 0;
};

} // namespace bf1vr::xr

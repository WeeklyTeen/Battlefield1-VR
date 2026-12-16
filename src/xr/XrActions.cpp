#include "XrActions.hpp"
#include "../module/Logger.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace bf1vr::xr {

namespace {

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

} // namespace

#define XR_CHECK(cmd) \
    do { \
        XrResult res = (cmd); \
        if (XR_FAILED(res)) { \
            bf1vr::Log(std::string("[OpenXR Action ERROR] " #cmd " failed with code: ") + std::to_string(res)); \
            return false; \
        } \
    } while (0)

XrActions::~XrActions() {
    Shutdown();
}

XrPath XrActions::StringToPath(XrInstance instance, const std::string& pathStr) {
    XrPath path = XR_NULL_PATH;
    xrStringToPath(instance, pathStr.c_str(), &path);
    return path;
}

std::string XrActions::PathToString(XrInstance instance, XrPath path) const {
    if (instance == XR_NULL_HANDLE || path == XR_NULL_PATH) {
        return "<none>";
    }
    uint32_t outCount = 0;
    if (XR_FAILED(xrPathToString(instance, path, 0, &outCount, nullptr)) || outCount <= 1) {
        return "<none>";
    }
    std::string result(outCount, '\0');
    if (XR_FAILED(xrPathToString(instance, path, outCount, &outCount, result.data()))) {
        return "<none>";
    }
    while (!result.empty() && result.back() == '\0') {
        result.pop_back();
    }
    return result.empty() ? "<none>" : result;
}

bool XrActions::Initialize(XrInstance instance, XrSession session, XrSpace appSpace) {
    (void)appSpace;
    m_instance = instance;
    m_session = session;
    m_syncCounter = 0;
    m_activeInteractionProfiles[0] = "<none>";
    m_activeInteractionProfiles[1] = "<none>";
    m_runtimeName.clear();

    XrInstanceProperties instanceProps{ XR_TYPE_INSTANCE_PROPERTIES };
    if (XR_SUCCEEDED(xrGetInstanceProperties(instance, &instanceProps))) {
        m_runtimeName = instanceProps.runtimeName;
    }

    const float initialPitch = ComputeNaturalBarrelPitchPresetDeg(m_runtimeName, "<none>");
    for (int i = 0; i < 2; ++i) {
        m_activeNaturalBarrelPitchDeg[i] = initialPitch;
        m_inputStates[i].naturalBarrelPitchDeg = initialPitch;
        m_gripPoseStates[i].naturalBarrelPitchDeg = initialPitch;
        m_aimPoseStates[i].naturalBarrelPitchDeg = initialPitch;
    }

    // 1. 创建 ActionSet ("main" => /actions/main/out/haptic)
    XrActionSetCreateInfo actionSetInfo{ XR_TYPE_ACTION_SET_CREATE_INFO };
    std::strncpy(actionSetInfo.actionSetName, "main", XR_MAX_ACTION_SET_NAME_SIZE);
    std::strncpy(actionSetInfo.localizedActionSetName, "Main Gameplay", XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE);
    actionSetInfo.priority = 0;
    XR_CHECK(xrCreateActionSet(instance, &actionSetInfo, &m_actionSet));

    // 左右手 subaction paths
    m_handSubactionPaths[0] = StringToPath(instance, "/user/hand/left");
    m_handSubactionPaths[1] = StringToPath(instance, "/user/hand/right");

    auto CreateAction = [&](const char* name, const char* locName, XrActionType type, XrAction& outAction) -> bool {
        XrActionCreateInfo actionInfo{ XR_TYPE_ACTION_CREATE_INFO };
        std::strncpy(actionInfo.actionName, name, XR_MAX_ACTION_NAME_SIZE);
        std::strncpy(actionInfo.localizedActionName, locName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE);
        actionInfo.actionType = type;
        actionInfo.countSubactionPaths = 2;
        actionInfo.subactionPaths = m_handSubactionPaths;
        XR_CHECK(xrCreateAction(m_actionSet, &actionInfo, &outAction));
        return true;
    };

    // 姿态 Action
    if (!CreateAction("aim_pose", "Aim Pose", XR_ACTION_TYPE_POSE_INPUT, m_aimPoseAction)) return false;
    if (!CreateAction("grip_pose", "Grip Pose", XR_ACTION_TYPE_POSE_INPUT, m_gripPoseAction)) return false;

    // 按键与摇杆 Action
    if (!CreateAction("trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT, m_triggerAction)) return false;
    if (!CreateAction("squeeze", "Squeeze / Grip", XR_ACTION_TYPE_FLOAT_INPUT, m_squeezeAction)) return false;
    if (!CreateAction("thumbstick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, m_thumbstickAction)) return false;
    if (!CreateAction("thumbstick_click", "Thumbstick Click", XR_ACTION_TYPE_BOOLEAN_INPUT, m_thumbstickClickAction)) return false;
    if (!CreateAction("primary_button", "Primary Button (A/X)", XR_ACTION_TYPE_BOOLEAN_INPUT, m_primaryButtonAction)) return false;
    if (!CreateAction("secondary_button", "Secondary Button (B/Y)", XR_ACTION_TYPE_BOOLEAN_INPUT, m_secondaryButtonAction)) return false;
    if (!CreateAction("menu_button", "Menu Button", XR_ACTION_TYPE_BOOLEAN_INPUT, m_menuButtonAction)) return false;

    // 触觉震动输出 Action (/actions/main/out/haptic)
    if (!CreateAction("haptic", "Haptic Feedback", XR_ACTION_TYPE_VIBRATION_OUTPUT, m_hapticAction)) return false;

    auto SuggestProfile = [&](const char* profilePathStr, const std::vector<XrActionSuggestedBinding>& bindings) {
        const XrPath profilePath = StringToPath(instance, profilePathStr);
        if (profilePath == XR_NULL_PATH) {
            bf1vr::Log(std::string("[OpenXR Actions] Suggest ") + profilePathStr + " skipped (XR_NULL_PATH).");
            return;
        }
        std::vector<XrActionSuggestedBinding> validBindings;
        validBindings.reserve(bindings.size());
        for (const auto& b : bindings) {
            if (b.action != XR_NULL_HANDLE && b.binding != XR_NULL_PATH) {
                validBindings.push_back(b);
            }
        }
        if (validBindings.empty()) {
            return;
        }

        XrInteractionProfileSuggestedBinding suggested{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
        suggested.interactionProfile = profilePath;
        suggested.suggestedBindings = validBindings.data();
        suggested.countSuggestedBindings = static_cast<uint32_t>(validBindings.size());
        const XrResult res = xrSuggestInteractionProfileBindings(instance, &suggested);
        if (res == XR_ERROR_PATH_UNSUPPORTED) {
            bf1vr::Log(std::string("[OpenXR Actions] Suggest ") + profilePathStr +
                       " skipped (XR_ERROR_PATH_UNSUPPORTED on this runtime).");
        } else {
            bf1vr::Log(std::string("[OpenXR Actions] Suggest ") + profilePathStr +
                       " result: " + std::to_string(res));
        }
    };

    // 2. 建议 Oculus Touch Controller 绑定配置（Quest 2/3/3S/Pro, VDXR / Oculus / SteamVR 映射标准）
    std::vector<XrActionSuggestedBinding> touchBindings = {
        // Aim & Grip Poses
        { m_aimPoseAction, StringToPath(instance, "/user/hand/left/input/aim/pose") },
        { m_aimPoseAction, StringToPath(instance, "/user/hand/right/input/aim/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/left/input/grip/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/right/input/grip/pose") },

        // Triggers & Squeeze
        { m_triggerAction, StringToPath(instance, "/user/hand/left/input/trigger/value") },
        { m_triggerAction, StringToPath(instance, "/user/hand/right/input/trigger/value") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/left/input/squeeze/value") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/right/input/squeeze/value") },

        // Thumbsticks
        { m_thumbstickAction, StringToPath(instance, "/user/hand/left/input/thumbstick") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/right/input/thumbstick") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/left/input/thumbstick/click") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/right/input/thumbstick/click") },

        // Buttons
        { m_primaryButtonAction, StringToPath(instance, "/user/hand/left/input/x/click") },
        { m_primaryButtonAction, StringToPath(instance, "/user/hand/right/input/a/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/left/input/y/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/right/input/b/click") },
        { m_menuButtonAction, StringToPath(instance, "/user/hand/left/input/menu/click") },

        // Haptics
        { m_hapticAction, StringToPath(instance, "/user/hand/left/output/haptic") },
        { m_hapticAction, StringToPath(instance, "/user/hand/right/output/haptic") }
    };
    SuggestProfile("/interaction_profiles/oculus/touch_controller", touchBindings);

    // 2a. 建议 ByteDance PICO 4 & PICO Neo 3 Controller 原生绑定配置（仅在运行时支持 XR_BD_controller_interaction 时生效）
    SuggestProfile("/interaction_profiles/bytedance/pico4_controller", touchBindings);
    SuggestProfile("/interaction_profiles/bytedance/pico_neo3_controller", touchBindings);

    // 2b. 建议 Valve Index Controller 绑定配置（SteamVR 原生手柄兼容）
    std::vector<XrActionSuggestedBinding> indexBindings = {
        { m_aimPoseAction, StringToPath(instance, "/user/hand/left/input/aim/pose") },
        { m_aimPoseAction, StringToPath(instance, "/user/hand/right/input/aim/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/left/input/grip/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/right/input/grip/pose") },
        { m_triggerAction, StringToPath(instance, "/user/hand/left/input/trigger/value") },
        { m_triggerAction, StringToPath(instance, "/user/hand/right/input/trigger/value") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/left/input/squeeze/value") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/right/input/squeeze/value") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/left/input/thumbstick") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/right/input/thumbstick") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/left/input/thumbstick/click") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/right/input/thumbstick/click") },
        { m_primaryButtonAction, StringToPath(instance, "/user/hand/left/input/a/click") },
        { m_primaryButtonAction, StringToPath(instance, "/user/hand/right/input/a/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/left/input/b/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/right/input/b/click") },
        { m_hapticAction, StringToPath(instance, "/user/hand/left/output/haptic") },
        { m_hapticAction, StringToPath(instance, "/user/hand/right/output/haptic") }
    };
    SuggestProfile("/interaction_profiles/valve/index_controller", indexBindings);

    // 2c. 建议 HP Reverb G2 Controller 原生绑定（支持 X/Y/A/B 与模拟侧握，需 XR_EXT_hp_mixed_reality_controller）
    SuggestProfile("/interaction_profiles/hp/mixed_reality_controller", touchBindings);

    // 2d. 建议 Microsoft Motion Controller (WMR / HP Reverb G2 通用) 绑定配置
    //     注意：OpenXR 1.0 核心规范中 microsoft/motion_controller 侧握为 boolean squeeze/click（自动转为 float 0/1），
    //     触控板点击映射为 primaryButton（X/A），菜单键映射为 secondaryButton（左 Y/右 B）与 menuButton。
    std::vector<XrActionSuggestedBinding> wmrBindings = {
        { m_aimPoseAction, StringToPath(instance, "/user/hand/left/input/aim/pose") },
        { m_aimPoseAction, StringToPath(instance, "/user/hand/right/input/aim/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/left/input/grip/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/right/input/grip/pose") },
        { m_triggerAction, StringToPath(instance, "/user/hand/left/input/trigger/value") },
        { m_triggerAction, StringToPath(instance, "/user/hand/right/input/trigger/value") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/left/input/squeeze/click") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/right/input/squeeze/click") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/left/input/thumbstick") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/right/input/thumbstick") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/left/input/thumbstick/click") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/right/input/thumbstick/click") },
        { m_primaryButtonAction, StringToPath(instance, "/user/hand/left/input/trackpad/click") },
        { m_primaryButtonAction, StringToPath(instance, "/user/hand/right/input/trackpad/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/left/input/menu/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/right/input/menu/click") },
        { m_menuButtonAction, StringToPath(instance, "/user/hand/left/input/menu/click") },
        { m_hapticAction, StringToPath(instance, "/user/hand/left/output/haptic") },
        { m_hapticAction, StringToPath(instance, "/user/hand/right/output/haptic") }
    };
    SuggestProfile("/interaction_profiles/microsoft/motion_controller", wmrBindings);

    // 2e. 建议 HTC Vive Wand Controller 绑定配置
    //     触控板二维坐标 -> thumbstick（移动/转向），触控板按压 -> thumbstickClick（底部区域在 Sync 中分区映射为 primaryButton A/X），
    //     菜单键 -> secondaryButton（左暂停/重定心，右换弹/切射击模式）与 menuButton，侧握 squeeze/click -> grip。
    std::vector<XrActionSuggestedBinding> viveWandBindings = {
        { m_aimPoseAction, StringToPath(instance, "/user/hand/left/input/aim/pose") },
        { m_aimPoseAction, StringToPath(instance, "/user/hand/right/input/aim/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/left/input/grip/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/right/input/grip/pose") },
        { m_triggerAction, StringToPath(instance, "/user/hand/left/input/trigger/value") },
        { m_triggerAction, StringToPath(instance, "/user/hand/right/input/trigger/value") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/left/input/squeeze/click") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/right/input/squeeze/click") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/left/input/trackpad") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/right/input/trackpad") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/left/input/trackpad/click") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/right/input/trackpad/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/left/input/menu/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/right/input/menu/click") },
        { m_menuButtonAction, StringToPath(instance, "/user/hand/left/input/menu/click") },
        { m_hapticAction, StringToPath(instance, "/user/hand/left/output/haptic") },
        { m_hapticAction, StringToPath(instance, "/user/hand/right/output/haptic") }
    };
    SuggestProfile("/interaction_profiles/htc/vive_controller", viveWandBindings);

    // 2f. 建议 HTC Vive Cosmos Controller 绑定配置（需 XR_HTC_vive_cosmos_controller_interaction，侧握为 squeeze/click）
    std::vector<XrActionSuggestedBinding> viveCosmosBindings = {
        { m_aimPoseAction, StringToPath(instance, "/user/hand/left/input/aim/pose") },
        { m_aimPoseAction, StringToPath(instance, "/user/hand/right/input/aim/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/left/input/grip/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/right/input/grip/pose") },
        { m_triggerAction, StringToPath(instance, "/user/hand/left/input/trigger/value") },
        { m_triggerAction, StringToPath(instance, "/user/hand/right/input/trigger/value") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/left/input/squeeze/click") },
        { m_squeezeAction, StringToPath(instance, "/user/hand/right/input/squeeze/click") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/left/input/thumbstick") },
        { m_thumbstickAction, StringToPath(instance, "/user/hand/right/input/thumbstick") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/left/input/thumbstick/click") },
        { m_thumbstickClickAction, StringToPath(instance, "/user/hand/right/input/thumbstick/click") },
        { m_primaryButtonAction, StringToPath(instance, "/user/hand/left/input/x/click") },
        { m_primaryButtonAction, StringToPath(instance, "/user/hand/right/input/a/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/left/input/y/click") },
        { m_secondaryButtonAction, StringToPath(instance, "/user/hand/right/input/b/click") },
        { m_menuButtonAction, StringToPath(instance, "/user/hand/left/input/menu/click") },
        { m_hapticAction, StringToPath(instance, "/user/hand/left/output/haptic") },
        { m_hapticAction, StringToPath(instance, "/user/hand/right/output/haptic") }
    };
    SuggestProfile("/interaction_profiles/htc/vive_cosmos_controller", viveCosmosBindings);

    // 2g. 建议 HTC Vive Focus 3 / XR Elite Controller 绑定配置（需 XR_HTC_vive_focus3_controller_interaction）
    SuggestProfile("/interaction_profiles/htc/vive_focus3_controller", touchBindings);

    // 3. 建议 Simple Controller 绑定配置（基础通用兜底）
    std::vector<XrActionSuggestedBinding> simpleBindings = {
        { m_aimPoseAction, StringToPath(instance, "/user/hand/left/input/aim/pose") },
        { m_aimPoseAction, StringToPath(instance, "/user/hand/right/input/aim/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/left/input/grip/pose") },
        { m_gripPoseAction, StringToPath(instance, "/user/hand/right/input/grip/pose") },
        { m_triggerAction, StringToPath(instance, "/user/hand/left/input/select/click") },
        { m_triggerAction, StringToPath(instance, "/user/hand/right/input/select/click") },
        { m_menuButtonAction, StringToPath(instance, "/user/hand/left/input/menu/click") },
        { m_hapticAction, StringToPath(instance, "/user/hand/left/output/haptic") },
        { m_hapticAction, StringToPath(instance, "/user/hand/right/output/haptic") }
    };
    SuggestProfile("/interaction_profiles/khr/simple_controller", simpleBindings);

    // 4. 为左右手 Aim 与 Grip 创建 ActionSpace
    for (int i = 0; i < 2; ++i) {
        XrActionSpaceCreateInfo spaceInfo{ XR_TYPE_ACTION_SPACE_CREATE_INFO };
        spaceInfo.subactionPath = m_handSubactionPaths[i];
        spaceInfo.poseInActionSpace.orientation = { 0.0f, 0.0f, 0.0f, 1.0f };
        spaceInfo.poseInActionSpace.position = { 0.0f, 0.0f, 0.0f };

        spaceInfo.action = m_aimPoseAction;
        XR_CHECK(xrCreateActionSpace(session, &spaceInfo, &m_aimSpaces[i]));

        spaceInfo.action = m_gripPoseAction;
        XR_CHECK(xrCreateActionSpace(session, &spaceInfo, &m_gripSpaces[i]));
    }

    // 5. 附着 ActionSet 到 Session
    XrSessionActionSetsAttachInfo attachInfo{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
    attachInfo.countActionSets = 1;
    attachInfo.actionSets = &m_actionSet;
    XR_CHECK(xrAttachSessionActionSets(session, &attachInfo));

    RefreshActiveInteractionProfiles();

    bf1vr::Log("[OpenXR Actions] Action set (main), spaces, and haptic outputs initialized and attached.");
    return true;
}

float XrActions::ComputeNaturalBarrelPitchPresetDeg(
    const std::string& runtimeName,
    const std::string& interactionProfile) noexcept
{
    const std::string rt = ToLowerAscii(runtimeName);
    const std::string prof = ToLowerAscii(interactionProfile);

    // 1. Hardware-specific profiles whose OpenXR /input/grip/pose pitch offset is distinct
    if (prof.find("valve/index_controller") != std::string::npos) {
        return -40.0f;
    }
    if (prof.find("microsoft/motion_controller") != std::string::npos ||
        prof.find("hp/mixed_reality_controller") != std::string::npos)
    {
        return -35.0f;
    }
    if (prof.find("htc/vive_controller") != std::string::npos) {
        return -42.0f;
    }
    if (prof.find("htc/vive_cosmos_controller") != std::string::npos ||
        prof.find("htc/vive_focus3_controller") != std::string::npos)
    {
        return -36.0f;
    }

    // 2. Touch / PICO / fallback profiles: distinguish native VDXR/Oculus, native PICO Connect, and SteamVR
    if (rt.find("virtualdesktop") != std::string::npos ||
        rt.find("vdxr") != std::string::npos ||
        rt.find("oculus") != std::string::npos ||
        rt.find("meta") != std::string::npos)
    {
        return -34.0f;
    }
    if (rt.find("pico") != std::string::npos ||
        rt.find("bytedance") != std::string::npos)
    {
        return -38.0f;
    }

    // 3. SteamVR Touch / PICO via SteamVR / default baseline
    return -45.0f;
}

void XrActions::ApplyViveWandTrackpadPartition(ControllerInputState& inOutState) noexcept {
    // Vive Wand has no dedicated A/X face buttons: pressing the lower quadrant of the trackpad
    // triggers primaryButton (Right=Jump/Vault, Left=PeekHUD/BigMap) without double-firing L3/R3.
    if (inOutState.thumbstickClick &&
        std::isfinite(inOutState.thumbstick.x) &&
        std::isfinite(inOutState.thumbstick.y) &&
        inOutState.thumbstick.y < -0.50f &&
        std::abs(inOutState.thumbstick.x) < 0.50f)
    {
        inOutState.primaryButton = true;
        inOutState.thumbstickClick = false;
    }
}

void XrActions::RefreshActiveInteractionProfiles() {
    if (m_instance == XR_NULL_HANDLE || m_session == XR_NULL_HANDLE) {
        m_activeInteractionProfiles[0] = "<none>";
        m_activeInteractionProfiles[1] = "<none>";
        const float defPitch = ComputeNaturalBarrelPitchPresetDeg(m_runtimeName, "<none>");
        for (int i = 0; i < 2; ++i) {
            m_activeNaturalBarrelPitchDeg[i] = defPitch;
            m_inputStates[i].naturalBarrelPitchDeg = defPitch;
            m_gripPoseStates[i].naturalBarrelPitchDeg = defPitch;
            m_aimPoseStates[i].naturalBarrelPitchDeg = defPitch;
        }
        return;
    }

    for (int i = 0; i < 2; ++i) {
        if (m_handSubactionPaths[i] == XR_NULL_PATH) {
            m_activeInteractionProfiles[i] = "<none>";
            continue;
        }
        XrInteractionProfileState state{ XR_TYPE_INTERACTION_PROFILE_STATE };
        const XrResult res = xrGetCurrentInteractionProfile(m_session, m_handSubactionPaths[i], &state);
        const std::string resolved = (XR_SUCCEEDED(res) && state.interactionProfile != XR_NULL_PATH)
            ? PathToString(m_instance, state.interactionProfile)
            : "<none>";
        const float presetPitch = ComputeNaturalBarrelPitchPresetDeg(m_runtimeName, resolved);
        m_activeNaturalBarrelPitchDeg[i] = presetPitch;
        m_inputStates[i].naturalBarrelPitchDeg = presetPitch;
        m_gripPoseStates[i].naturalBarrelPitchDeg = presetPitch;
        m_aimPoseStates[i].naturalBarrelPitchDeg = presetPitch;

        if (resolved != m_activeInteractionProfiles[i]) {
            m_activeInteractionProfiles[i] = resolved;
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(1)
                << "[OpenXR Actions] Active interaction profile (" << (i == 0 ? "left" : "right")
                << "): " << resolved
                << " | runtime='" << (m_runtimeName.empty() ? "<unknown>" : m_runtimeName)
                << "' | naturalBarrelPitchDeg=" << presetPitch;
            bf1vr::Log(oss.str());
        }
    }
}

std::string XrActions::GetActiveInteractionProfile(HandIndex hand) const {
    if (hand != HandIndex::Left && hand != HandIndex::Right) {
        return "<none>";
    }
    return m_activeInteractionProfiles[static_cast<size_t>(hand)];
}

float XrActions::GetActiveNaturalBarrelPitchDeg(HandIndex hand) const {
    if (hand != HandIndex::Left && hand != HandIndex::Right) {
        return -45.0f;
    }
    return m_activeNaturalBarrelPitchDeg[static_cast<size_t>(hand)];
}

bool XrActions::Sync(XrSession session, XrSpace appSpace, XrTime predictedDisplayTime) {
    m_session = session;

    XrActiveActionSet activeActionSet{ m_actionSet, XR_NULL_PATH };
    XrActionsSyncInfo syncInfo{ XR_TYPE_ACTIONS_SYNC_INFO };
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &activeActionSet;

    XrResult res = xrSyncActions(session, &syncInfo);
    if (XR_FAILED(res)) {
        return false;
    }

    if ((m_syncCounter++ % 60u) == 0u ||
        m_activeInteractionProfiles[0] == "<none>" ||
        m_activeInteractionProfiles[1] == "<none>")
    {
        RefreshActiveInteractionProfiles();
    }

    for (int i = 0; i < 2; ++i) {
        XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
        getInfo.subactionPath = m_handSubactionPaths[i];

        // 1. Grip 姿态
        getInfo.action = m_gripPoseAction;
        XrActionStatePose gripPoseState{ XR_TYPE_ACTION_STATE_POSE };
        xrGetActionStatePose(session, &getInfo, &gripPoseState);
        m_gripPoseStates[i].isActive = gripPoseState.isActive;
        if (gripPoseState.isActive) {
            XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
            xrLocateSpace(m_gripSpaces[i], appSpace, predictedDisplayTime, &loc);
            const XrSpaceLocationFlags validFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
            m_gripPoseStates[i].isPoseValid = (loc.locationFlags & validFlags) == validFlags;
            m_gripPoseStates[i].pose = loc.pose;
        } else {
            m_gripPoseStates[i].isPoseValid = false;
        }

        // 2. Aim 姿态
        getInfo.action = m_aimPoseAction;
        XrActionStatePose aimPoseState{ XR_TYPE_ACTION_STATE_POSE };
        xrGetActionStatePose(session, &getInfo, &aimPoseState);
        m_aimPoseStates[i].isActive = aimPoseState.isActive;
        if (aimPoseState.isActive) {
            XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
            xrLocateSpace(m_aimSpaces[i], appSpace, predictedDisplayTime, &loc);
            const XrSpaceLocationFlags validFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
            m_aimPoseStates[i].isPoseValid = (loc.locationFlags & validFlags) == validFlags;
            m_aimPoseStates[i].pose = loc.pose;
        } else {
            m_aimPoseStates[i].isPoseValid = false;
        }

        // 3. 浮点与布尔输入
        auto& in = m_inputStates[i];

        // Trigger
        getInfo.action = m_triggerAction;
        XrActionStateFloat triggerState{ XR_TYPE_ACTION_STATE_FLOAT };
        xrGetActionStateFloat(session, &getInfo, &triggerState);
        in.trigger = triggerState.isActive ? triggerState.currentState : 0.0f;

        // Grip Squeeze
        getInfo.action = m_squeezeAction;
        XrActionStateFloat squeezeState{ XR_TYPE_ACTION_STATE_FLOAT };
        xrGetActionStateFloat(session, &getInfo, &squeezeState);
        in.grip = squeezeState.isActive ? squeezeState.currentState : 0.0f;

        // Thumbstick
        getInfo.action = m_thumbstickAction;
        XrActionStateVector2f stickState{ XR_TYPE_ACTION_STATE_VECTOR2F };
        xrGetActionStateVector2f(session, &getInfo, &stickState);
        in.thumbstick = stickState.isActive ? stickState.currentState : XrVector2f{ 0.0f, 0.0f };

        // Thumbstick click
        getInfo.action = m_thumbstickClickAction;
        XrActionStateBoolean stickClickState{ XR_TYPE_ACTION_STATE_BOOLEAN };
        xrGetActionStateBoolean(session, &getInfo, &stickClickState);
        in.thumbstickClick = stickClickState.isActive && stickClickState.currentState;

        // Primary Button
        getInfo.action = m_primaryButtonAction;
        XrActionStateBoolean primState{ XR_TYPE_ACTION_STATE_BOOLEAN };
        xrGetActionStateBoolean(session, &getInfo, &primState);
        in.primaryButton = primState.isActive && primState.currentState;

        // Secondary Button
        getInfo.action = m_secondaryButtonAction;
        XrActionStateBoolean secState{ XR_TYPE_ACTION_STATE_BOOLEAN };
        xrGetActionStateBoolean(session, &getInfo, &secState);
        in.secondaryButton = secState.isActive && secState.currentState;

        // Menu Button
        getInfo.action = m_menuButtonAction;
        XrActionStateBoolean menuState{ XR_TYPE_ACTION_STATE_BOOLEAN };
        xrGetActionStateBoolean(session, &getInfo, &menuState);
        in.menuButton = menuState.isActive && menuState.currentState;

        // HTC Vive Wand trackpad bottom-quadrant click -> primaryButton (A/X)
        if (m_activeInteractionProfiles[i] == "/interaction_profiles/htc/vive_controller") {
            ApplyViveWandTrackpadPartition(in);
        }

        // Propagate calibrated (runtime + controllerProfile) base barrel pitch preset into states
        const float activePitch = m_activeNaturalBarrelPitchDeg[i];
        in.naturalBarrelPitchDeg = activePitch;
        m_gripPoseStates[i].naturalBarrelPitchDeg = activePitch;
        m_aimPoseStates[i].naturalBarrelPitchDeg = activePitch;
    }

    return true;
}

bool XrActions::ApplyHapticPulse(HandIndex hand, float amplitude, float frequencyHz, float durationSeconds) {
    if (m_session == XR_NULL_HANDLE || m_hapticAction == XR_NULL_HANDLE) {
        return false;
    }
    if (hand != HandIndex::Left && hand != HandIndex::Right) {
        return false;
    }
    if (!std::isfinite(amplitude) || amplitude <= 0.001f) {
        return true;
    }

    const float clampedAmp = std::clamp(amplitude, 0.0f, 1.0f);
    const float clampedDuration = std::isfinite(durationSeconds)
        ? std::clamp(durationSeconds, 0.004f, 2.0f)
        : 0.025f;
    const float effectiveFreq = (std::isfinite(frequencyHz) && frequencyHz > 0.0f)
        ? frequencyHz
        : XR_FREQUENCY_UNSPECIFIED;

    XrHapticVibration vibration{ XR_TYPE_HAPTIC_VIBRATION };
    vibration.amplitude = clampedAmp;
    vibration.frequency = effectiveFreq;
    vibration.duration = static_cast<XrDuration>(static_cast<double>(clampedDuration) * 1e9);

    XrHapticActionInfo hapticInfo{ XR_TYPE_HAPTIC_ACTION_INFO };
    hapticInfo.action = m_hapticAction;
    hapticInfo.subactionPath = m_handSubactionPaths[static_cast<size_t>(hand)];

    const XrResult res = xrApplyHapticFeedback(
        m_session,
        &hapticInfo,
        reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
    return XR_SUCCEEDED(res);
}

bool XrActions::StopHaptic(HandIndex hand) {
    if (m_session == XR_NULL_HANDLE || m_hapticAction == XR_NULL_HANDLE) {
        return false;
    }
    if (hand != HandIndex::Left && hand != HandIndex::Right) {
        return false;
    }

    XrHapticActionInfo hapticInfo{ XR_TYPE_HAPTIC_ACTION_INFO };
    hapticInfo.action = m_hapticAction;
    hapticInfo.subactionPath = m_handSubactionPaths[static_cast<size_t>(hand)];

    const XrResult res = xrStopHapticFeedback(m_session, &hapticInfo);
    return XR_SUCCEEDED(res);
}

HapticProfile XrActions::GetWeaponHapticProfile(WeaponHapticKind kind) {
    switch (kind) {
    case WeaponHapticKind::Pistol:
        // Crisp medium sidearm snap
        return HapticProfile{ 0.50f, 160.0f, 0.055f };
    case WeaponHapticKind::BoltRifle:
        // Heavy full-power WWI rifle kick
        return HapticProfile{ 0.88f, 95.0f, 0.115f };
    case WeaponHapticKind::SMG:
        // Rapid tight submachine-gun pulse
        return HapticProfile{ 0.46f, 210.0f, 0.040f };
    case WeaponHapticKind::LMG:
        // Sustained deep machine-gun thump
        return HapticProfile{ 0.72f, 120.0f, 0.075f };
    case WeaponHapticKind::Shotgun:
        // Heavy trench-gun boom
        return HapticProfile{ 1.00f, 75.0f, 0.155f };
    case WeaponHapticKind::MountedMgShot:
        // Heavy cyclic emplacement / turret machine-gun thump
        return HapticProfile{ 0.82f, 110.0f, 0.032f };
    case WeaponHapticKind::MountedMgOverheatWarning:
        // Distinct high-frequency thermal rattle warning
        return HapticProfile{ 0.55f, 260.0f, 0.040f };
    case WeaponHapticKind::MountedCannonShot:
        // Deep artillery / field-gun slam
        return HapticProfile{ 1.00f, 65.0f, 0.095f };
    case WeaponHapticKind::ForegripSnap:
        // Crisp foregrip magnetic lock-in detent
        return HapticProfile{ 0.40f, 190.0f, 0.028f };
    case WeaponHapticKind::ForegripRelease:
        // Soft foregrip detach cue
        return HapticProfile{ 0.22f, 135.0f, 0.020f };
    case WeaponHapticKind::BodyZoneSelect:
        // Clean holster / pouch activation click
        return HapticProfile{ 0.32f, 175.0f, 0.024f };
    case WeaponHapticKind::BodyZoneHover:
        // Subtle tactile tick on entering a shoulder/hip/chest/mask equipment zone
        return HapticProfile{ 0.12f, 165.0f, 0.014f };
    case WeaponHapticKind::WallBump:
        // Solid trench-wall barrel collision knock
        return HapticProfile{ 0.36f, 105.0f, 0.042f };
    default:
        return HapticProfile{ 0.30f, 150.0f, 0.030f };
    }
}

bool XrActions::TriggerWeaponHaptic(WeaponHapticKind kind, bool twoHanded, float strengthScale) {
    if (!std::isfinite(strengthScale) || strengthScale <= 0.001f) {
        return true;
    }

    const HapticProfile profile = GetWeaponHapticProfile(kind);
    const float mainAmp = std::clamp(profile.amplitude * strengthScale, 0.0f, 1.0f);
    const float offAmp = std::clamp(profile.amplitude * kTwoHandedOffhandScale * strengthScale, 0.0f, 1.0f);

    if (kind == WeaponHapticKind::ForegripSnap || kind == WeaponHapticKind::ForegripRelease) {
        // Foregrip snap/release originates on the supporting Left hand; companion 55% pulse on Right hand if two-handed
        bool ok = ApplyHapticPulse(HandIndex::Left, mainAmp, profile.frequencyHz, profile.durationSeconds);
        if (twoHanded) {
            ok = ApplyHapticPulse(HandIndex::Right, offAmp, profile.frequencyHz, profile.durationSeconds) && ok;
        }
        return ok;
    }

    if (kind == WeaponHapticKind::BodyZoneSelect || kind == WeaponHapticKind::BodyZoneHover) {
        // Body-zone hover and activation cues are Right hand only
        return ApplyHapticPulse(HandIndex::Right, mainAmp, profile.frequencyHz, profile.durationSeconds);
    }

    if (kind == WeaponHapticKind::MountedCannonShot) {
        // Artillery / cannon recoil slams both hands at full strength
        bool okR = ApplyHapticPulse(HandIndex::Right, mainAmp, profile.frequencyHz, profile.durationSeconds);
        bool okL = ApplyHapticPulse(HandIndex::Left, mainAmp, profile.frequencyHz, profile.durationSeconds);
        return okR && okL;
    }

    if (kind == WeaponHapticKind::MountedMgShot) {
        // Dual spade-grip emplacement MG: symmetric full thump on both hands when two-handed, Right hand when 1H
        bool ok = ApplyHapticPulse(HandIndex::Right, mainAmp, profile.frequencyHz, profile.durationSeconds);
        if (twoHanded) {
            ok = ApplyHapticPulse(HandIndex::Left, mainAmp, profile.frequencyHz, profile.durationSeconds) && ok;
        }
        return ok;
    }

    // Firearms, MountedMgOverheatWarning & WallBump: 100% main hand (Right) + 55% off-hand (Left) when two-handed
    bool ok = ApplyHapticPulse(HandIndex::Right, mainAmp, profile.frequencyHz, profile.durationSeconds);
    if (twoHanded) {
        ok = ApplyHapticPulse(HandIndex::Left, offAmp, profile.frequencyHz, profile.durationSeconds) && ok;
    }
    return ok;
}

void XrActions::Shutdown() {
    for (int i = 0; i < 2; ++i) {
        if (m_aimSpaces[i] != XR_NULL_HANDLE) {
            xrDestroySpace(m_aimSpaces[i]);
            m_aimSpaces[i] = XR_NULL_HANDLE;
        }
        if (m_gripSpaces[i] != XR_NULL_HANDLE) {
            xrDestroySpace(m_gripSpaces[i]);
            m_gripSpaces[i] = XR_NULL_HANDLE;
        }
    }

    if (m_aimPoseAction != XR_NULL_HANDLE) xrDestroyAction(m_aimPoseAction);
    if (m_gripPoseAction != XR_NULL_HANDLE) xrDestroyAction(m_gripPoseAction);
    if (m_triggerAction != XR_NULL_HANDLE) xrDestroyAction(m_triggerAction);
    if (m_squeezeAction != XR_NULL_HANDLE) xrDestroyAction(m_squeezeAction);
    if (m_thumbstickAction != XR_NULL_HANDLE) xrDestroyAction(m_thumbstickAction);
    if (m_thumbstickClickAction != XR_NULL_HANDLE) xrDestroyAction(m_thumbstickClickAction);
    if (m_primaryButtonAction != XR_NULL_HANDLE) xrDestroyAction(m_primaryButtonAction);
    if (m_secondaryButtonAction != XR_NULL_HANDLE) xrDestroyAction(m_secondaryButtonAction);
    if (m_menuButtonAction != XR_NULL_HANDLE) xrDestroyAction(m_menuButtonAction);
    if (m_hapticAction != XR_NULL_HANDLE) xrDestroyAction(m_hapticAction);

    m_aimPoseAction = XR_NULL_HANDLE;
    m_gripPoseAction = XR_NULL_HANDLE;
    m_triggerAction = XR_NULL_HANDLE;
    m_squeezeAction = XR_NULL_HANDLE;
    m_thumbstickAction = XR_NULL_HANDLE;
    m_thumbstickClickAction = XR_NULL_HANDLE;
    m_primaryButtonAction = XR_NULL_HANDLE;
    m_secondaryButtonAction = XR_NULL_HANDLE;
    m_menuButtonAction = XR_NULL_HANDLE;
    m_hapticAction = XR_NULL_HANDLE;

    if (m_actionSet != XR_NULL_HANDLE) {
        xrDestroyActionSet(m_actionSet);
        m_actionSet = XR_NULL_HANDLE;
    }

    m_session = XR_NULL_HANDLE;
    m_instance = XR_NULL_HANDLE;
    m_runtimeName.clear();
    m_activeInteractionProfiles[0] = "<none>";
    m_activeInteractionProfiles[1] = "<none>";
    m_activeNaturalBarrelPitchDeg[0] = -45.0f;
    m_activeNaturalBarrelPitchDeg[1] = -45.0f;
    m_syncCounter = 0;
}

} // namespace bf1vr::xr

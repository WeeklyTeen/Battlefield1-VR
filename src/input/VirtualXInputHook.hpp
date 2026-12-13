#pragma once
#include <cstdint>

namespace bf1vr::input {

inline constexpr uint16_t kXInputBtnDpadUp        = 0x0001;
inline constexpr uint16_t kXInputBtnDpadDown      = 0x0002;
inline constexpr uint16_t kXInputBtnDpadLeft      = 0x0004;
inline constexpr uint16_t kXInputBtnDpadRight     = 0x0008;
inline constexpr uint16_t kXInputBtnStart         = 0x0010;
inline constexpr uint16_t kXInputBtnBack          = 0x0020;
inline constexpr uint16_t kXInputBtnLeftThumb     = 0x0040;
inline constexpr uint16_t kXInputBtnRightThumb    = 0x0080;
inline constexpr uint16_t kXInputBtnLeftShoulder  = 0x0100;
inline constexpr uint16_t kXInputBtnRightShoulder = 0x0200;
inline constexpr uint16_t kXInputBtnA             = 0x1000;
inline constexpr uint16_t kXInputBtnB             = 0x2000;
inline constexpr uint16_t kXInputBtnX             = 0x4000;
inline constexpr uint16_t kXInputBtnY             = 0x8000;

struct VirtualGamepadFrameState {
    bool enabled = false;        // When true, pad 0 reports connected Xbox 360/One controller
    uint16_t heldButtons = 0;    // Continuous held XINPUT_GAMEPAD_* bitmask
    float leftTrigger = 0.0f;    // [0.0 .. 1.0] -> 0..255
    float rightTrigger = 0.0f;   // [0.0 .. 1.0] -> 0..255
    float thumbLX = 0.0f;        // [-1.0 .. 1.0] -> -32767..32767
    float thumbLY = 0.0f;        // [-1.0 .. 1.0] -> -32767..32767
    float thumbRX = 0.0f;        // [-1.0 .. 1.0] -> -32767..32767
    float thumbRY = 0.0f;        // [-1.0 .. 1.0] -> -32767..32767
};

class VirtualXInputHook {
public:
    static VirtualXInputHook& Instance() noexcept;

    bool Initialize() noexcept;
    void Shutdown() noexcept;
    bool IsInstalled() const noexcept;

    // True when installed, enabled, and BF1 has polled XInputGetState(0) within the last 0.50s
    bool IsActivelyPolledByEngine() const noexcept;
    uint64_t GetTotalPollCount() const noexcept;

    // Update continuous virtual controller state and advance pulse timers (called once per VR frame on TID_Dx)
    void UpdateFrameState(const VirtualGamepadFrameState& state, float dtSeconds) noexcept;

    // Enqueue a guaranteed multi-poll + minimum-duration button press on virtual pad 0.
    // Button remains pressed until BOTH (enginePollsObserved >= minEnginePolls) AND (remainingSeconds <= 0.0f).
    void QueueButtonPulse(uint16_t buttonMask, uint32_t minEnginePolls = 4, float minDurationSeconds = 0.070f) noexcept;

    // Clear all held buttons, axes, triggers, and queued pulses
    void ClearAllInputs(bool keepConnected = true) noexcept;

    // Latest rumble values written by BF1 via XInputSetState(0, ...) in [0.0 .. 1.0]
    void GetLatestRumble(float& outLowFreqLeft, float& outHighFreqRight) const noexcept;

    static int16_t FloatToThumbShort(float v) noexcept;
    static uint8_t FloatToTriggerByte(float v) noexcept;

private:
    VirtualXInputHook() = default;
    ~VirtualXInputHook() = default;
    VirtualXInputHook(const VirtualXInputHook&) = delete;
    VirtualXInputHook& operator=(const VirtualXInputHook&) = delete;
};

} // namespace bf1vr::input

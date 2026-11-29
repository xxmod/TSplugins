#pragma once

#include <array>
#include <cstdint>

namespace ts3steam {

/// 可测试的纯逻辑空闲时间追踪器（统一追踪键鼠与手柄最后活动时间）
class IdleTracker {
public:
    explicit IdleTracker(uint64_t initial_now_ms = 0)
        : last_activity_ms_(initial_now_ms) {}

    void Reset(uint64_t now_ms);

    /// 每次周期检查时传入：当前单调时间戳、系统键鼠空闲毫秒数、以及本次周期内是否检测到手柄输入
    void Observe(uint64_t now_ms, uint64_t kbd_mouse_idle_ms, bool gamepad_active);

    uint64_t GetIdleMs(uint64_t now_ms) const;
    bool IsIdleAtLeast(uint64_t now_ms, uint64_t threshold_ms) const;

private:
    uint64_t last_activity_ms_ = 0;
};

/// Windows 平台空闲监控器（聚合鼠标、键盘与 XInput/DirectInput 手柄输入）
class SystemIdleMonitor {
public:
    SystemIdleMonitor();
    ~SystemIdleMonitor();

    SystemIdleMonitor(const SystemIdleMonitor&) = delete;
    SystemIdleMonitor& operator=(const SystemIdleMonitor&) = delete;

    void Reset();

    /// 检查键鼠与手柄是否均已连续无操作达到 minutes 分钟
    bool IsIdleForMinutes(uint32_t minutes);

private:
    bool PollGamepadActivity();
    void EnsureXInputLoaded();

    struct JoySnapshot {
        bool initialized = false;
        uint32_t buttons = 0;
        uint32_t pov = 0;
        uint32_t x = 0;
        uint32_t y = 0;
        uint32_t z = 0;
        uint32_t r = 0;
    };

    IdleTracker tracker_;
    bool xinput_load_attempted_ = false;
    void* xinput_module_ = nullptr; // HMODULE
    void* xinput_get_state_ = nullptr;

    std::array<bool, 4> xinput_init_{};
    std::array<uint32_t, 4> last_xinput_packet_{};
    std::array<JoySnapshot, 2> joy_snapshots_{};
};

} // namespace ts3steam

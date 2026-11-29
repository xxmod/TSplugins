#include "idle_detector.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <mmsystem.h>
#endif

namespace ts3steam {

namespace {

#ifdef _WIN32
struct XInputGamepad {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};

struct XInputState {
    DWORD dwPacketNumber;
    XInputGamepad Gamepad;
};

using XInputGetStateFn = DWORD(WINAPI*)(DWORD dwUserIndex, XInputState* pState);

constexpr uint32_t kAnalogDeadzoneDelta = 4096u;

uint32_t AbsDiffU32(uint32_t a, uint32_t b) {
    return a >= b ? (a - b) : (b - a);
}
#endif

} // namespace

void IdleTracker::Reset(uint64_t now_ms) {
    last_activity_ms_ = now_ms;
}

void IdleTracker::Observe(uint64_t now_ms, uint64_t kbd_mouse_idle_ms, bool gamepad_active) {
    if (now_ms < last_activity_ms_) {
        last_activity_ms_ = now_ms;
    }

    if (gamepad_active) {
        last_activity_ms_ = now_ms;
        return;
    }

    const uint64_t km_last = (kbd_mouse_idle_ms <= now_ms) ? (now_ms - kbd_mouse_idle_ms) : 0;
    if (km_last > last_activity_ms_) {
        last_activity_ms_ = km_last;
    }
}

uint64_t IdleTracker::GetIdleMs(uint64_t now_ms) const {
    return now_ms >= last_activity_ms_ ? (now_ms - last_activity_ms_) : 0;
}

bool IdleTracker::IsIdleAtLeast(uint64_t now_ms, uint64_t threshold_ms) const {
    return threshold_ms > 0 && GetIdleMs(now_ms) >= threshold_ms;
}

SystemIdleMonitor::SystemIdleMonitor() {
#ifdef _WIN32
    tracker_.Reset(GetTickCount64());
#endif
}

SystemIdleMonitor::~SystemIdleMonitor() {
#ifdef _WIN32
    if (xinput_module_) {
        FreeLibrary(static_cast<HMODULE>(xinput_module_));
        xinput_module_ = nullptr;
        xinput_get_state_ = nullptr;
    }
#endif
}

void SystemIdleMonitor::Reset() {
#ifdef _WIN32
    tracker_.Reset(GetTickCount64());
#endif
}

void SystemIdleMonitor::EnsureXInputLoaded() {
#ifdef _WIN32
    if (xinput_load_attempted_) {
        return;
    }
    xinput_load_attempted_ = true;

    HMODULE mod = LoadLibraryW(L"xinput1_4.dll");
    if (!mod) {
        mod = LoadLibraryW(L"xinput9_1_0.dll");
    }
    if (!mod) {
        return;
    }

    FARPROC proc = GetProcAddress(mod, "XInputGetState");
    if (!proc) {
        FreeLibrary(mod);
        return;
    }

    xinput_module_ = mod;
    xinput_get_state_ = reinterpret_cast<void*>(proc);
#endif
}

bool SystemIdleMonitor::PollGamepadActivity() {
    bool active = false;
#ifdef _WIN32
    EnsureXInputLoaded();
    if (xinput_get_state_) {
        auto fn = reinterpret_cast<XInputGetStateFn>(xinput_get_state_);
        for (DWORD i = 0; i < 4; ++i) {
            XInputState state{};
            if (fn(i, &state) == ERROR_SUCCESS) {
                if (!xinput_init_[i]) {
                    xinput_init_[i] = true;
                    last_xinput_packet_[i] = state.dwPacketNumber;
                } else if (last_xinput_packet_[i] != state.dwPacketNumber) {
                    last_xinput_packet_[i] = state.dwPacketNumber;
                    active = true;
                }
            } else {
                xinput_init_[i] = false;
            }
        }
    }

    for (UINT j = 0; j < 2; ++j) {
        JOYINFOEX info{};
        info.dwSize = sizeof(info);
        info.dwFlags = JOY_RETURNALL;
        if (joyGetPosEx(JOYSTICKID1 + j, &info) == JOYERR_NOERROR) {
            auto& snap = joy_snapshots_[j];
            if (!snap.initialized) {
                snap.initialized = true;
                snap.buttons = info.dwButtons;
                snap.pov = info.dwPOV;
                snap.x = info.dwXpos;
                snap.y = info.dwYpos;
                snap.z = info.dwZpos;
                snap.r = info.dwRpos;
            } else {
                const bool changed =
                    snap.buttons != info.dwButtons ||
                    snap.pov != info.dwPOV ||
                    AbsDiffU32(snap.x, info.dwXpos) > kAnalogDeadzoneDelta ||
                    AbsDiffU32(snap.y, info.dwYpos) > kAnalogDeadzoneDelta ||
                    AbsDiffU32(snap.z, info.dwZpos) > kAnalogDeadzoneDelta ||
                    AbsDiffU32(snap.r, info.dwRpos) > kAnalogDeadzoneDelta;
                if (changed) {
                    snap.buttons = info.dwButtons;
                    snap.pov = info.dwPOV;
                    snap.x = info.dwXpos;
                    snap.y = info.dwYpos;
                    snap.z = info.dwZpos;
                    snap.r = info.dwRpos;
                    active = true;
                }
            }
        } else {
            joy_snapshots_[j].initialized = false;
        }
    }
#endif
    return active;
}

bool SystemIdleMonitor::IsIdleForMinutes(uint32_t minutes) {
    if (minutes == 0) {
        return false;
    }
#ifdef _WIN32
    const uint64_t now_ms = GetTickCount64();

    uint64_t km_idle_ms = 0;
    LASTINPUTINFO lii{};
    lii.cbSize = sizeof(lii);
    if (GetLastInputInfo(&lii)) {
        // 使用无符号 32 位差值，安全处理 GetTickCount 49.7 天回绕
        km_idle_ms = static_cast<uint32_t>(GetTickCount() - lii.dwTime);
    }

    const bool gamepad_active = PollGamepadActivity();
    tracker_.Observe(now_ms, km_idle_ms, gamepad_active);

    const uint64_t threshold_ms = static_cast<uint64_t>(minutes) * 60ull * 1000ull;
    return tracker_.IsIdleAtLeast(now_ms, threshold_ms);
#else
    return false;
#endif
}

} // namespace ts3steam

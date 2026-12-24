#pragma once

#include <windows.h>
#include <timeapi.h>

#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif

namespace tv {

inline void allowHighTimerResolution() noexcept {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    state.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
}

class ScopedTimerResolution {
    UINT periodMs_ = 0;
public:
    explicit ScopedTimerResolution(UINT periodMs = 1) noexcept {
        allowHighTimerResolution();
        if (timeBeginPeriod(periodMs) == TIMERR_NOERROR) {
            periodMs_ = periodMs;
        }
    }
    ~ScopedTimerResolution() {
        if (periodMs_ != 0) timeEndPeriod(periodMs_);
    }
    ScopedTimerResolution(const ScopedTimerResolution&) = delete;
    ScopedTimerResolution& operator=(const ScopedTimerResolution&) = delete;
};

} // namespace tv

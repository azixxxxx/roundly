#pragma once

#include "roundly_ipc.h"

#include <cstdint>

namespace roundly::tap {

// FIX-LIVE-2: pure decision gate used by apply_current_config_on_ui_thread.
// A disabled config (including a fresh TAP that never received SetConfig) must
// run the reset/flush path; an enabled config on a healthy tree must proceed
// to styling instead of falling into the reset/flush cycle.
enum class TapConfigApplyAction : uint32_t {
    ResetDisabled = 0,
    HoldObservation = 1,
    Apply = 2
};

inline TapConfigApplyAction decide_tap_config_apply(
    uint32_t enabled,
    const RoundlyRoleHealthPayload& health) noexcept {
    if (enabled == 0u) return TapConfigApplyAction::ResetDisabled;
    if (health.observationOnly != 0u && health.stylingAllowed == 0u) {
        return TapConfigApplyAction::HoldObservation;
    }
    return TapConfigApplyAction::Apply;
}

} // namespace roundly::tap

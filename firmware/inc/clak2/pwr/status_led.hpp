#pragma once

#include <cstdint>

#include "clak2/bsp/board_config.hpp"
#include "clak2/common.hpp"

/// @file status_led.hpp
/// @brief Status LED (`DAC2_OUT1` / `PA6`) brightness policy for CLAK2.

namespace clak2::pwr {

/// @brief `DAC2_OUT1` (`PA6`) 12-bit status LED brightness levels.
inline constexpr uint16_t kLedOff = 0U;
inline constexpr uint16_t kLedSuspend = 128U;
inline constexpr uint16_t kLedBootPulseLow = 512U;
inline constexpr uint16_t kLedBootPulseHigh = 1536U;
inline constexpr uint16_t kLedReady = 1024U;
inline constexpr uint16_t kLedStreaming = 3072U;
inline constexpr uint16_t kLedFaultHigh =
    static_cast<uint16_t>(bsp::kDac2LedFullScale);
inline constexpr uint32_t kLedBlinkPeriodMs = 250U;

/// @brief Maps power/USB/mute state and uptime into a 12-bit status LED level.
[[nodiscard]] constexpr uint16_t
ComputeStatusLedBrightness(PowerState state, bool usb_suspended,
                           bool host_muted, uint32_t now_ms) noexcept {
  const bool blink_high = ((now_ms / kLedBlinkPeriodMs) & 1U) != 0U;
  if (IsFaultState(state)) {
    return blink_high ? kLedFaultHigh : kLedOff;
  }
  if (usb_suspended) {
    return kLedSuspend;
  }
  switch (state) {
  case PowerState::kBoot:
    return kLedOff;
  case PowerState::kRailsStabilizing:
    return blink_high ? kLedBootPulseHigh : kLedBootPulseLow;
  case PowerState::kSystemReady:
    return kLedReady;
  case PowerState::kStreamingPlaying:
    return host_muted ? kLedReady : kLedStreaming;
  default:
    return kLedOff;
  }
}

} // namespace clak2::pwr

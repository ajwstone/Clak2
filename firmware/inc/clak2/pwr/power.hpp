#pragma once

#include <concepts>
#include <cstdint>

/// @file power.hpp
/// @brief Power hardware concept for CLAK2.

namespace clak2::pwr {

/// @brief Contract for analog rail, DAC mute, fault comparator, and LED
/// hardware.
template <typename T>
concept PowerHardware =
    requires(T hw, const T chw, bool flag, uint16_t code_12bit) {
      { hw.SetRailPwrSv(flag) } noexcept -> std::same_as<void>;
      { hw.SetRailEn(flag) } noexcept -> std::same_as<void>;
      { hw.SetDacXsmt(flag) } noexcept -> std::same_as<void>;
      { hw.ArmComparators() } noexcept -> std::same_as<void>;
      { hw.DisarmComparators() } noexcept -> std::same_as<void>;
      { chw.IsRailsGood() } noexcept -> std::same_as<bool>;
      { hw.EmergencyShutdown() } noexcept -> std::same_as<void>;
      { hw.SetLedBrightness(code_12bit) } noexcept -> std::same_as<void>;
    };

} // namespace clak2::pwr

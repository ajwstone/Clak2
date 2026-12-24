#pragma once

#include <concepts>
#include <cstdint>
#include <expected>

/// @file adc.hpp
/// @brief Portable ADC driver concept and error codes for CLAK2 potentiometer
/// sampling.

namespace clak2::pal {

/// @brief ADC initialization and sampling error codes.
enum class AdcError : uint8_t {
  kCalibrationFailed,
  kNotReady,
  kDmaStartFailed,
  kOverrun,
};

/// @brief Concept for circular/timer-triggered ADC sampling drivers.
template <typename T>
concept AdcDriver = requires(T &adc, const T &cadc) {
  { adc.Start() } noexcept -> std::same_as<std::expected<void, AdcError>>;
  { adc.Stop() } noexcept -> std::same_as<void>;
  { cadc.ReadLatestRaw() } noexcept -> std::same_as<uint16_t>;
  { cadc.IsRunning() } noexcept -> std::same_as<bool>;
};

} // namespace clak2::pal

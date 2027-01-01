#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>

/// @file fast_math.hpp
/// @brief Bit-exact IEEE-754 finite/NaN helpers and compact single-precision
/// exp10f().

namespace clak2::dsp::fast_math {

/// @brief Bit-exact IEEE-754 finite check (normal, subnormal, zero).
/// Immune to compiler -ffast-math and -ffinite-math-only optimizations.
[[nodiscard]] constexpr bool is_finite(float x) noexcept {
  return (std::bit_cast<uint32_t>(x) & 0x7F800000U) != 0x7F800000U;
}

/// @brief Bit-exact IEEE-754 NaN check.
/// Immune to compiler -ffast-math and -ffinite-math-only optimizations.
[[nodiscard]] constexpr bool is_nan(float x) noexcept {
  const auto bits = std::bit_cast<uint32_t>(x);
  return (bits & 0x7F800000U) == 0x7F800000U && (bits & 0x007FFFFFU) != 0U;
}

/// @brief Bit-exact IEEE-754 sanitization returning fallback on NaN/Inf.
[[nodiscard]] constexpr float
sanitize_non_finite(float x, float fallback = 0.0f) noexcept {
  return is_finite(x) ? x : fallback;
}

/// @brief Base-10 exponential `10^x` via `std::expf(x * ln(10))`.
/// Reuses `expf` already linked for filter coefficients and avoids pulling
/// general-purpose `powf`/`scalbnf` (~1.6 KB) into Flash and ITCM.
[[nodiscard]] inline float exp10f(float x) noexcept {
  return std::expf(x * std::numbers::ln10_v<float>);
}

} // namespace clak2::dsp::fast_math

namespace clak2::dsp {
using fast_math::exp10f;
using fast_math::is_finite;
using fast_math::is_nan;
using fast_math::sanitize_non_finite;
} // namespace clak2::dsp

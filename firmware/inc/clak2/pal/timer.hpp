#pragma once

#include <concepts>
#include <cstdint>

/// @file timer.hpp
/// @brief Portable monotonic millisecond timer concept and wrap-safe elapsed
/// helper for CLAK2.

namespace clak2::pal {

/// @brief Wrap-safe unsigned comparison returning true once `duration_ms` has
/// elapsed since `start_ms`.
[[nodiscard]] constexpr bool HasElapsedMs(uint32_t now_ms, uint32_t start_ms,
                                          uint32_t duration_ms) noexcept {
  return (now_ms - start_ms) >= duration_ms;
}

/// @brief Concept for monotonic millisecond system timer backends.
template <typename T>
concept SystemTimer = requires(T &timer, const T &ctimer, uint32_t ms) {
  { ctimer.GetTickMs() } noexcept -> std::same_as<uint32_t>;
  { timer.DelayMs(ms) } noexcept -> std::same_as<void>;
};

} // namespace clak2::pal

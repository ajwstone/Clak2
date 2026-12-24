#pragma once

#include <cstdint>

#include "clak2/pal/watchdog.hpp"

/// @file watchdog.hpp
/// @brief STM32H7B0VBT6 Independent Watchdog (IWDG1) driver and portable
/// reload helper.

namespace clak2::target::stm32h7 {

inline constexpr uint32_t kIwdgLsiHz = 32'000U;
inline constexpr uint32_t kIwdgPrescaler = 32U;
inline constexpr uint32_t kIwdgMaxReload = 0x0FFFU;

/// @brief Computes a 12-bit IWDG reload value clamped to `[1, kIwdgMaxReload]`
/// without 32-bit multiplication overflow.
[[nodiscard]] constexpr uint32_t
ComputeIwdgReload(uint32_t timeout_ms) noexcept {
  if (timeout_ms == 0U) {
    return 1U;
  }
  constexpr uint64_t kTickHz = kIwdgLsiHz / kIwdgPrescaler;
  const uint64_t ticks =
      (static_cast<uint64_t>(timeout_ms) * kTickHz) / 1000ULL;
  if (ticks < 1ULL) {
    return 1U;
  }
  if (ticks > static_cast<uint64_t>(kIwdgMaxReload)) {
    return kIwdgMaxReload;
  }
  return static_cast<uint32_t>(ticks);
}

/// @brief Independent watchdog driver implementing `pal::WatchdogDriver`.
class Stm32H7Watchdog {
public:
  Stm32H7Watchdog() noexcept = default;
  Stm32H7Watchdog(const Stm32H7Watchdog &) = delete;
  Stm32H7Watchdog &operator=(const Stm32H7Watchdog &) = delete;
  Stm32H7Watchdog(Stm32H7Watchdog &&) = delete;
  Stm32H7Watchdog &operator=(Stm32H7Watchdog &&) = delete;

  /// @brief Starts `IWDG1` with a `/32` prescaler and clamped reload for
  /// `timeout_ms`.
  bool Start(uint32_t timeout_ms) noexcept;

  /// @brief Reloads `IWDG1` to prevent reset.
  void Feed() noexcept;

  /// @brief Returns true if `Start()` completed successfully.
  [[nodiscard]] bool IsStarted() const noexcept;

private:
  bool started_{false};
};

static_assert(pal::WatchdogDriver<Stm32H7Watchdog>);

} // namespace clak2::target::stm32h7

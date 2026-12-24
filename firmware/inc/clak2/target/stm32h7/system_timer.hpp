#pragma once

#include <cstdint>

#include "clak2/pal/timer.hpp"

/// @file system_timer.hpp
/// @brief STM32H7B0VBT6 SysTick 1 ms monotonic system timer driver.

namespace clak2::target::stm32h7 {

/// @brief SysTick-backed monotonic millisecond timer implementing
/// `pal::SystemTimer`.
class Stm32H7SystemTimer {
public:
  Stm32H7SystemTimer() noexcept = default;
  Stm32H7SystemTimer(const Stm32H7SystemTimer &) = delete;
  Stm32H7SystemTimer &operator=(const Stm32H7SystemTimer &) = delete;
  Stm32H7SystemTimer(Stm32H7SystemTimer &&) = delete;
  Stm32H7SystemTimer &operator=(Stm32H7SystemTimer &&) = delete;

  /// @brief Configures SysTick for 1 kHz ticks and sets `SysTick_IRQn`
  /// priority.
  void Initialize(uint32_t sysclk_hz) noexcept;

  /// @brief Increments the monotonic 1 ms tick counter from `SysTick_Handler`.
  static void OnSysTickIsr() noexcept;

  /// @brief Returns the current monotonic millisecond tick count.
  [[nodiscard]] uint32_t GetTickMs() const noexcept;

  /// @brief Blocks for `ms` milliseconds using `WaitForInterrupt()`.
  void DelayMs(uint32_t ms) const noexcept;
};

static_assert(pal::SystemTimer<Stm32H7SystemTimer>);

} // namespace clak2::target::stm32h7

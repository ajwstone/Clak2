#pragma once

#include <cstdint>

#include "clak2/pal/nvic.hpp"

/// @file nvic.hpp
/// @brief STM32H7B0VBT6 CMSIS NVIC priority grouping and BASEPRI driver.

namespace clak2::target::stm32h7 {

/// @brief Static NVIC controller backend implementing `pal::NvicDriver`.
class Stm32H7Nvic {
public:
  Stm32H7Nvic() = delete;
  Stm32H7Nvic(const Stm32H7Nvic &) = delete;
  Stm32H7Nvic &operator=(const Stm32H7Nvic &) = delete;
  Stm32H7Nvic(Stm32H7Nvic &&) = delete;
  Stm32H7Nvic &operator=(Stm32H7Nvic &&) = delete;

  /// @brief Configures NVIC Priority Group 4 (PRIGROUP = 3: 4 preemption bits,
  /// 0 subpriority bits).
  static void ConfigureGrouping() noexcept;

  /// @brief Sets preemption priority for the given logical IRQ.
  static void SetPriority(pal::IrqId irq, uint8_t prio) noexcept;

  /// @brief Enables the given peripheral IRQ (SysTick is ignored).
  static void EnableIrq(pal::IrqId irq) noexcept;

  /// @brief Disables the given peripheral IRQ (SysTick is ignored).
  static void DisableIrq(pal::IrqId irq) noexcept;

  /// @brief Returns the current BASEPRI register value.
  [[nodiscard]] static uint32_t GetBasepri() noexcept;

  /// @brief Writes BASEPRI unconditionally and issues an instruction barrier.
  static void SetBasepri(uint32_t val) noexcept;

  /// @brief Raises BASEPRI threshold via BASEPRI_MAX and issues an ISB.
  static void SetBasepriMax(uint32_t val) noexcept;
};

static_assert(pal::NvicDriver<Stm32H7Nvic>);

} // namespace clak2::target::stm32h7

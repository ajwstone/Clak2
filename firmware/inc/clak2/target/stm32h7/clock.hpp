#pragma once

/// @file clock.hpp
/// @brief STM32H7B0VBT6 system clock tree and VREFBUF driver.

namespace clak2::target::stm32h7 {

/// @brief Static clock-tree and VREFBUF controller.
class Stm32H7Clock {
public:
  Stm32H7Clock() = delete;
  Stm32H7Clock(const Stm32H7Clock &) = delete;
  Stm32H7Clock &operator=(const Stm32H7Clock &) = delete;
  Stm32H7Clock(Stm32H7Clock &&) = delete;
  Stm32H7Clock &operator=(Stm32H7Clock &&) = delete;

  /// @brief Configures VOS2 LDO, Flash latency, LSI, HSE bypass, PLL1/PLL3,
  /// bus prescalers, peripheral kernel clock muxes, and VREFBUF.
  static void InitializeSystemClocks() noexcept;
};

} // namespace clak2::target::stm32h7

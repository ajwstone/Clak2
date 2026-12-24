#pragma once

#include <cstdint>

/// @file clock.hpp
/// @brief STM32H7B0VBT6 system clock tree, VREFBUF, safe boot GPIO, and UID
/// driver.

namespace clak2::target::stm32h7 {

/// @brief 96-bit STM32 device unique identifier.
struct Uid96 {
  uint32_t w0{0U};
  uint32_t w1{0U};
  uint32_t w2{0U};

  [[nodiscard]] constexpr bool
  operator==(const Uid96 &) const noexcept = default;
};

/// @brief Static clock-tree, VREFBUF, safe boot GPIO, and UID controller.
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

  /// @brief Enables GPIO ports A..E, H and initializes safe boot pin levels
  /// and analog/input pin modes before peripheral bring-up.
  static void InitializeSafeBootGpios() noexcept;

  /// @brief Reads the 96-bit unique device ID from `UID_BASE` (or deterministic
  /// host stub).
  [[nodiscard]] static Uid96 ReadUid() noexcept;
};

} // namespace clak2::target::stm32h7

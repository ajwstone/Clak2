#pragma once

#include <cstdint>

#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/platform.hpp"
#include "clak2/pwr/power.hpp"

/// @file power.hpp
/// @brief STM32H7B0VBT6 analog rail sequencing, DAC1/DAC2, COMP1/COMP2, and
/// DTS thermal fault protection driver.

namespace clak2::target::stm32h7 {

/// @brief Computes DTS threshold sample count for a target temperature
/// (Celsius) in PCLK reference mode (`TS1_SMP_TIME` cycles).
[[nodiscard]] constexpr uint32_t
ComputeDtsThresholdSamples(int32_t target_temp_c, uint32_t pclk_hz,
                           uint32_t smp_cycles, int32_t t0_deg,
                           int32_t t0_freq_hz, int32_t ramp_coeff) noexcept {
  if (pclk_hz == 0U || smp_cycles == 0U || ramp_coeff == 0) {
    return 0U;
  }
  const int32_t freq = t0_freq_hz + ((target_temp_c - t0_deg) * ramp_coeff);
  if (freq <= 0) {
    return 0U;
  }
  const uint64_t num =
      static_cast<uint64_t>(pclk_hz) * static_cast<uint64_t>(smp_cycles);
  const uint64_t res = num / static_cast<uint64_t>(freq);
  return (res > 0xFFFFULL) ? 0xFFFFU : static_cast<uint32_t>(res);
}

/// @brief STM32H7B0 power rail, comparator, LED DAC, and DTS driver
/// implementing `pwr::PowerHardware`.
class Stm32H7PowerHardware {
public:
  Stm32H7PowerHardware() noexcept = default;

  Stm32H7PowerHardware(const Stm32H7PowerHardware &) = delete;
  Stm32H7PowerHardware &operator=(const Stm32H7PowerHardware &) = delete;
  Stm32H7PowerHardware(Stm32H7PowerHardware &&) = delete;
  Stm32H7PowerHardware &operator=(Stm32H7PowerHardware &&) = delete;

  /// @brief Enables analog/GPIO peripheral clocks and configures DAC1 internal
  /// rail references, DAC2 LED output, COMP1/COMP2 (with EXTI masked), and DTS
  /// thermal thresholds.
  void InitializeAnalogAndMonitoring() noexcept;

  /// @brief Drives `RAIL_PWR_SV` (`PE3`) atomically via `GPIOE->BSRR`.
  void SetRailPwrSv(bool level) noexcept;

  /// @brief Drives `RAIL_EN` (`PE2`) atomically via `GPIOE->BSRR`.
  void SetRailEn(bool enabled) noexcept;

  /// @brief Drives `DAC_XSMT` (`PD9`) atomically via `GPIOD->BSRR`.
  void SetDacXsmt(bool unmuted) noexcept;

  /// @brief Enables `COMP1`/`COMP2`, clears pending EXTI 20/21 flags, enables
  /// falling-edge triggers and IMR1, and enables `COMP_IRQn` at Priority 0.
  void ArmComparators() noexcept;

  /// @brief Disables `COMP_IRQn` and clears its pending NVIC flag, masks EXTI
  /// 20/21 in `EXTI->IMR1`, and clears pending EXTI flags.
  void DisarmComparators() noexcept;

  /// @brief Returns true when both `COMP1` and `COMP2` outputs read HIGH.
  CLAK2_ITCMFUNC [[nodiscard]] bool IsRailsGood() const noexcept;

  /// @brief Immediately pulls `RAIL_EN` and `DAC_XSMT` LOW via atomic `BSRR`.
  void EmergencyShutdown() noexcept {
    bsp::pins::ExecuteEmergencyRailShutdown();
    bsp::pins::ExecuteEmergencyHardwareMute();
  }

  /// @brief Clears pending `COMP1`/`COMP2` EXTI lines 20 and 21 (`EXTI->PR1`).
  CLAK2_ITCMFUNC static void ClearCompExtiFlags() noexcept;

  /// @brief Clears all synchronous and asynchronous DTS interrupt flags.
  static void ClearDtsFlags() noexcept;

  /// @brief Disables DTS interrupt generation after latching a thermal fault.
  static void DisableDtsInterrupts() noexcept;

  /// @brief Updates `DAC2` channel 1 (`PA6`) 12-bit LED brightness code.
  void SetLedBrightness(uint16_t code_12bit) noexcept;
};

static_assert(pwr::PowerHardware<Stm32H7PowerHardware>);

} // namespace clak2::target::stm32h7

#pragma once

#include <cstdint>
#include <expected>

#include "clak2/bsp/board_config.hpp"
#include "clak2/pal/adc.hpp"

/// @file adc.hpp
/// @brief STM32H7B0VBT6 OPAMP1 + ADC1 + TIM6 + DMA1_Stream0 potentiometer
/// sampler.

namespace clak2::target::stm32h7 {

/// @brief Timer-paced OPAMP1/ADC1/DMA1_Stream0 driver implementing
/// `pal::AdcDriver`.
class Stm32H7VolumeAdc {
public:
  static constexpr uint32_t kTim6Prescaler = 12287U;
  static constexpr uint32_t kTim6AutoReload = 99U;

  static_assert((2U * bsp::kApbFrequencyHz) /
                        ((kTim6Prescaler + 1U) * (kTim6AutoReload + 1U)) ==
                    bsp::kTim6TriggerHz,
                "TIM6 trigger rate must equal exactly 100.000 Hz");

  Stm32H7VolumeAdc() noexcept = default;
  Stm32H7VolumeAdc(const Stm32H7VolumeAdc &) = delete;
  Stm32H7VolumeAdc &operator=(const Stm32H7VolumeAdc &) = delete;
  Stm32H7VolumeAdc(Stm32H7VolumeAdc &&) = delete;
  Stm32H7VolumeAdc &operator=(Stm32H7VolumeAdc &&) = delete;

  /// @brief Initializes OPAMP1 follower, calibrates ADC1 (16-bit, 64x
  /// oversampling), configures DMA1_Stream0/DMAMUX1 ch0, and configures TIM6.
  void Initialize() noexcept;

  /// @brief Starts DMA1_Stream0, ADC1 regular conversion, and TIM6 TRGO pacing.
  [[nodiscard]] std::expected<void, pal::AdcError> Start() noexcept;

  /// @brief Stops TIM6, ADC1, and DMA1_Stream0 cleanly.
  void Stop() noexcept;

  /// @brief Reads the latest 16-bit oversampled ADC code from Non-Cacheable
  /// AHB SRAM.
  [[nodiscard]] uint16_t ReadLatestRaw() const noexcept;

  /// @brief Returns true while TIM6-triggered ADC1 DMA sampling is active.
  [[nodiscard]] bool IsRunning() const noexcept;

  /// @brief Clears DMA1_Stream0 error flags only.
  static void OnDma1Stream0Isr() noexcept;

private:
  bool initialized_{false};
  bool calibration_ok_{false};
  bool running_{false};
};

static_assert(pal::AdcDriver<Stm32H7VolumeAdc>);

} // namespace clak2::target::stm32h7

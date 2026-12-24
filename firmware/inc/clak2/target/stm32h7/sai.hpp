#pragma once

#include <expected>

#include "clak2/bsp/board_config.hpp"
#include "clak2/common.hpp"
#include "clak2/pal/sai.hpp"

/// @file sai.hpp
/// @brief STM32H7B0VBT6 SAI2_Block_A Master TX driver (PD11..13, PE0 AF10).

namespace clak2::target::stm32h7 {

/// @brief SAI2_Block_A Master I2S TX peripheral driver implementing
/// `pal::SaiTxPeripheral`.
class Stm32H7Sai2Tx {
public:
  static constexpr uint32_t kSaiMckDiv48k =
      bsp::kSaiKernelClockHz / (kAudioSampleRate48k * 256U);
  static constexpr uint32_t kSaiMckDiv96k =
      bsp::kSaiKernelClockHz / (kAudioSampleRate96k * 256U);
  static_assert(kSaiMckDiv48k == 4U,
                "SAI2 MCLK divider must equal 4 for 49.152 MHz -> 12.288 MHz");
  static_assert(kSaiMckDiv96k == 2U,
                "SAI2 MCLK divider must equal 2 for 49.152 MHz -> 24.576 MHz");
  static_assert((kSaiMckDiv48k % 2U) == 0U && (kSaiMckDiv96k % 2U) == 0U,
                "SAI2 MCKDIV must be even for 50% MCLK duty cycle");

  Stm32H7Sai2Tx() noexcept = default;
  Stm32H7Sai2Tx(const Stm32H7Sai2Tx &) = delete;
  Stm32H7Sai2Tx &operator=(const Stm32H7Sai2Tx &) = delete;
  Stm32H7Sai2Tx(Stm32H7Sai2Tx &&) = delete;
  Stm32H7Sai2Tx &operator=(Stm32H7Sai2Tx &&) = delete;

  /// @brief Enables GPIOD/GPIOE/SAI2 clocks, configures PD11..13 and PE0 as
  /// AF10, and enables `SAI2_IRQn`.
  void InitializePinsAndClock() noexcept;

  /// @brief Configures SAI2_Block_A for 48 kHz (`MCKDIV = 4`) or 96 kHz
  /// (`MCKDIV = 2`), 32-bit stereo I2S Master TX with `MCKEN = 1`.
  [[nodiscard]] std::expected<void, pal::SaiError>
  ConfigureMasterTx(const pal::SaiAudioConfig &cfg) noexcept;

  /// @brief Enables SAI2_Block_A DMA request generation (`DMAEN`).
  void EnableDmaRequest() noexcept;

  /// @brief Disables SAI2_Block_A DMA request generation (`DMAEN`).
  void DisableDmaRequest() noexcept;

  /// @brief Enables SAI2_Block_A audio block (`SAIEN`).
  void Enable() noexcept;

  /// @brief Disables SAI2_Block_A audio block (`SAIEN`) with a bounded wait.
  void Disable() noexcept;

  /// @brief Returns true while `SAI2_Block_A` is enabled.
  [[nodiscard]] bool IsEnabled() const noexcept;

  /// @brief Clears all SAI2_Block_A status flags via `CLRFR`.
  void ClearErrorFlags() noexcept;

  /// @brief Masks `OVRUDRIE` and `WCKCFGIE` until the next
  /// `ConfigureMasterTx()` call to prevent ISR storms before recovery.
  void DisableErrorInterrupts() noexcept;

private:
  bool clock_initialized_{false};
  bool enabled_{false};
};

static_assert(pal::SaiTxPeripheral<Stm32H7Sai2Tx>);

} // namespace clak2::target::stm32h7

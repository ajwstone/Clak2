#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "clak2/pal/uart.hpp"

/// @file lpuart.hpp
/// @brief Non-blocking STM32H7B0VBT6 LPUART1 TX ring-buffer & RX FIFO driver
/// (`PB6`/`PB7` AF8, 115200 8N1) [REQ-PERIPH-04].

namespace clak2::target::stm32h7 {

/// @brief Non-copyable, immovable non-blocking LPUART1 telemetry backend.
class Stm32H7Lpuart1 {
public:
  static constexpr size_t kTxRingCapacity = 512U;
  static constexpr size_t kMaxBytesPerPump = 16U;

  Stm32H7Lpuart1() noexcept = default;

  Stm32H7Lpuart1(const Stm32H7Lpuart1 &) = delete;
  Stm32H7Lpuart1 &operator=(const Stm32H7Lpuart1 &) = delete;
  Stm32H7Lpuart1(Stm32H7Lpuart1 &&) = delete;
  Stm32H7Lpuart1 &operator=(Stm32H7Lpuart1 &&) = delete;

  /// @brief Configures GPIOB PB6/PB7 AF8 and enables LPUART1 TX/RX @ 115200
  /// 8N1 with hardware TX/RX FIFOs enabled.
  void Initialize() noexcept;

  /// @brief Atomically enqueues all bytes of `data` or none if free space is
  /// insufficient. Never blocks.
  [[nodiscard]] size_t TryEnqueue(std::span<const uint8_t> data) noexcept;

  /// @brief Drains up to kMaxBytesPerPump bytes from the software ring buffer
  /// into the LPUART1 TX FIFO without blocking.
  void PumpTx() noexcept;

  /// @brief Non-blocking single-byte read from the LPUART1 RX FIFO. Clears
  /// sticky ORE/FE/NE error flags so reception stays alive across glitches.
  [[nodiscard]] std::optional<uint8_t> TryReadByte() const noexcept;

  /// @brief Returns true if the software TX ring buffer still holds unsent
  /// bytes.
  [[nodiscard]] bool IsTxBusy() const noexcept;

  /// @brief Returns true after Initialize() has completed.
  [[nodiscard]] bool IsInitialized() const noexcept;

private:
  std::array<uint8_t, kTxRingCapacity> tx_buf_{};
  size_t tx_head_{0U};
  size_t tx_tail_{0U};
  size_t tx_count_{0U};
  bool initialized_{false};
};

static_assert(pal::UartTxDriver<Stm32H7Lpuart1>);
static_assert(pal::UartRxDriver<Stm32H7Lpuart1>);

} // namespace clak2::target::stm32h7

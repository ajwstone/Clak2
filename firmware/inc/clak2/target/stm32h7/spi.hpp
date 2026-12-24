#pragma once

#include <cstdint>
#include <expected>
#include <span>

#include "clak2/pal/spi.hpp"

/// @file spi.hpp
/// @brief STM32H7B0VBT6 SPI2 master bus driver (PB12..PB15 AF5, Mode 1).

namespace clak2::target::stm32h7 {

class Stm32H7SystemTimer;

/// @brief Bounded-timeout SPI2 master driver implementing `pal::SpiBusDriver`.
class Stm32H7Spi2Bus {
public:
  explicit constexpr Stm32H7Spi2Bus(const Stm32H7SystemTimer &timer) noexcept
      : timer_(&timer) {}

  Stm32H7Spi2Bus(const Stm32H7Spi2Bus &) = delete;
  Stm32H7Spi2Bus &operator=(const Stm32H7Spi2Bus &) = delete;
  Stm32H7Spi2Bus(Stm32H7Spi2Bus &&) = delete;
  Stm32H7Spi2Bus &operator=(Stm32H7Spi2Bus &&) = delete;

  /// @brief Enables GPIOB/SPI2 clocks, configures PB12..PB15 AF5, and
  /// initializes SPI2 in 8-bit Mode 1 master hard-NSS mode at 1.5 Mbps.
  void Initialize() noexcept;

  /// @brief Transmits `tx` bytes over SPI2 with a bounded millisecond timeout.
  [[nodiscard]] std::expected<void, pal::SpiError>
  Transmit(std::span<const uint8_t> tx, uint32_t timeout_ms) noexcept;

  /// @brief Performs a full-duplex transfer of `tx.size()` bytes with a bounded
  /// millisecond timeout.
  [[nodiscard]] std::expected<void, pal::SpiError>
  TransmitReceive(std::span<const uint8_t> tx, std::span<uint8_t> rx,
                  uint32_t timeout_ms) noexcept;

  /// @brief Returns true while an SPI2 transaction is active.
  [[nodiscard]] bool IsBusy() const noexcept;

  /// @brief Returns true when SPI2 is initialized and idle.
  [[nodiscard]] bool IsReady() const noexcept;

private:
  [[nodiscard]] std::expected<void, pal::SpiError>
  TransferImpl(std::span<const uint8_t> tx, std::span<uint8_t> rx,
               bool capture_rx, uint32_t timeout_ms) noexcept;

  const Stm32H7SystemTimer *timer_{nullptr};
  bool initialized_{false};
  bool busy_{false};
};

static_assert(pal::SpiBusDriver<Stm32H7Spi2Bus>);

} // namespace clak2::target::stm32h7

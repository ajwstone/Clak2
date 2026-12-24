#pragma once

#include <concepts>
#include <cstdint>
#include <expected>
#include <span>

/// @file spi.hpp
/// @brief Portable SPI bus driver concept and error types for CLAK2.

namespace clak2::pal {

/// @brief Bounded-timeout SPI transfer error codes.
enum class SpiError : uint8_t {
  kTimeout,
  kBusError,
  kOverrun,
  kNotReady,
  kInvalidArgument,
};

/// @brief Default bounded SPI transaction timeout in milliseconds.
inline constexpr uint32_t kDefaultSpiTimeoutMs = 10U;

/// @brief Concept for synchronous bounded-timeout SPI master bus drivers.
template <typename T>
concept SpiBusDriver =
    requires(T &bus, const T &cbus, std::span<const uint8_t> tx,
             std::span<uint8_t> rx, uint32_t timeout_ms) {
      {
        bus.Transmit(tx, timeout_ms)
      } noexcept -> std::same_as<std::expected<void, SpiError>>;
      {
        bus.TransmitReceive(tx, rx, timeout_ms)
      } noexcept -> std::same_as<std::expected<void, SpiError>>;
      { cbus.IsBusy() } noexcept -> std::same_as<bool>;
      { cbus.IsReady() } noexcept -> std::same_as<bool>;
    };

} // namespace clak2::pal

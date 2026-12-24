#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

/// @file uart.hpp
/// @brief Portable non-blocking UART TX/RX driver concepts for CLAK2.

namespace clak2::pal {

/// @brief Concept for non-blocking, byte-stream UART transmit drivers.
template <typename T>
concept UartTxDriver =
    requires(T &uart, const T &cuart, std::span<const uint8_t> data) {
      { uart.TryEnqueue(data) } noexcept -> std::same_as<size_t>;
      { uart.PumpTx() } noexcept -> std::same_as<void>;
      { cuart.IsTxBusy() } noexcept -> std::same_as<bool>;
    };

/// @brief Concept for non-blocking, byte-stream UART receive drivers.
template <typename T>
concept UartRxDriver = requires(T &uart) {
  { uart.TryReadByte() } noexcept -> std::same_as<std::optional<uint8_t>>;
};

} // namespace clak2::pal

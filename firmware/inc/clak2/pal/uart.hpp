#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

/// @file uart.hpp
/// @brief Portable non-blocking UART TX driver concept for CLAK2 telemetry.

namespace clak2::pal {

/// @brief Concept for non-blocking, byte-stream UART transmit drivers.
template <typename T>
concept UartTxDriver =
    requires(T &uart, const T &cuart, std::span<const uint8_t> data) {
      { uart.TryEnqueue(data) } noexcept -> std::same_as<size_t>;
      { uart.PumpTx() } noexcept -> std::same_as<void>;
      { cuart.IsTxBusy() } noexcept -> std::same_as<bool>;
    };

} // namespace clak2::pal

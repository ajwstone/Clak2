#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

/// @file vendor_bulk.hpp
/// @brief Hardware-independent concept for vendor-specific USB bulk transport.

namespace clak2::pal {

/// @brief Non-blocking bidirectional vendor bulk transport interface.
template <typename T>
concept VendorBulkTransport =
    requires(T &transport, const T &ctransport, std::span<uint8_t> rx_buf,
             std::span<const uint8_t> tx_buf) {
      { ctransport.IsMounted() } noexcept -> std::same_as<bool>;
      { transport.Read(rx_buf) } noexcept -> std::same_as<size_t>;
      { transport.Write(tx_buf) } noexcept -> std::same_as<size_t>;
      { transport.Flush() } noexcept -> std::same_as<void>;
    };

} // namespace clak2::pal

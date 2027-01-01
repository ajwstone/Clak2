#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/pal/vendor_bulk.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "tusb.h"
#endif

/// @file vendor_bulk_driver.hpp
/// @brief TinyUSB vendor-class bulk transport wrapper for CLAK2 WebUSB control.

namespace clak2::usb {

/// @brief Non-blocking TinyUSB vendor bulk adapter.
/// DMA1_Stream1_IRQHandler never touches EP2, and tud_vendor_* uses SPSC
/// lock-free FIFOs with OTG_HS_IRQn, so no BASEPRI lock is required here.
class TinyUsbVendorBulkDriver {
public:
  constexpr TinyUsbVendorBulkDriver() noexcept = default;

  TinyUsbVendorBulkDriver(const TinyUsbVendorBulkDriver &) = delete;
  TinyUsbVendorBulkDriver &operator=(const TinyUsbVendorBulkDriver &) = delete;
  TinyUsbVendorBulkDriver(TinyUsbVendorBulkDriver &&) = delete;
  TinyUsbVendorBulkDriver &operator=(TinyUsbVendorBulkDriver &&) = delete;

  /// @brief Returns true if the TinyUSB vendor bulk interface is mounted
  /// (always false on non-ARM host builds).
  [[nodiscard]] bool IsMounted() const noexcept {
#if CLAK2_ARM_TARGET
    return tud_vendor_mounted();
#else
    return false;
#endif
  }

  /// @brief Non-blocking read of up to `dst.size()` bytes from the vendor OUT
  /// FIFO; returns bytes read.
  [[nodiscard]] size_t Read(std::span<uint8_t> dst) noexcept {
#if CLAK2_ARM_TARGET
    if (dst.empty()) {
      return 0U;
    }
    return static_cast<size_t>(
        tud_vendor_read(dst.data(), static_cast<uint32_t>(dst.size())));
#else
    (void)dst;
    return 0U;
#endif
  }

  /// @brief Non-blocking write of up to `src.size()` bytes into the vendor IN
  /// FIFO; returns bytes written.
  [[nodiscard]] size_t Write(std::span<const uint8_t> src) noexcept {
#if CLAK2_ARM_TARGET
    if (src.empty()) {
      return 0U;
    }
    return static_cast<size_t>(
        tud_vendor_write(src.data(), static_cast<uint32_t>(src.size())));
#else
    (void)src;
    return 0U;
#endif
  }

  /// @brief Triggers transmission of any queued vendor IN FIFO bytes.
  void Flush() noexcept {
#if CLAK2_ARM_TARGET
    (void)tud_vendor_write_flush();
#endif
  }
};

static_assert(pal::VendorBulkTransport<TinyUsbVendorBulkDriver>);

} // namespace clak2::usb

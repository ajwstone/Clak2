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
/// DMA1_Stream1_IRQHandler never touches EP2 or tud_vendor_* state, so no
/// BASEPRI=0x20 lock is required here.
class TinyUsbVendorBulkDriver {
public:
  constexpr TinyUsbVendorBulkDriver() noexcept = default;

  TinyUsbVendorBulkDriver(const TinyUsbVendorBulkDriver &) = delete;
  TinyUsbVendorBulkDriver &operator=(const TinyUsbVendorBulkDriver &) = delete;
  TinyUsbVendorBulkDriver(TinyUsbVendorBulkDriver &&) = delete;
  TinyUsbVendorBulkDriver &operator=(TinyUsbVendorBulkDriver &&) = delete;

  [[nodiscard]] bool IsMounted() const noexcept {
#if CLAK2_ARM_TARGET
    return tud_vendor_mounted();
#else
    return false;
#endif
  }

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

  void Flush() noexcept {
#if CLAK2_ARM_TARGET
    (void)tud_vendor_write_flush();
#endif
  }
};

static_assert(pal::VendorBulkTransport<TinyUsbVendorBulkDriver>);

} // namespace clak2::usb

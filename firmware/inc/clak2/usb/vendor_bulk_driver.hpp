#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/pal/nvic.hpp"
#include "clak2/pal/vendor_bulk.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/target/stm32h7/nvic.hpp"
#include "tusb.h"
#endif

/// @file vendor_bulk_driver.hpp
/// @brief TinyUSB vendor-class bulk transport wrapper for CLAK2 WebUSB control.

namespace clak2::usb {

/// @brief Non-blocking TinyUSB vendor bulk adapter serialized against
/// DMA1_Stream1 (Prio 2) under BASEPRI = 0x20 while keeping OTG_HS_IRQn (Prio
/// 1) and COMP_IRQn (Prio 0) unmasked.
class TinyUsbVendorBulkDriver {
public:
  constexpr TinyUsbVendorBulkDriver() noexcept = default;

  TinyUsbVendorBulkDriver(const TinyUsbVendorBulkDriver &) = delete;
  TinyUsbVendorBulkDriver &operator=(const TinyUsbVendorBulkDriver &) = delete;
  TinyUsbVendorBulkDriver(TinyUsbVendorBulkDriver &&) = delete;
  TinyUsbVendorBulkDriver &operator=(TinyUsbVendorBulkDriver &&) = delete;

  [[nodiscard]] bool IsMounted() const noexcept {
#if CLAK2_ARM_TARGET
    const pal::ScopedSaiDmaBasepriLock<target::stm32h7::Stm32H7Nvic> lock{};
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
    const pal::ScopedSaiDmaBasepriLock<target::stm32h7::Stm32H7Nvic> lock{};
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
    const pal::ScopedSaiDmaBasepriLock<target::stm32h7::Stm32H7Nvic> lock{};
    return static_cast<size_t>(
        tud_vendor_write(src.data(), static_cast<uint32_t>(src.size())));
#else
    (void)src;
    return 0U;
#endif
  }

  void Flush() noexcept {
#if CLAK2_ARM_TARGET
    const pal::ScopedSaiDmaBasepriLock<target::stm32h7::Stm32H7Nvic> lock{};
    (void)tud_vendor_write_flush();
#endif
  }
};

static_assert(pal::VendorBulkTransport<TinyUsbVendorBulkDriver>);

} // namespace clak2::usb

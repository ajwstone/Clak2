#pragma once

/// @file usb.hpp
/// @brief STM32H7B0VBT6 USB_OTG_HS embedded FS PHY TinyUSB device wrapper.

namespace clak2::target::stm32h7 {

/// @brief Target USB device driver satisfying `app::UsbDeviceTask`.
class Stm32H7UsbDevice {
public:
  Stm32H7UsbDevice() noexcept = default;

  Stm32H7UsbDevice(const Stm32H7UsbDevice &) = delete;
  Stm32H7UsbDevice &operator=(const Stm32H7UsbDevice &) = delete;
  Stm32H7UsbDevice(Stm32H7UsbDevice &&) = delete;
  Stm32H7UsbDevice &operator=(Stm32H7UsbDevice &&) = delete;

  /// @brief Enables VDD33_USB supply detector, configures PA11/PA12 AF10,
  /// enables USB1OTGHS clock, sets `OTG_HS_IRQn` Priority 1, and calls
  /// `tusb_init()`.
  void Initialize() noexcept;

  /// @brief Services pending TinyUSB device events (`tud_task()`).
  void PollTask() noexcept;

  /// @brief Returns true when TinyUSB has events queued for `PollTask()`.
  [[nodiscard]] bool IsEventReady() const noexcept;

  /// @brief Returns true when the USB device is configured and mounted.
  [[nodiscard]] bool IsMounted() const noexcept;

  /// @brief Dispatches `OTG_HS_IRQHandler` to TinyUSB (`tud_int_handler(0U)`).
  static void OnOtgHsIsr() noexcept;
};

} // namespace clak2::target::stm32h7

#pragma once

#include <cstdint>

#include "clak2/platform.hpp"

/// @file pin_mapping.hpp
/// @brief LQFP100 GPIO pin assignments, alternate functions, and atomic
/// emergency mute/shutdown helpers.

namespace clak2::bsp::pins {

/// @brief Portable GPIO port identifier for STM32H7B0VBT6 (LQFP100).
enum class Port : uint8_t {
  kA = 0,
  kB = 1,
  kC = 2,
  kD = 3,
  kE = 4,
  kH = 5,
};

/// @brief Portable pin descriptor verified against Clak2-schematic.pdf and
/// firmware.ioc.
struct PinDesc {
  Port port;
  uint8_t index;
  uint8_t alternate;

  [[nodiscard]] constexpr uint32_t Mask() const noexcept {
    return 1U << static_cast<uint32_t>(index);
  }
};

// Power sequencing & DAC mute outputs
inline constexpr PinDesc kRailEn{.port = Port::kE, .index = 2, .alternate = 0};
inline constexpr PinDesc kRailPwrSv{
    .port = Port::kE, .index = 3, .alternate = 0};
inline constexpr PinDesc kDacXsmt{.port = Port::kD, .index = 9, .alternate = 0};

// PCM5122 SPI2 control bus (AF5_SPI2, Mode 1, hard NSS)
inline constexpr PinDesc kSpi2Nss{
    .port = Port::kB, .index = 12, .alternate = 5};
inline constexpr PinDesc kSpi2Sck{
    .port = Port::kB, .index = 13, .alternate = 5};
inline constexpr PinDesc kSpi2Miso{
    .port = Port::kB, .index = 14, .alternate = 5};
inline constexpr PinDesc kSpi2Mosi{
    .port = Port::kB, .index = 15, .alternate = 5};

// SAI2 Block A Master TX audio bus (AF10_SAI2)
inline constexpr PinDesc kSai2SdA{
    .port = Port::kD, .index = 11, .alternate = 10};
inline constexpr PinDesc kSai2FsA{
    .port = Port::kD, .index = 12, .alternate = 10};
inline constexpr PinDesc kSai2SckA{
    .port = Port::kD, .index = 13, .alternate = 10};
inline constexpr PinDesc kSai2MclkA{
    .port = Port::kE, .index = 0, .alternate = 10};

// USB_OTG_HS embedded FS PHY (AF10_OTG1_HS — MUST be explicitly programmed)
inline constexpr PinDesc kUsbDm{.port = Port::kA, .index = 11, .alternate = 10};
inline constexpr PinDesc kUsbDp{.port = Port::kA, .index = 12, .alternate = 10};

// Analog rail monitors (COMP1/COMP2 inputs)
inline constexpr PinDesc kMonPos{.port = Port::kB, .index = 2, .alternate = 0};
inline constexpr PinDesc kMonNeg{.port = Port::kE, .index = 9, .alternate = 0};

// Volume potentiometer (OPAMP1 follower -> internal ADC1_IN4)
inline constexpr PinDesc kVolOpampIn{
    .port = Port::kB, .index = 0, .alternate = 0};
inline constexpr PinDesc kVolOpampOut{
    .port = Port::kC, .index = 4, .alternate = 0};

// LED brightness DAC2_OUT1
inline constexpr PinDesc kLedBrightness{
    .port = Port::kA, .index = 6, .alternate = 0};

// Optional LPUART1 telemetry (AF8_LPUART)
inline constexpr PinDesc kLpuart1Tx{
    .port = Port::kB, .index = 6, .alternate = 8};
inline constexpr PinDesc kLpuart1Rx{
    .port = Port::kB, .index = 7, .alternate = 8};

// Debug test points TP1..TP4
inline constexpr PinDesc kDbg1{.port = Port::kD, .index = 1, .alternate = 0};
inline constexpr PinDesc kDbg2{.port = Port::kD, .index = 2, .alternate = 0};
inline constexpr PinDesc kDbg3{.port = Port::kD, .index = 3, .alternate = 0};
inline constexpr PinDesc kDbg4{.port = Port::kD, .index = 4, .alternate = 0};

// Spare I2S GPIO inputs (pulldown) & HSE bypass input
inline constexpr PinDesc kI2sGpio3{
    .port = Port::kC, .index = 8, .alternate = 0};
inline constexpr PinDesc kI2sGpio4{
    .port = Port::kC, .index = 9, .alternate = 0};
inline constexpr PinDesc kHseIn{.port = Port::kH, .index = 0, .alternate = 0};

namespace host {
constinit inline void (*emergency_mute_hook)() noexcept = nullptr;
constinit inline void (*emergency_rail_shutdown_hook)() noexcept = nullptr;
} // namespace host

/// @brief Atomic emergency hardware mute (PD9 DAC_XSMT = LOW).
inline void ExecuteEmergencyHardwareMute() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    GPIOD->BSRR = kDacXsmt.Mask() << 16U;
#endif
  } else {
    if (host::emergency_mute_hook != nullptr) {
      host::emergency_mute_hook();
    }
  }
}

/// @brief Atomic emergency rail shutdown (PE2 RAIL_EN = LOW).
inline void ExecuteEmergencyRailShutdown() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    GPIOE->BSRR = kRailEn.Mask() << 16U;
#endif
  } else {
    if (host::emergency_rail_shutdown_hook != nullptr) {
      host::emergency_rail_shutdown_hook();
    }
  }
}

} // namespace clak2::bsp::pins

#pragma once

#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include <cstdint>
#include <utility>

#include "clak2/bsp/pin_mapping.hpp"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_gpio.h"

/// @file gpio_util.hpp
/// @brief Shared LL GPIO configuration helpers and safe-boot pin setup for
/// STM32H7B0 target drivers.

namespace clak2::target::stm32h7::gpio {

/// @brief Maps a portable board pin port enum to its CMSIS GPIO peripheral.
[[nodiscard]] inline GPIO_TypeDef *MapPort(bsp::pins::Port port) noexcept {
  switch (port) {
  case bsp::pins::Port::kA:
    return GPIOA;
  case bsp::pins::Port::kB:
    return GPIOB;
  case bsp::pins::Port::kC:
    return GPIOC;
  case bsp::pins::Port::kD:
    return GPIOD;
  case bsp::pins::Port::kE:
    return GPIOE;
  case bsp::pins::Port::kH:
    return GPIOH;
  }
  std::unreachable();
}

/// @brief Configures a pin as high-impedance analog input with no pull.
inline void ConfigureAnalogPin(GPIO_TypeDef *port, uint32_t pin_mask) noexcept {
  LL_GPIO_SetPinPull(port, pin_mask, LL_GPIO_PULL_NO);
  LL_GPIO_SetPinMode(port, pin_mask, LL_GPIO_MODE_ANALOG);
}

inline void ConfigureAnalogPin(const bsp::pins::PinDesc &pin) noexcept {
  ConfigureAnalogPin(MapPort(pin.port), pin.Mask());
}

/// @brief Configures a push-pull output pin, latching BSRR before switching
/// MODER to avoid boot glitches.
inline void ConfigureOutputPin(GPIO_TypeDef *port, uint32_t pin_mask,
                               bool initial_high, uint32_t speed) noexcept {
  port->BSRR = initial_high ? pin_mask : (pin_mask << 16U);
  LL_GPIO_SetPinPull(port, pin_mask, LL_GPIO_PULL_NO);
  LL_GPIO_SetPinOutputType(port, pin_mask, LL_GPIO_OUTPUT_PUSHPULL);
  LL_GPIO_SetPinSpeed(port, pin_mask, speed);
  LL_GPIO_SetPinMode(port, pin_mask, LL_GPIO_MODE_OUTPUT);
}

inline void ConfigureOutputPin(const bsp::pins::PinDesc &pin, bool initial_high,
                               uint32_t speed) noexcept {
  ConfigureOutputPin(MapPort(pin.port), pin.Mask(), initial_high, speed);
}

/// @brief Configures an alternate-function push-pull pin.
inline void ConfigureAfPin(GPIO_TypeDef *port, uint32_t pin_mask, uint32_t af,
                           uint32_t speed, uint32_t pull,
                           bool high_bank) noexcept {
  LL_GPIO_SetPinPull(port, pin_mask, pull);
  LL_GPIO_SetPinOutputType(port, pin_mask, LL_GPIO_OUTPUT_PUSHPULL);
  LL_GPIO_SetPinSpeed(port, pin_mask, speed);
  if (high_bank) {
    LL_GPIO_SetAFPin_8_15(port, pin_mask, af);
  } else {
    LL_GPIO_SetAFPin_0_7(port, pin_mask, af);
  }
  LL_GPIO_SetPinMode(port, pin_mask, LL_GPIO_MODE_ALTERNATE);
}

/// @brief Configures an input pin with internal pull-down resistor.
inline void ConfigureInputPullDownPin(GPIO_TypeDef *port,
                                      uint32_t pin_mask) noexcept {
  LL_GPIO_SetPinPull(port, pin_mask, LL_GPIO_PULL_DOWN);
  LL_GPIO_SetPinMode(port, pin_mask, LL_GPIO_MODE_INPUT);
}

inline void ConfigureInputPullDownPin(const bsp::pins::PinDesc &pin) noexcept {
  ConfigureInputPullDownPin(MapPort(pin.port), pin.Mask());
}

/// @brief Single authoritative safe-boot GPIO initialization: enables ports
/// A..E/H, latches RAIL_EN=0 / RAIL_PWR_SV=1 / DAC_XSMT=0 (high slew speed for
/// < 1 us fault shutdown), and places analog/debug/spare pins in safe states.
inline void InitializeSafeBootGpios() noexcept {
  static_assert(LL_GPIO_PIN_2 == bsp::pins::kRailEn.Mask(),
                "LL_GPIO_PIN_2 must match PinDesc::Mask() for pin 2");

  LL_AHB4_GRP1_EnableClock(
      LL_AHB4_GRP1_PERIPH_GPIOA | LL_AHB4_GRP1_PERIPH_GPIOB |
      LL_AHB4_GRP1_PERIPH_GPIOC | LL_AHB4_GRP1_PERIPH_GPIOD |
      LL_AHB4_GRP1_PERIPH_GPIOE | LL_AHB4_GRP1_PERIPH_GPIOH);
  (void)RCC->AHB4ENR;
  DataSyncBarrier();

  // Critical analog rail and DAC mute outputs latched to safe levels first.
  ConfigureOutputPin(bsp::pins::kRailEn, false, LL_GPIO_SPEED_FREQ_HIGH);
  ConfigureOutputPin(bsp::pins::kRailPwrSv, true, LL_GPIO_SPEED_FREQ_HIGH);
  ConfigureOutputPin(bsp::pins::kDacXsmt, false, LL_GPIO_SPEED_FREQ_HIGH);

  // Debug test points TP1..TP4 initialized LOW.
  ConfigureOutputPin(bsp::pins::kDbg1, false, LL_GPIO_SPEED_FREQ_LOW);
  ConfigureOutputPin(bsp::pins::kDbg2, false, LL_GPIO_SPEED_FREQ_LOW);
  ConfigureOutputPin(bsp::pins::kDbg3, false, LL_GPIO_SPEED_FREQ_LOW);
  ConfigureOutputPin(bsp::pins::kDbg4, false, LL_GPIO_SPEED_FREQ_LOW);

  // Spare I2S GPIO inputs with internal pulldown.
  ConfigureInputPullDownPin(bsp::pins::kI2sGpio3);
  ConfigureInputPullDownPin(bsp::pins::kI2sGpio4);

  // HSE bypass input PH0 and unused PH1 in analog no-pull state.
  ConfigureAnalogPin(bsp::pins::kHseIn);
  ConfigureAnalogPin(GPIOH, LL_GPIO_PIN_1);

  // Analog peripheral pins (COMP1/2, OPAMP1, DAC2).
  ConfigureAnalogPin(bsp::pins::kMonPos);
  ConfigureAnalogPin(bsp::pins::kMonNeg);
  ConfigureAnalogPin(bsp::pins::kVolOpampIn);
  ConfigureAnalogPin(bsp::pins::kVolOpampOut);
  ConfigureAnalogPin(bsp::pins::kLedBrightness);
}

} // namespace clak2::target::stm32h7::gpio
#else
namespace clak2::target::stm32h7::gpio {
inline void InitializeSafeBootGpios() noexcept {}
} // namespace clak2::target::stm32h7::gpio
#endif

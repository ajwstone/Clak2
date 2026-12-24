#pragma once

#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include <cstdint>

#include "stm32h7xx_ll_gpio.h"

/// @file gpio_util.hpp
/// @brief Shared LL GPIO configuration helpers for STM32H7B0 target drivers.

namespace clak2::target::stm32h7::gpio {

/// @brief Configures a pin as high-impedance analog input with no pull.
inline void ConfigureAnalogPin(GPIO_TypeDef *port, uint32_t pin_mask) noexcept {
  LL_GPIO_SetPinPull(port, pin_mask, LL_GPIO_PULL_NO);
  LL_GPIO_SetPinMode(port, pin_mask, LL_GPIO_MODE_ANALOG);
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

} // namespace clak2::target::stm32h7::gpio
#endif

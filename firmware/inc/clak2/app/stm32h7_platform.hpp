#pragma once

#include "clak2/app/platform_traits.hpp"
#include "clak2/target/stm32h7/adc.hpp"
#include "clak2/target/stm32h7/dma.hpp"
#include "clak2/target/stm32h7/nvic.hpp"
#include "clak2/target/stm32h7/power.hpp"
#include "clak2/target/stm32h7/sai.hpp"
#include "clak2/target/stm32h7/spi.hpp"
#include "clak2/target/stm32h7/system_timer.hpp"
#include "clak2/target/stm32h7/usb.hpp"
#include "clak2/target/stm32h7/watchdog.hpp"
#include "clak2/usb/audio_source.hpp"

/// @file stm32h7_platform.hpp
/// @brief Concrete STM32H7B0VBT6 PlatformTraits binding for clak2::app.

namespace clak2::app {

struct Stm32H7PlatformTraits {
  using Nvic = target::stm32h7::Stm32H7Nvic;
  using Timer = target::stm32h7::Stm32H7SystemTimer;
  using SpiBus = target::stm32h7::Stm32H7Spi2Bus;
  using SaiTx = target::stm32h7::Stm32H7Sai2Tx;
  using SaiDma = target::stm32h7::Stm32H7SaiDma;
  using Adc = target::stm32h7::Stm32H7VolumeAdc;
  using Watchdog = target::stm32h7::Stm32H7Watchdog;
  using PowerHw = target::stm32h7::Stm32H7PowerHardware;
  using UsbSource = usb::TinyUsbAudioSourceDriver;
  using UsbDevice = target::stm32h7::Stm32H7UsbDevice;
};

static_assert(UsbDeviceTask<target::stm32h7::Stm32H7UsbDevice>);
static_assert(PlatformTraits<Stm32H7PlatformTraits>);

} // namespace clak2::app

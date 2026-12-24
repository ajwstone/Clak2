#pragma once

#include <concepts>

#include "clak2/common.hpp"
#include "clak2/pal/adc.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/pal/nvic.hpp"
#include "clak2/pal/sai.hpp"
#include "clak2/pal/spi.hpp"
#include "clak2/pal/timer.hpp"
#include "clak2/pal/watchdog.hpp"
#include "clak2/pwr/power.hpp"
#include "clak2/usb/audio_source.hpp"

/// @file platform_traits.hpp
/// @brief Compile-time platform dependency trait concept for CLAK2 app layer.

namespace clak2::app {

/// @brief Concept for the USB device task driver polled in the superloop.
template <typename T>
concept UsbDeviceTask = requires(T &dev, const T &cdev) {
  { dev.PollTask() } noexcept -> std::same_as<void>;
  { cdev.IsEventReady() } noexcept -> std::same_as<bool>;
  { cdev.IsMounted() } noexcept -> std::same_as<bool>;
};

/// @brief Aggregates all portable hardware backend types required by
/// AudioStreamController and SystemManager.
template <typename T>
concept PlatformTraits =
    pal::NvicDriver<typename T::Nvic> && pal::SystemTimer<typename T::Timer> &&
    pal::SpiBusDriver<typename T::SpiBus> &&
    pal::SaiTxPeripheral<typename T::SaiTx> &&
    pal::CircularDmaDriver<typename T::SaiDma, SampleQ31> &&
    pal::AdcDriver<typename T::Adc> &&
    pal::WatchdogDriver<typename T::Watchdog> &&
    pwr::PowerHardware<typename T::PowerHw> &&
    usb::UsbAudioSource<typename T::UsbSource> &&
    UsbDeviceTask<typename T::UsbDevice>;

} // namespace clak2::app

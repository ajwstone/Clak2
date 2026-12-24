#include "clak2/target/stm32h7/usb.hpp"

#include <cstdint>

#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/pal/nvic.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/target/stm32h7/gpio_util.hpp"
#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_gpio.h"
#include "tusb.h"
#include "tusb_config.h"
#endif

namespace clak2::target::stm32h7 {

#if CLAK2_ARM_TARGET
namespace {

constexpr uint32_t kUsbSupplyReadySpinLimit = 1'000'000U;

} // namespace
#endif

void Stm32H7UsbDevice::Initialize() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    // 1. Keep USBREGEN = 0, enable USB33DEN detector, poll USB33RDY in
    // PWR->CR3 (not PWR->CSR1 on STM32H7B0).
    const uint32_t cr3 = PWR->CR3;
    PWR->CR3 = (cr3 & ~static_cast<uint32_t>(PWR_CR3_USBREGEN)) |
               static_cast<uint32_t>(PWR_CR3_USB33DEN);
    DataSyncBarrier();

    for (uint32_t spin = 0U; spin < kUsbSupplyReadySpinLimit; ++spin) {
      if ((PWR->CR3 & PWR_CR3_USB33RDY) != 0U) {
        break;
      }
    }

    // 2. Configure PA11 (DM) and PA12 (DP) to AF10_OTG1_HS.
    LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOA);
    gpio::ConfigureAfPin(GPIOA, bsp::pins::kUsbDm.Mask(),
                         bsp::pins::kUsbDm.alternate,
                         LL_GPIO_SPEED_FREQ_VERY_HIGH, LL_GPIO_PULL_NO, true);
    gpio::ConfigureAfPin(GPIOA, bsp::pins::kUsbDp.Mask(),
                         bsp::pins::kUsbDp.alternate,
                         LL_GPIO_SPEED_FREQ_VERY_HIGH, LL_GPIO_PULL_NO, true);

    // 3. Enable USB1OTGHS clock (embedded FS PHY, ULPI sleep clock off).
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_USB1OTGHS);
    (void)LL_AHB1_GRP1_IsEnabledClock(LL_AHB1_GRP1_PERIPH_USB1OTGHS);
    DataSyncBarrier();
    LL_AHB1_GRP1_DisableClockSleep(LL_AHB1_GRP1_PERIPH_USB1OTGHSULPI);

    // 4. Set OTG_HS_IRQn priority BEFORE tusb_init() enables the NVIC line.
    NVIC_SetPriority(OTG_HS_IRQn, pal::InterruptPriority::kUsbOtgHs);

    // 5. Initialize TinyUSB device stack in Full-Speed DWC2 Slave/FIFO mode.
    const tusb_rhport_init_t rh_init{
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL,
    };
    (void)tusb_init(BOARD_TUD_RHPORT, &rh_init);
#endif
  }
}

void Stm32H7UsbDevice::PollTask() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    tud_task();
#endif
  }
}

bool Stm32H7UsbDevice::IsEventReady() const noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return tud_task_event_ready();
#endif
  } else {
    return false;
  }
}

bool Stm32H7UsbDevice::IsMounted() const noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return tud_mounted();
#endif
  } else {
    return false;
  }
}

void Stm32H7UsbDevice::OnOtgHsIsr() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    tud_int_handler(0U);
#endif
  }
}

} // namespace clak2::target::stm32h7

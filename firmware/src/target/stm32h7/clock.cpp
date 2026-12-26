#include "clak2/target/stm32h7/clock.hpp"

#include <cstdint>

#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/bsp/board_config.hpp"
#include "clak2/bsp/pin_mapping.hpp"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_pwr.h"
#include "stm32h7xx_ll_rcc.h"
#include "stm32h7xx_ll_system.h"
#endif

namespace clak2::target::stm32h7 {

#if CLAK2_ARM_TARGET
static_assert(HSE_VALUE == bsp::kHseFrequencyHz,
              "HSE_VALUE compile definition must match bsp::kHseFrequencyHz");
static_assert(LL_FLASH_LATENCY_3 ==
                  (bsp::kFlashLatency << FLASH_ACR_LATENCY_Pos),
              "bsp::kFlashLatency must match LL_FLASH_LATENCY_3");

namespace {

constexpr uint32_t kMaxClockWaitLoops = 4'000'000U;
constexpr uint32_t kAllInterconnectClockGates =
    RCC_CKGAENR_AXICKG | RCC_CKGAENR_AHBCKG | RCC_CKGAENR_CPUCKG |
    RCC_CKGAENR_SDMMCCKG | RCC_CKGAENR_MDMACKG | RCC_CKGAENR_DMA2DCKG |
    RCC_CKGAENR_LTDCCKG | RCC_CKGAENR_GFXMMUMCKG | RCC_CKGAENR_AHB12CKG |
    RCC_CKGAENR_AHB34CKG | RCC_CKGAENR_FLIFTCKG | RCC_CKGAENR_OCTOSPI2CKG |
    RCC_CKGAENR_FMCCKG | RCC_CKGAENR_OCTOSPI1CKG | RCC_CKGAENR_AXIRAM1CKG |
    RCC_CKGAENR_AXIRAM2CKG | RCC_CKGAENR_AXIRAM3CKG | RCC_CKGAENR_GFXMMUSCKG |
    RCC_CKGAENR_ECCRAMCKG | RCC_CKGAENR_EXTICKG | RCC_CKGAENR_JTAGCKG;
static_assert(kAllInterconnectClockGates == 0xE003FFFFUL,
              "Interconnect clock gate mask must match all active domains");

template <typename TPredicate>
[[nodiscard]] bool WaitUntil(TPredicate pred) noexcept {
  for (uint32_t i = 0U; i < kMaxClockWaitLoops; ++i) {
    if (pred()) {
      return true;
    }
  }
  return pred();
}

void HandleClockInitTimeout() noexcept {
  bsp::pins::ExecuteEmergencyRailShutdown();
  bsp::pins::ExecuteEmergencyHardwareMute();
  NVIC_SystemReset();
  while (true) {
  }
}

} // namespace
#endif

void Stm32H7Clock::InitializeSystemClocks() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    // 1. Enable AXI/AHB clock gating for all active interconnect domains.
    RCC->CKGAENR = kAllInterconnectClockGates;

    // 2. Configure LDO-only VOS2 supply (<= 160 MHz) and wait for VOS ready.
    LL_PWR_ConfigSupply(LL_PWR_LDO_SUPPLY);
    LL_PWR_SetRegulVoltageScaling(LL_PWR_REGU_VOLTAGE_SCALE2);
    if (!WaitUntil([]() noexcept { return LL_PWR_IsActiveFlag_VOS() != 0U; })) {
      HandleClockInitTimeout();
      return;
    }

    // 3. Configure Flash wait states (3 WS) and WRHIGHFREQ=01 (RM0455 Table
    // 16 for 122.88 MHz @ VOS2) + readback verification.
    const uint32_t acr = FLASH->ACR;
    const uint32_t acr_target =
        (acr & ~(FLASH_ACR_LATENCY_Msk | FLASH_ACR_WRHIGHFREQ_Msk)) |
        LL_FLASH_LATENCY_3 | FLASH_ACR_WRHIGHFREQ_0;
    FLASH->ACR = acr_target;
    if (!WaitUntil([]() noexcept {
          return (FLASH->ACR &
                  (FLASH_ACR_LATENCY_Msk | FLASH_ACR_WRHIGHFREQ_Msk)) ==
                 (LL_FLASH_LATENCY_3 | FLASH_ACR_WRHIGHFREQ_0);
        })) {
      HandleClockInitTimeout();
      return;
    }

    // 4. Enable LSI (required by IWDG1).
    LL_RCC_LSI_Enable();
    if (!WaitUntil([]() noexcept { return LL_RCC_LSI_IsReady() != 0U; })) {
      HandleClockInitTimeout();
      return;
    }

    // 5. Enable HSE in external CMOS clock bypass mode (12.288 MHz).
    LL_RCC_HSE_EnableBypass();
    LL_RCC_HSE_Enable();
    if (!WaitUntil([]() noexcept { return LL_RCC_HSE_IsReady() != 0U; })) {
      HandleClockInitTimeout();
      return;
    }

    // 6. Select HSE as shared PLL1/PLL3 reference source.
    LL_RCC_PLL_SetSource(LL_RCC_PLLSOURCE_HSE);

    // 7. Configure PLL1: 12.288 MHz / 1 * 40 = 491.52 MHz VCO; P=122.88 MHz,
    // Q=49.152 MHz (SAI2_A), R=49.152 MHz.
    LL_RCC_PLL1_SetVCOInputRange(LL_RCC_PLLINPUTRANGE_8_16);
    LL_RCC_PLL1_SetVCOOutputRange(LL_RCC_PLLVCORANGE_WIDE);
    LL_RCC_PLL1_SetM(bsp::kPll1M);
    LL_RCC_PLL1_SetN(bsp::kPll1N);
    LL_RCC_PLL1_SetP(bsp::kPll1P);
    LL_RCC_PLL1_SetQ(bsp::kPll1Q);
    LL_RCC_PLL1_SetR(bsp::kPll1R);
    LL_RCC_PLL1FRACN_Disable();
    LL_RCC_PLL1_SetFRACN(0U);
    LL_RCC_PLL1P_Enable();
    LL_RCC_PLL1Q_Enable();
    LL_RCC_PLL1R_Enable();
    LL_RCC_PLL1_Enable();
    if (!WaitUntil([]() noexcept { return LL_RCC_PLL1_IsReady() != 0U; })) {
      HandleClockInitTimeout();
      return;
    }

    // 8. Configure PLL3: 12.288 MHz / 4 * 125 = 384.00 MHz VCO; P=Q=R=48 MHz.
    LL_RCC_PLL3_SetVCOInputRange(LL_RCC_PLLINPUTRANGE_2_4);
    LL_RCC_PLL3_SetVCOOutputRange(LL_RCC_PLLVCORANGE_WIDE);
    LL_RCC_PLL3_SetM(bsp::kPll3M);
    LL_RCC_PLL3_SetN(bsp::kPll3N);
    LL_RCC_PLL3_SetP(bsp::kPll3P);
    LL_RCC_PLL3_SetQ(bsp::kPll3Q);
    LL_RCC_PLL3_SetR(bsp::kPll3R);
    LL_RCC_PLL3FRACN_Disable();
    LL_RCC_PLL3_SetFRACN(0U);
    LL_RCC_PLL3P_Enable();
    LL_RCC_PLL3Q_Enable();
    LL_RCC_PLL3R_Enable();
    LL_RCC_PLL3_Enable();
    if (!WaitUntil([]() noexcept { return LL_RCC_PLL3_IsReady() != 0U; })) {
      HandleClockInitTimeout();
      return;
    }

    // 9. Configure domain bus prescalers: Sys=/1, AHB=/1, APB1..4=/2.
    LL_RCC_SetSysPrescaler(LL_RCC_SYSCLK_DIV_1);
    LL_RCC_SetAHBPrescaler(LL_RCC_AHB_DIV_1);
    LL_RCC_SetAPB1Prescaler(LL_RCC_APB1_DIV_2);
    LL_RCC_SetAPB2Prescaler(LL_RCC_APB2_DIV_2);
    LL_RCC_SetAPB3Prescaler(LL_RCC_APB3_DIV_2);
    LL_RCC_SetAPB4Prescaler(LL_RCC_APB4_DIV_2);

    // 10. Switch SYSCLK to PLL1 and verify active clock status.
    LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_PLL1);
    if (!WaitUntil([]() noexcept {
          return LL_RCC_GetSysClkSource() == LL_RCC_SYS_CLKSOURCE_STATUS_PLL1;
        })) {
      HandleClockInitTimeout();
      return;
    }

    // 11. Update CMSIS SystemCoreClock global.
    SystemCoreClock = bsp::kSysClkFrequencyHz;

    // 12. Select peripheral kernel clock sources.
    LL_RCC_SetSAIClockSource(LL_RCC_SAI2A_CLKSOURCE_PLL1Q);
    LL_RCC_SetSPIClockSource(LL_RCC_SPI123_CLKSOURCE_PLL3P);
    LL_RCC_SetUSBClockSource(LL_RCC_USB_CLKSOURCE_PLL3Q);
    LL_RCC_SetADCClockSource(LL_RCC_ADC_CLKSOURCE_PLL3R);
    if constexpr (kEnableLpuart) {
      LL_RCC_SetLPUARTClockSource(LL_RCC_LPUART1_CLKSOURCE_PLL3Q);
    }

    // 13. Enable SYSCFG & VREFBUF clocks and configure 2.5V internal VREFBUF.
    LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_SYSCFG |
                             LL_APB4_GRP1_PERIPH_VREF);
    (void)RCC->APB4ENR;
    DataSyncBarrier();

    const uint32_t csr = VREFBUF->CSR;
    VREFBUF->CSR =
        (csr & ~(VREFBUF_CSR_VRS | VREFBUF_CSR_HIZ)) | VREFBUF_CSR_ENVR;

    constexpr uint32_t kVrefBufReadyMaxSpins = 1'000'000U;
    for (uint32_t spin = 0U; spin < kVrefBufReadyMaxSpins; ++spin) {
      if ((VREFBUF->CSR & VREFBUF_CSR_VRR) != 0U) {
        break;
      }
    }
#endif
  }
}

} // namespace clak2::target::stm32h7

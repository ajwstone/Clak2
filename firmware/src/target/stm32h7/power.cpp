#include "clak2/target/stm32h7/power.hpp"

#include <cstdint>

#include "clak2/bsp/board_config.hpp"
#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/pal/nvic.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/target/stm32h7/gpio_util.hpp"
#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_comp.h"
#include "stm32h7xx_ll_dac.h"
#include "stm32h7xx_ll_exti.h"
#include "stm32h7xx_ll_gpio.h"
#endif

namespace clak2::target::stm32h7 {

#if CLAK2_ARM_TARGET
namespace {

constexpr uint32_t kCompExtiLines = LL_EXTI_LINE_20 | LL_EXTI_LINE_21;
constexpr uint32_t kDtsHsRefClkDiv = 127U;
constexpr uint32_t kDtsSmpCycles = 15U;
constexpr uint32_t kDtsReadySpinLimit = 100'000U;

void ConfigureDac1InternalChannel(uint32_t channel,
                                  uint32_t code_12bit) noexcept {
  LL_DAC_ConfigOutput(DAC1, channel, LL_DAC_OUTPUT_MODE_NORMAL,
                      LL_DAC_OUTPUT_BUFFER_DISABLE,
                      LL_DAC_OUTPUT_CONNECT_INTERNAL);
  LL_DAC_DisableTrigger(DAC1, channel);
  LL_DAC_Enable(DAC1, channel);
  LL_DAC_ConvertData12RightAligned(DAC1, channel, code_12bit);
}

void ConfigureRailComparator(COMP_TypeDef *comp, uint32_t input_minus,
                             uint32_t input_plus) noexcept {
  LL_COMP_SetPowerMode(comp, LL_COMP_POWERMODE_HIGHSPEED);
  LL_COMP_ConfigInputs(comp, input_minus, input_plus);
  LL_COMP_SetInputHysteresis(comp, LL_COMP_HYSTERESIS_HIGH);
  LL_COMP_SetOutputPolarity(comp, LL_COMP_OUTPUTPOL_NONINVERTED);
  LL_COMP_SetOutputBlankingSource(comp, LL_COMP_BLANKINGSRC_NONE);
  LL_COMP_Enable(comp);
}

void ConfigureDtsMonitor() noexcept {
  DTS->CFGR1 = 0U;
  DTS->ITENR = 0U;

  const uint32_t t0_reg = DTS->T0VALR1;
  const uint32_t t0_sel =
      (t0_reg & DTS_T0VALR1_TS1_T0_Msk) >> DTS_T0VALR1_TS1_T0_Pos;
  const bool valid_t0 = (t0_sel == 0U) || (t0_sel == 1U);
  const int32_t t0_deg = (t0_sel == 1U) ? 130 : 30;
  const auto t0_freq_hz =
      static_cast<int32_t>(t0_reg & DTS_T0VALR1_TS1_FMT0_Msk) * 100;
  const auto ramp_coeff =
      static_cast<int32_t>(DTS->RAMPVALR & DTS_RAMPVALR_TS1_RAMP_COEFF_Msk);

  // Higher temperature raises PTAT frequency, lowering REFCLK cycles (LITTHD).
  const uint32_t litthd =
      valid_t0 ? ComputeDtsThresholdSamples(bsp::kDtsOverTempCelsius,
                                            bsp::kApbFrequencyHz, kDtsSmpCycles,
                                            t0_deg, t0_freq_hz, ramp_coeff)
               : 0U;
  const uint32_t hitthd =
      valid_t0 ? ComputeDtsThresholdSamples(bsp::kDtsUnderTempCelsius,
                                            bsp::kApbFrequencyHz, kDtsSmpCycles,
                                            t0_deg, t0_freq_hz, ramp_coeff)
               : 0U;

  const uint32_t cfgr1_base = (kDtsHsRefClkDiv << DTS_CFGR1_HSREF_CLK_DIV_Pos) |
                              (kDtsSmpCycles << DTS_CFGR1_TS1_SMP_TIME_Pos);
  DTS->CFGR1 = cfgr1_base | DTS_CFGR1_TS1_EN;

  bool dts_ready = false;
  for (uint32_t spin = 0U; spin < kDtsReadySpinLimit; ++spin) {
    if ((DTS->SR & DTS_SR_TS1_RDY) != 0U) {
      dts_ready = true;
      break;
    }
  }

  if (!dts_ready || litthd == 0U || hitthd == 0U || litthd >= hitthd) {
    // Skip enabling DTS fault IRQ when factory trim or ready handshake is
    // invalid rather than risking a false-trip shutdown.
    return;
  }

  DTS->ITR1 = ((hitthd & 0xFFFFU) << DTS_ITR1_TS1_HITTHD_Pos) |
              ((litthd & 0xFFFFU) << DTS_ITR1_TS1_LITTHD_Pos);
  Stm32H7PowerHardware::ClearDtsFlags();
  DTS->ITENR = DTS_ITENR_TS1_ITLEN | DTS_ITENR_TS1_ITHEN;
  DTS->CFGR1 = cfgr1_base | DTS_CFGR1_TS1_EN | DTS_CFGR1_TS1_START;

  NVIC_SetPriority(DTS_IRQn, pal::InterruptPriority::kDtsThermal);
  NVIC_ClearPendingIRQ(DTS_IRQn);
  NVIC_EnableIRQ(DTS_IRQn);
}

} // namespace
#endif

void Stm32H7PowerHardware::InitializeAnalogAndMonitoring() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    // 1. Enable GPIO, DAC12, DAC2, COMP12, and DTS peripheral clocks.
    LL_AHB4_GRP1_EnableClock(
        LL_AHB4_GRP1_PERIPH_GPIOA | LL_AHB4_GRP1_PERIPH_GPIOB |
        LL_AHB4_GRP1_PERIPH_GPIOD | LL_AHB4_GRP1_PERIPH_GPIOE);
    (void)LL_AHB4_GRP1_IsEnabledClock(LL_AHB4_GRP1_PERIPH_GPIOE);
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_DAC12);
    (void)LL_APB1_GRP1_IsEnabledClock(LL_APB1_GRP1_PERIPH_DAC12);
    LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_DAC2 |
                             LL_APB4_GRP1_PERIPH_COMP12 |
                             LL_APB4_GRP1_PERIPH_DTS);
    (void)LL_APB4_GRP1_IsEnabledClock(LL_APB4_GRP1_PERIPH_DTS);
    DataSyncBarrier();

    // Safe boot GPIO levels: RAIL_PWR_SV=1 (off), RAIL_EN=0, DAC_XSMT=0.
    gpio::ConfigureOutputPin(GPIOE, bsp::pins::kRailPwrSv.Mask(), true,
                             LL_GPIO_SPEED_FREQ_HIGH);
    gpio::ConfigureOutputPin(GPIOE, bsp::pins::kRailEn.Mask(), false,
                             LL_GPIO_SPEED_FREQ_HIGH);
    gpio::ConfigureOutputPin(GPIOD, bsp::pins::kDacXsmt.Mask(), false,
                             LL_GPIO_SPEED_FREQ_HIGH);
    gpio::ConfigureAnalogPin(GPIOA, bsp::pins::kLedBrightness.Mask());
    gpio::ConfigureAnalogPin(GPIOB, bsp::pins::kMonPos.Mask());
    gpio::ConfigureAnalogPin(GPIOE, bsp::pins::kMonNeg.Mask());

    // 2. DAC1 CH1 & CH2: internal rail comparator references (unbuffered).
    ConfigureDac1InternalChannel(LL_DAC_CHANNEL_1, bsp::kDac1RailThresholdCode);
    ConfigureDac1InternalChannel(LL_DAC_CHANNEL_2, bsp::kDac1RailThresholdCode);

    // 3. DAC2 CH1: buffered PA6 LED brightness output at 25% full scale.
    LL_DAC_ConfigOutput(DAC2, LL_DAC_CHANNEL_1, LL_DAC_OUTPUT_MODE_NORMAL,
                        LL_DAC_OUTPUT_BUFFER_ENABLE,
                        LL_DAC_OUTPUT_CONNECT_GPIO);
    LL_DAC_DisableTrigger(DAC2, LL_DAC_CHANNEL_1);
    LL_DAC_Enable(DAC2, LL_DAC_CHANNEL_1);
    LL_DAC_ConvertData12RightAligned(DAC2, LL_DAC_CHANNEL_1,
                                     bsp::kDac2LedFullScale / 4U);

    // 4. COMP1 (PB2) & COMP2 (PE9): leave EXTI 20/21 masked until armed.
    LL_EXTI_DisableIT_0_31(kCompExtiLines);
    LL_EXTI_ClearFlag_0_31(kCompExtiLines);
    ConfigureRailComparator(COMP1, LL_COMP_INPUT_MINUS_DAC1_CH1,
                            LL_COMP_INPUT_PLUS_IO2);
    ConfigureRailComparator(COMP2, LL_COMP_INPUT_MINUS_DAC1_CH2,
                            LL_COMP_INPUT_PLUS_IO1);

    // 5. DTS thermal monitoring (Priority 3).
    ConfigureDtsMonitor();

    // 6. Set COMP_IRQn priority to 0; ArmComparators() enables the IRQ.
    NVIC_SetPriority(COMP_IRQn, pal::InterruptPriority::kCompFault);
    DataSyncBarrier();
#endif
  }
}

void Stm32H7PowerHardware::SetRailPwrSv(bool level) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    constexpr uint32_t kMask = bsp::pins::kRailPwrSv.Mask();
    GPIOE->BSRR = level ? kMask : (kMask << 16U);
#endif
  } else {
    (void)level;
  }
}

void Stm32H7PowerHardware::SetRailEn(bool enabled) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    constexpr uint32_t kMask = bsp::pins::kRailEn.Mask();
    GPIOE->BSRR = enabled ? kMask : (kMask << 16U);
#endif
  } else {
    (void)enabled;
  }
}

void Stm32H7PowerHardware::SetDacXsmt(bool unmuted) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    constexpr uint32_t kMask = bsp::pins::kDacXsmt.Mask();
    GPIOD->BSRR = unmuted ? kMask : (kMask << 16U);
#endif
  } else {
    (void)unmuted;
  }
}

void Stm32H7PowerHardware::ArmComparators() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_COMP_Enable(COMP1);
    LL_COMP_Enable(COMP2);
    LL_EXTI_DisableRisingTrig_0_31(kCompExtiLines);
    LL_EXTI_EnableFallingTrig_0_31(kCompExtiLines);
    LL_EXTI_ClearFlag_0_31(kCompExtiLines);
    LL_EXTI_EnableIT_0_31(kCompExtiLines);
    NVIC_SetPriority(COMP_IRQn, pal::InterruptPriority::kCompFault);
    NVIC_ClearPendingIRQ(COMP_IRQn);
    NVIC_EnableIRQ(COMP_IRQn);
    DataSyncBarrier();
#endif
  }
}

void Stm32H7PowerHardware::DisarmComparators() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_EXTI_DisableIT_0_31(kCompExtiLines);
    LL_EXTI_ClearFlag_0_31(kCompExtiLines);
    NVIC_DisableIRQ(COMP_IRQn);
    NVIC_ClearPendingIRQ(COMP_IRQn);
    DataSyncBarrier();
#endif
  }
}

CLAK2_ITCMFUNC bool Stm32H7PowerHardware::IsRailsGood() const noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return (LL_COMP_ReadOutputLevel(COMP1) == LL_COMP_OUTPUT_LEVEL_HIGH) &&
           (LL_COMP_ReadOutputLevel(COMP2) == LL_COMP_OUTPUT_LEVEL_HIGH);
#endif
  } else {
    return false;
  }
}

CLAK2_ITCMFUNC void Stm32H7PowerHardware::ClearCompExtiFlags() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_EXTI_ClearFlag_0_31(kCompExtiLines);
    DataSyncBarrier();
#endif
  }
}

void Stm32H7PowerHardware::ClearDtsFlags() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    DTS->ICIFR = DTS_ICIFR_TS1_CITEF | DTS_ICIFR_TS1_CITLF |
                 DTS_ICIFR_TS1_CITHF | DTS_ICIFR_TS1_CAITEF |
                 DTS_ICIFR_TS1_CAITLF | DTS_ICIFR_TS1_CAITHF;
#endif
  }
}

void Stm32H7PowerHardware::DisableDtsInterrupts() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    DTS->ITENR = 0U;
    NVIC_DisableIRQ(DTS_IRQn);
    DataSyncBarrier();
#endif
  }
}

void Stm32H7PowerHardware::SetLedBrightness(uint16_t code_12bit) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t clamped = (code_12bit > bsp::kDac2LedFullScale)
                                 ? bsp::kDac2LedFullScale
                                 : static_cast<uint32_t>(code_12bit);
    LL_DAC_ConvertData12RightAligned(DAC2, LL_DAC_CHANNEL_1, clamped);
#endif
  } else {
    (void)code_12bit;
  }
}

} // namespace clak2::target::stm32h7

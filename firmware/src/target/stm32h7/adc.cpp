#include "clak2/target/stm32h7/adc.hpp"

#include <cstdint>
#include <expected>

#include "clak2/bsp/dma_mapping.hpp"
#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/pal/adc.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/pal/nvic.hpp"
#include "clak2/target/stm32h7/gpio_util.hpp"
#include "stm32h7xx_ll_adc.h"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_dma.h"
#include "stm32h7xx_ll_dmamux.h"
#include "stm32h7xx_ll_gpio.h"
#include "stm32h7xx_ll_opamp.h"
#include "stm32h7xx_ll_tim.h"
#endif

namespace clak2::target::stm32h7 {

CLAK2_DMA_BUFFER constinit uint16_t g_adc_dma_sample{0U};

static_assert(bsp::pins::kVolOpampIn.port == bsp::pins::Port::kB &&
              bsp::pins::kVolOpampIn.index == 0U);
static_assert(bsp::pins::kVolOpampOut.port == bsp::pins::Port::kC &&
              bsp::pins::kVolOpampOut.index == 4U);

#if CLAK2_ARM_TARGET
static_assert(LL_DMAMUX1_REQ_ADC1 == bsp::dma::kDmamux1ReqAdc1,
              "DMAMUX1 ADC1 request ID parity mismatch");
static_assert(LL_DMA_STREAM_0 == bsp::dma::kAdc1Stream,
              "DMA1 Stream 0 constant parity mismatch");
static_assert(DMA_LISR_TCIF0 == DMA_LIFCR_CTCIF0);
static_assert(DMA_LISR_HTIF0 == DMA_LIFCR_CHTIF0);
static_assert(DMA_LISR_TEIF0 == DMA_LIFCR_CTEIF0);
static_assert(DMA_LISR_DMEIF0 == DMA_LIFCR_CDMEIF0);
static_assert(DMA_LISR_FEIF0 == DMA_LIFCR_CFEIF0);
static_assert(LL_GPIO_PIN_0 == bsp::pins::kVolOpampIn.Mask());
static_assert(LL_GPIO_PIN_4 == bsp::pins::kVolOpampOut.Mask());
#endif

namespace {

#if CLAK2_ARM_TARGET
constexpr uint32_t kMaxWaitLoops = 100'000U;
constexpr uint32_t kStream0FlagsMask = DMA_LISR_TCIF0 | DMA_LISR_HTIF0 |
                                       DMA_LISR_TEIF0 | DMA_LISR_DMEIF0 |
                                       DMA_LISR_FEIF0;
constexpr uint32_t kStream0AllClearFlags = DMA_LIFCR_CTCIF0 | DMA_LIFCR_CHTIF0 |
                                           DMA_LIFCR_CTEIF0 |
                                           DMA_LIFCR_CDMEIF0 | DMA_LIFCR_CFEIF0;

[[nodiscard]] bool WaitStream0Disabled() noexcept {
  for (uint32_t i = 0U; i < kMaxWaitLoops; ++i) {
    if (LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_0) == 0U) {
      return true;
    }
  }
  return LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_0) == 0U;
}

[[nodiscard]] bool QuiesceAdcDmaStream0() noexcept {
  LL_DMA_DisableStream(DMA1, LL_DMA_STREAM_0);
  const bool disabled = WaitStream0Disabled();
  DMA1->LIFCR = kStream0AllClearFlags;
  return disabled;
}

[[nodiscard]] bool WaitAdc1Disabled() noexcept {
  for (uint32_t i = 0U; i < kMaxWaitLoops; ++i) {
    if (LL_ADC_IsEnabled(ADC1) == 0U && LL_ADC_IsDisableOngoing(ADC1) == 0U) {
      return true;
    }
  }
  return LL_ADC_IsEnabled(ADC1) == 0U;
}

void EnableAdcClocksAndPins() noexcept {
  LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOB |
                           LL_AHB4_GRP1_PERIPH_GPIOC);
  (void)LL_AHB4_GRP1_IsEnabledClock(LL_AHB4_GRP1_PERIPH_GPIOB);
  DataSyncBarrier();

  gpio::ConfigureAnalogPin(GPIOB, LL_GPIO_PIN_0);
  gpio::ConfigureAnalogPin(GPIOC, LL_GPIO_PIN_4);

  LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_OPAMP);
  (void)LL_APB1_GRP2_IsEnabledClock(LL_APB1_GRP2_PERIPH_OPAMP);

  LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_ADC12 |
                           LL_AHB1_GRP1_PERIPH_DMA1);
  (void)LL_AHB1_GRP1_IsEnabledClock(LL_AHB1_GRP1_PERIPH_ADC12);

  LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_TIM6);
  (void)LL_APB1_GRP1_IsEnabledClock(LL_APB1_GRP1_PERIPH_TIM6);
  DataSyncBarrier();
}

void ConfigureOpamp1Follower() noexcept {
  // Unity-gain voltage follower on PB0 (VINP0).
  LL_OPAMP_SetMode(OPAMP1, LL_OPAMP_MODE_FOLLOWER);
  LL_OPAMP_SetInputNonInverting(OPAMP1, LL_OPAMP_INPUT_NONINVERT_IO0);
  LL_OPAMP_SetPowerMode(OPAMP1, LL_OPAMP_POWERMODE_NORMAL);
  LL_OPAMP_Enable(OPAMP1);
}

[[nodiscard]] bool WakeAndCalibrateAdc1() noexcept {
  if (LL_ADC_IsEnabled(ADC1) != 0U) {
    LL_ADC_Disable(ADC1);
    (void)WaitAdc1Disabled();
  }
  LL_ADC_SetCommonClock(ADC12_COMMON, LL_ADC_CLOCK_ASYNC_DIV4);
  // STM32H7B0 (ADC_VER_V5_3) includes a mandatory internal /2 divider:
  // 48 MHz / 4 / 2 = 6.0 MHz <= 6.25 MHz (RM0455 §27.4.3 & §27.6.3).
  LL_ADC_SetBoostMode(ADC1, LL_ADC_BOOST_MODE_6MHZ25);
  LL_ADC_DisableDeepPowerDown(ADC1);
  LL_ADC_EnableInternalRegulator(ADC1);

  bool ldo_ready = false;
  for (uint32_t i = 0U; i < kMaxWaitLoops; ++i) {
    if (LL_ADC_IsActiveFlag_LDORDY(ADC1) != 0U) {
      ldo_ready = true;
      break;
    }
  }
  if (!ldo_ready) {
    return false;
  }

  LL_ADC_SetChannelSingleDiff(ADC1, LL_ADC_CHANNEL_4, LL_ADC_SINGLE_ENDED);
  LL_ADC_StartCalibration(ADC1, LL_ADC_CALIB_OFFSET, LL_ADC_SINGLE_ENDED);
  for (uint32_t i = 0U; i < kMaxWaitLoops; ++i) {
    if (LL_ADC_IsCalibrationOnGoing(ADC1) == 0U) {
      return true;
    }
  }
  return false;
}

void ConfigureAdc1Regular() noexcept {
  // 16-bit, PCSEL for CH4, 64.5 cycles, 64x OVS >> 6, TIM6 TRGO rising edge,
  // unlimited circular DMA, overwrite on overrun.
  LL_ADC_SetResolution(ADC1, LL_ADC_RESOLUTION_16B);
  LL_ADC_SetChannelPreselection(ADC1, LL_ADC_CHANNEL_4);
  LL_ADC_REG_SetSequencerLength(ADC1, LL_ADC_REG_SEQ_SCAN_DISABLE);
  LL_ADC_REG_SetSequencerRanks(ADC1, LL_ADC_REG_RANK_1, LL_ADC_CHANNEL_4);
  LL_ADC_SetChannelSamplingTime(ADC1, LL_ADC_CHANNEL_4,
                                LL_ADC_SAMPLINGTIME_64CYCLES_5);
  LL_ADC_SetOverSamplingScope(ADC1, LL_ADC_OVS_GRP_REGULAR_CONTINUED);
  LL_ADC_ConfigOverSamplingRatioShift(ADC1, 64UL, LL_ADC_OVS_SHIFT_RIGHT_6);
  LL_ADC_REG_SetTriggerSource(ADC1, LL_ADC_REG_TRIG_EXT_TIM6_TRGO);
  LL_ADC_REG_SetTriggerEdge(ADC1, LL_ADC_REG_TRIG_EXT_RISING);
  LL_ADC_REG_SetDataTransferMode(ADC1, LL_ADC_REG_DMA_TRANSFER_UNLIMITED);
  LL_ADC_REG_SetOverrun(ADC1, LL_ADC_REG_OVR_DATA_OVERWRITTEN);
}

void ConfigureAdc1Dma() noexcept {
  // DMA1_Stream0 + DMAMUX1 ch0 -> Non-Cacheable g_adc_dma_sample (Priority 5).
  (void)QuiesceAdcDmaStream0();

  LL_DMAMUX_SetRequestID(DMAMUX1_Channel0, LL_DMAMUX_CHANNEL_0,
                         LL_DMAMUX1_REQ_ADC1);
  LL_DMA_ConfigAddresses(
      DMA1, LL_DMA_STREAM_0,
      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&ADC1->DR)),
      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_adc_dma_sample)),
      LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
  LL_DMA_SetDataLength(DMA1, LL_DMA_STREAM_0, 1U);
  LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_STREAM_0,
                                  LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
  LL_DMA_SetMode(DMA1, LL_DMA_STREAM_0, LL_DMA_MODE_CIRCULAR);
  LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_STREAM_0, LL_DMA_PERIPH_NOINCREMENT);
  LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_STREAM_0, LL_DMA_MEMORY_NOINCREMENT);
  LL_DMA_SetPeriphSize(DMA1, LL_DMA_STREAM_0, LL_DMA_PDATAALIGN_HALFWORD);
  LL_DMA_SetMemorySize(DMA1, LL_DMA_STREAM_0, LL_DMA_MDATAALIGN_HALFWORD);
  LL_DMA_SetStreamPriorityLevel(DMA1, LL_DMA_STREAM_0, LL_DMA_PRIORITY_LOW);
  LL_DMA_DisableFifoMode(DMA1, LL_DMA_STREAM_0);

  LL_DMA_EnableIT_TE(DMA1, LL_DMA_STREAM_0);
  LL_DMA_EnableIT_DME(DMA1, LL_DMA_STREAM_0);
  NVIC_SetPriority(DMA1_Stream0_IRQn,
                   static_cast<uint32_t>(pal::InterruptPriority::kAdcDma));
  NVIC_EnableIRQ(DMA1_Stream0_IRQn);
}

void ConfigureTim6Trigger() noexcept {
  // Exact 100.000 Hz TRGO update events; force shadow reload via UG.
  LL_TIM_DisableCounter(TIM6);
  LL_TIM_SetPrescaler(TIM6, Stm32H7VolumeAdc::kTim6Prescaler);
  LL_TIM_SetAutoReload(TIM6, Stm32H7VolumeAdc::kTim6AutoReload);
  LL_TIM_SetTriggerOutput(TIM6, LL_TIM_TRGO_UPDATE);
  TIM6->EGR = TIM_EGR_UG;
  TIM6->SR = 0U;
}
#endif

} // namespace

void Stm32H7VolumeAdc::Initialize() noexcept {
  g_adc_dma_sample = 0U;
  running_ = false;
  calibration_ok_ = false;
  initialized_ = false;

  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    EnableAdcClocksAndPins();
    ConfigureOpamp1Follower();
    if (WakeAndCalibrateAdc1()) {
      calibration_ok_ = true;
      ConfigureAdc1Regular();
      ConfigureAdc1Dma();
      ConfigureTim6Trigger();
    }
#endif
  } else {
    calibration_ok_ = true;
  }

  initialized_ = true;
}

std::expected<void, pal::AdcError> Stm32H7VolumeAdc::Start() noexcept {
  if (!initialized_) {
    return std::unexpected(pal::AdcError::kNotReady);
  }
  if (!calibration_ok_) {
    return std::unexpected(pal::AdcError::kCalibrationFailed);
  }

  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_TIM_DisableCounter(TIM6);
    if (!QuiesceAdcDmaStream0()) {
      return std::unexpected(pal::AdcError::kDmaStartFailed);
    }

    LL_DMA_SetDataLength(DMA1, LL_DMA_STREAM_0, 1U);
    DataSyncBarrier();
    LL_DMA_EnableStream(DMA1, LL_DMA_STREAM_0);

    LL_ADC_ClearFlag_ADRDY(ADC1);
    LL_ADC_ClearFlag_OVR(ADC1);
    LL_ADC_Enable(ADC1);

    bool adc_ready = false;
    for (uint32_t i = 0U; i < kMaxWaitLoops; ++i) {
      if (LL_ADC_IsActiveFlag_ADRDY(ADC1) != 0U) {
        adc_ready = true;
        break;
      }
    }
    if (!adc_ready) {
      (void)QuiesceAdcDmaStream0();
      return std::unexpected(pal::AdcError::kNotReady);
    }

    LL_ADC_REG_StartConversion(ADC1);
    LL_TIM_EnableCounter(TIM6);
#endif
  }

  running_ = true;
  return {};
}

void Stm32H7VolumeAdc::Stop() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_TIM_DisableCounter(TIM6);

    if (LL_ADC_IsEnabled(ADC1) != 0U) {
      LL_ADC_REG_StopConversion(ADC1);
      for (uint32_t i = 0U; i < kMaxWaitLoops; ++i) {
        if (LL_ADC_REG_IsStopConversionOngoing(ADC1) == 0U) {
          break;
        }
      }
      LL_ADC_Disable(ADC1);
      (void)WaitAdc1Disabled();
    }

    (void)QuiesceAdcDmaStream0();
#endif
  }
  running_ = false;
}

uint16_t Stm32H7VolumeAdc::ReadLatestRaw() const noexcept {
  return *static_cast<const volatile uint16_t *>(&g_adc_dma_sample);
}

bool Stm32H7VolumeAdc::IsRunning() const noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return running_ && (LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_0) != 0U);
#endif
  } else {
    return running_;
  }
}

void Stm32H7VolumeAdc::OnDma1Stream0Isr() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t active = DMA1->LISR & kStream0FlagsMask;
    if (active != 0U) {
      DMA1->LIFCR = active;
    }
#endif
  }
}

} // namespace clak2::target::stm32h7

#include "clak2/target/stm32h7/sai.hpp"

#include <cstdint>
#include <expected>

#include "clak2/bsp/board_config.hpp"
#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/common.hpp"
#include "clak2/pal/sai.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include <array>

#include "clak2/pal/nvic.hpp"
#include "clak2/target/stm32h7/gpio_util.hpp"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_gpio.h"
#endif

namespace clak2::target::stm32h7 {

static_assert(bsp::kSaiKernelClockHz / (kAudioSampleRate48k * 256U) ==
              Stm32H7Sai2Tx::kSaiMckDiv48k);
static_assert(bsp::kSaiKernelClockHz / (kAudioSampleRate96k * 256U) ==
              Stm32H7Sai2Tx::kSaiMckDiv96k);
static_assert(bsp::pins::kSai2SdA.port == bsp::pins::Port::kD &&
              bsp::pins::kSai2SdA.index == 11U &&
              bsp::pins::kSai2SdA.alternate == 10U);
static_assert(bsp::pins::kSai2FsA.port == bsp::pins::Port::kD &&
              bsp::pins::kSai2FsA.index == 12U &&
              bsp::pins::kSai2FsA.alternate == 10U);
static_assert(bsp::pins::kSai2SckA.port == bsp::pins::Port::kD &&
              bsp::pins::kSai2SckA.index == 13U &&
              bsp::pins::kSai2SckA.alternate == 10U);
static_assert(bsp::pins::kSai2MclkA.port == bsp::pins::Port::kE &&
              bsp::pins::kSai2MclkA.index == 0U &&
              bsp::pins::kSai2MclkA.alternate == 10U);

namespace {

#if CLAK2_ARM_TARGET
static_assert(LL_GPIO_PIN_11 == bsp::pins::kSai2SdA.Mask());
static_assert(LL_GPIO_PIN_12 == bsp::pins::kSai2FsA.Mask());
static_assert(LL_GPIO_PIN_13 == bsp::pins::kSai2SckA.Mask());
static_assert(LL_GPIO_PIN_0 == bsp::pins::kSai2MclkA.Mask());

constexpr uint32_t kMaxSaiDisableWaitLoops = 100'000U;
constexpr uint32_t kAllSaiClearFlags =
    SAI_xCLRFR_COVRUDR | SAI_xCLRFR_CMUTEDET | SAI_xCLRFR_CWCKCFG |
    SAI_xCLRFR_CCNRDY | SAI_xCLRFR_CAFSDET |
    SAI_xCLRFR_CLFSDET; // keep reserved bit 3 (CFREQ) clear
static_assert(kAllSaiClearFlags == 0x77UL,
              "SAI2 CLRFR mask must clear all error flags except CFREQ");
constexpr uint32_t kSaiSlot0And1Mask = 0x3UL;
#endif

} // namespace

void Stm32H7Sai2Tx::InitializePinsAndClock() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOD |
                             LL_AHB4_GRP1_PERIPH_GPIOE);
    (void)LL_AHB4_GRP1_IsEnabledClock(LL_AHB4_GRP1_PERIPH_GPIOD);
    DataSyncBarrier();

    constexpr std::array<uint32_t, 3U> kGpiodSaiPins{
        LL_GPIO_PIN_11,
        LL_GPIO_PIN_12,
        LL_GPIO_PIN_13,
    };
    for (const uint32_t pin : kGpiodSaiPins) {
      gpio::ConfigureAfPin(GPIOD, pin, LL_GPIO_AF_10, LL_GPIO_SPEED_FREQ_HIGH,
                           LL_GPIO_PULL_NO, true);
    }
    gpio::ConfigureAfPin(GPIOE, LL_GPIO_PIN_0, LL_GPIO_AF_10,
                         LL_GPIO_SPEED_FREQ_HIGH, LL_GPIO_PULL_NO, false);

    LL_APB2_GRP1_EnableClock(LL_APB2_GRP1_PERIPH_SAI2);
    (void)LL_APB2_GRP1_IsEnabledClock(LL_APB2_GRP1_PERIPH_SAI2);
    DataSyncBarrier();

    NVIC_SetPriority(SAI2_IRQn,
                     static_cast<uint32_t>(pal::InterruptPriority::kSaiError));
    NVIC_EnableIRQ(SAI2_IRQn);
#endif
  }
  clock_initialized_ = true;
}

std::expected<void, pal::SaiError>
Stm32H7Sai2Tx::ConfigureMasterTx(const pal::SaiAudioConfig &cfg) noexcept {
  uint32_t mckdiv = 0U;
  if (cfg.sample_rate_hz == kAudioSampleRate48k) {
    mckdiv = kSaiMckDiv48k;
  } else if (cfg.sample_rate_hz == kAudioSampleRate96k) {
    mckdiv = kSaiMckDiv96k;
  } else {
    return std::unexpected(pal::SaiError::kWrongClockConfig);
  }
  if (cfg.slot_bits != 32U || cfg.channels != 2U) {
    return std::unexpected(pal::SaiError::kWrongClockConfig);
  }
  if (!clock_initialized_) {
    return std::unexpected(pal::SaiError::kClockNotReady);
  }

  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    Disable();
    // Clear MCKEN and OUTDRIV before updating MCKDIV/FRCR/SLOTR (RM0455
    // §56.4.8 p.2168 & §56.6.2 p.2197).
    SAI2_Block_A->CR1 = 0U;

    // Master TX (MODE=00), Free protocol (PRTCFG=00), 32-bit (DS=111), MSB
    // first, falling-edge TX update (CKSTR=1, matches PCM5122 BCKP=0), async
    // (SYNCEN=00), stereo (MONO=0), NODIV=0, MCKDIV=4 (48 kHz) or 2 (96 kHz).
    const uint32_t cr1_cfg =
        SAI_xCR1_DS_Msk | SAI_xCR1_CKSTR | (mckdiv << SAI_xCR1_MCKDIV_Pos);
    SAI2_Block_A->CR1 = cr1_cfg;

    // FIFO threshold half-full (FTH=010) and flush FIFO (FFLUSH=1).
    SAI2_Block_A->CR2 = SAI_xCR2_FTH_1 | SAI_xCR2_FFLUSH;

    // 64-bit frame (FRL=63), 32-bit WS active length (FSALL=31), FSDEF=1,
    // FSPOL=0 (active-low LRCK), FSOFF=1 (I2S 1-bit offset).
    constexpr uint32_t kFrcr = (63UL << SAI_xFRCR_FRL_Pos) |
                               (31UL << SAI_xFRCR_FSALL_Pos) | SAI_xFRCR_FSDEF |
                               SAI_xFRCR_FSOFF;
    SAI2_Block_A->FRCR = kFrcr;

    // FBOFF=0, SLOTSZ=00 (32-bit), 2 slots (NBSLOT=1), slots 0..1 enabled.
    constexpr uint32_t kSlotr = (1UL << SAI_xSLOTR_NBSLOT_Pos) |
                                (kSaiSlot0And1Mask << SAI_xSLOTR_SLOTEN_Pos);
    SAI2_Block_A->SLOTR = kSlotr;

    SAI2_Block_A->IMR = SAI_xIMR_OVRUDRIE | SAI_xIMR_WCKCFGIE;
    SAI2_Block_A->CLRFR = kAllSaiClearFlags;

    // Enable MCLK output and drive pins only after audio block config.
    SAI2_Block_A->CR1 = cr1_cfg | SAI_xCR1_MCKEN | SAI_xCR1_OUTDRIV;
#endif
  }

  return {};
}

void Stm32H7Sai2Tx::EnableDmaRequest() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t cr1 = SAI2_Block_A->CR1;
    SAI2_Block_A->CR1 = cr1 | SAI_xCR1_DMAEN;
#endif
  }
}

void Stm32H7Sai2Tx::DisableDmaRequest() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t cr1 = SAI2_Block_A->CR1;
    SAI2_Block_A->CR1 = cr1 & ~SAI_xCR1_DMAEN;
#endif
  }
}

void Stm32H7Sai2Tx::Enable() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t cr1 = SAI2_Block_A->CR1;
    SAI2_Block_A->CR1 = cr1 | SAI_xCR1_SAIEN;
#endif
  }
  enabled_ = true;
}

void Stm32H7Sai2Tx::Disable() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t cr1 = SAI2_Block_A->CR1;
    SAI2_Block_A->CR1 = cr1 & ~SAI_xCR1_SAIEN;
    for (uint32_t i = 0U; i < kMaxSaiDisableWaitLoops; ++i) {
      if ((SAI2_Block_A->CR1 & SAI_xCR1_SAIEN) == 0U) {
        break;
      }
    }
#endif
  }
  enabled_ = false;
}

bool Stm32H7Sai2Tx::IsEnabled() const noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return (SAI2_Block_A->CR1 & SAI_xCR1_SAIEN) != 0U;
#endif
  } else {
    return enabled_;
  }
}

void Stm32H7Sai2Tx::ClearErrorFlags() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    SAI2_Block_A->CLRFR = kAllSaiClearFlags;
#endif
  }
}

void Stm32H7Sai2Tx::DisableErrorInterrupts() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t imr = SAI2_Block_A->IMR;
    SAI2_Block_A->IMR = imr & ~(SAI_xIMR_OVRUDRIE | SAI_xIMR_WCKCFGIE);
#endif
  }
}

} // namespace clak2::target::stm32h7

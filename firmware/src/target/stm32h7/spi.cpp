#include "clak2/target/stm32h7/spi.hpp"

#include <cstdint>
#include <expected>
#include <span>

#include "clak2/bsp/board_config.hpp"
#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/pal/spi.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include <array>
#include <cstddef>

#include "clak2/pal/timer.hpp"
#include "clak2/target/stm32h7/gpio_util.hpp"
#include "clak2/target/stm32h7/system_timer.hpp"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_gpio.h"
#include "stm32h7xx_ll_spi.h"
#endif

namespace clak2::target::stm32h7 {

static_assert(bsp::kSpi2KernelClockHz / 32U == bsp::kSpi2SckHz,
              "SPI2 prescaler /32 must produce 1.5 Mbps SCK");
static_assert(bsp::pins::kSpi2Nss.port == bsp::pins::Port::kB &&
                  bsp::pins::kSpi2Nss.index == 12U &&
                  bsp::pins::kSpi2Nss.alternate == 5U,
              "SPI2 NSS pin mapping mismatch");
static_assert(bsp::pins::kSpi2Sck.port == bsp::pins::Port::kB &&
                  bsp::pins::kSpi2Sck.index == 13U &&
                  bsp::pins::kSpi2Sck.alternate == 5U,
              "SPI2 SCK pin mapping mismatch");
static_assert(bsp::pins::kSpi2Miso.port == bsp::pins::Port::kB &&
                  bsp::pins::kSpi2Miso.index == 14U &&
                  bsp::pins::kSpi2Miso.alternate == 5U,
              "SPI2 MISO pin mapping mismatch");
static_assert(bsp::pins::kSpi2Mosi.port == bsp::pins::Port::kB &&
                  bsp::pins::kSpi2Mosi.index == 15U &&
                  bsp::pins::kSpi2Mosi.alternate == 5U,
              "SPI2 MOSI pin mapping mismatch");

namespace {

class ScopedBusyFlag {
public:
  explicit ScopedBusyFlag(bool &flag) noexcept : flag_(flag) { flag_ = true; }

  ~ScopedBusyFlag() noexcept { flag_ = false; }

  ScopedBusyFlag(const ScopedBusyFlag &) = delete;
  ScopedBusyFlag &operator=(const ScopedBusyFlag &) = delete;
  ScopedBusyFlag(ScopedBusyFlag &&) = delete;
  ScopedBusyFlag &operator=(ScopedBusyFlag &&) = delete;

private:
  bool &flag_;
};

#if CLAK2_ARM_TARGET
static_assert(LL_GPIO_PIN_12 == bsp::pins::kSpi2Nss.Mask());
static_assert(LL_GPIO_PIN_13 == bsp::pins::kSpi2Sck.Mask());
static_assert(LL_GPIO_PIN_14 == bsp::pins::kSpi2Miso.Mask());
static_assert(LL_GPIO_PIN_15 == bsp::pins::kSpi2Mosi.Mask());

constexpr uint32_t kAllSpi2IfcrFlags =
    SPI_IFCR_EOTC | SPI_IFCR_TXTFC | SPI_IFCR_OVRC | SPI_IFCR_TIFREC |
    SPI_IFCR_MODFC | SPI_IFCR_SUSPC | SPI_IFCR_TSERFC;

void FinishSpi2Transfer() noexcept {
  SPI2->IFCR = kAllSpi2IfcrFlags;
  LL_SPI_Disable(SPI2);
}
#endif

} // namespace

void Stm32H7Spi2Bus::Initialize() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOB);
    (void)LL_AHB4_GRP1_IsEnabledClock(LL_AHB4_GRP1_PERIPH_GPIOB);

    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_SPI2);
    (void)LL_APB1_GRP1_IsEnabledClock(LL_APB1_GRP1_PERIPH_SPI2);
    DataSyncBarrier();

    constexpr std::array<uint32_t, 4U> kSpi2Pins{
        LL_GPIO_PIN_12,
        LL_GPIO_PIN_13,
        LL_GPIO_PIN_14,
        LL_GPIO_PIN_15,
    };
    for (const uint32_t pin : kSpi2Pins) {
      gpio::ConfigureAfPin(GPIOB, pin, LL_GPIO_AF_5, LL_GPIO_SPEED_FREQ_HIGH,
                           LL_GPIO_PULL_NO, true);
    }

    LL_SPI_Disable(SPI2);
    LL_SPI_SetMode(SPI2, LL_SPI_MODE_MASTER);
    LL_SPI_SetTransferDirection(SPI2, LL_SPI_FULL_DUPLEX);
    LL_SPI_SetDataWidth(SPI2, LL_SPI_DATAWIDTH_8BIT);
    LL_SPI_SetClockPolarity(SPI2, LL_SPI_POLARITY_LOW);
    LL_SPI_SetClockPhase(SPI2, LL_SPI_PHASE_2EDGE);
    LL_SPI_SetNSSMode(SPI2, LL_SPI_NSS_HARD_OUTPUT);
    LL_SPI_SetBaudRatePrescaler(SPI2, LL_SPI_BAUDRATEPRESCALER_DIV32);
    LL_SPI_SetTransferBitOrder(SPI2, LL_SPI_MSB_FIRST);
    LL_SPI_SetFIFOThreshold(SPI2, LL_SPI_FIFO_TH_02DATA);
    LL_SPI_DisableNSSPulseMgt(SPI2);
    LL_SPI_SetMasterSSIdleness(SPI2, LL_SPI_SS_IDLENESS_01CYCLE);
    LL_SPI_EnableGPIOControl(SPI2);
    SPI2->IFCR = kAllSpi2IfcrFlags;
#endif
  }
  busy_ = false;
  initialized_ = true;
}

std::expected<void, pal::SpiError>
Stm32H7Spi2Bus::Transmit(std::span<const uint8_t> tx,
                         uint32_t timeout_ms) noexcept {
  return TransferImpl(tx, {}, false, timeout_ms);
}

std::expected<void, pal::SpiError>
Stm32H7Spi2Bus::TransmitReceive(std::span<const uint8_t> tx,
                                std::span<uint8_t> rx,
                                uint32_t timeout_ms) noexcept {
  return TransferImpl(tx, rx, true, timeout_ms);
}

CLAK2_AXI_COLD std::expected<void, pal::SpiError>
Stm32H7Spi2Bus::TransferImpl(std::span<const uint8_t> tx, std::span<uint8_t> rx,
                             bool capture_rx, uint32_t timeout_ms) noexcept {
  if (!initialized_ || timer_ == nullptr || busy_) {
    return std::unexpected(pal::SpiError::kNotReady);
  }
  if (tx.empty() || tx.size() > 0xFFFFU ||
      (capture_rx && (rx.size() != tx.size()))) {
    return std::unexpected(pal::SpiError::kInvalidArgument);
  }

  const ScopedBusyFlag busy_guard(busy_);

  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_SPI_Disable(SPI2);
    SPI2->IFCR = kAllSpi2IfcrFlags;
    LL_SPI_SetTransferSize(SPI2, static_cast<uint32_t>(tx.size()));
    LL_SPI_Enable(SPI2);
    LL_SPI_StartMasterTransfer(SPI2);

    const uint32_t start_ms = timer_->GetTickMs();
    const size_t total = tx.size();
    size_t tx_idx = 0U;
    size_t rx_idx = 0U;

    while (true) {
      if (LL_SPI_IsActiveFlag_OVR(SPI2) != 0U) {
        FinishSpi2Transfer();
        return std::unexpected(pal::SpiError::kOverrun);
      }
      if (LL_SPI_IsActiveFlag_MODF(SPI2) != 0U ||
          LL_SPI_IsActiveFlag_FRE(SPI2) != 0U) {
        FinishSpi2Transfer();
        return std::unexpected(pal::SpiError::kBusError);
      }

      while (tx_idx < total && LL_SPI_IsActiveFlag_TXP(SPI2) != 0U) {
        LL_SPI_TransmitData8(SPI2, tx[tx_idx]);
        ++tx_idx;
      }

      while (rx_idx < total && (LL_SPI_IsActiveFlag_RXP(SPI2) != 0U ||
                                LL_SPI_IsActiveFlag_EOT(SPI2) != 0U)) {
        const uint8_t rx_byte = LL_SPI_ReceiveData8(SPI2);
        if (capture_rx) {
          rx[rx_idx] = rx_byte;
        }
        ++rx_idx;
      }

      if (rx_idx >= total && LL_SPI_IsActiveFlag_EOT(SPI2) != 0U) {
        break;
      }

      if (pal::HasElapsedMs(timer_->GetTickMs(), start_ms, timeout_ms)) {
        FinishSpi2Transfer();
        return std::unexpected(pal::SpiError::kTimeout);
      }
    }

    FinishSpi2Transfer();
#endif
  } else {
    (void)rx;
    (void)timeout_ms;
  }

  return {};
}

bool Stm32H7Spi2Bus::IsBusy() const noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return busy_ || (LL_SPI_IsEnabled(SPI2) != 0U);
#endif
  } else {
    return busy_;
  }
}

bool Stm32H7Spi2Bus::IsReady() const noexcept {
  return initialized_ && (timer_ != nullptr) && !IsBusy();
}

} // namespace clak2::target::stm32h7

#include "clak2/target/stm32h7/lpuart.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "clak2/bsp/board_config.hpp"
#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/target/stm32h7/gpio_util.hpp"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_gpio.h"
#include "stm32h7xx_ll_lpuart.h"
#endif

namespace clak2::target::stm32h7 {

static_assert(bsp::pins::kLpuart1Tx.port == bsp::pins::Port::kB &&
                  bsp::pins::kLpuart1Tx.index == 6U &&
                  bsp::pins::kLpuart1Tx.alternate == 8U,
              "LPUART1 TX pin mapping must be PB6 AF8");
static_assert(bsp::pins::kLpuart1Rx.port == bsp::pins::Port::kB &&
                  bsp::pins::kLpuart1Rx.index == 7U &&
                  bsp::pins::kLpuart1Rx.alternate == 8U,
              "LPUART1 RX pin mapping must be PB7 AF8");

#if CLAK2_ARM_TARGET
static_assert(LL_GPIO_PIN_6 == bsp::pins::kLpuart1Tx.Mask());
static_assert(LL_GPIO_PIN_7 == bsp::pins::kLpuart1Rx.Mask());
static_assert(LL_GPIO_AF_8 == bsp::pins::kLpuart1Tx.alternate);
static_assert(LL_GPIO_AF_8 == bsp::pins::kLpuart1Rx.alternate);
#endif

void Stm32H7Lpuart1::Initialize() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOB);
    (void)LL_AHB4_GRP1_IsEnabledClock(LL_AHB4_GRP1_PERIPH_GPIOB);

    LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_LPUART1);
    (void)LL_APB4_GRP1_IsEnabledClock(LL_APB4_GRP1_PERIPH_LPUART1);
    DataSyncBarrier();

    // PB6: LPUART1_TX (AF8, push-pull, high speed, no pull).
    gpio::ConfigureAfPin(GPIOB, LL_GPIO_PIN_6, LL_GPIO_AF_8,
                         LL_GPIO_SPEED_FREQ_HIGH, LL_GPIO_PULL_NO, false);

    // PB7: LPUART1_RX (AF8, pull-up; reserved for future commands).
    gpio::ConfigureAfPin(GPIOB, LL_GPIO_PIN_7, LL_GPIO_AF_8,
                         LL_GPIO_SPEED_FREQ_HIGH, LL_GPIO_PULL_UP, false);

    LL_LPUART_Disable(LPUART1);
    LL_LPUART_SetDataWidth(LPUART1, LL_LPUART_DATAWIDTH_8B);
    LL_LPUART_SetStopBitsLength(LPUART1, LL_LPUART_STOPBITS_1);
    LL_LPUART_SetParity(LPUART1, LL_LPUART_PARITY_NONE);
    LL_LPUART_SetPrescaler(LPUART1, LL_LPUART_PRESCALER_DIV1);
    LL_LPUART_SetBaudRate(LPUART1, bsp::kLpuart1KernelClockHz,
                          LL_LPUART_PRESCALER_DIV1, bsp::kLpuart1BaudRate);
    LL_LPUART_SetTransferDirection(LPUART1, LL_LPUART_DIRECTION_TX_RX);
    LL_LPUART_EnableFIFO(LPUART1);
    LL_LPUART_Enable(LPUART1);

    constexpr uint32_t kTeAckSpinLimit = 100'000U;
    for (uint32_t spin = 0U; spin < kTeAckSpinLimit; ++spin) {
      if (LL_LPUART_IsActiveFlag_TEACK(LPUART1) != 0U &&
          LL_LPUART_IsActiveFlag_REACK(LPUART1) != 0U) {
        break;
      }
    }
#endif
  }

  tx_head_ = 0U;
  tx_tail_ = 0U;
  tx_count_ = 0U;
  initialized_ = true;
}

CLAK2_AXI_COLD size_t
Stm32H7Lpuart1::TryEnqueue(std::span<const uint8_t> data) noexcept {
  if (!initialized_ || data.empty() ||
      data.size() > (kTxRingCapacity - tx_count_)) {
    return 0U;
  }

  for (const uint8_t byte : data) {
    tx_buf_[tx_head_] = byte;
    tx_head_ = (tx_head_ + 1U) % kTxRingCapacity;
  }
  tx_count_ += data.size();
  return data.size();
}

CLAK2_AXI_COLD void Stm32H7Lpuart1::PumpTx() noexcept {
  if (!initialized_) {
    return;
  }

  size_t sent = 0U;
  while (tx_count_ > 0U && sent < kMaxBytesPerPump) {
    if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
      if (LL_LPUART_IsActiveFlag_TXE_TXFNF(LPUART1) == 0U) {
        break;
      }
      LL_LPUART_TransmitData8(LPUART1, tx_buf_[tx_tail_]);
#endif
    }
    tx_tail_ = (tx_tail_ + 1U) % kTxRingCapacity;
    --tx_count_;
    ++sent;
  }
}

std::optional<uint8_t> Stm32H7Lpuart1::TryReadByte() const noexcept {
  if (!initialized_) {
    return std::nullopt;
  }

  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_LPUART_ClearFlag_ORE(LPUART1);
    LL_LPUART_ClearFlag_FE(LPUART1);
    LL_LPUART_ClearFlag_NE(LPUART1);
    if (LL_LPUART_IsActiveFlag_RXNE_RXFNE(LPUART1) != 0U) {
      return LL_LPUART_ReceiveData8(LPUART1);
    }
#endif
  }
  return std::nullopt;
}

bool Stm32H7Lpuart1::IsTxBusy() const noexcept { return tx_count_ > 0U; }

bool Stm32H7Lpuart1::IsInitialized() const noexcept { return initialized_; }

} // namespace clak2::target::stm32h7

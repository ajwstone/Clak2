#include "clak2/target/stm32h7/dma.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <span>

#include "clak2/bsp/dma_mapping.hpp"
#include "clak2/common.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/pal/nvic.hpp"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_dma.h"
#include "stm32h7xx_ll_dmamux.h"
#endif

namespace clak2::target::stm32h7 {

CLAK2_DMA_BUFFER constinit std::array<SampleQ31, kSaiDmaBufferSamples>
    g_sai_circular_dma_buffer{};

#if CLAK2_ARM_TARGET
static_assert(LL_DMAMUX1_REQ_SAI2_A == bsp::dma::kDmamux1ReqSai2A,
              "DMAMUX1 SAI2_A request ID parity mismatch");
static_assert(LL_DMA_STREAM_1 == bsp::dma::kSai2AStream,
              "DMA1 Stream 1 constant parity mismatch");
static_assert(DMA_LISR_TCIF1 == DMA_LIFCR_CTCIF1);
static_assert(DMA_LISR_HTIF1 == DMA_LIFCR_CHTIF1);
static_assert(DMA_LISR_TEIF1 == DMA_LIFCR_CTEIF1);
static_assert(DMA_LISR_DMEIF1 == DMA_LIFCR_CDMEIF1);
static_assert(DMA_LISR_FEIF1 == DMA_LIFCR_CFEIF1);

namespace {

constexpr uint32_t kMaxDmaDisableWaitLoops = 100'000U;
constexpr uint32_t kStream1AllClearFlags = DMA_LIFCR_CTCIF1 | DMA_LIFCR_CHTIF1 |
                                           DMA_LIFCR_CTEIF1 |
                                           DMA_LIFCR_CDMEIF1 | DMA_LIFCR_CFEIF1;

[[nodiscard]] bool WaitStream1Disabled() noexcept {
  for (uint32_t i = 0U; i < kMaxDmaDisableWaitLoops; ++i) {
    if (LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_1) == 0U) {
      return true;
    }
  }
  return LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_1) == 0U;
}

void DisableStream1Interrupts() noexcept {
  LL_DMA_DisableIT_HT(DMA1, LL_DMA_STREAM_1);
  LL_DMA_DisableIT_TC(DMA1, LL_DMA_STREAM_1);
  LL_DMA_DisableIT_TE(DMA1, LL_DMA_STREAM_1);
  LL_DMA_DisableIT_DME(DMA1, LL_DMA_STREAM_1);
  LL_DMA_DisableIT_FE(DMA1, LL_DMA_STREAM_1);
}

[[nodiscard]] CLAK2_AXI_COLD bool QuiesceStream1() noexcept {
  LL_DMA_DisableStream(DMA1, LL_DMA_STREAM_1);
  const bool disabled = WaitStream1Disabled();
  DisableStream1Interrupts();
  DMA1->LIFCR = kStream1AllClearFlags;
  return disabled;
}

} // namespace
#endif

std::span<SampleQ31> GetSaiCircularDmaBuffer() noexcept {
  return std::span<SampleQ31>{g_sai_circular_dma_buffer};
}

CLAK2_ITCMFUNC SaiDmaIrqEvent ServiceSaiDmaIrqFlags() noexcept {
  SaiDmaIrqEvent events = SaiDmaIrqEvent::kNone;
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    constexpr uint32_t kStream1FlagsMask = DMA_LISR_TCIF1 | DMA_LISR_HTIF1 |
                                           DMA_LISR_TEIF1 | DMA_LISR_DMEIF1 |
                                           DMA_LISR_FEIF1;
    const uint32_t active = DMA1->LISR & kStream1FlagsMask;
    if (active != 0U) {
      DMA1->LIFCR = active;
    }
    if ((active & DMA_LISR_HTIF1) != 0U) {
      events = events | SaiDmaIrqEvent::kHalfTransfer;
    }
    if ((active & DMA_LISR_TCIF1) != 0U) {
      events = events | SaiDmaIrqEvent::kTransferComplete;
    }
    if ((active & DMA_LISR_TEIF1) != 0U) {
      events = events | SaiDmaIrqEvent::kTransferError;
    }
    if ((active & DMA_LISR_DMEIF1) != 0U) {
      events = events | SaiDmaIrqEvent::kDirectModeError;
    }
    if ((active & DMA_LISR_FEIF1) != 0U) {
      events = events | SaiDmaIrqEvent::kFifoError;
    }
#endif
  }
  return events;
}

void Stm32H7SaiDma::Initialize() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);
    (void)LL_AHB1_GRP1_IsEnabledClock(LL_AHB1_GRP1_PERIPH_DMA1);
    DataSyncBarrier();

    (void)QuiesceStream1();

    LL_DMAMUX_SetRequestID(DMAMUX1_Channel0, LL_DMAMUX_CHANNEL_1,
                           LL_DMAMUX1_REQ_SAI2_A);

    NVIC_SetPriority(
        DMA1_Stream1_IRQn,
        static_cast<uint32_t>(pal::InterruptPriority::kSaiAudioDma));
    NVIC_EnableIRQ(DMA1_Stream1_IRQn);
#endif
  }
  running_ = false;
  initialized_ = true;
}

std::expected<void, pal::DmaError>
Stm32H7SaiDma::StartCircular(std::span<SampleQ31> buffer) noexcept {
  if (!initialized_) {
    return std::unexpected(pal::DmaError::kNotConfigured);
  }
  if (buffer.data() == nullptr || buffer.empty() || buffer.size() > 0xFFFFU ||
      (buffer.size() % 2U) != 0U) {
    return std::unexpected(pal::DmaError::kInvalidBuffer);
  }

  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    if (!QuiesceStream1()) {
      return std::unexpected(pal::DmaError::kTransferError);
    }

    LL_DMA_ConfigAddresses(
        DMA1, LL_DMA_STREAM_1,
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(buffer.data())),
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&SAI2_Block_A->DR)),
        LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
    LL_DMA_SetDataLength(DMA1, LL_DMA_STREAM_1,
                         static_cast<uint32_t>(buffer.size()));
    LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_STREAM_1,
                                    LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
    LL_DMA_SetMode(DMA1, LL_DMA_STREAM_1, LL_DMA_MODE_CIRCULAR);
    LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_STREAM_1, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_STREAM_1, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA1, LL_DMA_STREAM_1, LL_DMA_PDATAALIGN_WORD);
    LL_DMA_SetMemorySize(DMA1, LL_DMA_STREAM_1, LL_DMA_MDATAALIGN_WORD);
    LL_DMA_SetStreamPriorityLevel(DMA1, LL_DMA_STREAM_1, LL_DMA_PRIORITY_HIGH);
    LL_DMA_EnableFifoMode(DMA1, LL_DMA_STREAM_1);
    LL_DMA_SetFIFOThreshold(DMA1, LL_DMA_STREAM_1, LL_DMA_FIFOTHRESHOLD_1_2);

    LL_DMA_EnableIT_HT(DMA1, LL_DMA_STREAM_1);
    LL_DMA_EnableIT_TC(DMA1, LL_DMA_STREAM_1);
    LL_DMA_EnableIT_TE(DMA1, LL_DMA_STREAM_1);
    LL_DMA_EnableIT_DME(DMA1, LL_DMA_STREAM_1);
    LL_DMA_EnableIT_FE(DMA1, LL_DMA_STREAM_1);

    DataSyncBarrier();
    LL_DMA_EnableStream(DMA1, LL_DMA_STREAM_1);
#endif
  }

  running_ = true;
  return {};
}

void Stm32H7SaiDma::Stop() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    (void)QuiesceStream1();
#endif
  }
  running_ = false;
}

bool Stm32H7SaiDma::IsRunning() const noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_1) != 0U;
#endif
  } else {
    return running_;
  }
}

uint32_t Stm32H7SaiDma::GetRemainingTransfers() const noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return LL_DMA_GetDataLength(DMA1, LL_DMA_STREAM_1);
#endif
  } else {
    return 0U;
  }
}

} // namespace clak2::target::stm32h7

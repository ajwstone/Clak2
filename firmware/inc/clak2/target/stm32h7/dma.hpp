#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "clak2/common.hpp"
#include "clak2/pal/dma.hpp"

/// @file dma.hpp
/// @brief STM32H7B0VBT6 DMA1_Stream1 + DMAMUX1 circular driver for
/// SAI2_Block_A.

namespace clak2::target::stm32h7 {

/// @brief Bitmask of DMA1_Stream1 interrupt events observed and cleared in ISR.
enum class SaiDmaIrqEvent : uint8_t {
  kNone = 0U,
  kHalfTransfer = 1U << 0U,
  kTransferComplete = 1U << 1U,
  kTransferError = 1U << 2U,
  kDirectModeError = 1U << 3U,
  kFifoError = 1U << 4U,
};

[[nodiscard]] constexpr SaiDmaIrqEvent operator|(SaiDmaIrqEvent a,
                                                 SaiDmaIrqEvent b) noexcept {
  return static_cast<SaiDmaIrqEvent>(
      static_cast<uint8_t>(std::to_underlying(a) | std::to_underlying(b)));
}

[[nodiscard]] constexpr SaiDmaIrqEvent operator&(SaiDmaIrqEvent a,
                                                 SaiDmaIrqEvent b) noexcept {
  return static_cast<SaiDmaIrqEvent>(
      static_cast<uint8_t>(std::to_underlying(a) & std::to_underlying(b)));
}

[[nodiscard]] constexpr bool HasSaiDmaIrqEvent(SaiDmaIrqEvent events,
                                               SaiDmaIrqEvent flag) noexcept {
  return (std::to_underlying(events) & std::to_underlying(flag)) != 0U;
}

[[nodiscard]] constexpr pal::DmaErrorFlags
ToDmaErrorFlags(SaiDmaIrqEvent events) noexcept {
  pal::DmaErrorFlags out = pal::DmaErrorFlags::kNone;
  if (HasSaiDmaIrqEvent(events, SaiDmaIrqEvent::kTransferError)) {
    out = out | pal::DmaErrorFlags::kTransferError;
  }
  if (HasSaiDmaIrqEvent(events, SaiDmaIrqEvent::kDirectModeError)) {
    out = out | pal::DmaErrorFlags::kDirectModeError;
  }
  if (HasSaiDmaIrqEvent(events, SaiDmaIrqEvent::kFifoError)) {
    out = out | pal::DmaErrorFlags::kFifoError;
  }
  return out;
}

/// @brief Returns a span over the Non-Cacheable AHB SRAM1/2 SAI DMA buffer.
[[nodiscard]] std::span<SampleQ31> GetSaiCircularDmaBuffer() noexcept;

/// @brief Reads and clears all active DMA1_Stream1 HT/TC/error flags via
/// `DMA1->LIFCR` for use in `DMA1_Stream1_IRQHandler`.
[[nodiscard]] SaiDmaIrqEvent ServiceSaiDmaIrqFlags() noexcept;

/// @brief Native circular DMA1_Stream1 driver implementing
/// `pal::CircularDmaDriver`.
class Stm32H7SaiDma {
public:
  Stm32H7SaiDma() noexcept = default;
  Stm32H7SaiDma(const Stm32H7SaiDma &) = delete;
  Stm32H7SaiDma &operator=(const Stm32H7SaiDma &) = delete;
  Stm32H7SaiDma(Stm32H7SaiDma &&) = delete;
  Stm32H7SaiDma &operator=(Stm32H7SaiDma &&) = delete;

  /// @brief Enables DMA1 clock, routes DMAMUX1 channel 1 to SAI2_A, and
  /// configures `DMA1_Stream1_IRQn`.
  void Initialize() noexcept;

  /// @brief Starts circular memory-to-peripheral DMA1_Stream1 transfers to
  /// `SAI2_Block_A->DR`.
  [[nodiscard]] std::expected<void, pal::DmaError>
  StartCircular(std::span<SampleQ31> buffer) noexcept;

  /// @brief Disables DMA1_Stream1 with a bounded wait, disables stream
  /// interrupts, and clears all Stream 1 flags.
  void Stop() noexcept;

  /// @brief Returns true while DMA1_Stream1 is enabled.
  [[nodiscard]] bool IsRunning() const noexcept;

  /// @brief Returns remaining NDTR transfers on DMA1_Stream1.
  [[nodiscard]] uint32_t GetRemainingTransfers() const noexcept;

private:
  bool initialized_{false};
  bool running_{false};
};

static_assert(pal::CircularDmaDriver<Stm32H7SaiDma, SampleQ31>);

} // namespace clak2::target::stm32h7

#pragma once

#include <concepts>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "clak2/common.hpp"

/// @file dma.hpp
/// @brief Portable native circular DMA driver concept and error flags for
/// CLAK2 (STM32H7 DMA1/DMA2 without linked-list descriptors).

namespace clak2::pal {

/// @brief Active half of a double-buffered circular DMA transfer.
enum class DmaHalf : uint8_t {
  kFirstHalf,
  kSecondHalf,
};

/// @brief Circular DMA setup/runtime error codes.
enum class DmaError : uint8_t {
  kTransferError,
  kFifoError,
  kDirectModeError,
  kNotConfigured,
  kInvalidBuffer,
};

/// @brief Bitmask of hardware DMA stream error flags.
enum class DmaErrorFlags : uint8_t {
  kNone = 0U,
  kTransferError = 1U << 0U,
  kDirectModeError = 1U << 1U,
  kFifoError = 1U << 2U,
};

[[nodiscard]] constexpr DmaErrorFlags operator|(DmaErrorFlags a,
                                                DmaErrorFlags b) noexcept {
  return static_cast<DmaErrorFlags>(
      static_cast<uint8_t>(std::to_underlying(a) | std::to_underlying(b)));
}

[[nodiscard]] constexpr DmaErrorFlags operator&(DmaErrorFlags a,
                                                DmaErrorFlags b) noexcept {
  return static_cast<DmaErrorFlags>(
      static_cast<uint8_t>(std::to_underlying(a) & std::to_underlying(b)));
}

/// @brief Returns true if any DMA error flag bit is set.
[[nodiscard]] constexpr bool HasAnyError(DmaErrorFlags flags) noexcept {
  return std::to_underlying(flags) != 0U;
}

/// @brief Concept for native circular DMA stream drivers.
template <typename T, typename TSample = SampleQ31>
concept CircularDmaDriver =
    requires(T &dma, const T &cdma, std::span<TSample> buffer) {
      {
        dma.StartCircular(buffer)
      } noexcept -> std::same_as<std::expected<void, DmaError>>;
      { dma.Stop() } noexcept -> std::same_as<void>;
      { cdma.IsRunning() } noexcept -> std::same_as<bool>;
      { cdma.GetRemainingTransfers() } noexcept -> std::same_as<uint32_t>;
    };

} // namespace clak2::pal

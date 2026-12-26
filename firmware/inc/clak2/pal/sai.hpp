#pragma once

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "clak2/common.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/platform.hpp"

/// @file sai.hpp
/// @brief Portable SAI Master TX peripheral concept and circular DMA audio
/// engine for CLAK2.

namespace clak2::pal {

/// @brief SAI peripheral configuration and runtime error codes.
enum class SaiError : uint8_t {
  kDmaStartFailed,
  kClockNotReady,
  kOverrunUnderrun,
  kWrongClockConfig,
  kAlreadyRunning,
  kInvalidBuffer,
};

/// @brief SAI Master TX audio stream parameters.
struct SaiAudioConfig {
  uint32_t sample_rate_hz{kAudioSampleRate48k};
  uint8_t slot_bits{32U};
  uint8_t channels{2U};
};

/// @brief Concept for SAI Master TX peripheral backends.
template <typename T>
concept SaiTxPeripheral =
    requires(T &sai, const T &csai, const SaiAudioConfig &cfg) {
      {
        sai.ConfigureMasterTx(cfg)
      } noexcept -> std::same_as<std::expected<void, SaiError>>;
      { sai.EnableDmaRequest() } noexcept -> std::same_as<void>;
      { sai.DisableDmaRequest() } noexcept -> std::same_as<void>;
      { sai.Enable() } noexcept -> std::same_as<void>;
      { sai.Disable() } noexcept -> std::same_as<void>;
      { csai.IsEnabled() } noexcept -> std::same_as<bool>;
      { sai.ClearErrorFlags() } noexcept -> std::same_as<void>;
      { sai.DisableErrorInterrupts() } noexcept -> std::same_as<void>;
    };

/// @brief Coordinates SAI Master TX startup/teardown and half/full circular DMA
/// refill callbacks with atomic diagnostics.
template <SaiTxPeripheral TSai, CircularDmaDriver<SampleQ31> TDma>
class SaiAudioDmaEngine {
public:
  constexpr SaiAudioDmaEngine(TSai &sai, TDma &dma,
                              std::span<SampleQ31> circular_buffer) noexcept
      : sai_(sai), dma_(dma), buffer_(circular_buffer) {}

  SaiAudioDmaEngine(const SaiAudioDmaEngine &) = delete;
  SaiAudioDmaEngine &operator=(const SaiAudioDmaEngine &) = delete;
  SaiAudioDmaEngine(SaiAudioDmaEngine &&) = delete;
  SaiAudioDmaEngine &operator=(SaiAudioDmaEngine &&) = delete;

  /// @brief Validates buffer geometry, zeroes the circular buffer, configures
  /// SAI Master TX, starts circular DMA, enables SAI DMA request, and enables
  /// SAI.
  [[nodiscard]] std::expected<void, SaiError>
  Start(const SaiAudioConfig &cfg = {}) noexcept {
    if (running_.load(std::memory_order_acquire)) {
      return std::unexpected(SaiError::kAlreadyRunning);
    }
    if (buffer_.data() == nullptr || buffer_.empty() ||
        (buffer_.size() % (2U * kAudioChannels)) != 0U) {
      return std::unexpected(SaiError::kInvalidBuffer);
    }

    std::ranges::fill(buffer_, SampleQ31{0});

    if (const auto cfg_res = sai_.ConfigureMasterTx(cfg); !cfg_res) {
      return std::unexpected(cfg_res.error());
    }
    if (const auto dma_res = dma_.StartCircular(buffer_); !dma_res) {
      return std::unexpected(SaiError::kDmaStartFailed);
    }

    sai_.EnableDmaRequest();
    sai_.Enable();
    running_.store(true, std::memory_order_release);
    return {};
  }

  /// @brief Idempotently stops audio output in strict hardware order:
  /// `sai_.Disable()` -> `sai_.DisableDmaRequest()` -> `dma_.Stop()` ->
  /// clear running flag -> zero circular buffer.
  CLAK2_AXI_COLD void Stop() noexcept {
    sai_.Disable();
    sai_.DisableDmaRequest();
    dma_.Stop();
    running_.store(false, std::memory_order_release);
    if (buffer_.data() != nullptr && !buffer_.empty()) {
      std::ranges::fill(buffer_, SampleQ31{0});
    }
  }

  /// @brief Services a DMA half-transfer interrupt by refilling the first half.
  template <typename FillFn>
    requires std::invocable<FillFn, DmaHalf, std::span<SampleQ31>>
  void HandleHalfTransfer(FillFn &&fill_fn) noexcept {
    const size_t half = buffer_.size() / 2U;
    std::forward<FillFn>(fill_fn)(DmaHalf::kFirstHalf,
                                  buffer_.subspan(0U, half));
    heartbeat_.fetch_add(1U, std::memory_order_relaxed);
  }

  /// @brief Services a DMA transfer-complete interrupt by refilling the second
  /// half.
  template <typename FillFn>
    requires std::invocable<FillFn, DmaHalf, std::span<SampleQ31>>
  void HandleTransferComplete(FillFn &&fill_fn) noexcept {
    const size_t half = buffer_.size() / 2U;
    std::forward<FillFn>(fill_fn)(DmaHalf::kSecondHalf,
                                  buffer_.subspan(half, half));
    heartbeat_.fetch_add(1U, std::memory_order_relaxed);
  }

  /// @brief Masks SAI error IRQs, clears SAI error flags, and records DMA
  /// error count.
  void HandleDmaError(DmaErrorFlags flags) noexcept {
    if (HasAnyError(flags)) {
      sai_.DisableErrorInterrupts();
      dma_error_count_.fetch_add(1U, std::memory_order_relaxed);
    }
    sai_.ClearErrorFlags();
  }

  /// @brief Masks SAI error IRQs, clears SAI error flags, and increments the
  /// SAI error counter.
  void HandleSaiError() noexcept {
    sai_.DisableErrorInterrupts();
    sai_.ClearErrorFlags();
    sai_error_count_.fetch_add(1U, std::memory_order_relaxed);
  }

  /// @brief Resets latched DMA/SAI error counters.
  void ClearErrorCounters() noexcept {
    dma_error_count_.store(0U, std::memory_order_relaxed);
    sai_error_count_.store(0U, std::memory_order_relaxed);
  }

  [[nodiscard]] bool IsRunning() const noexcept {
    return running_.load(std::memory_order_acquire);
  }

  [[nodiscard]] uint32_t GetHeartbeatCount() const noexcept {
    return heartbeat_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] uint32_t GetDmaErrorCount() const noexcept {
    return dma_error_count_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] uint32_t GetSaiErrorCount() const noexcept {
    return sai_error_count_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] size_t GetHalfBufferSamples() const noexcept {
    return buffer_.size() / 2U;
  }

  [[nodiscard]] size_t GetHalfBufferFrames() const noexcept {
    return GetHalfBufferSamples() / kAudioChannels;
  }

private:
  static_assert(std::atomic<bool>::is_always_lock_free,
                "running_ must be lock-free atomic for DMA1/SAI2 ISR");
  static_assert(std::atomic<uint32_t>::is_always_lock_free,
                "SAI/DMA telemetry counters must be lock-free atomics");

  TSai &sai_;
  TDma &dma_;
  std::span<SampleQ31> buffer_;
  std::atomic<bool> running_{false};
  std::atomic<uint32_t> heartbeat_{0U};
  std::atomic<uint32_t> dma_error_count_{0U};
  std::atomic<uint32_t> sai_error_count_{0U};
};

} // namespace clak2::pal

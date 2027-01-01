#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/platform.hpp"
#include "clak2/target/stm32h7/fault_diag.hpp"

#if CLAK2_ARM_TARGET
#include "stm32h7xx.h"
#endif

/// @file diagnostics.hpp
/// @brief Cortex-M7 DWT cycle counter, DTCM stack watermark, DBGMCU freeze, and
/// warm-reset fault diagnostic helpers.

namespace clak2::target::stm32h7 {

/// @brief Stack canary painted across unused DTCM main stack at boot.
inline constexpr uint32_t kStackCanaryWord = 0xDEADBEEFU;

/// @brief Computes peak main-stack usage in bytes by scanning upward from the
/// lowest stack address for the first overwritten canary word.
[[nodiscard]] constexpr uint32_t
ComputeStackWatermarkBytes(std::span<const uint32_t> stack_words,
                           uint32_t canary = kStackCanaryWord) noexcept {
  for (size_t idx = 0U; idx < stack_words.size(); ++idx) {
    if (stack_words[idx] != canary) {
      return static_cast<uint32_t>((stack_words.size() - idx) *
                                   sizeof(uint32_t));
    }
  }
  return 0U;
}

/// @brief Computes isolated ISR CPU cycles by subtracting higher-priority
/// preemption cycles from wall-clock elapsed cycles (wrap-around safe).
[[nodiscard]] constexpr uint32_t
ComputeIsolatedIsrCycles(uint32_t start_cyc, uint32_t end_cyc,
                         uint32_t start_preempt_cyc,
                         uint32_t end_preempt_cyc) noexcept {
  const uint32_t wall_elapsed = end_cyc - start_cyc;
  const uint32_t preempt_elapsed = end_preempt_cyc - start_preempt_cyc;
  return (wall_elapsed > preempt_elapsed) ? (wall_elapsed - preempt_elapsed)
                                          : 0U;
}

/// @brief 96-bit STM32 device unique identifier.
struct Uid96 {
  uint32_t w0{0U};
  uint32_t w1{0U};
  uint32_t w2{0U};

  [[nodiscard]] constexpr bool
  operator==(const Uid96 &) const noexcept = default;
};

/// @brief Static-only STM32H7B0 runtime diagnostics backend.
class Stm32H7Diagnostics {
public:
  Stm32H7Diagnostics() = delete;
  Stm32H7Diagnostics(const Stm32H7Diagnostics &) = delete;
  Stm32H7Diagnostics &operator=(const Stm32H7Diagnostics &) = delete;
  Stm32H7Diagnostics(Stm32H7Diagnostics &&) = delete;
  Stm32H7Diagnostics &operator=(Stm32H7Diagnostics &&) = delete;

  /// @brief Enables SWD debug during WFE/sleep and freezes IWDG1 while halted.
  static void EnableDebugFreeze() noexcept;

  /// @brief Unlocks Cortex-M7 DWT (LAR = 0xC5ACCE55) and enables CYCCNT.
  static void EnableCycleCounter() noexcept;

  /// @brief Reads the 32-bit free-running Cortex-M7 DWT cycle counter.
  [[nodiscard]] CLAK2_ALWAYS_INLINE static uint32_t
  ReadCycleCounter() noexcept {
    if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
      return DWT->CYCCNT;
#endif
    } else {
      return 0U;
    }
  }

  /// @brief Scans the DTCM main stack canary pattern and returns peak bytes
  /// used.
  [[nodiscard]] static uint32_t MeasureStackUsedBytes() noexcept;

  /// @brief Reads `.noinit` warm-reset fault diagnostics into a plain value.
  [[nodiscard]] static FaultDiagnostics ReadFaultDiagnostics() noexcept;

  /// @brief Reads the 96-bit unique device ID from `UID_BASE` (or deterministic
  /// host stub).
  [[nodiscard]] static Uid96 ReadUid() noexcept;
};

/// @brief Lock-free tracker for Priority-1 USB and Priority-2 DMA ISR cycle
/// peaks with preemption subtraction.
class IsrCycleTracker {
public:
  struct Snapshot {
    uint32_t cyc{0U};
    uint32_t usb_total{0U};
  };

  constexpr IsrCycleTracker() noexcept = default;
  IsrCycleTracker(const IsrCycleTracker &) = delete;
  IsrCycleTracker &operator=(const IsrCycleTracker &) = delete;
  IsrCycleTracker(IsrCycleTracker &&) = delete;
  IsrCycleTracker &operator=(IsrCycleTracker &&) = delete;

  /// @brief Lock-free double-read snapshot pairing DWT->CYCCNT with cumulative
  /// Priority-1 USB cycles so Priority-2 DMA1_Stream1 can subtract preemption
  /// time.
  [[nodiscard]] CLAK2_ALWAYS_INLINE Snapshot CaptureSnapshot() const noexcept {
    uint32_t usb_total = 0U;
    uint32_t cyc = 0U;
    do {
      usb_total = usb_total_cycles_.load(std::memory_order_relaxed);
      std::atomic_signal_fence(std::memory_order_acquire);
      cyc = Stm32H7Diagnostics::ReadCycleCounter();
      std::atomic_signal_fence(std::memory_order_acquire);
    } while (usb_total != usb_total_cycles_.load(std::memory_order_relaxed));
    return Snapshot{.cyc = cyc, .usb_total = usb_total};
  }

  /// @brief Accumulates elapsed Priority-1 USB ISR cycles (minimum 1 cycle so
  /// concurrent readers observe progress) and updates peak duration.
  CLAK2_ALWAYS_INLINE void RecordUsbIsr(uint32_t start_cyc,
                                        uint32_t end_cyc) noexcept {
    const uint32_t elapsed = end_cyc - start_cyc;
    const uint32_t delta = (elapsed == 0U) ? 1U : elapsed;
    usb_total_cycles_.store(usb_total_cycles_.load(std::memory_order_relaxed) +
                                delta,
                            std::memory_order_relaxed);
    UpdateMax(usb_max_cycles_, elapsed);
  }

  /// @brief Records wall-clock and preemption-isolated Priority-2 DMA ISR
  /// cycle peaks.
  CLAK2_ALWAYS_INLINE void RecordDmaIsr(Snapshot start, Snapshot end) noexcept {
    UpdateMax(dma_wall_max_cycles_, end.cyc - start.cyc);
    UpdateMax(dma_cpu_max_cycles_,
              ComputeIsolatedIsrCycles(start.cyc, end.cyc, start.usb_total,
                                       end.usb_total));
  }

  /// @brief Returns the peak wall-clock cycle duration recorded for the
  /// Priority-2 DMA ISR (including any Priority-1 preemption).
  [[nodiscard]] uint32_t GetDmaWallMaxCycles() const noexcept {
    return dma_wall_max_cycles_.load(std::memory_order_relaxed);
  }

  /// @brief Returns the peak preemption-isolated CPU cycle duration recorded
  /// for the Priority-2 DMA ISR.
  [[nodiscard]] uint32_t GetDmaCpuMaxCycles() const noexcept {
    return dma_cpu_max_cycles_.load(std::memory_order_relaxed);
  }

  /// @brief Returns the peak cycle duration recorded for the Priority-1 USB
  /// ISR.
  [[nodiscard]] uint32_t GetUsbMaxCycles() const noexcept {
    return usb_max_cycles_.load(std::memory_order_relaxed);
  }

private:
  CLAK2_ALWAYS_INLINE static void UpdateMax(std::atomic<uint32_t> &slot,
                                            uint32_t value) noexcept {
    if (value > slot.load(std::memory_order_relaxed)) {
      slot.store(value, std::memory_order_relaxed);
    }
  }

  static_assert(std::atomic<uint32_t>::is_always_lock_free,
                "IsrCycleTracker counters must be lock-free atomics");

  std::atomic<uint32_t> dma_wall_max_cycles_{0U};
  std::atomic<uint32_t> dma_cpu_max_cycles_{0U};
  std::atomic<uint32_t> usb_total_cycles_{0U};
  std::atomic<uint32_t> usb_max_cycles_{0U};
};

} // namespace clak2::target::stm32h7

#pragma once

#include <atomic>
#include <concepts>
#include <cstdint>

/// @file nvic.hpp
/// @brief Portable NVIC interrupt priority hierarchy, driver concept, and
/// BASEPRI critical-section guard for CLAK2.

namespace clak2::pal {

/// @brief Logical interrupt identifiers mapped by target NVIC implementations.
enum class IrqId : uint8_t {
  kComp,
  kUsbOtgHs,
  kDma1Stream1,
  kSai2,
  kDts,
  kSysTick,
  kDma1Stream0,
  kLpuart1,
};

/// @brief Canonical STM32H7B0 NVIC priority hierarchy (4-bit preemption,
/// Priority Group 4). Priority 0 (`kCompFault`) is permanently unmasked by
/// `kBasepriMaskUsb`.
struct InterruptPriority {
  static constexpr uint8_t kCompFault = 0U;
  static constexpr uint8_t kUsbOtgHs = 1U;
  static constexpr uint8_t kSaiAudioDma = 2U;
  static constexpr uint8_t kSaiError = 2U;
  static constexpr uint8_t kDtsThermal = 3U;
  static constexpr uint8_t kSysTick = 4U;
  static constexpr uint8_t kAdcDma = 5U;
  static constexpr uint8_t kLpuart = 6U;
  static constexpr uint8_t kPriorityShift = 4U;
  static constexpr uint8_t kBasepriMaskUsb = 0x10U;
  static constexpr uint8_t kBasepriMaskSaiDma = 0x20U;
};

static_assert(InterruptPriority::kCompFault == 0U);
static_assert(InterruptPriority::kCompFault < InterruptPriority::kUsbOtgHs);
static_assert(InterruptPriority::kUsbOtgHs < InterruptPriority::kSaiAudioDma);
static_assert(InterruptPriority::kSaiAudioDma == InterruptPriority::kSaiError);
static_assert(InterruptPriority::kSaiAudioDma < InterruptPriority::kDtsThermal);
static_assert(InterruptPriority::kDtsThermal < InterruptPriority::kSysTick);
static_assert(InterruptPriority::kSysTick < InterruptPriority::kAdcDma);
static_assert(InterruptPriority::kAdcDma < InterruptPriority::kLpuart);
static_assert(InterruptPriority::kBasepriMaskUsb ==
              (InterruptPriority::kUsbOtgHs
               << InterruptPriority::kPriorityShift));
static_assert(InterruptPriority::kBasepriMaskSaiDma ==
              (InterruptPriority::kSaiAudioDma
               << InterruptPriority::kPriorityShift));

/// @brief Concept for static target/mock NVIC controller backends.
template <typename T>
concept NvicDriver = requires(IrqId irq, uint8_t prio, uint32_t val) {
  { T::SetPriority(irq, prio) } noexcept -> std::same_as<void>;
  { T::EnableIrq(irq) } noexcept -> std::same_as<void>;
  { T::DisableIrq(irq) } noexcept -> std::same_as<void>;
  { T::GetBasepri() } noexcept -> std::same_as<uint32_t>;
  { T::SetBasepri(val) } noexcept -> std::same_as<void>;
  { T::SetBasepriMax(val) } noexcept -> std::same_as<void>;
};

/// @brief RAII BASEPRI critical-section guard.
/// `kBasepriMaskUsb` masks priorities >= 1 while leaving Priority 0
/// (`COMP_IRQn`) permanently unmasked.
template <NvicDriver TNvic, uint8_t MaskLevel> class ScopedBasepriLock {
  static constexpr uint8_t kMinValidMask =
      static_cast<uint8_t>(1U << InterruptPriority::kPriorityShift);
  static_assert(
      MaskLevel >= kMinValidMask && (MaskLevel & (kMinValidMask - 1U)) == 0U,
      "BASEPRI mask must be a non-zero multiple of (1 << kPriorityShift)");

public:
  explicit ScopedBasepriLock() noexcept : prev_basepri_(TNvic::GetBasepri()) {
    TNvic::SetBasepriMax(MaskLevel);
    std::atomic_signal_fence(std::memory_order_acq_rel);
  }

  ~ScopedBasepriLock() noexcept {
    std::atomic_signal_fence(std::memory_order_acq_rel);
    TNvic::SetBasepri(prev_basepri_);
  }

  ScopedBasepriLock(const ScopedBasepriLock &) = delete;
  ScopedBasepriLock &operator=(const ScopedBasepriLock &) = delete;
  ScopedBasepriLock(ScopedBasepriLock &&) = delete;
  ScopedBasepriLock &operator=(ScopedBasepriLock &&) = delete;

  [[nodiscard]] uint32_t GetPreviousBasepri() const noexcept {
    return prev_basepri_;
  }

private:
  uint32_t prev_basepri_;
};

/// @brief Convenience alias masking USB_OTG_HS (prio >= 1) while leaving
/// Priority 0 (`COMP_IRQn`) permanently unmasked.
template <NvicDriver TNvic>
using ScopedUsbBasepriLock =
    ScopedBasepriLock<TNvic, InterruptPriority::kBasepriMaskUsb>;

/// @brief Convenience alias masking SAI audio DMA (prio >= 2) while leaving
/// Priority 0 (`COMP_IRQn`) and Priority 1 (`USB_OTG_HS`) unmasked.
template <NvicDriver TNvic>
using ScopedSaiDmaBasepriLock =
    ScopedBasepriLock<TNvic, InterruptPriority::kBasepriMaskSaiDma>;

} // namespace clak2::pal

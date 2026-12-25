#include "clak2/target/stm32h7/system_timer.hpp"

#include <atomic>
#include <cstdint>

#include "clak2/pal/timer.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/pal/nvic.hpp"
#endif

namespace clak2::target::stm32h7 {
namespace {

static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "g_ticks_ms must be lock-free atomic for SysTick ISR");
constinit std::atomic<uint32_t> g_ticks_ms{0U};

} // namespace

void Stm32H7SystemTimer::Initialize(uint32_t sysclk_hz) noexcept {
  g_ticks_ms.store(0U, std::memory_order_relaxed);
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t reload_ticks = sysclk_hz / 1000U;
    (void)SysTick_Config(reload_ticks);
    // SysTick_Config resets priority to lowest (15); restore canonical
    // priority.
    NVIC_SetPriority(SysTick_IRQn,
                     static_cast<uint32_t>(pal::InterruptPriority::kSysTick));
#endif
  } else {
    (void)sysclk_hz;
  }
}

void Stm32H7SystemTimer::OnSysTickIsr() noexcept {
  g_ticks_ms.fetch_add(1U, std::memory_order_relaxed);
}

uint32_t Stm32H7SystemTimer::GetTickMs() const noexcept {
  return g_ticks_ms.load(std::memory_order_relaxed);
}

void Stm32H7SystemTimer::DelayMs(uint32_t ms) const noexcept {
  if constexpr (kIsArmTarget) {
    const uint32_t start_ms = GetTickMs();
    while (!pal::HasElapsedMs(GetTickMs(), start_ms, ms)) {
      WaitForInterrupt();
    }
  } else {
    (void)ms;
  }
}

} // namespace clak2::target::stm32h7

#include "clak2/target/stm32h7/nvic.hpp"

#include <cstdint>

#include "clak2/pal/nvic.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include <utility>
#endif

namespace clak2::target::stm32h7 {

#if CLAK2_ARM_TARGET
static_assert(__NVIC_PRIO_BITS == 4U,
              "STM32H7B0 NVIC must implement 4 priority bits");
static_assert(pal::InterruptPriority::kPriorityShift == (8U - __NVIC_PRIO_BITS),
              "InterruptPriority::kPriorityShift must match CMSIS NVIC shift");

namespace {

[[nodiscard]] IRQn_Type MapIrq(pal::IrqId irq) noexcept {
  switch (irq) {
  case pal::IrqId::kComp:
    return COMP_IRQn;
  case pal::IrqId::kUsbOtgHs:
    return OTG_HS_IRQn;
  case pal::IrqId::kDma1Stream1:
    return DMA1_Stream1_IRQn;
  case pal::IrqId::kSai2:
    return SAI2_IRQn;
  case pal::IrqId::kDts:
    return DTS_IRQn;
  case pal::IrqId::kSysTick:
    return SysTick_IRQn;
  case pal::IrqId::kDma1Stream0:
    return DMA1_Stream0_IRQn;
  case pal::IrqId::kLpuart1:
    return LPUART1_IRQn;
  }
  std::unreachable();
}

} // namespace
#endif

void Stm32H7Nvic::ConfigureGrouping() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    // PRIGROUP = 3: 4 preemption priority bits, 0 subpriority bits.
    NVIC_SetPriorityGrouping(3U);
#endif
  }
}

void Stm32H7Nvic::SetPriority(pal::IrqId irq, uint8_t prio) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    NVIC_SetPriority(MapIrq(irq), static_cast<uint32_t>(prio));
#endif
  } else {
    (void)irq;
    (void)prio;
  }
}

void Stm32H7Nvic::EnableIrq(pal::IrqId irq) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const IRQn_Type irqn = MapIrq(irq);
    if (irqn != SysTick_IRQn) {
      NVIC_EnableIRQ(irqn);
    }
#endif
  } else {
    (void)irq;
  }
}

void Stm32H7Nvic::DisableIrq(pal::IrqId irq) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const IRQn_Type irqn = MapIrq(irq);
    if (irqn != SysTick_IRQn) {
      NVIC_DisableIRQ(irqn);
    }
#endif
  } else {
    (void)irq;
  }
}

uint32_t Stm32H7Nvic::GetBasepri() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    return __get_BASEPRI();
#endif
  } else {
    return 0U;
  }
}

void Stm32H7Nvic::SetBasepri(uint32_t val) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    __set_BASEPRI(val);
    __ISB();
#endif
  } else {
    (void)val;
  }
}

void Stm32H7Nvic::SetBasepriMax(uint32_t val) noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    __set_BASEPRI_MAX(val);
    __ISB();
#endif
  } else {
    (void)val;
  }
}

} // namespace clak2::target::stm32h7

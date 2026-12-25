#include "clak2/target/stm32h7/diagnostics.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/platform.hpp"
#include "clak2/target/stm32h7/fault_diag.hpp"

#if CLAK2_ARM_TARGET
#include "stm32h7xx.h"

extern "C" {
extern uint32_t _sstack;
extern uint32_t _estack;
extern volatile clak2::target::stm32h7::FaultDiagnostics g_fault_diag;
} // extern "C"
#endif

namespace clak2::target::stm32h7 {

void Stm32H7Diagnostics::EnableDebugFreeze() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const uint32_t cr = DBGMCU->CR;
    DBGMCU->CR = cr | DBGMCU_CR_DBG_SLEEPCD;

    const uint32_t apb4fz1 = DBGMCU->APB4FZ1;
    DBGMCU->APB4FZ1 = apb4fz1 | DBGMCU_APB4FZ1_DBG_IWDG1;
    DataSyncBarrier();
#endif
  }
}

void Stm32H7Diagnostics::EnableCycleCounter() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    constexpr uint32_t kDwtLockAccessKey = 0xC5ACCE55UL;

    const uint32_t demcr = CoreDebug->DEMCR;
    CoreDebug->DEMCR = demcr | CoreDebug_DEMCR_TRCENA_Msk;

    // Cortex-M7 r1p1 requires unlocking DWT->LAR before writing CYCCNT/CTRL.
    DWT->LAR = kDwtLockAccessKey;
    DWT->CYCCNT = 0U;

    const uint32_t ctrl = DWT->CTRL;
    DWT->CTRL = ctrl | DWT_CTRL_CYCCNTENA_Msk;
    DataSyncBarrier();
    InstructionSyncBarrier();
#endif
  }
}

uint32_t Stm32H7Diagnostics::MeasureStackUsedBytes() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const auto word_count = static_cast<size_t>(&_estack - &_sstack);
    return ComputeStackWatermarkBytes(
        std::span<const uint32_t>{&_sstack, word_count}, kStackCanaryWord);
#endif
  } else {
    return 0U;
  }
}

FaultDiagnostics Stm32H7Diagnostics::ReadFaultDiagnostics() noexcept {
  FaultDiagnostics out{};
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    out.magic = g_fault_diag.magic;
    out.kind = g_fault_diag.kind;
    out.cfsr = g_fault_diag.cfsr;
    out.hfsr = g_fault_diag.hfsr;
    out.mmfar = g_fault_diag.mmfar;
    out.bfar = g_fault_diag.bfar;
    out.afsr = g_fault_diag.afsr;
    out.pc = g_fault_diag.pc;
    out.lr = g_fault_diag.lr;
    out.psr = g_fault_diag.psr;
    out.sp = g_fault_diag.sp;
    out.reset_count = g_fault_diag.reset_count;
    out.icsr = g_fault_diag.icsr;
#endif
  }
  return out;
}

Uid96 Stm32H7Diagnostics::ReadUid() noexcept {
  if constexpr (kIsArmTarget) {
#if CLAK2_ARM_TARGET
    const volatile auto *uid =
        reinterpret_cast<const volatile uint32_t *>(UID_BASE);
    return Uid96{
        .w0 = uid[0],
        .w1 = uid[1],
        .w2 = uid[2],
    };
#endif
  } else {
    return Uid96{
        .w0 = 0x434C414BU,
        .w1 = 0x32563230U,
        .w2 = 0x00000001U,
    };
  }
}

} // namespace clak2::target::stm32h7

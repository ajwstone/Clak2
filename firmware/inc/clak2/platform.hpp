#pragma once

#include <cstdint>
#include <type_traits>

// Single authoritative preprocessor predicate for ARM Cortex-M7 target vs host
// builds (enforced by RULE-GUARD-01). Prefer `if constexpr (kIsArmTarget)` in
// function bodies whenever symbols are declared on both targets; use
// `#if CLAK2_ARM_TARGET` strictly for vendor #includes, ABI/macros, or
// ARM-only CMSIS/LL symbols.
#if !defined(CLAK2_HOST_BUILD) && (defined(__arm__) || defined(__thumb__))
#define CLAK2_ARM_TARGET 1
#include "stm32h7xx.h"
#else
#define CLAK2_ARM_TARGET 0
#endif

// Optional LPUART1 NDJSON telemetry TX & serial DSP CLI RX (default OFF for
// standalone production Release; enabled in stm32h7b0-debug and
// stm32h7b0-release-lpuart via -DCLAK2_ENABLE_LPUART=ON).
#ifndef CLAK2_ENABLE_LPUART
#define CLAK2_ENABLE_LPUART 0
#endif

// ===========================================================================
// Compiler Attribute & Protection Macros for LTO, ITCM, DMA & Bare-Metal Safety
// ===========================================================================
#if defined(__GNUC__) || defined(__clang__)
#define CLAK2_USED [[gnu::used]]
#define CLAK2_NOINLINE [[gnu::noinline]]
#define CLAK2_ALWAYS_INLINE [[gnu::always_inline]] inline
#define CLAK2_NAKED [[gnu::naked]]
#define CLAK2_SECTION(sec) [[gnu::section(sec)]]
#define CLAK2_ITCMFUNC [[gnu::section(".itcm_text"), gnu::noinline]]
#define CLAK2_ITCMFUNC_FLATTEN                                                 \
  [[gnu::section(".itcm_text"), gnu::noinline, gnu::flatten]]
#define CLAK2_DMA_BUFFER [[gnu::section(".dma_buffers"), gnu::aligned(32)]]
#else
#define CLAK2_USED
#define CLAK2_NOINLINE
#define CLAK2_ALWAYS_INLINE inline
#define CLAK2_NAKED
#define CLAK2_SECTION(sec)
#define CLAK2_ITCMFUNC
#define CLAK2_ITCMFUNC_FLATTEN
#define CLAK2_DMA_BUFFER alignas(32)
#endif

// Cold, non-ISR code relocated from Flash into write-protected AXISRAM_RX so
// zero Flash reads/fetches occur after boot (prevents stalls during NVM ops).
#if CLAK2_ARM_TARGET && (defined(__GNUC__) || defined(__clang__))
#define CLAK2_AXI_COLD [[gnu::section(".axi_text"), gnu::noinline]]
#else
#define CLAK2_AXI_COLD
#endif

// Prevent loop-idiom recognition from replacing bare-metal startup .bss/.data
// and stack-paint loops with libc memset/memcpy/__aeabi_* calls.
#ifdef __clang__
#define CLAK2_NO_LOOP_BUILTIN [[clang::no_builtin]]
#elifdef __GNUC__
#define CLAK2_NO_LOOP_BUILTIN                                                  \
  [[gnu::optimize("no-tree-loop-distribute-patterns")]]
#else
#define CLAK2_NO_LOOP_BUILTIN
#endif

// Targeted hot-path hint for 48 kHz ARM DSP audio paths (paired with -O3 on
// CLAK2_DSP_SOURCES while the rest of the firmware builds compactly at -Os).
#if CLAK2_ARM_TARGET
#ifdef __clang__
#define CLAK2_HOT_DSP [[gnu::hot]]
#elifdef __GNUC__
#define CLAK2_HOT_DSP [[gnu::hot, gnu::optimize("O3")]]
#else
#define CLAK2_HOT_DSP
#endif
#else
#define CLAK2_HOT_DSP
#endif

namespace clak2 {

inline constexpr bool kIsArmTarget = (CLAK2_ARM_TARGET != 0);
inline constexpr bool kIsHostBuild = !kIsArmTarget;
inline constexpr bool kEnableLpuart = (CLAK2_ENABLE_LPUART != 0);

#ifdef NDEBUG
inline constexpr bool kIsReleaseBuild = true;
inline constexpr bool kIsDebugBuild = false;
#else
inline constexpr bool kIsReleaseBuild = false;
inline constexpr bool kIsDebugBuild = true;
#endif

static_assert(kIsArmTarget != kIsHostBuild,
              "Target architecture traits must be mutually exclusive");
static_assert(kIsReleaseBuild != kIsDebugBuild,
              "Build configuration traits must be mutually exclusive");

// STM32H7B0 (ARM Cortex-M7) features 16 KB I-Cache and 16 KB D-Cache.
// DMA1/DMA2 buffers MUST reside in MPU Non-Cacheable AHB SRAM1/2 (0x30000000)
// via CLAK2_DMA_BUFFER — never in DTCM (0x20000000).
inline constexpr bool kTargetHasInstructionCache = true;
inline constexpr bool kTargetHasDataCache = true;
inline constexpr std::size_t kCacheLineBytes = 32U;

#if CLAK2_ARM_TARGET
inline void WaitForInterrupt() noexcept { __WFI(); }

inline void WaitForEvent() noexcept { __WFE(); }

inline void DataSyncBarrier() noexcept { __DSB(); }

inline void InstructionSyncBarrier() noexcept { __ISB(); }

inline void Nop() noexcept { __NOP(); }
#else
inline void WaitForInterrupt() noexcept {}

inline void WaitForEvent() noexcept {}

inline void DataSyncBarrier() noexcept {}

inline void InstructionSyncBarrier() noexcept {}

inline void Nop() noexcept {}
#endif

} // namespace clak2

#pragma once

#include <array>
#include <cstdint>
#include <type_traits>

/// @file fault_diag.hpp
/// @brief Warm-reset fault diagnostic layout placed in DTCM `.noinit`
/// (0x2001FDC0..0x2001FDFF, 64 bytes exact).

namespace clak2::target::stm32h7 {

inline constexpr uint32_t kFaultDiagMagic = 0x434C4B32U; // "CLK2"

enum class FaultKind : uint32_t {
  kNone = 0U,
  kHardFault = 1U,
  kMemManage = 2U,
  kBusFault = 3U,
  kUsageFault = 4U,
  kNmi = 5U,
  kUnexpectedIrq = 6U,
};

struct alignas(4) FaultDiagnostics {
  uint32_t magic;
  FaultKind kind;
  uint32_t cfsr;
  uint32_t hfsr;
  uint32_t mmfar;
  uint32_t bfar;
  uint32_t afsr;
  uint32_t pc;
  uint32_t lr;
  uint32_t psr;
  uint32_t sp;
  uint32_t reset_count;
  uint32_t icsr;
  std::array<uint32_t, 3> reserved;
};

static_assert(sizeof(FaultDiagnostics) == 64U,
              "FaultDiagnostics must fill exactly 64 B in .noinit");
static_assert(alignof(FaultDiagnostics) == 4U,
              "FaultDiagnostics must be 4-byte aligned");
static_assert(std::is_trivially_copyable_v<FaultDiagnostics>,
              "FaultDiagnostics must be trivially copyable across .noinit");

} // namespace clak2::target::stm32h7

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/pal/flash_nvm.hpp"

/// @file flash_nvm.hpp
/// @brief STM32H7B0VBT6 internal Bank 1 Flash NVM driver (Sectors 14-15).

namespace clak2::target::stm32h7 {

/// @brief Non-copyable driver operating on reserved NVM Flash Sectors 14-15
/// (0x0801C000..0x0801FFFF, MPU Region 7 Normal Non-Cacheable RW XN).
/// Hardware methods execute from zero-wait ITCM so zero Flash fetches occur
/// during erase or 128-bit program operations.
class Stm32H7FlashNvm {
public:
  constexpr Stm32H7FlashNvm() noexcept = default;

  Stm32H7FlashNvm(const Stm32H7FlashNvm &) = delete;
  Stm32H7FlashNvm &operator=(const Stm32H7FlashNvm &) = delete;
  Stm32H7FlashNvm(Stm32H7FlashNvm &&) = delete;
  Stm32H7FlashNvm &operator=(Stm32H7FlashNvm &&) = delete;

  /// @brief Reads one 16-byte aligned Flash word while suppressing synchronous
  /// BusFault on double-bit ECC errors (BFHFNMIGN + FAULTMASK).
  /// Call ONLY at boot before rails/comparators are armed.
  /// @return true if read succeeded without DBECCERR; false on ECC fault or
  /// invalid bounds/alignment.
  [[nodiscard]] bool
  ReadWord128Safe(uint8_t sector_idx, size_t byte_offset,
                  std::span<uint8_t, pal::kNvmWordBytes> out) const noexcept;

  /// @brief Programs one virgin (erased) 16-byte aligned Flash word (128-bit
  /// auto-triggered AXI write) and verifies readback.
  [[nodiscard]] bool
  ProgramWord128(uint8_t sector_idx, size_t byte_offset,
                 std::span<const uint8_t, pal::kNvmWordBytes> data) noexcept;

  /// @brief Erases one 8 KB NVM sector (sector_idx 0 -> Sector 14, 1 -> Sector
  /// 15).
  [[nodiscard]] bool EraseSector(uint8_t sector_idx) noexcept;
};

static_assert(pal::FlashNvmDriver<Stm32H7FlashNvm>);

} // namespace clak2::target::stm32h7

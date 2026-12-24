#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

/// @file flash_nvm.hpp
/// @brief Hardware-independent concept and geometry constants for internal
/// Flash NVM preset storage (STM32H7B0 Sectors 14-15, 2 x 8 KB).

namespace clak2::pal {

inline constexpr uint32_t kNvmBaseAddr = 0x0801C000UL;
inline constexpr uint8_t kNvmFirstSector = 14U;
inline constexpr uint8_t kNvmSectorCount = 2U;
inline constexpr size_t kNvmSectorBytes = 8192U;
inline constexpr size_t kNvmWordBytes = 16U;

/// @brief Portable 128-bit Flash-word NVM driver interface.
template <typename T>
concept FlashNvmDriver =
    requires(T &nvm, const T &cnvm, uint8_t sector_idx, size_t byte_offset,
             std::span<uint8_t, kNvmWordBytes> rx,
             std::span<const uint8_t, kNvmWordBytes> tx) {
      {
        cnvm.ReadWord128Safe(sector_idx, byte_offset, rx)
      } noexcept -> std::same_as<bool>;
      {
        nvm.ProgramWord128(sector_idx, byte_offset, tx)
      } noexcept -> std::same_as<bool>;
      { nvm.EraseSector(sector_idx) } noexcept -> std::same_as<bool>;
    };

} // namespace clak2::pal

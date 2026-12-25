#include "clak2/target/stm32h7/flash_nvm.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/pal/flash_nvm.hpp"
#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "stm32h7xx.h"

static_assert(FLASH_SECTOR_TOTAL == 16U, "Verify STM32H7B0 16 sectors");
static_assert(FLASH_SECTOR_SIZE == clak2::pal::kNvmSectorBytes,
              "Verify STM32H7B0 8 KB sector size");
static_assert(FLASH_NB_32BITWORD_IN_FLASHWORD == 4U,
              "Verify STM32H7B0 128-bit Flash word");
#endif

namespace clak2::target::stm32h7 {

#if CLAK2_ARM_TARGET
namespace {

inline constexpr uint32_t kFlashKey1 = 0x45670123UL;
inline constexpr uint32_t kFlashKey2 = 0xCDEF89ABUL;
inline constexpr uint32_t kFlashPollLimit = 2'000'000U;

inline constexpr uint32_t kFlashErrorMask = FLASH_SR_WRPERR | FLASH_SR_PGSERR |
                                            FLASH_SR_STRBERR | FLASH_SR_INCERR |
                                            FLASH_SR_RDPERR | FLASH_SR_RDSERR;

inline constexpr uint32_t kFlashClearAllMask =
    FLASH_CCR_CLR_EOP | FLASH_CCR_CLR_WRPERR | FLASH_CCR_CLR_PGSERR |
    FLASH_CCR_CLR_STRBERR | FLASH_CCR_CLR_INCERR | FLASH_CCR_CLR_RDPERR |
    FLASH_CCR_CLR_RDSERR | FLASH_CCR_CLR_SNECCERR | FLASH_CCR_CLR_DBECCERR;

inline constexpr uint32_t kFlashClearEccMask =
    FLASH_CCR_CLR_SNECCERR | FLASH_CCR_CLR_DBECCERR;

[[nodiscard]] constexpr bool IsValidWordOffset(uint8_t sector_idx,
                                               size_t byte_offset) noexcept {
  return sector_idx < pal::kNvmSectorCount &&
         (byte_offset % pal::kNvmWordBytes) == 0U &&
         byte_offset <= (pal::kNvmSectorBytes - pal::kNvmWordBytes);
}

[[nodiscard]] constexpr uint32_t WordAddress(uint8_t sector_idx,
                                             size_t byte_offset) noexcept {
  return pal::kNvmBaseAddr +
         (static_cast<uint32_t>(sector_idx) *
          static_cast<uint32_t>(pal::kNvmSectorBytes)) +
         static_cast<uint32_t>(byte_offset);
}

[[nodiscard]] CLAK2_AXI_COLD uint32_t ReadLeWord(
    std::span<const uint8_t, pal::kNvmWordBytes> bytes, size_t off) noexcept {
  return static_cast<uint32_t>(bytes[off]) |
         (static_cast<uint32_t>(bytes[off + 1U]) << 8U) |
         (static_cast<uint32_t>(bytes[off + 2U]) << 16U) |
         (static_cast<uint32_t>(bytes[off + 3U]) << 24U);
}

CLAK2_AXI_COLD void WriteLeWord(std::span<uint8_t, pal::kNvmWordBytes> bytes,
                                size_t off, uint32_t val) noexcept {
  bytes[off] = static_cast<uint8_t>(val & 0xFFU);
  bytes[off + 1U] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
  bytes[off + 2U] = static_cast<uint8_t>((val >> 16U) & 0xFFU);
  bytes[off + 3U] = static_cast<uint8_t>((val >> 24U) & 0xFFU);
}

[[nodiscard]] CLAK2_AXI_COLD bool WaitFlashNotQueued() noexcept {
  for (uint32_t i = 0U; i < kFlashPollLimit; ++i) {
    if ((FLASH->SR1 & FLASH_SR_QW) == 0U) {
      return true;
    }
  }
  return false;
}

CLAK2_AXI_COLD void ClearFlashFlags(uint32_t mask) noexcept {
  FLASH->CCR1 = mask;
  DataSyncBarrier();
}

// Guarded against double-unlock: per RM0455 §4.3.9, writing KEYR1 while
// FLASH_CR1 is already unlocked permanently locks Bank 1 until system reset.
[[nodiscard]] CLAK2_AXI_COLD bool UnlockFlashBank1() noexcept {
  if ((FLASH->CR1 & FLASH_CR_LOCK) != 0U) {
    FLASH->KEYR1 = kFlashKey1;
    FLASH->KEYR1 = kFlashKey2;
    DataSyncBarrier();
  }
  return (FLASH->CR1 & FLASH_CR_LOCK) == 0U;
}

CLAK2_AXI_COLD void LockFlashBank1() noexcept {
  const uint32_t cr = FLASH->CR1;
  FLASH->CR1 = cr | FLASH_CR_LOCK;
  DataSyncBarrier();
}

} // namespace

CLAK2_AXI_COLD bool Stm32H7FlashNvm::ReadWord128Safe(
    uint8_t sector_idx, size_t byte_offset,
    std::span<uint8_t, pal::kNvmWordBytes> out) const noexcept {
  if (!IsValidWordOffset(sector_idx, byte_offset)) {
    return false;
  }

  const auto *src = reinterpret_cast<const volatile uint32_t *>(
      WordAddress(sector_idx, byte_offset));
  std::array<uint32_t, 4U> words{};

  ClearFlashFlags(kFlashClearEccMask);

  // Per PM0253 §2.5.3 / RM0455 §4.7.6: BFHFNMIGN ignores synchronous data
  // BusFaults only when running at priority -1 (FAULTMASK=1) or -2, allowing
  // a torn 128-bit Flash word to be probed safely while still latching
  // FLASH_SR1.DBECCERR.
  const uint32_t saved_ccr = SCB->CCR;
  SCB->CCR = saved_ccr | SCB_CCR_BFHFNMIGN_Msk;
  DataSyncBarrier();
  InstructionSyncBarrier();
  __disable_fault_irq();

  words[0] = src[0];
  words[1] = src[1];
  words[2] = src[2];
  words[3] = src[3];
  DataSyncBarrier();

  const bool ecc_double_err = (FLASH->SR1 & FLASH_SR_DBECCERR) != 0U;
  ClearFlashFlags(kFlashClearEccMask);

  __enable_fault_irq();
  SCB->CCR = saved_ccr;
  DataSyncBarrier();
  InstructionSyncBarrier();

  if (ecc_double_err) {
    return false;
  }

  for (size_t i = 0U; i < 4U; ++i) {
    WriteLeWord(out, i * 4U, words[i]);
  }
  return true;
}

namespace {

template <typename OpFn>
CLAK2_AXI_COLD bool ExecuteBank1FlashOp(uint32_t cr1_clear_mask,
                                        OpFn &&op) noexcept {
  if (!WaitFlashNotQueued()) {
    return false;
  }

  // Clear PGSERR/INCERR before modifying Bank 1; latched errors block ops.
  ClearFlashFlags(kFlashClearAllMask);
  if (!UnlockFlashBank1()) {
    return false;
  }

  op();

  const bool finished = WaitFlashNotQueued();
  const uint32_t sr = FLASH->SR1;
  FLASH->CR1 = FLASH->CR1 & ~cr1_clear_mask;
  ClearFlashFlags(kFlashClearAllMask);
  LockFlashBank1();

  return finished && ((sr & kFlashErrorMask) == 0U);
}

} // namespace

CLAK2_AXI_COLD bool Stm32H7FlashNvm::ProgramWord128(
    uint8_t sector_idx, size_t byte_offset,
    std::span<const uint8_t, pal::kNvmWordBytes> data) noexcept {
  if (!IsValidWordOffset(sector_idx, byte_offset)) {
    return false;
  }

  const std::array<uint32_t, 4U> expected = {
      ReadLeWord(data, 0U),
      ReadLeWord(data, 4U),
      ReadLeWord(data, 8U),
      ReadLeWord(data, 12U),
  };

  auto *dst = reinterpret_cast<volatile uint32_t *>(
      WordAddress(sector_idx, byte_offset));

  const bool ok = ExecuteBank1FlashOp(FLASH_CR_PG, [&]() noexcept {
    const uint32_t cr_pg =
        (FLASH->CR1 & ~(FLASH_CR_SER | FLASH_CR_BER)) | FLASH_CR_PG;
    FLASH->CR1 = cr_pg;
    InstructionSyncBarrier();
    DataSyncBarrier();

    // Four sequential 32-bit stores fill the 128-bit AXI write buffer and
    // auto-trigger Flash programming (no FLASH_CR_FW required).
    dst[0] = expected[0];
    dst[1] = expected[1];
    dst[2] = expected[2];
    dst[3] = expected[3];
    InstructionSyncBarrier();
    DataSyncBarrier();
  });

  if (!ok) {
    return false;
  }

  // Read back directly (Region 7 is Normal Non-Cacheable) to verify commit.
  return (dst[0] == expected[0]) && (dst[1] == expected[1]) &&
         (dst[2] == expected[2]) && (dst[3] == expected[3]);
}

CLAK2_AXI_COLD bool Stm32H7FlashNvm::EraseSector(uint8_t sector_idx) noexcept {
  if (sector_idx >= pal::kNvmSectorCount) {
    return false;
  }

  const auto hw_sector = static_cast<uint32_t>(pal::kNvmFirstSector) +
                         static_cast<uint32_t>(sector_idx);
  return ExecuteBank1FlashOp(FLASH_CR_SER | FLASH_CR_SNB_Msk, [&]() noexcept {
    const uint32_t cr_base =
        FLASH->CR1 & ~(FLASH_CR_PG | FLASH_CR_BER | FLASH_CR_SNB_Msk);
    FLASH->CR1 = cr_base | FLASH_CR_SER | (hw_sector << FLASH_CR_SNB_Pos);
    FLASH->CR1 = cr_base | FLASH_CR_SER | (hw_sector << FLASH_CR_SNB_Pos) |
                 FLASH_CR_START;
    DataSyncBarrier();
  });
}

#else

bool Stm32H7FlashNvm::ReadWord128Safe(
    uint8_t /*sector_idx*/, size_t /*byte_offset*/,
    std::span<uint8_t, pal::kNvmWordBytes> /*out*/) const noexcept {
  return false;
}

bool Stm32H7FlashNvm::ProgramWord128(
    uint8_t /*sector_idx*/, size_t /*byte_offset*/,
    std::span<const uint8_t, pal::kNvmWordBytes> /*data*/) noexcept {
  return false;
}

bool Stm32H7FlashNvm::EraseSector(uint8_t /*sector_idx*/) noexcept {
  return false;
}

#endif

} // namespace clak2::target::stm32h7

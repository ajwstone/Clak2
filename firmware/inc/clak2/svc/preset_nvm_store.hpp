#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/dsp/dsp_pipeline.hpp"
#include "clak2/pal/flash_nvm.hpp"
#include "clak2/pal/timer.hpp"
#include "clak2/platform.hpp"
#include "clak2/svc/dsp_codec.hpp"

/// @file preset_nvm_store.hpp
/// @brief Single-preset wear-leveled 2-sector internal Flash append-only log
/// (STM32H7B0 Sectors 14-15: 64 x 128 B slots per 8 KB sector = 1.28M saves).

namespace clak2::svc {

inline constexpr size_t kNvmRecordBytes = 128U;
inline constexpr size_t kNvmWordsPerRecord =
    kNvmRecordBytes / pal::kNvmWordBytes;
inline constexpr size_t kNvmSlotsPerSector =
    pal::kNvmSectorBytes / kNvmRecordBytes;

static_assert(kNvmWordsPerRecord == 8U,
              "128-byte NVM record must be 8 x 128-bit Flash words");
static_assert(kNvmSlotsPerSector == 64U,
              "8 KB sector must hold 64 x 128-byte NVM slots");
static_assert(pal::kNvmSectorCount == 2U,
              "PresetNvmStore ping-pong rotation requires exactly 2 sectors");

inline constexpr uint32_t kNvmRecordMagic = 0x564E4C43UL; // 'C','L','N','V'
inline constexpr uint16_t kNvmRecordVersion = 1U;
inline constexpr uint32_t kNvmCommitMagic = 0xA55AC201UL;
inline constexpr uint32_t kNvmSaveCooldownMs = 2000U;

inline constexpr size_t kNvmOffMagic = 0U;
inline constexpr size_t kNvmOffVersion = 4U;
inline constexpr size_t kNvmOffFlags = 6U;
inline constexpr size_t kNvmOffSeq = 8U;
inline constexpr size_t kNvmOffEraseCount = 12U;
inline constexpr size_t kNvmOffPayload = 16U;
inline constexpr size_t kNvmOffCrc32 = 120U;
inline constexpr size_t kNvmOffCommit = 124U;

static_assert(kNvmOffPayload + kDspConfigWireBytes <= kNvmOffCrc32,
              "88 B canonical DspConfig payload must fit before CRC-32");

enum class NvmSaveResult : uint8_t {
  kSaved = 0U,
  kNoChange = 1U,
  kRateLimited = 2U,
  kFlashError = 3U,
};

namespace nvm_detail {

[[nodiscard]] constexpr bool
IsAllErased(std::span<const uint8_t> bytes) noexcept {
  return std::ranges::all_of(bytes,
                             [](uint8_t b) noexcept { return b == 0xFFU; });
}

[[nodiscard]] inline bool
ValidateRecord(std::span<const uint8_t, kNvmRecordBytes> rec, uint32_t &out_seq,
               uint32_t &out_erase_count) noexcept {
  if (dsp_codec::ReadLeU32(rec, kNvmOffMagic) != kNvmRecordMagic) {
    return false;
  }
  if (dsp_codec::ReadLeU16(rec, kNvmOffVersion) != kNvmRecordVersion) {
    return false;
  }
  if (dsp_codec::ReadLeU32(rec, kNvmOffCommit) != kNvmCommitMagic) {
    return false;
  }
  const uint32_t expected_crc = ComputeCrc32(rec.subspan(0U, kNvmOffCrc32));
  const uint32_t actual_crc = dsp_codec::ReadLeU32(rec, kNvmOffCrc32);
  if (expected_crc != actual_crc) {
    return false;
  }
  const uint32_t seq = dsp_codec::ReadLeU32(rec, kNvmOffSeq);
  if (seq == 0U) {
    return false;
  }
  out_seq = seq;
  out_erase_count = dsp_codec::ReadLeU32(rec, kNvmOffEraseCount);
  return true;
}

inline void
BuildRecord(std::span<uint8_t, kNvmRecordBytes> rec, uint32_t seq,
            uint32_t erase_count,
            std::span<const uint8_t, kDspConfigWireBytes> wire) noexcept {
  std::ranges::fill(rec, uint8_t{0U});
  dsp_codec::WriteLeU32(rec, kNvmOffMagic, kNvmRecordMagic);
  dsp_codec::WriteLeU16(rec, kNvmOffVersion, kNvmRecordVersion);
  dsp_codec::WriteLeU16(rec, kNvmOffFlags, 0U);
  dsp_codec::WriteLeU32(rec, kNvmOffSeq, seq);
  dsp_codec::WriteLeU32(rec, kNvmOffEraseCount, erase_count);
  std::copy_n(wire.begin(), kDspConfigWireBytes,
              rec.begin() + static_cast<ptrdiff_t>(kNvmOffPayload));
  const uint32_t crc = ComputeCrc32(rec.subspan(0U, kNvmOffCrc32));
  dsp_codec::WriteLeU32(rec, kNvmOffCrc32, crc);
  dsp_codec::WriteLeU32(rec, kNvmOffCommit, kNvmCommitMagic);
}

} // namespace nvm_detail

/// @brief Zero-heap ping-pong wear-leveled store for one persisted DspConfig.
/// Guards against Flash wear via explicit save-only commits, byte-identical
/// deduplication, and a 2-second write cooldown.
template <pal::FlashNvmDriver TFlash> class PresetNvmStore {
public:
  explicit constexpr PresetNvmStore(TFlash &flash) noexcept : flash_(flash) {}

  PresetNvmStore(const PresetNvmStore &) = delete;
  PresetNvmStore &operator=(const PresetNvmStore &) = delete;
  PresetNvmStore(PresetNvmStore &&) = delete;
  PresetNvmStore &operator=(PresetNvmStore &&) = delete;

  /// @brief Scans both NVM sectors safely (handles torn ECC words and power
  /// loss during rotation) and loads the highest-sequence valid preset.
  /// Call ONLY at boot before rails/comparators are armed.
  [[nodiscard]] CLAK2_AXI_COLD bool Load(dsp::DspConfig &out_cfg) noexcept {
    for (uint8_t s = 0U; s < pal::kNvmSectorCount; ++s) {
      ScanSector(s, scratch_scans_[s]);
    }

    const bool s0_valid = scratch_scans_[0].has_valid;
    const bool s1_valid = scratch_scans_[1].has_valid;

    if (!s0_valid && !s1_valid) {
      erase_count_ = 0U;
      write_count_ = 0U;
      has_saved_ = false;
      active_sector_ = 0U;
      next_slot_ = 0U;
      if (!scratch_scans_[0].all_virgin) {
        if (flash_.EraseSector(0U)) {
          ++erase_count_;
        }
      }
      return false;
    }

    uint8_t winner = 0U;
    if (s0_valid && s1_valid) {
      winner =
          (scratch_scans_[1].best_seq > scratch_scans_[0].best_seq) ? 1U : 0U;
      const auto loser = static_cast<uint8_t>(winner ^ 1U);
      // Interrupted rotation before old sector erase finished: reclaim loser.
      // Winner record already projects the completed rotation erase count.
      const uint32_t max_erases = std::max(scratch_scans_[0].best_erase_count,
                                           scratch_scans_[1].best_erase_count);
      if (flash_.EraseSector(loser)) {
        erase_count_ = max_erases;
      } else {
        erase_count_ = (max_erases > 0U) ? (max_erases - 1U) : 0U;
      }
    } else {
      winner = s1_valid ? 1U : 0U;
      erase_count_ = scratch_scans_[winner].best_erase_count;
    }

    active_sector_ = winner;
    next_slot_ = scratch_scans_[winner].next_free_slot;
    write_count_ = scratch_scans_[winner].best_seq;
    saved_wire_ = scratch_scans_[winner].best_wire;
    has_saved_ = true;

    dsp_codec::DecodeDspConfigClamped(saved_wire_, out_cfg);
    return true;
  }

  /// @brief Persists `cfg` with deduplication, 2-second cooldown, and
  /// power-fail-safe 2-sector rotation.
  [[nodiscard]] CLAK2_AXI_COLD NvmSaveResult Save(const dsp::DspConfig &cfg,
                                                  uint32_t now_ms) noexcept {
    dsp_codec::EncodeDspConfig(cfg, scratch_wire_);

    if (has_saved_ && scratch_wire_ == saved_wire_) {
      return NvmSaveResult::kNoChange;
    }
    if (has_saved_this_boot_ &&
        !pal::HasElapsedMs(now_ms, last_save_ms_, kNvmSaveCooldownMs)) {
      return NvmSaveResult::kRateLimited;
    }

    const uint32_t new_seq = write_count_ + 1U;
    bool ok = false;

    if (next_slot_ < kNvmSlotsPerSector) {
      ok = WriteRecordAt(active_sector_, next_slot_, new_seq, erase_count_,
                         scratch_wire_);
      // Always advance past the attempted slot so a partial write is never
      // overwritten (violating 9-bit SECDED ECC on STM32H7B0).
      ++next_slot_;
    } else {
      ok = CompactAndRotate(new_seq, scratch_wire_);
    }

    if (!ok) {
      return NvmSaveResult::kFlashError;
    }

    write_count_ = new_seq;
    saved_wire_ = scratch_wire_;
    has_saved_ = true;
    has_saved_this_boot_ = true;
    last_save_ms_ = now_ms;
    return NvmSaveResult::kSaved;
  }

  [[nodiscard]] constexpr uint32_t GetWriteCount() const noexcept {
    return write_count_;
  }

  [[nodiscard]] constexpr uint32_t GetEraseCount() const noexcept {
    return erase_count_;
  }

  [[nodiscard]] constexpr bool HasSavedPreset() const noexcept {
    return has_saved_;
  }

  [[nodiscard]] constexpr uint8_t GetActiveSector() const noexcept {
    return active_sector_;
  }

  [[nodiscard]] constexpr size_t GetNextSlot() const noexcept {
    return next_slot_;
  }

private:
  struct SectorScan {
    bool all_virgin{true};
    bool has_valid{false};
    uint32_t best_seq{0U};
    uint32_t best_erase_count{0U};
    size_t next_free_slot{0U};
    std::array<uint8_t, kDspConfigWireBytes> best_wire{};
  };

  CLAK2_AXI_COLD void ScanSector(uint8_t sector_idx,
                                 SectorScan &scan) noexcept {
    scan = SectorScan{};

    for (size_t slot = 0U; slot < kNvmSlotsPerSector; ++slot) {
      const size_t base_off = slot * kNvmRecordBytes;
      bool slot_ok = true;
      bool slot_virgin = true;

      for (size_t w = 0U; w < kNvmWordsPerRecord; ++w) {
        const auto word = std::span<uint8_t, pal::kNvmWordBytes>{
            scratch_rec_.data() + (w * pal::kNvmWordBytes), pal::kNvmWordBytes};
        if (!flash_.ReadWord128Safe(
                sector_idx, base_off + (w * pal::kNvmWordBytes), word)) {
          slot_ok = false;
          slot_virgin = false;
          break;
        }
        if (!nvm_detail::IsAllErased(word)) {
          slot_virgin = false;
        }
      }

      if (slot_virgin) {
        continue;
      }

      scan.all_virgin = false;
      scan.next_free_slot = slot + 1U;

      if (!slot_ok) {
        continue;
      }

      uint32_t seq = 0U;
      uint32_t erases = 0U;
      if (nvm_detail::ValidateRecord(scratch_rec_, seq, erases) &&
          (!scan.has_valid || seq > scan.best_seq)) {
        scan.has_valid = true;
        scan.best_seq = seq;
        scan.best_erase_count = erases;
        std::copy_n(scratch_rec_.begin() +
                        static_cast<ptrdiff_t>(kNvmOffPayload),
                    kDspConfigWireBytes, scan.best_wire.begin());
      }
    }
  }

  [[nodiscard]] CLAK2_AXI_COLD bool
  WriteRecordAt(uint8_t sector_idx, size_t slot_idx, uint32_t seq,
                uint32_t erases,
                std::span<const uint8_t, kDspConfigWireBytes> wire) noexcept {
    nvm_detail::BuildRecord(scratch_rec_, seq, erases, wire);
    const size_t base_off = slot_idx * kNvmRecordBytes;

    // Program words 0..7 sequentially so word 7 (CRC-32 + commit_magic) is
    // committed strictly last.
    for (size_t w = 0U; w < kNvmWordsPerRecord; ++w) {
      const auto word = std::span<const uint8_t, pal::kNvmWordBytes>{
          scratch_rec_.data() + (w * pal::kNvmWordBytes), pal::kNvmWordBytes};
      if (!flash_.ProgramWord128(sector_idx,
                                 base_off + (w * pal::kNvmWordBytes), word)) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] CLAK2_AXI_COLD bool CompactAndRotate(
      uint32_t new_seq,
      std::span<const uint8_t, kDspConfigWireBytes> wire) noexcept {
    const auto old_sector = active_sector_;
    const auto target_sector = static_cast<uint8_t>(old_sector ^ 1U);

    if (!flash_.EraseSector(target_sector)) {
      return false;
    }
    const uint32_t target_erases = erase_count_ + 1U;
    // Store projected post-rotation erase count (old_sector erase follows
    // immediately) so an immediate reboot reports exact lifetime erases.
    if (!WriteRecordAt(target_sector, 0U, new_seq, target_erases + 1U, wire)) {
      erase_count_ = target_erases;
      return false;
    }

    // New preset is safely committed in target_sector; now erase old_sector.
    uint32_t updated_erases = target_erases;
    if (flash_.EraseSector(old_sector)) {
      ++updated_erases;
    }
    erase_count_ = updated_erases;
    active_sector_ = target_sector;
    next_slot_ = 1U;
    return true;
  }

  TFlash &flash_;
  std::array<uint8_t, kDspConfigWireBytes> saved_wire_{};
  // Superloop-only reusable scratch buffers (keeps PresetNvmStore stack small).
  std::array<uint8_t, kNvmRecordBytes> scratch_rec_{};
  std::array<uint8_t, kDspConfigWireBytes> scratch_wire_{};
  std::array<SectorScan, pal::kNvmSectorCount> scratch_scans_{};
  uint32_t write_count_{0U};
  uint32_t erase_count_{0U};
  uint32_t last_save_ms_{0U};
  size_t next_slot_{0U};
  uint8_t active_sector_{0U};
  bool has_saved_{false};
  bool has_saved_this_boot_{false};
};

} // namespace clak2::svc

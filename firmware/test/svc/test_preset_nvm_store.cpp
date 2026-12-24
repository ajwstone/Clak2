#include "clak2/svc/preset_nvm_store.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/simple_dsp_pipeline.hpp"
#include "clak2/dsp/soft_clipper.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/pal/flash_nvm.hpp"
#include "clak2/svc/webusb_protocol.hpp"

namespace clak2::svc {
namespace {

class MockFlashNvm {
public:
  static constexpr size_t kWordsPerSector =
      pal::kNvmSectorBytes / pal::kNvmWordBytes;

  MockFlashNvm() noexcept { ResetAllErased(); }

  void ResetAllErased() noexcept {
    for (auto &sector : mem_) {
      sector.fill(0xFFU);
    }
    for (auto &flags : ecc_err_) {
      flags.fill(false);
    }
    fail_erase_.fill(false);
    fail_program_after_calls_ = -1;
    program_calls_ = 0U;
    erase_calls_ = 0U;
  }

  void InjectEccError(uint8_t sector_idx, size_t byte_offset) noexcept {
    if (IsValidWordAddr(sector_idx, byte_offset)) {
      ecc_err_[sector_idx][byte_offset / pal::kNvmWordBytes] = true;
    }
  }

  void InjectProgramFailureAfter(int32_t successful_calls) noexcept {
    fail_program_after_calls_ = successful_calls;
  }

  void ClearProgramFailure() noexcept { fail_program_after_calls_ = -1; }

  void SetFailErase(uint8_t sector_idx, bool fail) noexcept {
    if (sector_idx < pal::kNvmSectorCount) {
      fail_erase_[sector_idx] = fail;
    }
  }

  void WriteRawByte(uint8_t sector_idx, size_t byte_offset,
                    uint8_t val) noexcept {
    if (sector_idx < pal::kNvmSectorCount &&
        byte_offset < pal::kNvmSectorBytes) {
      mem_[sector_idx][byte_offset] = val;
    }
  }

  void WriteRawRecord(uint8_t sector_idx, size_t slot_idx,
                      std::span<const uint8_t, kNvmRecordBytes> rec) noexcept {
    if (sector_idx < pal::kNvmSectorCount && slot_idx < kNvmSlotsPerSector) {
      const size_t base = slot_idx * kNvmRecordBytes;
      std::copy_n(rec.begin(), kNvmRecordBytes,
                  mem_[sector_idx].begin() + static_cast<std::ptrdiff_t>(base));
    }
  }

  [[nodiscard]] bool
  ReadWord128Safe(uint8_t sector_idx, size_t byte_offset,
                  std::span<uint8_t, pal::kNvmWordBytes> rx) const noexcept {
    if (!IsValidWordAddr(sector_idx, byte_offset)) {
      return false;
    }
    if (ecc_err_[sector_idx][byte_offset / pal::kNvmWordBytes]) {
      std::ranges::fill(rx, 0U);
      return false;
    }
    std::copy_n(mem_[sector_idx].begin() +
                    static_cast<std::ptrdiff_t>(byte_offset),
                pal::kNvmWordBytes, rx.begin());
    return true;
  }

  [[nodiscard]] bool
  ProgramWord128(uint8_t sector_idx, size_t byte_offset,
                 std::span<const uint8_t, pal::kNvmWordBytes> tx) noexcept {
    if (!IsValidWordAddr(sector_idx, byte_offset)) {
      return false;
    }
    if (fail_program_after_calls_ == 0) {
      return false;
    }
    if (fail_program_after_calls_ > 0) {
      --fail_program_after_calls_;
    }

    // Enforce STM32H7B0 virgin-only 128-bit ECC flash programming: any already
    // cleared bit (byte != 0xFF) rejects the write.
    const auto dst = std::span<uint8_t>{mem_[sector_idx]}.subspan(
        byte_offset, pal::kNvmWordBytes);
    for (const uint8_t existing : dst) {
      if (existing != 0xFFU) {
        return false;
      }
    }

    std::copy_n(tx.begin(), pal::kNvmWordBytes, dst.begin());
    ++program_calls_;
    return true;
  }

  [[nodiscard]] bool EraseSector(uint8_t sector_idx) noexcept {
    if (sector_idx >= pal::kNvmSectorCount || fail_erase_[sector_idx]) {
      return false;
    }
    mem_[sector_idx].fill(0xFFU);
    ecc_err_[sector_idx].fill(false);
    ++erase_calls_;
    return true;
  }

  [[nodiscard]] size_t GetProgramCalls() const noexcept {
    return program_calls_;
  }

  [[nodiscard]] size_t GetEraseCalls() const noexcept { return erase_calls_; }

  [[nodiscard]] std::span<const uint8_t, pal::kNvmSectorBytes>
  GetSectorBytes(uint8_t sector_idx) const noexcept {
    return mem_[sector_idx];
  }

private:
  [[nodiscard]] static constexpr bool
  IsValidWordAddr(uint8_t sector_idx, size_t byte_offset) noexcept {
    return sector_idx < pal::kNvmSectorCount &&
           (byte_offset % pal::kNvmWordBytes) == 0U &&
           (byte_offset + pal::kNvmWordBytes) <= pal::kNvmSectorBytes;
  }

  std::array<std::array<uint8_t, pal::kNvmSectorBytes>, pal::kNvmSectorCount>
      mem_{};
  std::array<std::array<bool, kWordsPerSector>, pal::kNvmSectorCount>
      ecc_err_{};
  std::array<bool, pal::kNvmSectorCount> fail_erase_{};
  int32_t fail_program_after_calls_{-1};
  size_t program_calls_{0U};
  size_t erase_calls_{0U};
};

static_assert(pal::FlashNvmDriver<MockFlashNvm>);

[[nodiscard]] dsp::DspConfig MakeRichConfig(dsp::CrossfeedPreset preset,
                                            float preamp_db,
                                            float band_gain_step_db) noexcept {
  dsp::DspConfig cfg{};
  cfg.crossfeed = dsp::MakeBs2bPreset(preset);
  cfg.soft_clipper.enabled = true;
  cfg.eq.enabled = true;
  cfg.eq.preamp_db = static_cast<float>(static_cast<int32_t>(
                         std::lroundf(preamp_db * 10.0f))) *
                     0.1f;
  const std::array<dsp::SvfFilterType, 6> types{
      dsp::SvfFilterType::kBypass,   dsp::SvfFilterType::kBell,
      dsp::SvfFilterType::kLowShelf, dsp::SvfFilterType::kHighShelf,
      dsp::SvfFilterType::kLowPass,  dsp::SvfFilterType::kHighPass,
  };
  for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
    const auto q_x100 = static_cast<int32_t>(50U + (i * 20U));
    const float raw_gain = -4.0f + (static_cast<float>(i) * band_gain_step_db);
    const auto gain_x10 = static_cast<int32_t>(std::lroundf(raw_gain * 10.0f));
    cfg.eq.bands[i] = dsp::SvfBandParams{
        .type = types[i % types.size()],
        .freq_hz = static_cast<float>(40U + (i * 1200U)),
        .q = static_cast<float>(q_x100) * 0.01f,
        .gain_db = static_cast<float>(gain_x10) * 0.1f,
    };
  }
  return cfg;
}

[[nodiscard]] std::array<uint8_t, kNvmRecordBytes>
BuildRawRecordForConfig(uint32_t seq, uint32_t erase_count,
                        const dsp::DspConfig &cfg) noexcept {
  std::array<uint8_t, kWebUsbDspConfigBytes> wire{};
  webusb_detail::EncodeDspConfig(cfg, wire);
  std::array<uint8_t, kNvmRecordBytes> rec{};
  nvm_detail::BuildRecord(rec, seq, erase_count, wire);
  return rec;
}

TEST(PresetNvmStoreTest, VirginFlashEnforcesOneTime128BitWrites) {
  MockFlashNvm flash{};
  std::array<uint8_t, pal::kNvmWordBytes> tx{};
  tx.fill(0xAAU);
  EXPECT_TRUE(flash.ProgramWord128(0U, 0U, tx));
  // Re-programming an already programmed 128-bit word must fail.
  tx.fill(0x00U);
  EXPECT_FALSE(flash.ProgramWord128(0U, 0U, tx));
  // Erasing restores virgin 0xFF state and allows programming again.
  EXPECT_TRUE(flash.EraseSector(0U));
  EXPECT_TRUE(flash.ProgramWord128(0U, 0U, tx));
}

TEST(PresetNvmStoreTest, EmptyVirginFlashLoadReturnsFalseAndZeroCounters) {
  MockFlashNvm flash{};
  PresetNvmStore<MockFlashNvm> store{flash};

  dsp::DspConfig loaded{};
  loaded.soft_clipper.enabled = true;
  EXPECT_FALSE(store.Load(loaded));
  EXPECT_FALSE(store.HasSavedPreset());
  EXPECT_EQ(store.GetWriteCount(), 0U);
  EXPECT_EQ(store.GetEraseCount(), 0U);
  EXPECT_EQ(store.GetActiveSector(), 0U);
  EXPECT_EQ(store.GetNextSlot(), 0U);
  EXPECT_EQ(flash.GetEraseCalls(), 0U);
}

TEST(PresetNvmStoreTest, DirtyInvalidFlashErasesSector0AndReturnsFalse) {
  MockFlashNvm flash{};
  // Case 1: garbage non-0xFF byte in sector 0, no valid record anywhere.
  flash.WriteRawByte(0U, 16U, 0x00U);
  PresetNvmStore<MockFlashNvm> store{flash};

  dsp::DspConfig loaded{};
  EXPECT_FALSE(store.Load(loaded));
  EXPECT_FALSE(store.HasSavedPreset());
  EXPECT_EQ(store.GetWriteCount(), 0U);
  EXPECT_EQ(store.GetEraseCount(), 1U);
  EXPECT_EQ(store.GetActiveSector(), 0U);
  EXPECT_EQ(store.GetNextSlot(), 0U);
  EXPECT_EQ(flash.GetEraseCalls(), 1U);

  // Case 2: ECC error in sector 0 with EraseSector(0) failing -> erase_count 0.
  flash.ResetAllErased();
  flash.InjectEccError(0U, 128U);
  flash.SetFailErase(0U, true);
  PresetNvmStore<MockFlashNvm> store_fail{flash};
  EXPECT_FALSE(store_fail.Load(loaded));
  EXPECT_EQ(store_fail.GetEraseCount(), 0U);
}

TEST(PresetNvmStoreTest, SaveAndLoadRoundTripAcrossPowerCycleAllPresets) {
  MockFlashNvm flash{};
  const std::array<dsp::CrossfeedPreset, 5> presets{
      dsp::CrossfeedPreset::kBypass,     dsp::CrossfeedPreset::kDefault,
      dsp::CrossfeedPreset::kCMoy,       dsp::CrossfeedPreset::kJMeier,
      dsp::CrossfeedPreset::kSpeakerItd,
  };

  uint32_t expected_writes = 0U;
  uint32_t now_ms = 1000U;
  for (size_t i = 0U; i < presets.size(); ++i) {
    PresetNvmStore<MockFlashNvm> writer{flash};
    dsp::DspConfig boot_cfg{};
    const bool had_prior = writer.Load(boot_cfg);
    EXPECT_EQ(had_prior, i > 0U);

    const dsp::DspConfig cfg = MakeRichConfig(
        presets[i], -3.5f + (static_cast<float>(i) * 0.5f), 0.8f);
    EXPECT_EQ(writer.Save(cfg, now_ms), NvmSaveResult::kSaved);
    ++expected_writes;
    EXPECT_EQ(writer.GetWriteCount(), expected_writes);
    EXPECT_TRUE(writer.HasSavedPreset());
    now_ms += kNvmSaveCooldownMs;

    // Simulate power cycle with a fresh PresetNvmStore reading the same Flash.
    PresetNvmStore<MockFlashNvm> reader{flash};
    dsp::DspConfig reloaded{};
    ASSERT_TRUE(reader.Load(reloaded));
    EXPECT_EQ(reloaded, cfg);
    EXPECT_TRUE(reader.HasSavedPreset());
    EXPECT_EQ(reader.GetWriteCount(), expected_writes);
    EXPECT_EQ(reader.GetEraseCount(), 0U);
    EXPECT_EQ(reader.GetActiveSector(), 0U);
    EXPECT_EQ(reader.GetNextSlot(), expected_writes);
  }
}

TEST(PresetNvmStoreTest, ByteIdenticalDeduplicationSkipsFlashAndWriteCount) {
  MockFlashNvm flash{};
  PresetNvmStore<MockFlashNvm> store{flash};
  dsp::DspConfig cfg = MakeRichConfig(dsp::CrossfeedPreset::kCMoy, -2.5f, 0.5f);

  EXPECT_EQ(store.Save(cfg, 100U), NvmSaveResult::kSaved);
  const size_t prog_after_first = flash.GetProgramCalls();
  EXPECT_EQ(store.GetWriteCount(), 1U);
  EXPECT_EQ(store.GetNextSlot(), 1U);

  // Identical config (even well within or past cooldown) returns kNoChange.
  EXPECT_EQ(store.Save(cfg, 150U), NvmSaveResult::kNoChange);
  EXPECT_EQ(store.Save(cfg, 10000U), NvmSaveResult::kNoChange);
  EXPECT_EQ(flash.GetProgramCalls(), prog_after_first);
  EXPECT_EQ(store.GetWriteCount(), 1U);
  EXPECT_EQ(store.GetNextSlot(), 1U);

  // Also verify dedup works across sub-quantization noise that encodes
  // identically on the 88-byte wire.
  dsp::DspConfig same_wire = cfg;
  same_wire.eq.preamp_db = -2.51f;
  EXPECT_EQ(store.Save(same_wire, 10000U), NvmSaveResult::kNoChange);
  EXPECT_EQ(flash.GetProgramCalls(), prog_after_first);
}

TEST(PresetNvmStoreTest, CooldownEnforces2000MsAndHandlesUint32Wraparound) {
  MockFlashNvm flash{};
  PresetNvmStore<MockFlashNvm> store{flash};

  const dsp::DspConfig cfg1 =
      MakeRichConfig(dsp::CrossfeedPreset::kDefault, -1.0f, 0.5f);
  const dsp::DspConfig cfg2 =
      MakeRichConfig(dsp::CrossfeedPreset::kCMoy, -2.0f, 0.5f);
  const dsp::DspConfig cfg3 =
      MakeRichConfig(dsp::CrossfeedPreset::kJMeier, -3.0f, 0.5f);
  const dsp::DspConfig cfg4 =
      MakeRichConfig(dsp::CrossfeedPreset::kSpeakerItd, -4.0f, 0.5f);

  // Start near uint32_t max so +2000 ms wraps around zero.
  constexpr uint32_t kStartMs = std::numeric_limits<uint32_t>::max() - 500U;
  EXPECT_EQ(store.Save(cfg1, kStartMs), NvmSaveResult::kSaved);
  EXPECT_EQ(store.Save(cfg2, kStartMs + 1999U), NvmSaveResult::kRateLimited);
  EXPECT_EQ(store.GetWriteCount(), 1U);

  // Exact boundary (kStartMs + 2000U wrapped in uint32_t) must succeed.
  const uint32_t kBoundaryMs = kStartMs + kNvmSaveCooldownMs;
  EXPECT_LT(kBoundaryMs, kStartMs);
  EXPECT_EQ(store.Save(cfg2, kBoundaryMs), NvmSaveResult::kSaved);
  EXPECT_EQ(store.GetWriteCount(), 2U);

  // Still rate-limited 1999 ms after wrapped timestamp, accepted at +2000 ms.
  EXPECT_EQ(store.Save(cfg3, kBoundaryMs + 1999U), NvmSaveResult::kRateLimited);
  EXPECT_EQ(store.Save(cfg3, kBoundaryMs + kNvmSaveCooldownMs),
            NvmSaveResult::kSaved);
  EXPECT_EQ(store.GetWriteCount(), 3U);

  // Fresh boot after Load() must allow immediate Save() without cooldown block.
  PresetNvmStore<MockFlashNvm> rebooted{flash};
  dsp::DspConfig boot_cfg{};
  ASSERT_TRUE(rebooted.Load(boot_cfg));
  EXPECT_EQ(rebooted.Save(cfg4, 0U), NvmSaveResult::kSaved);
  EXPECT_EQ(rebooted.GetWriteCount(), 4U);
}

TEST(PresetNvmStoreTest, AppendOnlyWearLevelingAndPingPongRotations) {
  MockFlashNvm flash{};
  PresetNvmStore<MockFlashNvm> store{flash};
  uint32_t now_ms = 0U;

  // Fill all 64 slots in Sector 0.
  for (size_t i = 0U; i < kNvmSlotsPerSector; ++i) {
    const dsp::DspConfig cfg =
        MakeRichConfig(static_cast<dsp::CrossfeedPreset>(i % 5U),
                       -10.0f + (static_cast<float>(i % 15U) * 0.5f), 0.3f);
    ASSERT_EQ(store.Save(cfg, now_ms), NvmSaveResult::kSaved);
    now_ms += kNvmSaveCooldownMs;
    EXPECT_EQ(store.GetActiveSector(), 0U);
    EXPECT_EQ(store.GetNextSlot(), i + 1U);
    EXPECT_EQ(store.GetEraseCount(), 0U);
    EXPECT_EQ(store.GetWriteCount(), static_cast<uint32_t>(i + 1U));
  }

  // Save #65 triggers rotation into Sector 1 slot 0: target erase + old erase.
  const dsp::DspConfig cfg65 =
      MakeRichConfig(dsp::CrossfeedPreset::kSpeakerItd, -1.5f, 0.7f);
  ASSERT_EQ(store.Save(cfg65, now_ms), NvmSaveResult::kSaved);
  now_ms += kNvmSaveCooldownMs;
  EXPECT_EQ(store.GetActiveSector(), 1U);
  EXPECT_EQ(store.GetNextSlot(), 1U);
  EXPECT_EQ(store.GetEraseCount(), 2U);
  EXPECT_EQ(store.GetWriteCount(), 65U);

  // Fill remaining 63 slots in Sector 1 (total 64 slots in Sector 1).
  for (size_t i = 1U; i < kNvmSlotsPerSector; ++i) {
    const dsp::DspConfig cfg =
        MakeRichConfig(static_cast<dsp::CrossfeedPreset>((i + 2U) % 5U),
                       -8.0f + (static_cast<float>(i % 12U) * 0.5f), 0.4f);
    ASSERT_EQ(store.Save(cfg, now_ms), NvmSaveResult::kSaved);
    now_ms += kNvmSaveCooldownMs;
    EXPECT_EQ(store.GetActiveSector(), 1U);
    EXPECT_EQ(store.GetNextSlot(), i + 1U);
    EXPECT_EQ(store.GetEraseCount(), 2U);
  }

  // Save #129 triggers second rotation back to Sector 0 slot 0.
  const dsp::DspConfig cfg129 =
      MakeRichConfig(dsp::CrossfeedPreset::kJMeier, -0.5f, 0.9f);
  ASSERT_EQ(store.Save(cfg129, now_ms), NvmSaveResult::kSaved);
  EXPECT_EQ(store.GetActiveSector(), 0U);
  EXPECT_EQ(store.GetNextSlot(), 1U);
  EXPECT_EQ(store.GetEraseCount(), 4U);
  EXPECT_EQ(store.GetWriteCount(), 129U);

  // Reboot and verify Sector 0 slot 0 loads cfg129 cleanly.
  PresetNvmStore<MockFlashNvm> reader{flash};
  dsp::DspConfig reloaded{};
  ASSERT_TRUE(reader.Load(reloaded));
  EXPECT_EQ(reloaded, cfg129);
  EXPECT_EQ(reader.GetActiveSector(), 0U);
  EXPECT_EQ(reader.GetNextSlot(), 1U);
  EXPECT_EQ(reader.GetEraseCount(), 4U);
  EXPECT_EQ(reader.GetWriteCount(), 129U);
}

TEST(PresetNvmStoreTest, TornEccReadFallsBackAndSkipsTornSlotOnNextSave) {
  MockFlashNvm flash{};
  PresetNvmStore<MockFlashNvm> writer{flash};

  const dsp::DspConfig cfg1 =
      MakeRichConfig(dsp::CrossfeedPreset::kDefault, -2.0f, 0.5f);
  const dsp::DspConfig cfg2 =
      MakeRichConfig(dsp::CrossfeedPreset::kCMoy, -4.0f, 0.5f);
  const dsp::DspConfig cfg3 =
      MakeRichConfig(dsp::CrossfeedPreset::kJMeier, -5.0f, 0.5f);

  ASSERT_EQ(writer.Save(cfg1, 0U), NvmSaveResult::kSaved);
  ASSERT_EQ(writer.Save(cfg2, 2000U), NvmSaveResult::kSaved);

  // Simulate torn ECC word inside slot 1 (record 2, word 3).
  flash.InjectEccError(0U, kNvmRecordBytes + (3U * pal::kNvmWordBytes));

  PresetNvmStore<MockFlashNvm> rebooted{flash};
  dsp::DspConfig loaded{};
  ASSERT_TRUE(rebooted.Load(loaded));
  EXPECT_EQ(loaded, cfg1);
  EXPECT_EQ(rebooted.GetWriteCount(), 1U);
  // Slot 1 is non-virgin due to ECC failure, so next_slot must advance to 2.
  EXPECT_EQ(rebooted.GetNextSlot(), 2U);

  // Next save writes cleanly into slot 2 without touching torn slot 1.
  EXPECT_EQ(rebooted.Save(cfg3, 0U), NvmSaveResult::kSaved);
  EXPECT_EQ(rebooted.GetNextSlot(), 3U);
  EXPECT_EQ(rebooted.GetWriteCount(), 2U);

  PresetNvmStore<MockFlashNvm> verify{flash};
  dsp::DspConfig reloaded{};
  ASSERT_TRUE(verify.Load(reloaded));
  EXPECT_EQ(reloaded, cfg3);
}

TEST(PresetNvmStoreTest, BadRecordsIgnoredAndHigherSeqWinsWithinSector) {
  MockFlashNvm flash{};
  const dsp::DspConfig cfg_good_high =
      MakeRichConfig(dsp::CrossfeedPreset::kCMoy, -3.0f, 0.5f);
  const dsp::DspConfig cfg_good_low =
      MakeRichConfig(dsp::CrossfeedPreset::kDefault, -1.0f, 0.4f);

  // Slot 0: bad magic.
  auto bad_magic = BuildRawRecordForConfig(10U, 0U, cfg_good_low);
  bad_magic[0] ^= 0xFFU;
  flash.WriteRawRecord(0U, 0U, bad_magic);

  // Slot 1: bad version.
  auto bad_ver = BuildRawRecordForConfig(10U, 0U, cfg_good_low);
  bad_ver[kNvmOffVersion] = 2U;
  flash.WriteRawRecord(0U, 1U, bad_ver);

  // Slot 2: bad commit magic.
  auto bad_commit = BuildRawRecordForConfig(10U, 0U, cfg_good_low);
  bad_commit[kNvmOffCommit] ^= 0x01U;
  flash.WriteRawRecord(0U, 2U, bad_commit);

  // Slot 3: bad CRC-32.
  auto bad_crc = BuildRawRecordForConfig(10U, 0U, cfg_good_low);
  bad_crc[kNvmOffCrc32] ^= 0x80U;
  flash.WriteRawRecord(0U, 3U, bad_crc);

  // Slot 4: seq == 0 (invalid even with matching CRC/commit).
  const auto seq_zero = BuildRawRecordForConfig(0U, 0U, cfg_good_low);
  flash.WriteRawRecord(0U, 4U, seq_zero);

  // Slot 5: valid record with seq == 7.
  flash.WriteRawRecord(0U, 5U, BuildRawRecordForConfig(7U, 2U, cfg_good_high));

  // Slot 6: valid record with lower seq == 5 (must not overwrite best_seq=7).
  flash.WriteRawRecord(0U, 6U, BuildRawRecordForConfig(5U, 1U, cfg_good_low));

  PresetNvmStore<MockFlashNvm> store{flash};
  dsp::DspConfig loaded{};
  ASSERT_TRUE(store.Load(loaded));
  EXPECT_EQ(loaded, cfg_good_high);
  EXPECT_EQ(store.GetWriteCount(), 7U);
  EXPECT_EQ(store.GetEraseCount(), 2U);
  EXPECT_EQ(store.GetNextSlot(), 7U);
}

TEST(PresetNvmStoreTest,
     InterruptedRotationPicksHigherSeqWinnerAndErasesLoser) {
  // Case A: Sector 1 has higher seq -> winner = 1, loser = 0 erased.
  {
    MockFlashNvm flash{};
    const dsp::DspConfig cfg_old =
        MakeRichConfig(dsp::CrossfeedPreset::kDefault, -2.0f, 0.3f);
    const dsp::DspConfig cfg_new =
        MakeRichConfig(dsp::CrossfeedPreset::kSpeakerItd, -1.0f, 0.6f);

    flash.WriteRawRecord(0U, 63U, BuildRawRecordForConfig(64U, 2U, cfg_old));
    flash.WriteRawRecord(1U, 0U, BuildRawRecordForConfig(65U, 4U, cfg_new));

    PresetNvmStore<MockFlashNvm> store{flash};
    dsp::DspConfig loaded{};
    ASSERT_TRUE(store.Load(loaded));
    EXPECT_EQ(loaded, cfg_new);
    EXPECT_EQ(store.GetActiveSector(), 1U);
    EXPECT_EQ(store.GetNextSlot(), 1U);
    EXPECT_EQ(store.GetWriteCount(), 65U);
    EXPECT_EQ(store.GetEraseCount(), 4U);
    EXPECT_TRUE(nvm_detail::IsAllErased(flash.GetSectorBytes(0U)));
  }

  // Case B: Sector 0 has higher seq -> winner = 0, loser = 1 erased.
  {
    MockFlashNvm flash{};
    const dsp::DspConfig cfg_old =
        MakeRichConfig(dsp::CrossfeedPreset::kCMoy, -4.0f, 0.3f);
    const dsp::DspConfig cfg_new =
        MakeRichConfig(dsp::CrossfeedPreset::kJMeier, -0.5f, 0.8f);

    flash.WriteRawRecord(1U, 63U, BuildRawRecordForConfig(128U, 4U, cfg_old));
    flash.WriteRawRecord(0U, 0U, BuildRawRecordForConfig(129U, 6U, cfg_new));

    PresetNvmStore<MockFlashNvm> store{flash};
    dsp::DspConfig loaded{};
    ASSERT_TRUE(store.Load(loaded));
    EXPECT_EQ(loaded, cfg_new);
    EXPECT_EQ(store.GetActiveSector(), 0U);
    EXPECT_EQ(store.GetNextSlot(), 1U);
    EXPECT_EQ(store.GetWriteCount(), 129U);
    EXPECT_EQ(store.GetEraseCount(), 6U);
    EXPECT_TRUE(nvm_detail::IsAllErased(flash.GetSectorBytes(1U)));
  }

  // Case C: Loser erase failure still loads winner without incrementing erase.
  {
    MockFlashNvm flash{};
    const dsp::DspConfig cfg_old =
        MakeRichConfig(dsp::CrossfeedPreset::kDefault, -2.0f, 0.3f);
    const dsp::DspConfig cfg_new =
        MakeRichConfig(dsp::CrossfeedPreset::kSpeakerItd, -1.0f, 0.6f);

    flash.WriteRawRecord(0U, 63U, BuildRawRecordForConfig(64U, 2U, cfg_old));
    flash.WriteRawRecord(1U, 0U, BuildRawRecordForConfig(65U, 4U, cfg_new));
    flash.SetFailErase(0U, true);

    PresetNvmStore<MockFlashNvm> store{flash};
    dsp::DspConfig loaded{};
    ASSERT_TRUE(store.Load(loaded));
    EXPECT_EQ(loaded, cfg_new);
    EXPECT_EQ(store.GetEraseCount(), 3U);
  }
}

TEST(PresetNvmStoreTest, ProgramFailureOnNormalSlotAdvancesNextSlot) {
  MockFlashNvm flash{};
  PresetNvmStore<MockFlashNvm> store{flash};

  const dsp::DspConfig cfg1 =
      MakeRichConfig(dsp::CrossfeedPreset::kDefault, -1.0f, 0.4f);
  const dsp::DspConfig cfg2 =
      MakeRichConfig(dsp::CrossfeedPreset::kCMoy, -2.0f, 0.5f);
  const dsp::DspConfig cfg3 =
      MakeRichConfig(dsp::CrossfeedPreset::kJMeier, -3.0f, 0.6f);

  ASSERT_EQ(store.Save(cfg1, 0U), NvmSaveResult::kSaved);
  EXPECT_EQ(store.GetNextSlot(), 1U);

  // Fail after 3 words of slot 1 so slot 1 is partially programmed.
  flash.InjectProgramFailureAfter(3);
  EXPECT_EQ(store.Save(cfg2, 2000U), NvmSaveResult::kFlashError);
  EXPECT_EQ(store.GetWriteCount(), 1U);
  // Partial slot 1 must be skipped (next_slot advances to 2).
  EXPECT_EQ(store.GetNextSlot(), 2U);

  // Clear failure: subsequent save succeeds in slot 2 without overwriting slot
  // 1.
  flash.ClearProgramFailure();
  EXPECT_EQ(store.Save(cfg3, 2000U), NvmSaveResult::kSaved);
  EXPECT_EQ(store.GetWriteCount(), 2U);
  EXPECT_EQ(store.GetNextSlot(), 3U);

  PresetNvmStore<MockFlashNvm> reader{flash};
  dsp::DspConfig reloaded{};
  ASSERT_TRUE(reader.Load(reloaded));
  EXPECT_EQ(reloaded, cfg3);
}

TEST(PresetNvmStoreTest,
     RotationErrorPathsHandleTargetEraseProgramAndOldErase) {
  // Helper to pre-fill Sector 0 up to slot 64 (full) cleanly.
  const auto fill_sector0 = [](PresetNvmStore<MockFlashNvm> &store,
                               uint32_t &out_now_ms) {
    uint32_t now_ms = 0U;
    for (size_t i = 0U; i < kNvmSlotsPerSector; ++i) {
      const dsp::DspConfig cfg =
          MakeRichConfig(static_cast<dsp::CrossfeedPreset>(i % 5U),
                         -5.0f + (static_cast<float>(i % 10U) * 0.5f), 0.4f);
      ASSERT_EQ(store.Save(cfg, now_ms), NvmSaveResult::kSaved);
      now_ms += kNvmSaveCooldownMs;
    }
    ASSERT_EQ(store.GetActiveSector(), 0U);
    ASSERT_EQ(store.GetNextSlot(), kNvmSlotsPerSector);
    out_now_ms = now_ms;
  };

  // 1. Target sector erase fails during rotation -> kFlashError, old active
  // sector preserved, erase_count unchanged.
  {
    MockFlashNvm flash{};
    PresetNvmStore<MockFlashNvm> store{flash};
    uint32_t now_ms = 0U;
    fill_sector0(store, now_ms);
    ASSERT_FALSE(HasFailure());
    flash.SetFailErase(1U, true);

    const dsp::DspConfig next_cfg =
        MakeRichConfig(dsp::CrossfeedPreset::kSpeakerItd, -1.5f, 0.8f);
    EXPECT_EQ(store.Save(next_cfg, now_ms), NvmSaveResult::kFlashError);
    EXPECT_EQ(store.GetActiveSector(), 0U);
    EXPECT_EQ(store.GetNextSlot(), kNvmSlotsPerSector);
    EXPECT_EQ(store.GetEraseCount(), 0U);
    EXPECT_EQ(store.GetWriteCount(), 64U);
  }

  // 2. Program fails during rotation -> kFlashError, erase_count incremented
  // for target erase, old active sector preserved.
  {
    MockFlashNvm flash{};
    PresetNvmStore<MockFlashNvm> store{flash};
    uint32_t now_ms = 0U;
    fill_sector0(store, now_ms);
    ASSERT_FALSE(HasFailure());
    flash.InjectProgramFailureAfter(4);

    const dsp::DspConfig next_cfg =
        MakeRichConfig(dsp::CrossfeedPreset::kSpeakerItd, -1.5f, 0.8f);
    EXPECT_EQ(store.Save(next_cfg, now_ms), NvmSaveResult::kFlashError);
    EXPECT_EQ(store.GetActiveSector(), 0U);
    EXPECT_EQ(store.GetNextSlot(), kNvmSlotsPerSector);
    EXPECT_EQ(store.GetEraseCount(), 1U);
    EXPECT_EQ(store.GetWriteCount(), 64U);
  }

  // 3. Old-sector erase fails after target commit -> target record still
  // committed and returns kSaved, active_sector == 1, next_slot == 1,
  // erase_count == 1.
  {
    MockFlashNvm flash{};
    PresetNvmStore<MockFlashNvm> store{flash};
    uint32_t now_ms = 0U;
    fill_sector0(store, now_ms);
    ASSERT_FALSE(HasFailure());
    flash.SetFailErase(0U, true);

    const dsp::DspConfig next_cfg =
        MakeRichConfig(dsp::CrossfeedPreset::kSpeakerItd, -1.5f, 0.8f);
    EXPECT_EQ(store.Save(next_cfg, now_ms), NvmSaveResult::kSaved);
    EXPECT_EQ(store.GetActiveSector(), 1U);
    EXPECT_EQ(store.GetNextSlot(), 1U);
    EXPECT_EQ(store.GetEraseCount(), 1U);
    EXPECT_EQ(store.GetWriteCount(), 65U);

    // Reboot resolves both sectors via higher seq (65 > 64) and reclaims
    // sector 0 once erase works again.
    flash.SetFailErase(0U, false);
    PresetNvmStore<MockFlashNvm> rebooted{flash};
    dsp::DspConfig reloaded{};
    ASSERT_TRUE(rebooted.Load(reloaded));
    EXPECT_EQ(reloaded, next_cfg);
    EXPECT_EQ(rebooted.GetActiveSector(), 1U);
    EXPECT_EQ(rebooted.GetEraseCount(), 2U);
  }
}

TEST(PresetNvmStoreTest, RecordValidationHelpersCoverEdgeCases) {
  constexpr std::array<uint8_t, 4> kAllErased{0xFFU, 0xFFU, 0xFFU, 0xFFU};
  constexpr std::array<uint8_t, 4> kNotErasedLast{0xFFU, 0xFFU, 0xFFU, 0xFEU};
  static_assert(nvm_detail::IsAllErased(kAllErased));
  static_assert(nvm_detail::IsAllErased(std::span<const uint8_t>{}));
  static_assert(!nvm_detail::IsAllErased(kNotErasedLast));

  EXPECT_TRUE(nvm_detail::IsAllErased(kAllErased));
  EXPECT_FALSE(nvm_detail::IsAllErased(kNotErasedLast));

  const dsp::DspConfig cfg =
      MakeRichConfig(dsp::CrossfeedPreset::kJMeier, -2.0f, 0.5f);
  std::array<uint8_t, kNvmRecordBytes> rec =
      BuildRawRecordForConfig(42U, 7U, cfg);

  uint32_t seq = 0U;
  uint32_t erases = 0U;
  EXPECT_TRUE(nvm_detail::ValidateRecord(rec, seq, erases));
  EXPECT_EQ(seq, 42U);
  EXPECT_EQ(erases, 7U);

  // Corrupt magic.
  auto tmp = rec;
  tmp[kNvmOffMagic + 3U] ^= 0x01U;
  EXPECT_FALSE(nvm_detail::ValidateRecord(tmp, seq, erases));

  // Corrupt version.
  tmp = rec;
  tmp[kNvmOffVersion + 1U] = 1U;
  EXPECT_FALSE(nvm_detail::ValidateRecord(tmp, seq, erases));

  // Corrupt commit magic.
  tmp = rec;
  tmp[kNvmOffCommit + 2U] ^= 0x10U;
  EXPECT_FALSE(nvm_detail::ValidateRecord(tmp, seq, erases));

  // Corrupt CRC32.
  tmp = rec;
  tmp[kNvmOffCrc32 + 1U] ^= 0x04U;
  EXPECT_FALSE(nvm_detail::ValidateRecord(tmp, seq, erases));

  // seq == 0 with valid CRC and commit magic.
  tmp = BuildRawRecordForConfig(0U, 3U, cfg);
  EXPECT_FALSE(nvm_detail::ValidateRecord(tmp, seq, erases));
}

} // namespace
} // namespace clak2::svc

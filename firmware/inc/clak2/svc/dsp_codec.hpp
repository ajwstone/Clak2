#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/dsp_pipeline.hpp"
#include "clak2/dsp/fast_math.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/platform.hpp"

/// @file dsp_codec.hpp
/// @brief Shared zero-heap binary DSP config codec, EQ validation bounds,
/// little-endian wire helpers, and IEEE 802.3 CRC-32 used by both WebUSB
/// control and internal Flash NVM storage.

namespace clak2::svc {

inline constexpr size_t kDspConfigWireBytes = 88U;
inline constexpr size_t kEqBandWireBytes = 8U;
inline constexpr size_t kGlobalWireBytes = 6U;

static_assert(kDspConfigWireBytes ==
                  8U + (dsp::kMaxSvfEqBands * kEqBandWireBytes),
              "DspConfig wire size must match 8 B header + EQ band table");

inline constexpr int32_t kMinEqFreqHz = 10;
inline constexpr int32_t kMaxEqFreqHz = 22000;
inline constexpr int32_t kMinEqQx100 = 10;
inline constexpr int32_t kMaxEqQx100 = 2000;
inline constexpr int32_t kMinEqGainTenthsDb = -240;
inline constexpr int32_t kMaxEqGainTenthsDb = 240;
inline constexpr int32_t kMinEqPreampTenthsDb = -240;
inline constexpr int32_t kMaxEqPreampTenthsDb = 60;
inline constexpr float kTenthsDbScale = 10.0f;
inline constexpr float kInvTenthsDbScale = 0.1f;
inline constexpr float kHundredthsQScale = 100.0f;
inline constexpr float kInvHundredthsQScale = 0.01f;
inline constexpr uint8_t kMaxCrossfeedPreset =
    static_cast<uint8_t>(std::to_underlying(dsp::CrossfeedPreset::kSpeakerItd));
inline constexpr uint8_t kCrossfeedCustomCode =
    static_cast<uint8_t>(kMaxCrossfeedPreset + 1U);
inline constexpr uint8_t kMaxSvfFilterType =
    static_cast<uint8_t>(std::to_underlying(dsp::SvfFilterType::kHighPass));

/// @brief Maps BS2B crossfeed params to a compact preset code (0..4, 5=custom).
[[nodiscard]] CLAK2_AXI_COLD constexpr uint8_t
CrossfeedPresetCode(const dsp::Bs2bParams &cf) noexcept {
  if (!cf.enabled) {
    return static_cast<uint8_t>(
        std::to_underlying(dsp::CrossfeedPreset::kBypass));
  }
  if (cf == dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kDefault)) {
    return static_cast<uint8_t>(
        std::to_underlying(dsp::CrossfeedPreset::kDefault));
  }
  if (cf == dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kCMoy)) {
    return static_cast<uint8_t>(
        std::to_underlying(dsp::CrossfeedPreset::kCMoy));
  }
  if (cf == dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kJMeier)) {
    return static_cast<uint8_t>(
        std::to_underlying(dsp::CrossfeedPreset::kJMeier));
  }
  if (cf == dsp::MakeBs2bPreset(dsp::CrossfeedPreset::kSpeakerItd)) {
    return static_cast<uint8_t>(
        std::to_underlying(dsp::CrossfeedPreset::kSpeakerItd));
  }
  return kCrossfeedCustomCode;
}

/// @brief Computes standard IEEE 802.3 CRC-32 (poly 0xEDB88320) with zero LUT.
[[nodiscard]] constexpr uint32_t
ComputeCrc32(std::span<const uint8_t> data) noexcept {
  uint32_t crc = 0xFFFFFFFFUL;
  for (const uint8_t byte : data) {
    crc ^= static_cast<uint32_t>(byte);
    for (uint8_t bit = 0U; bit < 8U; ++bit) {
      const uint32_t mask = 0U - (crc & 1UL);
      crc = (crc >> 1U) ^ (0xEDB88320UL & mask);
    }
  }
  return ~crc;
}

namespace dsp_codec {

[[nodiscard]] constexpr uint16_t ReadLeU16(std::span<const uint8_t> buf,
                                           size_t off) noexcept {
  return static_cast<uint16_t>(
      static_cast<uint16_t>(buf[off]) |
      static_cast<uint16_t>(static_cast<uint16_t>(buf[off + 1U]) << 8U));
}

[[nodiscard]] constexpr int16_t ReadLeI16(std::span<const uint8_t> buf,
                                          size_t off) noexcept {
  return static_cast<int16_t>(ReadLeU16(buf, off));
}

[[nodiscard]] constexpr uint32_t ReadLeU32(std::span<const uint8_t> buf,
                                           size_t off) noexcept {
  return static_cast<uint32_t>(buf[off]) |
         (static_cast<uint32_t>(buf[off + 1U]) << 8U) |
         (static_cast<uint32_t>(buf[off + 2U]) << 16U) |
         (static_cast<uint32_t>(buf[off + 3U]) << 24U);
}

constexpr void WriteLeU16(std::span<uint8_t> buf, size_t off,
                          uint16_t val) noexcept {
  buf[off] = static_cast<uint8_t>(val & 0xFFU);
  buf[off + 1U] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
}

constexpr void WriteLeI16(std::span<uint8_t> buf, size_t off,
                          int16_t val) noexcept {
  WriteLeU16(buf, off, static_cast<uint16_t>(val));
}

constexpr void WriteLeU32(std::span<uint8_t> buf, size_t off,
                          uint32_t val) noexcept {
  buf[off] = static_cast<uint8_t>(val & 0xFFU);
  buf[off + 1U] = static_cast<uint8_t>((val >> 8U) & 0xFFU);
  buf[off + 2U] = static_cast<uint8_t>((val >> 16U) & 0xFFU);
  buf[off + 3U] = static_cast<uint8_t>((val >> 24U) & 0xFFU);
}

[[nodiscard]] constexpr int32_t ClampRoundToI32(float value, int32_t lo,
                                                int32_t hi) noexcept {
  const float clean = dsp::fast_math::sanitize_non_finite(value, 0.0f);
  const float clamped =
      std::clamp(clean, static_cast<float>(lo), static_cast<float>(hi));
  const float biased = clamped + (clamped >= 0.0f ? 0.5f : -0.5f);
  return std::clamp(static_cast<int32_t>(biased), lo, hi);
}

[[nodiscard]] constexpr uint16_t ClampRoundToU16(float value, int32_t lo,
                                                 int32_t hi) noexcept {
  return static_cast<uint16_t>(ClampRoundToI32(value, lo, hi));
}

[[nodiscard]] constexpr int16_t ClampRoundToI16(float value, int32_t lo,
                                                int32_t hi) noexcept {
  return static_cast<int16_t>(ClampRoundToI32(value, lo, hi));
}

inline void ApplyCrossfeedCode(uint8_t code, dsp::Bs2bParams &cf) noexcept {
  const uint8_t clamped = std::min<uint8_t>(code, kMaxCrossfeedPreset);
  cf = dsp::MakeBs2bPreset(static_cast<dsp::CrossfeedPreset>(clamped));
}

inline void EncodeEqBandFields(const dsp::SvfBandParams &band,
                               uint8_t &out_type,
                               std::span<uint8_t> out_fqg) noexcept {
  const auto raw_type = static_cast<uint8_t>(std::to_underlying(band.type));
  out_type = (raw_type <= kMaxSvfFilterType) ? raw_type : 0U;
  WriteLeU16(out_fqg, 0U,
             ClampRoundToU16(band.freq_hz, kMinEqFreqHz, kMaxEqFreqHz));
  WriteLeU16(
      out_fqg, 2U,
      ClampRoundToU16(band.q * kHundredthsQScale, kMinEqQx100, kMaxEqQx100));
  WriteLeI16(out_fqg, 4U,
             ClampRoundToI16(band.gain_db * kTenthsDbScale, kMinEqGainTenthsDb,
                             kMaxEqGainTenthsDb));
}

inline void DecodeEqBandFieldsClamped(uint8_t raw_type,
                                      std::span<const uint8_t> packed_fqg,
                                      dsp::SvfBandParams &band) noexcept {
  const uint8_t clamped_type = std::min<uint8_t>(raw_type, kMaxSvfFilterType);
  const auto freq_hz = std::clamp<int32_t>(ReadLeU16(packed_fqg, 0U),
                                           kMinEqFreqHz, kMaxEqFreqHz);
  const auto q_x100 =
      std::clamp<int32_t>(ReadLeU16(packed_fqg, 2U), kMinEqQx100, kMaxEqQx100);
  const auto gain_x10 = std::clamp<int32_t>(
      ReadLeI16(packed_fqg, 4U), kMinEqGainTenthsDb, kMaxEqGainTenthsDb);
  band = dsp::SvfBandParams{
      .type = static_cast<dsp::SvfFilterType>(clamped_type),
      .freq_hz = static_cast<float>(freq_hz),
      .q = static_cast<float>(q_x100) * kInvHundredthsQScale,
      .gain_db = static_cast<float>(gain_x10) * kInvTenthsDbScale,
  };
}

inline void EncodeEqBand(const dsp::SvfBandParams &band,
                         std::span<uint8_t> out) noexcept {
  out[1] = 0U;
  EncodeEqBandFields(band, out[0], out.subspan(2U, 6U));
}

inline void DecodeEqBandClamped(std::span<const uint8_t> in,
                                dsp::SvfBandParams &band) noexcept {
  DecodeEqBandFieldsClamped(in[0], in.subspan(2U, 6U), band);
}

inline void EncodeGlobals(const dsp::DspConfig &cfg,
                          std::span<uint8_t> out) noexcept {
  const uint8_t cf = CrossfeedPresetCode(cfg.crossfeed);
  out[0] = (cf <= kMaxCrossfeedPreset) ? cf : 0U;
  out[1] = cfg.soft_clipper.enabled ? 1U : 0U;
  out[2] = cfg.eq.enabled ? 1U : 0U;
  out[3] = 0U;
  WriteLeI16(out, 4U,
             ClampRoundToI16(cfg.eq.preamp_db * kTenthsDbScale,
                             kMinEqPreampTenthsDb, kMaxEqPreampTenthsDb));
}

inline void DecodeGlobalsClamped(std::span<const uint8_t> in,
                                 dsp::DspConfig &cfg) noexcept {
  ApplyCrossfeedCode(in[0], cfg.crossfeed);
  cfg.soft_clipper.enabled = (in[1] != 0U);
  cfg.eq.enabled = (in[2] != 0U);
  const auto preamp_x10 = std::clamp<int32_t>(
      ReadLeI16(in, 4U), kMinEqPreampTenthsDb, kMaxEqPreampTenthsDb);
  cfg.eq.preamp_db = static_cast<float>(preamp_x10) * kInvTenthsDbScale;
}

inline void EncodeDspConfig(const dsp::DspConfig &cfg,
                            std::span<uint8_t> out) noexcept {
  EncodeGlobals(cfg, out.subspan(0U, kGlobalWireBytes));
  out[3] = static_cast<uint8_t>(dsp::kMaxSvfEqBands);
  WriteLeU16(out, 6U, 0U);
  for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
    EncodeEqBand(cfg.eq.bands[i],
                 out.subspan(8U + (i * kEqBandWireBytes), kEqBandWireBytes));
  }
}

inline void DecodeDspConfigClamped(std::span<const uint8_t> in,
                                   dsp::DspConfig &cfg) noexcept {
  DecodeGlobalsClamped(in.subspan(0U, kGlobalWireBytes), cfg);
  for (size_t i = 0U; i < dsp::kMaxSvfEqBands; ++i) {
    DecodeEqBandClamped(
        in.subspan(8U + (i * kEqBandWireBytes), kEqBandWireBytes),
        cfg.eq.bands[i]);
  }
}

} // namespace dsp_codec
} // namespace clak2::svc

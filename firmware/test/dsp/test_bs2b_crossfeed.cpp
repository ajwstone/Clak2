#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/audio_tile.hpp"
#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/fast_math.hpp"

namespace clak2::dsp {
namespace {

constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;

struct RmsPair {
  float l{0.0f};
  float r{0.0f};
};

RmsPair MeasureCrossfeedRms(const Bs2bCoeffs &coeffs, float sample_rate_hz,
                            float freq_hz, float amp_l, float amp_r,
                            bool check_lr_equal = false,
                            float max_lr_diff = 1e-5f) {
  constexpr size_t kBlockFrames = 96U;
  // 0.05 s settle + 0.10 s measurement window gives exact integer cycles for
  // 50 Hz, 100 Hz, 700 Hz, and 8000 Hz at both 48 kHz and 96 kHz.
  const auto settle_frames = static_cast<size_t>(0.05f * sample_rate_hz);
  const auto measure_frames = static_cast<size_t>(0.10f * sample_rate_hz);
  const size_t total_frames = settle_frames + measure_frames;

  Bs2bCrossfeed filter;
  filter.Reset();

  const float phase_step = kTwoPi * freq_hz / sample_rate_hz;
  float sum_sq_l = 0.0f;
  float sum_sq_r = 0.0f;
  std::array<StereoFrame, kBlockFrames> block{};

  size_t idx = 0U;
  while (idx < total_frames) {
    const size_t chunk = std::min(kBlockFrames, total_frames - idx);
    for (size_t j = 0U; j < chunk; ++j) {
      const float s = std::sin(phase_step * static_cast<float>(idx + j));
      block[j] = StereoFrame{.l = amp_l * s, .r = amp_r * s};
    }

    filter.ProcessBlock(std::span<StereoFrame>{block}.first(chunk), coeffs);

    for (size_t j = 0U; j < chunk; ++j) {
      const size_t sample_idx = idx + j;
      if (sample_idx >= settle_frames) {
        const float out_l = block[j].l;
        const float out_r = block[j].r;
        if (check_lr_equal) {
          EXPECT_LE(std::fabs(out_l - out_r), max_lr_diff);
        }
        sum_sq_l += out_l * out_l;
        sum_sq_r += out_r * out_r;
      }
    }
    idx += chunk;
  }

  const float inv_n = 1.0f / static_cast<float>(measure_frames);
  return RmsPair{
      .l = std::sqrt(sum_sq_l * inv_n),
      .r = std::sqrt(sum_sq_r * inv_n),
  };
}

TEST(Bs2bCrossfeedTest, MakeBs2bPresetCanonicalAndFallbackValues) {
  constexpr Bs2bParams bypass = MakeBs2bPreset(CrossfeedPreset::kBypass);
  static_assert(!bypass.enabled);
  static_assert(bypass.fcut_hz == 700.0f);
  static_assert(bypass.feed_db == 4.5f);
  EXPECT_FALSE(bypass.enabled);
  EXPECT_FLOAT_EQ(bypass.fcut_hz, 700.0f);
  EXPECT_FLOAT_EQ(bypass.feed_db, 4.5f);

  constexpr Bs2bParams def = MakeBs2bPreset(CrossfeedPreset::kDefault);
  static_assert(def.enabled);
  static_assert(def.fcut_hz == 700.0f);
  static_assert(def.feed_db == 4.5f);
  EXPECT_TRUE(def.enabled);
  EXPECT_FLOAT_EQ(def.fcut_hz, 700.0f);
  EXPECT_FLOAT_EQ(def.feed_db, 4.5f);

  constexpr Bs2bParams cmoy = MakeBs2bPreset(CrossfeedPreset::kCMoy);
  static_assert(cmoy.enabled);
  static_assert(cmoy.fcut_hz == 700.0f);
  static_assert(cmoy.feed_db == 6.0f);
  EXPECT_TRUE(cmoy.enabled);
  EXPECT_FLOAT_EQ(cmoy.fcut_hz, 700.0f);
  EXPECT_FLOAT_EQ(cmoy.feed_db, 6.0f);

  constexpr Bs2bParams jmeier = MakeBs2bPreset(CrossfeedPreset::kJMeier);
  static_assert(jmeier.enabled);
  static_assert(jmeier.fcut_hz == 650.0f);
  static_assert(jmeier.feed_db == 9.5f);
  EXPECT_TRUE(jmeier.enabled);
  EXPECT_FLOAT_EQ(jmeier.fcut_hz, 650.0f);
  EXPECT_FLOAT_EQ(jmeier.feed_db, 9.5f);

  constexpr Bs2bParams fallback =
      MakeBs2bPreset(static_cast<CrossfeedPreset>(255U));
  static_assert(!fallback.enabled);
  static_assert(fallback.fcut_hz == 700.0f);
  static_assert(fallback.feed_db == 4.5f);
  EXPECT_EQ(fallback, bypass);
}

TEST(Bs2bCrossfeedTest, ComputeBs2bCoeffsEdgeCasesAndClamping) {
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  // Disabled bypass produces disabled zeroed coefficients.
  const Bs2bCoeffs disabled = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = false, .fcut_hz = 700.0f, .feed_db = 4.5f},
      48000.0f);
  EXPECT_FALSE(disabled.enabled);
  EXPECT_FLOAT_EQ(disabled.a0, 0.0f);
  EXPECT_FLOAT_EQ(disabled.b1, 0.0f);

  // Invalid sample rates disable the filter cleanly.
  for (const float bad_fs : {0.0f, -48000.0f, qnan, pos_inf, neg_inf}) {
    const Bs2bCoeffs c = ComputeBs2bCoeffs(
        Bs2bParams{.enabled = true, .fcut_hz = 700.0f, .feed_db = 4.5f},
        bad_fs);
    EXPECT_FALSE(c.enabled);
    EXPECT_FLOAT_EQ(c.a0, 0.0f);
    EXPECT_FLOAT_EQ(c.b1, 0.0f);
  }

  // Cutoff clamping to [300 Hz, 2000 Hz].
  const Bs2bCoeffs fcut_min = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 300.0f, .feed_db = 4.5f},
      48000.0f);
  const Bs2bCoeffs fcut_low = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 50.0f, .feed_db = 4.5f}, 48000.0f);
  EXPECT_TRUE(fcut_low.enabled);
  EXPECT_FLOAT_EQ(fcut_low.a0, fcut_min.a0);
  EXPECT_FLOAT_EQ(fcut_low.b1, fcut_min.b1);

  const Bs2bCoeffs fcut_max = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 2000.0f, .feed_db = 4.5f},
      48000.0f);
  const Bs2bCoeffs fcut_high = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 10000.0f, .feed_db = 4.5f},
      48000.0f);
  EXPECT_TRUE(fcut_high.enabled);
  EXPECT_FLOAT_EQ(fcut_high.a0, fcut_max.a0);
  EXPECT_FLOAT_EQ(fcut_high.b1, fcut_max.b1);

  // Feed clamping to [1 dB, 15 dB].
  const Bs2bCoeffs feed_min = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 700.0f, .feed_db = 1.0f},
      48000.0f);
  const Bs2bCoeffs feed_low = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 700.0f, .feed_db = -3.0f},
      48000.0f);
  EXPECT_TRUE(feed_low.enabled);
  EXPECT_FLOAT_EQ(feed_low.a0, feed_min.a0);
  EXPECT_FLOAT_EQ(feed_low.b1, feed_min.b1);

  const Bs2bCoeffs feed_max = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 700.0f, .feed_db = 15.0f},
      48000.0f);
  const Bs2bCoeffs feed_high = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 700.0f, .feed_db = 40.0f},
      48000.0f);
  EXPECT_TRUE(feed_high.enabled);
  EXPECT_FLOAT_EQ(feed_high.a0, feed_max.a0);
  EXPECT_FLOAT_EQ(feed_high.b1, feed_max.b1);

  // Non-finite parameter fallback to (700 Hz, 4.5 dB).
  const Bs2bCoeffs nominal = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = 700.0f, .feed_db = 4.5f},
      48000.0f);
  const Bs2bCoeffs nan_params = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = qnan, .feed_db = qnan}, 48000.0f);
  EXPECT_TRUE(nan_params.enabled);
  EXPECT_FLOAT_EQ(nan_params.a0, nominal.a0);
  EXPECT_FLOAT_EQ(nan_params.b1, nominal.b1);

  const Bs2bCoeffs inf_params = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .fcut_hz = pos_inf, .feed_db = neg_inf},
      48000.0f);
  EXPECT_TRUE(inf_params.enabled);
  EXPECT_FLOAT_EQ(inf_params.a0, nominal.a0);
  EXPECT_FLOAT_EQ(inf_params.b1, nominal.b1);
}

TEST(Bs2bCrossfeedTest, BypassLeavesTileBitExactUntouched) {
  StereoAudioTile<32> tile;
  auto frames = tile.AllFrames();
  for (size_t i = 0U; i < frames.size(); ++i) {
    const float v = (static_cast<float>(i) - 16.0f) * 0.0625f;
    frames[i] = StereoFrame{.l = v, .r = -v * 0.5f};
  }
  frames[0] = StereoFrame{.l = -0.0f, .r = 0.0f};
  frames[1] = StereoFrame{.l = std::numeric_limits<float>::quiet_NaN(),
                          .r = std::numeric_limits<float>::infinity()};

  std::array<uint32_t, 32> before_l{};
  std::array<uint32_t, 32> before_r{};
  for (size_t i = 0U; i < frames.size(); ++i) {
    before_l[i] = std::bit_cast<uint32_t>(frames[i].l);
    before_r[i] = std::bit_cast<uint32_t>(frames[i].r);
  }

  Bs2bCrossfeed filter;
  filter.Reset();
  const Bs2bCoeffs bypass_coeffs =
      ComputeBs2bCoeffs(MakeBs2bPreset(CrossfeedPreset::kBypass), 48000.0f);
  filter.ProcessBlock(frames, bypass_coeffs);

  for (size_t i = 0U; i < frames.size(); ++i) {
    EXPECT_EQ(std::bit_cast<uint32_t>(frames[i].l), before_l[i]);
    EXPECT_EQ(std::bit_cast<uint32_t>(frames[i].r), before_r[i]);
  }
}

TEST(Bs2bCrossfeedTest, MonoUnityAcrossSpectrumAt48kAnd96k) {
  constexpr float kAmp = 0.5f;
  const float expected_rms = kAmp / std::numbers::sqrt2_v<float>;

  for (const float fs : {48000.0f, 96000.0f}) {
    const Bs2bCoeffs coeffs =
        ComputeBs2bCoeffs(MakeBs2bPreset(CrossfeedPreset::kDefault), fs);
    for (const float freq : {50.0f, 700.0f, 8000.0f}) {
      const RmsPair rms =
          MeasureCrossfeedRms(coeffs, fs, freq, kAmp, kAmp, true, 1e-5f);
      const float gain_l_db = 20.0f * std::log10(rms.l / expected_rms);
      const float gain_r_db = 20.0f * std::log10(rms.r / expected_rms);
      EXPECT_LE(std::fabs(gain_l_db), 0.01f);
      EXPECT_LE(std::fabs(gain_r_db), 0.01f);
    }
  }
}

TEST(Bs2bCrossfeedTest, LowFreqSeparationAndHighFreqRolloff) {
  struct PresetSpec {
    CrossfeedPreset preset;
    float expected_sep_db;
  };

  constexpr std::array<PresetSpec, 3> kSpecs{{
      {CrossfeedPreset::kDefault, 4.5f},
      {CrossfeedPreset::kCMoy, 6.0f},
      {CrossfeedPreset::kJMeier, 9.5f},
  }};

  for (const float fs : {48000.0f, 96000.0f}) {
    for (const PresetSpec &spec : kSpecs) {
      const Bs2bCoeffs coeffs =
          ComputeBs2bCoeffs(MakeBs2bPreset(spec.preset), fs);

      const RmsPair rms_50 = MeasureCrossfeedRms(coeffs, fs, 50.0f, 0.5f, 0.0f);
      const float sep_50_db = 20.0f * std::log10(rms_50.l / rms_50.r);
      EXPECT_LE(std::fabs(sep_50_db - spec.expected_sep_db), 0.15f);

      const RmsPair rms_8k =
          MeasureCrossfeedRms(coeffs, fs, 8000.0f, 0.5f, 0.0f);
      const float hf_rolloff_db = 20.0f * std::log10(rms_50.r / rms_8k.r);
      EXPECT_GT(hf_rolloff_db, 18.0f);
    }
  }
}

TEST(Bs2bCrossfeedTest, SampleRateParity48kVs96k) {
  for (const CrossfeedPreset preset :
       {CrossfeedPreset::kDefault, CrossfeedPreset::kCMoy,
        CrossfeedPreset::kJMeier}) {
    const Bs2bParams params = MakeBs2bPreset(preset);
    const Bs2bCoeffs coeffs_48k = ComputeBs2bCoeffs(params, 48000.0f);
    const Bs2bCoeffs coeffs_96k = ComputeBs2bCoeffs(params, 96000.0f);

    for (const float freq : {100.0f, 700.0f}) {
      const RmsPair rms_48k =
          MeasureCrossfeedRms(coeffs_48k, 48000.0f, freq, 0.5f, 0.0f);
      const RmsPair rms_96k =
          MeasureCrossfeedRms(coeffs_96k, 96000.0f, freq, 0.5f, 0.0f);

      const float ratio_48k_db = 20.0f * std::log10(rms_48k.r / rms_48k.l);
      const float ratio_96k_db = 20.0f * std::log10(rms_96k.r / rms_96k.l);
      EXPECT_LT(std::fabs(ratio_48k_db - ratio_96k_db), 0.15f);
    }
  }
}

TEST(Bs2bCrossfeedTest, ResetClearsStateAndNonFiniteInputsDoNotPoison) {
  const Bs2bCoeffs coeffs =
      ComputeBs2bCoeffs(MakeBs2bPreset(CrossfeedPreset::kDefault), 48000.0f);

  Bs2bCrossfeed filter;
  filter.Reset();

  // Build up filter state with L-only input.
  std::array<StereoFrame, 16> prime{};
  prime.fill(StereoFrame{.l = 0.5f, .r = 0.0f});
  filter.ProcessBlock(prime, coeffs);

  // Before Reset(), zero input yields non-zero decay tail.
  std::array<StereoFrame, 1> tail{StereoFrame{.l = 0.0f, .r = 0.0f}};
  filter.ProcessBlock(tail, coeffs);
  EXPECT_NE(tail[0].l, 0.0f);
  EXPECT_NE(tail[0].r, 0.0f);

  // After Reset(), zero input yields exact zero and matches a fresh filter.
  filter.Reset();
  std::array<StereoFrame, 2> after_reset{
      StereoFrame{.l = 0.0f, .r = 0.0f},
      StereoFrame{.l = 0.5f, .r = 0.0f},
  };
  filter.ProcessBlock(after_reset, coeffs);
  EXPECT_FLOAT_EQ(after_reset[0].l, 0.0f);
  EXPECT_FLOAT_EQ(after_reset[0].r, 0.0f);

  Bs2bCrossfeed fresh;
  fresh.Reset();
  std::array<StereoFrame, 2> fresh_out{
      StereoFrame{.l = 0.0f, .r = 0.0f},
      StereoFrame{.l = 0.5f, .r = 0.0f},
  };
  fresh.ProcessBlock(fresh_out, coeffs);
  EXPECT_FLOAT_EQ(after_reset[1].l, fresh_out[1].l);
  EXPECT_FLOAT_EQ(after_reset[1].r, fresh_out[1].r);

  // Non-finite inputs sanitize to finite without poisoning subsequent samples.
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  filter.Reset();
  std::array<StereoFrame, 4> dirty{
      StereoFrame{.l = qnan, .r = 0.25f},
      StereoFrame{.l = -0.25f, .r = pos_inf},
      StereoFrame{.l = neg_inf, .r = qnan},
      StereoFrame{.l = 0.4f, .r = -0.1f},
  };
  filter.ProcessBlock(dirty, coeffs);
  for (const StereoFrame &frame : dirty) {
    EXPECT_TRUE(fast_math::is_finite(frame.l));
    EXPECT_TRUE(fast_math::is_finite(frame.r));
  }

  // Subsequent finite block remains finite and well-behaved.
  std::array<StereoFrame, 4> follow_up{};
  follow_up.fill(StereoFrame{.l = 0.25f, .r = 0.25f});
  filter.ProcessBlock(follow_up, coeffs);
  for (const StereoFrame &frame : follow_up) {
    EXPECT_TRUE(fast_math::is_finite(frame.l));
    EXPECT_TRUE(fast_math::is_finite(frame.r));
  }
}

TEST(Bs2bCrossfeedTest, SpeakerItdPresetCoeffsAndClamping) {
  constexpr Bs2bParams itd = MakeBs2bPreset(CrossfeedPreset::kSpeakerItd);
  static_assert(itd.enabled);
  static_assert(itd.fcut_hz == 800.0f);
  static_assert(itd.feed_db == 4.5f);
  static_assert(itd.itd_us == 260.0f);

  const Bs2bCoeffs c48 = ComputeBs2bCoeffs(itd, 48000.0f);
  const Bs2bCoeffs c96 = ComputeBs2bCoeffs(itd, 96000.0f);
  EXPECT_TRUE(c48.enabled);
  EXPECT_EQ(c48.delay_samples, 12U);
  EXPECT_TRUE(c96.enabled);
  EXPECT_EQ(c96.delay_samples, 25U);

  // Excessive ITD clamps to kBs2bMaxDelaySamples (31); negative/NaN -> 0.
  const Bs2bCoeffs c_hi = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .itd_us = 1000.0f}, 96000.0f);
  EXPECT_EQ(c_hi.delay_samples, kBs2bMaxDelaySamples);

  const Bs2bCoeffs c_neg = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true, .itd_us = -50.0f}, 48000.0f);
  EXPECT_EQ(c_neg.delay_samples, 0U);

  const Bs2bCoeffs c_nan = ComputeBs2bCoeffs(
      Bs2bParams{.enabled = true,
                 .itd_us = std::numeric_limits<float>::quiet_NaN()},
      48000.0f);
  EXPECT_EQ(c_nan.delay_samples, 0U);
}

TEST(Bs2bCrossfeedTest, SpeakerItdExactMonoUnityImpulseDelayAndRolloff) {
  const Bs2bParams itd = MakeBs2bPreset(CrossfeedPreset::kSpeakerItd);

  // 1. Exact mono unity across 50 Hz, 800 Hz, 2000 Hz, 8000 Hz at 48k/96k.
  constexpr float kAmp = 0.5f;
  const float expected_rms = kAmp / std::numbers::sqrt2_v<float>;
  for (const float fs : {48000.0f, 96000.0f}) {
    const Bs2bCoeffs coeffs = ComputeBs2bCoeffs(itd, fs);
    for (const float freq : {50.0f, 800.0f, 2000.0f, 8000.0f}) {
      const RmsPair rms =
          MeasureCrossfeedRms(coeffs, fs, freq, kAmp, kAmp, true, 1e-6f);
      EXPECT_NEAR(rms.l, expected_rms, 1e-4f);
      EXPECT_NEAR(rms.r, expected_rms, 1e-4f);
    }
  }

  // 2. Unit impulse on L arrives at R after exactly delay_samples (zero
  // before).
  for (const float fs : {48000.0f, 96000.0f}) {
    const Bs2bCoeffs coeffs = ComputeBs2bCoeffs(itd, fs);
    const auto d = static_cast<size_t>(coeffs.delay_samples);
    std::array<StereoFrame, 64> impulse{};
    impulse[0] = StereoFrame{.l = 1.0f, .r = 0.0f};

    Bs2bCrossfeed filter;
    filter.Reset();
    filter.ProcessBlockFinite(impulse, coeffs);

    EXPECT_FLOAT_EQ(impulse[0].l, 1.0f);
    for (size_t n = 0U; n < d; ++n) {
      EXPECT_FLOAT_EQ(impulse[n].r, 0.0f);
    }
    EXPECT_GT(impulse[d].r, 0.0f);
    EXPECT_FLOAT_EQ(impulse[d].l, -impulse[d].r);
  }

  // 3. Low-freq bleed near -5.3 dB, steep 2nd-order HF rolloff (< -35 dB @
  // 8 kHz), and 48k/96k parity (< 0.15 dB).
  const Bs2bCoeffs c48 = ComputeBs2bCoeffs(itd, 48000.0f);
  const Bs2bCoeffs c96 = ComputeBs2bCoeffs(itd, 96000.0f);
  const RmsPair r48_100 =
      MeasureCrossfeedRms(c48, 48000.0f, 100.0f, 0.5f, 0.0f);
  const RmsPair r96_100 =
      MeasureCrossfeedRms(c96, 96000.0f, 100.0f, 0.5f, 0.0f);
  const RmsPair r96_8k =
      MeasureCrossfeedRms(c96, 96000.0f, 8000.0f, 0.5f, 0.0f);

  const float bleed_48_100 = 20.0f * std::log10(r48_100.r / r48_100.l);
  const float bleed_96_100 = 20.0f * std::log10(r96_100.r / r96_100.l);
  const float bleed_96_8k = 20.0f * std::log10(r96_8k.r / r96_8k.l);

  EXPECT_NEAR(bleed_48_100, -5.3f, 0.3f);
  EXPECT_NEAR(bleed_96_100, -5.3f, 0.3f);
  EXPECT_LT(bleed_96_8k, -35.0f);
  EXPECT_LT(std::fabs(bleed_48_100 - bleed_96_100), 0.15f);

  // 4. Reset clears delay buffer and NaN/Inf inputs never poison ITD mode.
  Bs2bCrossfeed filter;
  filter.Reset();
  std::array<StereoFrame, 4> dirty{
      StereoFrame{.l = std::numeric_limits<float>::quiet_NaN(), .r = 0.0f},
      StereoFrame{.l = 0.0f, .r = std::numeric_limits<float>::infinity()},
      StereoFrame{.l = 0.25f, .r = -0.25f},
      StereoFrame{.l = -0.25f, .r = 0.25f},
  };
  filter.ProcessBlock(dirty, c96);
  for (const StereoFrame &frame : dirty) {
    EXPECT_TRUE(fast_math::is_finite(frame.l));
    EXPECT_TRUE(fast_math::is_finite(frame.r));
  }
  filter.Reset();
  std::array<StereoFrame, 4> zeros{};
  filter.ProcessBlockFinite(zeros, c96);
  for (const StereoFrame &frame : zeros) {
    EXPECT_FLOAT_EQ(frame.l, 0.0f);
    EXPECT_FLOAT_EQ(frame.r, 0.0f);
  }
}

} // namespace
} // namespace clak2::dsp

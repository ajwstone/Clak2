#include <gtest/gtest.h>

#include <algorithm>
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
#include "clak2/dsp/fast_math.hpp"
#include "clak2/dsp/svf_eq.hpp"

namespace clak2::dsp {
namespace {

constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;

void ExpectBandCoeffsFloatEq(const SvfBandCoeffs &actual,
                             const SvfBandCoeffs &expected) {
  EXPECT_EQ(actual.active, expected.active);
  EXPECT_FLOAT_EQ(actual.a1, expected.a1);
  EXPECT_FLOAT_EQ(actual.a2, expected.a2);
  EXPECT_FLOAT_EQ(actual.a3, expected.a3);
  EXPECT_FLOAT_EQ(actual.m0, expected.m0);
  EXPECT_FLOAT_EQ(actual.m1, expected.m1);
  EXPECT_FLOAT_EQ(actual.m2, expected.m2);
}

[[nodiscard]] float AnalyticalSvfBandGainDb(const SvfBandParams &p,
                                            float sample_rate_hz,
                                            float freq_hz) {
  const float g0 =
      std::tanf(std::numbers::pi_v<float> * p.freq_hz / sample_rate_hz);
  const float a = std::powf(10.0f, p.gain_db * 0.025f);

  float g = g0;
  float k = 1.0f / p.q;
  float m0 = 1.0f;
  float m1 = 0.0f;
  float m2 = 0.0f;

  switch (p.type) {
  case SvfFilterType::kLowPass:
    m0 = 0.0f;
    m1 = 0.0f;
    m2 = 1.0f;
    break;
  case SvfFilterType::kHighPass:
    m0 = 1.0f;
    m1 = -k;
    m2 = -1.0f;
    break;
  case SvfFilterType::kBell:
    k = 1.0f / (p.q * a);
    m0 = 1.0f;
    m1 = k * ((a * a) - 1.0f);
    m2 = 0.0f;
    break;
  case SvfFilterType::kLowShelf: {
    const float sqrt_a = std::sqrtf(a);
    g = g0 / sqrt_a;
    m0 = 1.0f;
    m1 = k * (a - 1.0f);
    m2 = (a * a) - 1.0f;
    break;
  }
  case SvfFilterType::kHighShelf: {
    const float sqrt_a = std::sqrtf(a);
    g = g0 * sqrt_a;
    m0 = a * a;
    m1 = k * (1.0f - a) * a;
    m2 = 1.0f - (a * a);
    break;
  }
  case SvfFilterType::kBypass:
    return 0.0f;
  }

  const float w =
      std::tanf(std::numbers::pi_v<float> * freq_hz / sample_rate_hz) / g;
  const float w2 = w * w;
  const float num_re = (m0 + m2) - (m0 * w2);
  const float num_im = ((m0 * k) + m1) * w;
  const float den_re = 1.0f - w2;
  const float den_im = k * w;
  const float mag_sq = ((num_re * num_re) + (num_im * num_im)) /
                       ((den_re * den_re) + (den_im * den_im));
  return 10.0f * std::log10f(mag_sq);
}

struct RmsGainDbPair {
  float l_db{0.0f};
  float r_db{0.0f};
};

RmsGainDbPair MeasureEqGainDb(const SvfEq<>::Coeffs &coeffs,
                              float sample_rate_hz, float freq_hz,
                              float amp_l = 0.25f, float amp_r = -0.125f) {
  constexpr size_t kBlockFrames = 96U;
  // 0.10 s settle + 0.10 s measurement window gives exact integer cycles for
  // 50, 100, 150, 250, 1000, 4000, 6000, 8000, and 16000 Hz at 48k/96k.
  const auto settle_frames = static_cast<size_t>(0.10f * sample_rate_hz);
  const auto measure_frames = static_cast<size_t>(0.10f * sample_rate_hz);
  const size_t total_frames = settle_frames + measure_frames;

  SvfEq<> eq;
  eq.Reset();

  const float phase_step = kTwoPi * freq_hz / sample_rate_hz;
  float sum_sq_l = 0.0f;
  float sum_sq_r = 0.0f;
  bool all_finite = true;
  std::array<StereoFrame, kBlockFrames> block{};

  size_t idx = 0U;
  while (idx < total_frames) {
    const size_t chunk = std::min(kBlockFrames, total_frames - idx);
    for (size_t j = 0U; j < chunk; ++j) {
      const float s = std::sinf(phase_step * static_cast<float>(idx + j));
      block[j] = StereoFrame{.l = amp_l * s, .r = amp_r * s};
    }

    eq.ProcessBlockFinite(std::span<StereoFrame>{block}.first(chunk), coeffs);

    for (size_t j = 0U; j < chunk; ++j) {
      const float out_l = block[j].l;
      const float out_r = block[j].r;
      all_finite = all_finite && fast_math::is_finite(out_l) &&
                   fast_math::is_finite(out_r);
      if (idx + j >= settle_frames) {
        sum_sq_l += out_l * out_l;
        sum_sq_r += out_r * out_r;
      }
    }
    idx += chunk;
  }

  EXPECT_TRUE(all_finite);
  const float inv_n = 1.0f / static_cast<float>(measure_frames);
  const float rms_l = std::sqrtf(sum_sq_l * inv_n);
  const float rms_r = std::sqrtf(sum_sq_r * inv_n);
  const float expected_rms_l = std::fabsf(amp_l) / std::numbers::sqrt2_v<float>;
  const float expected_rms_r = std::fabsf(amp_r) / std::numbers::sqrt2_v<float>;

  return RmsGainDbPair{
      .l_db = 20.0f * std::log10f(rms_l / expected_rms_l),
      .r_db = 20.0f * std::log10f(rms_r / expected_rms_r),
  };
}

TEST(SvfEqTest, ComputeSvfBandCoeffsBypassAndInvalidSampleRates) {
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  const SvfBandCoeffs bypass =
      ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBypass,
                                         .freq_hz = 1000.0f,
                                         .q = 1.41f,
                                         .gain_db = 6.0f},
                           48000.0f);
  EXPECT_FALSE(bypass.active);
  ExpectBandCoeffsFloatEq(bypass, SvfBandCoeffs{});

  for (const SvfFilterType type :
       {SvfFilterType::kBell, SvfFilterType::kLowShelf,
        SvfFilterType::kHighShelf, SvfFilterType::kLowPass,
        SvfFilterType::kHighPass}) {
    for (const float bad_fs :
         {0.0f, -1.0f, -48000.0f, qnan, pos_inf, neg_inf}) {
      const SvfBandCoeffs c = ComputeSvfBandCoeffs(
          SvfBandParams{
              .type = type, .freq_hz = 1000.0f, .q = 0.707f, .gain_db = 6.0f},
          bad_fs);
      EXPECT_FALSE(c.active);
      ExpectBandCoeffsFloatEq(c, SvfBandCoeffs{});
    }
  }
}

TEST(SvfEqTest, ComputeSvfBandCoeffsZeroGainAutoSkipAndFilterActivity) {
  for (const SvfFilterType gain_type :
       {SvfFilterType::kBell, SvfFilterType::kLowShelf,
        SvfFilterType::kHighShelf}) {
    for (const float zero_gain : {0.0f, -0.0f, 0.0005f, -0.0005f}) {
      const SvfBandCoeffs skipped =
          ComputeSvfBandCoeffs(SvfBandParams{.type = gain_type,
                                             .freq_hz = 1000.0f,
                                             .q = 1.0f,
                                             .gain_db = zero_gain},
                               48000.0f);
      EXPECT_FALSE(skipped.active);
      ExpectBandCoeffsFloatEq(skipped, SvfBandCoeffs{});
    }

    const SvfBandCoeffs active_pos =
        ComputeSvfBandCoeffs(SvfBandParams{.type = gain_type,
                                           .freq_hz = 1000.0f,
                                           .q = 1.0f,
                                           .gain_db = 0.002f},
                             48000.0f);
    EXPECT_TRUE(active_pos.active);

    const SvfBandCoeffs active_neg =
        ComputeSvfBandCoeffs(SvfBandParams{.type = gain_type,
                                           .freq_hz = 1000.0f,
                                           .q = 1.0f,
                                           .gain_db = -0.002f},
                             48000.0f);
    EXPECT_TRUE(active_neg.active);
  }

  for (const SvfFilterType pass_type :
       {SvfFilterType::kLowPass, SvfFilterType::kHighPass}) {
    const SvfBandCoeffs c =
        ComputeSvfBandCoeffs(SvfBandParams{.type = pass_type,
                                           .freq_hz = 1000.0f,
                                           .q = 0.70710678f,
                                           .gain_db = 0.0f},
                             48000.0f);
    EXPECT_TRUE(c.active);
  }
}

TEST(SvfEqTest, ComputeSvfBandCoeffsClampingAndNonFiniteFallbacks) {
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  // Frequency clamping to [10.0f, 0.45f * fs] at 48 kHz and 96 kHz.
  for (const float fs : {48000.0f, 96000.0f}) {
    const SvfBandCoeffs f_min =
        ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = 10.0f,
                                           .q = 1.0f,
                                           .gain_db = 6.0f},
                             fs);
    for (const float low_f : {1.0f, 0.0f, -200.0f}) {
      const SvfBandCoeffs f_clamped =
          ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                             .freq_hz = low_f,
                                             .q = 1.0f,
                                             .gain_db = 6.0f},
                               fs);
      ExpectBandCoeffsFloatEq(f_clamped, f_min);
    }

    const float max_freq = 0.45f * fs;
    const SvfBandCoeffs f_max =
        ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = max_freq,
                                           .q = 1.0f,
                                           .gain_db = 6.0f},
                             fs);
    const SvfBandCoeffs f_over =
        ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = fs,
                                           .q = 1.0f,
                                           .gain_db = 6.0f},
                             fs);
    ExpectBandCoeffsFloatEq(f_over, f_max);
  }

  // Q clamping to [0.1f, 20.0f].
  const SvfBandCoeffs q_min =
      ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                         .freq_hz = 1000.0f,
                                         .q = 0.1f,
                                         .gain_db = 6.0f},
                           48000.0f);
  for (const float low_q : {0.01f, 0.0f, -2.0f}) {
    const SvfBandCoeffs q_clamped =
        ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = 1000.0f,
                                           .q = low_q,
                                           .gain_db = 6.0f},
                             48000.0f);
    ExpectBandCoeffsFloatEq(q_clamped, q_min);
  }

  const SvfBandCoeffs q_max =
      ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                         .freq_hz = 1000.0f,
                                         .q = 20.0f,
                                         .gain_db = 6.0f},
                           48000.0f);
  const SvfBandCoeffs q_over =
      ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                         .freq_hz = 1000.0f,
                                         .q = 100.0f,
                                         .gain_db = 6.0f},
                           48000.0f);
  ExpectBandCoeffsFloatEq(q_over, q_max);

  // gain_db clamping to [-24.0f, +24.0f].
  for (const SvfFilterType type :
       {SvfFilterType::kBell, SvfFilterType::kLowShelf,
        SvfFilterType::kHighShelf}) {
    const SvfBandCoeffs g_min = ComputeSvfBandCoeffs(
        SvfBandParams{
            .type = type, .freq_hz = 1000.0f, .q = 1.0f, .gain_db = -24.0f},
        48000.0f);
    const SvfBandCoeffs g_under = ComputeSvfBandCoeffs(
        SvfBandParams{
            .type = type, .freq_hz = 1000.0f, .q = 1.0f, .gain_db = -48.0f},
        48000.0f);
    ExpectBandCoeffsFloatEq(g_under, g_min);

    const SvfBandCoeffs g_max = ComputeSvfBandCoeffs(
        SvfBandParams{
            .type = type, .freq_hz = 1000.0f, .q = 1.0f, .gain_db = 24.0f},
        48000.0f);
    const SvfBandCoeffs g_over = ComputeSvfBandCoeffs(
        SvfBandParams{
            .type = type, .freq_hz = 1000.0f, .q = 1.0f, .gain_db = 48.0f},
        48000.0f);
    ExpectBandCoeffsFloatEq(g_over, g_max);
  }

  // NaN / +/-Inf fallbacks: freq_hz -> 1000.0f, q -> 0.70710678f, gain_db ->
  // 0.0f.
  const SvfBandCoeffs lp_nominal =
      ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kLowPass,
                                         .freq_hz = 1000.0f,
                                         .q = 0.70710678f,
                                         .gain_db = 0.0f},
                           48000.0f);
  for (const float bad : {qnan, pos_inf, neg_inf}) {
    const SvfBandCoeffs lp_bad =
        ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kLowPass,
                                           .freq_hz = bad,
                                           .q = bad,
                                           .gain_db = bad},
                             48000.0f);
    ExpectBandCoeffsFloatEq(lp_bad, lp_nominal);
  }

  const SvfBandCoeffs bell_nominal =
      ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                         .freq_hz = 1000.0f,
                                         .q = 0.70710678f,
                                         .gain_db = 6.0f},
                           48000.0f);
  const SvfBandCoeffs bell_bad_fq =
      ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                         .freq_hz = qnan,
                                         .q = pos_inf,
                                         .gain_db = 6.0f},
                           48000.0f);
  ExpectBandCoeffsFloatEq(bell_bad_fq, bell_nominal);

  // Non-finite gain_db falls back to 0.0f, triggering auto-skip on gain types.
  for (const float bad_gain : {qnan, pos_inf, neg_inf}) {
    const SvfBandCoeffs bell_bad_gain =
        ComputeSvfBandCoeffs(SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = 1000.0f,
                                           .q = 1.0f,
                                           .gain_db = bad_gain},
                             48000.0f);
    EXPECT_FALSE(bell_bad_gain.active);
    ExpectBandCoeffsFloatEq(bell_bad_gain, SvfBandCoeffs{});
  }
}

TEST(SvfEqTest, ComputeCoeffsEdgeCasesPreampAndZeroCycleSkip) {
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  // Disabled EQ ignores preamp and active bands.
  SvfEq<10>::Params disabled_params{
      .enabled = false,
      .preamp_db = -6.0f,
      .bands = {},
  };
  disabled_params.bands[0] = SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = 1000.0f,
                                           .q = 1.41f,
                                           .gain_db = 6.0f};
  const SvfEq<10>::Coeffs disabled =
      SvfEq<10>::ComputeCoeffs(disabled_params, 48000.0f);
  EXPECT_FALSE(disabled.enabled);
  EXPECT_FALSE(disabled.apply_preamp);
  EXPECT_EQ(disabled.active_band_count, 0U);

  // Invalid sample rates disable the EQ.
  SvfEq<10>::Params active_params = disabled_params;
  active_params.enabled = true;
  for (const float bad_fs : {0.0f, -48000.0f, qnan, pos_inf, neg_inf}) {
    const SvfEq<10>::Coeffs bad =
        SvfEq<10>::ComputeCoeffs(active_params, bad_fs);
    EXPECT_FALSE(bad.enabled);
    EXPECT_FALSE(bad.apply_preamp);
    EXPECT_EQ(bad.active_band_count, 0U);
  }

  // Enabled EQ with 0 dB preamp and only bypass / 0-dB gain bands auto-skips.
  SvfEq<10>::Params noop_params{
      .enabled = true,
      .preamp_db = 0.0f,
      .bands = {},
  };
  noop_params.bands[0] = SvfBandParams{.type = SvfFilterType::kBypass};
  noop_params.bands[1] = SvfBandParams{.type = SvfFilterType::kBell,
                                       .freq_hz = 1000.0f,
                                       .q = 1.0f,
                                       .gain_db = 0.0f};
  noop_params.bands[2] = SvfBandParams{.type = SvfFilterType::kLowShelf,
                                       .freq_hz = 120.0f,
                                       .q = 0.707f,
                                       .gain_db = 0.0f};
  noop_params.bands[3] = SvfBandParams{.type = SvfFilterType::kHighShelf,
                                       .freq_hz = 6000.0f,
                                       .q = 0.707f,
                                       .gain_db = -0.0f};
  const SvfEq<10>::Coeffs noop =
      SvfEq<10>::ComputeCoeffs(noop_params, 48000.0f);
  EXPECT_FALSE(noop.enabled);
  EXPECT_FALSE(noop.apply_preamp);
  EXPECT_FLOAT_EQ(noop.preamp_gain, 1.0f);
  EXPECT_EQ(noop.active_band_count, 0U);

  // Enabled EQ with only preamp_db == -6.0f stays enabled with 0 active bands.
  SvfEq<10>::Params preamp_only = noop_params;
  preamp_only.preamp_db = -6.0f;
  const SvfEq<10>::Coeffs preamp_coeffs =
      SvfEq<10>::ComputeCoeffs(preamp_only, 48000.0f);
  EXPECT_TRUE(preamp_coeffs.enabled);
  EXPECT_TRUE(preamp_coeffs.apply_preamp);
  EXPECT_EQ(preamp_coeffs.active_band_count, 0U);
  EXPECT_FLOAT_EQ(preamp_coeffs.preamp_gain, std::powf(10.0f, -6.0f * 0.05f));

  // Preamp clamping to [-24.0f, +6.0f] and non-finite fallback to 0.0f.
  SvfEq<10>::Params preamp_low = noop_params;
  preamp_low.preamp_db = -40.0f;
  const SvfEq<10>::Coeffs c_low =
      SvfEq<10>::ComputeCoeffs(preamp_low, 48000.0f);
  EXPECT_TRUE(c_low.enabled);
  EXPECT_TRUE(c_low.apply_preamp);
  EXPECT_FLOAT_EQ(c_low.preamp_gain, std::powf(10.0f, -24.0f * 0.05f));

  SvfEq<10>::Params preamp_high = noop_params;
  preamp_high.preamp_db = 18.0f;
  const SvfEq<10>::Coeffs c_high =
      SvfEq<10>::ComputeCoeffs(preamp_high, 48000.0f);
  EXPECT_TRUE(c_high.enabled);
  EXPECT_TRUE(c_high.apply_preamp);
  EXPECT_FLOAT_EQ(c_high.preamp_gain, std::powf(10.0f, 6.0f * 0.05f));

  for (const float bad_preamp : {qnan, pos_inf, neg_inf}) {
    SvfEq<10>::Params preamp_bad = noop_params;
    preamp_bad.preamp_db = bad_preamp;
    const SvfEq<10>::Coeffs c_bad =
        SvfEq<10>::ComputeCoeffs(preamp_bad, 48000.0f);
    EXPECT_FALSE(c_bad.enabled);
    EXPECT_FALSE(c_bad.apply_preamp);
    EXPECT_FLOAT_EQ(c_bad.preamp_gain, 1.0f);
  }
}

TEST(SvfEqTest, DisabledBypassLeavesTileBitExactUntouched) {
  StereoAudioTile<32> tile;
  auto frames = tile.AllFrames();
  for (size_t i = 0U; i < frames.size(); ++i) {
    const float v = (static_cast<float>(i) - 16.0f) * 0.0625f;
    frames[i] = StereoFrame{.l = v, .r = -v * 0.5f};
  }
  frames[0] = StereoFrame{.l = -0.0f, .r = 0.0f};
  frames[1] = StereoFrame{.l = std::numeric_limits<float>::quiet_NaN(),
                          .r = std::numeric_limits<float>::infinity()};
  frames[2] =
      StereoFrame{.l = -std::numeric_limits<float>::infinity(), .r = -0.0f};

  std::array<uint32_t, 32> before_l{};
  std::array<uint32_t, 32> before_r{};
  for (size_t i = 0U; i < frames.size(); ++i) {
    before_l[i] = std::bit_cast<uint32_t>(frames[i].l);
    before_r[i] = std::bit_cast<uint32_t>(frames[i].r);
  }

  SvfEq<10> eq;
  eq.Reset();

  // Case 1: Explicitly disabled EQ.
  SvfEq<10>::Params disabled_params{.enabled = false, .preamp_db = -6.0f};
  disabled_params.bands[0] = SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = 1000.0f,
                                           .q = 1.41f,
                                           .gain_db = 6.0f};
  const SvfEq<10>::Coeffs disabled_coeffs =
      SvfEq<10>::ComputeCoeffs(disabled_params, 48000.0f);
  eq.ProcessBlock(frames, disabled_coeffs);
  for (size_t i = 0U; i < frames.size(); ++i) {
    EXPECT_EQ(std::bit_cast<uint32_t>(frames[i].l), before_l[i]);
    EXPECT_EQ(std::bit_cast<uint32_t>(frames[i].r), before_r[i]);
  }

  // Case 2: Enabled EQ that auto-skips due to 0 dB preamp and bypass/0 dB
  // bands.
  SvfEq<10>::Params skip_params{.enabled = true, .preamp_db = 0.0f};
  skip_params.bands[0] = SvfBandParams{.type = SvfFilterType::kBell,
                                       .freq_hz = 1000.0f,
                                       .q = 1.0f,
                                       .gain_db = 0.0f};
  const SvfEq<10>::Coeffs skip_coeffs =
      SvfEq<10>::ComputeCoeffs(skip_params, 48000.0f);
  ASSERT_FALSE(skip_coeffs.enabled);
  eq.ProcessBlock(frames, skip_coeffs);
  eq.ProcessBlockFinite(frames, skip_coeffs);
  for (size_t i = 0U; i < frames.size(); ++i) {
    EXPECT_EQ(std::bit_cast<uint32_t>(frames[i].l), before_l[i]);
    EXPECT_EQ(std::bit_cast<uint32_t>(frames[i].r), before_r[i]);
  }
}

TEST(SvfEqTest, SteadyStateFrequencyResponseAllTopologiesAt48kAnd96k) {
  constexpr float kToleranceDb = 0.15f;

  struct ProbePoint {
    float freq_hz;
    float approx_expected_db;
    float approx_tol_db;
  };

  struct FilterCase {
    SvfBandParams band;
    std::array<ProbePoint, 3> probes;
  };

  constexpr std::array<FilterCase, 6> kCases{{
      // kBell +6.0 dB @ 1000 Hz, Q = 1.41
      {
          .band = SvfBandParams{.type = SvfFilterType::kBell,
                                .freq_hz = 1000.0f,
                                .q = 1.41f,
                                .gain_db = 6.0f},
          .probes = {{
              {.freq_hz = 100.0f,
               .approx_expected_db = 0.0f,
               .approx_tol_db = 0.15f},
              {.freq_hz = 1000.0f,
               .approx_expected_db = 6.0f,
               .approx_tol_db = 0.15f},
              {.freq_hz = 8000.0f,
               .approx_expected_db = 0.0f,
               .approx_tol_db = 0.15f},
          }},
      },
      // kBell -6.0 dB @ 1000 Hz, Q = 1.41
      {
          .band = SvfBandParams{.type = SvfFilterType::kBell,
                                .freq_hz = 1000.0f,
                                .q = 1.41f,
                                .gain_db = -6.0f},
          .probes = {{
              {.freq_hz = 100.0f,
               .approx_expected_db = 0.0f,
               .approx_tol_db = 0.15f},
              {.freq_hz = 1000.0f,
               .approx_expected_db = -6.0f,
               .approx_tol_db = 0.15f},
              {.freq_hz = 8000.0f,
               .approx_expected_db = 0.0f,
               .approx_tol_db = 0.15f},
          }},
      },
      // kLowShelf +6.0 dB @ 150 Hz, Q = 0.707
      {
          .band = SvfBandParams{.type = SvfFilterType::kLowShelf,
                                .freq_hz = 150.0f,
                                .q = 0.707f,
                                .gain_db = 6.0f},
          .probes = {{
              {.freq_hz = 50.0f,
               .approx_expected_db = 5.75f,
               .approx_tol_db = 0.35f},
              {.freq_hz = 150.0f,
               .approx_expected_db = 3.0f,
               .approx_tol_db = 0.15f},
              {.freq_hz = 8000.0f,
               .approx_expected_db = 0.0f,
               .approx_tol_db = 0.05f},
          }},
      },
      // kHighShelf -6.0 dB @ 6000 Hz, Q = 0.707
      {
          .band = SvfBandParams{.type = SvfFilterType::kHighShelf,
                                .freq_hz = 6000.0f,
                                .q = 0.707f,
                                .gain_db = -6.0f},
          .probes = {{
              {.freq_hz = 100.0f,
               .approx_expected_db = 0.0f,
               .approx_tol_db = 0.05f},
              {.freq_hz = 6000.0f,
               .approx_expected_db = -3.0f,
               .approx_tol_db = 0.15f},
              {.freq_hz = 16000.0f,
               .approx_expected_db = -5.85f,
               .approx_tol_db = 0.35f},
          }},
      },
      // kLowPass 1000 Hz, Q = 0.70710678
      {
          .band = SvfBandParams{.type = SvfFilterType::kLowPass,
                                .freq_hz = 1000.0f,
                                .q = 0.70710678f,
                                .gain_db = 0.0f},
          .probes = {{
              {.freq_hz = 100.0f,
               .approx_expected_db = 0.0f,
               .approx_tol_db = 0.05f},
              {.freq_hz = 1000.0f,
               .approx_expected_db = -3.01f,
               .approx_tol_db = 0.15f},
              {.freq_hz = 4000.0f,
               .approx_expected_db = -24.25f,
               .approx_tol_db = 0.50f},
          }},
      },
      // kHighPass 1000 Hz, Q = 0.70710678
      {
          .band = SvfBandParams{.type = SvfFilterType::kHighPass,
                                .freq_hz = 1000.0f,
                                .q = 0.70710678f,
                                .gain_db = 0.0f},
          .probes = {{
              {.freq_hz = 250.0f,
               .approx_expected_db = -24.0f,
               .approx_tol_db = 0.40f},
              {.freq_hz = 1000.0f,
               .approx_expected_db = -3.01f,
               .approx_tol_db = 0.15f},
              {.freq_hz = 8000.0f,
               .approx_expected_db = 0.0f,
               .approx_tol_db = 0.05f},
          }},
      },
  }};

  for (const float fs : {48000.0f, 96000.0f}) {
    for (const FilterCase &fc : kCases) {
      SvfEq<>::Params params{.enabled = true, .preamp_db = 0.0f, .bands = {}};
      params.bands[0] = fc.band;
      const SvfEq<>::Coeffs coeffs = SvfEq<>::ComputeCoeffs(params, fs);
      ASSERT_TRUE(coeffs.enabled);
      ASSERT_EQ(coeffs.active_band_count, 1U);

      for (const ProbePoint &probe : fc.probes) {
        const RmsGainDbPair measured =
            MeasureEqGainDb(coeffs, fs, probe.freq_hz);
        const float analytical_db =
            AnalyticalSvfBandGainDb(fc.band, fs, probe.freq_hz);

        EXPECT_NEAR(measured.l_db, analytical_db, kToleranceDb);
        EXPECT_NEAR(measured.r_db, analytical_db, kToleranceDb);
        EXPECT_NEAR(measured.l_db, probe.approx_expected_db,
                    probe.approx_tol_db);
      }
    }
  }
}

TEST(SvfEqTest, SampleRateParity48kVs96k) {
  // kBell @ 1000 Hz (+6.0 dB and -6.0 dB) measured at 1000 Hz.
  for (const float gain_db : {6.0f, -6.0f}) {
    SvfEq<>::Params params{.enabled = true, .preamp_db = 0.0f, .bands = {}};
    params.bands[0] = SvfBandParams{.type = SvfFilterType::kBell,
                                    .freq_hz = 1000.0f,
                                    .q = 1.41f,
                                    .gain_db = gain_db};
    const SvfEq<>::Coeffs c48 = SvfEq<>::ComputeCoeffs(params, 48000.0f);
    const SvfEq<>::Coeffs c96 = SvfEq<>::ComputeCoeffs(params, 96000.0f);

    const RmsGainDbPair g48 = MeasureEqGainDb(c48, 48000.0f, 1000.0f);
    const RmsGainDbPair g96 = MeasureEqGainDb(c96, 96000.0f, 1000.0f);
    EXPECT_LT(std::fabsf(g48.l_db - g96.l_db), 0.15f);
    EXPECT_LT(std::fabsf(g48.r_db - g96.r_db), 0.15f);
  }

  // kLowShelf (+6.0 dB @ 150 Hz, Q = 0.707) measured at 100 Hz.
  SvfEq<>::Params shelf_params{.enabled = true, .preamp_db = 0.0f, .bands = {}};
  shelf_params.bands[0] = SvfBandParams{.type = SvfFilterType::kLowShelf,
                                        .freq_hz = 150.0f,
                                        .q = 0.707f,
                                        .gain_db = 6.0f};
  const SvfEq<>::Coeffs s48 = SvfEq<>::ComputeCoeffs(shelf_params, 48000.0f);
  const SvfEq<>::Coeffs s96 = SvfEq<>::ComputeCoeffs(shelf_params, 96000.0f);

  const RmsGainDbPair g48 = MeasureEqGainDb(s48, 48000.0f, 100.0f);
  const RmsGainDbPair g96 = MeasureEqGainDb(s96, 96000.0f, 100.0f);
  EXPECT_LT(std::fabsf(g48.l_db - g96.l_db), 0.15f);
  EXPECT_LT(std::fabsf(g48.r_db - g96.r_db), 0.15f);
}

TEST(SvfEqTest, GlobalPreampAccuracy) {
  for (const float fs : {48000.0f, 96000.0f}) {
    for (const float preamp_db : {-6.0f, 3.0f}) {
      const SvfEq<>::Params params{
          .enabled = true, .preamp_db = preamp_db, .bands = {}};
      const SvfEq<>::Coeffs coeffs = SvfEq<>::ComputeCoeffs(params, fs);
      ASSERT_TRUE(coeffs.enabled);
      ASSERT_TRUE(coeffs.apply_preamp);
      ASSERT_EQ(coeffs.active_band_count, 0U);

      const RmsGainDbPair gain = MeasureEqGainDb(coeffs, fs, 1000.0f);
      EXPECT_NEAR(gain.l_db, preamp_db, 1.0e-3f);
      EXPECT_NEAR(gain.r_db, preamp_db, 1.0e-3f);
    }
  }

  // Preamp + active bell cancels cleanly at center frequency.
  SvfEq<>::Params combo{.enabled = true, .preamp_db = -6.0f, .bands = {}};
  combo.bands[0] = SvfBandParams{.type = SvfFilterType::kBell,
                                 .freq_hz = 1000.0f,
                                 .q = 1.41f,
                                 .gain_db = 6.0f};
  const SvfEq<>::Coeffs combo_coeffs = SvfEq<>::ComputeCoeffs(combo, 48000.0f);
  const RmsGainDbPair net_gain =
      MeasureEqGainDb(combo_coeffs, 48000.0f, 1000.0f);
  EXPECT_NEAR(net_gain.l_db, 0.0f, 0.15f);
  EXPECT_NEAR(net_gain.r_db, 0.0f, 0.15f);
}

TEST(SvfEqTest, TenBandSimultaneousCascade) {
  SvfEq<10>::Params params{
      .enabled = true,
      .preamp_db = -3.0f,
      .bands = {{
          SvfBandParams{.type = SvfFilterType::kHighPass,
                        .freq_hz = 25.0f,
                        .q = 0.70710678f,
                        .gain_db = 0.0f},
          SvfBandParams{.type = SvfFilterType::kLowShelf,
                        .freq_hz = 90.0f,
                        .q = 0.707f,
                        .gain_db = 3.5f},
          SvfBandParams{.type = SvfFilterType::kBell,
                        .freq_hz = 180.0f,
                        .q = 1.2f,
                        .gain_db = -2.0f},
          SvfBandParams{.type = SvfFilterType::kBell,
                        .freq_hz = 400.0f,
                        .q = 1.5f,
                        .gain_db = 1.5f},
          SvfBandParams{.type = SvfFilterType::kBell,
                        .freq_hz = 1000.0f,
                        .q = 1.41f,
                        .gain_db = -2.5f},
          SvfBandParams{.type = SvfFilterType::kBell,
                        .freq_hz = 2200.0f,
                        .q = 2.0f,
                        .gain_db = 3.0f},
          SvfBandParams{.type = SvfFilterType::kBell,
                        .freq_hz = 4500.0f,
                        .q = 2.5f,
                        .gain_db = -3.0f},
          SvfBandParams{.type = SvfFilterType::kBell,
                        .freq_hz = 7000.0f,
                        .q = 1.8f,
                        .gain_db = 2.0f},
          SvfBandParams{.type = SvfFilterType::kHighShelf,
                        .freq_hz = 9500.0f,
                        .q = 0.707f,
                        .gain_db = -1.5f},
          SvfBandParams{.type = SvfFilterType::kLowPass,
                        .freq_hz = 18000.0f,
                        .q = 0.70710678f,
                        .gain_db = 0.0f},
      }},
  };

  for (const float fs : {48000.0f, 96000.0f}) {
    const SvfEq<10>::Coeffs coeffs = SvfEq<10>::ComputeCoeffs(params, fs);
    EXPECT_TRUE(coeffs.enabled);
    EXPECT_TRUE(coeffs.apply_preamp);
    EXPECT_EQ(coeffs.active_band_count, 10U);

    for (const float probe_hz : {100.0f, 1000.0f, 8000.0f}) {
      float expected_db = params.preamp_db;
      for (const SvfBandParams &band : params.bands) {
        expected_db += AnalyticalSvfBandGainDb(band, fs, probe_hz);
      }
      const RmsGainDbPair measured = MeasureEqGainDb(coeffs, fs, probe_hz);
      EXPECT_NEAR(measured.l_db, expected_db, 0.15f);
      EXPECT_NEAR(measured.r_db, expected_db, 0.15f);
    }
  }
}

TEST(SvfEqTest, ResetClearsFilterStatesAndMatchesFreshInstance) {
  SvfEq<10>::Params params{.enabled = true, .preamp_db = -2.0f, .bands = {}};
  params.bands[0] = SvfBandParams{.type = SvfFilterType::kLowShelf,
                                  .freq_hz = 150.0f,
                                  .q = 0.707f,
                                  .gain_db = 6.0f};
  params.bands[1] = SvfBandParams{.type = SvfFilterType::kBell,
                                  .freq_hz = 1000.0f,
                                  .q = 1.41f,
                                  .gain_db = -4.0f};
  params.bands[2] = SvfBandParams{.type = SvfFilterType::kLowPass,
                                  .freq_hz = 4000.0f,
                                  .q = 0.70710678f,
                                  .gain_db = 0.0f};

  const SvfEq<10>::Coeffs coeffs = SvfEq<10>::ComputeCoeffs(params, 48000.0f);

  SvfEq<10> eq;
  eq.Reset();

  // Prime internal states with asymmetric non-zero stereo frames.
  std::array<StereoFrame, 32> prime{};
  prime.fill(StereoFrame{.l = 0.5f, .r = -0.35f});
  eq.ProcessBlockFinite(prime, coeffs);

  // Before Reset(), zero input yields non-zero decay tail.
  std::array<StereoFrame, 1> tail{StereoFrame{.l = 0.0f, .r = 0.0f}};
  eq.ProcessBlockFinite(tail, coeffs);
  EXPECT_NE(tail[0].l, 0.0f);
  EXPECT_NE(tail[0].r, 0.0f);

  // After Reset(), zero input yields exact zero and subsequent blocks match
  // a freshly constructed instance bit-for-bit.
  eq.Reset();
  std::array<StereoFrame, 8> eq_buf{
      StereoFrame{.l = 0.0f, .r = 0.0f},   StereoFrame{.l = 0.0f, .r = 0.0f},
      StereoFrame{.l = 0.5f, .r = -0.25f}, StereoFrame{.l = -0.3f, .r = 0.4f},
      StereoFrame{.l = 0.1f, .r = -0.1f},  StereoFrame{.l = 0.2f, .r = 0.3f},
      StereoFrame{.l = -0.4f, .r = -0.2f}, StereoFrame{.l = 0.0f, .r = 0.0f},
  };
  std::array<StereoFrame, 8> fresh_buf = eq_buf;

  SvfEq<10> fresh;
  fresh.Reset();
  eq.ProcessBlockFinite(eq_buf, coeffs);
  fresh.ProcessBlockFinite(fresh_buf, coeffs);

  EXPECT_EQ(std::bit_cast<uint32_t>(eq_buf[0].l), 0U);
  EXPECT_EQ(std::bit_cast<uint32_t>(eq_buf[0].r), 0U);
  for (size_t i = 0U; i < eq_buf.size(); ++i) {
    EXPECT_EQ(std::bit_cast<uint32_t>(eq_buf[i].l),
              std::bit_cast<uint32_t>(fresh_buf[i].l));
    EXPECT_EQ(std::bit_cast<uint32_t>(eq_buf[i].r),
              std::bit_cast<uint32_t>(fresh_buf[i].r));
  }
}

TEST(SvfEqTest, NonFiniteInputsSanitizedInProcessBlockWithoutPoisoning) {
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  SvfEq<10>::Params params{.enabled = true, .preamp_db = -3.0f, .bands = {}};
  params.bands[0] = SvfBandParams{.type = SvfFilterType::kHighPass,
                                  .freq_hz = 100.0f,
                                  .q = 0.70710678f,
                                  .gain_db = 0.0f};
  params.bands[1] = SvfBandParams{.type = SvfFilterType::kBell,
                                  .freq_hz = 1000.0f,
                                  .q = 1.41f,
                                  .gain_db = 6.0f};
  params.bands[2] = SvfBandParams{.type = SvfFilterType::kLowPass,
                                  .freq_hz = 8000.0f,
                                  .q = 0.70710678f,
                                  .gain_db = 0.0f};

  const SvfEq<10>::Coeffs coeffs = SvfEq<10>::ComputeCoeffs(params, 48000.0f);

  SvfEq<10> eq;
  eq.Reset();

  std::array<StereoFrame, 6> dirty{
      StereoFrame{.l = qnan, .r = 0.25f},
      StereoFrame{.l = -0.25f, .r = pos_inf},
      StereoFrame{.l = neg_inf, .r = qnan},
      StereoFrame{.l = pos_inf, .r = neg_inf},
      StereoFrame{.l = 0.4f, .r = -0.1f},
      StereoFrame{.l = -0.2f, .r = 0.3f},
  };
  eq.ProcessBlock(dirty, coeffs);
  for (const StereoFrame &frame : dirty) {
    EXPECT_TRUE(fast_math::is_finite(frame.l));
    EXPECT_TRUE(fast_math::is_finite(frame.r));
  }

  // Subsequent finite block stays finite and recovers normal operation.
  std::array<StereoFrame, 16> clean{};
  clean.fill(StereoFrame{.l = 0.25f, .r = -0.25f});
  eq.ProcessBlock(clean, coeffs);
  for (const StereoFrame &frame : clean) {
    EXPECT_TRUE(fast_math::is_finite(frame.l));
    EXPECT_TRUE(fast_math::is_finite(frame.r));
  }
}

} // namespace
} // namespace clak2::dsp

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

struct RefSvfBandState {
  float ic1_l{0.0f};
  float ic1_r{0.0f};
  float ic2_l{0.0f};
  float ic2_r{0.0f};
};

void ProcessReferenceBand(std::span<StereoFrame> frames, const SvfBandCoeffs &c,
                          RefSvfBandState &st) {
  if (!c.active) {
    return;
  }
  for (StereoFrame &frame : frames) {
    const float in_l = frame.l;
    const float in_r = frame.r;
    const float v3_l = in_l - st.ic2_l;
    const float v3_r = in_r - st.ic2_r;
    const float v1_l = (c.a1 * st.ic1_l) + (c.a2 * v3_l);
    const float v1_r = (c.a1 * st.ic1_r) + (c.a2 * v3_r);
    const float v2_l = st.ic2_l + (c.a2 * st.ic1_l) + (c.a3 * v3_l);
    const float v2_r = st.ic2_r + (c.a2 * st.ic1_r) + (c.a3 * v3_r);
    st.ic1_l = (2.0f * v1_l) - st.ic1_l;
    st.ic1_r = (2.0f * v1_r) - st.ic1_r;
    st.ic2_l = (2.0f * v2_l) - st.ic2_l;
    st.ic2_r = (2.0f * v2_r) - st.ic2_r;
    frame.l = (c.m0 * in_l) + (c.m1 * v1_l) + (c.m2 * v2_l);
    frame.r = (c.m0 * in_r) + (c.m1 * v1_r) + (c.m2 * v2_r);
  }
}

template <size_t MaxBands>
void ProcessReferenceCascade(std::span<StereoFrame> frames,
                             const SvfEqParams<MaxBands> &params,
                             float sample_rate_hz,
                             std::array<RefSvfBandState, MaxBands> &states) {
  if (!params.enabled || !fast_math::is_finite(sample_rate_hz) ||
      sample_rate_hz <= 0.0f) {
    return;
  }
  const float preamp_db = std::clamp(
      fast_math::sanitize_non_finite(params.preamp_db, 0.0f), -24.0f, 6.0f);
  if (std::fabsf(preamp_db) >= 1.0e-3f) {
    const float preamp_gain = std::powf(10.0f, preamp_db * 0.05f);
    for (StereoFrame &frame : frames) {
      frame.l *= preamp_gain;
      frame.r *= preamp_gain;
    }
  }
  for (size_t b = 0U; b < MaxBands; ++b) {
    const SvfBandCoeffs bc =
        ComputeSvfBandCoeffs(params.bands[b], sample_rate_hz);
    ProcessReferenceBand(frames, bc, states[b]);
  }
}

TEST(SvfEqTest, EmptyAndSingleFrameBlocksBothBellAndGeneralPairs) {
  constexpr float kSampleRateHz = 48000.0f;

  // Case 1: BothBell pair (2 active Bell bands, 0 dB preamp).
  SvfEq<10>::Params bell_pair{.enabled = true, .preamp_db = 0.0f, .bands = {}};
  bell_pair.bands[0] = SvfBandParams{.type = SvfFilterType::kBell,
                                     .freq_hz = 400.0f,
                                     .q = 1.2f,
                                     .gain_db = 5.0f};
  bell_pair.bands[1] = SvfBandParams{.type = SvfFilterType::kBell,
                                     .freq_hz = 2500.0f,
                                     .q = 1.8f,
                                     .gain_db = -4.0f};
  const SvfEq<10>::Coeffs bell_coeffs =
      SvfEq<10>::ComputeCoeffs(bell_pair, kSampleRateHz);
  ASSERT_EQ(bell_coeffs.active_band_count, 2U);
  ASSERT_TRUE(bell_coeffs.bands[0].is_bell);
  ASSERT_TRUE(bell_coeffs.bands[1].is_bell);

  // Case 2: General pair (LowShelf + Bell -> ProcessPair<false>).
  SvfEq<10>::Params gen_pair{.enabled = true, .preamp_db = 0.0f, .bands = {}};
  gen_pair.bands[0] = SvfBandParams{.type = SvfFilterType::kLowShelf,
                                    .freq_hz = 150.0f,
                                    .q = 0.707f,
                                    .gain_db = 4.5f};
  gen_pair.bands[1] = SvfBandParams{.type = SvfFilterType::kBell,
                                    .freq_hz = 1800.0f,
                                    .q = 1.5f,
                                    .gain_db = -3.0f};
  const SvfEq<10>::Coeffs gen_coeffs =
      SvfEq<10>::ComputeCoeffs(gen_pair, kSampleRateHz);
  ASSERT_EQ(gen_coeffs.active_band_count, 2U);
  ASSERT_FALSE(gen_coeffs.bands[0].is_bell);
  ASSERT_TRUE(gen_coeffs.bands[1].is_bell);

  // Case 3: Preamp-only (0 active bands).
  const SvfEq<10>::Params preamp_only{
      .enabled = true, .preamp_db = -6.0f, .bands = {}};
  const SvfEq<10>::Coeffs preamp_coeffs =
      SvfEq<10>::ComputeCoeffs(preamp_only, kSampleRateHz);
  ASSERT_EQ(preamp_coeffs.active_band_count, 0U);
  ASSERT_TRUE(preamp_coeffs.apply_preamp);

  const std::array<StereoFrame, 6> input{
      StereoFrame{.l = 0.4f, .r = -0.3f},
      StereoFrame{.l = -0.25f, .r = 0.5f},
      StereoFrame{.l = 0.125f, .r = -0.125f},
      StereoFrame{.l = 0.6f, .r = 0.2f},
      StereoFrame{.l = -0.5f, .r = -0.4f},
      StereoFrame{.l = 0.05f, .r = 0.15f},
  };

  for (const auto &[params, coeffs] :
       std::array<std::pair<SvfEq<10>::Params, SvfEq<10>::Coeffs>, 3>{{
           {bell_pair, bell_coeffs},
           {gen_pair, gen_coeffs},
           {preamp_only, preamp_coeffs},
       }}) {
    SvfEq<10> eq_single_finite;
    SvfEq<10> eq_single_sanitized;
    SvfEq<10> eq_batch;
    eq_single_finite.Reset();
    eq_single_sanitized.Reset();
    eq_batch.Reset();

    // Empty block (size() == 0U) must be a no-op on state and not crash.
    eq_single_finite.ProcessBlockFinite(std::span<StereoFrame>{}, coeffs);
    eq_single_sanitized.ProcessBlock(std::span<StereoFrame>{}, coeffs);

    std::array<StereoFrame, 6> out_single_finite = input;
    std::array<StereoFrame, 6> out_single_sanitized = input;
    std::array<StereoFrame, 6> out_batch = input;
    std::array<StereoFrame, 6> out_ref = input;
    std::array<RefSvfBandState, 10> ref_states{};

    for (size_t i = 0U; i < input.size(); ++i) {
      eq_single_finite.ProcessBlockFinite(
          std::span<StereoFrame>{out_single_finite}.subspan(i, 1U), coeffs);
      eq_single_sanitized.ProcessBlock(
          std::span<StereoFrame>{out_single_sanitized}.subspan(i, 1U), coeffs);
      // Interleave empty block calls between 1-frame blocks as well.
      eq_single_finite.ProcessBlockFinite(std::span<StereoFrame>{}, coeffs);
    }

    eq_batch.ProcessBlockFinite(out_batch, coeffs);
    ProcessReferenceCascade(out_ref, params, kSampleRateHz, ref_states);

    for (size_t i = 0U; i < input.size(); ++i) {
      EXPECT_EQ(std::bit_cast<uint32_t>(out_single_finite[i].l),
                std::bit_cast<uint32_t>(out_single_sanitized[i].l));
      EXPECT_EQ(std::bit_cast<uint32_t>(out_single_finite[i].r),
                std::bit_cast<uint32_t>(out_single_sanitized[i].r));
      EXPECT_NEAR(out_single_finite[i].l, out_batch[i].l, 1.0e-6f);
      EXPECT_NEAR(out_single_finite[i].r, out_batch[i].r, 1.0e-6f);
      EXPECT_LE(std::fabsf(out_single_finite[i].l - out_ref[i].l), 1.0e-4f);
      EXPECT_LE(std::fabsf(out_single_finite[i].r - out_ref[i].r), 1.0e-4f);
    }
  }
}

TEST(SvfEqTest, OddAndEvenActiveBandCountsMatchReferenceRecurrence) {
  constexpr float kSampleRateHz = 48000.0f;
  const std::array<SvfBandParams, 10> pool{{
      SvfBandParams{.type = SvfFilterType::kBell,
                    .freq_hz = 120.0f,
                    .q = 1.1f,
                    .gain_db = 4.0f},
      SvfBandParams{.type = SvfFilterType::kBell,
                    .freq_hz = 320.0f,
                    .q = 1.4f,
                    .gain_db = -3.0f},
      SvfBandParams{.type = SvfFilterType::kLowShelf,
                    .freq_hz = 90.0f,
                    .q = 0.707f,
                    .gain_db = 2.5f},
      SvfBandParams{.type = SvfFilterType::kBell,
                    .freq_hz = 750.0f,
                    .q = 1.8f,
                    .gain_db = -2.0f},
      SvfBandParams{.type = SvfFilterType::kBell,
                    .freq_hz = 1500.0f,
                    .q = 2.2f,
                    .gain_db = 3.5f},
      SvfBandParams{.type = SvfFilterType::kHighShelf,
                    .freq_hz = 6500.0f,
                    .q = 0.707f,
                    .gain_db = -1.5f},
      SvfBandParams{.type = SvfFilterType::kBell,
                    .freq_hz = 3100.0f,
                    .q = 1.6f,
                    .gain_db = 2.0f},
      SvfBandParams{.type = SvfFilterType::kLowPass,
                    .freq_hz = 14000.0f,
                    .q = 0.70710678f,
                    .gain_db = 0.0f},
      SvfBandParams{.type = SvfFilterType::kHighPass,
                    .freq_hz = 30.0f,
                    .q = 0.70710678f,
                    .gain_db = 0.0f},
      SvfBandParams{.type = SvfFilterType::kBell,
                    .freq_hz = 9000.0f,
                    .q = 2.5f,
                    .gain_db = -4.0f},
  }};

  std::array<StereoFrame, 96> input{};
  for (size_t i = 0U; i < input.size(); ++i) {
    const float t = static_cast<float>(i) / kSampleRateHz;
    input[i] = StereoFrame{
        .l = 0.35f * std::sinf(kTwoPi * 250.0f * t) +
             0.20f * std::cosf(kTwoPi * 3500.0f * t),
        .r = -0.30f * std::cosf(kTwoPi * 900.0f * t) +
             0.15f * std::sinf(kTwoPi * 7000.0f * t),
    };
  }

  for (const size_t active_count : {1U, 2U, 3U, 9U, 10U}) {
    for (const float preamp_db : {0.0f, -3.5f}) {
      SvfEq<10>::Params params{
          .enabled = true, .preamp_db = preamp_db, .bands = {}};
      for (size_t b = 0U; b < active_count; ++b) {
        params.bands[b] = pool[b];
      }

      const SvfEq<10>::Coeffs coeffs =
          SvfEq<10>::ComputeCoeffs(params, kSampleRateHz);
      ASSERT_TRUE(coeffs.enabled);
      ASSERT_EQ(coeffs.active_band_count, active_count);

      SvfEq<10> eq;
      eq.Reset();
      std::array<StereoFrame, 96> actual = input;
      eq.ProcessBlockFinite(actual, coeffs);

      std::array<StereoFrame, 96> expected = input;
      std::array<RefSvfBandState, 10> ref_states{};
      ProcessReferenceCascade(expected, params, kSampleRateHz, ref_states);

      for (size_t i = 0U; i < input.size(); ++i) {
        EXPECT_LE(std::fabsf(actual[i].l - expected[i].l), 1.0e-4f);
        EXPECT_LE(std::fabsf(actual[i].r - expected[i].r), 1.0e-4f);
      }
    }
  }
}

TEST(SvfEqTest, MixedBellAndShelfPassPairsProcessPairFalse) {
  constexpr float kSampleRateHz = 48000.0f;
  const std::array<std::pair<SvfBandParams, SvfBandParams>, 5> pairs{{
      {SvfBandParams{.type = SvfFilterType::kBell,
                     .freq_hz = 1000.0f,
                     .q = 1.4f,
                     .gain_db = 4.5f},
       SvfBandParams{.type = SvfFilterType::kLowShelf,
                     .freq_hz = 140.0f,
                     .q = 0.707f,
                     .gain_db = -3.5f}},
      {SvfBandParams{.type = SvfFilterType::kLowShelf,
                     .freq_hz = 140.0f,
                     .q = 0.707f,
                     .gain_db = 4.0f},
       SvfBandParams{.type = SvfFilterType::kBell,
                     .freq_hz = 2200.0f,
                     .q = 1.8f,
                     .gain_db = -5.0f}},
      {SvfBandParams{.type = SvfFilterType::kBell,
                     .freq_hz = 800.0f,
                     .q = 1.2f,
                     .gain_db = -3.0f},
       SvfBandParams{.type = SvfFilterType::kHighShelf,
                     .freq_hz = 6000.0f,
                     .q = 0.707f,
                     .gain_db = 3.5f}},
      {SvfBandParams{.type = SvfFilterType::kHighPass,
                     .freq_hz = 60.0f,
                     .q = 0.70710678f,
                     .gain_db = 0.0f},
       SvfBandParams{.type = SvfFilterType::kBell,
                     .freq_hz = 1500.0f,
                     .q = 2.0f,
                     .gain_db = 5.0f}},
      {SvfBandParams{.type = SvfFilterType::kBell,
                     .freq_hz = 500.0f,
                     .q = 1.5f,
                     .gain_db = 3.0f},
       SvfBandParams{.type = SvfFilterType::kLowPass,
                     .freq_hz = 10000.0f,
                     .q = 0.70710678f,
                     .gain_db = 0.0f}},
  }};

  std::array<StereoFrame, 64> input{};
  for (size_t i = 0U; i < input.size(); ++i) {
    const float t = static_cast<float>(i) / kSampleRateHz;
    input[i] = StereoFrame{
        .l = 0.4f * std::sinf(kTwoPi * 300.0f * t) +
             0.25f * std::cosf(kTwoPi * 4000.0f * t),
        .r = -0.35f * std::sinf(kTwoPi * 1200.0f * t),
    };
  }

  for (const auto &[b0, b1] : pairs) {
    SvfEq<10>::Params params{.enabled = true, .preamp_db = 0.0f, .bands = {}};
    params.bands[0] = b0;
    params.bands[1] = b1;
    const SvfEq<10>::Coeffs coeffs =
        SvfEq<10>::ComputeCoeffs(params, kSampleRateHz);
    ASSERT_EQ(coeffs.active_band_count, 2U);
    EXPECT_FALSE(coeffs.bands[0].is_bell && coeffs.bands[1].is_bell);

    SvfEq<10> eq;
    eq.Reset();
    std::array<StereoFrame, 64> actual = input;
    eq.ProcessBlockFinite(std::span<StereoFrame>{actual}.first(32U), coeffs);
    eq.ProcessBlockFinite(std::span<StereoFrame>{actual}.subspan(32U), coeffs);

    std::array<StereoFrame, 64> expected = input;
    std::array<RefSvfBandState, 10> ref_states{};
    ProcessReferenceCascade(expected, params, kSampleRateHz, ref_states);

    for (size_t i = 0U; i < input.size(); ++i) {
      EXPECT_LE(std::fabsf(actual[i].l - expected[i].l), 1.0e-4f);
      EXPECT_LE(std::fabsf(actual[i].r - expected[i].r), 1.0e-4f);
    }
  }
}

TEST(SvfEqTest, SparseActiveBandsStateIsolationAndSequentialEquivalence) {
  constexpr float kSampleRateHz = 48000.0f;
  const SvfBandParams band1{.type = SvfFilterType::kLowShelf,
                            .freq_hz = 120.0f,
                            .q = 0.707f,
                            .gain_db = 4.0f};
  const SvfBandParams band2{.type = SvfFilterType::kBell,
                            .freq_hz = 450.0f,
                            .q = 1.6f,
                            .gain_db = -5.5f};
  const SvfBandParams band4{.type = SvfFilterType::kBell,
                            .freq_hz = 1400.0f,
                            .q = 1.5f,
                            .gain_db = 3.5f};
  const SvfBandParams band8{.type = SvfFilterType::kHighShelf,
                            .freq_hz = 7000.0f,
                            .q = 0.707f,
                            .gain_db = -3.0f};

  auto make_single_coeffs = [&](const SvfBandParams &p) {
    SvfEq<10>::Params sp{.enabled = true, .preamp_db = 0.0f, .bands = {}};
    sp.bands[0] = p;
    return SvfEq<10>::ComputeCoeffs(sp, kSampleRateHz);
  };
  const auto c_b1 = make_single_coeffs(band1);
  const auto c_b2 = make_single_coeffs(band2);
  const auto c_b4 = make_single_coeffs(band4);
  const auto c_b8 = make_single_coeffs(band8);

  SvfEq<10> seq1;
  SvfEq<10> seq2;
  SvfEq<10> seq4;
  SvfEq<10> seq8;
  seq1.Reset();
  seq2.Reset();
  seq4.Reset();
  seq8.Reset();

  SvfEq<10> sparse;
  sparse.Reset();

  SvfEq<10>::Params sparse_params{
      .enabled = true, .preamp_db = 0.0f, .bands = {}};
  sparse_params.bands[1] = band1;
  sparse_params.bands[4] = band4;
  sparse_params.bands[8] = band8;

  std::array<StereoFrame, 32> block{};
  for (size_t i = 0U; i < block.size(); ++i) {
    const float t = static_cast<float>(i) / kSampleRateHz;
    block[i] = StereoFrame{
        .l = 0.4f * std::sinf(kTwoPi * 300.0f * t) +
             0.15f * std::cosf(kTwoPi * 4000.0f * t),
        .r = -0.3f * std::cosf(kTwoPi * 900.0f * t),
    };
  }

  // Phase 1: Sparse bands {1: LS, 4: Bell, 8: HS} active -> Bell-first order
  // {4, 1, 8}; compare with sequential single-band processing.
  const SvfEq<10>::Coeffs c_sparse =
      SvfEq<10>::ComputeCoeffs(sparse_params, kSampleRateHz);
  ASSERT_EQ(c_sparse.active_band_count, 3U);
  EXPECT_EQ(c_sparse.active_indices[0], 4U);
  EXPECT_EQ(c_sparse.active_indices[1], 1U);
  EXPECT_EQ(c_sparse.active_indices[2], 8U);

  std::array<StereoFrame, 32> out_sparse = block;
  std::array<StereoFrame, 32> out_seq = block;
  sparse.ProcessBlockFinite(out_sparse, c_sparse);
  seq4.ProcessBlockFinite(out_seq, c_b4);
  seq1.ProcessBlockFinite(out_seq, c_b1);
  seq8.ProcessBlockFinite(out_seq, c_b8);
  for (size_t i = 0U; i < block.size(); ++i) {
    EXPECT_NEAR(out_sparse[i].l, out_seq[i].l, 1.0e-6f);
    EXPECT_NEAR(out_sparse[i].r, out_seq[i].r, 1.0e-6f);
  }

  // Phase 2: Toggle band 2 (Bell) ON -> Bell-first active_indices become
  // {2, 4, 1, 8}; states_[4] and states_[8] remain isolated in their own slots.
  SvfEq<10>::Params toggled_on = sparse_params;
  toggled_on.bands[2] = band2;
  const SvfEq<10>::Coeffs c_on =
      SvfEq<10>::ComputeCoeffs(toggled_on, kSampleRateHz);
  ASSERT_EQ(c_on.active_band_count, 4U);
  EXPECT_EQ(c_on.active_indices[0], 2U);
  EXPECT_EQ(c_on.active_indices[1], 4U);
  EXPECT_EQ(c_on.active_indices[2], 1U);
  EXPECT_EQ(c_on.active_indices[3], 8U);

  out_sparse = block;
  out_seq = block;
  sparse.ProcessBlockFinite(out_sparse, c_on);
  seq2.ProcessBlockFinite(out_seq, c_b2);
  seq4.ProcessBlockFinite(out_seq, c_b4);
  seq1.ProcessBlockFinite(out_seq, c_b1);
  seq8.ProcessBlockFinite(out_seq, c_b8);
  for (size_t i = 0U; i < block.size(); ++i) {
    EXPECT_NEAR(out_sparse[i].l, out_seq[i].l, 1.0e-6f);
    EXPECT_NEAR(out_sparse[i].r, out_seq[i].r, 1.0e-6f);
  }

  // Phase 3: Toggle band 2 back OFF -> active_indices return to {4, 1, 8},
  // bypassing band 2 state cleanly without shifting bands 4 and 8.
  const SvfEq<10>::Coeffs c_off =
      SvfEq<10>::ComputeCoeffs(sparse_params, kSampleRateHz);
  ASSERT_EQ(c_off.active_band_count, 3U);
  out_sparse = block;
  out_seq = block;
  sparse.ProcessBlockFinite(out_sparse, c_off);
  seq4.ProcessBlockFinite(out_seq, c_b4);
  seq1.ProcessBlockFinite(out_seq, c_b1);
  seq8.ProcessBlockFinite(out_seq, c_b8);
  for (size_t i = 0U; i < block.size(); ++i) {
    EXPECT_NEAR(out_sparse[i].l, out_seq[i].l, 1.0e-6f);
    EXPECT_NEAR(out_sparse[i].r, out_seq[i].r, 1.0e-6f);
  }
}

TEST(SvfEqTest, FusedPreampWithActiveBandsVsPreampOnlyAndMetadataFlags) {
  constexpr float kSampleRateHz = 48000.0f;

  // Sparse Bell bands with 0 dB preamp -> apply_preamp == false, is_bell ==
  // true.
  SvfEq<10>::Params no_preamp_bells{
      .enabled = true, .preamp_db = 0.0f, .bands = {}};
  no_preamp_bells.bands[1] = SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = 1000.0f,
                                           .q = 1.41f,
                                           .gain_db = 6.0f};
  no_preamp_bells.bands[4] = SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = 3000.0f,
                                           .q = 1.2f,
                                           .gain_db = -3.0f};
  no_preamp_bells.bands[8] = SvfBandParams{.type = SvfFilterType::kBell,
                                           .freq_hz = 8000.0f,
                                           .q = 2.0f,
                                           .gain_db = 2.0f};
  const SvfEq<10>::Coeffs c_no_pre =
      SvfEq<10>::ComputeCoeffs(no_preamp_bells, kSampleRateHz);
  EXPECT_TRUE(c_no_pre.enabled);
  EXPECT_FALSE(c_no_pre.apply_preamp);
  EXPECT_EQ(c_no_pre.active_band_count, 3U);
  EXPECT_EQ(c_no_pre.active_indices[0], 1U);
  EXPECT_EQ(c_no_pre.active_indices[1], 4U);
  EXPECT_EQ(c_no_pre.active_indices[2], 8U);
  EXPECT_TRUE(c_no_pre.bands[1].is_bell);
  EXPECT_TRUE(c_no_pre.bands[4].is_bell);
  EXPECT_TRUE(c_no_pre.bands[8].is_bell);
  for (const size_t inactive : {0U, 2U, 3U, 5U, 6U, 7U, 9U}) {
    EXPECT_FALSE(c_no_pre.bands[inactive].active);
    EXPECT_FALSE(c_no_pre.bands[inactive].is_bell);
  }

  // Same sparse Bell bands with -6.0 dB preamp -> last active band fuses
  // preamp and has is_bell == false, while earlier Bells retain is_bell ==
  // true.
  SvfEq<10>::Params fused_bells = no_preamp_bells;
  fused_bells.preamp_db = -6.0f;
  const SvfEq<10>::Coeffs c_fused_bells =
      SvfEq<10>::ComputeCoeffs(fused_bells, kSampleRateHz);
  EXPECT_TRUE(c_fused_bells.enabled);
  EXPECT_TRUE(c_fused_bells.apply_preamp);
  EXPECT_FLOAT_EQ(c_fused_bells.preamp_gain, std::powf(10.0f, -6.0f * 0.05f));
  EXPECT_EQ(c_fused_bells.active_band_count, 3U);
  EXPECT_EQ(c_fused_bells.active_indices[0], 1U);
  EXPECT_EQ(c_fused_bells.active_indices[1], 4U);
  EXPECT_EQ(c_fused_bells.active_indices[2], 8U);
  EXPECT_TRUE(c_fused_bells.bands[1].is_bell);
  EXPECT_TRUE(c_fused_bells.bands[4].is_bell);
  EXPECT_FALSE(c_fused_bells.bands[8].is_bell);

  // Fused preamp (-6.0 dB) + Bell + Shelf -> Shelf absorbs preamp at end,
  // preserving Bell flag on band 2.
  SvfEq<10>::Params bell_shelf{
      .enabled = true, .preamp_db = -6.0f, .bands = {}};
  bell_shelf.bands[2] = SvfBandParams{.type = SvfFilterType::kBell,
                                      .freq_hz = 1000.0f,
                                      .q = 1.41f,
                                      .gain_db = 6.0f};
  bell_shelf.bands[6] = SvfBandParams{.type = SvfFilterType::kLowShelf,
                                      .freq_hz = 150.0f,
                                      .q = 0.707f,
                                      .gain_db = 4.0f};
  const SvfEq<10>::Coeffs c_bell_shelf =
      SvfEq<10>::ComputeCoeffs(bell_shelf, kSampleRateHz);
  EXPECT_TRUE(c_bell_shelf.enabled);
  EXPECT_TRUE(c_bell_shelf.apply_preamp);
  EXPECT_EQ(c_bell_shelf.active_band_count, 2U);
  EXPECT_EQ(c_bell_shelf.active_indices[0], 2U);
  EXPECT_EQ(c_bell_shelf.active_indices[1], 6U);
  EXPECT_TRUE(c_bell_shelf.bands[2].is_bell);
  EXPECT_FALSE(c_bell_shelf.bands[6].is_bell);

  const SvfEq<10>::Params preamp_only{
      .enabled = true, .preamp_db = -6.0f, .bands = {}};
  const SvfEq<10>::Coeffs c_preamp_only =
      SvfEq<10>::ComputeCoeffs(preamp_only, kSampleRateHz);
  EXPECT_TRUE(c_preamp_only.enabled);
  EXPECT_TRUE(c_preamp_only.apply_preamp);
  EXPECT_EQ(c_preamp_only.active_band_count, 0U);

  for (const float probe_hz : {100.0f, 1000.0f, 8000.0f}) {
    const float expected_bell_shelf_db =
        bell_shelf.preamp_db +
        AnalyticalSvfBandGainDb(bell_shelf.bands[2], kSampleRateHz, probe_hz) +
        AnalyticalSvfBandGainDb(bell_shelf.bands[6], kSampleRateHz, probe_hz);
    const RmsGainDbPair measured_bs =
        MeasureEqGainDb(c_bell_shelf, kSampleRateHz, probe_hz);
    EXPECT_NEAR(measured_bs.l_db, expected_bell_shelf_db, 0.15f);
    EXPECT_NEAR(measured_bs.r_db, expected_bell_shelf_db, 0.15f);

    const RmsGainDbPair measured_po =
        MeasureEqGainDb(c_preamp_only, kSampleRateHz, probe_hz);
    EXPECT_NEAR(measured_po.l_db, -6.0f, 1.0e-3f);
    EXPECT_NEAR(measured_po.r_db, -6.0f, 1.0e-3f);
  }
}

} // namespace
} // namespace clak2::dsp

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <tuple>

#include "clak2/common.hpp"
#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/dsp_chain.hpp"
#include "clak2/dsp/dsp_pipeline.hpp"
#include "clak2/dsp/fast_math.hpp"
#include "clak2/dsp/soft_clipper.hpp"
#include "clak2/dsp/svf_eq.hpp"

namespace clak2::dsp {
namespace {

TEST(DspChainTest, SingleStageSoftClipperCompilesAndSanitizes) {
  using OneStage = DspChain<SoftClipper>;
  static_assert(OneStage::kStageCount == 1U);

  OneStage chain;
  const auto coeffs = OneStage::CompileCoeffs(
      OneStage::ParamsTuple{SoftClipperParams{.enabled = true}}, 48'000.0f);
  chain.Reset();

  const float qnan = std::numeric_limits<float>::quiet_NaN();
  std::array<StereoFrame, 4> frames{
      StereoFrame{.l = qnan, .r = 2.0f},
      StereoFrame{.l = -2.0f, .r = 0.5f},
      StereoFrame{.l = -0.5f, .r = 0.0f},
      StereoFrame{.l = 1.5f, .r = -1.5f},
  };
  chain.ProcessBlock(frames, coeffs);

  EXPECT_FLOAT_EQ(frames[0].l, 0.0f);
  EXPECT_FLOAT_EQ(frames[0].r, kDefaultSoftClipCeiling);
  EXPECT_FLOAT_EQ(frames[1].l, -kDefaultSoftClipCeiling);
  EXPECT_FLOAT_EQ(frames[1].r, 0.5f);
  EXPECT_FLOAT_EQ(frames[2].l, -0.5f);
  EXPECT_FLOAT_EQ(frames[3].l, kDefaultSoftClipCeiling);
  EXPECT_FLOAT_EQ(frames[3].r, -kDefaultSoftClipCeiling);
}

TEST(DspChainTest, TwoStageCrossfeedAndClipperMatchSequential) {
  using TwoStage = DspChain<Bs2bCrossfeed, SoftClipper>;
  static_assert(TwoStage::kStageCount == 2U);

  const Bs2bParams cf_p = MakeBs2bPreset(CrossfeedPreset::kCMoy);
  const SoftClipperParams sc_p{.enabled = true};
  const auto coeffs =
      TwoStage::CompileCoeffs(TwoStage::ParamsTuple{cf_p, sc_p}, 48'000.0f);

  std::array<StereoFrame, 32> chain_buf{};
  for (size_t i = 0U; i < chain_buf.size(); ++i) {
    chain_buf[i] = StereoFrame{.l = 1.2f, .r = 0.0f};
  }
  std::array<StereoFrame, 32> ref_buf = chain_buf;

  TwoStage chain;
  chain.Reset();
  chain.ProcessBlock(chain_buf, coeffs);

  Bs2bCrossfeed ref_cf;
  ref_cf.ProcessBlock(ref_buf, std::get<0>(coeffs));
  SoftClipper::ProcessBlock(ref_buf, std::get<1>(coeffs));

  for (size_t i = 0U; i < chain_buf.size(); ++i) {
    EXPECT_FLOAT_EQ(chain_buf[i].l, ref_buf[i].l);
    EXPECT_FLOAT_EQ(chain_buf[i].r, ref_buf[i].r);
  }
}

TEST(DspChainTest, ThreeStageMatchesSequentialAndSupportsGetStageAndReset) {
  using ThreeStage = DspChain<DcBlocker, Bs2bCrossfeed, SoftClipper>;
  static_assert(ThreeStage::kStageCount == 3U);

  const DcBlockerParams dc_p{.cutoff_hz = 2.0f};
  const Bs2bParams cf_p = MakeBs2bPreset(CrossfeedPreset::kDefault);
  const SoftClipperParams sc_p{.enabled = true};
  const auto coeffs = ThreeStage::CompileCoeffs(
      ThreeStage::ParamsTuple{dc_p, cf_p, sc_p}, 96'000.0f);

  std::array<StereoFrame, 64> input{};
  for (size_t i = 0U; i < input.size(); ++i) {
    const float t = static_cast<float>(i) / 96'000.0f;
    input[i] = StereoFrame{
        .l = 1.15f * std::sin(2.0f * 3.14159265f * 440.0f * t),
        .r = -0.8f * std::cos(2.0f * 3.14159265f * 700.0f * t),
    };
  }
  input[0].l = std::numeric_limits<float>::quiet_NaN();
  input[1].r = std::numeric_limits<float>::infinity();

  std::array<StereoFrame, 64> chain_buf = input;
  std::array<StereoFrame, 64> ref_buf = input;

  ThreeStage chain;
  chain.Reset();
  chain.ProcessBlock(chain_buf, coeffs);

  // Stage-0 sanitizes non-finite input and subsequent stages stay finite.
  for (const StereoFrame &frame : chain_buf) {
    EXPECT_TRUE(fast_math::is_finite(frame.l));
    EXPECT_TRUE(fast_math::is_finite(frame.r));
  }

  DcBlocker ref_dc;
  Bs2bCrossfeed ref_cf;
  ref_dc.ProcessBlock(ref_buf, std::get<0>(coeffs));
  ref_cf.ProcessBlock(ref_buf, std::get<1>(coeffs));
  SoftClipper::ProcessBlock(ref_buf, std::get<2>(coeffs));

  for (size_t i = 0U; i < chain_buf.size(); ++i) {
    EXPECT_FLOAT_EQ(chain_buf[i].l, ref_buf[i].l);
    EXPECT_FLOAT_EQ(chain_buf[i].r, ref_buf[i].r);
  }

  // Mutable and const GetStage<I>() accessors work and Reset() restores clean
  // initial behavior.
  const ThreeStage &const_chain = chain;
  const auto &dc_const = const_chain.GetStage<0U>();
  (void)dc_const;
  chain.GetStage<0U>().Reset();
  chain.GetStage<1U>().Reset();
  chain.GetStage<2U>().Reset();

  std::array<StereoFrame, 64> rerun_buf = input;
  chain.ProcessBlock(rerun_buf, coeffs);
  for (size_t i = 0U; i < rerun_buf.size(); ++i) {
    EXPECT_FLOAT_EQ(rerun_buf[i].l, ref_buf[i].l);
    EXPECT_FLOAT_EQ(rerun_buf[i].r, ref_buf[i].r);
  }
}

TEST(DspChainTest, DcBlockerProcessBlockFiniteMatchesSanitizedOnFiniteInput) {
  const auto coeffs = ComputeDcBlockerCoeffs(48'000.0f, 2.0f);
  std::array<StereoFrame, 16> a{};
  for (size_t i = 0U; i < a.size(); ++i) {
    a[i] = StereoFrame{.l = 0.4f, .r = -0.3f};
  }
  std::array<StereoFrame, 16> b = a;

  DcBlocker dc_a;
  DcBlocker dc_b;
  dc_a.ProcessBlock(a, coeffs);
  dc_b.ProcessBlockFinite(b, coeffs);

  for (size_t i = 0U; i < a.size(); ++i) {
    EXPECT_FLOAT_EQ(a[i].l, b[i].l);
    EXPECT_FLOAT_EQ(a[i].r, b[i].r);
  }
  // Invalid cutoff falls back to default alpha.
  const auto bad_cut = ComputeDcBlockerCoeffs(48'000.0f, -1.0f);
  EXPECT_FLOAT_EQ(bad_cut.alpha, DcBlocker::kAlpha);
}

TEST(DspChainTest, ProcessBlockFiniteMatchesProcessBlockOnFiniteInputs) {
  using Chain = DspChain<DcBlocker, SvfEq<>, Bs2bCrossfeed, SoftClipper>;
  static_assert(Chain::kStageCount == 4U);

  SvfEq<>::Params eq_params{.enabled = true, .preamp_db = -3.0f, .bands = {}};
  eq_params.bands[0] = SvfBandParams{.type = SvfFilterType::kLowShelf,
                                     .freq_hz = 120.0f,
                                     .q = 0.707f,
                                     .gain_db = 4.0f};
  eq_params.bands[2] = SvfBandParams{.type = SvfFilterType::kBell,
                                     .freq_hz = 1000.0f,
                                     .q = 1.41f,
                                     .gain_db = -2.5f};
  eq_params.bands[5] = SvfBandParams{.type = SvfFilterType::kHighShelf,
                                     .freq_hz = 7000.0f,
                                     .q = 0.707f,
                                     .gain_db = 2.0f};

  const auto coeffs = Chain::CompileCoeffs(
      Chain::ParamsTuple{
          DcBlockerParams{.cutoff_hz = 2.0f},
          eq_params,
          MakeBs2bPreset(CrossfeedPreset::kDefault),
          SoftClipperParams{.enabled = true},
      },
      48'000.0f);

  std::array<StereoFrame, 65> input{};
  for (size_t i = 0U; i < input.size(); ++i) {
    const float t = static_cast<float>(i) / 48'000.0f;
    input[i] = StereoFrame{
        .l = 0.9f * std::sinf(2.0f * 3.14159265f * 330.0f * t) + 0.15f,
        .r = -0.7f * std::cosf(2.0f * 3.14159265f * 1800.0f * t) - 0.1f,
    };
  }

  std::array<StereoFrame, 65> out_sanitized = input;
  std::array<StereoFrame, 65> out_finite = input;

  Chain chain_sanitized;
  Chain chain_finite;
  chain_sanitized.Reset();
  chain_finite.Reset();

  // Exercise empty span, 64-frame main block, and 1-frame tail block.
  chain_sanitized.ProcessBlock(std::span<StereoFrame>{}, coeffs);
  chain_finite.ProcessBlockFinite(std::span<StereoFrame>{}, coeffs);

  chain_sanitized.ProcessBlock(std::span<StereoFrame>{out_sanitized}.first(64U),
                               coeffs);
  chain_finite.ProcessBlockFinite(std::span<StereoFrame>{out_finite}.first(64U),
                                  coeffs);

  chain_sanitized.ProcessBlock(
      std::span<StereoFrame>{out_sanitized}.subspan(64U, 1U), coeffs);
  chain_finite.ProcessBlockFinite(
      std::span<StereoFrame>{out_finite}.subspan(64U, 1U), coeffs);

  // Under -O2 -ffp-contract=fast with hardware FMA (e.g. x86-64-v3 /
  // Cortex-M7), the sanitize_non_finite bit_cast barrier in Stage 0 can alter
  // FMA contraction by a few ULPs (~1e-7) across the 4-stage IIR cascade.
  for (size_t i = 0U; i < input.size(); ++i) {
    EXPECT_NEAR(out_finite[i].l, out_sanitized[i].l, 1e-6f);
    EXPECT_NEAR(out_finite[i].r, out_sanitized[i].r, 1e-6f);
  }
}

} // namespace
} // namespace clak2::dsp

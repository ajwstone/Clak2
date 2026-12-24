#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/fast_math.hpp"
#include "clak2/dsp/sample_conversion.hpp"
#include "clak2/dsp/simple_dsp_pipeline.hpp"

namespace clak2::dsp {
namespace {

TEST(SimpleDspPipelineTest, DcBlockerAttenuatesDcAndPassesAc) {
  DcBlocker blocker;
  blocker.Reset();

  // Feed constant DC offset for 1 second @ 48 kHz; state settles near +0.5f
  // (float32 rounding stalls within ~1e-4f of DC target).
  StereoFrame last_dc{};
  for (size_t i = 0U; i < 48'000U; ++i) {
    last_dc = blocker.Process(StereoFrame{.l = 0.5f, .r = -0.25f});
  }
  EXPECT_LT(std::fabs(last_dc.l), 0.001f);
  EXPECT_LT(std::fabs(last_dc.r), 0.001f);

  // Reset and verify a 1 kHz AC sine wave passes with negligible attenuation.
  blocker.Reset();
  constexpr float kTwoPi = 6.28318530717958647692f;
  constexpr float kStep = kTwoPi * 1000.0f / 48000.0f;
  float peak_l = 0.0f;
  float peak_r = 0.0f;
  for (size_t i = 0U; i < 960U; ++i) {
    const float s = 0.5f * std::sin(kStep * static_cast<float>(i));
    const StereoFrame out = blocker.Process(StereoFrame{.l = s, .r = -s});
    if (i >= 912U) {
      peak_l = std::max(peak_l, std::fabs(out.l));
      peak_r = std::max(peak_r, std::fabs(out.r));
    }
  }
  EXPECT_GT(peak_l, 0.49f);
  EXPECT_GT(peak_r, 0.49f);
}

TEST(SimpleDspPipelineTest, DcBlockerSanitizesNonFiniteWithoutPoisoning) {
  DcBlocker blocker;
  blocker.Reset();

  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  const StereoFrame out1 =
      blocker.Process(StereoFrame{.l = qnan, .r = pos_inf});
  EXPECT_TRUE(fast_math::is_finite(out1.l));
  EXPECT_TRUE(fast_math::is_finite(out1.r));
  EXPECT_FLOAT_EQ(out1.l, 0.0f);
  EXPECT_FLOAT_EQ(out1.r, 0.0f);

  const StereoFrame out2 =
      blocker.Process(StereoFrame{.l = neg_inf, .r = qnan});
  EXPECT_TRUE(fast_math::is_finite(out2.l));
  EXPECT_TRUE(fast_math::is_finite(out2.r));
  EXPECT_FLOAT_EQ(out2.l, 0.0f);
  EXPECT_FLOAT_EQ(out2.r, 0.0f);

  const StereoFrame clean =
      blocker.Process(StereoFrame{.l = 0.25f, .r = -0.25f});
  EXPECT_TRUE(fast_math::is_finite(clean.l));
  EXPECT_TRUE(fast_math::is_finite(clean.r));
  EXPECT_LT(std::fabs(clean.l - (0.25f * DcBlocker::kAlpha)), 1e-6f);
  EXPECT_LT(std::fabs(clean.r - (-0.25f * DcBlocker::kAlpha)), 1e-6f);
}

TEST(SimpleDspPipelineTest, ExactQ31AndZeroOutput) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  std::array<StereoFrame, 4> zero_frames{};
  std::array<SampleQ31, 8> out_pcm{};
  out_pcm.fill(0x55555555);

  pipeline.ProcessToQ31(zero_frames, zero_frames.size(), out_pcm);
  EXPECT_FALSE(pipeline.IsInUnderrun());
  for (const SampleQ31 s : out_pcm) {
    EXPECT_EQ(s, 0);
  }

  pipeline.Reset();
  std::array<StereoFrame, 1> single_frame{StereoFrame{.l = 0.5f, .r = -0.5f}};
  std::array<SampleQ31, 2> single_pcm{};
  pipeline.ProcessToQ31(single_frame, 1U, single_pcm);

  const float expected_l = 0.5f - (DcBlocker::kOneMinusAlpha * 0.5f);
  const float expected_r = -0.5f - (DcBlocker::kOneMinusAlpha * -0.5f);
  EXPECT_EQ(single_pcm[0], I2sQ31OutputFormatter::FormatSample(expected_l));
  EXPECT_EQ(single_pcm[1], I2sQ31OutputFormatter::FormatSample(expected_r));
  EXPECT_FALSE(pipeline.IsInUnderrun());
}

TEST(SimpleDspPipelineTest, HardSaturationAndNonFiniteFlush) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  // 1. Hard saturation check with out-of-range finite inputs.
  std::array<StereoFrame, 2> sat_frames{
      StereoFrame{.l = 2.0f, .r = -2.0f},
      StereoFrame{.l = 0.25f, .r = -0.25f},
  };
  std::array<SampleQ31, 4> sat_pcm{};
  sat_pcm.fill(-1);
  pipeline.ProcessToQ31(sat_frames, sat_frames.size(), sat_pcm);
  EXPECT_EQ(sat_pcm[0], 2147483520);
  EXPECT_EQ(sat_pcm[1], -2147483648);
  EXPECT_GT(sat_pcm[2], 0);
  EXPECT_LT(sat_pcm[3], 0);
  EXPECT_FALSE(pipeline.IsInUnderrun());

  // 2. Non-finite inputs from clean state flush strictly to 0 and never poison
  // subsequent finite samples.
  pipeline.Reset();
  std::array<StereoFrame, 4> frames{
      StereoFrame{.l = qnan, .r = pos_inf},
      StereoFrame{.l = neg_inf, .r = qnan},
      StereoFrame{.l = 0.25f, .r = -0.25f},
      StereoFrame{.l = 0.25f, .r = -0.25f},
  };
  std::array<SampleQ31, 8> out_pcm{};
  out_pcm.fill(-1);

  pipeline.ProcessToQ31(frames, frames.size(), out_pcm);

  EXPECT_EQ(out_pcm[0], 0);
  EXPECT_EQ(out_pcm[1], 0);
  EXPECT_EQ(out_pcm[2], 0);
  EXPECT_EQ(out_pcm[3], 0);
  EXPECT_GT(out_pcm[4], 0);
  EXPECT_LT(out_pcm[5], 0);
  EXPECT_GT(out_pcm[6], 0);
  EXPECT_LT(out_pcm[7], 0);
  EXPECT_FALSE(pipeline.IsInUnderrun());
}

TEST(SimpleDspPipelineTest, PartialBufferUnderrunTapersAndZeroFills) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  std::array<StereoFrame, 16> frames{};
  for (size_t i = 0U; i < 4U; ++i) {
    frames[i] = StereoFrame{.l = 0.5f, .r = -0.5f};
  }
  for (size_t i = 4U; i < 16U; ++i) {
    frames[i] = StereoFrame{.l = 0.9f, .r = -0.9f};
  }

  std::array<SampleQ31, 32> out_pcm{};
  out_pcm.fill(123456);

  pipeline.ProcessToQ31(frames, 4U, out_pcm);

  EXPECT_TRUE(pipeline.IsInUnderrun());

  // Frames 4..7 must monotonically taper down from frame 3 toward 0.
  EXPECT_GT(out_pcm[6], out_pcm[8]);
  EXPECT_GT(out_pcm[8], out_pcm[10]);
  EXPECT_GT(out_pcm[10], out_pcm[12]);
  EXPECT_GT(out_pcm[12], out_pcm[14]);
  EXPECT_GT(out_pcm[14], 0);

  EXPECT_LT(out_pcm[7], out_pcm[9]);
  EXPECT_LT(out_pcm[9], out_pcm[11]);
  EXPECT_LT(out_pcm[11], out_pcm[13]);
  EXPECT_LT(out_pcm[13], out_pcm[15]);
  EXPECT_LT(out_pcm[15], 0);

  // Frames 8..15 must be exact zero-fill silence.
  for (size_t i = 16U; i < 32U; ++i) {
    EXPECT_EQ(out_pcm[i], 0);
  }
}

TEST(SimpleDspPipelineTest,
     FullEmptyUnderrunTapersOnceThenPureSilenceAndRecovers) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  // Active block establishes a non-zero last_output_frame_.
  std::array<StereoFrame, 16> active_frames{};
  active_frames.fill(StereoFrame{.l = 0.5f, .r = -0.5f});
  std::array<SampleQ31, 32> out_pcm{};
  pipeline.ProcessToQ31(active_frames, active_frames.size(), out_pcm);
  EXPECT_FALSE(pipeline.IsInUnderrun());
  EXPECT_GT(pipeline.GetLastOutputFrame().l, 0.4f);
  EXPECT_LT(pipeline.GetLastOutputFrame().r, -0.4f);

  // Immediate empty underrun (valid_frames = 0): tapers 4 frames to 0.
  std::array<StereoFrame, 16> empty_frames{};
  empty_frames.fill(StereoFrame{.l = 0.8f, .r = -0.8f});
  out_pcm.fill(999);
  pipeline.ProcessToQ31(empty_frames, 0U, out_pcm);

  EXPECT_TRUE(pipeline.IsInUnderrun());
  EXPECT_GT(out_pcm[0], out_pcm[2]);
  EXPECT_GT(out_pcm[2], out_pcm[4]);
  EXPECT_GT(out_pcm[4], out_pcm[6]);
  EXPECT_GT(out_pcm[6], 0);

  EXPECT_LT(out_pcm[1], out_pcm[3]);
  EXPECT_LT(out_pcm[3], out_pcm[5]);
  EXPECT_LT(out_pcm[5], out_pcm[7]);
  EXPECT_LT(out_pcm[7], 0);

  for (size_t i = 8U; i < 32U; ++i) {
    EXPECT_EQ(out_pcm[i], 0);
  }

  // Subsequent empty underrun outputs pure zero silence with no clicks.
  empty_frames.fill(StereoFrame{.l = 0.8f, .r = -0.8f});
  out_pcm.fill(999);
  pipeline.ProcessToQ31(empty_frames, 0U, out_pcm);
  EXPECT_TRUE(pipeline.IsInUnderrun());
  for (const SampleQ31 s : out_pcm) {
    EXPECT_EQ(s, 0);
  }

  // Recovery after underrun clears IsInUnderrun().
  active_frames.fill(StereoFrame{.l = 0.25f, .r = -0.25f});
  pipeline.ProcessToQ31(active_frames, active_frames.size(), out_pcm);
  EXPECT_FALSE(pipeline.IsInUnderrun());
  EXPECT_GT(out_pcm[0], 0);
  EXPECT_LT(out_pcm[1], 0);
}

TEST(SimpleDspPipelineTest, ZeroLengthSpansReturnSafelyWithoutTouchingMemory) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  std::array<SampleQ31, 4> sentinel_pcm{0x11111111, 0x22222222, 0x33333333,
                                        0x44444444};
  pipeline.ProcessToQ31(std::span<StereoFrame>{}, 0U, sentinel_pcm);
  EXPECT_EQ(sentinel_pcm[0], 0x11111111);
  EXPECT_EQ(sentinel_pcm[1], 0x22222222);
  EXPECT_EQ(sentinel_pcm[2], 0x33333333);
  EXPECT_EQ(sentinel_pcm[3], 0x44444444);

  std::array<StereoFrame, 2> sentinel_frames{
      StereoFrame{.l = 0.5f, .r = -0.5f},
      StereoFrame{.l = 0.25f, .r = -0.25f},
  };
  pipeline.ProcessToQ31(sentinel_frames, 2U, std::span<SampleQ31>{});
  EXPECT_FLOAT_EQ(sentinel_frames[0].l, 0.5f);
  EXPECT_FLOAT_EQ(sentinel_frames[0].r, -0.5f);
  EXPECT_FLOAT_EQ(sentinel_frames[1].l, 0.25f);
  EXPECT_FLOAT_EQ(sentinel_frames[1].r, -0.25f);

  std::array<SampleQ31, 1> short_pcm{0x77777777};
  pipeline.ProcessToQ31(sentinel_frames, 2U, short_pcm);
  EXPECT_EQ(short_pcm[0], 0x77777777);
  EXPECT_FLOAT_EQ(sentinel_frames[0].l, 0.5f);
  EXPECT_FLOAT_EQ(sentinel_frames[1].r, -0.25f);

  pipeline.ProcessToQ31(std::span<StereoFrame>{}, 0U, std::span<SampleQ31>{});
  EXPECT_FALSE(pipeline.IsInUnderrun());
}

TEST(SimpleDspPipelineTest, UnpackAndProcess24BitPackedFullBuffer) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  // 2 stereo frames of 24-bit packed LE:
  // Frame 0: L = +0.5 (0x400000 -> 00 00 40), R = -0.5 (0xC00000 -> 00 00 C0)
  // Frame 1: L = +0.25 (0x200000 -> 00 00 20), R = -0.25 (0xE00000 -> 00 00 E0)
  const std::array<uint8_t, 12> raw_pcm{
      0x00U, 0x00U, 0x40U, 0x00U, 0x00U, 0xC0U,
      0x00U, 0x00U, 0x20U, 0x00U, 0x00U, 0xE0U,
  };
  std::array<StereoFrame, 2> tile{};
  std::array<SampleQ31, 4> out_pcm{};

  const size_t valid = pipeline.UnpackAndProcessToQ31(
      raw_pcm, AudioFormat::kPcm24BitPacked, tile, out_pcm);
  EXPECT_EQ(valid, 2U);
  EXPECT_FALSE(pipeline.IsInUnderrun());

  // Compare against reference unpack + ProcessToQ31 path.
  SimpleDspPipeline ref_pipeline;
  ref_pipeline.Reset();
  std::array<StereoFrame, 2> ref_tile{};
  std::array<SampleQ31, 4> ref_pcm{};
  const size_t ref_valid =
      Pcm24BitPackedInputFormatter::UnpackStereoToFloat(raw_pcm, ref_tile);
  ref_pipeline.ProcessToQ31(ref_tile, ref_valid, ref_pcm);

  EXPECT_EQ(out_pcm, ref_pcm);
}

TEST(SimpleDspPipelineTest, UnpackAndProcess16BitFullBuffer) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  // 2 stereo frames of 16-bit LE:
  // Frame 0: L = +16384 (0x4000), R = -16384 (0xC000)
  // Frame 1: L = +8192 (0x2000), R = -8192 (0xE000)
  const std::array<uint8_t, 8> raw_pcm{
      0x00U, 0x40U, 0x00U, 0xC0U, 0x00U, 0x20U, 0x00U, 0xE0U,
  };
  std::array<StereoFrame, 2> tile{};
  std::array<SampleQ31, 4> out_pcm{};

  const size_t valid = pipeline.UnpackAndProcessToQ31(
      raw_pcm, AudioFormat::kPcm16Bit, tile, out_pcm);
  EXPECT_EQ(valid, 2U);
  EXPECT_FALSE(pipeline.IsInUnderrun());

  SimpleDspPipeline ref_pipeline;
  ref_pipeline.Reset();
  std::array<StereoFrame, 2> ref_tile{};
  std::array<SampleQ31, 4> ref_pcm{};
  const size_t ref_valid =
      Pcm16BitInputFormatter::UnpackStereoToFloat(raw_pcm, ref_tile);
  ref_pipeline.ProcessToQ31(ref_tile, ref_valid, ref_pcm);

  EXPECT_EQ(out_pcm, ref_pcm);
}

TEST(SimpleDspPipelineTest, UnpackAndProcessPartialBufferUnderrunTapers) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  // 2 valid 24-bit packed frames into a 10-frame target buffer.
  const std::array<uint8_t, 12> raw_pcm{
      0x00U, 0x00U, 0x40U, 0x00U, 0x00U, 0xC0U,
      0x00U, 0x00U, 0x40U, 0x00U, 0x00U, 0xC0U,
  };
  std::array<StereoFrame, 10> tile{};
  std::array<SampleQ31, 20> out_pcm{};
  out_pcm.fill(123456);

  const size_t valid = pipeline.UnpackAndProcessToQ31(
      raw_pcm, AudioFormat::kPcm24BitPacked, tile, out_pcm);
  EXPECT_EQ(valid, 2U);
  EXPECT_TRUE(pipeline.IsInUnderrun());

  // Frames 2..5 taper monotonically toward 0.
  EXPECT_GT(out_pcm[2], out_pcm[4]);
  EXPECT_GT(out_pcm[4], out_pcm[6]);
  EXPECT_GT(out_pcm[6], out_pcm[8]);
  EXPECT_GT(out_pcm[8], out_pcm[10]);
  EXPECT_GT(out_pcm[10], 0);

  EXPECT_LT(out_pcm[3], out_pcm[5]);
  EXPECT_LT(out_pcm[5], out_pcm[7]);
  EXPECT_LT(out_pcm[7], out_pcm[9]);
  EXPECT_LT(out_pcm[9], out_pcm[11]);
  EXPECT_LT(out_pcm[11], 0);

  // Frames 6..9 are exact zero-fill silence.
  for (size_t i = 12U; i < 20U; ++i) {
    EXPECT_EQ(out_pcm[i], 0);
  }
}

TEST(SimpleDspPipelineTest, UnpackAndProcessEmptyAndZeroLengthBounds) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  // Empty raw_pcm outputs silence and marks underrun.
  std::array<StereoFrame, 4> tile{};
  tile.fill(StereoFrame{.l = 0.5f, .r = -0.5f});
  std::array<SampleQ31, 8> out_pcm{};
  out_pcm.fill(999);
  const size_t empty_valid = pipeline.UnpackAndProcessToQ31(
      std::span<const uint8_t>{}, AudioFormat::kPcm24BitPacked, tile, out_pcm);
  EXPECT_EQ(empty_valid, 0U);
  EXPECT_TRUE(pipeline.IsInUnderrun());
  for (const SampleQ31 s : out_pcm) {
    EXPECT_EQ(s, 0);
  }

  // Zero-length tile_frames leaves out_pcm untouched.
  pipeline.Reset();
  const std::array<uint8_t, 8> raw_16{0x00U, 0x40U, 0x00U, 0xC0U,
                                      0x00U, 0x40U, 0x00U, 0xC0U};
  std::array<SampleQ31, 4> sentinel_pcm{0x11111111, 0x22222222, 0x33333333,
                                        0x44444444};
  EXPECT_EQ(pipeline.UnpackAndProcessToQ31(raw_16, AudioFormat::kPcm16Bit,
                                           std::span<StereoFrame>{},
                                           sentinel_pcm),
            0U);
  EXPECT_EQ(sentinel_pcm[0], 0x11111111);
  EXPECT_EQ(sentinel_pcm[3], 0x44444444);

  // Zero-length / 1-sample out_pcm leaves tile untouched.
  std::array<StereoFrame, 2> sentinel_tile{
      StereoFrame{.l = 0.5f, .r = -0.5f},
      StereoFrame{.l = 0.25f, .r = -0.25f},
  };
  EXPECT_EQ(pipeline.UnpackAndProcessToQ31(raw_16, AudioFormat::kPcm16Bit,
                                           sentinel_tile,
                                           std::span<SampleQ31>{}),
            0U);
  std::array<SampleQ31, 1> short_pcm{0x77777777};
  EXPECT_EQ(pipeline.UnpackAndProcessToQ31(raw_16, AudioFormat::kPcm16Bit,
                                           sentinel_tile, short_pcm),
            0U);
  EXPECT_EQ(short_pcm[0], 0x77777777);
  EXPECT_FLOAT_EQ(sentinel_tile[0].l, 0.5f);
  EXPECT_FLOAT_EQ(sentinel_tile[1].r, -0.25f);
  EXPECT_FALSE(pipeline.IsInUnderrun());
}

TEST(SimpleDspPipelineTest, DcBlockerCoeffsScaleAcross48kAnd96k) {
  const DcBlockerCoeffs c48 = ComputeDcBlockerCoeffs(48'000.0f);
  const DcBlockerCoeffs c96 = ComputeDcBlockerCoeffs(96'000.0f);

  EXPECT_GT(c96.alpha, c48.alpha);
  EXPECT_LT(c96.one_minus_alpha, c48.one_minus_alpha);
  EXPECT_NEAR(c48.alpha + c48.one_minus_alpha, 1.0f, 1e-6f);
  EXPECT_NEAR(c96.alpha + c96.one_minus_alpha, 1.0f, 1e-6f);

  // At half the cutoff-relative rate, 2x samples at 96 kHz should match 1x at
  // 48 kHz closely.
  DcBlocker b48;
  DcBlocker b96;
  std::array<StereoFrame, 4800> tile48{};
  std::array<StereoFrame, 9600> tile96{};
  tile48.fill(StereoFrame{.l = 0.5f, .r = -0.5f});
  tile96.fill(StereoFrame{.l = 0.5f, .r = -0.5f});
  b48.ProcessBlock(tile48, c48.alpha, c48.one_minus_alpha);
  b96.ProcessBlock(tile96, c96.alpha, c96.one_minus_alpha);
  EXPECT_NEAR(tile48.back().l, tile96.back().l, 0.005f);
  EXPECT_NEAR(tile48.back().r, tile96.back().r, 0.005f);

  // Invalid rates fall back to default alpha/one_minus_alpha.
  const DcBlockerCoeffs c_zero = ComputeDcBlockerCoeffs(0.0f);
  const DcBlockerCoeffs c_neg = ComputeDcBlockerCoeffs(-48'000.0f);
  const DcBlockerCoeffs c_nan =
      ComputeDcBlockerCoeffs(std::numeric_limits<float>::quiet_NaN());
  EXPECT_FLOAT_EQ(c_zero.alpha, DcBlocker::kAlpha);
  EXPECT_FLOAT_EQ(c_neg.alpha, DcBlocker::kAlpha);
  EXPECT_FLOAT_EQ(c_nan.alpha, DcBlocker::kAlpha);
}

TEST(SimpleDspPipelineTest, MakeBuildDefaultDspConfigIsBypassOnHost) {
  const DspConfig cfg = MakeBuildDefaultDspConfig();
  EXPECT_FALSE(cfg.crossfeed.enabled);
  EXPECT_FALSE(cfg.soft_clipper.enabled);
}

TEST(SimpleDspPipelineTest, DoubleBufferedConfigSwapAndSampleRateUpdate) {
  SimpleDspPipeline pipeline;
  pipeline.Reset();

  EXPECT_EQ(pipeline.GetSampleRateHz(), kAudioSampleRate48k);
  EXPECT_FALSE(pipeline.GetConfig().crossfeed.enabled);
  EXPECT_FALSE(pipeline.GetConfig().soft_clipper.enabled);

  // Ignore invalid zero sample rate.
  pipeline.SetSampleRate(0U);
  EXPECT_EQ(pipeline.GetSampleRateHz(), kAudioSampleRate48k);

  // 1. Bypass block: L-only signal leaves R strictly at 0.
  std::array<StereoFrame, 96> bypass_frames{};
  bypass_frames.fill(StereoFrame{.l = 0.5f, .r = 0.0f});
  std::array<SampleQ31, 192> bypass_pcm{};
  pipeline.ProcessToQ31(bypass_frames, bypass_frames.size(), bypass_pcm);
  EXPECT_GT(bypass_pcm[190], 0);
  EXPECT_EQ(bypass_pcm[191], 0);

  // 2. Swap to BS2B Default + SoftClipper @ 96 kHz via Configure().
  const DspConfig active_cfg{
      .crossfeed = MakeBs2bPreset(CrossfeedPreset::kDefault),
      .soft_clipper = SoftClipperParams{.enabled = true},
  };
  pipeline.Configure(kAudioSampleRate96k, active_cfg);
  EXPECT_EQ(pipeline.GetSampleRateHz(), kAudioSampleRate96k);
  EXPECT_EQ(pipeline.GetConfig(), active_cfg);

  // Configure with 0 sample rate preserves previous 96 kHz rate.
  pipeline.Configure(0U, active_cfg);
  EXPECT_EQ(pipeline.GetSampleRateHz(), kAudioSampleRate96k);

  // Run steady-state L-only signal: crossfeed produces non-zero R bleed and
  // soft clipper bounds full-scale overs below 0 dBFS.
  std::array<StereoFrame, 96> dsp_frames{};
  std::array<SampleQ31, 192> dsp_pcm{};
  pipeline.Reset();
  dsp_frames.fill(StereoFrame{.l = 1.5f, .r = 0.0f});
  pipeline.ProcessToQ31(dsp_frames, dsp_frames.size(), dsp_pcm);
  EXPECT_GT(dsp_pcm[191], 0);
  const SampleQ31 max_clipped =
      I2sQ31OutputFormatter::FormatSample(kDefaultSoftClipCeiling);
  EXPECT_LE(dsp_pcm[0], max_clipped);
  EXPECT_LE(dsp_pcm[190], max_clipped);

  // 3. Swap back to bypass via SetConfig() and sample rate to 48 kHz.
  pipeline.SetConfig(DspConfig{});
  pipeline.SetSampleRate(kAudioSampleRate48k);
  EXPECT_EQ(pipeline.GetSampleRateHz(), kAudioSampleRate48k);
  EXPECT_FALSE(pipeline.GetConfig().crossfeed.enabled);
  EXPECT_FALSE(pipeline.GetConfig().soft_clipper.enabled);

  pipeline.Reset();
  bypass_frames.fill(StereoFrame{.l = 0.5f, .r = 0.0f});
  pipeline.ProcessToQ31(bypass_frames, bypass_frames.size(), bypass_pcm);
  EXPECT_EQ(bypass_pcm[191], 0);
}

TEST(SimpleDspPipelineTest, ActiveStagesComposeCleanlyWithUnderrunTaper) {
  SimpleDspPipeline pipeline;
  pipeline.Configure(kAudioSampleRate48k,
                     DspConfig{
                         .crossfeed = MakeBs2bPreset(CrossfeedPreset::kCMoy),
                         .soft_clipper = SoftClipperParams{.enabled = true},
                     });
  pipeline.Reset();

  std::array<StereoFrame, 16> frames{};
  frames.fill(StereoFrame{.l = 1.2f, .r = 0.0f});
  std::array<SampleQ31, 32> out_pcm{};
  out_pcm.fill(999);

  pipeline.ProcessToQ31(frames, 4U, out_pcm);
  EXPECT_TRUE(pipeline.IsInUnderrun());
  // Valid frames produce crossfeed bleed on R and stay clamped by soft clipper.
  const SampleQ31 max_clipped =
      I2sQ31OutputFormatter::FormatSample(kDefaultSoftClipCeiling);
  EXPECT_LE(out_pcm[0], max_clipped);
  EXPECT_GT(out_pcm[7], 0);
  // Frames 4..7 taper monotonically to 0 on both channels.
  EXPECT_GT(out_pcm[6], out_pcm[8]);
  EXPECT_GT(out_pcm[8], out_pcm[10]);
  EXPECT_GT(out_pcm[10], out_pcm[12]);
  EXPECT_GT(out_pcm[12], out_pcm[14]);
  EXPECT_GT(out_pcm[14], 0);
  // Frames 8..15 are exact silence.
  for (size_t i = 16U; i < 32U; ++i) {
    EXPECT_EQ(out_pcm[i], 0);
  }
}

TEST(SimpleDspPipelineTest, FusedPathMatchesSequentialAndSingleStageModes) {
  constexpr size_t kFrames = 64U;
  std::array<StereoFrame, kFrames> input{};
  for (size_t i = 0U; i < kFrames; ++i) {
    const float t = static_cast<float>(i) / 48'000.0f;
    input[i] = StereoFrame{
        .l = 1.25f * std::sin(2.0f * 3.14159265f * 440.0f * t),
        .r = 0.6f * std::cos(2.0f * 3.14159265f * 1000.0f * t),
    };
  }

  // Reference sequential execution (DcBlocker -> Bs2bCrossfeed -> SoftClipper).
  const DcBlockerCoeffs dc_c = ComputeDcBlockerCoeffs(48'000.0f);
  const Bs2bParams cf_p = MakeBs2bPreset(CrossfeedPreset::kDefault);
  const Bs2bCoeffs cf_c = ComputeBs2bCoeffs(cf_p, 48'000.0f);
  const SoftClipperParams sc_p{.enabled = true};
  const SoftClipperCoeffs sc_c = ComputeSoftClipperCoeffs(sc_p);

  std::array<StereoFrame, kFrames> seq_frames = input;
  DcBlocker seq_dc;
  Bs2bCrossfeed seq_cf;
  seq_dc.ProcessBlock(seq_frames, dc_c.alpha, dc_c.one_minus_alpha);
  seq_cf.ProcessBlock(seq_frames, cf_c);
  SoftClipper::ProcessBlock(seq_frames, sc_c);

  // Fused pipeline path must match sequential stages within 1e-6f.
  SimpleDspPipeline fused;
  fused.Configure(kAudioSampleRate48k,
                  DspConfig{.crossfeed = cf_p, .soft_clipper = sc_p});
  fused.Reset();
  std::array<StereoFrame, kFrames> fused_frames = input;
  std::array<SampleQ31, kFrames * 2U> fused_pcm{};
  fused.ProcessToQ31(fused_frames, kFrames, fused_pcm);
  for (size_t i = 0U; i < kFrames; ++i) {
    EXPECT_NEAR(fused_frames[i].l, seq_frames[i].l, 1e-6f);
    EXPECT_NEAR(fused_frames[i].r, seq_frames[i].r, 1e-6f);
  }

  // Crossfeed-only mode.
  std::array<StereoFrame, kFrames> cf_only_seq = input;
  DcBlocker cf_dc;
  Bs2bCrossfeed cf_stage;
  cf_dc.ProcessBlock(cf_only_seq, dc_c.alpha, dc_c.one_minus_alpha);
  cf_stage.ProcessBlockFinite(cf_only_seq, cf_c);
  SimpleDspPipeline cf_only;
  cf_only.Configure(kAudioSampleRate48k,
                    DspConfig{.crossfeed = cf_p, .soft_clipper = {}});
  cf_only.Reset();
  std::array<StereoFrame, kFrames> cf_only_frames = input;
  std::array<SampleQ31, kFrames * 2U> cf_only_pcm{};
  cf_only.ProcessToQ31(cf_only_frames, kFrames, cf_only_pcm);
  for (size_t i = 0U; i < kFrames; ++i) {
    EXPECT_NEAR(cf_only_frames[i].l, cf_only_seq[i].l, 1e-6f);
    EXPECT_NEAR(cf_only_frames[i].r, cf_only_seq[i].r, 1e-6f);
  }

  // Soft-clipper-only mode.
  std::array<StereoFrame, kFrames> sc_only_seq = input;
  DcBlocker sc_dc;
  sc_dc.ProcessBlock(sc_only_seq, dc_c.alpha, dc_c.one_minus_alpha);
  SoftClipper::ProcessBlockFinite(sc_only_seq, sc_c);
  SimpleDspPipeline sc_only;
  sc_only.Configure(kAudioSampleRate48k,
                    DspConfig{.crossfeed = {}, .soft_clipper = sc_p});
  sc_only.Reset();
  std::array<StereoFrame, kFrames> sc_only_frames = input;
  std::array<SampleQ31, kFrames * 2U> sc_only_pcm{};
  sc_only.ProcessToQ31(sc_only_frames, kFrames, sc_only_pcm);
  for (size_t i = 0U; i < kFrames; ++i) {
    EXPECT_NEAR(sc_only_frames[i].l, sc_only_seq[i].l, 1e-6f);
    EXPECT_NEAR(sc_only_frames[i].r, sc_only_seq[i].r, 1e-6f);
  }
}

TEST(SimpleDspPipelineTest, FullFourStagePipelineWithSvfEq) {
  SimpleDspPipeline pipeline;
  DspConfig cfg{
      .eq =
          SvfEqParams<kMaxSvfEqBands>{
              .enabled = true,
              .preamp_db = -6.0f,
          },
      .crossfeed = MakeBs2bPreset(CrossfeedPreset::kDefault),
      .soft_clipper = SoftClipperParams{.enabled = true},
  };
  cfg.eq.bands[0] = SvfBandParams{
      .type = SvfFilterType::kBell,
      .freq_hz = 1000.0f,
      .q = 1.41f,
      .gain_db = 6.0f,
  };
  pipeline.Configure(kAudioSampleRate48k, cfg);
  pipeline.Reset();

  std::array<StereoFrame, 96> frames{};
  for (size_t i = 0U; i < frames.size(); ++i) {
    const float t = static_cast<float>(i) / 48'000.0f;
    frames[i] = StereoFrame{
        .l = 0.8f * std::sin(2.0f * 3.14159265f * 1000.0f * t),
        .r = 0.0f,
    };
  }
  std::array<SampleQ31, 192> out_pcm{};
  pipeline.ProcessToQ31(frames, frames.size(), out_pcm);
  EXPECT_FALSE(pipeline.IsInUnderrun());
  EXPECT_NE(out_pcm[190], 0);
  EXPECT_NE(out_pcm[191], 0);
}

} // namespace
} // namespace clak2::dsp

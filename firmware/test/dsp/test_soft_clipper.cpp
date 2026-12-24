#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/audio_tile.hpp"
#include "clak2/dsp/fast_math.hpp"
#include "clak2/dsp/soft_clipper.hpp"

namespace clak2::dsp {
namespace {

TEST(SoftClipperTest, ComputeCoeffsEdgeCasesAndSanitization) {
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  // Disabled clipper ignores parameters and sets enabled = false.
  const SoftClipperCoeffs disabled = ComputeSoftClipperCoeffs(
      SoftClipperParams{.enabled = false, .threshold = 0.5f, .ceiling = 0.9f});
  EXPECT_FALSE(disabled.enabled);

  // NaN / Inf parameters fall back safely to finite defaults.
  const SoftClipperCoeffs nan_all = ComputeSoftClipperCoeffs(
      SoftClipperParams{.enabled = true, .threshold = qnan, .ceiling = qnan});
  EXPECT_TRUE(nan_all.enabled);
  EXPECT_FLOAT_EQ(nan_all.threshold, kDefaultSoftClipThreshold);
  EXPECT_FLOAT_EQ(nan_all.headroom,
                  kDefaultSoftClipCeiling - kDefaultSoftClipThreshold);
  EXPECT_TRUE(fast_math::is_finite(nan_all.inv_knee_width));

  const SoftClipperCoeffs inf_all = ComputeSoftClipperCoeffs(SoftClipperParams{
      .enabled = true, .threshold = neg_inf, .ceiling = pos_inf});
  EXPECT_TRUE(inf_all.enabled);
  EXPECT_FLOAT_EQ(inf_all.threshold, kDefaultSoftClipThreshold);
  EXPECT_FLOAT_EQ(inf_all.headroom,
                  kDefaultSoftClipCeiling - kDefaultSoftClipThreshold);
  EXPECT_TRUE(fast_math::is_finite(inf_all.inv_knee_width));

  // threshold >= ceiling clamps threshold to ceiling - kMinSoftClipHeadroom.
  const SoftClipperCoeffs eq_thresh = ComputeSoftClipperCoeffs(
      SoftClipperParams{.enabled = true, .threshold = 0.90f, .ceiling = 0.90f});
  EXPECT_TRUE(eq_thresh.enabled);
  EXPECT_FLOAT_EQ(eq_thresh.threshold, 0.90f - kMinSoftClipHeadroom);
  EXPECT_GE(eq_thresh.headroom, kMinSoftClipHeadroom * 0.99f);
  EXPECT_TRUE(fast_math::is_finite(eq_thresh.inv_knee_width));

  const SoftClipperCoeffs gt_thresh = ComputeSoftClipperCoeffs(
      SoftClipperParams{.enabled = true, .threshold = 0.99f, .ceiling = 0.80f});
  EXPECT_TRUE(gt_thresh.enabled);
  EXPECT_FLOAT_EQ(gt_thresh.threshold, 0.80f - kMinSoftClipHeadroom);
  EXPECT_GT(gt_thresh.headroom, 0.0f);
  EXPECT_TRUE(fast_math::is_finite(gt_thresh.inv_knee_width));

  // ceiling > 1.0f clamps to 1.0f.
  const SoftClipperCoeffs ceil_high = ComputeSoftClipperCoeffs(
      SoftClipperParams{.enabled = true, .threshold = 0.8f, .ceiling = 2.5f});
  EXPECT_TRUE(ceil_high.enabled);
  EXPECT_FLOAT_EQ(ceil_high.threshold, 0.8f);
  EXPECT_FLOAT_EQ(ceil_high.headroom, 1.0f - 0.8f);

  // ceiling <= 0.0f clamps to kMinSoftClipHeadroom, threshold clamps to 0.0f.
  for (const float bad_ceil : {0.0f, -0.5f}) {
    const SoftClipperCoeffs ceil_low =
        ComputeSoftClipperCoeffs(SoftClipperParams{
            .enabled = true, .threshold = 0.5f, .ceiling = bad_ceil});
    EXPECT_TRUE(ceil_low.enabled);
    EXPECT_FLOAT_EQ(ceil_low.threshold, 0.0f);
    EXPECT_FLOAT_EQ(ceil_low.headroom, kMinSoftClipHeadroom);
    EXPECT_TRUE(fast_math::is_finite(ceil_low.inv_knee_width));
  }

  // Negative threshold clamps to 0.0f.
  const SoftClipperCoeffs neg_thresh = ComputeSoftClipperCoeffs(
      SoftClipperParams{.enabled = true, .threshold = -0.25f, .ceiling = 0.9f});
  EXPECT_TRUE(neg_thresh.enabled);
  EXPECT_FLOAT_EQ(neg_thresh.threshold, 0.0f);
  EXPECT_FLOAT_EQ(neg_thresh.headroom, 0.9f);
}

TEST(SoftClipperTest, BypassLeavesTileBitExactUntouched) {
  StereoAudioTile<16> tile;
  auto frames = tile.AllFrames();
  for (size_t i = 0U; i < frames.size(); ++i) {
    const float v = (static_cast<float>(i) - 8.0f) * 0.25f;
    frames[i] = StereoFrame{.l = v, .r = -v * 2.0f};
  }
  frames[0] = StereoFrame{.l = -0.0f, .r = 0.0f};
  frames[1] = StereoFrame{.l = std::numeric_limits<float>::quiet_NaN(),
                          .r = std::numeric_limits<float>::infinity()};

  std::array<uint32_t, 16> before_l{};
  std::array<uint32_t, 16> before_r{};
  for (size_t i = 0U; i < frames.size(); ++i) {
    before_l[i] = std::bit_cast<uint32_t>(frames[i].l);
    before_r[i] = std::bit_cast<uint32_t>(frames[i].r);
  }

  const SoftClipperCoeffs bypass_coeffs =
      ComputeSoftClipperCoeffs(SoftClipperParams{.enabled = false});
  SoftClipper::ProcessBlock(frames, bypass_coeffs);

  for (size_t i = 0U; i < frames.size(); ++i) {
    EXPECT_EQ(std::bit_cast<uint32_t>(frames[i].l), before_l[i]);
    EXPECT_EQ(std::bit_cast<uint32_t>(frames[i].r), before_r[i]);
  }
}

TEST(SoftClipperTest, ExactIdentityBelowKnee) {
  const SoftClipperCoeffs coeffs =
      ComputeSoftClipperCoeffs(SoftClipperParams{.enabled = true});

  constexpr size_t kSteps = 1000U;
  for (size_t i = 0U; i <= kSteps; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(kSteps);
    const float x = -0.841f + (t * 1.682f);
    const float out = SoftClipper::ProcessSample(x, coeffs);
    EXPECT_FLOAT_EQ(out, x);
  }

  // Verify exact threshold endpoints via ProcessBlock as well.
  std::array<StereoFrame, 2> block{
      StereoFrame{.l = -0.841f, .r = 0.841f},
      StereoFrame{.l = -kDefaultSoftClipThreshold,
                  .r = kDefaultSoftClipThreshold},
  };
  SoftClipper::ProcessBlock(block, coeffs);
  EXPECT_FLOAT_EQ(block[0].l, -0.841f);
  EXPECT_FLOAT_EQ(block[0].r, 0.841f);
  EXPECT_FLOAT_EQ(block[1].l, -kDefaultSoftClipThreshold);
  EXPECT_FLOAT_EQ(block[1].r, kDefaultSoftClipThreshold);
}

TEST(SoftClipperTest, OddSymmetryMonotonicityAndC1Smoothness) {
  const SoftClipperCoeffs coeffs =
      ComputeSoftClipperCoeffs(SoftClipperParams{.enabled = true});

  // Odd symmetry and non-decreasing monotonicity across [0.0f, 10.0f].
  float prev_y = -1.0f;
  constexpr size_t kSteps = 10000U;
  for (size_t i = 0U; i <= kSteps; ++i) {
    const float x =
        10.0f * (static_cast<float>(i) / static_cast<float>(kSteps));
    const float y_pos = SoftClipper::ProcessSample(x, coeffs);
    const float y_neg = SoftClipper::ProcessSample(-x, coeffs);
    EXPECT_FLOAT_EQ(y_neg, -y_pos);
    EXPECT_GE(y_pos, prev_y);
    prev_y = y_pos;
  }

  // C1 smoothness at knee entry (threshold) and knee exit (threshold + 1.5*H).
  constexpr float kEps = 5.0e-4f;
  const float x0 = coeffs.threshold;
  const float x1 = coeffs.threshold + (1.5f * coeffs.headroom);

  const float d_left_x0 = (SoftClipper::ProcessSample(x0, coeffs) -
                           SoftClipper::ProcessSample(x0 - kEps, coeffs)) /
                          kEps;
  const float d_right_x0 = (SoftClipper::ProcessSample(x0 + kEps, coeffs) -
                            SoftClipper::ProcessSample(x0, coeffs)) /
                           kEps;
  EXPECT_LT(std::fabs(d_left_x0 - 1.0f), 1.0e-3f);
  EXPECT_LT(std::fabs(d_right_x0 - 1.0f), 1.0e-3f);
  EXPECT_LT(std::fabs(d_left_x0 - d_right_x0), 1.0e-3f);

  const float d_left_x1 = (SoftClipper::ProcessSample(x1, coeffs) -
                           SoftClipper::ProcessSample(x1 - kEps, coeffs)) /
                          kEps;
  const float d_right_x1 = (SoftClipper::ProcessSample(x1 + kEps, coeffs) -
                            SoftClipper::ProcessSample(x1, coeffs)) /
                           kEps;
  EXPECT_LT(std::fabs(d_left_x1), 5.0e-3f);
  EXPECT_LT(std::fabs(d_right_x1), 5.0e-4f);
  EXPECT_LT(std::fabs(d_left_x1 - d_right_x1), 5.0e-3f);
}

TEST(SoftClipperTest, HardCeilingBoundUpTo100) {
  const SoftClipperCoeffs coeffs =
      ComputeSoftClipperCoeffs(SoftClipperParams{.enabled = true});

  constexpr std::array<float, 10> kInputs{
      0.85f, 0.95f, 1.0f, 1.07f, 1.5f, 2.0f, 5.0f, 25.0f, 50.0f, 100.0f,
  };
  for (const float x : kInputs) {
    const float pos = SoftClipper::ProcessSample(x, coeffs);
    const float neg = SoftClipper::ProcessSample(-x, coeffs);
    EXPECT_LE(pos, kDefaultSoftClipCeiling);
    EXPECT_GE(neg, -kDefaultSoftClipCeiling);
    EXPECT_GT(pos, coeffs.threshold);
    EXPECT_LT(neg, -coeffs.threshold);
  }
}

TEST(SoftClipperTest, ConstevalAndConstexprEvaluation) {
  constexpr SoftClipperCoeffs coeffs =
      ComputeSoftClipperCoeffs(SoftClipperParams{.enabled = true});
  constexpr float below = SoftClipper::ProcessSample(0.5f, coeffs);
  constexpr float neg_below = SoftClipper::ProcessSample(-0.5f, coeffs);
  constexpr float knee = SoftClipper::ProcessSample(0.95f, coeffs);
  constexpr float clipped = SoftClipper::ProcessSample(10.0f, coeffs);
  constexpr float neg_clipped = SoftClipper::ProcessSample(-10.0f, coeffs);
  constexpr float nan_out = SoftClipper::ProcessSample(
      std::numeric_limits<float>::quiet_NaN(), coeffs);

  static_assert(below == 0.5f);
  static_assert(neg_below == -0.5f);
  static_assert(knee > coeffs.threshold && knee < kDefaultSoftClipCeiling);
  static_assert(clipped <= kDefaultSoftClipCeiling);
  static_assert(neg_clipped >= -kDefaultSoftClipCeiling &&
                neg_clipped == -clipped);
  static_assert(nan_out == 0.0f);

  constexpr bool block_ok = [&] {
    std::array<StereoFrame, 2> frames{
        StereoFrame{.l = 0.5f, .r = -0.5f},
        StereoFrame{.l = 10.0f, .r = -10.0f},
    };
    SoftClipper::ProcessBlock(frames, coeffs);
    return frames[0].l == 0.5f && frames[0].r == -0.5f &&
           frames[1].l <= kDefaultSoftClipCeiling &&
           frames[1].r >= -kDefaultSoftClipCeiling;
  }();
  static_assert(block_ok);

  EXPECT_FLOAT_EQ(SoftClipper::ProcessSample(0.95f, coeffs), knee);
  EXPECT_FLOAT_EQ(SoftClipper::ProcessSample(10.0f, coeffs), clipped);
  EXPECT_TRUE(block_ok);
}

TEST(SoftClipperTest, NonFiniteSanitizesToZero) {
  const SoftClipperCoeffs coeffs =
      ComputeSoftClipperCoeffs(SoftClipperParams{.enabled = true});

  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float snan = std::numeric_limits<float>::signaling_NaN();
  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;

  EXPECT_FLOAT_EQ(SoftClipper::ProcessSample(qnan, coeffs), 0.0f);
  EXPECT_FLOAT_EQ(SoftClipper::ProcessSample(snan, coeffs), 0.0f);
  EXPECT_FLOAT_EQ(SoftClipper::ProcessSample(pos_inf, coeffs), 0.0f);
  EXPECT_FLOAT_EQ(SoftClipper::ProcessSample(neg_inf, coeffs), 0.0f);

  std::array<StereoFrame, 3> frames{
      StereoFrame{.l = qnan, .r = pos_inf},
      StereoFrame{.l = neg_inf, .r = snan},
      StereoFrame{.l = 0.5f, .r = -5.0f},
  };
  SoftClipper::ProcessBlock(frames, coeffs);
  EXPECT_FLOAT_EQ(frames[0].l, 0.0f);
  EXPECT_FLOAT_EQ(frames[0].r, 0.0f);
  EXPECT_FLOAT_EQ(frames[1].l, 0.0f);
  EXPECT_FLOAT_EQ(frames[1].r, 0.0f);
  EXPECT_FLOAT_EQ(frames[2].l, 0.5f);
  EXPECT_FLOAT_EQ(frames[2].r, -kDefaultSoftClipCeiling);
}

} // namespace
} // namespace clak2::dsp

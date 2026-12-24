#include "clak2/dsp/fast_math.hpp"
#include <gtest/gtest.h>

#include <bit>
#include <limits>

namespace {

TEST(FastMathTest, BitExactIsFiniteAndIsNan) {
  using clak2::dsp::fast_math::is_finite;
  using clak2::dsp::fast_math::is_nan;
  using clak2::dsp::fast_math::sanitize_non_finite;

  EXPECT_TRUE(is_finite(0.0f));
  EXPECT_TRUE(is_finite(-0.0f));
  EXPECT_TRUE(is_finite(1.0f));
  EXPECT_TRUE(is_finite(-1.0f));
  EXPECT_FALSE(is_nan(0.0f));

  const float subnormal = std::bit_cast<float>(0x00000001U);
  EXPECT_TRUE(is_finite(subnormal));
  EXPECT_FALSE(is_nan(subnormal));

  const float pos_inf = std::numeric_limits<float>::infinity();
  const float neg_inf = -pos_inf;
  EXPECT_FALSE(is_finite(pos_inf));
  EXPECT_FALSE(is_finite(neg_inf));
  EXPECT_FALSE(is_nan(pos_inf));

  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float snan = std::numeric_limits<float>::signaling_NaN();
  EXPECT_FALSE(is_finite(qnan));
  EXPECT_FALSE(is_finite(snan));
  EXPECT_TRUE(is_nan(qnan));
  EXPECT_TRUE(is_nan(snan));

  EXPECT_FLOAT_EQ(sanitize_non_finite(1.5f, 0.0f), 1.5f);
  EXPECT_FLOAT_EQ(sanitize_non_finite(qnan, 0.0f), 0.0f);
  EXPECT_FLOAT_EQ(sanitize_non_finite(neg_inf, -1.0f), -1.0f);

  static_assert(is_finite(1.0f));
  static_assert(!is_finite(std::numeric_limits<float>::infinity()));
  static_assert(sanitize_non_finite(1.0f, 0.0f) == 1.0f);
}

} // namespace

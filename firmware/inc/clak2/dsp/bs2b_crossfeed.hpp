#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/fast_math.hpp"

/// @file bs2b_crossfeed.hpp
/// @brief Bauer (BS2B) pure-IIR and 2nd-order delayed-difference ITD headphone
/// crossfeed stage.

namespace clak2::dsp {

/// @brief Standard BS2B / Bauer and delayed-difference ITD headphone crossfeed
/// presets.
enum class CrossfeedPreset : uint8_t {
  kBypass = 0,
  kDefault = 1,
  kCMoy = 2,
  kJMeier = 3,
  kSpeakerItd = 4,
};

/// @brief Delay-line sizing for ITD crossfeed (supports up to ~322 us @ 96 kHz
/// and ~645 us @ 48 kHz).
inline constexpr size_t kBs2bDelayBufferSize = 32U;
inline constexpr size_t kBs2bDelayBufferMask = kBs2bDelayBufferSize - 1U;
inline constexpr uint8_t kBs2bMaxDelaySamples = 31U;
inline constexpr float kBs2bMaxItdUs = 320.0f;

static_assert((kBs2bDelayBufferSize & kBs2bDelayBufferMask) == 0U,
              "BS2B ITD delay buffer size must be a power of two");
static_assert(kBs2bMaxDelaySamples < kBs2bDelayBufferSize,
              "Max ITD delay must fit strictly within delay ring buffer");
static_assert(static_cast<float>(kBs2bMaxDelaySamples) >=
                  (kBs2bMaxItdUs * 1.0e-6f *
                   static_cast<float>(kAudioSampleRate96k)),
              "BS2B ITD delay ring must cover kBs2bMaxItdUs at 96 kHz");

/// @brief User-facing parameters for BS2B pure-IIR or 2nd-order ITD crossfeed.
struct Bs2bParams {
  bool enabled{false};
  float fcut_hz{700.0f};
  float feed_db{4.5f};
  /// @brief Interaural time delay in microseconds (`0.0f` = classic 1st-order
  /// pure-IIR BS2B; `> 0.0f` = 2nd-order critically damped head-shadow LPF +
  /// delayed side-difference ITD cue).
  float itd_us{0.0f};

  [[nodiscard]] constexpr bool
  operator==(const Bs2bParams &) const noexcept = default;
};

/// @brief Returns the canonical preset parameters for BS2B / ITD crossfeed.
[[nodiscard]] constexpr Bs2bParams
MakeBs2bPreset(CrossfeedPreset preset) noexcept {
  switch (preset) {
  case CrossfeedPreset::kBypass:
    return Bs2bParams{.enabled = false, .fcut_hz = 700.0f, .feed_db = 4.5f};
  case CrossfeedPreset::kDefault:
    return Bs2bParams{.enabled = true, .fcut_hz = 700.0f, .feed_db = 4.5f};
  case CrossfeedPreset::kCMoy:
    return Bs2bParams{.enabled = true, .fcut_hz = 700.0f, .feed_db = 6.0f};
  case CrossfeedPreset::kJMeier:
    return Bs2bParams{.enabled = true, .fcut_hz = 650.0f, .feed_db = 9.5f};
  case CrossfeedPreset::kSpeakerItd:
    return Bs2bParams{
        .enabled = true,
        .fcut_hz = 800.0f,
        .feed_db = 4.5f,
        .itd_us = 260.0f,
    };
  }
  return Bs2bParams{.enabled = false, .fcut_hz = 700.0f, .feed_db = 4.5f};
}

/// @brief Precomputed single-precision coefficients for Bs2bCrossfeed.
struct Bs2bCoeffs {
  bool enabled{false};
  float a0{0.0f};
  float b1{0.0f};
  float one_minus_b1{0.0f};
  uint8_t delay_samples{0U};
};

/// @brief Computes complementary 1st-order BS2B or 2nd-order delayed-difference
/// ITD crossfeed coefficients.
///
/// Pure-IIR mode (`itd_us == 0.0f`):
///   `out_L = L + (s_R - s_L)`, `out_R = R - (s_R - s_L)`
/// Delayed-difference ITD mode (`itd_us > 0.0f`):
///   `side = R - L`, 2nd-order critically damped LPF scaled by `g_lo` delayed
///   by `d` samples: `out_L = L + s2[n - d]`, `out_R = R - s2[n - d]`.
/// Both modes guarantee exact `0.000 dB` mono unity (`L == R`) across the
/// full audio spectrum.
[[nodiscard]] inline Bs2bCoeffs
ComputeBs2bCoeffs(Bs2bParams params, float sample_rate_hz) noexcept {
  if (!params.enabled || !fast_math::is_finite(sample_rate_hz) ||
      sample_rate_hz <= 0.0f) {
    return Bs2bCoeffs{};
  }

  constexpr float kMinFcutHz = 300.0f;
  constexpr float kMaxFcutHz = 2000.0f;
  constexpr float kFallbackFcutHz = 700.0f;
  constexpr float kMinFeedDb = 1.0f;
  constexpr float kMaxFeedDb = 15.0f;
  constexpr float kFallbackFeedDb = 4.5f;

  const float fcut = std::clamp(
      fast_math::sanitize_non_finite(params.fcut_hz, kFallbackFcutHz),
      kMinFcutHz, kMaxFcutHz);
  const float feed_db = std::clamp(
      fast_math::sanitize_non_finite(params.feed_db, kFallbackFeedDb),
      kMinFeedDb, kMaxFeedDb);
  const float itd_us = std::clamp(
      fast_math::sanitize_non_finite(params.itd_us, 0.0f), 0.0f, kBs2bMaxItdUs);

  constexpr float kDbToAmplitudeExponent = 1.0f / 20.0f;
  const float ratio = fast_math::exp10f(-feed_db * kDbToAmplitudeExponent);
  const float g_lo = ratio / (1.0f + ratio);
  const float b1 =
      std::expf(-2.0f * std::numbers::pi_v<float> * fcut / sample_rate_hz);
  const float one_minus_b1 = 1.0f - b1;
  const float a0 = g_lo * one_minus_b1;

  uint8_t delay_samples = 0U;
  if (itd_us > 0.0f) {
    const float delay_f = std::roundf(itd_us * 1.0e-6f * sample_rate_hz);
    const auto raw_delay = static_cast<uint32_t>(std::max(delay_f, 1.0f));
    delay_samples = static_cast<uint8_t>(
        std::min(raw_delay, static_cast<uint32_t>(kBs2bMaxDelaySamples)));
  }

  return Bs2bCoeffs{
      .enabled = true,
      .a0 = a0,
      .b1 = b1,
      .one_minus_b1 = one_minus_b1,
      .delay_samples = delay_samples,
  };
}

/// @brief Stateful complementary 1st-order BS2B / 2nd-order ITD crossfeed.
class Bs2bCrossfeed {
public:
  using Params = Bs2bParams;
  using Coeffs = Bs2bCoeffs;

  [[nodiscard]] static Bs2bCoeffs ComputeCoeffs(const Params &params,
                                                float sample_rate_hz) noexcept {
    return ComputeBs2bCoeffs(params, sample_rate_hz);
  }

  constexpr void Reset() noexcept {
    state_l_ = 0.0f;
    state_r_ = 0.0f;
    itd_s1_ = 0.0f;
    itd_s2_ = 0.0f;
    delay_buf_.fill(0.0f);
    delay_write_idx_ = 0U;
  }

  // Keep L and R interleaved so Cortex-M7 FPU pipelines avoid RAW stalls.
  constexpr void ProcessBlockFinite(std::span<StereoFrame> frames,
                                    const Bs2bCoeffs &coeffs) noexcept {
    if (!coeffs.enabled) {
      return;
    }

    if (coeffs.delay_samples == 0U) {
      ProcessPureIir<false>(frames, coeffs);
    } else {
      ProcessDelayedItd<false>(frames, coeffs);
    }
  }

  constexpr void ProcessBlock(std::span<StereoFrame> frames,
                              const Bs2bCoeffs &coeffs) noexcept {
    if (!coeffs.enabled) {
      return;
    }

    if (coeffs.delay_samples == 0U) {
      ProcessPureIir<true>(frames, coeffs);
    } else {
      ProcessDelayedItd<true>(frames, coeffs);
    }
  }

private:
  template <bool SanitizeInput>
  constexpr void ProcessPureIir(std::span<StereoFrame> frames,
                                const Bs2bCoeffs &coeffs) noexcept {
    float s_l = state_l_;
    float s_r = state_r_;
    const float a0 = coeffs.a0;
    const float b1 = coeffs.b1;

    for (StereoFrame &frame : frames) {
      const float in_l =
          SanitizeInput ? fast_math::sanitize_non_finite(frame.l) : frame.l;
      const float in_r =
          SanitizeInput ? fast_math::sanitize_non_finite(frame.r) : frame.r;
      s_l = (b1 * s_l) + (a0 * in_l);
      s_r = (b1 * s_r) + (a0 * in_r);
      const float diff = s_r - s_l;
      frame.l = in_l + diff;
      frame.r = in_r - diff;
    }

    state_l_ = s_l;
    state_r_ = s_r;
  }

  template <bool SanitizeInput>
  constexpr void ProcessDelayedItd(std::span<StereoFrame> frames,
                                   const Bs2bCoeffs &coeffs) noexcept {
    float s1 = itd_s1_;
    float s2 = itd_s2_;
    const float a0 = coeffs.a0;
    const float b1 = coeffs.b1;
    const float om_b1 = coeffs.one_minus_b1;
    size_t w = delay_write_idx_;
    const auto d = static_cast<size_t>(coeffs.delay_samples);

    for (StereoFrame &frame : frames) {
      const float in_l =
          SanitizeInput ? fast_math::sanitize_non_finite(frame.l) : frame.l;
      const float in_r =
          SanitizeInput ? fast_math::sanitize_non_finite(frame.r) : frame.r;
      const float side = in_r - in_l;
      s1 = (b1 * s1) + (a0 * side);
      s2 = (b1 * s2) + (om_b1 * s1);
      delay_buf_[w] = s2;
      const float delayed_diff = delay_buf_[(w - d) & kBs2bDelayBufferMask];
      w = (w + 1U) & kBs2bDelayBufferMask;
      frame.l = in_l + delayed_diff;
      frame.r = in_r - delayed_diff;
    }

    itd_s1_ = s1;
    itd_s2_ = s2;
    delay_write_idx_ = w;
  }

  float state_l_{0.0f};
  float state_r_{0.0f};
  float itd_s1_{0.0f};
  float itd_s2_{0.0f};
  std::array<float, kBs2bDelayBufferSize> delay_buf_{};
  size_t delay_write_idx_{0U};
};

} // namespace clak2::dsp

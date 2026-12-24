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
#include "clak2/platform.hpp"

namespace clak2::dsp {

/// @brief Maximum parametric EQ bands (matches AutoEQ / Oratory1990 profiles).
inline constexpr size_t kMaxSvfEqBands = 10U;

/// @brief Supported Cytomic/ZDF SVF filter topologies.
enum class SvfFilterType : uint8_t {
  kBypass = 0,
  kBell = 1,
  kLowShelf = 2,
  kHighShelf = 3,
  kLowPass = 4,
  kHighPass = 5,
};

/// @brief User-facing parameters for one parametric EQ band.
struct SvfBandParams {
  SvfFilterType type{SvfFilterType::kBypass};
  float freq_hz{1000.0f};
  float q{0.70710678f};
  float gain_db{0.0f};

  [[nodiscard]] constexpr bool
  operator==(const SvfBandParams &) const noexcept = default;
};

/// @brief Precomputed single-precision coefficients for one ZDF SVF band.
struct SvfBandCoeffs {
  bool active{false};
  float a1{0.0f};
  float a2{0.0f};
  float a3{0.0f};
  float m0{1.0f};
  float m1{0.0f};
  float m2{0.0f};
};

/// @brief User-facing parameters for a multi-band Cytomic SVF EQ stage.
template <size_t MaxBands = kMaxSvfEqBands> struct SvfEqParams {
  bool enabled{false};
  float preamp_db{0.0f};
  std::array<SvfBandParams, MaxBands> bands{};

  [[nodiscard]] constexpr bool
  operator==(const SvfEqParams &) const noexcept = default;
};

/// @brief Precomputed single-precision coefficients for a multi-band SVF EQ.
template <size_t MaxBands = kMaxSvfEqBands> struct SvfEqCoeffs {
  bool enabled{false};
  bool apply_preamp{false};
  float preamp_gain{1.0f};
  uint8_t active_band_count{0U};
  std::array<SvfBandCoeffs, MaxBands> bands{};
};

/// @brief Computes Andrew Simper's Linear Trapezoidal Integrated ZDF SVF
/// coefficients in single-precision float. Zero division runs in the audio ISR.
[[nodiscard]] CLAK2_AXI_COLD inline SvfBandCoeffs
ComputeSvfBandCoeffs(const SvfBandParams &p, float sample_rate_hz) noexcept {
  if (p.type == SvfFilterType::kBypass ||
      !fast_math::is_finite(sample_rate_hz) || sample_rate_hz <= 0.0f) {
    return SvfBandCoeffs{};
  }

  constexpr float kMinFreqHz = 10.0f;
  constexpr float kMaxFreqRatio = 0.45f;
  constexpr float kFallbackFreqHz = 1000.0f;
  constexpr float kMinQ = 0.1f;
  constexpr float kMaxQ = 20.0f;
  constexpr float kFallbackQ = 0.70710678f;
  constexpr float kMinGainDb = -24.0f;
  constexpr float kMaxGainDb = 24.0f;
  constexpr float kGainSkipEpsilonDb = 1.0e-3f;

  const float max_freq = std::max(kMinFreqHz, kMaxFreqRatio * sample_rate_hz);
  const float freq_hz =
      std::clamp(fast_math::sanitize_non_finite(p.freq_hz, kFallbackFreqHz),
                 kMinFreqHz, max_freq);
  const float q =
      std::clamp(fast_math::sanitize_non_finite(p.q, kFallbackQ), kMinQ, kMaxQ);
  const float gain_db = std::clamp(
      fast_math::sanitize_non_finite(p.gain_db, 0.0f), kMinGainDb, kMaxGainDb);

  const bool is_gain_type =
      (p.type == SvfFilterType::kBell || p.type == SvfFilterType::kLowShelf ||
       p.type == SvfFilterType::kHighShelf);
  if (is_gain_type && std::fabsf(gain_db) < kGainSkipEpsilonDb) {
    return SvfBandCoeffs{};
  }

  const float g0 =
      std::tanf(std::numbers::pi_v<float> * freq_hz / sample_rate_hz);
  const float a = std::powf(10.0f, gain_db * 0.025f);

  float g = g0;
  float k = 1.0f / q;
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
    k = 1.0f / (q * a);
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
    return SvfBandCoeffs{};
  }

  const float a1 = 1.0f / (1.0f + (g * (g + k)));
  const float a2 = g * a1;
  const float a3 = g * a2;

  return SvfBandCoeffs{
      .active = true,
      .a1 = a1,
      .a2 = a2,
      .a3 = a3,
      .m0 = m0,
      .m1 = m1,
      .m2 = m2,
  };
}

/// @brief Multi-band Cytomic/ZDF State Variable Filter parametric EQ stage
/// conforming to `clak2::dsp::DspStage`.
template <size_t MaxBands = kMaxSvfEqBands> class SvfEq {
public:
  using Params = SvfEqParams<MaxBands>;
  using Coeffs = SvfEqCoeffs<MaxBands>;

  static void ComputeCoeffsInto(Coeffs &out, const Params &params,
                                float sample_rate_hz) noexcept {
    if (!params.enabled || !fast_math::is_finite(sample_rate_hz) ||
        sample_rate_hz <= 0.0f) {
      out = Coeffs{};
      return;
    }

    constexpr float kMinPreampDb = -24.0f;
    constexpr float kMaxPreampDb = 6.0f;
    constexpr float kPreampSkipEpsilonDb = 1.0e-3f;

    const float preamp_db =
        std::clamp(fast_math::sanitize_non_finite(params.preamp_db, 0.0f),
                   kMinPreampDb, kMaxPreampDb);
    const bool apply_preamp = std::fabsf(preamp_db) >= kPreampSkipEpsilonDb;
    const float preamp_gain =
        apply_preamp ? std::powf(10.0f, preamp_db * 0.05f) : 1.0f;

    out.enabled = false;
    out.apply_preamp = apply_preamp;
    out.preamp_gain = preamp_gain;
    out.active_band_count = 0U;

    uint8_t active_count = 0U;
    for (size_t b = 0U; b < MaxBands; ++b) {
      const SvfBandCoeffs bc =
          ComputeSvfBandCoeffs(params.bands[b], sample_rate_hz);
      out.bands[b] = bc;
      if (bc.active) {
        ++active_count;
      }
    }

    out.active_band_count = active_count;
    out.enabled = apply_preamp || (active_count > 0U);
  }

  [[nodiscard]] static Coeffs ComputeCoeffs(const Params &params,
                                            float sample_rate_hz) noexcept {
    Coeffs out{};
    ComputeCoeffsInto(out, params, sample_rate_hz);
    return out;
  }

  constexpr void Reset() noexcept { states_.fill(BandState{}); }

  constexpr void ProcessBlockFinite(std::span<StereoFrame> frames,
                                    const Coeffs &coeffs) noexcept {
    if (!coeffs.enabled) {
      return;
    }

    if (coeffs.apply_preamp) {
      const float gain = coeffs.preamp_gain;
      for (StereoFrame &frame : frames) {
        frame.l *= gain;
        frame.r *= gain;
      }
    }

    // Keep L and R interleaved per band so Cortex-M7 hides ZDF recurrence
    // latency without spilling across bands.
    for (size_t b = 0U; b < MaxBands; ++b) {
      const SvfBandCoeffs &c = coeffs.bands[b];
      if (!c.active) {
        continue;
      }

      BandState &st = states_[b];
      float ic1_l = st.ic1_l;
      float ic1_r = st.ic1_r;
      float ic2_l = st.ic2_l;
      float ic2_r = st.ic2_r;
      const float a1 = c.a1;
      const float a2 = c.a2;
      const float a3 = c.a3;
      const float m0 = c.m0;
      const float m1 = c.m1;
      const float m2 = c.m2;

      for (StereoFrame &frame : frames) {
        const float in_l = frame.l;
        const float in_r = frame.r;

        const float v3_l = in_l - ic2_l;
        const float v3_r = in_r - ic2_r;

        const float v1_l = (a1 * ic1_l) + (a2 * v3_l);
        const float v1_r = (a1 * ic1_r) + (a2 * v3_r);

        const float v2_l = ic2_l + (a2 * ic1_l) + (a3 * v3_l);
        const float v2_r = ic2_r + (a2 * ic1_r) + (a3 * v3_r);

        ic1_l = (2.0f * v1_l) - ic1_l;
        ic1_r = (2.0f * v1_r) - ic1_r;
        ic2_l = (2.0f * v2_l) - ic2_l;
        ic2_r = (2.0f * v2_r) - ic2_r;

        frame.l = (m0 * in_l) + (m1 * v1_l) + (m2 * v2_l);
        frame.r = (m0 * in_r) + (m1 * v1_r) + (m2 * v2_r);
      }

      st.ic1_l = ic1_l;
      st.ic1_r = ic1_r;
      st.ic2_l = ic2_l;
      st.ic2_r = ic2_r;
    }
  }

  constexpr void ProcessBlock(std::span<StereoFrame> frames,
                              const Coeffs &coeffs) noexcept {
    if (!coeffs.enabled) {
      return;
    }

    for (StereoFrame &frame : frames) {
      frame.l = fast_math::sanitize_non_finite(frame.l);
      frame.r = fast_math::sanitize_non_finite(frame.r);
    }
    ProcessBlockFinite(frames, coeffs);
  }

private:
  struct BandState {
    float ic1_l{0.0f};
    float ic1_r{0.0f};
    float ic2_l{0.0f};
    float ic2_r{0.0f};
  };

  std::array<BandState, MaxBands> states_{};
};

} // namespace clak2::dsp

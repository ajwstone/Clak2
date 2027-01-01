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

/// @file svf_eq.hpp
/// @brief 10-band Cytomic/ZDF state-variable filter (SVF) parametric equalizer
/// stage.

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
  float q{0.5f * std::numbers::sqrt2_v<float>};
  float gain_db{0.0f};

  [[nodiscard]] constexpr bool
  operator==(const SvfBandParams &) const noexcept = default;
};

/// @brief Precomputed single-precision coefficients for one ZDF SVF band.
struct SvfBandCoeffs {
  bool active{false};
  bool is_bell{false};
  float g{0.0f};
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
  std::array<uint8_t, MaxBands> active_indices{};
  std::array<SvfBandCoeffs, MaxBands> bands{};
};

/// @brief Computes Andrew Simper's Linear Trapezoidal Integrated ZDF SVF
/// coefficients in single-precision float. Zero division runs in the audio ISR.
[[nodiscard]] inline SvfBandCoeffs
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
  constexpr float kFallbackQ = 0.5f * std::numbers::sqrt2_v<float>;
  constexpr float kMinGainDb = -24.0f;
  constexpr float kMaxGainDb = 24.0f;
  constexpr float kGainSkipEpsilonDb = 1.0e-3f;
  constexpr float kDbToSqrtGainExponent = 1.0f / 40.0f;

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
  const float a = fast_math::exp10f(gain_db * kDbToSqrtGainExponent);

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
      .is_bell = (p.type == SvfFilterType::kBell),
      .g = g,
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
      out.enabled = false;
      out.apply_preamp = false;
      out.preamp_gain = 1.0f;
      out.active_band_count = 0U;
      out.active_indices.fill(0U);
      out.bands.fill(SvfBandCoeffs{});
      return;
    }

    constexpr float kMinPreampDb = -24.0f;
    constexpr float kMaxPreampDb = 6.0f;
    constexpr float kPreampSkipEpsilonDb = 1.0e-3f;
    constexpr float kDbToGainExponent = 1.0f / 20.0f;

    const float preamp_db =
        std::clamp(fast_math::sanitize_non_finite(params.preamp_db, 0.0f),
                   kMinPreampDb, kMaxPreampDb);
    const bool apply_preamp = std::fabsf(preamp_db) >= kPreampSkipEpsilonDb;
    const float preamp_gain =
        apply_preamp ? fast_math::exp10f(preamp_db * kDbToGainExponent) : 1.0f;

    out.enabled = false;
    out.apply_preamp = apply_preamp;
    out.preamp_gain = preamp_gain;
    out.active_band_count = 0U;

    for (size_t b = 0U; b < MaxBands; ++b) {
      out.bands[b] = ComputeSvfBandCoeffs(params.bands[b], sample_rate_hz);
    }

    // Group active Bell bands first so ProcessBlockFinite pairs them into the
    // faster BothBell kernel (LTI cascade order is commutative while per-slot
    // state isolation is preserved via states_[orig_idx]).
    uint8_t active_count = 0U;
    for (size_t b = 0U; b < MaxBands; ++b) {
      if (out.bands[b].active && out.bands[b].is_bell) {
        out.active_indices[active_count] = static_cast<uint8_t>(b);
        ++active_count;
      }
    }
    for (size_t b = 0U; b < MaxBands; ++b) {
      if (out.bands[b].active && !out.bands[b].is_bell) {
        out.active_indices[active_count] = static_cast<uint8_t>(b);
        ++active_count;
      }
    }

    // Fuse preamp gain into the last active band's output mix so an existing
    // general (Shelf/LP/HP) band absorbs it without demoting a Bell band.
    if (apply_preamp && active_count > 0U) {
      SvfBandCoeffs &last = out.bands[out.active_indices[active_count - 1U]];
      last.m0 *= preamp_gain;
      last.m1 *= preamp_gain;
      last.m2 *= preamp_gain;
      last.is_bell = false;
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
    if (!coeffs.enabled || frames.empty()) {
      return;
    }

    const size_t active_count = coeffs.active_band_count;
    if (active_count == 0U) {
      if (coeffs.apply_preamp) {
        const float gain = coeffs.preamp_gain;
        for (StereoFrame &frame : frames) {
          frame.l *= gain;
          frame.r *= gain;
        }
      }
      return;
    }

    size_t p = 0U;
    for (; p + 1U < active_count; p += 2U) {
      const size_t idx_a = coeffs.active_indices[p];
      const size_t idx_b = coeffs.active_indices[p + 1U];
      const SvfBandCoeffs &ca = coeffs.bands[idx_a];
      const SvfBandCoeffs &cb = coeffs.bands[idx_b];
      if (ca.is_bell && cb.is_bell) {
        ProcessPair<true>(frames, ca, states_[idx_a], cb, states_[idx_b]);
      } else {
        ProcessPair<false>(frames, ca, states_[idx_a], cb, states_[idx_b]);
      }
    }
    if (p < active_count) {
      const size_t idx = coeffs.active_indices[p];
      ProcessSingle(frames, coeffs.bands[idx], states_[idx]);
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

  // Single-band fallback using algebraic identity v2 = ic2 + g * v1 (avoids a3
  // multiply-add) and outer is_bell specialization.
  static constexpr void ProcessSingle(std::span<StereoFrame> frames,
                                      const SvfBandCoeffs &c,
                                      BandState &st) noexcept {
    float ic1_l = st.ic1_l;
    float ic1_r = st.ic1_r;
    float ic2_l = st.ic2_l;
    float ic2_r = st.ic2_r;
    const float a1 = c.a1;
    const float a2 = c.a2;
    const float g = c.g;
    const float m1 = c.m1;

    if (c.is_bell) {
      for (StereoFrame &frame : frames) {
        const float in_l = frame.l;
        const float in_r = frame.r;
        const float v3_l = in_l - ic2_l;
        const float v3_r = in_r - ic2_r;
        const float v1_l = (a1 * ic1_l) + (a2 * v3_l);
        const float v1_r = (a1 * ic1_r) + (a2 * v3_r);
        const float v2_l = ic2_l + (g * v1_l);
        const float v2_r = ic2_r + (g * v1_r);
        ic1_l = (2.0f * v1_l) - ic1_l;
        ic1_r = (2.0f * v1_r) - ic1_r;
        ic2_l = (2.0f * v2_l) - ic2_l;
        ic2_r = (2.0f * v2_r) - ic2_r;
        frame.l = in_l + (m1 * v1_l);
        frame.r = in_r + (m1 * v1_r);
      }
    } else {
      const float m0 = c.m0;
      const float m2 = c.m2;
      for (StereoFrame &frame : frames) {
        const float in_l = frame.l;
        const float in_r = frame.r;
        const float v3_l = in_l - ic2_l;
        const float v3_r = in_r - ic2_r;
        const float v1_l = (a1 * ic1_l) + (a2 * v3_l);
        const float v1_r = (a1 * ic1_r) + (a2 * v3_r);
        const float v2_l = ic2_l + (g * v1_l);
        const float v2_r = ic2_r + (g * v1_r);
        ic1_l = (2.0f * v1_l) - ic1_l;
        ic1_r = (2.0f * v1_r) - ic1_r;
        ic2_l = (2.0f * v2_l) - ic2_l;
        ic2_r = (2.0f * v2_r) - ic2_r;
        frame.l = (m0 * in_l) + (m1 * v1_l) + (m2 * v2_l);
        frame.r = (m0 * in_r) + (m1 * v1_r) + (m2 * v2_r);
      }
    }

    st.ic1_l = ic1_l;
    st.ic1_r = ic1_r;
    st.ic2_l = ic2_l;
    st.ic2_r = ic2_r;
  }

  // 2-band skewed software-pipelined kernel: interleaves Band A[i] (L/R) with
  // Band B[i-1] (L/R) across 4 independent IIR chains to hide Cortex-M7's
  // 3-4 cycle FPU RAW latency and halve DTCM tile passes.
  template <bool BothBell>
  static constexpr void
  ProcessPair(std::span<StereoFrame> frames, const SvfBandCoeffs &ca,
              BandState &sa, const SvfBandCoeffs &cb, BandState &sb) noexcept {
    const size_t n = frames.size();
    StereoFrame *__restrict__ ptr = frames.data();

    float ic1_al = sa.ic1_l;
    float ic1_ar = sa.ic1_r;
    float ic2_al = sa.ic2_l;
    float ic2_ar = sa.ic2_r;

    float ic1_bl = sb.ic1_l;
    float ic1_br = sb.ic1_r;
    float ic2_bl = sb.ic2_l;
    float ic2_br = sb.ic2_r;

    const float a1_a = ca.a1;
    const float a2_a = ca.a2;
    const float g_a = ca.g;
    const float m0_a = ca.m0;
    const float m1_a = ca.m1;
    const float m2_a = ca.m2;

    const float a1_b = cb.a1;
    const float a2_b = cb.a2;
    const float g_b = cb.g;
    const float m0_b = cb.m0;
    const float m1_b = cb.m1;
    const float m2_b = cb.m2;

    // Prologue: compute Band A for frame 0 so the steady-state loop carries
    // mid_{l,r} = yA[i-1] into Band B[i-1].
    float mid_l = 0.0f;
    float mid_r = 0.0f;
    {
      const float in_l = ptr[0U].l;
      const float in_r = ptr[0U].r;
      const float v3_l = in_l - ic2_al;
      const float v3_r = in_r - ic2_ar;
      const float v1_l = (a1_a * ic1_al) + (a2_a * v3_l);
      const float v1_r = (a1_a * ic1_ar) + (a2_a * v3_r);
      const float v2_l = ic2_al + (g_a * v1_l);
      const float v2_r = ic2_ar + (g_a * v1_r);
      ic1_al = (2.0f * v1_l) - ic1_al;
      ic1_ar = (2.0f * v1_r) - ic1_ar;
      ic2_al = (2.0f * v2_l) - ic2_al;
      ic2_ar = (2.0f * v2_r) - ic2_ar;
      if constexpr (BothBell) {
        mid_l = in_l + (m1_a * v1_l);
        mid_r = in_r + (m1_a * v1_r);
      } else {
        mid_l = (m0_a * in_l) + (m1_a * v1_l) + (m2_a * v2_l);
        mid_r = (m0_a * in_r) + (m1_a * v1_r) + (m2_a * v2_r);
      }
    }

#ifdef __clang__
#pragma clang loop unroll(disable)
#endif
    for (size_t i = 1U; i < n; ++i) {
      const float in_al = ptr[i].l;
      const float in_ar = ptr[i].r;

      const float v3_al = in_al - ic2_al;
      const float v3_ar = in_ar - ic2_ar;
      const float v3_bl = mid_l - ic2_bl;
      const float v3_br = mid_r - ic2_br;

      const float v1_al = (a1_a * ic1_al) + (a2_a * v3_al);
      const float v1_ar = (a1_a * ic1_ar) + (a2_a * v3_ar);
      const float v1_bl = (a1_b * ic1_bl) + (a2_b * v3_bl);
      const float v1_br = (a1_b * ic1_br) + (a2_b * v3_br);

      const float v2_al = ic2_al + (g_a * v1_al);
      const float v2_ar = ic2_ar + (g_a * v1_ar);
      const float v2_bl = ic2_bl + (g_b * v1_bl);
      const float v2_br = ic2_br + (g_b * v1_br);

      ic1_al = (2.0f * v1_al) - ic1_al;
      ic1_ar = (2.0f * v1_ar) - ic1_ar;
      ic1_bl = (2.0f * v1_bl) - ic1_bl;
      ic1_br = (2.0f * v1_br) - ic1_br;

      ic2_al = (2.0f * v2_al) - ic2_al;
      ic2_ar = (2.0f * v2_ar) - ic2_ar;
      ic2_bl = (2.0f * v2_bl) - ic2_bl;
      ic2_br = (2.0f * v2_br) - ic2_br;

      if constexpr (BothBell) {
        ptr[i - 1U].l = mid_l + (m1_b * v1_bl);
        ptr[i - 1U].r = mid_r + (m1_b * v1_br);
        mid_l = in_al + (m1_a * v1_al);
        mid_r = in_ar + (m1_a * v1_ar);
      } else {
        ptr[i - 1U].l = (m0_b * mid_l) + (m1_b * v1_bl) + (m2_b * v2_bl);
        ptr[i - 1U].r = (m0_b * mid_r) + (m1_b * v1_br) + (m2_b * v2_br);
        mid_l = (m0_a * in_al) + (m1_a * v1_al) + (m2_a * v2_al);
        mid_r = (m0_a * in_ar) + (m1_a * v1_ar) + (m2_a * v2_ar);
      }
    }

    // Epilogue: finish Band B for final frame n - 1.
    {
      const float v3_l = mid_l - ic2_bl;
      const float v3_r = mid_r - ic2_br;
      const float v1_l = (a1_b * ic1_bl) + (a2_b * v3_l);
      const float v1_r = (a1_b * ic1_br) + (a2_b * v3_r);
      const float v2_l = ic2_bl + (g_b * v1_l);
      const float v2_r = ic2_br + (g_b * v1_r);
      ic1_bl = (2.0f * v1_l) - ic1_bl;
      ic1_br = (2.0f * v1_r) - ic1_br;
      ic2_bl = (2.0f * v2_l) - ic2_bl;
      ic2_br = (2.0f * v2_r) - ic2_br;
      if constexpr (BothBell) {
        ptr[n - 1U].l = mid_l + (m1_b * v1_l);
        ptr[n - 1U].r = mid_r + (m1_b * v1_r);
      } else {
        ptr[n - 1U].l = (m0_b * mid_l) + (m1_b * v1_l) + (m2_b * v2_l);
        ptr[n - 1U].r = (m0_b * mid_r) + (m1_b * v1_r) + (m2_b * v2_r);
      }
    }

    sa.ic1_l = ic1_al;
    sa.ic1_r = ic1_ar;
    sa.ic2_l = ic2_al;
    sa.ic2_r = ic2_ar;
    sb.ic1_l = ic1_bl;
    sb.ic1_r = ic1_br;
    sb.ic2_l = ic2_bl;
    sb.ic2_r = ic2_br;
  }

  std::array<BandState, MaxBands> states_{};
};

} // namespace clak2::dsp

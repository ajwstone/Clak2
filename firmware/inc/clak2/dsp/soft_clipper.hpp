#pragma once

#include <algorithm>
#include <cmath>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/fast_math.hpp"

/// @file soft_clipper.hpp
/// @brief Branchless C1-continuous cubic soft-knee headroom clipper stage.

namespace clak2::dsp {

/// @brief Default soft-clipper knee threshold (-1.5 dBFS).
inline constexpr float kDefaultSoftClipThreshold = 0.84139514f;
/// @brief Default soft-clipper ceiling (-0.1 dBFS).
inline constexpr float kDefaultSoftClipCeiling = 0.9885531f;
/// @brief Minimum positive knee headroom between threshold and ceiling.
inline constexpr float kMinSoftClipHeadroom = 1.0e-4f;

/// @brief User-facing parameters for the C1 cubic soft-knee headroom clipper.
struct SoftClipperParams {
  bool enabled{false};
  float threshold{kDefaultSoftClipThreshold};
  float ceiling{kDefaultSoftClipCeiling};

  [[nodiscard]] constexpr bool
  operator==(const SoftClipperParams &) const noexcept = default;
};

/// @brief Precomputed single-precision coefficients for SoftClipper.
struct SoftClipperCoeffs {
  bool enabled{false};
  float threshold{kDefaultSoftClipThreshold};
  float headroom{kDefaultSoftClipCeiling - kDefaultSoftClipThreshold};
  float inv_knee_width{
      1.0f / (1.5f * (kDefaultSoftClipCeiling - kDefaultSoftClipThreshold))};
};

/// @brief Sanitizes and precomputes branchless C1 cubic soft-knee coefficients.
[[nodiscard]] constexpr SoftClipperCoeffs
ComputeSoftClipperCoeffs(SoftClipperParams params) noexcept {
  if (!params.enabled) {
    return SoftClipperCoeffs{.enabled = false};
  }

  const float ceiling = std::clamp(
      fast_math::sanitize_non_finite(params.ceiling, kDefaultSoftClipCeiling),
      kMinSoftClipHeadroom, 1.0f);
  const float max_threshold = ceiling - kMinSoftClipHeadroom;
  const float fallback_threshold =
      std::min(kDefaultSoftClipThreshold, max_threshold);
  const float threshold = std::clamp(
      fast_math::sanitize_non_finite(params.threshold, fallback_threshold),
      0.0f, max_threshold);
  const float headroom = ceiling - threshold;
  const float inv_knee_width = 1.0f / (1.5f * headroom);

  return SoftClipperCoeffs{
      .enabled = true,
      .threshold = threshold,
      .headroom = headroom,
      .inv_knee_width = inv_knee_width,
  };
}

/// @brief Stateless branchless C1 cubic soft-knee headroom clipper.
///
/// Exact identity for `|x| <= threshold`, smooth cubic knee up to `ceiling`
/// reached at `threshold + 1.5f * headroom`, and strictly bounded to
/// `[-ceiling, +ceiling]` for all finite inputs with zero runtime division.
/// Uses the signed odd-symmetric formulation so Cortex-M7 compiles strictly to
/// `vmaxnm.f32`/`vminnm.f32`/`vsub.f32`/`vmul.f32`/`vfms.f32`/`vfma.f32` with
/// zero `vcmp`/`vmrs`/`mrs`/`msr` stalls.
class SoftClipper {
public:
  using Params = SoftClipperParams;
  using Coeffs = SoftClipperCoeffs;

  [[nodiscard]] static constexpr SoftClipperCoeffs
  ComputeCoeffs(const Params &params, float /*sample_rate_hz*/) noexcept {
    return ComputeSoftClipperCoeffs(params);
  }

  constexpr void Reset() noexcept {}

  [[nodiscard]] static constexpr float
  ProcessSampleFinite(float clean, const SoftClipperCoeffs &c) noexcept {
    const float lin = ClampSymmetric(clean, -c.threshold, c.threshold);
    const float excess = clean - lin;
    const float u = ClampSymmetric(excess * c.inv_knee_width, -1.0f, 1.0f);
    const float poly = 1.5f - (0.5f * (u * u));
    return lin + (c.headroom * (u * poly));
  }

  [[nodiscard]] static constexpr float
  ProcessSample(float sample, const SoftClipperCoeffs &c) noexcept {
    return ProcessSampleFinite(fast_math::sanitize_non_finite(sample), c);
  }

  // Explicit L/R interleaving hides Cortex-M7 3-cycle FPU RAW latency across
  // vmaxnm/vminnm/vsub/vmul/vfms/vfma with zero vcmp/mrs/msr stalls.
  static constexpr void
  ProcessBlockFinite(std::span<StereoFrame> frames,
                     const SoftClipperCoeffs &coeffs) noexcept {
    if (!coeffs.enabled) {
      return;
    }

    const float neg_t = -coeffs.threshold;
    const float pos_t = coeffs.threshold;
    const float inv_w = coeffs.inv_knee_width;
    const float h = coeffs.headroom;

    for (StereoFrame &frame : frames) {
      const float x_l = frame.l;
      const float x_r = frame.r;

      const float lin_l = ClampSymmetric(x_l, neg_t, pos_t);
      const float lin_r = ClampSymmetric(x_r, neg_t, pos_t);

      const float exc_l = x_l - lin_l;
      const float exc_r = x_r - lin_r;

      const float u_l = ClampSymmetric(exc_l * inv_w, -1.0f, 1.0f);
      const float u_r = ClampSymmetric(exc_r * inv_w, -1.0f, 1.0f);

      const float poly_l = 1.5f - (0.5f * (u_l * u_l));
      const float poly_r = 1.5f - (0.5f * (u_r * u_r));

      frame.l = lin_l + (h * (u_l * poly_l));
      frame.r = lin_r + (h * (u_r * poly_r));
    }
  }

  static constexpr void ProcessBlock(std::span<StereoFrame> frames,
                                     const SoftClipperCoeffs &coeffs) noexcept {
    if (!coeffs.enabled) {
      return;
    }

    for (StereoFrame &frame : frames) {
      frame.l = ProcessSample(frame.l, coeffs);
      frame.r = ProcessSample(frame.r, coeffs);
    }
  }

private:
  // Runtime fmax/fmin lower directly to Cortex-M7 vmaxnm.f32/vminnm.f32.
  [[nodiscard]] static constexpr float ClampSymmetric(float x, float lo,
                                                      float hi) noexcept {
    if consteval {
      return std::clamp(x, lo, hi);
    } else {
      return std::fmin(std::fmax(x, lo), hi);
    }
  }
};

} // namespace clak2::dsp

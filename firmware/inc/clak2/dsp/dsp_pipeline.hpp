#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/dsp_chain.hpp"
#include "clak2/dsp/fast_math.hpp"
#include "clak2/dsp/soft_clipper.hpp"
#include "clak2/dsp/svf_eq.hpp"

/// @file dsp_pipeline.hpp
/// @brief Real-time CLAK2 DSP pipeline (DC blocker, 10-band SVF EQ, BS2B
/// crossfeed, soft clipper, Q31 output).

namespace clak2::dsp {

/// @brief User-facing parameters for DcBlocker.
struct DcBlockerParams {
  float cutoff_hz{2.0f};

  [[nodiscard]] constexpr bool
  operator==(const DcBlockerParams &) const noexcept = default;
};

/// @brief Default 1st-order DC-blocker pole (~2.3 Hz at 48 kHz) used prior
/// to `SetSampleRate()`.
inline constexpr float kDefaultDcBlockerAlpha = 0.9997f;

/// @brief Precomputed single-precision coefficients for DcBlocker.
struct DcBlockerCoeffs {
  float alpha{kDefaultDcBlockerAlpha};
  float one_minus_alpha{1.0f - kDefaultDcBlockerAlpha};
};

/// @brief First-order DC-blocking high-pass filter (~2 Hz across 48/96 kHz).
class DcBlocker {
public:
  using Params = DcBlockerParams;
  using Coeffs = DcBlockerCoeffs;

  static constexpr float kAlpha = kDefaultDcBlockerAlpha;
  static constexpr float kOneMinusAlpha = 1.0f - kAlpha;
  static constexpr float kDefaultCutoffHz = 2.0f;

  [[nodiscard]] static DcBlockerCoeffs
  ComputeCoeffs(const Params &params, float sample_rate_hz) noexcept;

  constexpr void Reset() noexcept {
    state_l_ = 0.0f;
    state_r_ = 0.0f;
  }

  [[nodiscard]] static constexpr float ProcessChannel(float input,
                                                      float &state) noexcept {
    const float clean_in = fast_math::sanitize_non_finite(input);
    const float next_state = (kAlpha * state) + (kOneMinusAlpha * clean_in);
    state = next_state;
    return clean_in - next_state;
  }

  [[nodiscard]] constexpr StereoFrame Process(StereoFrame frame) noexcept {
    return StereoFrame{
        .l = ProcessChannel(frame.l, state_l_),
        .r = ProcessChannel(frame.r, state_r_),
    };
  }

  // Keep L and R explicitly interleaved rather than calling ProcessChannel()
  // sequentially: avoids back-to-back vmul->vfma RAW stalls (~264 cyc / 96 fr).
  constexpr void ProcessBlock(std::span<StereoFrame> frames, float alpha,
                              float one_minus_alpha) noexcept {
    float s_l = state_l_;
    float s_r = state_r_;
    for (StereoFrame &frame : frames) {
      const float in_l = fast_math::sanitize_non_finite(frame.l);
      const float in_r = fast_math::sanitize_non_finite(frame.r);
      s_l = (alpha * s_l) + (one_minus_alpha * in_l);
      s_r = (alpha * s_r) + (one_minus_alpha * in_r);
      frame.l = in_l - s_l;
      frame.r = in_r - s_r;
    }
    state_l_ = s_l;
    state_r_ = s_r;
  }

  constexpr void ProcessBlock(std::span<StereoFrame> frames,
                              const Coeffs &coeffs) noexcept {
    ProcessBlock(frames, coeffs.alpha, coeffs.one_minus_alpha);
  }

  constexpr void ProcessBlockFinite(std::span<StereoFrame> frames,
                                    const Coeffs &coeffs) noexcept {
    float s_l = state_l_;
    float s_r = state_r_;
    const float alpha = coeffs.alpha;
    const float one_minus_alpha = coeffs.one_minus_alpha;
    for (StereoFrame &frame : frames) {
      const float in_l = frame.l;
      const float in_r = frame.r;
      s_l = (alpha * s_l) + (one_minus_alpha * in_l);
      s_r = (alpha * s_r) + (one_minus_alpha * in_r);
      frame.l = in_l - s_l;
      frame.r = in_r - s_r;
    }
    state_l_ = s_l;
    state_r_ = s_r;
  }

  constexpr void ProcessBlock(std::span<StereoFrame> frames) noexcept {
    ProcessBlock(frames, kAlpha, kOneMinusAlpha);
  }

private:
  float state_l_{0.0f};
  float state_r_{0.0f};
};

/// @brief Computes single-precision 1st-order DC-blocker coefficients for a
/// cutoff frequency (default ~2 Hz) at the given sample rate.
[[nodiscard]] inline DcBlockerCoeffs
ComputeDcBlockerCoeffs(float sample_rate_hz,
                       float cutoff_hz = DcBlocker::kDefaultCutoffHz) noexcept {
  if (!fast_math::is_finite(sample_rate_hz) || sample_rate_hz <= 0.0f ||
      !fast_math::is_finite(cutoff_hz) || cutoff_hz <= 0.0f) {
    return DcBlockerCoeffs{};
  }
  const float alpha =
      std::expf(-2.0f * std::numbers::pi_v<float> * cutoff_hz / sample_rate_hz);
  return DcBlockerCoeffs{
      .alpha = alpha,
      .one_minus_alpha = 1.0f - alpha,
  };
}

inline DcBlockerCoeffs DcBlocker::ComputeCoeffs(const Params &params,
                                                float sample_rate_hz) noexcept {
  return ComputeDcBlockerCoeffs(sample_rate_hz, params.cutoff_hz);
}

static_assert(DspStage<DcBlocker>);
static_assert(DspStage<SvfEq<kMaxSvfEqBands>>);
static_assert(DspStage<Bs2bCrossfeed>);
static_assert(DspStage<SoftClipper>);

/// @brief Combined user-facing DSP stage configuration.
struct DspConfig {
  SvfEqParams<kMaxSvfEqBands> eq{};
  Bs2bParams crossfeed{};
  SoftClipperParams soft_clipper{};

  [[nodiscard]] constexpr bool
  operator==(const DspConfig &) const noexcept = default;
};

/// @brief CLAK2 real-time DSP pipeline: sample-rate-aware ~2 Hz DC block,
/// 10-band Cytomic/ZDF SVF parametric EQ, optional BS2B/ITD crossfeed,
/// optional C1 cubic soft-knee clipper, linear-taper underrun concealment, and
/// Q31 output formatting. 24-bit TPDF dither was removed ([REQ-DSP-03]) because
/// its -144 dBFS LSB sits ~32 dB below the PCM5122 analog noise floor (112 dB
/// SNR).
class DspPipeline {
public:
  using Chain =
      DspChain<DcBlocker, SvfEq<kMaxSvfEqBands>, Bs2bCrossfeed, SoftClipper>;
  static constexpr size_t kUnderrunTaperFrames = 4U;

  constexpr DspPipeline() noexcept = default;
  DspPipeline(const DspPipeline &) = delete;
  DspPipeline &operator=(const DspPipeline &) = delete;
  DspPipeline(DspPipeline &&) = delete;
  DspPipeline &operator=(DspPipeline &&) = delete;

  constexpr void Reset() noexcept {
    chain_.Reset();
    last_output_frame_ = StereoFrame{};
    in_underrun_ = false;
  }

  /// @brief Updates sample rate from superloop context and atomically
  /// publishes newly precomputed coefficients to the DMA ISR.
  void SetSampleRate(uint32_t sample_rate_hz) noexcept;

  /// @brief Updates DSP stage config from superloop context and atomically
  /// publishes newly precomputed coefficients to the DMA ISR.
  void SetConfig(const DspConfig &config) noexcept;

  /// @brief Updates both sample rate and DSP stage config in a single
  /// coefficient publish from superloop context.
  void Configure(uint32_t sample_rate_hz, const DspConfig &config) noexcept;

  [[nodiscard]] const DspConfig &GetConfig() const noexcept {
    return current_config_;
  }

  [[nodiscard]] uint32_t GetSampleRateHz() const noexcept {
    return sample_rate_hz_;
  }

  [[nodiscard]] constexpr bool IsInUnderrun() const noexcept {
    return in_underrun_;
  }

  [[nodiscard]] constexpr StereoFrame GetLastOutputFrame() const noexcept {
    return last_output_frame_;
  }

  /// @brief Processes `valid_frames` of stereo float audio through the DSP
  /// chain, tapers any underrun to zero, and formats Q31 I2S output.
  void ProcessToQ31(std::span<StereoFrame> frames, size_t valid_frames,
                    std::span<SampleQ31> out_pcm) noexcept;

  /// @brief Unpacks interleaved 16/24-bit raw PCM into `tile_frames`, runs
  /// the DSP chain with underrun concealment, and formats Q31 output.
  [[nodiscard]] size_t
  UnpackAndProcessToQ31(std::span<const uint8_t> raw_pcm, AudioFormat format,
                        std::span<StereoFrame> tile_frames,
                        std::span<SampleQ31> out_pcm) noexcept;

private:
  using CompiledCoeffs = Chain::CoeffsTuple;

  template <bool InputGuaranteedFinite>
  void ProcessToQ31Internal(std::span<StereoFrame> frames, size_t valid_frames,
                            std::span<SampleQ31> out_pcm) noexcept;

  void PublishCompiledCoeffs() noexcept;

  static_assert(std::atomic<uint8_t>::is_always_lock_free,
                "active_slot_ must be lock-free atomic for DMA1 ISR");

  // Single-core Cortex-M7 preemption invariant: DMA1_Stream1 ISR (Prio 2)
  // runs to completion before superloop resumes, so the inactive slot written
  // by PublishCompiledCoeffs() is never concurrently read by ProcessToQ31().
  std::array<CompiledCoeffs, 2> coeff_slots_{};
  std::atomic<uint8_t> active_slot_{0U};
  DspConfig current_config_{};
  uint32_t sample_rate_hz_{kAudioSampleRate48k};

  Chain chain_{};
  StereoFrame last_output_frame_{};
  bool in_underrun_{false};
};

} // namespace clak2::dsp

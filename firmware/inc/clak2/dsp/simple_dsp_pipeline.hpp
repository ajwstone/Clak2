#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/fast_math.hpp"

namespace clak2::dsp {

/// @brief First-order DC-blocking high-pass filter (~2 Hz @ 48 kHz).
class DcBlocker {
public:
  static constexpr float kAlpha = 0.9997f;
  static constexpr float kOneMinusAlpha = 1.0f - kAlpha;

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
  constexpr void ProcessBlock(std::span<StereoFrame> frames) noexcept {
    float s_l = state_l_;
    float s_r = state_r_;
    for (StereoFrame &frame : frames) {
      const float in_l = fast_math::sanitize_non_finite(frame.l);
      const float in_r = fast_math::sanitize_non_finite(frame.r);
      s_l = (kAlpha * s_l) + (kOneMinusAlpha * in_l);
      s_r = (kAlpha * s_r) + (kOneMinusAlpha * in_r);
      frame.l = in_l - s_l;
      frame.r = in_r - s_r;
    }
    state_l_ = s_l;
    state_r_ = s_r;
  }

private:
  float state_l_{0.0f};
  float state_r_{0.0f};
};

/// @brief Minimal v1 DSP pipeline: DC block, linear-taper underrun
/// concealment, and Q31 output formatting. 24-bit TPDF dither was removed
/// ([REQ-DSP-03]) because its -144 dBFS LSB sits ~32 dB below the PCM5122
/// analog noise floor (112 dB SNR).
class SimpleDspPipeline {
public:
  static constexpr size_t kUnderrunTaperFrames = 4U;

  constexpr void Reset() noexcept {
    dc_blocker_.Reset();
    last_output_frame_ = StereoFrame{};
    in_underrun_ = false;
  }

  [[nodiscard]] constexpr bool IsInUnderrun() const noexcept {
    return in_underrun_;
  }

  [[nodiscard]] constexpr StereoFrame GetLastOutputFrame() const noexcept {
    return last_output_frame_;
  }

  void ProcessToQ31(std::span<StereoFrame> frames, size_t valid_frames,
                    std::span<SampleQ31> out_pcm) noexcept;

  [[nodiscard]] size_t
  UnpackAndProcessToQ31(std::span<const uint8_t> raw_pcm, AudioFormat format,
                        std::span<StereoFrame> tile_frames,
                        std::span<SampleQ31> out_pcm) noexcept;

private:
  DcBlocker dc_blocker_{};
  StereoFrame last_output_frame_{};
  bool in_underrun_{false};
};

} // namespace clak2::dsp

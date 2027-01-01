#include "clak2/dsp/dsp_pipeline.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/sample_conversion.hpp"
#include "clak2/platform.hpp"

/// @file dsp_pipeline.cpp
/// @brief Hot-path DSP pipeline execution, underrun taper concealment, and
/// Q31 output formatting.

namespace clak2::dsp {

namespace {

CLAK2_NOINLINE void ConcealUnderrun(std::span<StereoFrame> frames,
                                    size_t clamped_valid, size_t target_frames,
                                    StereoFrame &last_output_frame,
                                    bool &in_underrun) noexcept {
  if (clamped_valid > 0U) {
    ApplyLinearTaperZeroConcealFromAnchor(frames, clamped_valid,
                                          frames[clamped_valid - 1U],
                                          DspPipeline::kUnderrunTaperFrames);
  } else if (!in_underrun &&
             (last_output_frame.l != 0.0f || last_output_frame.r != 0.0f)) {
    ApplyLinearTaperZeroConcealFromAnchor(frames, 0U, last_output_frame,
                                          DspPipeline::kUnderrunTaperFrames);
  } else {
    std::ranges::fill(frames, StereoFrame{});
  }

  last_output_frame = frames[target_frames - 1U];
  in_underrun = true;
}

} // namespace

template <bool InputGuaranteedFinite>
CLAK2_HOT_DSP void
DspPipeline::ProcessToQ31Internal(std::span<StereoFrame> frames,
                                  size_t valid_frames,
                                  std::span<SampleQ31> out_pcm) noexcept {
  const size_t target_frames =
      std::min(frames.size(), out_pcm.size() / kAudioChannels);
  if (target_frames == 0U) {
    return;
  }

  const auto &coeffs =
      coeff_slots_[active_slot_.load(std::memory_order_acquire)];
  const size_t clamped_valid = std::min(valid_frames, target_frames);
  if constexpr (InputGuaranteedFinite) {
    chain_.ProcessBlockFinite(frames.subspan(0U, clamped_valid), coeffs);
  } else {
    chain_.ProcessBlock(frames.subspan(0U, clamped_valid), coeffs);
  }

  if (clamped_valid == target_frames) [[likely]] {
    last_output_frame_ = frames[target_frames - 1U];
    in_underrun_ = false;
  } else {
    ConcealUnderrun(frames.subspan(0U, target_frames), clamped_valid,
                    target_frames, last_output_frame_, in_underrun_);
  }

  if (target_frames == kSaiDmaHalfStereoFrames) [[likely]] {
    const auto fixed_frames =
        std::span<const StereoFrame, kSaiDmaHalfStereoFrames>{
            frames.data(), kSaiDmaHalfStereoFrames};
    const auto fixed_out = std::span<SampleQ31, kSaiDmaHalfSamples>{
        out_pcm.data(), kSaiDmaHalfSamples};
    if constexpr (InputGuaranteedFinite) {
      I2sQ31OutputFormatter::FormatFloatToPcmFinite(fixed_frames, fixed_out);
    } else {
      I2sQ31OutputFormatter::FormatFloatToPcm(fixed_frames, fixed_out);
    }
  } else {
    if constexpr (InputGuaranteedFinite) {
      I2sQ31OutputFormatter::FormatFloatToPcmFinite(
          frames.subspan(0U, target_frames),
          out_pcm.subspan(0U, target_frames * kAudioChannels));
    } else {
      I2sQ31OutputFormatter::FormatFloatToPcm(
          frames.subspan(0U, target_frames),
          out_pcm.subspan(0U, target_frames * kAudioChannels));
    }
  }
}

CLAK2_HOT_DSP void
DspPipeline::ProcessToQ31(std::span<StereoFrame> frames, size_t valid_frames,
                          std::span<SampleQ31> out_pcm) noexcept {
  ProcessToQ31Internal<false>(frames, valid_frames, out_pcm);
}

// CLAK2_NOINLINE shields this -O3 translation unit from Full LTO inlining into
// -Os FillHalfBuffer(), which would propagate LLVM optsize and suppress loop
// unrolling.
CLAK2_HOT_DSP CLAK2_NOINLINE size_t DspPipeline::UnpackAndProcessToQ31(
    std::span<const uint8_t> raw_pcm, AudioFormat format,
    std::span<StereoFrame> tile_frames, std::span<SampleQ31> out_pcm) noexcept {
  const size_t target_frames =
      std::min(tile_frames.size(), out_pcm.size() / kAudioChannels);
  if (target_frames == 0U) {
    return 0U;
  }

  const std::span<StereoFrame> active_tile =
      tile_frames.subspan(0U, target_frames);
  size_t valid_frames = 0U;
  if (!raw_pcm.empty()) {
    switch (format) {
    case AudioFormat::kPcm24BitPacked:
      valid_frames = Pcm24BitPackedInputFormatter::UnpackStereoToFloat(
          raw_pcm, active_tile);
      break;
    case AudioFormat::kPcm16Bit:
      valid_frames =
          Pcm16BitInputFormatter::UnpackStereoToFloat(raw_pcm, active_tile);
      break;
    }
  }

  ProcessToQ31Internal<true>(
      active_tile, valid_frames,
      out_pcm.subspan(0U, target_frames * kAudioChannels));
  return valid_frames;
}

} // namespace clak2::dsp

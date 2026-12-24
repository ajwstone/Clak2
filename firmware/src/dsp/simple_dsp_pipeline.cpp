#include "clak2/dsp/simple_dsp_pipeline.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/sample_conversion.hpp"
#include "clak2/platform.hpp"

namespace clak2::dsp {

namespace {

[[nodiscard]] constexpr StereoFrame ScaleFrame(StereoFrame frame,
                                               float scale) noexcept {
  return StereoFrame{
      .l = frame.l * scale,
      .r = frame.r * scale,
  };
}

} // namespace

void SimpleDspPipeline::PublishCompiledCoeffs() noexcept {
  const auto active = active_slot_.load(std::memory_order_relaxed);
  const auto next = static_cast<uint8_t>(active ^ 1U);
  const auto rate_f = static_cast<float>(sample_rate_hz_);

  const Chain::ParamsTuple params{
      DcBlockerParams{},
      current_config_.eq,
      current_config_.crossfeed,
      current_config_.soft_clipper,
  };
  coeff_slots_[next] = Chain::CompileCoeffs(params, rate_f);
  active_slot_.store(next, std::memory_order_release);
}

CLAK2_AXI_COLD void
SimpleDspPipeline::SetSampleRate(uint32_t sample_rate_hz) noexcept {
  if (sample_rate_hz == 0U) {
    return;
  }
  sample_rate_hz_ = sample_rate_hz;
  PublishCompiledCoeffs();
}

CLAK2_AXI_COLD void
SimpleDspPipeline::SetConfig(const DspConfig &config) noexcept {
  current_config_ = config;
  PublishCompiledCoeffs();
}

void SimpleDspPipeline::Configure(uint32_t sample_rate_hz,
                                  const DspConfig &config) noexcept {
  if (sample_rate_hz != 0U) {
    sample_rate_hz_ = sample_rate_hz;
  }
  current_config_ = config;
  PublishCompiledCoeffs();
}

CLAK2_HOT_DSP void
SimpleDspPipeline::ProcessToQ31(std::span<StereoFrame> frames,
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
  chain_.ProcessBlock(frames.subspan(0U, clamped_valid), coeffs);

  if (clamped_valid == target_frames) {
    last_output_frame_ = frames[target_frames - 1U];
    in_underrun_ = false;
  } else {
    if (clamped_valid > 0U) {
      ApplyLinearTaperZeroConceal(frames.subspan(0U, target_frames),
                                  clamped_valid, target_frames,
                                  kUnderrunTaperFrames);
    } else if (!in_underrun_ &&
               (last_output_frame_.l != 0.0f || last_output_frame_.r != 0.0f)) {
      const size_t taper_count = std::min(kUnderrunTaperFrames, target_frames);
      const float inv_den = 1.0f / static_cast<float>(taper_count + 1U);
      for (size_t k = 0U; k < taper_count; ++k) {
        const float w = static_cast<float>(taper_count - k) * inv_den;
        frames[k] = ScaleFrame(last_output_frame_, w);
      }
      if (taper_count < target_frames) {
        std::ranges::fill(
            frames.subspan(taper_count, target_frames - taper_count),
            StereoFrame{});
      }
    } else {
      std::ranges::fill(frames.subspan(0U, target_frames), StereoFrame{});
    }

    last_output_frame_ = frames[target_frames - 1U];
    in_underrun_ = true;
  }

  I2sQ31OutputFormatter::FormatFloatToPcm(
      frames.subspan(0U, target_frames),
      out_pcm.subspan(0U, target_frames * kAudioChannels));
}

// CLAK2_NOINLINE shields this -O3 translation unit from Full LTO inlining into
// -Os FillHalfBuffer(), which would propagate LLVM optsize and suppress loop
// unrolling.
CLAK2_HOT_DSP CLAK2_NOINLINE size_t SimpleDspPipeline::UnpackAndProcessToQ31(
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

  ProcessToQ31(active_tile, valid_frames,
               out_pcm.subspan(0U, target_frames * kAudioChannels));
  return valid_frames;
}

} // namespace clak2::dsp

#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/fast_math.hpp"

/// @file sample_conversion.hpp
/// @brief Zero-allocation PCM input/output formatters and linear-taper
/// underrun concealment.

namespace clak2::dsp {

/// @brief Scale factor to convert 32-bit I2S/Q31 samples to float [-1.0, 1.0]
/// (2^-31, exact IEEE-754 single-precision power of two).
inline constexpr float kI2sToFloatScale = 1.0f / static_cast<float>(1ULL << 31);

/// @brief Scale factor to convert 16-bit PCM samples to float [-1.0, 1.0]
/// (2^-15, exact IEEE-754 single-precision power of two).
inline constexpr float kPcm16ToFloatScale = 1.0f / static_cast<float>(1U << 15);

/// @brief Scale factor to convert float [-1.0, 1.0] to 32-bit I2S samples
/// (2^31).
inline constexpr float kFloatToI2sScale = static_cast<float>(1ULL << 31);

/// @brief Maximum saturating float value before conversion to Q31 I2S word
/// (2^31 - 128, largest IEEE-754 single-precision float strictly < 2^31).
inline constexpr float kMaxI2sSample = 2147483520.0f;

/// @brief Minimum saturating float value before conversion to Q31 I2S word
/// (-2^31).
inline constexpr float kMinI2sSample = -static_cast<float>(1ULL << 31);

/// @brief Stateless 16-bit Little-Endian stereo PCM input formatter.
struct Pcm16BitInputFormatter {
  static constexpr size_t kBytesPerSample = 2;
  static constexpr size_t kBytesPerStereoFrame = 4;
  static constexpr AudioFormat kFormat = AudioFormat::kPcm16Bit;

  [[nodiscard]] static constexpr float UnpackSample(int16_t sample) noexcept {
    return static_cast<float>(sample) * kPcm16ToFloatScale;
  }

  [[nodiscard]] static constexpr float UnpackSample(uint8_t b0,
                                                    uint8_t b1) noexcept {
    const auto raw16 = static_cast<int16_t>(static_cast<uint16_t>(b0) |
                                            (static_cast<uint16_t>(b1) << 8));
    return UnpackSample(raw16);
  }

  [[nodiscard]] static constexpr float
  UnpackSample(std::span<const uint8_t, 2> bytes) noexcept {
    return UnpackSample(bytes[0], bytes[1]);
  }

  static constexpr size_t
  UnpackStereoToFloat(std::span<const uint8_t> input_bytes,
                      std::span<StereoFrame> output_frames) noexcept {
    const size_t max_frames_from_bytes =
        input_bytes.size() / kBytesPerStereoFrame;
    const size_t frames_to_convert =
        std::min(max_frames_from_bytes, output_frames.size());

    if (frames_to_convert == 0) {
      return 0;
    }

    if consteval {
      const uint8_t *in_ptr = input_bytes.data();
      StereoFrame *out_ptr = output_frames.data();
      for (size_t i = 0; i < frames_to_convert; ++i) {
        out_ptr[i] = StereoFrame{
            .l = UnpackSample(in_ptr[0], in_ptr[1]),
            .r = UnpackSample(in_ptr[2], in_ptr[3]),
        };
        in_ptr += kBytesPerStereoFrame;
      }
      return frames_to_convert;
    }

    const uint8_t *__restrict__ in_ptr = input_bytes.data();
    StereoFrame *__restrict__ out_ptr = output_frames.data();
    [[assume(in_ptr != nullptr)]];
    [[assume(out_ptr != nullptr)]];
    [[assume(frames_to_convert > 0)]];

    for (size_t i = 0; i < frames_to_convert; ++i) {
      uint32_t val = 0;
      std::memcpy(&val, in_ptr, sizeof(uint32_t));

      const auto sample_l = static_cast<int16_t>(val & 0xFFFFU);
      const auto sample_r = static_cast<int16_t>(val >> 16U);

      out_ptr[i] = StereoFrame{
          .l = UnpackSample(sample_l),
          .r = UnpackSample(sample_r),
      };
      in_ptr += kBytesPerStereoFrame;
    }

    return frames_to_convert;
  }
};

/// @brief Stateless 24-bit tightly packed (3-byte) Little-Endian stereo PCM
/// input formatter.
struct Pcm24BitPackedInputFormatter {
  static constexpr size_t kBytesPerSample = 3;
  static constexpr size_t kBytesPerStereoFrame = 6;
  static constexpr AudioFormat kFormat = AudioFormat::kPcm24BitPacked;

  [[nodiscard]] static constexpr float UnpackSample(uint8_t b0, uint8_t b1,
                                                    uint8_t b2) noexcept {
    const auto raw = (static_cast<uint32_t>(b0) << 8U) |
                     (static_cast<uint32_t>(b1) << 16U) |
                     (static_cast<uint32_t>(b2) << 24U);
    return static_cast<float>(std::bit_cast<int32_t>(raw)) * kI2sToFloatScale;
  }

  [[nodiscard]] static constexpr float
  UnpackSample(std::span<const uint8_t, 3> bytes) noexcept {
    return UnpackSample(bytes[0], bytes[1], bytes[2]);
  }

  static constexpr size_t
  UnpackStereoToFloat(std::span<const uint8_t> input_bytes,
                      std::span<StereoFrame> output_frames) noexcept {
    const size_t max_frames_from_bytes =
        input_bytes.size() / kBytesPerStereoFrame;
    const size_t frames_to_convert =
        std::min(max_frames_from_bytes, output_frames.size());

    if (frames_to_convert == 0) {
      return 0;
    }

    if consteval {
      const uint8_t *in_ptr = input_bytes.data();
      StereoFrame *out_ptr = output_frames.data();
      for (size_t i = 0; i < frames_to_convert; ++i) {
        out_ptr[i] = StereoFrame{
            .l = UnpackSample(in_ptr[0], in_ptr[1], in_ptr[2]),
            .r = UnpackSample(in_ptr[3], in_ptr[4], in_ptr[5]),
        };
        in_ptr += kBytesPerStereoFrame;
      }
      return frames_to_convert;
    }

    const uint8_t *__restrict__ in_ptr = input_bytes.data();
    StereoFrame *__restrict__ out_ptr = output_frames.data();
    [[assume(in_ptr != nullptr)]];
    [[assume(out_ptr != nullptr)]];
    [[assume(frames_to_convert > 0)]];

    const size_t fast_frames =
        (input_bytes.size() >= frames_to_convert * kBytesPerStereoFrame + 1U)
            ? frames_to_convert
            : (frames_to_convert - 1U);

    size_t i = 0;
    for (; i < fast_frames; ++i) {
      uint32_t val_l = 0;
      uint32_t val_r = 0;
      std::memcpy(&val_l, in_ptr, sizeof(uint32_t));
      std::memcpy(&val_r, in_ptr + 3, sizeof(uint32_t));

      out_ptr[i] = StereoFrame{
          .l = static_cast<float>(std::bit_cast<int32_t>(val_l << 8U)) *
               kI2sToFloatScale,
          .r = static_cast<float>(std::bit_cast<int32_t>(val_r << 8U)) *
               kI2sToFloatScale,
      };
      in_ptr += kBytesPerStereoFrame;
    }

    if (i < frames_to_convert) {
      out_ptr[i] = StereoFrame{
          .l = UnpackSample(in_ptr[0], in_ptr[1], in_ptr[2]),
          .r = UnpackSample(in_ptr[3], in_ptr[4], in_ptr[5]),
      };
    }

    return frames_to_convert;
  }
};

/// @brief Stateless 32-bit Q31 I2S/SAI output formatter with non-finite flush
/// and hard saturation.
struct I2sQ31OutputFormatter {
  [[nodiscard]] static constexpr int32_t FormatSample(float sample) noexcept {
    const float clean = fast_math::sanitize_non_finite(sample);
    const float val = clean * kFloatToI2sScale;
    float clamped = 0.0f;
    // Runtime fmin/fmax lower directly to Cortex-M7 vmaxnm.f32/vminnm.f32
    // (std::clamp emits vcmp/vmrs/vsel stalls without -ffast-math); consteval
    // keeps static_assert support where <cmath> fmin/fmax are not constexpr.
    if consteval {
      clamped = std::clamp(val, kMinI2sSample, kMaxI2sSample);
    } else {
      clamped = std::fmin(std::fmax(val, kMinI2sSample), kMaxI2sSample);
    }
    return static_cast<int32_t>(clamped);
  }

  [[nodiscard]] static constexpr int32_t
  FormatSampleFinite(float sample) noexcept {
    const float val = sample * kFloatToI2sScale;
    float clamped = 0.0f;
    if consteval {
      clamped = std::clamp(val, kMinI2sSample, kMaxI2sSample);
    } else {
      clamped = std::fmin(std::fmax(val, kMinI2sSample), kMaxI2sSample);
    }
    return static_cast<int32_t>(clamped);
  }

  template <size_t FrameExtent = std::dynamic_extent,
            size_t OutExtent = std::dynamic_extent>
  static constexpr void
  FormatFloatToPcm(std::span<const StereoFrame, FrameExtent> input_frames,
                   std::span<int32_t, OutExtent> output_buffer) noexcept {
    static_assert(FrameExtent == std::dynamic_extent ||
                      OutExtent == std::dynamic_extent ||
                      OutExtent >= FrameExtent * kAudioChannels,
                  "Static output span too small for input StereoFrame span");
    const size_t frames =
        std::min(input_frames.size(), output_buffer.size() / 2U);
    if (frames == 0) [[unlikely]] {
      return;
    }
    const StereoFrame *__restrict__ in_ptr = input_frames.data();
    int32_t *__restrict__ out_ptr = output_buffer.data();
    [[assume(in_ptr != nullptr)]];
    [[assume(out_ptr != nullptr)]];
    [[assume(frames > 0)]];

    for (size_t i = 0; i < frames; ++i) {
      out_ptr[i * 2U] = FormatSample(in_ptr[i].l);
      out_ptr[i * 2U + 1U] = FormatSample(in_ptr[i].r);
    }
  }

  static constexpr void
  FormatFloatToPcm(std::span<const StereoFrame> input_frames,
                   std::span<int32_t> output_buffer) noexcept {
    FormatFloatToPcm<std::dynamic_extent, std::dynamic_extent>(input_frames,
                                                               output_buffer);
  }

  template <size_t FrameExtent = std::dynamic_extent,
            size_t OutExtent = std::dynamic_extent>
  static constexpr void
  FormatFloatToPcmFinite(std::span<const StereoFrame, FrameExtent> input_frames,
                         std::span<int32_t, OutExtent> output_buffer) noexcept {
    static_assert(FrameExtent == std::dynamic_extent ||
                      OutExtent == std::dynamic_extent ||
                      OutExtent >= FrameExtent * kAudioChannels,
                  "Static output span too small for input StereoFrame span");
    const size_t frames =
        std::min(input_frames.size(), output_buffer.size() / 2U);
    if (frames == 0) [[unlikely]] {
      return;
    }
    const StereoFrame *__restrict__ in_ptr = input_frames.data();
    int32_t *__restrict__ out_ptr = output_buffer.data();
    [[assume(in_ptr != nullptr)]];
    [[assume(out_ptr != nullptr)]];
    [[assume(frames > 0)]];

    for (size_t i = 0; i < frames; ++i) {
      out_ptr[i * 2U] = FormatSampleFinite(in_ptr[i].l);
      out_ptr[i * 2U + 1U] = FormatSampleFinite(in_ptr[i].r);
    }
  }

  static constexpr void
  FormatFloatToPcmFinite(std::span<const StereoFrame> input_frames,
                         std::span<int32_t> output_buffer) noexcept {
    FormatFloatToPcmFinite<std::dynamic_extent, std::dynamic_extent>(
        input_frames, output_buffer);
  }
};

template <typename F>
concept PcmInputFormatter = requires(std::span<const uint8_t> in_bytes,
                                     std::span<StereoFrame> out_frames) {
  { F::kBytesPerSample } -> std::convertible_to<size_t>;
  { F::kBytesPerStereoFrame } -> std::convertible_to<size_t>;
  { F::kFormat } -> std::convertible_to<AudioFormat>;
  {
    F::UnpackStereoToFloat(in_bytes, out_frames)
  } noexcept -> std::same_as<size_t>;
};

template <typename F>
concept PcmOutputFormatter = requires(std::span<const StereoFrame> in_frames,
                                      std::span<int32_t> out_pcm) {
  { F::FormatFloatToPcm(in_frames, out_pcm) } noexcept -> std::same_as<void>;
};

static_assert(PcmInputFormatter<Pcm16BitInputFormatter>);
static_assert(PcmInputFormatter<Pcm24BitPackedInputFormatter>);
static_assert(PcmOutputFormatter<I2sQ31OutputFormatter>);

/// @brief Applies linear taper ramp-down from an explicit `anchor` frame
/// starting at `start_frame`, followed by zero-fill concealment.
inline constexpr void
ApplyLinearTaperZeroConcealFromAnchor(std::span<StereoFrame> frames,
                                      size_t start_frame, StereoFrame anchor,
                                      size_t taper_frames) noexcept {
  if (start_frame >= frames.size()) {
    return;
  }
  if (taper_frames > 0U) {
    const size_t taper_count =
        std::min(taper_frames, frames.size() - start_frame);
    const float inv_den = 1.0f / static_cast<float>(taper_count + 1U);

#ifdef __clang__
#pragma clang loop unroll(disable)
#endif
    for (size_t k = 0; k < taper_count; ++k) {
      const float w = static_cast<float>(taper_count - k) * inv_den;
      frames[start_frame + k] = StereoFrame{
          .l = anchor.l * w,
          .r = anchor.r * w,
      };
    }

    const size_t remaining_start = start_frame + taper_count;
    if (remaining_start < frames.size()) {
      std::ranges::fill(frames.subspan(remaining_start), StereoFrame{});
    }
  } else {
    std::ranges::fill(frames.subspan(start_frame), StereoFrame{});
  }
}

/// @brief Applies linear taper ramp-down and zero-fill concealment to a
/// StereoFrame buffer.
inline constexpr void
ApplyLinearTaperZeroConceal(std::span<StereoFrame> frames,
                            size_t available_frames, size_t target_frames,
                            size_t taper_frames = 0) noexcept {
  const size_t end_frame = std::min(target_frames, frames.size());
  if (available_frames >= end_frame) {
    return;
  }

  const std::span<StereoFrame> target = frames.subspan(0U, end_frame);
  if (taper_frames > 0 && available_frames > 0) {
    ApplyLinearTaperZeroConcealFromAnchor(
        target, available_frames, target[available_frames - 1U], taper_frames);
  } else {
    std::ranges::fill(target.subspan(available_frames), StereoFrame{});
  }
}

} // namespace clak2::dsp

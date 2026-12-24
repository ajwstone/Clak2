#pragma once

#include <cstdint>
#include <functional>
#include <optional>

#include "clak2/common.hpp"
#include "clak2/dsp/sample_conversion.hpp"

namespace clak2 {

struct AudioPlaybackProfile {
  uint32_t sample_rate_hz;
  float sample_rate_f;
  size_t bytes_per_sample;
  size_t bytes_per_pair;
  AudioFormat format;

  consteval AudioPlaybackProfile(uint32_t hz, size_t bytes_per_samp,
                                 AudioFormat fmt)
      : sample_rate_hz(hz), sample_rate_f(static_cast<float>(hz)),
        bytes_per_sample(bytes_per_samp), bytes_per_pair(bytes_per_samp * 2U),
        format(fmt) {}
};

template <dsp::PcmInputFormatter Formatter>
[[nodiscard]] consteval AudioPlaybackProfile
MakeAudioPlaybackProfile(uint32_t hz) noexcept {
  return AudioPlaybackProfile(hz, Formatter::kBytesPerSample,
                              Formatter::kFormat);
}

inline constexpr AudioPlaybackProfile kProfile48kHz16Bit =
    MakeAudioPlaybackProfile<dsp::Pcm16BitInputFormatter>(kAudioSampleRate48k);

inline constexpr AudioPlaybackProfile kProfile48kHz24BitPacked =
    MakeAudioPlaybackProfile<dsp::Pcm24BitPackedInputFormatter>(
        kAudioSampleRate48k);

inline constexpr AudioPlaybackProfile kProfile96kHz24BitPacked =
    MakeAudioPlaybackProfile<dsp::Pcm24BitPackedInputFormatter>(
        kAudioSampleRate96k);

[[nodiscard]] constexpr std::optional<
    std::reference_wrapper<const AudioPlaybackProfile>>
GetAudioProfile(uint32_t sample_rate, AudioFormat format) noexcept {
  if (sample_rate == kAudioSampleRate96k) {
    if (format == AudioFormat::kPcm24BitPacked) {
      return std::cref(kProfile96kHz24BitPacked);
    }
    return std::nullopt;
  }
  if (sample_rate != kAudioSampleRate48k) {
    return std::nullopt;
  }
  switch (format) {
  case AudioFormat::kPcm24BitPacked:
    return std::cref(kProfile48kHz24BitPacked);
  case AudioFormat::kPcm16Bit:
    return std::cref(kProfile48kHz16Bit);
  }
  return std::nullopt;
}

} // namespace clak2

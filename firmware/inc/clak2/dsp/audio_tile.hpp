#pragma once

#include <array>
#include <cstddef>
#include <span>

#include "clak2/common.hpp"

/// @file audio_tile.hpp
/// @brief Statically allocated stereo float audio tile buffer for block-wise
/// DSP processing.

namespace clak2::dsp {

/// @brief Statically allocated intermediate stereo audio tile holding up to
/// MaxFrames.
template <size_t MaxFrames> class StereoAudioTile {
public:
  static constexpr size_t kMaxFrames = MaxFrames;
  static_assert(MaxFrames > 0, "StereoAudioTile requires positive MaxFrames");

  constexpr StereoAudioTile() noexcept = default;

  [[nodiscard]] constexpr size_t CapacityFrames() const noexcept {
    return MaxFrames;
  }

  [[nodiscard]] constexpr auto AllFrames(this auto &self) noexcept {
    return std::span(self.frames_);
  }

  constexpr void Clear() noexcept { frames_.fill(StereoFrame{}); }

private:
  alignas(8) std::array<StereoFrame, MaxFrames> frames_{};
};

} // namespace clak2::dsp

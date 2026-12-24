#pragma once

#include <cstdint>

#include "clak2/common.hpp"

/// @file audio_callbacks.hpp
/// @brief Portable UAC1 control/interface/bus-event handlers and TinyUSB
/// callback bridges for CLAK2.

namespace clak2::usb {

/// @brief Target post-USB-write ep_out_ff level in stereo frames for TinyUSB
/// AUDIO_FEEDBACK_METHOD_FIFO_COUNT.
/// - At 48 kHz, SAI2 DMA drains 96 frames every 2 ms while USB delivers 48
///   frames every 1 ms (avg min + 72); targeting 120 frames yields min = 48
///   frames (1.0 ms underrun margin) and max = 144 frames.
/// - At 96 kHz, SAI2 DMA drains 96 frames every 1 ms while USB delivers 96
///   frames every 1 ms; targeting 192 frames yields min = 96 frames (1.0 ms
///   underrun margin) and max = 192 frames (1152 B in the 2328 B Alt 1 FIFO).
inline constexpr uint16_t kFeedbackFifoTargetFrames48k = 120U;
inline constexpr uint16_t kFeedbackFifoTargetFrames96k = 192U;

/// @brief Computed TinyUSB feedback configuration for an alternate interface.
struct AudioFeedbackConfig {
  bool enabled{false};
  uint32_t sample_freq_hz{0U};
  uint16_t fifo_threshold_bytes{0U};
};

/// @brief Application hooks invoked by USB audio control and bus callbacks.
struct AudioSystemHooks {
  void *context{nullptr};
  void (*on_stream_start)(void *ctx, AudioFormat format,
                          uint32_t sample_rate_hz) noexcept {nullptr};
  void (*on_stream_stop)(void *ctx) noexcept {nullptr};
  void (*on_host_mute)(void *ctx, bool muted) noexcept {nullptr};
  void (*on_usb_suspend)(void *ctx) noexcept {nullptr};
  void (*on_usb_resume)(void *ctx) noexcept {nullptr};
  void (*on_usb_mount)(void *ctx) noexcept {nullptr};
  void (*on_usb_unmount)(void *ctx) noexcept {nullptr};
};

void RegisterAudioSystemHooks(AudioSystemHooks hooks) noexcept;
void ResetAudioCallbackState() noexcept;

[[nodiscard]] bool HandleSetInterface(uint8_t itf, uint8_t alt) noexcept;
[[nodiscard]] bool HandleCloseEndpoint(uint8_t itf) noexcept;
[[nodiscard]] bool HandleSetSampleRate(uint32_t rate_hz) noexcept;
[[nodiscard]] uint32_t HandleGetSampleRate() noexcept;
[[nodiscard]] bool HandleSetMute(bool muted) noexcept;
[[nodiscard]] bool HandleGetMute() noexcept;
void HandleSuspend() noexcept;
void HandleResume() noexcept;
void HandleMount() noexcept;
void HandleUnmount() noexcept;
[[nodiscard]] uint8_t GetCurrentAltSetting() noexcept;
[[nodiscard]] AudioFeedbackConfig
ComputeAudioFeedbackConfig(uint8_t alt_itf) noexcept;

} // namespace clak2::usb

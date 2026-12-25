#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>

/// @file audio_source.hpp
/// @brief Portable UsbAudioSource concept and TinyUSB EP OUT source driver for
/// CLAK2.

namespace clak2::usb {

/// @brief Result of a single-lock USB FIFO frame read and pre-read level query.
struct UsbAudioReadResult {
  size_t frames_read{0U};
  size_t available_frames_before{0U};
};

/// @brief Concept abstracting an asynchronous USB audio stream source.
template <typename T>
concept UsbAudioSource = requires(T &src, const T &csrc, std::span<uint8_t> dst,
                                  size_t bytes_per_frame) {
  { csrc.AvailableFrames(bytes_per_frame) } noexcept -> std::same_as<size_t>;
  { src.ReadFrames(dst, bytes_per_frame) } noexcept -> std::same_as<size_t>;
  {
    src.ReadFramesWithLevel(dst, bytes_per_frame)
  } noexcept -> std::same_as<UsbAudioReadResult>;
  { src.ClearFifo() } noexcept -> std::same_as<void>;
  { csrc.IsMounted() } noexcept -> std::same_as<bool>;
};

/// @brief Optional backend ops table for deterministic host unit testing.
struct UsbAudioBackendOps {
  void *context{nullptr};
  uint16_t (*available_bytes)(void *ctx) noexcept {nullptr};
  uint16_t (*read_bytes)(void *ctx, uint8_t *dst,
                         uint16_t max_bytes) noexcept {nullptr};
  void (*clear_fifo)(void *ctx) noexcept {nullptr};
  bool (*is_mounted)(void *ctx) noexcept {nullptr};
  void (*enter_critical)(void *ctx) noexcept {nullptr};
  void (*exit_critical)(void *ctx) noexcept {nullptr};
};

/// @brief TinyUSB UAC1 audio source driver enforcing whole-frame FIFO reads and
/// BASEPRI critical sections.
class TinyUsbAudioSourceDriver {
public:
  constexpr TinyUsbAudioSourceDriver() noexcept = default;

  explicit constexpr TinyUsbAudioSourceDriver(UsbAudioBackendOps ops) noexcept
      : ops_(ops) {}

  TinyUsbAudioSourceDriver(const TinyUsbAudioSourceDriver &) = delete;
  TinyUsbAudioSourceDriver &
  operator=(const TinyUsbAudioSourceDriver &) = delete;
  TinyUsbAudioSourceDriver(TinyUsbAudioSourceDriver &&) = delete;
  TinyUsbAudioSourceDriver &operator=(TinyUsbAudioSourceDriver &&) = delete;

  void SetBackendOps(UsbAudioBackendOps ops) noexcept { ops_ = ops; }

  [[nodiscard]] size_t AvailableFrames(size_t bytes_per_frame) const noexcept;
  size_t ReadFrames(std::span<uint8_t> dst, size_t bytes_per_frame) noexcept;
  [[nodiscard]] UsbAudioReadResult
  ReadFramesWithLevel(std::span<uint8_t> dst, size_t bytes_per_frame) noexcept;
  void ClearFifo() noexcept;
  [[nodiscard]] bool IsMounted() const noexcept;

private:
  UsbAudioBackendOps ops_{};
};

static_assert(UsbAudioSource<TinyUsbAudioSourceDriver>,
              "TinyUsbAudioSourceDriver must satisfy UsbAudioSource");

} // namespace clak2::usb

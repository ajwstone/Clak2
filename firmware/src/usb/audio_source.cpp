#include "clak2/usb/audio_source.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/platform.hpp"

#if CLAK2_ARM_TARGET
#include "clak2/pal/nvic.hpp"
#include "tusb.h"
#endif

namespace clak2::usb {
namespace {

class ScopedUsbCriticalSection {
public:
  explicit ScopedUsbCriticalSection(const UsbAudioBackendOps &ops) noexcept
      : ops_(ops) {
    if (ops_.enter_critical != nullptr) {
      ops_.enter_critical(ops_.context);
    } else {
#if CLAK2_ARM_TARGET
      prev_basepri_ = __get_BASEPRI();
      __set_BASEPRI_MAX(pal::InterruptPriority::kBasepriMaskUsb);
      DataSyncBarrier();
      InstructionSyncBarrier();
#endif
    }
  }

  ~ScopedUsbCriticalSection() noexcept {
    if (ops_.enter_critical != nullptr) {
      if (ops_.exit_critical != nullptr) {
        ops_.exit_critical(ops_.context);
      }
    } else {
#if CLAK2_ARM_TARGET
      __set_BASEPRI(prev_basepri_);
      InstructionSyncBarrier();
#endif
    }
  }

  ScopedUsbCriticalSection(const ScopedUsbCriticalSection &) = delete;
  ScopedUsbCriticalSection &
  operator=(const ScopedUsbCriticalSection &) = delete;
  ScopedUsbCriticalSection(ScopedUsbCriticalSection &&) = delete;
  ScopedUsbCriticalSection &operator=(ScopedUsbCriticalSection &&) = delete;

private:
  const UsbAudioBackendOps &ops_;
#if CLAK2_ARM_TARGET
  uint32_t prev_basepri_{0U};
#endif
};

[[nodiscard]] uint16_t
ReadAvailableBytes(const UsbAudioBackendOps &ops) noexcept {
  if (ops.available_bytes != nullptr) {
    return ops.available_bytes(ops.context);
  }
#if CLAK2_ARM_TARGET
  return tud_audio_available();
#else
  return 0U;
#endif
}

uint16_t ReadBytesFromBackend(const UsbAudioBackendOps &ops, uint8_t *dst,
                              uint16_t max_bytes) noexcept {
  if (ops.read_bytes != nullptr) {
    return ops.read_bytes(ops.context, dst, max_bytes);
  }
#if CLAK2_ARM_TARGET
  return tud_audio_read(dst, max_bytes);
#else
  (void)dst;
  (void)max_bytes;
  return 0U;
#endif
}

} // namespace

size_t TinyUsbAudioSourceDriver::AvailableFrames(
    size_t bytes_per_frame) const noexcept {
  if (bytes_per_frame == 0U) {
    return 0U;
  }
  const ScopedUsbCriticalSection lock(ops_);
  return static_cast<size_t>(ReadAvailableBytes(ops_)) / bytes_per_frame;
}

size_t TinyUsbAudioSourceDriver::ReadFrames(std::span<uint8_t> dst,
                                            size_t bytes_per_frame) noexcept {
  return ReadFramesWithLevel(dst, bytes_per_frame).frames_read;
}

UsbAudioReadResult
TinyUsbAudioSourceDriver::ReadFramesWithLevel(std::span<uint8_t> dst,
                                              size_t bytes_per_frame) noexcept {
  if (bytes_per_frame == 0U || dst.empty()) {
    return {};
  }

  const size_t max_dst_frames = dst.size() / bytes_per_frame;
  if (max_dst_frames == 0U) {
    return {};
  }

  const ScopedUsbCriticalSection lock(ops_);
  const size_t whole_avail_frames =
      static_cast<size_t>(ReadAvailableBytes(ops_)) / bytes_per_frame;
  const size_t frames_to_read = std::min(whole_avail_frames, max_dst_frames);
  if (frames_to_read == 0U) {
    return UsbAudioReadResult{
        .frames_read = 0U,
        .available_frames_before = whole_avail_frames,
    };
  }

  // Whole-frame multiple <= ReadAvailableBytes <= UINT16_MAX.
  const auto bytes_to_read =
      static_cast<uint16_t>(frames_to_read * bytes_per_frame);
  const uint16_t bytes_read =
      ReadBytesFromBackend(ops_, dst.data(), bytes_to_read);
  return UsbAudioReadResult{
      .frames_read = static_cast<size_t>(bytes_read) / bytes_per_frame,
      .available_frames_before = whole_avail_frames,
  };
}

CLAK2_AXI_COLD void TinyUsbAudioSourceDriver::ClearFifo() noexcept {
  const ScopedUsbCriticalSection lock(ops_);
  if (ops_.clear_fifo != nullptr) {
    ops_.clear_fifo(ops_.context);
    return;
  }
#if CLAK2_ARM_TARGET
  (void)tud_audio_clear_ep_out_ff();
#endif
}

bool TinyUsbAudioSourceDriver::IsMounted() const noexcept {
  if (ops_.is_mounted != nullptr) {
    return ops_.is_mounted(ops_.context);
  }
#if CLAK2_ARM_TARGET
  return tud_audio_mounted();
#else
  return false;
#endif
}

} // namespace clak2::usb

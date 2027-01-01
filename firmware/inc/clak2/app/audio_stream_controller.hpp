#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/app/platform_traits.hpp"
#include "clak2/audio_profile.hpp"
#include "clak2/common.hpp"
#include "clak2/dsp/audio_tile.hpp"
#include "clak2/dsp/dsp_pipeline.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/pal/sai.hpp"
#include "clak2/pal/timer.hpp"
#include "clak2/pwr/power_fsm.hpp"
#include "clak2/usb/audio_source.hpp"

/// @file audio_stream_controller.hpp
/// @brief Coordinates SAI2 circular DMA, USB ep_out_ff reads, and DSP pipeline
/// for CLAK2. Asynchronous feedback is managed by TinyUSB's built-in
/// AUDIO_FEEDBACK_METHOD_FIFO_COUNT regulator.

namespace clak2::app {

/// @brief Zero-initialized DSP tile and raw PCM staging buffers kept in
/// DTCM `.bss` rather than `.data` LMA.
struct AudioStreamScratch {
  static constexpr size_t kHalfBufferFrames = kSaiDmaHalfStereoFrames;
  static constexpr size_t kMaxBytesPerFrame =
      8U; // >= 6 B/frame (24-bit packed stereo) with alignment headroom
  static constexpr size_t kRawPcmBufferBytes =
      kHalfBufferFrames * kMaxBytesPerFrame;

  dsp::StereoAudioTile<kHalfBufferFrames> tile{};
  alignas(8) std::array<uint8_t, kRawPcmBufferBytes> raw_pcm_buf{};
};

/// @brief Portable audio streaming coordinator parameterized by PlatformTraits.
template <PlatformTraits TPlatform> class AudioStreamController {
public:
  using PowerFsm = pwr::PowerStateMachine<typename TPlatform::PowerHw,
                                          typename TPlatform::Timer>;
  using SaiEngine = pal::SaiAudioDmaEngine<typename TPlatform::SaiTx,
                                           typename TPlatform::SaiDma>;

  static constexpr size_t kHalfBufferFrames =
      AudioStreamScratch::kHalfBufferFrames;
  static constexpr size_t kMaxBytesPerFrame =
      AudioStreamScratch::kMaxBytesPerFrame;
  static constexpr size_t kRawPcmBufferBytes =
      AudioStreamScratch::kRawPcmBufferBytes;
  static constexpr uint32_t kDefaultMaxDmaStallMs = 50U;
  static constexpr uint32_t kMaxRecoveryAttempts = 5U;
  static constexpr uint32_t kRecoveryResetQuietMs = 500U;

  constexpr AudioStreamController(TPlatform::SaiTx &sai, TPlatform::SaiDma &dma,
                                  std::span<SampleQ31> circular_dma_buffer,
                                  TPlatform::UsbSource &usb_source,
                                  TPlatform::Timer &timer,
                                  AudioStreamScratch &scratch) noexcept
      : sai_engine_(sai, dma, circular_dma_buffer), usb_source_(usb_source),
        timer_(timer), scratch_(scratch) {}

  AudioStreamController(const AudioStreamController &) = delete;
  AudioStreamController &operator=(const AudioStreamController &) = delete;
  AudioStreamController(AudioStreamController &&) = delete;
  AudioStreamController &operator=(AudioStreamController &&) = delete;

  /// @brief Starts streaming for the requested format and sample rate.
  /// Stops SAI immediately if the PowerStateMachine rejects transition due to a
  /// latched fault.
  [[nodiscard]] bool StartStream(AudioFormat format, uint32_t sample_rate_hz,
                                 PowerFsm &power_fsm,
                                 bool reset_health_tracking = true) noexcept {
    const auto profile_opt = GetAudioProfile(sample_rate_hz, format);
    if (!profile_opt.has_value()) {
      return false;
    }
    if (stream_fault_stalled_) {
      return false;
    }
    if (!IsRailsOperational(power_fsm.GetState())) {
      return false;
    }

    if (sai_engine_.IsRunning()) {
      StopStream(power_fsm);
      if (!IsRailsOperational(power_fsm.GetState())) {
        return false;
      }
    }

    const AudioPlaybackProfile &profile = profile_opt->get();
    usb_source_.ClearFifo();

    dsp_.SetSampleRate(profile.sample_rate_hz);
    dsp_.Reset();
    last_fifo_frames_.store(0U, std::memory_order_relaxed);
    active_profile_.store(&profile, std::memory_order_release);
    recovery_needed_.store(false, std::memory_order_release);
    if (reset_health_tracking) {
      last_heartbeat_ = sai_engine_.GetHeartbeatCount();
      last_heartbeat_time_ms_ = timer_.GetTickMs();
      last_recovery_time_ms_ = timer_.GetTickMs();
      recovery_attempts_ = 0U;
    }

    const pal::SaiAudioConfig sai_cfg{
        .sample_rate_hz = sample_rate_hz,
        .slot_bits = 32U,
        .channels = static_cast<uint8_t>(kAudioChannels),
    };
    if (const auto res = sai_engine_.Start(sai_cfg); !res) {
      active_profile_.store(nullptr, std::memory_order_release);
      return false;
    }

    if (!power_fsm.RequestStartStreaming()) {
      sai_engine_.Stop();
      active_profile_.store(nullptr, std::memory_order_release);
      return false;
    }

    return true;
  }

  /// @brief Mutes DAC_XSMT before halting SAI/DMA (strict click-free order).
  void StopStream(PowerFsm &power_fsm) noexcept {
    power_fsm.RequestStopStreaming();
    sai_engine_.Stop();
    usb_source_.ClearFifo();
    last_fifo_frames_.store(0U, std::memory_order_relaxed);
    active_profile_.store(nullptr, std::memory_order_release);
    recovery_needed_.store(false, std::memory_order_release);
  }

  /// @brief DMA1_Stream1 half-transfer ISR handler (Priority 2).
  void OnDmaHalfTransferIsr(PowerFsm &power_fsm) noexcept {
    sai_engine_.HandleHalfTransfer(
        [this, &power_fsm](pal::DmaHalf /*half*/,
                           std::span<SampleQ31> out_pcm) noexcept {
          FillHalfBuffer(out_pcm, power_fsm);
        });
  }

  /// @brief DMA1_Stream1 transfer-complete ISR handler (Priority 2).
  void OnDmaTransferCompleteIsr(PowerFsm &power_fsm) noexcept {
    sai_engine_.HandleTransferComplete(
        [this, &power_fsm](pal::DmaHalf /*half*/,
                           std::span<SampleQ31> out_pcm) noexcept {
          FillHalfBuffer(out_pcm, power_fsm);
        });
  }

  /// @brief DMA1_Stream1 error ISR handler (clears flags, defers restart).
  void OnDmaErrorIsr(pal::DmaErrorFlags flags) noexcept {
    sai_engine_.HandleDmaError(flags);
    if (pal::HasAnyError(flags)) {
      recovery_needed_.store(true, std::memory_order_release);
    }
  }

  /// @brief SAI2 error ISR handler (clears flags, defers restart).
  void OnSaiErrorIsr() noexcept {
    sai_engine_.HandleSaiError();
    recovery_needed_.store(true, std::memory_order_release);
  }

  /// @brief Restarts streaming from superloop context if an error ISR flagged
  /// recovery.
  [[nodiscard]] bool ServiceRecovery(PowerFsm &power_fsm) noexcept {
    if (!recovery_needed_.exchange(false, std::memory_order_acq_rel)) {
      return false;
    }
    const AudioPlaybackProfile *profile =
        active_profile_.load(std::memory_order_relaxed);
    if (profile == nullptr || !IsRailsOperational(power_fsm.GetState())) {
      StopStream(power_fsm);
      return false;
    }
    if (recovery_attempts_ >= kMaxRecoveryAttempts) {
      StopStream(power_fsm);
      stream_fault_stalled_ = true;
      return false;
    }
    ++recovery_attempts_;
    last_recovery_time_ms_ = timer_.GetTickMs();
    const AudioFormat fmt = profile->format;
    const uint32_t rate = profile->sample_rate_hz;
    StopStream(power_fsm);
    const bool ok = StartStream(fmt, rate, power_fsm, false);
    if (!ok) {
      stream_fault_stalled_ = true;
    }
    return ok;
  }

  /// @brief Verifies DMA heartbeat is advancing for IWDG1 supervision.
  [[nodiscard]] bool
  CheckDmaHealth(uint32_t now_ms,
                 uint32_t max_stall_ms = kDefaultMaxDmaStallMs) noexcept {
    if (stream_fault_stalled_) {
      return false;
    }
    if (!IsStreaming()) {
      return true;
    }
    const uint32_t hb = sai_engine_.GetHeartbeatCount();
    if (hb != last_heartbeat_) {
      last_heartbeat_ = hb;
      last_heartbeat_time_ms_ = now_ms;
      if (recovery_attempts_ > 0U &&
          pal::HasElapsedMs(now_ms, last_recovery_time_ms_,
                            kRecoveryResetQuietMs)) {
        recovery_attempts_ = 0U;
      }
      return true;
    }
    return !pal::HasElapsedMs(now_ms, last_heartbeat_time_ms_, max_stall_ms);
  }

  [[nodiscard]] bool IsStreaming() const noexcept {
    return active_profile_.load(std::memory_order_relaxed) != nullptr;
  }

  [[nodiscard]] bool NeedsRecovery() const noexcept {
    return recovery_needed_.load(std::memory_order_acquire);
  }

  [[nodiscard]] uint32_t GetDmaHeartbeatCount() const noexcept {
    return sai_engine_.GetHeartbeatCount();
  }

  [[nodiscard]] uint32_t GetDmaErrorCount() const noexcept {
    return sai_engine_.GetDmaErrorCount();
  }

  [[nodiscard]] uint32_t GetSaiErrorCount() const noexcept {
    return sai_engine_.GetSaiErrorCount();
  }

  [[nodiscard]] uint32_t GetUnderrunCount() const noexcept {
    return underrun_count_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] uint32_t GetLastFifoFrames() const noexcept {
    return last_fifo_frames_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] dsp::DspPipeline &GetDspPipeline() noexcept { return dsp_; }

private:
  void FillHalfBuffer(std::span<SampleQ31> out_pcm,
                      const PowerFsm &power_fsm) noexcept {
    if (!IsAudioPermitted(power_fsm.GetState())) {
      std::ranges::fill(out_pcm, SampleQ31{0});
      return;
    }
    const AudioPlaybackProfile *profile =
        active_profile_.load(std::memory_order_acquire);
    if (profile == nullptr) {
      std::ranges::fill(out_pcm, SampleQ31{0});
      return;
    }

    const size_t target_frames =
        std::min(out_pcm.size() / kAudioChannels, kHalfBufferFrames);
    const size_t bytes_per_frame = profile->bytes_per_pair;
    const size_t requested_bytes = target_frames * bytes_per_frame;

    // Single BASEPRI = 0x10 critical section inside ReadFramesWithLevel():
    // outer DMA1_Stream1 (Prio 2) -> inner OTG_HS (Prio 1).
    const usb::UsbAudioReadResult read_res = usb_source_.ReadFramesWithLevel(
        std::span<uint8_t>{scratch_.raw_pcm_buf}.subspan(0U, requested_bytes),
        bytes_per_frame);
    last_fifo_frames_.store(
        static_cast<uint32_t>(read_res.available_frames_before),
        std::memory_order_relaxed);

    const size_t valid_frames = dsp_.UnpackAndProcessToQ31(
        std::span<const uint8_t>{scratch_.raw_pcm_buf}.subspan(
            0U, read_res.frames_read * bytes_per_frame),
        profile->format, scratch_.tile.AllFrames().subspan(0U, target_frames),
        out_pcm.subspan(0U, target_frames * kAudioChannels));
    if (valid_frames < target_frames) {
      underrun_count_.fetch_add(1U, std::memory_order_relaxed);
    }
  }

  SaiEngine sai_engine_;
  TPlatform::UsbSource &usb_source_;
  TPlatform::Timer &timer_;
  AudioStreamScratch &scratch_;
  dsp::DspPipeline dsp_{};
  static_assert(std::atomic<const AudioPlaybackProfile *>::is_always_lock_free,
                "active_profile_ must be lock-free atomic for DMA1 ISR");
  static_assert(std::atomic<bool>::is_always_lock_free,
                "recovery_needed_ must be lock-free atomic for DMA1/SAI2 ISR");
  static_assert(std::atomic<uint32_t>::is_always_lock_free,
                "stream telemetry counters must be lock-free atomics");
  std::atomic<const AudioPlaybackProfile *> active_profile_{nullptr};
  std::atomic<bool> recovery_needed_{false};
  std::atomic<uint32_t> underrun_count_{0U};
  std::atomic<uint32_t> last_fifo_frames_{0U};
  uint32_t last_heartbeat_{0U};
  uint32_t last_heartbeat_time_ms_{0U};
  uint32_t last_recovery_time_ms_{0U};
  uint32_t recovery_attempts_{0U};
  bool stream_fault_stalled_{false};
};

} // namespace clak2::app

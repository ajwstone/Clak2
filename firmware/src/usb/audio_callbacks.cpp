#include "clak2/usb/audio_callbacks.hpp"

#include <cstdint>

#include "clak2/audio_profile.hpp"
#include "clak2/common.hpp"
#include "clak2/platform.hpp"
#include "clak2/usb/usb_descriptors.hpp"

#if CLAK2_ARM_TARGET
#include <array>

#include "tusb.h"
#endif

static_assert(clak2::usb::kEpOutMaxPacketAlt1 ==
              ((clak2::kAudioSampleRate96k / 1000U) + 1U) *
                  clak2::kProfile96kHz24BitPacked.bytes_per_pair);
static_assert(clak2::usb::kEpOutMaxPacketAlt2 ==
              ((clak2::kAudioSampleRate48k / 1000U) + 1U) *
                  clak2::kProfile48kHz16Bit.bytes_per_pair);
#if CLAK2_ARM_TARGET
static_assert(CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX == clak2::kAudioChannels);
static_assert(CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_RX ==
              clak2::kProfile96kHz24BitPacked.bytes_per_sample);
static_assert(CFG_TUD_AUDIO_FUNC_1_MAX_SAMPLE_RATE_FS ==
              clak2::kAudioSampleRate96k);
static_assert(CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_FS ==
              clak2::usb::kEpOutMaxPacketAlt1);
static_assert(CFG_TUD_VENDOR_EPSIZE == clak2::usb::kEpVendorMaxPacket);
#endif

namespace clak2::usb {
namespace {

struct AudioCallbackState {
  AudioSystemHooks hooks{};
  uint8_t current_alt{kAltZeroBandwidth};
  uint32_t current_sample_rate_hz{kAudioSampleRate96k};
  bool host_muted{false};

  void ResetAll() noexcept {
    hooks = AudioSystemHooks{};
    current_alt = kAltZeroBandwidth;
    current_sample_rate_hz = kAudioSampleRate96k;
    host_muted = false;
  }

  void NotifyStreamStart() const noexcept {
    if (hooks.on_stream_start == nullptr) {
      return;
    }
    switch (current_alt) {
    case kAlt24BitPacked:
      hooks.on_stream_start(hooks.context, AudioFormat::kPcm24BitPacked,
                            current_sample_rate_hz);
      break;
    case kAlt16Bit:
      hooks.on_stream_start(hooks.context, AudioFormat::kPcm16Bit,
                            current_sample_rate_hz);
      break;
    default:
      break;
    }
  }

  void ResetToZeroBandwidth(bool reset_rate = true) noexcept {
    current_alt = kAltZeroBandwidth;
    if (reset_rate) {
      current_sample_rate_hz = kAudioSampleRate96k;
    }
    if (hooks.on_stream_stop != nullptr) {
      hooks.on_stream_stop(hooks.context);
    }
  }
};

AudioCallbackState g_state{};

} // namespace

void RegisterAudioSystemHooks(AudioSystemHooks hooks) noexcept {
  g_state.hooks = hooks;
}

void ResetAudioCallbackState() noexcept { g_state.ResetAll(); }

bool HandleSetInterface(uint8_t itf, uint8_t alt) noexcept {
  if (itf != kItfAudioStreaming) {
    return false;
  }

  switch (alt) {
  case kAltZeroBandwidth:
    g_state.ResetToZeroBandwidth();
    return true;
  case kAlt24BitPacked:
    g_state.current_alt = kAlt24BitPacked;
    g_state.NotifyStreamStart();
    return true;
  case kAlt16Bit:
    g_state.current_alt = kAlt16Bit;
    g_state.current_sample_rate_hz = kAudioSampleRate48k;
    g_state.NotifyStreamStart();
    return true;
  default:
    return false;
  }
}

bool HandleCloseEndpoint(uint8_t itf) noexcept {
  if (itf != kItfAudioStreaming) {
    return false;
  }
  // Preserve current_sample_rate_hz across same-alt re-open; rate resets only
  // on explicit Alt 0, mount, or unmount.
  g_state.ResetToZeroBandwidth(false);
  return true;
}

bool HandleSetSampleRate(uint32_t rate_hz) noexcept {
  if (g_state.current_alt == kAlt16Bit) {
    if (rate_hz != kAudioSampleRate48k) {
      return false;
    }
  } else if (rate_hz != kAudioSampleRate48k && rate_hz != kAudioSampleRate96k) {
    return false;
  }
  const bool rate_changed = (rate_hz != g_state.current_sample_rate_hz);
  g_state.current_sample_rate_hz = rate_hz;
  if (rate_changed && g_state.current_alt == kAlt24BitPacked) {
    g_state.NotifyStreamStart();
  }
  return true;
}

uint32_t HandleGetSampleRate() noexcept {
  return g_state.current_sample_rate_hz;
}

bool HandleSetMute(bool muted) noexcept {
  g_state.host_muted = muted;
  if (g_state.hooks.on_host_mute != nullptr) {
    g_state.hooks.on_host_mute(g_state.hooks.context, muted);
  }
  return true;
}

bool HandleGetMute() noexcept { return g_state.host_muted; }

void HandleSuspend() noexcept {
  if (g_state.hooks.on_usb_suspend != nullptr) {
    g_state.hooks.on_usb_suspend(g_state.hooks.context);
  }
  if (g_state.hooks.on_stream_stop != nullptr) {
    g_state.hooks.on_stream_stop(g_state.hooks.context);
  }
}

void HandleResume() noexcept {
  if (g_state.hooks.on_usb_resume != nullptr) {
    g_state.hooks.on_usb_resume(g_state.hooks.context);
  }
  g_state.NotifyStreamStart();
}

void HandleMount() noexcept {
  if (g_state.hooks.on_usb_mount != nullptr) {
    g_state.hooks.on_usb_mount(g_state.hooks.context);
  }
  g_state.ResetToZeroBandwidth();
}

void HandleUnmount() noexcept {
  if (g_state.hooks.on_usb_unmount != nullptr) {
    g_state.hooks.on_usb_unmount(g_state.hooks.context);
  }
  g_state.ResetToZeroBandwidth();
}

uint8_t GetCurrentAltSetting() noexcept { return g_state.current_alt; }

AudioFeedbackConfig ComputeAudioFeedbackConfig(uint8_t alt_itf) noexcept {
  switch (alt_itf) {
  case kAlt24BitPacked: {
    const uint16_t target_frames =
        (g_state.current_sample_rate_hz == kAudioSampleRate96k)
            ? kFeedbackFifoTargetFrames96k
            : kFeedbackFifoTargetFrames48k;
    return AudioFeedbackConfig{
        .enabled = true,
        .sample_freq_hz = g_state.current_sample_rate_hz,
        .fifo_threshold_bytes = static_cast<uint16_t>(
            target_frames * kProfile48kHz24BitPacked.bytes_per_pair),
    };
  }
  case kAlt16Bit:
    return AudioFeedbackConfig{
        .enabled = true,
        .sample_freq_hz = kAudioSampleRate48k,
        .fifo_threshold_bytes = static_cast<uint16_t>(
            kFeedbackFifoTargetFrames48k * kProfile48kHz16Bit.bytes_per_pair),
    };
  default:
    return AudioFeedbackConfig{};
  }
}

} // namespace clak2::usb

#if CLAK2_ARM_TARGET
extern "C" {

bool tud_audio_set_itf_cb(uint8_t rhport,
                          tusb_control_request_t const *p_request) {
  (void)rhport;
  const uint8_t itf = tu_u16_low(p_request->wIndex);
  const uint8_t alt = tu_u16_low(p_request->wValue);
  return clak2::usb::HandleSetInterface(itf, alt);
}

bool tud_audio_set_itf_close_ep_cb(uint8_t rhport,
                                   tusb_control_request_t const *p_request) {
  (void)rhport;
  const uint8_t itf = tu_u16_low(p_request->wIndex);
  return clak2::usb::HandleCloseEndpoint(itf);
}

bool tud_audio_set_req_entity_cb(uint8_t rhport,
                                 tusb_control_request_t const *p_request,
                                 uint8_t *pBuff) {
  (void)rhport;
  const uint8_t entity_id = tu_u16_high(p_request->wIndex);
  const uint8_t ctrl_sel = tu_u16_high(p_request->wValue);
  if (entity_id == clak2::usb::kEntityFeatureUnit &&
      ctrl_sel == AUDIO10_FU_CTRL_MUTE &&
      p_request->bRequest == AUDIO10_CS_REQ_SET_CUR &&
      p_request->wLength >= 1U) {
    return clak2::usb::HandleSetMute(pBuff[0] != 0U);
  }
  return false;
}

bool tud_audio_get_req_entity_cb(uint8_t rhport,
                                 tusb_control_request_t const *p_request) {
  const uint8_t entity_id = tu_u16_high(p_request->wIndex);
  const uint8_t ctrl_sel = tu_u16_high(p_request->wValue);
  if (entity_id == clak2::usb::kEntityFeatureUnit &&
      ctrl_sel == AUDIO10_FU_CTRL_MUTE &&
      p_request->bRequest == AUDIO10_CS_REQ_GET_CUR) {
    uint8_t muted = clak2::usb::HandleGetMute() ? 1U : 0U;
    return tud_audio_buffer_and_schedule_control_xfer(rhport, p_request, &muted,
                                                      sizeof(muted));
  }
  return false;
}

bool tud_audio_set_req_ep_cb(uint8_t rhport,
                             tusb_control_request_t const *p_request,
                             uint8_t *pBuff) {
  (void)rhport;
  const uint8_t ep = tu_u16_low(p_request->wIndex);
  const uint8_t ctrl_sel = tu_u16_high(p_request->wValue);
  if (ep == clak2::usb::kEpOutAudio &&
      ctrl_sel == AUDIO10_EP_CTRL_SAMPLING_FREQ &&
      p_request->bRequest == AUDIO10_CS_REQ_SET_CUR &&
      p_request->wLength >= 3U) {
    const uint32_t rate_hz = static_cast<uint32_t>(pBuff[0]) |
                             (static_cast<uint32_t>(pBuff[1]) << 8U) |
                             (static_cast<uint32_t>(pBuff[2]) << 16U);
    return clak2::usb::HandleSetSampleRate(rate_hz);
  }
  return false;
}

bool tud_audio_get_req_ep_cb(uint8_t rhport,
                             tusb_control_request_t const *p_request) {
  const uint8_t ep = tu_u16_low(p_request->wIndex);
  const uint8_t ctrl_sel = tu_u16_high(p_request->wValue);
  if (ep == clak2::usb::kEpOutAudio &&
      ctrl_sel == AUDIO10_EP_CTRL_SAMPLING_FREQ &&
      p_request->bRequest == AUDIO10_CS_REQ_GET_CUR) {
    const uint32_t rate_hz = clak2::usb::HandleGetSampleRate();
    std::array<uint8_t, 3> rate_buf = {
        static_cast<uint8_t>(rate_hz & 0xFFU),
        static_cast<uint8_t>((rate_hz >> 8U) & 0xFFU),
        static_cast<uint8_t>((rate_hz >> 16U) & 0xFFU),
    };
    return tud_audio_buffer_and_schedule_control_xfer(
        rhport, p_request, rate_buf.data(),
        static_cast<uint16_t>(rate_buf.size()));
  }
  return false;
}

void tud_audio_feedback_params_cb(uint8_t func_id, uint8_t alt_itf,
                                  audio_feedback_params_t *feedback_param) {
  const auto cfg = clak2::usb::ComputeAudioFeedbackConfig(alt_itf);
  if (!cfg.enabled) {
    feedback_param->method = AUDIO_FEEDBACK_METHOD_DISABLED;
    return;
  }
  feedback_param->method = AUDIO_FEEDBACK_METHOD_FIFO_COUNT;
  feedback_param->sample_freq = cfg.sample_freq_hz;
  feedback_param->fifo_count.fifo_threshold = cfg.fifo_threshold_bytes;
  // Seed initial 16.16 feedback value to nominal (cfg.sample_freq_hz / 1000,
  // e.g., 96.0 or 48.0 frames/ms). In TinyUSB 0.21.0, audiod_set_interface()
  // sends feedback packet #1 (0x000000) before calling
  // audiod_fb_params_prepare(), so nominal_1616 takes effect from packet #2
  // onward (audiod_fb_params_prepare() does not write audio->feedback.value).
  const uint32_t nominal_1616 = (cfg.sample_freq_hz / 1000U) << 16U;
  (void)tud_audio_n_fb_set(func_id, nominal_1616);
}

void tud_suspend_cb(bool remote_wakeup_en) {
  (void)remote_wakeup_en;
  clak2::usb::HandleSuspend();
}

void tud_resume_cb(void) { clak2::usb::HandleResume(); }

void tud_mount_cb(void) { clak2::usb::HandleMount(); }

void tud_umount_cb(void) { clak2::usb::HandleUnmount(); }

} // extern "C"
#endif

#include "clak2/usb/audio_callbacks.hpp"
#include "clak2/usb/audio_source.hpp"
#include "clak2/usb/usb_descriptors.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <gtest/gtest.h>

namespace clak2::usb {
namespace {

struct FakeUsbAudioBackend {
  std::vector<uint8_t> fifo{};
  bool mounted{true};
  uint32_t clear_fifo_calls{0U};
  uint32_t enter_critical_calls{0U};
  uint32_t exit_critical_calls{0U};
  int32_t active_critical_depth{0};
  int32_t max_critical_depth{0};
  bool underflow_detected{false};

  static uint16_t AvailableBytes(void *ctx) noexcept {
    const auto *self = static_cast<const FakeUsbAudioBackend *>(ctx);
    return static_cast<uint16_t>(self->fifo.size());
  }

  static uint16_t ReadBytes(void *ctx, uint8_t *dst,
                            uint16_t max_bytes) noexcept {
    auto *self = static_cast<FakeUsbAudioBackend *>(ctx);
    const size_t n =
        std::min(static_cast<size_t>(max_bytes), self->fifo.size());
    if (n > 0U) {
      std::copy_n(self->fifo.begin(), n, dst);
      self->fifo.erase(self->fifo.begin(),
                       self->fifo.begin() + static_cast<std::ptrdiff_t>(n));
    }
    return static_cast<uint16_t>(n);
  }

  static void ClearFifo(void *ctx) noexcept {
    auto *self = static_cast<FakeUsbAudioBackend *>(ctx);
    self->fifo.clear();
    ++self->clear_fifo_calls;
  }

  static bool IsMounted(void *ctx) noexcept {
    const auto *self = static_cast<const FakeUsbAudioBackend *>(ctx);
    return self->mounted;
  }

  static void EnterCritical(void *ctx) noexcept {
    auto *self = static_cast<FakeUsbAudioBackend *>(ctx);
    ++self->enter_critical_calls;
    ++self->active_critical_depth;
    if (self->active_critical_depth > self->max_critical_depth) {
      self->max_critical_depth = self->active_critical_depth;
    }
  }

  static void ExitCritical(void *ctx) noexcept {
    auto *self = static_cast<FakeUsbAudioBackend *>(ctx);
    ++self->exit_critical_calls;
    --self->active_critical_depth;
    if (self->active_critical_depth < 0) {
      self->underflow_detected = true;
    }
  }

  [[nodiscard]] UsbAudioBackendOps MakeOps() noexcept {
    return UsbAudioBackendOps{
        .context = this,
        .available_bytes = &AvailableBytes,
        .read_bytes = &ReadBytes,
        .clear_fifo = &ClearFifo,
        .is_mounted = &IsMounted,
        .enter_critical = &EnterCritical,
        .exit_critical = &ExitCritical,
    };
  }
};

struct CallbackRecorder {
  uint32_t start_count{0U};
  AudioFormat last_format{AudioFormat::kPcm16Bit};
  uint32_t last_rate_hz{0U};

  uint32_t stop_count{0U};

  uint32_t mute_count{0U};
  bool last_muted{false};

  uint32_t suspend_count{0U};
  uint32_t resume_count{0U};
  uint32_t mount_count{0U};
  uint32_t unmount_count{0U};

  static void OnStart(void *ctx, AudioFormat fmt, uint32_t rate_hz) noexcept {
    auto *self = static_cast<CallbackRecorder *>(ctx);
    ++self->start_count;
    self->last_format = fmt;
    self->last_rate_hz = rate_hz;
  }

  static void OnStop(void *ctx) noexcept {
    auto *self = static_cast<CallbackRecorder *>(ctx);
    ++self->stop_count;
  }

  static void OnMute(void *ctx, bool muted) noexcept {
    auto *self = static_cast<CallbackRecorder *>(ctx);
    ++self->mute_count;
    self->last_muted = muted;
  }

  static void OnSuspend(void *ctx) noexcept {
    auto *self = static_cast<CallbackRecorder *>(ctx);
    ++self->suspend_count;
  }

  static void OnResume(void *ctx) noexcept {
    auto *self = static_cast<CallbackRecorder *>(ctx);
    ++self->resume_count;
  }

  static void OnMount(void *ctx) noexcept {
    auto *self = static_cast<CallbackRecorder *>(ctx);
    ++self->mount_count;
  }

  static void OnUnmount(void *ctx) noexcept {
    auto *self = static_cast<CallbackRecorder *>(ctx);
    ++self->unmount_count;
  }

  [[nodiscard]] AudioSystemHooks MakeHooks() noexcept {
    return AudioSystemHooks{
        .context = this,
        .on_stream_start = &OnStart,
        .on_stream_stop = &OnStop,
        .on_host_mute = &OnMute,
        .on_usb_suspend = &OnSuspend,
        .on_usb_resume = &OnResume,
        .on_usb_mount = &OnMount,
        .on_usb_unmount = &OnUnmount,
    };
  }
};

class AudioCallbacksTest : public ::testing::Test {
protected:
  void SetUp() override { ResetAudioCallbackState(); }

  void TearDown() override { ResetAudioCallbackState(); }
};

TEST(AudioSourceTest, OddByteCountReadsOnlyWholeFramesWithBalancedLocks) {
  FakeUsbAudioBackend backend{};
  for (uint8_t i = 0U; i < 19U; ++i) {
    backend.fifo.push_back(static_cast<uint8_t>(0x10U + i));
  }

  TinyUsbAudioSourceDriver src{backend.MakeOps()};

  // 19 bytes at 8 bytes/frame -> 2 whole frames (16 bytes), 3 bytes remain.
  EXPECT_EQ(src.AvailableFrames(8U), 2U);
  EXPECT_EQ(backend.enter_critical_calls, backend.exit_critical_calls);
  EXPECT_EQ(backend.active_critical_depth, 0);

  std::array<uint8_t, 32U> dst{};
  dst.fill(0xAAU);
  const size_t read_frames = src.ReadFrames(dst, 8U);
  EXPECT_EQ(read_frames, 2U);
  EXPECT_EQ(backend.enter_critical_calls, backend.exit_critical_calls);
  EXPECT_EQ(backend.active_critical_depth, 0);
  EXPECT_EQ(backend.max_critical_depth, 1);
  EXPECT_FALSE(backend.underflow_detected);

  for (size_t i = 0U; i < 16U; ++i) {
    EXPECT_EQ(dst[i], static_cast<uint8_t>(0x10U + i));
  }
  for (size_t i = 16U; i < dst.size(); ++i) {
    EXPECT_EQ(dst[i], uint8_t{0xAAU});
  }

  // Remaining 3 bytes are left intact and never partially read.
  ASSERT_EQ(backend.fifo.size(), 3U);
  EXPECT_EQ(backend.fifo[0], uint8_t{0x20U});
  EXPECT_EQ(backend.fifo[1], uint8_t{0x21U});
  EXPECT_EQ(backend.fifo[2], uint8_t{0x22U});

  EXPECT_EQ(src.AvailableFrames(8U), 0U);
  EXPECT_EQ(src.ReadFrames(dst, 8U), 0U);
  EXPECT_EQ(backend.fifo.size(), 3U);
  EXPECT_EQ(backend.enter_critical_calls, backend.exit_critical_calls);
}

TEST(AudioSourceTest, ReadFramesWithLevelReportsPreReadLevelWithSingleLock) {
  {
    FakeUsbAudioBackend backend{};
    for (uint8_t i = 0U; i < 19U; ++i) {
      backend.fifo.push_back(static_cast<uint8_t>(0x10U + i));
    }

    TinyUsbAudioSourceDriver src{backend.MakeOps()};
    std::array<uint8_t, 8U> dst{};
    dst.fill(0xAAU);

    const UsbAudioReadResult res = src.ReadFramesWithLevel(dst, 8U);
    EXPECT_EQ(res.available_frames_before, 2U);
    EXPECT_EQ(res.frames_read, 1U);
    EXPECT_EQ(backend.enter_critical_calls, 1U);
    EXPECT_EQ(backend.exit_critical_calls, 1U);
    EXPECT_EQ(backend.active_critical_depth, 0);
    EXPECT_EQ(backend.max_critical_depth, 1);
    EXPECT_FALSE(backend.underflow_detected);
    for (size_t i = 0U; i < 8U; ++i) {
      EXPECT_EQ(dst[i], static_cast<uint8_t>(0x10U + i));
    }
    EXPECT_EQ(backend.fifo.size(), 11U);
  }

  {
    FakeUsbAudioBackend backend{};
    TinyUsbAudioSourceDriver src{backend.MakeOps()};
    std::array<uint8_t, 8U> dst{};

    const UsbAudioReadResult res = src.ReadFramesWithLevel(dst, 8U);
    EXPECT_EQ(res.available_frames_before, 0U);
    EXPECT_EQ(res.frames_read, 0U);
    EXPECT_EQ(backend.enter_critical_calls, 1U);
    EXPECT_EQ(backend.exit_critical_calls, 1U);
    EXPECT_EQ(backend.active_critical_depth, 0);
  }

  {
    FakeUsbAudioBackend backend{};
    backend.fifo = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U};
    TinyUsbAudioSourceDriver src{backend.MakeOps()};
    std::array<uint8_t, 8U> dst{};

    const UsbAudioReadResult zero_bpf = src.ReadFramesWithLevel(dst, 0U);
    EXPECT_EQ(zero_bpf.frames_read, 0U);
    EXPECT_EQ(zero_bpf.available_frames_before, 0U);

    const UsbAudioReadResult small_dst =
        src.ReadFramesWithLevel(std::span<uint8_t>{dst}.subspan(0U, 4U), 8U);
    EXPECT_EQ(small_dst.frames_read, 0U);
    EXPECT_EQ(small_dst.available_frames_before, 0U);

    EXPECT_EQ(backend.enter_critical_calls, 0U);
    EXPECT_EQ(backend.exit_critical_calls, 0U);
    EXPECT_EQ(backend.active_critical_depth, 0);
    EXPECT_EQ(backend.fifo.size(), 8U);
  }
}

TEST(AudioSourceTest, ZeroBytesPerFrameAndSmallDstReturnZeroSafely) {
  FakeUsbAudioBackend backend{};
  backend.fifo = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U};
  TinyUsbAudioSourceDriver src{backend.MakeOps()};

  std::array<uint8_t, 16U> dst{};
  EXPECT_EQ(src.AvailableFrames(0U), 0U);
  EXPECT_EQ(src.ReadFrames(dst, 0U), 0U);
  EXPECT_EQ(src.ReadFrames(std::span<uint8_t>{dst}.subspan(0U, 4U), 8U), 0U);
  EXPECT_EQ(backend.fifo.size(), 8U);
  EXPECT_EQ(backend.enter_critical_calls, backend.exit_critical_calls);
}

TEST(AudioSourceTest, ClearAndMountedForwardToBackend) {
  FakeUsbAudioBackend backend{};
  backend.fifo = {1U, 2U, 3U, 4U};
  TinyUsbAudioSourceDriver src{backend.MakeOps()};

  EXPECT_TRUE(src.IsMounted());
  backend.mounted = false;
  EXPECT_FALSE(src.IsMounted());

  src.ClearFifo();
  EXPECT_EQ(backend.clear_fifo_calls, 1U);
  EXPECT_TRUE(backend.fifo.empty());
  EXPECT_EQ(backend.enter_critical_calls, 1U);
  EXPECT_EQ(backend.exit_critical_calls, 1U);
}

TEST(AudioSourceTest, NullOpsDriverIsSafe) {
  TinyUsbAudioSourceDriver src{};
  std::array<uint8_t, 16U> dst{};
  EXPECT_EQ(src.AvailableFrames(8U), 0U);
  EXPECT_EQ(src.ReadFrames(dst, 8U), 0U);
  EXPECT_FALSE(src.IsMounted());
  src.ClearFifo();
}

TEST_F(AudioCallbacksTest, ResetClearsHooksAndResetsState) {
  CallbackRecorder rec{};
  RegisterAudioSystemHooks(rec.MakeHooks());
  ASSERT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt24BitPacked));
  ASSERT_TRUE(HandleSetMute(true));
  ASSERT_EQ(GetCurrentAltSetting(), kAlt24BitPacked);
  ASSERT_TRUE(HandleGetMute());

  ResetAudioCallbackState();
  EXPECT_EQ(GetCurrentAltSetting(), kAltZeroBandwidth);
  EXPECT_EQ(HandleGetSampleRate(), kAudioSampleRate96k);
  EXPECT_FALSE(HandleGetMute());

  const uint32_t prev_starts = rec.start_count;
  const uint32_t prev_mutes = rec.mute_count;
  EXPECT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt16Bit));
  EXPECT_TRUE(HandleSetMute(false));
  EXPECT_EQ(rec.start_count, prev_starts);
  EXPECT_EQ(rec.mute_count, prev_mutes);
}

TEST_F(AudioCallbacksTest, SetInterfaceDispatchesStartStopAndRejectsInvalid) {
  CallbackRecorder rec{};
  RegisterAudioSystemHooks(rec.MakeHooks());

  EXPECT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt24BitPacked));
  EXPECT_EQ(GetCurrentAltSetting(), kAlt24BitPacked);
  EXPECT_EQ(rec.start_count, 1U);
  EXPECT_EQ(rec.last_format, AudioFormat::kPcm24BitPacked);
  EXPECT_EQ(rec.last_rate_hz, 96'000U);

  EXPECT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt16Bit));
  EXPECT_EQ(GetCurrentAltSetting(), kAlt16Bit);
  EXPECT_EQ(rec.start_count, 2U);
  EXPECT_EQ(rec.last_format, AudioFormat::kPcm16Bit);
  EXPECT_EQ(rec.last_rate_hz, 48'000U);

  EXPECT_TRUE(HandleSetInterface(kItfAudioStreaming, kAltZeroBandwidth));
  EXPECT_EQ(GetCurrentAltSetting(), kAltZeroBandwidth);
  EXPECT_EQ(HandleGetSampleRate(), 96'000U);
  EXPECT_EQ(rec.stop_count, 1U);

  // Reject invalid interface or alt setting >= 3.
  EXPECT_FALSE(HandleSetInterface(kItfAudioControl, kAlt24BitPacked));
  EXPECT_FALSE(HandleSetInterface(2U, kAlt24BitPacked));
  EXPECT_FALSE(HandleSetInterface(kItfAudioStreaming, 3U));
  EXPECT_FALSE(HandleSetInterface(kItfAudioStreaming, 255U));
  EXPECT_EQ(GetCurrentAltSetting(), kAltZeroBandwidth);
  EXPECT_EQ(rec.start_count, 2U);

  // CloseEndpoint resets alt to 0, triggers stop, and preserves rate.
  EXPECT_TRUE(HandleSetSampleRate(48'000U));
  EXPECT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt24BitPacked));
  EXPECT_FALSE(HandleCloseEndpoint(kItfAudioControl));
  EXPECT_TRUE(HandleCloseEndpoint(kItfAudioStreaming));
  EXPECT_EQ(GetCurrentAltSetting(), kAltZeroBandwidth);
  EXPECT_EQ(HandleGetSampleRate(), 48'000U);
  EXPECT_EQ(rec.stop_count, 2U);
}

TEST_F(AudioCallbacksTest, SampleRateAndMuteAndBusEventsBehaveCorrectly) {
  CallbackRecorder rec{};
  RegisterAudioSystemHooks(rec.MakeHooks());

  // Default idle rate hints 96 kHz; accepts 48 kHz and 96 kHz only.
  EXPECT_EQ(HandleGetSampleRate(), 96'000U);
  EXPECT_FALSE(HandleSetSampleRate(44'100U));
  EXPECT_EQ(HandleGetSampleRate(), 96'000U);
  EXPECT_TRUE(HandleSetSampleRate(48'000U));
  EXPECT_EQ(HandleGetSampleRate(), 48'000U);
  EXPECT_TRUE(HandleSetSampleRate(96'000U));
  EXPECT_EQ(HandleGetSampleRate(), 96'000U);

  // Changing rate while streaming Alt 1 dispatches restart hook.
  ASSERT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt24BitPacked));
  EXPECT_EQ(rec.start_count, 1U);
  EXPECT_TRUE(HandleSetSampleRate(48'000U));
  EXPECT_EQ(rec.start_count, 2U);
  EXPECT_EQ(rec.last_format, AudioFormat::kPcm24BitPacked);
  EXPECT_EQ(rec.last_rate_hz, 48'000U);

  // Alt 2 locks to 48 kHz and rejects 96 kHz.
  ASSERT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt16Bit));
  EXPECT_EQ(HandleGetSampleRate(), 48'000U);
  EXPECT_FALSE(HandleSetSampleRate(96'000U));
  EXPECT_EQ(HandleGetSampleRate(), 48'000U);

  EXPECT_TRUE(HandleSetMute(true));
  EXPECT_TRUE(HandleGetMute());
  EXPECT_EQ(rec.mute_count, 1U);
  EXPECT_TRUE(rec.last_muted);

  EXPECT_TRUE(HandleSetMute(false));
  EXPECT_FALSE(HandleGetMute());
  EXPECT_EQ(rec.mute_count, 2U);
  EXPECT_FALSE(rec.last_muted);

  ASSERT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt24BitPacked));
  ASSERT_TRUE(HandleSetSampleRate(96'000U));
  const uint32_t starts_before_suspend = rec.start_count;
  HandleSuspend();
  EXPECT_EQ(GetCurrentAltSetting(), kAlt24BitPacked);
  EXPECT_EQ(HandleGetSampleRate(), 96'000U);
  EXPECT_EQ(rec.suspend_count, 1U);
  EXPECT_EQ(rec.stop_count, 1U);

  HandleResume();
  EXPECT_EQ(rec.resume_count, 1U);
  EXPECT_EQ(rec.start_count, starts_before_suspend + 1U);
  EXPECT_EQ(rec.last_format, AudioFormat::kPcm24BitPacked);
  EXPECT_EQ(rec.last_rate_hz, 96'000U);

  // Resume restores an active 16-bit Alt 2 stream at 48 kHz.
  ASSERT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt16Bit));
  const uint32_t starts_before_alt2_suspend = rec.start_count;
  HandleSuspend();
  HandleResume();
  EXPECT_EQ(rec.resume_count, 2U);
  EXPECT_EQ(rec.start_count, starts_before_alt2_suspend + 1U);
  EXPECT_EQ(rec.last_format, AudioFormat::kPcm16Bit);
  EXPECT_EQ(rec.last_rate_hz, 48'000U);

  // Resume with null on_stream_start hook is safe.
  AudioSystemHooks no_start_hooks = rec.MakeHooks();
  no_start_hooks.on_stream_start = nullptr;
  RegisterAudioSystemHooks(no_start_hooks);
  HandleResume();
  EXPECT_EQ(rec.resume_count, 3U);
  EXPECT_EQ(rec.start_count, starts_before_alt2_suspend + 1U);
  RegisterAudioSystemHooks(rec.MakeHooks());

  HandleMount();
  EXPECT_EQ(GetCurrentAltSetting(), kAltZeroBandwidth);
  EXPECT_EQ(HandleGetSampleRate(), 96'000U);
  EXPECT_EQ(rec.mount_count, 1U);
  EXPECT_EQ(rec.stop_count, 3U);

  ASSERT_TRUE(HandleSetInterface(kItfAudioStreaming, kAlt16Bit));
  HandleUnmount();
  EXPECT_EQ(GetCurrentAltSetting(), kAltZeroBandwidth);
  EXPECT_EQ(HandleGetSampleRate(), 96'000U);
  EXPECT_EQ(rec.unmount_count, 1U);
  EXPECT_EQ(rec.stop_count, 4U);
}

TEST_F(AudioCallbacksTest, FeedbackParamsMatchAltSettingAndSampleRate) {
  const auto alt0 = ComputeAudioFeedbackConfig(kAltZeroBandwidth);
  EXPECT_FALSE(alt0.enabled);
  EXPECT_EQ(alt0.sample_freq_hz, 0U);
  EXPECT_EQ(alt0.fifo_threshold_bytes, 0U);

  ASSERT_TRUE(HandleSetSampleRate(96'000U));
  const auto alt1_96 = ComputeAudioFeedbackConfig(kAlt24BitPacked);
  EXPECT_TRUE(alt1_96.enabled);
  EXPECT_EQ(alt1_96.sample_freq_hz, 96'000U);
  EXPECT_EQ(alt1_96.fifo_threshold_bytes, 1152U);

  ASSERT_TRUE(HandleSetSampleRate(48'000U));
  const auto alt1_48 = ComputeAudioFeedbackConfig(kAlt24BitPacked);
  EXPECT_TRUE(alt1_48.enabled);
  EXPECT_EQ(alt1_48.sample_freq_hz, 48'000U);
  EXPECT_EQ(alt1_48.fifo_threshold_bytes, 720U);

  const auto alt2 = ComputeAudioFeedbackConfig(kAlt16Bit);
  EXPECT_TRUE(alt2.enabled);
  EXPECT_EQ(alt2.sample_freq_hz, 48'000U);
  EXPECT_EQ(alt2.fifo_threshold_bytes, 480U);

  const auto invalid3 = ComputeAudioFeedbackConfig(3U);
  EXPECT_FALSE(invalid3.enabled);
  const auto invalid255 = ComputeAudioFeedbackConfig(255U);
  EXPECT_FALSE(invalid255.enabled);
}

} // namespace
} // namespace clak2::usb

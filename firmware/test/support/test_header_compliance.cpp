#include <gtest/gtest.h>

#include <type_traits>

#include "clak2/app/audio_stream_controller.hpp"
#include "clak2/app/platform_traits.hpp"
#include "clak2/app/system_manager.hpp"
#include "clak2/audio_profile.hpp"
#include "clak2/bsp/board_config.hpp"
#include "clak2/bsp/dma_mapping.hpp"
#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/common.hpp"
#include "clak2/drv/pcm5122.hpp"
#include "clak2/dsp/audio_tile.hpp"
#include "clak2/dsp/bs2b_crossfeed.hpp"
#include "clak2/dsp/dsp_chain.hpp"
#include "clak2/dsp/fast_math.hpp"
#include "clak2/dsp/sample_conversion.hpp"
#include "clak2/dsp/simple_dsp_pipeline.hpp"
#include "clak2/dsp/soft_clipper.hpp"
#include "clak2/dsp/svf_eq.hpp"
#include "clak2/pal/adc.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/pal/flash_nvm.hpp"
#include "clak2/pal/nvic.hpp"
#include "clak2/pal/sai.hpp"
#include "clak2/pal/spi.hpp"
#include "clak2/pal/timer.hpp"
#include "clak2/pal/uart.hpp"
#include "clak2/pal/vendor_bulk.hpp"
#include "clak2/pal/watchdog.hpp"
#include "clak2/platform.hpp"
#include "clak2/pwr/power.hpp"
#include "clak2/pwr/power_fsm.hpp"
#include "clak2/pwr/status_led.hpp"
#include "clak2/svc/dsp_command.hpp"
#include "clak2/svc/preset_nvm_store.hpp"
#include "clak2/svc/telemetry.hpp"
#include "clak2/svc/volume_controller.hpp"
#include "clak2/svc/webusb_protocol.hpp"
#include "clak2/target/stm32h7/diagnostics.hpp"
#include "clak2/target/stm32h7/flash_nvm.hpp"
#include "clak2/target/stm32h7/lpuart.hpp"
#include "clak2/usb/audio_callbacks.hpp"
#include "clak2/usb/audio_source.hpp"
#include "clak2/usb/usb_descriptors.hpp"
#include "clak2/usb/vendor_bulk_driver.hpp"
#include "mocks/virtual_hardware.hpp"

namespace {

TEST(HeaderComplianceTest, AllFirmwareHeadersCompileCleanly) {
  EXPECT_TRUE(clak2::kIsHostBuild);
  EXPECT_FALSE(clak2::kIsArmTarget);
  EXPECT_TRUE(clak2::kTargetHasInstructionCache);
  EXPECT_TRUE(clak2::kTargetHasDataCache);
  EXPECT_EQ(clak2::kCacheLineBytes, 32U);
  EXPECT_EQ(clak2::kAudioSampleRate48k, 48'000U);
  EXPECT_EQ(clak2::bsp::kSysClkFrequencyHz, 122'880'000U);
  EXPECT_EQ(clak2::bsp::dma::kDmamux1ReqSai2A, 89U);
  EXPECT_EQ(clak2::bsp::pins::kUsbDm.alternate, 10U);
  EXPECT_TRUE(clak2::dsp::fast_math::is_finite(1.0f));
  EXPECT_EQ(clak2::dsp::Pcm24BitPackedInputFormatter::kBytesPerStereoFrame, 6U);
  clak2::dsp::StereoAudioTile<4> tile;
  EXPECT_EQ(tile.CapacityFrames(), 4U);
  EXPECT_EQ(clak2::kProfile96kHz24BitPacked.sample_rate_hz, 96'000U);

  // Touch template/concept declarations so clang-tidy verifies every header.
  using Traits = clak2::test::MockPlatformTraits;
  static_assert(clak2::pal::AdcDriver<Traits::Adc>);
  static_assert(clak2::pal::WatchdogDriver<Traits::Watchdog>);
  static_assert(clak2::pwr::PowerHardware<Traits::PowerHw>);
  static_assert(clak2::app::PlatformTraits<Traits>);
  static_assert(
      !std::is_copy_constructible_v<clak2::app::AudioStreamController<Traits>>);
  static_assert(
      !std::is_copy_constructible_v<clak2::app::SystemManager<Traits>>);
  static_assert(!std::is_copy_constructible_v<
                clak2::pwr::PowerStateMachine<Traits::PowerHw, Traits::Timer>>);
  static_assert(!std::is_copy_constructible_v<clak2::svc::VolumeController<
                    clak2::drv::Pcm5122Driver<Traits::SpiBus, Traits::Timer>,
                    Traits::Adc, Traits::Timer>>);
  EXPECT_EQ(clak2::pal::InterruptPriority::kCompFault, 0U);
  EXPECT_EQ(clak2::pal::kDefaultSpiTimeoutMs, 10U);
  EXPECT_FALSE(clak2::pal::HasAnyError(clak2::pal::DmaErrorFlags::kNone));
  EXPECT_EQ(clak2::pal::SaiAudioConfig{}.sample_rate_hz,
            clak2::kAudioSampleRate48k);
  EXPECT_TRUE(clak2::pal::HasElapsedMs(100U, 50U, 50U));
  EXPECT_EQ(clak2::pwr::ComputeStatusLedBrightness(
                clak2::PowerState::kSystemReady, false, false, 0U),
            clak2::pwr::kLedReady);
  EXPECT_EQ(clak2::dsp::SimpleDspPipeline::kUnderrunTaperFrames, 4U);
  EXPECT_TRUE(clak2::dsp::MakeBs2bPreset(clak2::dsp::CrossfeedPreset::kDefault)
                  .enabled);
  EXPECT_FALSE(
      clak2::dsp::ComputeSoftClipperCoeffs(clak2::dsp::SoftClipperParams{})
          .enabled);
  EXPECT_FALSE(clak2::dsp::DspConfig{}.crossfeed.enabled);
  static_assert(clak2::dsp::DspStage<clak2::dsp::DcBlocker>);
  static_assert(clak2::dsp::DspStage<clak2::dsp::SvfEq<>>);
  static_assert(clak2::dsp::DspStage<clak2::dsp::Bs2bCrossfeed>);
  static_assert(clak2::dsp::DspStage<clak2::dsp::SoftClipper>);
  static_assert(clak2::dsp::DspChain<clak2::dsp::DcBlocker, clak2::dsp::SvfEq<>,
                                     clak2::dsp::Bs2bCrossfeed,
                                     clak2::dsp::SoftClipper>::kStageCount ==
                4U);
  static_assert(clak2::dsp::DspStage<clak2::dsp::DcBlocker>);
  static_assert(clak2::dsp::DspStage<clak2::dsp::SvfEq<>>);
  static_assert(clak2::dsp::DspStage<clak2::dsp::Bs2bCrossfeed>);
  static_assert(clak2::dsp::DspStage<clak2::dsp::SoftClipper>);
  static_assert(clak2::dsp::DspChain<clak2::dsp::DcBlocker, clak2::dsp::SvfEq<>,
                                     clak2::dsp::Bs2bCrossfeed,
                                     clak2::dsp::SoftClipper>::kStageCount ==
                4U);
  EXPECT_EQ(clak2::drv::DbToPcm5122Register(0.0f), clak2::drv::kVolumeUnityReg);
  EXPECT_EQ(clak2::usb::kAlt24BitPacked, 1U);
  EXPECT_EQ(clak2::usb::AudioSystemHooks{}.context, nullptr);
  EXPECT_EQ(clak2::usb::UsbAudioBackendOps{}.context, nullptr);
  EXPECT_EQ(clak2::usb::kFeedbackFifoTargetFrames96k, 192U);
  static_assert(
      clak2::pal::UartTxDriver<clak2::target::stm32h7::Stm32H7Lpuart1>);
  static_assert(
      clak2::pal::UartRxDriver<clak2::target::stm32h7::Stm32H7Lpuart1>);
  static_assert(
      clak2::pal::VendorBulkTransport<clak2::usb::TinyUsbVendorBulkDriver>);
  static_assert(
      clak2::pal::FlashNvmDriver<clak2::target::stm32h7::Stm32H7FlashNvm>);
  EXPECT_EQ(clak2::svc::kNvmSlotsPerSector, 64U);
  EXPECT_EQ(clak2::svc::kWebUsbProtoVer, 1U);
  clak2::dsp::DspConfig cmd_cfg{};
  EXPECT_EQ(clak2::svc::ApplyDspCommandByte('?', cmd_cfg),
            clak2::svc::DspCommandAction::kStatusQuery);
  EXPECT_EQ(clak2::svc::TelemetrySnapshot{}.stack_total_bytes,
            clak2::kMaxStackBytes);
  EXPECT_EQ(clak2::target::stm32h7::kStackCanaryWord, 0xDEADBEEFU);
}

} // namespace

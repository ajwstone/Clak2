#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <utility>

#include "clak2/app/audio_stream_controller.hpp"
#include "clak2/app/stm32h7_platform.hpp"
#include "clak2/app/system_manager.hpp"
#include "clak2/bsp/board_config.hpp"
#include "clak2/common.hpp"
#include "clak2/dsp/simple_dsp_pipeline.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/platform.hpp"
#include "clak2/svc/dsp_command.hpp"
#include "clak2/svc/preset_nvm_store.hpp"
#include "clak2/svc/telemetry.hpp"
#include "clak2/svc/webusb_protocol.hpp"
#include "clak2/target/stm32h7/adc.hpp"
#include "clak2/target/stm32h7/clock.hpp"
#include "clak2/target/stm32h7/diagnostics.hpp"
#include "clak2/target/stm32h7/dma.hpp"
#include "clak2/target/stm32h7/fault_diag.hpp"
#include "clak2/target/stm32h7/flash_nvm.hpp"
#include "clak2/target/stm32h7/lpuart.hpp"
#include "clak2/target/stm32h7/nvic.hpp"
#include "clak2/target/stm32h7/power.hpp"
#include "clak2/target/stm32h7/sai.hpp"
#include "clak2/target/stm32h7/spi.hpp"
#include "clak2/target/stm32h7/system_timer.hpp"
#include "clak2/target/stm32h7/usb.hpp"
#include "clak2/target/stm32h7/watchdog.hpp"
#include "clak2/usb/audio_source.hpp"
#include "clak2/usb/vendor_bulk_driver.hpp"

namespace {

using clak2::app::Stm32H7PlatformTraits;
using clak2::app::SystemManager;
using clak2::target::stm32h7::GetSaiCircularDmaBuffer;
using clak2::target::stm32h7::HasSaiDmaIrqEvent;
using clak2::target::stm32h7::SaiDmaIrqEvent;
using clak2::target::stm32h7::ServiceSaiDmaIrqFlags;
using clak2::target::stm32h7::Stm32H7Clock;
using clak2::target::stm32h7::Stm32H7Diagnostics;
using clak2::target::stm32h7::Stm32H7FlashNvm;
using clak2::target::stm32h7::Stm32H7Lpuart1;
using clak2::target::stm32h7::Stm32H7Nvic;
using clak2::target::stm32h7::Stm32H7PowerHardware;
using clak2::target::stm32h7::Stm32H7Sai2Tx;
using clak2::target::stm32h7::Stm32H7SaiDma;
using clak2::target::stm32h7::Stm32H7Spi2Bus;
using clak2::target::stm32h7::Stm32H7SystemTimer;
using clak2::target::stm32h7::Stm32H7UsbDevice;
using clak2::target::stm32h7::Stm32H7VolumeAdc;
using clak2::target::stm32h7::Stm32H7Watchdog;
using clak2::target::stm32h7::ToDmaErrorFlags;
using clak2::usb::TinyUsbAudioSourceDriver;
using clak2::usb::TinyUsbVendorBulkDriver;

Stm32H7PowerHardware g_power_hw{};
Stm32H7SystemTimer g_timer{};
Stm32H7Spi2Bus g_spi2{g_timer};
Stm32H7Sai2Tx g_sai2{};
Stm32H7SaiDma g_sai_dma{};
Stm32H7VolumeAdc g_adc{};
Stm32H7Watchdog g_watchdog{};
TinyUsbAudioSourceDriver g_usb_source{};
TinyUsbVendorBulkDriver g_vendor_bulk{};
Stm32H7UsbDevice g_usb_device{};
Stm32H7Lpuart1 g_lpuart1{};
Stm32H7FlashNvm g_flash_nvm{};
clak2::svc::PresetNvmStore<Stm32H7FlashNvm> g_preset_store{g_flash_nvm};
constinit clak2::app::AudioStreamScratch g_audio_scratch{};
constinit std::array<
    char, clak2::svc::TelemetryReporter<Stm32H7Lpuart1,
                                        Stm32H7SystemTimer>::kLineBufferBytes>
    g_telemetry_line_buf{};
clak2::svc::TelemetryReporter<Stm32H7Lpuart1, Stm32H7SystemTimer> g_telemetry{
    g_lpuart1, g_timer, std::span<char>{g_telemetry_line_buf}};
constinit clak2::target::stm32h7::IsrCycleTracker g_isr_cycles{};
constinit std::atomic<uint32_t> g_comp_bounce_trips{0U};
constinit clak2::svc::DspCommandProcessor g_dsp_cmd{};
constinit clak2::svc::WebUsbDspService g_webusb_svc{};

SystemManager<Stm32H7PlatformTraits> g_system{{
    .power_hw = g_power_hw,
    .timer = g_timer,
    .spi_bus = g_spi2,
    .sai = g_sai2,
    .sai_dma = g_sai_dma,
    .circular_dma_buffer = GetSaiCircularDmaBuffer(),
    .adc = g_adc,
    .watchdog = g_watchdog,
    .usb_source = g_usb_source,
    .usb_device = g_usb_device,
    .audio_scratch = g_audio_scratch,
}};

[[nodiscard]] clak2::svc::TelemetrySnapshot BuildTelemetrySnapshot() noexcept {
  const auto fault = Stm32H7Diagnostics::ReadFaultDiagnostics();
  const bool has_fault =
      (fault.magic == clak2::target::stm32h7::kFaultDiagMagic);
  const auto &audio = g_system.GetAudioController();

  return clak2::svc::TelemetrySnapshot{
      .tick_ms = g_timer.GetTickMs(),
      .power_state = g_system.GetPowerState(),
      .rails_good = g_power_hw.IsRailsGood(),
      .dac_init = g_system.IsDacInitialized(),
      .dac_retries = g_system.GetDacInitRetries() +
                     g_system.GetVolumeController().GetSpiErrorCount(),
      .usb_mounted = g_usb_device.IsMounted(),
      .streaming = g_system.IsStreaming(),
      .vol_reg = g_system.GetDac().GetLastVolumeRegister(),
      .adc_raw = g_adc.ReadLatestRaw(),
      .dma_hb = audio.GetDmaHeartbeatCount(),
      .dma_err = audio.GetDmaErrorCount(),
      .sai_err = audio.GetSaiErrorCount(),
      .underruns = audio.GetUnderrunCount(),
      .fifo_frames = audio.GetLastFifoFrames(),
      .dma_isr_max_cycles = g_isr_cycles.GetDmaWallMaxCycles(),
      .dma_cpu_max_cycles = g_isr_cycles.GetDmaCpuMaxCycles(),
      .usb_isr_max_cycles = g_isr_cycles.GetUsbMaxCycles(),
      .stack_used_bytes = Stm32H7Diagnostics::MeasureStackUsedBytes(),
      .stack_total_bytes = static_cast<uint32_t>(clak2::kMaxStackBytes),
      .fault_kind = has_fault
                        ? static_cast<uint32_t>(std::to_underlying(fault.kind))
                        : 0U,
      .fault_resets = has_fault ? fault.reset_count : 0U,
  };
}

[[nodiscard]] clak2::svc::WebUsbInfoSnapshot
BuildWebUsbInfoSnapshot() noexcept {
  auto &audio = g_system.GetAudioController();
  return clak2::svc::WebUsbInfoSnapshot{
      .flags = clak2::svc::kWebUsbFlagHasNvm,
      .sample_rate_hz = audio.GetDspPipeline().GetSampleRateHz(),
      .streaming = g_system.IsStreaming(),
      .vol_reg = g_system.GetDac().GetLastVolumeRegister(),
      .power_state =
          static_cast<uint8_t>(std::to_underlying(g_system.GetPowerState())),
      .dma_cycles = g_isr_cycles.GetDmaCpuMaxCycles(),
      .isr_cycles = g_isr_cycles.GetDmaWallMaxCycles(),
      .usb_cycles = g_isr_cycles.GetUsbMaxCycles(),
      .stack_used_bytes = Stm32H7Diagnostics::MeasureStackUsedBytes(),
      .underruns = audio.GetUnderrunCount(),
      .nvm_writes = g_preset_store.GetWriteCount(),
      .nvm_erases = g_preset_store.GetEraseCount(),
  };
}

[[nodiscard]] clak2::svc::NvmSaveOutcome
HandleNvmSaveRequest(void * /*ctx*/,
                     const clak2::dsp::DspConfig &cfg) noexcept {
  const auto res = g_preset_store.Save(cfg, g_timer.GetTickMs());
  clak2::svc::WebUsbStatus status = clak2::svc::WebUsbStatus::kFlashError;
  switch (res) {
  case clak2::svc::NvmSaveResult::kSaved:
    status = clak2::svc::WebUsbStatus::kOk;
    break;
  case clak2::svc::NvmSaveResult::kNoChange:
    status = clak2::svc::WebUsbStatus::kNoChange;
    break;
  case clak2::svc::NvmSaveResult::kRateLimited:
    status = clak2::svc::WebUsbStatus::kRateLimited;
    break;
  case clak2::svc::NvmSaveResult::kFlashError:
    status = clak2::svc::WebUsbStatus::kFlashError;
    break;
  }
  return clak2::svc::NvmSaveOutcome{
      .status = status,
      .writes = g_preset_store.GetWriteCount(),
      .erases = g_preset_store.GetEraseCount(),
  };
}

} // namespace

extern "C" int clak2_app_main() {
  // 1. Configure 4-bit preemption NVIC priority grouping (0 subpriority bits).
  Stm32H7Nvic::ConfigureGrouping();

  // 2. Configure 122.88 MHz (VOS2) / 48 MHz PLL clock tree and safe boot GPIOs.
  Stm32H7Clock::InitializeSystemClocks();
  Stm32H7Clock::InitializeSafeBootGpios();
  Stm32H7Diagnostics::EnableDebugFreeze();
  Stm32H7Diagnostics::EnableCycleCounter();

  // 3. Start 1 ms SysTick timebase (Priority 4).
  g_timer.Initialize(clak2::bsp::kSysClkFrequencyHz);

  // 4. Initialize DAC1/2, COMP1/2 (EXTI masked until rails stabilize), & DTS.
  g_power_hw.InitializeAnalogAndMonitoring();

  // 5. Initialize control, audio, DMA, potentiometer, and telemetry
  // peripherals.
  g_spi2.Initialize();
  g_sai2.InitializePinsAndClock();
  g_sai_dma.Initialize();
  g_adc.Initialize();
  g_lpuart1.Initialize();

  // 6. Initialize USB_OTG_HS embedded FS PHY (OTG_HS_IRQn Prio 1 before tusb).
  g_usb_device.Initialize();

  // 7. Load persisted DSP preset (safe before rails/comparators are armed),
  // read deterministic 96-bit UID, and start SystemManager + rail sequence.
  clak2::dsp::DspConfig persisted_cfg{};
  if (g_preset_store.Load(persisted_cfg)) {
    g_system.GetAudioController().GetDspPipeline().SetConfig(persisted_cfg);
  }
  const auto uid = Stm32H7Clock::ReadUid();
  g_system.Initialize(uid.w0);

  constexpr clak2::svc::NvmSaveCallback kNvmSaveCb{
      .ctx = nullptr,
      .fn = &HandleNvmSaveRequest,
  };

  while (true) {
    g_system.RunSuperloopIteration();
    g_webusb_svc.Poll(g_vendor_bulk,
                      g_system.GetAudioController().GetDspPipeline(),
                      BuildWebUsbInfoSnapshot(), kNvmSaveCb);
    g_dsp_cmd.Poll(g_lpuart1, g_lpuart1,
                   g_system.GetAudioController().GetDspPipeline());
    g_telemetry.Poll(BuildTelemetrySnapshot());
    (void)g_system.EnterSleepIfIdle();
  }
}

extern "C" {

// Priority 0 (unmasked by BASEPRI = 0x10), ITCM-resident (< 1 us response).
CLAK2_ITCMFUNC void COMP_IRQHandler() noexcept {
  Stm32H7PowerHardware::ClearCompExtiFlags();
  if (!g_power_hw.IsRailsGood()) {
    g_power_hw.EmergencyShutdown();
    g_power_hw.DisarmComparators();
    g_system.OnCompFaultIsr();
  } else {
    const uint32_t trips =
        g_comp_bounce_trips.fetch_add(1U, std::memory_order_relaxed) + 1U;
    if (trips >= 3U) {
      g_power_hw.EmergencyShutdown();
      g_power_hw.DisarmComparators();
      g_system.OnCompFaultIsr();
    }
  }
}

// Priority 1: TinyUSB DWC2 Slave/FIFO interrupt (zero float/DSP/SPI).
void OTG_HS_IRQHandler() noexcept {
  const uint32_t start_cyc = Stm32H7Diagnostics::ReadCycleCounter();
  Stm32H7UsbDevice::OnOtgHsIsr();
  g_isr_cycles.RecordUsbIsr(start_cyc, Stm32H7Diagnostics::ReadCycleCounter());
}

// Priority 2, ITCM-resident: SAI2_A circular DMA half/full & error servicing.
CLAK2_ITCMFUNC void DMA1_Stream1_IRQHandler() noexcept {
  const auto start = g_isr_cycles.CaptureSnapshot();
  const SaiDmaIrqEvent events = ServiceSaiDmaIrqFlags();
  const clak2::pal::DmaErrorFlags err_flags = ToDmaErrorFlags(events);
  if (clak2::pal::HasAnyError(err_flags)) {
    g_system.OnSaiDmaErrorIsr(err_flags);
  }
  if (HasSaiDmaIrqEvent(events, SaiDmaIrqEvent::kHalfTransfer)) {
    g_system.OnSaiDmaHalfTransferIsr();
  }
  if (HasSaiDmaIrqEvent(events, SaiDmaIrqEvent::kTransferComplete)) {
    g_system.OnSaiDmaTransferCompleteIsr();
  }
  g_isr_cycles.RecordDmaIsr(start, g_isr_cycles.CaptureSnapshot());
}

// Priority 2: SAI2_Block_A error recovery.
void SAI2_IRQHandler() noexcept { g_system.OnSaiErrorIsr(); }

// Priority 3: DTS thermal fault latch.
void DTS_IRQHandler() noexcept {
  Stm32H7PowerHardware::ClearDtsFlags();
  Stm32H7PowerHardware::DisableDtsInterrupts();
  g_power_hw.DisarmComparators();
  g_system.OnDtsFaultIsr();
}

// Priority 4: 1 ms monotonic system tick.
void SysTick_Handler() noexcept { Stm32H7SystemTimer::OnSysTickIsr(); }

// Priority 5: ADC1 DMA flag/error clear only (volume taper runs in superloop).
void DMA1_Stream0_IRQHandler() noexcept {
  Stm32H7VolumeAdc::OnDma1Stream0Isr();
}

} // extern "C"

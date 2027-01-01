#include <cstdint>
#include <utility>

#include "clak2/app/audio_stream_controller.hpp"
#include "clak2/app/stm32h7_platform.hpp"
#include "clak2/app/system_manager.hpp"
#include "clak2/bsp/board_config.hpp"
#include "clak2/dsp/dsp_pipeline.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/platform.hpp"
#include "clak2/svc/preset_nvm_store.hpp"
#include "clak2/svc/webusb_protocol.hpp"
#include "clak2/target/stm32h7/adc.hpp"
#include "clak2/target/stm32h7/clock.hpp"
#include "clak2/target/stm32h7/diagnostics.hpp"
#include "clak2/target/stm32h7/dma.hpp"
#include "clak2/target/stm32h7/flash_nvm.hpp"
#include "clak2/target/stm32h7/gpio_util.hpp"
#include "clak2/target/stm32h7/nvic.hpp"
#include "clak2/target/stm32h7/power.hpp"
#include "clak2/target/stm32h7/sai.hpp"
#include "clak2/target/stm32h7/spi.hpp"
#include "clak2/target/stm32h7/system_timer.hpp"
#include "clak2/target/stm32h7/usb.hpp"
#include "clak2/target/stm32h7/watchdog.hpp"
#include "clak2/usb/audio_source.hpp"
#include "clak2/usb/vendor_bulk_driver.hpp"

#if CLAK2_ENABLE_LPUART
#include <array>
#include <span>

#include "clak2/common.hpp"
#include "clak2/svc/dsp_command.hpp"
#include "clak2/svc/telemetry.hpp"
#include "clak2/target/stm32h7/fault_diag.hpp"
#include "clak2/target/stm32h7/lpuart.hpp"
#endif

/// @file main.cpp
/// @brief STM32H7B0 application entry point, AppRuntime wiring, superloop, and
/// hardware ISR handlers.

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
#if CLAK2_ENABLE_LPUART
using clak2::target::stm32h7::Stm32H7Lpuart1;
#endif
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

#if CLAK2_ENABLE_LPUART
using TelemetrySvc =
    clak2::svc::TelemetryReporter<Stm32H7Lpuart1, Stm32H7SystemTimer>;
#endif

/// @brief Cohesive DTCM-resident runtime owning all CLAK2 drivers, services,
/// scratch buffers, and system orchestration.
struct AppRuntime {
  Stm32H7PowerHardware power_hw{};
  Stm32H7SystemTimer timer{};
  Stm32H7Spi2Bus spi2{timer};
  Stm32H7Sai2Tx sai2{};
  Stm32H7SaiDma sai_dma{};
  Stm32H7VolumeAdc adc{};
  Stm32H7Watchdog watchdog{};
  TinyUsbAudioSourceDriver usb_source{};
  TinyUsbVendorBulkDriver vendor_bulk{};
  Stm32H7UsbDevice usb_device{};
#if CLAK2_ENABLE_LPUART
  Stm32H7Lpuart1 lpuart1{};
#endif
  Stm32H7FlashNvm flash_nvm{};
  clak2::svc::PresetNvmStore<Stm32H7FlashNvm> preset_store{flash_nvm};
  clak2::app::AudioStreamScratch audio_scratch{};
#if CLAK2_ENABLE_LPUART
  std::array<char, TelemetrySvc::kLineBufferBytes> telemetry_line_buf{};
  TelemetrySvc telemetry{lpuart1, timer, std::span<char>{telemetry_line_buf}};
#endif
  clak2::target::stm32h7::IsrCycleTracker isr_cycles{};
#if CLAK2_ENABLE_LPUART
  clak2::svc::DspCommandProcessor dsp_cmd{};
#endif
  clak2::svc::WebUsbDspService webusb_svc{};
  SystemManager<Stm32H7PlatformTraits> system{{
      .power_hw = power_hw,
      .timer = timer,
      .spi_bus = spi2,
      .sai = sai2,
      .sai_dma = sai_dma,
      .circular_dma_buffer = GetSaiCircularDmaBuffer(),
      .adc = adc,
      .watchdog = watchdog,
      .usb_source = usb_source,
      .usb_device = usb_device,
      .audio_scratch = audio_scratch,
  }};

  AppRuntime() noexcept = default;
  AppRuntime(const AppRuntime &) = delete;
  AppRuntime &operator=(const AppRuntime &) = delete;
  AppRuntime(AppRuntime &&) = delete;
  AppRuntime &operator=(AppRuntime &&) = delete;

#if CLAK2_ENABLE_LPUART
  [[nodiscard]] clak2::svc::TelemetrySnapshot
  BuildTelemetrySnapshot() noexcept {
    const auto fault = Stm32H7Diagnostics::ReadFaultDiagnostics();
    const bool has_fault =
        (fault.magic == clak2::target::stm32h7::kFaultDiagMagic);
    const auto &audio = system.GetAudioController();

    return clak2::svc::TelemetrySnapshot{
        .tick_ms = timer.GetTickMs(),
        .power_state = system.GetPowerState(),
        .rails_good = power_hw.IsRailsGood(),
        .dac_init = system.IsDacInitialized(),
        .dac_retries = system.GetDacInitRetries() +
                       system.GetVolumeController().GetSpiErrorCount(),
        .usb_mounted = usb_device.IsMounted(),
        .streaming = system.IsStreaming(),
        .vol_reg = system.GetDac().GetLastVolumeRegister(),
        .adc_raw = adc.ReadLatestRaw(),
        .dma_hb = audio.GetDmaHeartbeatCount(),
        .dma_err = audio.GetDmaErrorCount(),
        .sai_err = audio.GetSaiErrorCount(),
        .underruns = audio.GetUnderrunCount(),
        .fifo_frames = audio.GetLastFifoFrames(),
        .dma_isr_max_cycles = isr_cycles.GetDmaWallMaxCycles(),
        .dma_cpu_max_cycles = isr_cycles.GetDmaCpuMaxCycles(),
        .usb_isr_max_cycles = isr_cycles.GetUsbMaxCycles(),
        .stack_used_bytes = Stm32H7Diagnostics::MeasureStackUsedBytes(),
        .stack_total_bytes = static_cast<uint32_t>(clak2::kMaxStackBytes),
        .fault_kind =
            has_fault ? static_cast<uint32_t>(std::to_underlying(fault.kind))
                      : 0U,
        .fault_resets = has_fault ? fault.reset_count : 0U,
    };
  }
#endif

  [[nodiscard]] clak2::svc::WebUsbInfoSnapshot
  BuildWebUsbInfoSnapshot() noexcept {
    auto &audio = system.GetAudioController();
    return clak2::svc::WebUsbInfoSnapshot{
        .flags = clak2::svc::kWebUsbFlagHasNvm,
        .sample_rate_hz = audio.GetDspPipeline().GetSampleRateHz(),
        .streaming = system.IsStreaming(),
        .vol_reg = system.GetDac().GetLastVolumeRegister(),
        .power_state =
            static_cast<uint8_t>(std::to_underlying(system.GetPowerState())),
        .dma_cycles = isr_cycles.GetDmaCpuMaxCycles(),
        .isr_cycles = isr_cycles.GetDmaWallMaxCycles(),
        .usb_cycles = isr_cycles.GetUsbMaxCycles(),
        .stack_used_bytes = Stm32H7Diagnostics::MeasureStackUsedBytes(),
        .underruns = audio.GetUnderrunCount(),
        .nvm_writes = preset_store.GetWriteCount(),
        .nvm_erases = preset_store.GetEraseCount(),
    };
  }

  [[nodiscard]] clak2::svc::NvmSaveOutcome
  OnNvmSave(const clak2::dsp::DspConfig &cfg) noexcept {
    const auto res = preset_store.Save(cfg, timer.GetTickMs());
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
        .writes = preset_store.GetWriteCount(),
        .erases = preset_store.GetEraseCount(),
    };
  }

  static clak2::svc::NvmSaveOutcome
  NvmSaveTrampoline(void *ctx, const clak2::dsp::DspConfig &cfg) noexcept {
    return static_cast<AppRuntime *>(ctx)->OnNvmSave(cfg);
  }
};

AppRuntime g_app{};

void LoadPersistedPresetOnBoot() noexcept {
  clak2::dsp::DspConfig persisted_cfg{};
  if (g_app.preset_store.Load(persisted_cfg)) {
    g_app.system.GetAudioController().GetDspPipeline().SetConfig(persisted_cfg);
  }
}

} // namespace

extern "C" int clak2_app_main() {
  // 1. Configure 4-bit preemption NVIC priority grouping (0 subpriority bits).
  Stm32H7Nvic::ConfigureGrouping();

  // 2. Configure 122.88 MHz (VOS2) / 48 MHz PLL clock tree and safe boot GPIOs.
  Stm32H7Clock::InitializeSystemClocks();
  clak2::target::stm32h7::gpio::InitializeSafeBootGpios();
  Stm32H7Diagnostics::EnableDebugFreeze();
  Stm32H7Diagnostics::EnableCycleCounter();

  // 3. Start 1 ms SysTick timebase (Priority 4) and arm IWDG1 early so any
  // subsequent boot/USB/NVM fault recovers cleanly instead of spinning forever.
  g_app.timer.Initialize(clak2::bsp::kSysClkFrequencyHz);
  (void)g_app.watchdog.Start(
      SystemManager<Stm32H7PlatformTraits>::kWatchdogTimeoutMs);

  // 4. Initialize DAC1/2, COMP1/2 (EXTI masked until rails stabilize), & DTS.
  g_app.power_hw.InitializeAnalogAndMonitoring();

  // 5. Initialize control, audio, DMA, potentiometer, and telemetry
  // peripherals.
  g_app.spi2.Initialize();
  g_app.sai2.InitializePinsAndClock();
  g_app.sai_dma.Initialize();
  g_app.adc.Initialize();
#if CLAK2_ENABLE_LPUART
  g_app.lpuart1.Initialize();
#endif

  // 6. Load persisted DSP preset (safe before rails/comparators are armed),
  // read deterministic 96-bit UID, and initialize SystemManager (sets USB
  // serial & AudioSystemHooks) strictly before attaching USB D+ pull-up.
  LoadPersistedPresetOnBoot();
  const auto uid = Stm32H7Diagnostics::ReadUid();
  g_app.system.Initialize(uid.w0);

  // 7. Initialize USB_OTG_HS embedded FS PHY (OTG_HS_IRQn Prio 1 before tusb).
  g_app.usb_device.Initialize();

  const clak2::svc::NvmSaveCallback nvm_save_cb{
      .ctx = &g_app,
      .fn = &AppRuntime::NvmSaveTrampoline,
  };

  while (true) {
    g_app.system.RunSuperloopIteration();
    g_app.webusb_svc.Poll(g_app.vendor_bulk,
                          g_app.system.GetAudioController().GetDspPipeline(),
                          g_app.BuildWebUsbInfoSnapshot(), nvm_save_cb);
#if CLAK2_ENABLE_LPUART
    g_app.dsp_cmd.Poll(g_app.lpuart1, g_app.lpuart1,
                       g_app.system.GetAudioController().GetDspPipeline());
    g_app.telemetry.Poll(g_app.BuildTelemetrySnapshot());
#endif
    (void)g_app.system.EnterSleepIfIdle();
  }
}

extern "C" {

// Priority 0 (unmasked by BASEPRI = 0x10), ITCM-resident (< 1 us response).
CLAK2_ITCMFUNC void COMP_IRQHandler() noexcept {
  constexpr uint32_t kMaxCompBounceTrips = 3U;
  static uint32_t bounce_trips = 0U;

  Stm32H7PowerHardware::ClearCompExtiFlags();
  if (g_app.power_hw.IsRailsGood() && ++bounce_trips < kMaxCompBounceTrips) {
    return;
  }
  g_app.power_hw.EmergencyShutdown();
  g_app.power_hw.DisarmComparators();
  g_app.system.OnCompFaultIsr();
}

// Priority 1: TinyUSB DWC2 Slave/FIFO interrupt (zero float/DSP/SPI).
void OTG_HS_IRQHandler() noexcept {
  const uint32_t start_cyc = Stm32H7Diagnostics::ReadCycleCounter();
  Stm32H7UsbDevice::OnOtgHsIsr();
  g_app.isr_cycles.RecordUsbIsr(start_cyc,
                                Stm32H7Diagnostics::ReadCycleCounter());
}

// Priority 2, ITCM-resident: SAI2_A circular DMA half/full & error servicing.
CLAK2_ITCMFUNC void DMA1_Stream1_IRQHandler() noexcept {
  const auto start = g_app.isr_cycles.CaptureSnapshot();
  const SaiDmaIrqEvent events = ServiceSaiDmaIrqFlags();
  const clak2::pal::DmaErrorFlags err_flags = ToDmaErrorFlags(events);
  if (clak2::pal::HasAnyError(err_flags)) {
    g_app.system.OnSaiDmaErrorIsr(err_flags);
  } else {
    if (HasSaiDmaIrqEvent(events, SaiDmaIrqEvent::kHalfTransfer)) {
      g_app.system.OnSaiDmaHalfTransferIsr();
    }
    if (HasSaiDmaIrqEvent(events, SaiDmaIrqEvent::kTransferComplete)) {
      g_app.system.OnSaiDmaTransferCompleteIsr();
    }
  }
  g_app.isr_cycles.RecordDmaIsr(start, g_app.isr_cycles.CaptureSnapshot());
}

// Priority 2: SAI2_Block_A error recovery.
void SAI2_IRQHandler() noexcept { g_app.system.OnSaiErrorIsr(); }

// Priority 3: DTS thermal fault latch.
void DTS_IRQHandler() noexcept {
  Stm32H7PowerHardware::ClearDtsFlags();
  Stm32H7PowerHardware::DisableDtsInterrupts();
  g_app.power_hw.DisarmComparators();
  g_app.system.OnDtsFaultIsr();
}

// Priority 4: 1 ms monotonic system tick.
void SysTick_Handler() noexcept { Stm32H7SystemTimer::OnSysTickIsr(); }

// Priority 5: ADC1 DMA flag/error clear only (volume taper runs in superloop).
void DMA1_Stream0_IRQHandler() noexcept {
  Stm32H7VolumeAdc::OnDma1Stream0Isr();
}

} // extern "C"

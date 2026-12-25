# CLAK2 (`dac_stm32h7b`) Firmware Architecture & Concurrency Map

## 1. Namespace & Requirement Traceability Matrix

| Namespace | Path | Primary Responsibilities | Mapped Requirements | Tests |
| :--- | :--- | :--- | :--- | :--- |
| `clak2` (root) | `inc/clak2/{common,platform,audio_profile}.hpp` | Shared types (`SampleQ31`, `StereoFrame`, `AudioFormat`, 6-state `PowerState` + predicates, `AudioPlaybackProfile`), `as_u8_span()`, Cortex-M7 attributes (`CLAK2_ITCMFUNC`, `CLAK2_AXI_COLD`, `CLAK2_HOT_DSP`, `CLAK2_DMA_BUFFER`) & barriers. | `[REQ-SYS-02]`, `[REQ-PWR-01]`, `[REQ-USB-02]` | `test/support/`, `test/dsp/` |
| `clak2::bsp` | `inc/clak2/bsp/{board_config,pin_mapping,dma_mapping}.hpp` | Clak2 STM32H7B0VBT6 clock tree constants (`compile-time` verified), LQFP100 pin/AF map, `DMAMUX1` request IDs (`ADC1=9`, `SPI2_RX=39`, `SPI2_TX=40`, `SAI2_A=89`). | `[REQ-CLK-01..03]`, `[REQ-PERIPH-01..04]` | `test/support/` |
| `clak2::dsp` | `inc/clak2/dsp/{audio_tile,bs2b_crossfeed,dsp_chain,fast_math,sample_conversion,simple_dsp_pipeline,soft_clipper,svf_eq}.hpp`, `src/dsp/{simple_dsp_pipeline.cpp,dsp_coeffs.cpp}` | `fast_math`, `sample_conversion` (`Pcm16Bit`, `Pcm24BitPacked`, `I2sQ31OutputFormatter`), `StereoAudioTile`, 4-stage variadic `DspChain<DcBlocker, SvfEq<10>, Bs2bCrossfeed, SoftClipper>` in `SimpleDspPipeline` (lock-free 2-slot `coeff_slots_[2]` double-buffer, `-Os` cold coeff compilation in `dsp_coeffs.cpp` placed in `AXISRAM_RO`, `ProcessBlockFinite` integer-PCM finite fast path, ~2 Hz `DcBlocker`, 10-band Cytomic ZDF `SvfEq` with Bell-first paired `ProcessPair`, pure-IIR BS2B + delayed-difference ITD crossfeed, branchless C1 cubic `SoftClipper`, 4-frame linear taper underrun concealment; TPDF dither removed per `[REQ-DSP-03]`). | `[REQ-DSP-01..04]` | `test/dsp/` |
| `clak2::pal` | `inc/clak2/pal/{adc,dma,flash_nvm,nvic,sai,spi,timer,uart,vendor_bulk,watchdog}.hpp` | Concepts (`SpiBusDriver`, `AdcDriver`, `Timer`, `Watchdog`, `NvicDriver`, `UartTxDriver`, `UartRxDriver`, `VendorBulkTransport`, `FlashNvmDriver` `2 x 8 KB` / `16 B` words) & portable circular DMA/audio engines (`SaiAudioDmaEngine`, `ScopedUsbBasepriLock`, `ScopedSaiDmaBasepriLock`, no H5 `GpdmaLinkNode`). | `[REQ-SYS-04]` | `test/pal/` |
| `clak2::pwr` | `inc/clak2/pwr/` | Minimal 6-state `PowerStateMachine` with atomic `kRailFault` / `kThermalFault` latches, TOCTOU-guarded `RAIL_EN` / `DAC_XSMT` transitions, USB suspend `EnterLowPowerStandby()`, and `status_led.hpp` (`ComputeStatusLedBrightness()`). | `[REQ-PWR-01..04]`, `[REQ-PERIPH-04]` | `test/pwr/` |
| `clak2::drv` | `inc/clak2/drv/` | `Pcm5122Driver<TSpiBus, TTimer>` (`SPI2` Mode 1, readback verify, bounded timeout, `DbToPcm5122Register`). | `[REQ-PERIPH-01]` | `test/drv/` |
| `clak2::svc` | `inc/clak2/svc/{dsp_codec,dsp_command,preset_nvm_store,telemetry,volume_controller,webusb_protocol}.hpp` | `VolumeController` (16-bit ADC taper, EMA, mute/step hysteresis, superloop-only `SPI2` dispatch), `TelemetryReporter` (zero-heap NDJSON telemetry), `dsp_codec.hpp` (`88 B` canonical `DspConfig` wire codec + IEEE 802.3 CRC-32), `DspCommandProcessor` (LPUART1 RX single-byte + `:`-prefixed EQ lines), `WebUsbDspService` (CRC-32 binary protocol), and `PresetNvmStore<TFlash>` (`64 x 128 B` 2-sector append-only log, dedup, `2 s` cooldown). | `[REQ-PERIPH-03]`, `[REQ-PERIPH-04]`, `[REQ-DSP-01..04]` | `test/svc/` |
| `clak2::usb` | `inc/clak2/usb/{audio_callbacks,audio_source,usb_descriptors,vendor_bulk_driver}.hpp`, `src/usb/`, `inc/tusb_config.h` | Composite UAC1 + IAD + WebUSB Vendor Bulk FS descriptors (`208 B` config, `bcdUSB 2.10`, `57 B` BOS, `178 B` MS OS 2.0 WinUSB binding strictly to Interface 2 EP `0x02`/`0x82` `64 B`; Audio `Alt 0`, `Alt 1` `24-bit packed` `96/48 kHz`, `Alt 2` `16-bit` `48 kHz`), `TinyUsbAudioSourceDriver` (direct `ep_out_ff`), `TinyUsbVendorBulkDriver`, `AudioSystemHooks`, and `tud_audio_feedback_params_cb()` (`AUDIO_FEEDBACK_METHOD_FIFO_COUNT`). | `[REQ-USB-01..02]` | `test/usb/` |
| `clak2::target::stm32h7` | `inc/clak2/target/stm32h7/`, `src/target/stm32h7/`, `linker/stm32h7b0.ld` | `startup.cpp` (`ExitRun0Mode` -> `AHBSRAM1/2EN` -> `.itcm`/`.axi_text`/`.rodata` copy -> `ConfigureMpu8Regions()` -> caches -> `__enable_irq()`), `fast_memcpy.cpp` (ITCM word-wise `UnalignedU32` `__aeabi_memcpy{,4,8}` override), `flash_nvm.{hpp,cpp}` (`Stm32H7FlashNvm` Bank 1 Sectors 14–15 in `AXISRAM_RO`, consolidated `ExecuteBank1FlashOp()`), `gpio_util.hpp` (`gpio::InitializeSafeBootGpios()`), LL `clock`, `dma`, `sai`, `spi`, `usb`, `adc` (`ADC_VER_V5_3` `/2` -> `6.0 MHz`), `power` (`COMP1/2`+`DTS`), `nvic`, `system_timer`, `watchdog`, `lpuart` (TX+RX), `diagnostics` (`DBGMCU` freeze, `DWT->CYCCNT`, `IsrCycleTracker`, `Stm32H7Diagnostics::ReadUid()` / `Uid96`, stack watermark, fault diag). | `[REQ-BOOT-01..03]`, `[REQ-CLK-01..03]`, `[REQ-PERIPH-01..04]` | `test/hw/` |
| `clak2::app` | `inc/clak2/app/`, `src/main.cpp` | `PlatformTraits`, `Stm32H7PlatformTraits`, `AudioStreamController<TPlatform>`, `SystemManager<TPlatform>`, and `AppRuntime` / `clak2_app_main()` wiring `PresetNvmStore`, `WebUsbDspService`, `DspCommandProcessor`, and `TelemetryReporter`. | `[REQ-SYS-04]`, `[REQ-PWR-05]` | `test/app/` |

---

## 2. Target STM32H7B0VBT6 Memory Map & 8-Region MPU Table

Matches `firmware/linker/stm32h7b0.ld` and `ConfigureMpu8Regions()` in `firmware/src/target/stm32h7/startup.cpp` (configured strictly before `SCB_EnableICache()` / `SCB_EnableDCache()`, with `MPU_CTRL_PRIVDEFENA_Msk`). Higher-numbered regions override overlapping lower-numbered regions.

| Region | Address Range | Size | MPU Attr (`TEX/C/B/S`, `AP`, `XN`) | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| **MPU 0 (Guard)** | `0x00000000 - 0xFFFFFFFF` | `4 GB` | `0/0/0/1`, `NO_ACCESS`, `XN`, `SRD=0x87` | Faults unmapped hole `0x60000000..0xDFFFFFFF` (`PRIVDEFENA` covers rest). |
| **ITCM** | `0x00000000 - 0x0000FFFF` | `64 KB` | Default TCM (CPU private, no DMA) | `1 KB` `.itcm_vector` (`SCB->VTOR = 0`) + hot ISR/DSP runtime `.text`/`.itcm` (`~21.5 KB / 64 KB`, 0-wait-state deterministic execution). |
| **MPU 1 (Flash)** | `0x08000000 - 0x0801BFFF` | `112 KB` | `0/1/0/0` (WT), `PRIV_RO`, Exec, `SRD=0x80` | `128 KB` region covering Flash Sectors 0..13 (`SRD=0x80` disables subregion 7 `0x0801C000..0x0801FFFF`). `.isr_vector`, `.boot_text`, init arrays, and `.itcm`/`.axi_text`/`.rodata`/`.data` LMA images (idle after boot). |
| **MPU 7 (`NVM_FLASH`)** | `0x0801C000 - 0x0801FFFF` | `16 KB` | `1/0/0/0` (Normal Non-Cacheable), `FULL_ACCESS`, `XN` | Internal Flash Sectors 14–15 (`2 x 8 KB`, `PresetNvmStore`) for 128-bit AXI Flash programming & clean readback without D-Cache aliasing. |
| **MPU 2 (Stack Guard)** | `0x20000000 - 0x200003FF` | `1 KB` | `0/0/0/0`, `NO_ACCESS`, `XN` | Hardware stack overflow trap (replaces Cortex-M33 `MSPLIM`). |
| **DTCM Stack** | `0x20000400 - 0x200023FF` | `8 KB` | Default TCM (CPU private, no DMA) | Main Stack (`_estack = 0x20002400`, `0xDEADBEEF` painted). |
| **DTCM Static** | `0x20002400 - 0x2001BFFF` | `105,472 B` | Default TCM (CPU private, no DMA) | `DTCM_STATIC`: `.data`, `.bss`, `ep_out_sw_buf`, DSP state, WebUSB/telemetry buffers. |
| **MPU 6 (`DTCM_RO`)** | `0x2001C000 - 0x2001DFFF` | `8 KB` | `1/0/0/0` (Normal Non-Cacheable), `PRIV_RO`, `XN` | `.rodata` relocated from Flash into 0-wait W^X read-only DTCM. |
| **`DTCM_NOINIT` / `EMERGENCY_RAM`** | `0x2001FDC0 - 0x2001FFFF` | `64 B + 512 B` | Default TCM | `DTCM_NOINIT` (`64 B` @ `0x2001FDC0` warm-reset `g_fault_diag`) + `EMERGENCY_RAM` (`512 B` @ `0x2001FE00` emergency fault stack). |
| **MPU 3 (AXI SRAM)** | `0x24000000 - 0x240FFFFF` | `1 MB` | `1/1/1/0` (WBWA), `FULL_ACCESS`, `XN` | D-Cached CPU-only workspace/expansion (`AXISRAM` `960 KB` @ `0x24010000..0x240FFFFF`; bottom 64 KB overridden by MPU 5). |
| **MPU 5 (`AXISRAM_RO`)** | `0x24000000 - 0x2400FFFF` | `64 KB` | `1/1/1/0` (WBWA), `PRIV_RO`, Exec | `.axi_text` (`~32.6 KB / 64 KB`) cold non-ISR code (`Stm32H7FlashNvm`, `PresetNvmStore`, `WebUsbDspService`, `DspCommandProcessor`, `dsp_coeffs.cpp` / `CompileCoeffs`, `PrintTelemetry`, Picolibc `*libm_*.o`, TinyUSB cold control/open paths, `_GLOBAL__sub_I_*`, `clak2_app_main`, `StartStream`, `TransferImpl`); W^X protected and zero-Flash-fetch safe during Sectors 14–15 erase/program. |
| **MPU 4 (AHB SRAM1+2)** | `0x30000000 - 0x3001FFFF` | `128 KB` | `1/0/0/0` (Non-Cacheable), `FULL_ACCESS`, `XN` | `.dma_buffers` (`g_sai_circular_dma_buffer` `1536 B`, `g_adc_dma_sample` `2 B`, `alignas(32)`). Clocked via `RCC->AHB2ENR` before zero-fill. |

---

## 3. NVIC Priority Hierarchy & Concurrency Contract

4 priority bits (`0..15`); `BASEPRI = 0x10` masks priorities `1..15` for short RAM/FIFO critical sections, and `BASEPRI = 0x20` masks priorities `2..15` during `tud_task()`, while leaving **Priority 0 permanently unmasked**:

| Priority | IRQ | Owner / Allowed Operations |
| :---: | :--- | :--- |
| **0** | `COMP_IRQn` (`COMP1`/`COMP2`) | ITCM-resident `< 1 us` (`LL_COMP_HYSTERESIS_HIGH`): `ClearCompExtiFlags()` (`+ __DSB()`), `GPIOE->BSRR` (`RAIL_EN=0`) + `GPIOD->BSRR` (`DAC_XSMT=0`), `DisarmComparators()`, CAS-latches `PowerState::kRailFault`; local `static uint32_t bounce_trips` (Prio 0 non-reentrant) latches shutdown + `DisarmComparators()` at `>= 3` trips. Never masked by `BASEPRI`. |
| **1** | `OTG_HS_IRQn` | TinyUSB DWC2 Slave/FIFO ISR (explicitly set before `tusb_init()`). Zero float/DSP/SPI. |
| **2** | `DMA1_Stream1_IRQn`, `SAI2_IRQn` | `SAI2_A` half/full transfer (`SimpleDspPipeline` 4-stage `DspChain` reading `coeff_slots_[active_slot_]` + `ReadFramesWithLevel()` single `BASEPRI = 0x10` critical section on `ep_out_ff`; feedback handled by TinyUSB `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` in `audiod_rx_xfer_isr`). Error recovery deferred via `recovery_needed_` on `DMA1_Stream1_IRQn` / `SAI2_IRQn`. |
| **3** | `DTS_IRQn` | `ClearDtsFlags()`, `DisableDtsInterrupts()` (`+ __DSB()`), `DisarmComparators()`, latched `PowerState::kThermalFault` + `RAIL_EN=0` & `DAC_XSMT=0` (`kDtsSmpCycles = 15`). |
| **4** | `SysTick_IRQn` | Lock-free `1 ms` monotonic counter (`g_ticks_ms`). |
| **5** | `DMA1_Stream0_IRQn` | Error-only (`TE`/`DME`, no `TC` wakeups — `0 IRQs/s` in normal operation); `ADC1` DMA flag/error clear only. Volume taper and bounded `SPI2` writes run strictly in superloop. |
| **6** | `LPUART1_IRQn` *(reserved)* | Non-blocking `LPUART1` TX+RX (`TelemetryReporter` TX + `DspCommandProcessor` RX `TryReadByte()` with sticky `ORE`/`FE`/`NE` clear) runs strictly superloop-polled; no IRQ enabled (Priority 6 reserved if IRQ-driven RX is added later). |

- **Cross-ISR Shared-State Inventory**:

| Symbol | Type / Placement | Producers ↔ Consumers |
| :--- | :--- | :--- |
| `PowerStateMachine::state_` | `std::atomic<PowerState>` (lock-free) | Prio 0 (`COMP_IRQn`), Prio 3 (`DTS_IRQn`), Superloop ↔ Prio 2 (`DMA1_Stream1_IRQn` reads `IsAudioPermitted()`). |
| `SimpleDspPipeline::{coeff_slots_[2], active_slot_}` | `std::array<CompiledCoeffs, 2>` + `std::atomic<uint8_t>` (lock-free) | Superloop (`SetSampleRate`/`SetConfig`/`Configure` writes inactive slot, `release`-stores `active_slot_`) ↔ Prio 2 (`DMA1_Stream1_IRQHandler` `acquire`-loads `active_slot_` and reads active slot; single-core preemption prevents concurrent read of inactive slot). |
| `g_sai_circular_dma_buffer` | `constinit std::array<SampleQ31, 384>` (`1536 B`, `.dma_buffers` `0x30000000`, `alignas(32)`) | Prio 2 (`DMA1_Stream1_IRQHandler` writes inactive half) ↔ `DMA1_Stream1` hardware (circular memory-to-peripheral read to `SAI2_A->DR`). |
| `g_adc_dma_sample` | `constinit uint16_t` (`.dma_buffers` `0x30000000`, `alignas(32)`) | `DMA1_Stream0` hardware (circular peripheral-to-memory write from `ADC1->DR`) → Superloop (`Stm32H7VolumeAdc::ReadLatestRaw()` volatile read). |
| `g_isr_cycles` | `constinit IsrCycleTracker` (`dma_wall_max_cycles_`, `dma_cpu_max_cycles_`, `usb_total_cycles_`, `usb_max_cycles_`) | Prio 1 (`OTG_HS_IRQn`), Prio 2 (`DMA1_Stream1_IRQn` wall & preemption-isolated `DWT->CYCCNT`) → Superloop (telemetry / WebUSB `GET_INFO` snapshot). |
| `g_ticks_ms` | `constinit std::atomic<uint32_t>` | Prio 4 (`SysTick_Handler`) → Superloop (`GetTickMs()`). |
| `AudioStreamController::{active_profile_, recovery_needed_, underrun_count_, last_fifo_frames_}` | `std::atomic<...>` (lock-free) | Prio 2 (`DMA1_Stream1_IRQn`, `SAI2_IRQn`) ↔ Superloop (`StartStream()`, `StopStream()`, `ServiceRecovery()`, telemetry getters). |
| `SaiAudioDmaEngine::{heartbeat_, dma_error_count_, sai_error_count_, running_}` | `std::atomic<...>` (lock-free) | Prio 2 (`DMA1_Stream1_IRQn`, `SAI2_IRQn`) ↔ Superloop (`Start()`, `Stop()`, `CheckDmaHealth()`, telemetry getters). |
| `g_fault_diag` | `volatile FaultDiagnostics` (`DTCM_NOINIT`, `64 B` @ `0x2001FDC0`) | Fault / NMI / Default handlers (pre-reset write) → post-reset Superloop (`ReadFaultDiagnostics()`). |

- **Boot-Only `FAULTMASK=1` + `BFHFNMIGN` Invariant (`Stm32H7FlashNvm::ReadWord128Safe()`)**: To survive torn 128-bit ECC Flash words left by a mid-write brownout, `ReadWord128Safe()` sets `SCB_CCR_BFHFNMIGN_Msk` and `FAULTMASK=1` (`__disable_fault_irq()`, per PM0253 §2.5.3 / RM0455 §4.7.6) around the 4-word volatile read, then checks and clears `FLASH_SR1.DBECCERR` before restoring `FAULTMASK=0` and `SCB->CCR`. Because `FAULTMASK=1` masks Priority 0 (`COMP_IRQn`), `PresetNvmStore::Load()` / `ReadWord128Safe()` **MUST** execute strictly at boot before `BeginRailStartup()` / `ArmComparators()`.
- **Dual-Lock Order**: Outer `DMA1_Stream1` (Prio 2) -> inner `OTG_HS` (Prio 1).
- **`tud_task()` Serialization**: Executed in superloop under `ScopedSaiDmaBasepriLock` (`BASEPRI = 0x20`, masking `DMA1_Stream1` Prio 2 while leaving `OTG_HS_IRQn` Prio 1 unmasked so DWC2 `RXFLVL` can pop the Global OUT NAK pattern per RM0455 §62.15.6 during `edpt_disable()` and `COMP_IRQn` Prio 0 unmasked) with zero `SPI2` transactions.
- **Superloop Sleep Check**: Check both audio work and `!tud_task_ready()` under `BASEPRI = 0x10`, release `BASEPRI` to `0`, then execute `__WFE()` (prevents lost wakeup via the Cortex-M Event Register while keeping all IRQs able to wake and `COMP_IRQn` Prio 0 unmasked).

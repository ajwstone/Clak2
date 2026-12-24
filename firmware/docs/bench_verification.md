# CLAK2 (`dac_stm32h7b`) Bench Verification Specification & Baseline

> **Normative Contract**: Changes to acceptance criteria require explicit human approval (enforced by `.agents/hooks.json`). Implementation mapping lives in `docs/architecture_map.md`.

## 1. Bench Hardware Setup & Interfaces

- **DUT**: CLAK2 PCB1 (`STM32H7B0VBT6`, LQFP100, Cortex-M7 r1p1 @ `122.88 MHz`, `VOS2`, LDO-only, `128 KB` Flash, runtime code in `64 KB` ITCM).
- **SWD / Debug Probe**: ST-LINK V3 (`0483:3754`, `STLINK V3J17M10`) via OpenOCD (`interface/stlink.cfg`, `target/stm32h7x.cfg`). `DBGMCU->APB4FZ1.DBG_IWDG1` freezes `IWDG1` when halted.
- **LPUART1 Telemetry VCP**: `PB6` (`TX`, `AF8`) / `PB7` (`RX`, `AF8`), `115200 8N1`, `PLL3_Q = 48.000 MHz`, ST-LINK V3 virtual COM port (`/dev/serial/by-id/usb-STMicroelectronics_STLINK-V3_*-if01`, typically `/dev/ttyACM0`).
- **USB Audio**: `USB_OTG_HS` embedded FS PHY (`PA11`/`PA12` `AF10`, `12 Mbps`), `VID:PID = CAFE:4010`, Product `"CLAK2 USB DAC"`, UAC1 Async stereo sink (`Alt 1`: `24-bit packed` `96/48 kHz`, `Alt 2`: `16-bit` `48 kHz`).
- **Analog Test Points**: `PE3` (`RAIL_PWR_SV`), `PE2` (`RAIL_EN`), `PD9` (`DAC_XSMT`), `PB2` (`MON_POS` / `COMP1`), `PE9` (`MON_NEG` / `COMP2`), `PA6` (`DAC2_OUT1` LED), `PD1..PD4` (`TP1..TP4`).

## 2. LPUART1 NDJSON Telemetry Contract (`[REQ-PERIPH-04]`)

Emitted non-blockingly from the superloop every `200 ms` and immediately on `PowerState` transitions (`TelemetryReporter`, zero-heap `std::to_chars`, TX FIFO + `512 B` software ring buffer):

```json
{"ms":14356,"pwr":2,"rails":1,"dac":1,"dac_err":0,"usb":1,"stream":0,"vol":255,"adc":22,"hb":2240,"dma_err":0,"sai_err":0,"urun":0,"fifo":144,"isr_cyc":5715,"dma_cyc":5715,"usb_cyc":2617,"stk_used":720,"stk_tot":8192,"flt":0,"flt_cnt":0}
```

| Field | Type | Description |
| :--- | :--- | :--- |
| `ms` | `uint32` | Monotonic `SysTick` uptime (ms). |
| `pwr` | `uint8` | `PowerState` (`0=kBoot`, `1=kRailsStabilizing`, `2=kSystemReady`, `3=kStreamingPlaying`, `4=kRailFault`, `5=kThermalFault`). |
| `rails` | `0\|1` | `COMP1 && COMP2` outputs HIGH (`IsRailsGood()`). |
| `dac` | `0\|1` | `PCM5122` SPI2 init & readback (`0x28=0x03`, `0x2B=0x01`, `0x3C=0x01`) passed. |
| `dac_err` | `uint32` | `PCM5122` init retry counter (must be `0`). |
| `usb` | `0\|1` | TinyUSB `tud_mounted()`. |
| `stream` | `0\|1` | `SAI2_A` circular DMA stream active. |
| `vol` | `uint8` | Last `PCM5122` volume register (`0x00..0xFE`, `0xFF=mute`). |
| `adc` | `uint16` | Latest oversampled `ADC1` potentiometer reading (`0..65535`). |
| `hb` | `uint32` | `DMA1_Stream1` HT/TC ISR heartbeat count (~`500/s` @ `48 kHz`, ~`1000/s` @ `96 kHz`). |
| `dma_err` / `sai_err` | `uint32` | `DMA1_Stream1` / `SAI2_A` error counts (must be `0`). |
| `urun` | `uint32` | Cumulative USB FIFO underrun concealment events. |
| `fifo` | `uint32` | Last observed `ep_out_ff` stereo frame count immediately before the `DMA1_Stream1` read (TinyUSB `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` targets `192` @ `96 kHz` / `120` @ `48 kHz`). |
| `isr_cyc` | `uint32` | Max wall-clock `DMA1_Stream1_IRQHandler` duration in `DWT->CYCCNT` cycles (@ `122.88 MHz`), including higher-priority preemption. |
| `dma_cyc` | `uint32` | Max isolated `DMA1_Stream1_IRQHandler` CPU duration in `DWT->CYCCNT` cycles excluding Priority-1 `OTG_HS_IRQHandler` preemption (@ `122.88 MHz`). |
| `usb_cyc` | `uint32` | Max `OTG_HS_IRQHandler` duration in `DWT->CYCCNT` cycles (@ `122.88 MHz`). |
| `stk_used` / `stk_tot` | `uint32` | Peak DTCM main stack usage (via `0xDEADBEEF` watermark) / `8192 B`. |
| `flt` / `flt_cnt` | `uint32` | `.noinit` warm-reset fault kind & count (`0` when clean). |

## 3. Acceptance Criteria Table

| ID | Check / HIL Test | Mapped Requirements | Pass Criteria |
| :--- | :--- | :--- | :--- |
| **BV-01** | `test_swd_connectivity` | `[REQ-SYS-01]` | OpenOCD detects Cortex-M7 r1p1; `3.0 V <= Vtarget <= 3.6 V`. |
| **BV-02** | `test_core_mpu_clocks_and_fault_clean` | `[REQ-BOOT-01..03]`, `[REQ-CLK-01..03]`, `[REQ-USB-01]` | `VTOR=0x0`, `MPU->CTRL=0x5`, `SCB->CCR` I/D-Cache enabled, `PWR_CR3` (`LDOEN=1`, `USB33DEN=1`, `USBREGEN=0`, `USB33RDY=1`), `ACTVOSRDY=1`, `SWS=PLL1`, `AHBSRAM1/2EN=1`, `g_fault_diag.magic != 0x434C4B32`. |
| **BV-03** | `test_lpuart1_telemetry_boot_and_rails_ready` | `[REQ-PWR-01..02]`, `[REQ-PERIPH-01]`, `[REQ-PERIPH-04]` | Valid NDJSON on LPUART1, `pwr=2`, `rails=1`, `dac=1`, `dac_err=0`, `usb=1`, `flt=0`, `flt_cnt=0`, `0 < stk_used < 4096`, `stk_tot=8192`. |
| **BV-04** | `test_usb_uac1_enumeration_and_alsa_formats` | `[REQ-USB-01..02]` | USB `cafe:4010` Full-Speed (`12 Mbps`); ALSA exposes 2ch `ASYNC` `S24_3LE` (`96000, 48000 Hz`, Alt 1) and `S16_LE` (`48000 Hz`, Alt 2). |
| **BV-05** | `test_uac1_alt1_24bit_96k_streaming_and_rt_headroom` | `[REQ-PERIPH-02]`, `[REQ-DSP-02..04]`, `[REQ-USB-02]` | During 2 s `S24_3LE` `96 kHz` playback: `pwr=3`, `stream=1`, advancing `hb`, `dma_err=0`, `sai_err=0`, steady-state `96 <= fifo <= 388`, ALSA `stream0` `Altset=1`, `Packet Size=582`, `Feedback Format=10.14`, `95000 <= Momentary freq <= 97000` Hz, `0 < isr_cyc < 100000` (`1 ms` budget), `0 < dma_cyc <= isr_cyc`, `usb_cyc > 0`, `stk_used < 8192`, clean return to `pwr=2`. |
| **BV-06** | `test_uac1_alt1_24bit_48k_streaming` | `[REQ-USB-02]` | During 2 s `S24_3LE` `48 kHz` playback: `Altset=1`, `294 <= Packet Size <= 582`, `47000 <= Momentary freq <= 49000` Hz, `48 <= fifo <= 388`, clean return to `pwr=2`. |
| **BV-07** | `test_uac1_alt2_16bit_48k_streaming` | `[REQ-USB-02]` | During 2 s `S16_LE` `48 kHz` playback: `Altset=2`, `Packet Size=196`, `47000 <= Momentary freq <= 49000` Hz, `48 <= fifo <= 582`, clean return to `pwr=2`. |
| **BV-08** | `test_iwdg1_stability_soak` | `[REQ-PWR-05]` | 3 s idle soak: `>= 8` NDJSON frames, strictly monotonic `ms`, `flt=0`, `flt_cnt=0`. |

## 4. Automated HIL Runner Invocation

```bash
# Pytest (recommended; install deps from firmware/scripts/hil/requirements.txt)
pytest -v firmware/scripts/hil/ --elf firmware/build_debug/fw.elf
pytest -v firmware/scripts/hil/ --skip-flash

# Standalone fallback (auto-delegates to pytest when installed)
python3 firmware/scripts/hil/run_hil.py --elf firmware/build_debug/fw.elf
```

## 5. Recorded Baseline Bring-Up Results (`2026-12-22`, `122.88 MHz VOS2 + Full ITCM + UAC1 24-bit Packed 96/48 kHz + 16-bit 48 kHz`)

- **Build**:
  - `stm32h7b0-release` (Full LTO): `.itcm_vector` `1024 B` + `.itcm` `28816 B` (`45.5%` of `64 KB` ITCM), `.boot_text` `1148 B` in Flash, `.rodata` `868 B`, `.data` `2236 B`, `.bss` `3676 B`, `.dma_buffers` `1568 B`.
  - `stm32h7b0-debug` (`-Og -g3`): `ITCMRAM` `37052 B / 64 KB` (`56.54%`), `FLASH` `39432 B / 128 KB` (`30.08%`), `DTCM_STATIC` `5936 B`, `AHBSRAM` `1568 B`.
  - `./scripts/verify_compliance.sh`: **7/7 PASSED** (ST submodules `stm32h7xx-hal-driver v1.11.7`, `cmsis-device-h7 v1.10.8`, `cmsis-core v5.6.0_cm7`, TinyUSB `0.21.0`).
- **BV-01 (`SWD`)**: PASS — `Cortex-M7 r1p1`, `Vtarget = 3.325 V`.
- **BV-02 (`Core/MPU/Clocks/Fault`)**: PASS — `PWR_CR3=0x05000002`, `COMP12_SR=0x3`, `GPIOE_ODR=0x4`, `DAC2_DHR12R1=1024` idle / `3072` streaming, `VTOR=0x0`, `MPU_CTRL=0x5`, `ACTVOS=VOS2`, `SWS=PLL1`, `AHBSRAM1/2EN=1`, `g_fault_diag` clean.
- **BV-03 (`Telemetry & Ready`)**: PASS — Release `ms=2887`, `stk=448/16384 B`, `vol=255`, `adc=25`, `flt=0`.
- **BV-04 (`USB/ALSA`)**: PASS — `cafe:4010` (`12 Mbps`), serial `003F002F`, ALSA `hw:3,0`, formats `['S16_LE', 'S24_3LE']`, `stream0` lists `Rates: 96000, 48000` (Alt 1) and `Rates: 48000` (Alt 2), `ASYNC` with Sync EP `0x81 IN`.
- **BV-05 (`Alt 1 S24_3LE 96 kHz 2 s`)**: PASS — `hb=514->2114` (`~1000/s`), `fifo=192`, `freq=96000 Hz (0x60.0000)`, `SAI2_CR1=0x082322e0` (`MCKDIV=2`, `MCLK=24.576 MHz`), `isr_max=17525 cyc` (`~143 us` / `1000 us` = `14.3%` CPU @ `122.88 MHz`), `stk=456 B`, `urun_delta=0`.
- **BV-06 (`Alt 1 S24_3LE 48 kHz 2 s`)**: PASS — `hb=6749->7549` (`~500/s`), `fifo=144`, `Packet Size=432`, `freq=47999 Hz (0x2f.ffa4)`, `SAI2_CR1=0x084322e0` (`MCKDIV=4`, `MCLK=12.288 MHz`), `isr_max=17843 cyc` (`~145 us` / `2000 us` = `7.3%` CPU), `stk=624 B`, `urun_delta=0`.
- **BV-07 (`Alt 2 S16_LE 48 kHz 2 s`)**: PASS — `hb=3532->4332`, `fifo=144`, `Packet Size=196`, `freq=48000 Hz (0x30.0000)`, `isr_max=17843 cyc`, `stk=624 B`, `urun_delta=0`.
- **BV-08 (`IWDG1 3 s Soak`)**: PASS — `16` frames, `ms=13118->16118`, monotonic, zero resets/faults.

*Fast word-wise `memcpy` baseline (`2026-12-24`, ITCM `UnalignedU32` `__aeabi_memcpy` override in `fast_memcpy.cpp`, `9/9` compliance with `Lines 98.0%, Branches 85.7%`): Release `96 kHz S24_3LE` `isr_max=5715 cyc`, `dma_max=5715 cyc` (`46.5 us` / `4.7%` of `1 ms`), `usb_max=2617 cyc` (`21.3 us`), `stk=472 B`; `48 kHz S24_3LE` `dma_max=5715 cyc` (`2.3%` of `2 ms`); `48 kHz S16_LE` `isr_max=5715 cyc`, `dma_max=5715 cyc`, `stk=656 B`; `Flash 37452 B`, `ITCM 35648 B`, `Stack 1528 B`, `VFP 476 ops` (`3.03x` total speedup vs `17300 cyc`).*

*Branchless DSP baseline (`2026-12-24`, `DcBlocker::ProcessBlock` + branchless `FormatSample` `vmaxnm`/`vminnm` + FPU `FZ`/`DN`): Release `96 kHz S24_3LE` `isr_max=8213 cyc`, `dma_max=8213 cyc` (`66.8 us` / `6.7%` of `1 ms`), `usb_max=2604 cyc` (`21.2 us`), `stk=464 B`; `48 kHz S24_3LE` `dma_max=8213 cyc` (`3.3%` of `2 ms`); `48 kHz S16_LE` `isr_max=8213 cyc`, `dma_max=8213 cyc`, `stk=656 B`; `Flash 36996 B`, `ITCM 35192 B`, `VFP 476 ops` (`28` `vmaxnm`/`vminnm`).*

*Isolated cycle telemetry baseline (`2026-12-24`, targeted `-O3` DSP/FIFO + `dma_cyc`/`usb_cyc`): Release `96 kHz S24_3LE` `isr_max=17300 cyc`, `dma_max=17300 cyc` (`140.8 us` / `14.1%` of `1 ms`), `usb_max=2604 cyc` (`21.2 us`); `48 kHz S24_3LE` `dma_max=17300 cyc` (`7.0%` of `2 ms`); `48 kHz S16_LE` caught `+438 cyc` USB preemption (`isr_max=17738 cyc`, `dma_max=17300 cyc`, `usb_max=2604 cyc`).*

*Previous baselines (`2026-12-22`): `Polish (48 kHz S32_LE, no dither)` Release `isr_max=20018 cyc` (`163 us` / `8.1%`); `Wave 3 (with TPDF dither)` Release `isr_max=23124 cyc` (`188 us` / `9.4%`); `122.88 MHz VOS2 + custom PI` Release `isr_max=23731 cyc` (`193 us` / `9.7%`); `245.76 MHz VOS0` Flash-XIP Release `isr_max=21462 cyc` (`87.3 us` / `4.4%`).*

## 6. Analog Loopback & Time-Sequenced L/R Channel Verification (`2026-12-24`)

Measured round-trip via `firmware/scripts/hil/audio_loopback.py` from `CLAK2 USB DAC` (`hw:3,0`, `J1` 6.35 mm output) into host `ALC892 Analog` Line-In (`hw:1,0`, `Line Boost=0 dB`, `Capture,0=0..+6 dB`):

- **Time-Sequenced L/R Channel Routing (`--lr-only`, pot `vol=88` / `-20.0 dB`, `-3.0 dBFS`)**: **12/12 PASS** across `96 kHz S24_3LE`, `48 kHz S24_3LE`, and `48 kHz S16_LE` (`Seg1 L=440/R=0`, `Seg2 L=0/R=880`, `Seg3 L=1320/R=1760`, `Seg4 L=660/R=0`; exact frequencies `+17 ppm`, `-58.3` to `-59.5 dB` isolation, `0` swaps).
- **ALC892 Line-In Headroom**: At CLAK2 `vol=48` (`0.0 dB` unity), `0 dBFS` digital lands `+12.6 dB` above ALC892 `0 dBFS`; the ALC892 analog front-end (before `Capture,0` PGA) clips at `-12 dBFS` (`THD=-32 dB`) and mutes at `>= -9 dBFS`. Unity loopback measurements therefore use `--level-dbfs -18.0` (`peak L=-5.42, R=-5.40 dBFS, clip=0`).
- **Full Suite @ Unity `vol=48`, `-18.0 dBFS` (ST-LINK Connected)**:
  - **Noise floor (`20 Hz–20 kHz` / A-wt / SOF-notched)**: L `-71.97 / -71.91 / -80.96 dBFS`, R `-71.93 / -71.87 / -80.87 dBFS` (`1k/2k/3k` USB SOF comb: `-72.5 / -83.7 / -78.7 dBFS`).
  - **Spectral purity (`96 kHz S24_3LE`)**: L `THD=-90.15 dB` (`0.0031%`, `H3=-109.7 dB`), R `THD=-87.80 dB` (`H3=-109.8 dB`), `SINAD=64.15 dB` raw / `72.79 dB` SOF-notched, `SFDR=70.36 dB` raw / `88.97 dB` SOF-notched, `L−R skew=-0.037°` (`-0.010` samples), `0` glitches (`max_blk=+1.3 dB`, `res_rms=-72.00 dBFS`).
  - **48 kHz modes**: `S24_3LE` L `THD=-89.99 dB` / `SOF-notched SINAD=69.67 dB` / `0` glitches; `S16_LE` L `THD=-89.70 dB` / `SOF-notched SINAD=70.34 dB` / `0` glitches.
  - **CCIF `19+20 kHz` IMD (`-24 dBFS/tone`)**: L `D2(1k)=-59.68 dBc` (coincident with `1 kHz` SOF spur), `D3(18k/21k)=-85.50 / -86.08 dBc`.
  - **Multi-tone FR (`96 kHz S24_3LE`, rel `997 Hz`)**: `43 Hz=-0.19 dB`, `101 Hz=-0.17 dB`, `3001 Hz=-0.02 dB`, `9973 Hz=-0.06 dB`, `18013 Hz=-0.13 dB`, `24007 Hz=-0.58 dB`, `35023 Hz=-0.83 dB` (L/R match within `0.01 dB`).
- **ST-LINK Disconnected Comparison (`vol=48`, `-18.0 dBFS`)**: Broadband SOF-notched floor improved `1.4 dB` (`-80.96 -> -82.39 dBFS`, `96 kHz` SOF-notched `SINAD=73.35 dB`), while `1 kHz / 3 kHz` USB FS SOF ground-loop spurs rose `+6.8 / +7.2 dB` (`-72.5 -> -65.7 dBFS` at `1 kHz`, `-78.7 -> -71.5 dBFS` at `3 kHz`) because removing the ST-LINK ground strap routed more USB return current through the single-ended 3.5 mm shield. `L−R skew=-0.008°` (`-0.002` samples), `FR` unchanged (`<= 0.01 dB`), `0` glitches. Floating headphones are unaffected by this PC loopback ground loop.

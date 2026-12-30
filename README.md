# CLAK2 (`dac_stm32h7b`) USB DAC

Bare-metal **C++23** composite USB Audio Class 1 (UAC1) Full-Speed + **WebUSB Vendor Bulk** DSP DAC and headphone amplifier firmware for the **STM32H7B0VBT6** (`CLAK2` PCB1), paired with a TI **PCM5122PWR** DAC, **OPA1622** headphone output stage, and **TPS65131** dual-rail supply.

No RTOS, zero heap allocation, STM32 Low-Layer (`LL`) + minimal CMSIS register drivers only, zero-Flash-fetch pure-ITCM runtime execution (Full LTO with all runtime code in W^X `PRIV_RO` ITCM and constants in `DTCM_RO`, leaving `1 MB` AXI SRAM unused), internal Bank 1 Flash wear-leveled preset persistence, and a zero-dependency WebUSB browser DSP studio.

## Key Specifications

| Subsystem | Detail |
| :--- | :--- |
| **MCU** | STM32H7B0VBT6 (`LQFP100`, Cortex-M7 r1p1 @ `122.88 MHz`, `VOS2`, LDO-only, `128 KB` Flash) |
| **Memory & Safety** | 8-region MPU: `112 KB` Flash (Sectors 0–13) + `16 KB` `FLASH_NVM` (Sectors 14–15), `64 KB` ITCM (MPU Region 5 `PRIV_RO` W^X: `.itcm_vector` + all runtime code), `8 KB` `DTCM_RO` (`.rodata`), `128 KB` DTCM (`1 KB` MPU `NO_ACCESS` stack guard + `8 KB` stack + `.data`/`.bss` + `DTCM_NOINIT` + `DTCM_EMERGENCY`), `1 MB` AXI SRAM (`0 B` used), `128 KB` Non-Cacheable `AHBSRAM` (`.dma_buffers`) |
| **Clocking** | External `12.288 MHz` CMOS oscillator (`HSE_BYPASS`); `PLL1` → `122.88 MHz` CPU / `49.152 MHz` `SAI2_A`; `PLL3` → `48.000 MHz` `USB` / `SPI2` / `LPUART1` / `ADC1` (`6.0 MHz`) |
| **Audio USB & Control** | Composite `bcdUSB 2.10` `USB_OTG_HS` embedded FS PHY (`DWC2` Slave/FIFO), UAC1 Async feedback (`AUDIO_FEEDBACK_METHOD_FIFO_COUNT`), stereo `Alt 1`: `S24_3LE` `96 kHz` (default) & `48 kHz`, `Alt 2`: `S16_LE` `48 kHz` + Interface 2 **WebUSB Vendor Bulk** (`EP 0x02`/`0x82`, `64 B`, BOS + MS OS 2.0 WinUSB) + browser studio in `web/` |
| **DAC & Output Stage** | `PCM5122PWR` (`SPI2` Mode 1, `1.5 Mbps`, readback-verified) + `SAI2_Block_A` Master TX (`32-bit` I2S, `DMA1_Stream1` circular) + `OPA1622` (`6.35 mm` `J1` & `3.5 mm` `CN1`) |
| **Volume & Telemetry** | `10 kΩ` potentiometer → `OPAMP1` → `ADC1` (`DMA1_Stream0`, `TIM6` `100 Hz`) superloop-only `SPI2` volume taper; `PA6` (`DAC2_OUT1`) status LED; optional non-blocking `LPUART1` NDJSON TX + DSP CLI RX (`115200 8N1`, `OFF` by default in `stm32h7b0-release`, `ON` in `stm32h7b0-release-lpuart` & `stm32h7b0-debug`) |
| **Fault Protection** | `COMP1`/`COMP2` rail-drop trips (ITCM NVIC Prio `0`, `< 1 us` dual-`BSRR` shutdown & mute, latched `kRailFault`), `DTS` thermal trip (`85 °C` / `-10 °C`, Prio `3`), and `IWDG1` supervision |
| **DSP Chain (`DspPipeline`)** | 4-stage variadic `DspChain` in single-precision FPU (`DcBlocker` → 10-band Cytomic/ZDF `SvfEq<10>` with Bell-first `ProcessPair` → BS2B / `Speaker ±30° ITD` crossfeed → branchless C¹ cubic `SoftClipper`), lock-free 2-slot double-buffered coefficients, 4-frame linear taper underrun concealment, and branchless Q31 formatting |
| **Preset Persistence (`FLASH_NVM`)** | Internal Bank 1 Sectors 14–15 (`2 × 8 KB`, `64 × 128 B` append-only ping-pong log = `1.28M` save endurance), IEEE 802.3 CRC-32 + commit-word-last `128-bit` programming, deduplication, `2 s` cooldown, zero-underrun live save during `96 kHz` playback, and boot-only `BFHFNMIGN+FAULTMASK` torn-ECC recovery |

## Repository Layout

```text
.
├── firmware/
│   ├── inc/clak2/       # Portable headers (pal, bsp, dsp, drv, pwr, svc, usb, app, target)
│   ├── src/             # Implementations, startup, fast ITCM memcpy, syscall stubs, main
│   ├── test/            # Host Google Tests (standard + ASan/UBSan + coverage)
│   ├── linker/          # stm32h7b0.ld memory layout
│   ├── cmake/           # CompilerOptions.cmake and Dependencies.cmake
│   ├── ext/             # Git submodules (stm32h7xx-hal-driver, cmsis-device-h7, cmsis-core, tinyusb, googletest)
│   ├── scripts/         # Compliance checks, ELF/stack audit, coverage gate, hardware-doc query, HIL suite
│   └── docs/            # Normative specs, architecture map, bench baseline, review standard
├── web/                 # Zero-dependency WebUSB DSP Studio (native ES modules + Node tests)
├── hardware/            # PCB schematics, BOM, Gerbers, and datasheet reference manifest
└── util/                # Supporting utilities
```

## Quick Start

```bash
# 1. Clone with pinned submodules
git submodule update --init --recursive

# 2. Run host unit tests & sanitizers (from firmware/)
cd firmware
ctest --preset host-tests
ctest --preset host-sanitizers

# 3. Build STM32H7B0 firmware
#    - stm32h7b0-release        -> build/fw.elf        (default production, LPUART1 OFF, Full LTO)
#    - stm32h7b0-release-lpuart -> build_lpuart/fw.elf (Release + LPUART1 for HIL/bench, Full LTO)
#    - stm32h7b0-debug          -> build_debug/fw.elf  (Debug + LPUART1)
cmake --preset stm32h7b0-release        && cmake --build --preset stm32h7b0-release
cmake --preset stm32h7b0-release-lpuart && cmake --build --preset stm32h7b0-release-lpuart
cmake --preset stm32h7b0-debug          && cmake --build --preset stm32h7b0-debug

# 4. Run full 10-check compliance gate (zero-heap, FPU, formatting, tests, clang-tidy, LTO ELF/stack, coverage, WebUSB Node tests)
./scripts/verify_compliance.sh

# 5. Flash default production build via ST-LINK V3 / OpenOCD
openocd -f interface/stlink.cfg -f target/stm32h7x.cfg -c "adapter speed 1000; reset_config srst_only srst_nogate connect_assert_srst; program build/fw.elf verify reset exit"

# 6. Run automated Hardware-in-the-Loop (HIL) suites
#    run_hil.py requires LPUART1 (build_lpuart/fw.elf or build_debug/fw.elf); webusb_test.py works on default build/fw.elf
python3 scripts/hil/run_hil.py --elf build_lpuart/fw.elf
python3 scripts/hil/webusb_test.py

# 7. Optional: analog loopback DSP/EQ & L/R channel checks
#    --eq-check requires LPUART1; --lr-only works directly on default build/fw.elf
python3 scripts/hil/audio_loopback.py --eq-check --level-dbfs -3.0
python3 scripts/hil/audio_loopback.py --lr-only

# 8. Launch & test the WebUSB DSP Studio (requires Node.js >= 22)
cd ../web && npm test && npm run serve
```

## Verified v2.1.1 Metrics (`122.88 MHz VOS2`, Full LTO)

| Metric | Measured | Budget / Limit |
| :--- | ---: | ---: |
| **Flash (app partition)** | `49,352 B` (`43.0%`) | `114,688 B` (`112 KB`; `+5,612 B` w/ LPUART) |
| **ITCM (all runtime code)** | `47,272 B` (`72.1%`) | `65,536 B` (`80.4%` w/ LPUART) |
| **AXI SRAM** | `0 B` (`0.0%`) | `1,048,576 B` |
| **DTCM static (`.data` + `.bss`)** | `8,268 B` (`7.8%`) | `105,472 B` |
| **Main stack (static / live HIL)** | `2,024 B` / `648 B` | `8,192 B` (`4,096 B` budget) |
| **`DMA1_Stream1` peak (`96 kHz` bypass)** | `4,296 cyc` (`35.0 us`, `3.5%`) | `122,880 cyc` (`1 ms`) |
| **`DMA1_Stream1` peak (`96 kHz` 10-band+ITD+SC)** | `38,066 cyc` (`310 us`, `31.0%`) | `122,880 cyc` (`1 ms`) |
| **`OTG_HS` peak** | `2,627 cyc` (`21.4 us`) | — |
| **Compliance gate** | `10 / 10 PASS` | `201/201` C++ · `53/53` WebUSB |
| **Host coverage (Line / Branch)** | `98.8%` / `88.0%` | `95.0%` / `80.0%` |
| **HIL / WebUSB NVM / Loopback EQ** | `8/8 PASS` · `5/5 PASS` · `+0.00 dB` | `0.139 dB` parity, `0` underruns |

## Documentation

- [Requirements Specification (`reqs.md`)](firmware/docs/reqs.md) — normative `[REQ-*]` contract
- [Architecture & Concurrency Map (`architecture_map.md`)](firmware/docs/architecture_map.md) — layer DAG, MPU table, NVIC priorities, cross-ISR state
- [Bench Verification & Baseline (`bench_verification.md`)](firmware/docs/bench_verification.md) — telemetry contract, HIL acceptance criteria, loopback results
- [HIL Runner Guide (`scripts/hil/README.md`)](firmware/scripts/hil/README.md) — pytest/standalone HIL, `webusb_test.py`, `dsp_ab.py`, and `audio_loopback.py` usage
- [WebUSB DSP Studio (`web/README.md`)](web/README.md) — browser studio setup, Linux udev rule, tests, and module architecture
- [Hardware Reference Datasheets](hardware/reference/README.md) — official vendor datasheet links, revisions, and SHA-256 manifest
- [Agent & Execution Guidelines](AGENTS.md) · [Firmware Guidelines](firmware/AGENTS.md)

## License

- **Software** (`firmware/`, `web/`, `util/`): [MIT License](LICENSE) (`Copyright (c) 2026 ajwstone`).
- **Hardware** (`hardware/` — schematics, BOM, Gerbers, PCB assets): [CERN Open Hardware Licence Version 2 – Permissive (`CERN-OHL-P-2.0`)](hardware/LICENSE).
- **Third-party submodules** (`firmware/ext/`): governed by their respective upstream licenses (ST CMSIS/HAL, TinyUSB, GoogleTest).

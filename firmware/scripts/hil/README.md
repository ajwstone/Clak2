# CLAK2 Hardware-in-the-Loop (HIL) Runner

Repeatable bench verification suite for the STM32H7B0VBT6 CLAK2 USB DAC board connected via ST-LINK V3 (SWD + LPUART1 VCP) and USB.

## Setup

```bash
python3 -m pip install -r firmware/scripts/hil/requirements.txt
# or inside firmware/.venv:
firmware/.venv/bin/pip install -r firmware/scripts/hil/requirements.txt
```

## Usage

> **LPUART1 Build Requirement**: The default production Release preset (`stm32h7b0-release` → `firmware/build/fw.elf`) builds with `CLAK2_ENABLE_LPUART=OFF`. `run_hil.py`, `audio_loopback.py --eq-check`, and `dsp_ab.py` require an LPUART-enabled image (`firmware/build_lpuart/fw.elf` or `firmware/build_debug/fw.elf`), while `webusb_test.py` and `audio_loopback.py --lr-only` work directly against `firmware/build/fw.elf`.

### With `pytest` (recommended)

```bash
# Full run (flash firmware/build_lpuart/fw.elf or build_debug/fw.elf + all 8 checks)
pytest -v firmware/scripts/hil/ --elf firmware/build_lpuart/fw.elf

# Skip flashing (test currently running LPUART-enabled image)
pytest -v firmware/scripts/hil/ --skip-flash

# Override serial port or skip ALSA playback checks
pytest -v firmware/scripts/hil/ --port /dev/ttyACM0 --skip-audio
```

### Standalone runner (auto-uses `pytest` if installed, else built-in runner)

```bash
python3 firmware/scripts/hil/run_hil.py --elf firmware/build_lpuart/fw.elf
python3 firmware/scripts/hil/run_hil.py --skip-flash
```

## Checks Covered

1. `test_swd_connectivity`: OpenOCD SWD probe sees STM32H7B0 Cortex-M7 r1p1 target.
2. `test_core_mpu_clocks_and_fault_clean`: `VTOR=0`, `MPU->CTRL=5`, I/D-Cache enabled, `PWR_CR3` (`LDOEN=1`, `USB33DEN=1`, `USBREGEN=0`, `USB33RDY=1`), `PLL1` active, `AHBSRAM1/2` clocked, no `.noinit` fault latch.
3. `test_lpuart1_telemetry_boot_and_rails_ready`: valid NDJSON on LPUART1 (`115200 8N1`), `pwr==2`, `rails==1`, `dac==1`, `dac_err==0`, `usb==1`, `flt==0`, `stk_used < 4096`, `stk_tot==8192`.
4. `test_usb_uac1_enumeration_and_alsa_formats`: USB `cafe:4010` Full-Speed (`12 Mbps`) + ALSA card exposing 2ch `ASYNC` `S24_3LE` (`96000, 48000 Hz`, Alt 1) and `S16_LE` (`48000 Hz`, Alt 2).
5. `test_uac1_alt1_24bit_96k_streaming_and_rt_headroom`: 2 s `S24_3LE` `96 kHz` playback verifies `pwr==3`, `stream==1`, advancing `hb`, `Packet Size=582`, `Feedback Format=10.14`, `95000..97000 Hz`, `96 <= fifo <= 388`, `dma_err==0`, `sai_err==0`, `0 < isr_cyc < 100000`, `0 < dma_cyc <= isr_cyc`, `usb_cyc > 0`, `stk_used < 8192`, and clean return to `pwr==2`.
6. `test_uac1_alt1_24bit_48k_streaming`: 2 s `S24_3LE` `48 kHz` playback verifies `Altset=1`, `294 <= Packet Size <= 582`, `47000..49000 Hz`, `48 <= fifo <= 388`, and clean return to `pwr==2`.
7. `test_uac1_alt2_16bit_48k_streaming`: 2 s `S16_LE` `48 kHz` playback verifies `Altset=2`, `Packet Size=196`, `47000..49000 Hz`, `48 <= fifo <= 582`, and clean return to `pwr==2`.
8. `test_iwdg1_stability_soak`: 3 s idle soak confirming monotonic `ms` progression with zero resets or fault latches.

## Analog Loopback & L/R Channel Verification (`audio_loopback.py`)

Optional round-trip analog verification using a 3.5 mm TRS loopback cable into a host Line-In (requires `numpy` and `scipy`). Automatically saves and restores ALSA `Line Boost` and `Capture,0` mixer settings and tolerates a disconnected ST-LINK.

```bash
# Full quality suite (default -3.0 dBFS for pot ~50% / -20 dB)
python3 firmware/scripts/hil/audio_loopback.py

# Fast 12-segment time-sequenced L/R channel routing check across all 3 USB modes
python3 firmware/scripts/hil/audio_loopback.py --lr-only

# BV-10: 10-band Cytomic SVF EQ analytical accuracy + stress check
python3 firmware/scripts/hil/audio_loopback.py --eq-check --level-dbfs -3.0

# BS2B / ITD crossfeed and SoftClipper loopback check
python3 firmware/scripts/hil/audio_loopback.py --dsp-check --level-dbfs -3.0

# Specify capture card/device or lower level (e.g. -18.0 dBFS when DAC is at 0 dB unity)
python3 firmware/scripts/hil/audio_loopback.py --capture-card 1 --capture-device 0 --level-dbfs -18.0
```

> **Line-In Headroom Note**: Consumer motherboard codecs (e.g. Realtek ALC892) clip around `~1 Vrms` before the capture PGA; when testing CLAK2 at `0.0 dB` unity (`vol=48`), use `--level-dbfs -18.0` to stay in the linear window.

## WebUSB + Internal Flash NVM Verification (`webusb_test.py`, BV-09)

Exercises the composite WebUSB Vendor Bulk interface (`CAFE:4010`, Interface 2, `EP 0x02`/`0x82`) and Bank 1 `FLASH_NVM` preset persistence across 5 checks: BOS / MS OS 2.0 descriptors, CRC-32 RPCs with error recovery, concurrent `96 kHz S24_3LE` streaming, live `NVM_SAVE` (dedup, `2 s` cooldown, `0` underruns), and persistence across OpenOCD hardware reset.

On Linux, install `web/99-clak2-webusb.rules` first (see `web/README.md`), then run:

```bash
python3 firmware/scripts/hil/webusb_test.py
```

## Interactive LPUART1 DSP A/B Console (`dsp_ab.py`)

Lightweight serial utility for quick live A/B switching of crossfeed presets (`0..4`), `SoftClipper`, EQ bypass, and AutoEQ `.txt` profile loading over the ST-LINK V3 LPUART1 virtual COM port:

```bash
python3 firmware/scripts/hil/dsp_ab.py
```

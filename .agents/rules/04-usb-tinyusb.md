---
trigger: glob
description: Layer 4 TinyUSB UAC1 Full-Speed DWC2 Slave/FIFO, 10.14 feedback, and direct ep_out_ff streaming rules.
globs: firmware/inc/clak2/usb/**, firmware/src/usb/**, firmware/test/usb/**, inc/clak2/usb/**, src/usb/**, test/usb/**
---

# Layer 4: TinyUSB UAC1 FS DWC2 Slave/FIFO Contracts [REQ-USB-01..02]

1. **DWC2 Slave/FIFO Mode**: Configure `CFG_TUD_DWC2_SLAVE_ENABLE=1` and `CFG_TUD_DWC2_DMA_ENABLE=0` (note: TinyUSB v0.20 ignores the legacy misspelled `CFG_TUD_DWC2_DMA` macro). Keep `ep_out_ff` in fast zero-wait `DTCM`.
2. **Single Ring Buffer (No `SPSCQueue`)**: Read whole stereo frames directly from TinyUSB's `ep_out_ff` inside `UsbCriticalSection` (never odd word counts).
3. **`OTG_HS_IRQn` Priority & `BASEPRI` Locking**: Explicitly configure `OTG_HS_IRQn` to Priority `1` (below Priority 0 `COMP_IRQn`, above Priority 2 `DMA1_Stream1_IRQn`) before `tusb_init()`. Wrap `tud_task()` in `ScopedSaiDmaBasepriLock` (`BASEPRI = 0x20`, masking `DMA1_Stream1` Prio 2 while leaving `OTG_HS_IRQn` Prio 1 unmasked for DWC2 `RXFLVL` Global OUT NAK draining per RM0455 §62.15.6) with zero SPI transactions inside `tud_task()`.
4. **UAC1 Formats & Feedback**: Support `Alt 0` (zero bandwidth), `Alt 1` (`24-bit packed`, `bSubframeSize=3`, `6 B/frame`, `582 B` max packet, `96 kHz` listed first / default `GET_CUR` hint + `48 kHz`), and `Alt 2` (`16-bit`, `4 B/frame`, `196 B` max packet, `48 kHz`). Use TinyUSB's built-in `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` via `tud_audio_feedback_params_cb()` (`192`-frame target = `1152 B` @ `96 kHz`, `120`-frame target = `720 B` Alt 1 / `480 B` Alt 2 @ `48 kHz`, `63/64` IIR, clamped to `±1` frame/ms matching `wMaxPacketSize`).
5. **Underrun Concealment**: Apply click-free 4-frame linear taper to `0.0f` followed by silence without reading stale memory.

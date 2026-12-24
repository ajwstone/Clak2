"""Shared HIL check implementations used by both pytest and run_hil.py."""

from __future__ import annotations

import threading
import time

from hil_utils import (
    ADDR_FAULT_DIAG_MAGIC,
    FAULT_DIAG_MAGIC,
    REG_COMP12_SR,
    REG_GPIOD_ODR,
    REG_GPIOE_ODR,
    REG_MPU_CTRL,
    REG_PWR_CR3,
    REG_PWR_CSR1,
    REG_RCC_AHB2ENR,
    REG_RCC_CFGR,
    REG_RCC_CR,
    REG_SCB_CCR,
    REG_SCB_VTOR,
    TelemetryReader,
    find_clak2_alsa_card,
    find_clak2_usb_device,
    openocd_probe_swd,
    openocd_read_u32_map,
    read_alsa_stream0_metrics,
    start_sine_playback_alsa,
)

REQUIRED_TELEMETRY_KEYS = {
    "ms",
    "pwr",
    "rails",
    "dac",
    "dac_err",
    "usb",
    "stream",
    "vol",
    "adc",
    "hb",
    "dma_err",
    "sai_err",
    "urun",
    "fifo",
    "isr_cyc",
    "dma_cyc",
    "usb_cyc",
    "stk_used",
    "stk_tot",
    "flt",
    "flt_cnt",
}


def check_swd_connectivity() -> str:
    info = openocd_probe_swd()
    assert info["cpu"] is not None, f"Cortex-M7 not detected:\n{info['raw']}"
    assert info["target_voltage"] is not None and 3.0 <= info["target_voltage"] <= 3.6
    return f"{info['cpu']}, Vtarget={info['target_voltage']:.3f} V"


def check_core_mpu_clocks_and_fault_clean() -> str:
    regs = openocd_read_u32_map(
        {
            "VTOR": REG_SCB_VTOR,
            "MPU_CTRL": REG_MPU_CTRL,
            "CCR": REG_SCB_CCR,
            "PWR_CR3": REG_PWR_CR3,
            "PWR_CSR1": REG_PWR_CSR1,
            "RCC_CR": REG_RCC_CR,
            "RCC_CFGR": REG_RCC_CFGR,
            "RCC_AHB2ENR": REG_RCC_AHB2ENR,
            "GPIOE_ODR": REG_GPIOE_ODR,
            "GPIOD_ODR": REG_GPIOD_ODR,
            "COMP12_SR": REG_COMP12_SR,
            "FAULT_MAGIC": ADDR_FAULT_DIAG_MAGIC,
        }
    )
    assert regs["VTOR"] == 0x00000000
    assert regs["MPU_CTRL"] == 0x00000005
    assert (regs["CCR"] & 0x00030000) == 0x00030000  # IC + DC enabled
    assert (regs["PWR_CR3"] & (1 << 1)) != 0  # LDOEN
    assert (regs["PWR_CR3"] & (1 << 24)) != 0  # USB33DEN
    assert (regs["PWR_CR3"] & (1 << 25)) == 0  # USBREGEN = 0
    assert (regs["PWR_CR3"] & (1 << 26)) != 0  # USB33RDY
    assert (regs["PWR_CSR1"] & (1 << 13)) != 0  # ACTVOSRDY
    assert ((regs["RCC_CFGR"] >> 3) & 0x7) == 0x3  # SWS = PLL1
    assert (regs["RCC_AHB2ENR"] & 0x60000000) == 0x60000000  # AHBSRAM1/2EN
    assert regs["FAULT_MAGIC"] != FAULT_DIAG_MAGIC
    return (
        f"PWR_CR3={regs['PWR_CR3']:#010x} COMP12_SR={regs['COMP12_SR']:#x} "
        f"GPIOE_ODR={regs['GPIOE_ODR']:#x}"
    )


def check_lpuart1_telemetry_boot_and_rails_ready(
    serial_port: str, baud_rate: int
) -> str:
    with TelemetryReader(serial_port, baud=baud_rate) as reader:
        frame = reader.wait_for(
            lambda f: f.get("pwr") == 2 and f.get("dac") == 1, timeout_s=4.0
        )
    assert REQUIRED_TELEMETRY_KEYS.issubset(frame.keys())
    assert frame["rails"] == 1
    assert frame["dac"] == 1
    assert frame["dac_err"] == 0
    assert frame["usb"] == 1
    assert frame["flt"] == 0
    assert frame["flt_cnt"] == 0
    assert 0 < int(frame["stk_used"]) < 4096
    assert int(frame["stk_tot"]) == 8192
    return (
        f"ms={frame['ms']} stk={frame['stk_used']}/{frame['stk_tot']} "
        f"vol={frame['vol']} adc={frame['adc']}"
    )


def check_usb_uac1_enumeration_and_alsa_formats() -> str:
    usb = find_clak2_usb_device()
    assert usb is not None, "CLAK2 USB device (cafe:4010) not found in sysfs"
    assert usb["speed_mbps"] == "12"
    alsa = find_clak2_alsa_card()
    assert alsa is not None, "CLAK2 ALSA USB-Audio card not found in /proc/asound/cards"
    assert 48000 in alsa.rates
    assert 96000 in alsa.rates
    assert "S24_3LE" in alsa.formats
    assert "S16_LE" in alsa.formats
    return (
        f"usb={usb['vid']}:{usb['pid']} ({usb['speed_mbps']}M) "
        f"serial={usb['serial']} alsa={alsa.hw_device} "
        f"fmts={list(alsa.formats)} rates={list(alsa.rates)}"
    )


def _stream_and_collect(
    serial_port: str,
    baud_rate: int,
    card_index: int,
    hw_dev: str,
    sample_format: str,
    rate_hz: int,
    duration_s: float = 2.0,
) -> tuple[list[dict[str, object]], dict[str, object]]:
    proc, pcm = start_sine_playback_alsa(
        hw_dev=hw_dev, sample_format=sample_format, rate_hz=rate_hz, duration_s=duration_s
    )
    stream0_metrics: dict[str, object] = {}

    def _feed() -> None:
        assert proc.stdin is not None
        try:
            proc.stdin.write(pcm)
            proc.stdin.close()
        except BrokenPipeError:
            pass

    def _sample_stream0() -> None:
        time.sleep(min(1.0, duration_s * 0.5))
        stream0_metrics.update(read_alsa_stream0_metrics(card_index))

    writer = threading.Thread(target=_feed, daemon=True)
    sampler = threading.Thread(target=_sample_stream0, daemon=True)
    writer.start()
    sampler.start()
    try:
        with TelemetryReader(serial_port, baud=baud_rate) as reader:
            frames = reader.collect_frames(duration_s=duration_s + 0.6)
    finally:
        writer.join(timeout=2.0)
        sampler.join(timeout=2.0)
        rc = proc.wait(timeout=5.0)
        if rc != 0:
            stderr = proc.stderr.read().decode("utf-8", errors="ignore") if proc.stderr else ""
            raise AssertionError(f"aplay ({sample_format}) failed rc={rc}: {stderr}")
    return frames, stream0_metrics


def check_uac1_stream(
    serial_port: str,
    baud_rate: int,
    sample_format: str,
    rate_hz: int,
    expected_alt: int,
    max_pkt: int,
    fifo_min_final: int,
    fifo_max: int,
    isr_limit: int,
) -> str:
    alsa = find_clak2_alsa_card()
    assert alsa is not None
    frames, stream0 = _stream_and_collect(
        serial_port,
        baud_rate,
        alsa.card_index,
        alsa.hw_device,
        sample_format,
        rate_hz=rate_hz,
        duration_s=2.0,
    )
    active = [f for f in frames if f.get("pwr") == 3 and f.get("stream") == 1]
    assert len(active) >= 2, f"Expected active streaming frames, got: {frames}"
    hbs = [int(f["hb"]) for f in active]
    assert max(hbs) > min(hbs), f"DMA heartbeat did not advance: {hbs}"
    assert all(int(f["dma_err"]) == 0 for f in active)
    assert all(int(f["sai_err"]) == 0 for f in active)
    steady = [f for f in active if int(f["hb"]) > int(active[0]["hb"])]
    assert len(steady) >= 1, f"Expected steady-state frames: {active}"
    assert all(0 < int(f["fifo"]) <= fifo_max for f in steady), f"fifo out of range: {steady}"
    assert fifo_min_final <= int(steady[-1]["fifo"]) <= fifo_max
    assert stream0.get("running") is True, f"stream0 not running: {stream0}"
    assert stream0.get("feedback_format") == "10.14", f"unexpected feedback format: {stream0}"
    assert stream0.get("altset") == expected_alt, f"unexpected altset: {stream0}"
    pkt_sz = stream0.get("packet_size")
    min_pkt = (rate_hz // 1000 + 1) * (6 if sample_format == "S24_3LE" else 4)
    assert isinstance(pkt_sz, int) and min_pkt <= pkt_sz <= max_pkt, (
        f"unexpected packet_size: {stream0}"
    )
    freq_hz = stream0.get("momentary_freq_hz")
    assert isinstance(freq_hz, int) and (rate_hz - 1000) <= freq_hz <= (rate_hz + 1000), (
        f"bad Momentary freq: {stream0}"
    )
    max_isr = max(int(f["isr_cyc"]) for f in active)
    assert 0 < max_isr < isr_limit, f"DMA ISR max cycles out of bounds: {max_isr}"
    max_dma = max(int(f["dma_cyc"]) for f in active)
    max_usb = max(int(f["usb_cyc"]) for f in active)
    assert 0 < max_dma <= max_isr, (
        f"Isolated DMA cycles out of bounds: dma={max_dma} isr={max_isr}"
    )
    assert max_usb > 0, f"USB ISR max cycles did not advance: {max_usb}"
    max_stk = max(int(f["stk_used"]) for f in active)
    assert max_stk < 8192
    uruns = int(active[-1]["urun"]) - int(active[0]["urun"])
    with TelemetryReader(serial_port, baud=baud_rate) as reader:
        idle = reader.wait_for(
            lambda f: f.get("pwr") == 2 and f.get("stream") == 0, timeout_s=3.0
        )
    assert idle["flt"] == 0
    return (
        f"frames={len(active)} hb={min(hbs)}->{max(hbs)} fifo={steady[-1]['fifo']} "
        f"freq={freq_hz} Hz ({stream0.get('momentary_freq_hex')}) "
        f"isr_max={max_isr} cyc dma_max={max_dma} cyc usb_max={max_usb} cyc "
        f"stk={max_stk} B urun_delta={uruns}"
    )


def check_iwdg1_stability_soak(serial_port: str, baud_rate: int) -> str:
    with TelemetryReader(serial_port, baud=baud_rate) as reader:
        frames = reader.collect_frames(duration_s=3.0)
    assert len(frames) >= 8, f"Too few telemetry frames during 3 s soak: {len(frames)}"
    ms_vals = [int(f["ms"]) for f in frames]
    assert all(b > a for a, b in zip(ms_vals, ms_vals[1:])), (
        f"Non-monotonic ms (reset?): {ms_vals}"
    )
    assert all(int(f["flt"]) == 0 and int(f["flt_cnt"]) == 0 for f in frames)
    return f"{len(frames)} frames, ms={ms_vals[0]}->{ms_vals[-1]}"

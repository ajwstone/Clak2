"""Shared OpenOCD, LPUART1 NDJSON telemetry, USB, and ALSA helpers for CLAK2 HIL."""

from __future__ import annotations

import glob
import json
import math
import re
import struct
import subprocess
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable

import serial

CLAK2_USB_VID = "cafe"
CLAK2_USB_PID = "4010"
DEFAULT_BAUD = 115200
OPENOCD_CFG_ARGS = ("-f", "interface/stlink.cfg", "-f", "target/stm32h7x.cfg")

# STM32H7B0VBT6 register addresses
REG_DBGMCU_APB4FZ1 = 0x5C001054
DBGMCU_APB4FZ1_DBG_IWDG1 = 0x00040000

REG_SCB_VTOR = 0xE000ED08
REG_SCB_CCR = 0xE000ED14
REG_MPU_CTRL = 0xE000ED94
REG_PWR_CSR1 = 0x58024804
REG_PWR_CR3 = 0x5802480C
REG_RCC_CR = 0x58024400
REG_RCC_CFGR = 0x58024410
REG_RCC_AHB2ENR = 0x580244DC
REG_GPIOE_ODR = 0x58021014
REG_GPIOD_ODR = 0x58020C14
REG_COMP12_SR = 0x58003800
ADDR_FAULT_DIAG_MAGIC = 0x2001FDC0
FAULT_DIAG_MAGIC = 0x434C4B32


def detect_stlink_serial_port() -> str:
    """Finds the ST-LINK V3 virtual COM port (/dev/serial/by-id/*STLINK*, /dev/ttyACM0, or /dev/ttyUSB0)."""
    matches = sorted(glob.glob("/dev/serial/by-id/*STLINK*"))
    if matches:
        return str(Path(matches[0]).resolve())
    for candidate in ("/dev/ttyACM0", "/dev/ttyUSB0"):
        if Path(candidate).exists():
            return candidate
    raise FileNotFoundError("No ST-LINK LPUART1 serial device found (/dev/ttyACM* or /dev/ttyUSB*).")


def _run_openocd(commands: str, timeout_s: float = 30.0) -> subprocess.CompletedProcess[str]:
    cmd = ["openocd", *OPENOCD_CFG_ARGS, "-c", commands]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout_s, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"OpenOCD failed (rc={proc.returncode}):\n{proc.stdout}\n{proc.stderr}")
    return proc


def openocd_probe_swd() -> dict[str, Any]:
    """Probes SWD connectivity and parses target voltage and CPU identity."""
    proc = _run_openocd("init; targets; shutdown")
    combined = f"{proc.stdout}\n{proc.stderr}"
    voltage_match = re.search(r"Target voltage:\s*([0-9.]+)", combined)
    cpu_match = re.search(r"Cortex-M7\s+\S+", combined)
    return {
        "target_voltage": float(voltage_match.group(1)) if voltage_match else None,
        "cpu": cpu_match.group(0) if cpu_match else None,
        "raw": combined,
    }


def openocd_flash_elf(elf_path: str | Path) -> str:
    """Programs, verifies, and resets the STM32H7B0 target with the given ELF."""
    elf = Path(elf_path).resolve()
    if not elf.exists():
        raise FileNotFoundError(f"ELF not found: {elf}")
    proc = _run_openocd(
        f"adapter speed 1000; reset_config srst_only srst_nogate connect_assert_srst; "
        f"program {elf} verify reset exit",
        timeout_s=60.0,
    )
    return f"{proc.stdout}\n{proc.stderr}"


def openocd_read_u32_map(addr_map: dict[str, int]) -> dict[str, int]:
    """Halts target, freezes IWDG1, reads 32-bit words via OpenOCD, and resumes."""
    parts = ["init", "halt", f"mww {REG_DBGMCU_APB4FZ1:#x} {DBGMCU_APB4FZ1_DBG_IWDG1:#x}"]
    for name, addr in addr_map.items():
        parts.append(f'echo "{name}=[mdw {addr:#x}]"')
    parts.extend(["resume", "shutdown"])
    proc = _run_openocd("; ".join(parts))
    combined = f"{proc.stdout}\n{proc.stderr}"
    out: dict[str, int] = {}
    for name in addr_map:
        m = re.search(rf"{re.escape(name)}=0x[0-9a-fA-F]+:\s*([0-9a-fA-F]{{8}})", combined)
        if not m:
            raise RuntimeError(f"Failed to parse {name} from OpenOCD output:\n{combined}")
        out[name] = int(m.group(1), 16)
    return out


def flush_serial_input(
    port: str, baud: int = DEFAULT_BAUD, settle_s: float = 0.05
) -> None:
    """Opens the VCP briefly, lets pending cdc_acm URBs land, and flushes RX."""
    with serial.Serial(port, baud, timeout=0.1) as ser:
        time.sleep(settle_s)
        ser.reset_input_buffer()


class TelemetryReader:
    """Context-managed NDJSON line reader over pyserial."""

    def __init__(self, port: str, baud: int = DEFAULT_BAUD, timeout_s: float = 0.5) -> None:
        self.port = port
        self.baud = baud
        self.timeout_s = timeout_s
        self._ser: serial.Serial | None = None

    def __enter__(self) -> "TelemetryReader":
        self._ser = serial.Serial(self.port, self.baud, timeout=self.timeout_s)
        time.sleep(0.05)
        self._ser.reset_input_buffer()
        # Discard potential partial line already in flight on the wire.
        self._ser.readline()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        if self._ser is not None:
            self._ser.close()
            self._ser = None

    def read_frame(self, timeout_s: float = 2.0) -> dict[str, Any] | None:
        """Reads and decodes the next valid JSON object line before timeout."""
        assert self._ser is not None
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            raw = self._ser.readline()
            if not raw:
                continue
            text = raw.decode("utf-8", errors="ignore").strip()
            if not (text.startswith("{") and text.endswith("}")):
                continue
            try:
                frame = json.loads(text)
            except json.JSONDecodeError:
                continue
            if isinstance(frame, dict):
                return frame
        return None

    def collect_frames(self, duration_s: float) -> list[dict[str, Any]]:
        """Collects all valid JSON frames arriving within duration_s seconds."""
        frames: list[dict[str, Any]] = []
        deadline = time.monotonic() + duration_s
        while time.monotonic() < deadline:
            remaining = max(0.05, deadline - time.monotonic())
            frame = self.read_frame(timeout_s=min(0.5, remaining))
            if frame is not None:
                frames.append(frame)
        return frames

    def wait_for(
        self, predicate: Callable[[dict[str, Any]], bool], timeout_s: float = 3.0
    ) -> dict[str, Any]:
        """Waits until a frame satisfies predicate or raises TimeoutError."""
        deadline = time.monotonic() + timeout_s
        last: dict[str, Any] | None = None
        while time.monotonic() < deadline:
            frame = self.read_frame(timeout_s=min(0.5, max(0.05, deadline - time.monotonic())))
            if frame is None:
                continue
            last = frame
            if predicate(frame):
                return frame
        raise TimeoutError(f"Telemetry condition not met within {timeout_s:.1f}s (last={last})")


def find_clak2_usb_device() -> dict[str, str] | None:
    """Finds CLAK2 USB device (cafe:4010) via Linux sysfs."""
    for dev_dir in sorted(Path("/sys/bus/usb/devices").iterdir()):
        vid_file = dev_dir / "idVendor"
        pid_file = dev_dir / "idProduct"
        if not (vid_file.exists() and pid_file.exists()):
            continue
        vid = vid_file.read_text(encoding="utf-8").strip().lower()
        pid = pid_file.read_text(encoding="utf-8").strip().lower()
        if vid == CLAK2_USB_VID and pid == CLAK2_USB_PID:
            def _opt(name: str) -> str:
                p = dev_dir / name
                return p.read_text(encoding="utf-8").strip() if p.exists() else ""

            return {
                "path": str(dev_dir),
                "vid": vid,
                "pid": pid,
                "speed_mbps": _opt("speed"),
                "manufacturer": _opt("manufacturer"),
                "product": _opt("product"),
                "serial": _opt("serial"),
            }
    return None


@dataclass(frozen=True)
class AlsaCardInfo:
    card_index: int
    hw_device: str
    description: str
    formats: tuple[str, ...]
    rates: tuple[int, ...]
    raw_stream0: str


def find_clak2_alsa_card() -> AlsaCardInfo | None:
    """Parses /proc/asound/cards and stream0 for the CLAK2 USB DAC."""
    cards_path = Path("/proc/asound/cards")
    if not cards_path.exists():
        return None
    text = cards_path.read_text(encoding="utf-8", errors="ignore")
    for match in re.finditer(r"^\s*(\d+)\s+\[[^\]]+\]:.*CLAK2.*$", text, re.MULTILINE):
        idx = int(match.group(1))
        stream0_path = Path(f"/proc/asound/card{idx}/stream0")
        raw_stream0 = stream0_path.read_text(encoding="utf-8", errors="ignore") if stream0_path.exists() else ""
        formats = tuple(sorted(set(re.findall(r"Format:\s*(\S+)", raw_stream0))))
        rates_set: set[int] = set()
        for line in re.findall(r"Rates:\s*([0-9,\s]+)", raw_stream0):
            for tok in re.findall(r"\d+", line):
                rates_set.add(int(tok))
        rates = tuple(sorted(rates_set))
        return AlsaCardInfo(
            card_index=idx,
            hw_device=f"hw:{idx},0",
            description=match.group(0).strip(),
            formats=formats,
            rates=rates,
            raw_stream0=raw_stream0,
        )
    return None


def read_alsa_stream0_metrics(card_index: int) -> dict[str, Any]:
    """Parses active playback and feedback metrics from /proc/asound/cardX/stream0."""
    stream0_path = Path(f"/proc/asound/card{card_index}/stream0")
    raw = stream0_path.read_text(encoding="utf-8", errors="ignore") if stream0_path.exists() else ""
    running = "Status: Running" in raw
    altset_m = re.search(r"Altset\s*=\s*(\d+)", raw)
    pkt_m = re.search(r"Packet Size\s*=\s*(\d+)", raw)
    freq_m = re.search(r"Momentary freq\s*=\s*(\d+)\s*Hz\s*\((0x[0-9a-fA-F.]+)\)", raw)
    fbfmt_m = re.search(r"Feedback Format\s*=\s*(\S+)", raw)
    return {
        "running": running,
        "altset": int(altset_m.group(1)) if altset_m else None,
        "packet_size": int(pkt_m.group(1)) if pkt_m else None,
        "momentary_freq_hz": int(freq_m.group(1)) if freq_m else None,
        "momentary_freq_hex": freq_m.group(2) if freq_m else None,
        "feedback_format": fbfmt_m.group(1) if fbfmt_m else None,
        "raw": raw,
    }


def _generate_stereo_sine_pcm(
    sample_format: str,
    rate_hz: int,
    duration_s: float,
    freq_hz: float,
    dbfs: float,
) -> bytes:
    amp = 10.0 ** (dbfs / 20.0)
    total_frames = int(rate_hz * duration_s)
    omega = 2.0 * math.pi * freq_hz / float(rate_hz)
    out = bytearray()
    if sample_format == "S32_LE":
        scale = float((1 << 31) - 1) * amp
        for i in range(total_frames):
            s = int(scale * math.sin(omega * i))
            out.extend(struct.pack("<ii", s, s))
    elif sample_format == "S24_3LE":
        scale = float((1 << 23) - 1) * amp
        for i in range(total_frames):
            s = int(scale * math.sin(omega * i))
            b = (s & 0xFFFFFF).to_bytes(3, "little")
            out.extend(b)
            out.extend(b)
    elif sample_format == "S16_LE":
        scale = float((1 << 15) - 1) * amp
        for i in range(total_frames):
            s = int(scale * math.sin(omega * i))
            out.extend(struct.pack("<hh", s, s))
    else:
        raise ValueError(f"Unsupported sample format: {sample_format}")
    return bytes(out)


def start_sine_playback_alsa(
    hw_dev: str,
    sample_format: str = "S32_LE",
    rate_hz: int = 48000,
    duration_s: float = 2.0,
    freq_hz: float = 1000.0,
    dbfs: float = -20.0,
) -> tuple[subprocess.Popen[bytes], bytes]:
    """Starts non-blocking aplay playback of a generated stereo sine tone."""
    pcm = _generate_stereo_sine_pcm(sample_format, rate_hz, duration_s, freq_hz, dbfs)
    cmd = [
        "aplay",
        "-q",
        "-D",
        hw_dev,
        "-t",
        "raw",
        "-f",
        sample_format,
        "-r",
        str(rate_hz),
        "-c",
        "2",
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return proc, pcm

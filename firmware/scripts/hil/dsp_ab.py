#!/usr/bin/env python3
"""Live glitch-free CLAK2 crossfeed/clipper/EQ A/B testing and blind ABX over LPUART1."""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import secrets
import select
import sys
import termios
import time
import tty
from pathlib import Path
from typing import Any

import serial

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

from hil_utils import DEFAULT_BAUD, detect_stlink_serial_port  # noqa: E402

PRESET_NAMES: dict[int, str] = {
    0: "Bypass",
    1: "BS2B Default (700 Hz / 4.5 dB)",
    2: "BS2B C.Moy (700 Hz / 6.0 dB)",
    3: "BS2B J.Meier (650 Hz / 9.5 dB)",
    4: "Speaker +-30 deg ITD (800 Hz 2nd-order + 260 us)",
    5: "Custom",
}

ACTIVE_PRESET_CODES = (1, 2, 3, 4)
ACTIVE_PRESET_KEYS = ("1", "2", "3", "4")

SET_ARG_TO_CMD: dict[str, str] = {
    "0": "0",
    "1": "1",
    "2": "2",
    "3": "3",
    "4": "4",
    "bypass": "0",
    "default": "1",
    "cmoy": "2",
    "jmeier": "3",
    "itd": "4",
}

CLIPPER_ARG_TO_CMD: dict[str, str] = {
    "on": "s",
    "off": "x",
}

APO_TYPE_MAP: dict[str, int] = {
    "PK": 1,
    "LS": 2,
    "LSC": 2,
    "HS": 3,
    "HSC": 3,
    "LP": 4,
    "LPQ": 4,
    "HP": 5,
    "HPQ": 5,
}

EQ_ARG_TO_CMD: dict[str, str] = {
    "on": "E1",
    "off": "E0",
    "reset": "ER",
}

ABX_TRIALS = 10


def _send_raw_wait_ack(
    ser: serial.Serial, payload: bytes, timeout_s: float = 1.0
) -> dict[str, Any] | None:
    """Sends raw command bytes after flushing RX and waits for an NDJSON dsp_ack frame."""
    ser.reset_input_buffer()
    ser.write(payload)
    ser.flush()

    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        raw = ser.readline()
        if not raw:
            continue
        text = raw.decode("utf-8", errors="ignore").strip()
        if not (text.startswith("{") and text.endswith("}")):
            continue
        try:
            data = json.loads(text)
        except json.JSONDecodeError:
            continue
        if isinstance(data, dict) and data.get("dsp_ack") == 1:
            return data
    return None


def send_cmd(ser: serial.Serial, ch: str, timeout_s: float = 1.0) -> dict[str, Any] | None:
    """Sends a single-byte DSP command and waits for its NDJSON dsp_ack frame."""
    return _send_raw_wait_ack(ser, ch.encode("ascii"), timeout_s=timeout_s)


def send_line_cmd(
    ser: serial.Serial, line: str, timeout_s: float = 1.0
) -> dict[str, Any] | None:
    """Sends a ':'-prefixed line DSP command and waits for its NDJSON dsp_ack frame."""
    return _send_raw_wait_ack(ser, f":{line}\n".encode("ascii"), timeout_s=timeout_s)


def parse_autoeq_file(path: Path) -> tuple[float, list[tuple[int, int, int, int, int]]]:
    """Parses an EqualizerAPO / AutoEQ .txt file into (preamp_db, [(idx, type, freq, q_x100, gain_x10), ...])."""
    text = path.read_text(encoding="utf-8", errors="replace")
    tenths_db = 0
    bands: list[tuple[int, int, int, int, int]] = []

    preamp_re = re.compile(r"^\s*Preamp:\s*([+-]?\d+(?:\.\d+)?)\s*dB\b", re.IGNORECASE)
    filter_re = re.compile(
        r"^\s*Filter\s+\d+:\s+(ON|OFF)\s+([A-Za-z0-9_]+)\s+Fc\s+([+-]?\d+(?:\.\d+)?)\s*Hz(.*)$",
        re.IGNORECASE,
    )
    gain_re = re.compile(r"\bGain\s+([+-]?\d+(?:\.\d+)?)\s*dB\b", re.IGNORECASE)
    q_re = re.compile(r"\bQ\s+([+-]?\d+(?:\.\d+)?)\b", re.IGNORECASE)

    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue

        m_pre = preamp_re.match(line)
        if m_pre:
            raw_pre = float(m_pre.group(1))
            tenths_db = max(-240, min(60, int(round(raw_pre * 10.0))))
            continue

        m_flt = filter_re.match(line)
        if not m_flt:
            continue

        state = m_flt.group(1).upper()
        if state != "ON":
            continue

        ftype = APO_TYPE_MAP.get(m_flt.group(2).upper())
        if ftype is None:
            continue

        if len(bands) >= 10:
            continue

        freq_hz = max(10, min(45000, int(round(float(m_flt.group(3))))))
        tail = m_flt.group(4)

        m_gain = gain_re.search(tail)
        gain_val = float(m_gain.group(1)) if m_gain else 0.0
        gain_x10 = max(-240, min(240, int(round(gain_val * 10.0))))

        m_q = q_re.search(tail)
        q_val = float(m_q.group(1)) if m_q else 0.71
        q_x100 = max(10, min(2000, int(round(q_val * 100.0))))

        idx = len(bands)
        bands.append((idx, ftype, freq_hz, q_x100, gain_x10))

    return tenths_db / 10.0, bands


def format_ack_status(ack: dict[str, Any]) -> str:
    """Formats a dsp_ack payload into a human-readable preset + clipper + EQ summary."""
    cf = ack.get("cf")
    sc = ack.get("sc")
    cf_int = int(cf) if isinstance(cf, int) else -1
    preset_label = PRESET_NAMES.get(cf_int, f"Unknown ({cf})")
    clipper_label = "ON" if sc == 1 else "OFF" if sc == 0 else f"Unknown ({sc})"
    summary = f"Crossfeed [{cf}]: {preset_label} | Soft Clipper: {clipper_label}"
    if "eq" in ack:
        eq = ack.get("eq")
        eq_label = "ON" if eq == 1 else "OFF" if eq == 0 else f"Unknown ({eq})"
        nb = ack.get("nb", 0)
        summary += f" | EQ: {eq_label} ({nb} bands)"
    return summary


def binomial_p_value(correct: int, total: int) -> float:
    """Computes exact one-tailed binomial p-value for p=0.5."""
    if total <= 0:
        return 1.0
    return sum(math.comb(total, k) for k in range(correct, total + 1)) / float(2**total)


def _raw_print(text: str = "") -> None:
    sys.stdout.write(f"{text}\r\n")
    sys.stdout.flush()


def _read_key_raw(fd: int) -> str:
    ch = os.read(fd, 1).decode("utf-8", errors="ignore")
    if ch == "\x1b":
        # Drain trailing bytes of ANSI escape sequences (e.g. arrow keys).
        while select.select([fd], [], [], 0.01)[0]:
            os.read(fd, 1)
    return ch


def _print_help_banner() -> None:
    _raw_print("Controls:")
    _raw_print("  [0]     Bypass")
    _raw_print("  [1]     BS2B Default (700 Hz / 4.5 dB)")
    _raw_print("  [2]     BS2B C.Moy   (700 Hz / 6.0 dB)")
    _raw_print("  [3]     BS2B J.Meier (650 Hz / 9.5 dB)")
    _raw_print("  [4]     Speaker +-30 deg ITD (800 Hz 2nd-order + 260 us)")
    _raw_print("  [Space] Instant A/B toggle (Bypass <-> last active preset)")
    _raw_print("  [c]     Toggle soft clipper")
    _raw_print("  [e]     Toggle EQ")
    _raw_print(f"  [b]     Blind ABX ({ABX_TRIALS} trials: Bypass vs active preset)")
    _raw_print("  [q]     Quit")
    _raw_print("")


def _run_abx_session(
    ser: serial.Serial, fd: int, current_cf: int
) -> tuple[bool, int | None]:
    """Runs a 10-trial blind ABX session.

    Returns (exit_requested, last_cf).
    """
    b_preset = str(current_cf) if current_cf in ACTIVE_PRESET_CODES else "1"
    b_name = PRESET_NAMES[int(b_preset)]
    _raw_print("")
    _raw_print(f"=== Blind ABX Session ({ABX_TRIALS} trials) ===")
    _raw_print(f"  A = Bypass | B = [{b_preset}] {b_name}")
    _raw_print("  Keys: [a]=Listen A  [b]=Listen B  [x]=Listen X  [1]=X is A  [2]=X is B  [q]=Abort")

    correct = 0
    completed = 0
    last_cf: int | None = None

    for trial in range(1, ABX_TRIALS + 1):
        x_is_b = secrets.choice((False, True))
        _raw_print(f"Trial {trial}/{ABX_TRIALS}: press a/b/x to audition, 1 (X==A) or 2 (X==B) to guess...")

        while True:
            key = _read_key_raw(fd)
            if key == "\x03":
                _raw_print("ABX aborted (Ctrl-C).")
                return True, last_cf
            if key in ("q", "Q"):
                _raw_print(f"ABX aborted after {completed}/{ABX_TRIALS} completed trials.")
                return False, last_cf
            if key in ("a", "A"):
                ack = send_cmd(ser, "0")
                if ack is None:
                    _raw_print("  [WARN] Timeout switching to A.")
                else:
                    last_cf = int(ack["cf"])
                    _raw_print("  Listening: A")
            elif key in ("b", "B"):
                ack = send_cmd(ser, b_preset)
                if ack is None:
                    _raw_print("  [WARN] Timeout switching to B.")
                else:
                    last_cf = int(ack["cf"])
                    _raw_print("  Listening: B")
            elif key in ("x", "X"):
                cmd = b_preset if x_is_b else "0"
                ack = send_cmd(ser, cmd)
                if ack is None:
                    _raw_print("  [WARN] Timeout switching to X.")
                else:
                    last_cf = int(ack["cf"])
                    _raw_print("  Listening: X")
            elif key in ("1", "2"):
                guess_is_b = key == "2"
                is_hit = guess_is_b == x_is_b
                if is_hit:
                    correct += 1
                completed += 1
                guess_label = "X == B" if guess_is_b else "X == A"
                _raw_print(f"  Trial {trial} recorded ({guess_label}).")
                break

    p_val = binomial_p_value(correct, completed)
    _raw_print("")
    _raw_print(f"=== ABX Result: {correct}/{completed} correct (one-tailed p = {p_val:.6f}) ===")
    _raw_print("")
    return False, last_cf


def _run_interactive(ser: serial.Serial) -> int:
    fd = sys.stdin.fileno()
    old_attrs = termios.tcgetattr(fd)
    try:
        tty.setraw(fd)
        _raw_print("CLAK2 Live DSP A/B & Blind ABX")
        _print_help_banner()

        ack = send_cmd(ser, "?")
        current_cf = 0
        last_active_preset = "1"
        if ack is None:
            _raw_print("[WARN] Initial status query '?' timed out.")
        else:
            current_cf = int(ack.get("cf", 0))
            if current_cf in ACTIVE_PRESET_CODES:
                last_active_preset = str(current_cf)
            _raw_print(f"Initial -> {format_ack_status(ack)}")

        while True:
            key = _read_key_raw(fd)
            if key in ("q", "Q", "\x03"):
                _raw_print("Exiting.")
                return 0

            if key in ("0", *ACTIVE_PRESET_KEYS):
                cmd = key
                if key in ACTIVE_PRESET_KEYS:
                    last_active_preset = key
            elif key == " ":
                cmd = last_active_preset if current_cf == 0 else "0"
            elif key in ("c", "C"):
                cmd = "c"
            elif key in ("e", "E"):
                cmd = "e"
            elif key in ("b", "B"):
                exit_req, _ = _run_abx_session(ser, fd, current_cf)
                if exit_req:
                    return 0
                status_ack = send_cmd(ser, "?")
                if status_ack is not None:
                    current_cf = int(status_ack.get("cf", current_cf))
                    if current_cf in ACTIVE_PRESET_CODES:
                        last_active_preset = str(current_cf)
                    _raw_print(f"Current -> {format_ack_status(status_ack)}")
                continue
            else:
                continue

            ack = send_cmd(ser, cmd)
            if ack is None:
                _raw_print(f"[TIMEOUT] No dsp_ack for command {cmd!r}")
                continue

            current_cf = int(ack.get("cf", current_cf))
            if current_cf in ACTIVE_PRESET_CODES:
                last_active_preset = str(current_cf)
            _raw_print(format_ack_status(ack))
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old_attrs)


def _run_oneshot(ser: serial.Serial, args: argparse.Namespace) -> int:
    last_ack: dict[str, Any] | None = None

    def _exec_byte(ch: str) -> bool:
        nonlocal last_ack
        ack = send_cmd(ser, ch)
        if ack is None:
            print(f"Error: timed out waiting for dsp_ack to command {ch!r}", file=sys.stderr)
            return False
        last_ack = ack
        return True

    def _exec_line(line: str) -> bool:
        nonlocal last_ack
        ack = send_line_cmd(ser, line)
        if ack is None:
            print(f"Error: timed out waiting for dsp_ack to line :{line}", file=sys.stderr)
            return False
        last_ack = ack
        return True

    if args.set is not None and not _exec_byte(SET_ARG_TO_CMD[args.set]):
        return 1
    if args.clipper is not None and not _exec_byte(CLIPPER_ARG_TO_CMD[args.clipper]):
        return 1
    if args.load_eq is not None:
        preamp_db, bands = parse_autoeq_file(Path(args.load_eq))
        tenths_db = int(round(preamp_db * 10.0))
        if not _exec_line("ER"):
            return 1
        if not _exec_line(f"EP{tenths_db}"):
            return 1
        for idx, ftype, freq, q_x100, gain_x10 in bands:
            if not _exec_line(f"EB{idx},{ftype},{freq},{q_x100},{gain_x10}"):
                return 1
        if not _exec_line("E1"):
            return 1
        print(f"Loaded EQ: preamp {preamp_db:+.1f} dB, {len(bands)} bands")
    if args.eq is not None and not _exec_line(EQ_ARG_TO_CMD[args.eq]):
        return 1
    if args.status and not _exec_byte("?"):
        return 1

    if last_ack is not None:
        print(format_ack_status(last_ack))
    return 0


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Live glitch-free CLAK2 crossfeed/clipper/EQ A/B testing and blind ABX over LPUART1 VCP."
    )
    parser.add_argument(
        "--port",
        default=None,
        help="ST-LINK VCP serial port (auto-detected via hil_utils if omitted)",
    )
    parser.add_argument(
        "--baud",
        type=int,
        default=DEFAULT_BAUD,
        help=f"Serial baud rate (default: {DEFAULT_BAUD})",
    )
    parser.add_argument(
        "--set",
        choices=["0", "1", "2", "3", "4", "bypass", "default", "cmoy", "jmeier", "itd"],
        default=None,
        help="One-shot crossfeed preset command and exit",
    )
    parser.add_argument(
        "--clipper",
        choices=["on", "off"],
        default=None,
        help="One-shot soft clipper command and exit",
    )
    parser.add_argument(
        "--eq",
        choices=["on", "off", "reset"],
        default=None,
        help="One-shot parametric EQ command (on/off/reset) and exit",
    )
    parser.add_argument(
        "--load-eq",
        default=None,
        help="Load an EqualizerAPO / AutoEQ .txt profile onto the device and enable EQ",
    )
    parser.add_argument(
        "--status",
        action="store_true",
        help="Query current DSP preset, clipper, and EQ status and exit",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.load_eq is not None:
        eq_path = Path(args.load_eq)
        if not eq_path.is_file():
            print(f"Error: AutoEQ file not found: {eq_path}", file=sys.stderr)
            return 1
    port = args.port or detect_stlink_serial_port()
    is_oneshot = (
        args.set is not None
        or args.clipper is not None
        or args.eq is not None
        or args.load_eq is not None
        or args.status
    )

    with serial.Serial(port, args.baud, timeout=0.05) as ser:
        time.sleep(0.05)
        if is_oneshot:
            return _run_oneshot(ser, args)
        return _run_interactive(ser)


if __name__ == "__main__":
    raise SystemExit(main())

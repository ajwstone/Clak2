#!/usr/bin/env python3
"""Live glitch-free CLAK2 crossfeed/clipper A/B testing and blind ABX over LPUART1."""

from __future__ import annotations

import argparse
import json
import math
import os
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

ABX_TRIALS = 10


def send_cmd(ser: serial.Serial, ch: str, timeout_s: float = 1.0) -> dict[str, Any] | None:
    """Send a single-byte DSP command and wait for its NDJSON dsp_ack frame."""
    ser.reset_input_buffer()
    ser.write(ch.encode("ascii"))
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


def format_ack_status(ack: dict[str, Any]) -> str:
    """Format a dsp_ack payload into a human-readable preset + clipper summary."""
    cf = ack.get("cf")
    sc = ack.get("sc")
    cf_int = int(cf) if isinstance(cf, int) else -1
    preset_label = PRESET_NAMES.get(cf_int, f"Unknown ({cf})")
    clipper_label = "ON" if sc == 1 else "OFF" if sc == 0 else f"Unknown ({sc})"
    return f"Crossfeed [{cf}]: {preset_label} | Soft Clipper: {clipper_label}"


def binomial_p_value(correct: int, total: int) -> float:
    """Compute exact one-tailed binomial p-value for p=0.5."""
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
    _raw_print(f"  [b]     Blind ABX ({ABX_TRIALS} trials: Bypass vs active preset)")
    _raw_print("  [q]     Quit")
    _raw_print("")


def _run_abx_session(
    ser: serial.Serial, fd: int, current_cf: int
) -> tuple[bool, int | None]:
    """Run a 10-trial blind ABX session.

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
    cmds: list[str] = []
    if args.set is not None:
        cmds.append(SET_ARG_TO_CMD[args.set])
    if args.clipper is not None:
        cmds.append(CLIPPER_ARG_TO_CMD[args.clipper])
    if args.status:
        cmds.append("?")

    last_ack: dict[str, Any] | None = None
    for cmd in cmds:
        ack = send_cmd(ser, cmd)
        if ack is None:
            print(f"Error: timed out waiting for dsp_ack to command {cmd!r}", file=sys.stderr)
            return 1
        last_ack = ack

    if last_ack is not None:
        print(format_ack_status(last_ack))
    return 0


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Live glitch-free CLAK2 crossfeed/clipper A/B testing and blind ABX over LPUART1 VCP."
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
        "--status",
        action="store_true",
        help="Query current DSP preset and clipper status and exit",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    port = args.port or detect_stlink_serial_port()
    is_oneshot = args.set is not None or args.clipper is not None or args.status

    with serial.Serial(port, args.baud, timeout=0.05) as ser:
        time.sleep(0.05)
        if is_oneshot:
            return _run_oneshot(ser, args)
        return _run_interactive(ser)


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Repeatable CLAK2 HIL runner: delegates to pytest if available, else runs directly."""

from __future__ import annotations

import argparse
import importlib.util
import subprocess
import sys
import time
from pathlib import Path

HIL_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(HIL_DIR))

from hil_checks import (  # noqa: E402
    check_core_mpu_clocks_and_fault_clean,
    check_iwdg1_stability_soak,
    check_lpuart1_telemetry_boot_and_rails_ready,
    check_swd_connectivity,
    check_uac1_stream,
    check_usb_uac1_enumeration_and_alsa_formats,
)
from hil_utils import (  # noqa: E402
    DEFAULT_BAUD,
    detect_stlink_serial_port,
    flush_serial_input,
    openocd_flash_elf,
)


def main() -> int:
    parser = argparse.ArgumentParser(description="CLAK2 Hardware-in-the-Loop runner")
    parser.add_argument("--port", default=None, help="LPUART1 serial device")
    parser.add_argument("--baud", type=int, default=DEFAULT_BAUD)
    parser.add_argument("--elf", default=str(HIL_DIR.parents[1] / "build_debug" / "fw.elf"))
    parser.add_argument("--skip-flash", action="store_true")
    parser.add_argument("--skip-audio", action="store_true")
    args = parser.parse_args()

    if importlib.util.find_spec("pytest") is not None:
        cmd = [sys.executable, "-m", "pytest", "-v", str(HIL_DIR), "--elf", args.elf, "--baud", str(args.baud)]
        if args.port:
            cmd.extend(["--port", args.port])
        if args.skip_flash:
            cmd.append("--skip-flash")
        if args.skip_audio:
            cmd.append("--skip-audio")
        return subprocess.call(cmd)

    print("[INFO] pytest is not installed in this Python; running built-in standalone HIL suite.")
    print("[INFO] To run with pytest: pip install -r firmware/scripts/hil/requirements.txt\n")

    port = args.port or detect_stlink_serial_port()
    if not args.skip_flash:
        print(f"Flashing {args.elf} ...")
        openocd_flash_elf(args.elf)
        time.sleep(2.0)
        flush_serial_input(port, baud=args.baud)

    failures = 0

    def run_check(name: str, fn) -> None:
        nonlocal failures
        try:
            detail = fn()
            print(f"[PASS] {name}" + (f" — {detail}" if detail else ""))
        except Exception as exc:
            failures += 1
            print(f"[FAIL] {name} — {exc}")

    def run_stream(fmt: str, rate_hz: int, alt: int, max_pkt: int, fifo_min: int, fifo_max: int, isr_lim: int):
        if args.skip_audio:
            return "SKIPPED (--skip-audio)"
        return check_uac1_stream(port, args.baud, fmt, rate_hz, alt, max_pkt, fifo_min, fifo_max, isr_lim)

    checks = [
        ("test_swd_connectivity", check_swd_connectivity),
        ("test_core_mpu_clocks_and_fault_clean", check_core_mpu_clocks_and_fault_clean),
        ("test_lpuart1_telemetry_boot_and_rails_ready", lambda: check_lpuart1_telemetry_boot_and_rails_ready(port, args.baud)),
        ("test_usb_uac1_enumeration_and_alsa_formats", check_usb_uac1_enumeration_and_alsa_formats),
        ("test_uac1_alt1_24bit_96k_streaming_and_rt_headroom", lambda: run_stream("S24_3LE", 96000, 1, 582, 96, 388, 100000)),
        ("test_uac1_alt1_24bit_48k_streaming", lambda: run_stream("S24_3LE", 48000, 1, 582, 48, 388, 200000)),
        ("test_uac1_alt2_16bit_48k_streaming", lambda: run_stream("S16_LE", 48000, 2, 196, 48, 582, 200000)),
        ("test_iwdg1_stability_soak", lambda: check_iwdg1_stability_soak(port, args.baud)),
    ]
    for name, fn in checks:
        run_check(name, fn)

    print(f"\nSummary: {len(checks) - failures}/{len(checks)} HIL checks passed.")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())

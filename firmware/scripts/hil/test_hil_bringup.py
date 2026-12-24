"""Pytest HIL verification suite for CLAK2 (STM32H7B0VBT6)."""

from __future__ import annotations

import pytest

from hil_checks import (
    check_core_mpu_clocks_and_fault_clean,
    check_iwdg1_stability_soak,
    check_lpuart1_telemetry_boot_and_rails_ready,
    check_swd_connectivity,
    check_uac1_stream,
    check_usb_uac1_enumeration_and_alsa_formats,
)


def test_swd_connectivity() -> None:
    check_swd_connectivity()


def test_core_mpu_clocks_and_fault_clean() -> None:
    check_core_mpu_clocks_and_fault_clean()


def test_lpuart1_telemetry_boot_and_rails_ready(serial_port: str, baud_rate: int) -> None:
    check_lpuart1_telemetry_boot_and_rails_ready(serial_port, baud_rate)


def test_usb_uac1_enumeration_and_alsa_formats() -> None:
    check_usb_uac1_enumeration_and_alsa_formats()


def test_uac1_alt1_24bit_96k_streaming_and_rt_headroom(
    serial_port: str, baud_rate: int, skip_audio: bool
) -> None:
    if skip_audio:
        pytest.skip("--skip-audio requested")
    check_uac1_stream(serial_port, baud_rate, "S24_3LE", 96000, 1, 582, 96, 388, 100000)


def test_uac1_alt1_24bit_48k_streaming(
    serial_port: str, baud_rate: int, skip_audio: bool
) -> None:
    if skip_audio:
        pytest.skip("--skip-audio requested")
    check_uac1_stream(serial_port, baud_rate, "S24_3LE", 48000, 1, 582, 48, 388, 200000)


def test_uac1_alt2_16bit_48k_streaming(
    serial_port: str, baud_rate: int, skip_audio: bool
) -> None:
    if skip_audio:
        pytest.skip("--skip-audio requested")
    check_uac1_stream(serial_port, baud_rate, "S16_LE", 48000, 2, 196, 48, 582, 200000)


def test_iwdg1_stability_soak(serial_port: str, baud_rate: int) -> None:
    check_iwdg1_stability_soak(serial_port, baud_rate)

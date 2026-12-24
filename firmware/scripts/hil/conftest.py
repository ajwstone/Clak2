"""Pytest configuration and shared fixtures for CLAK2 HIL tests."""

from __future__ import annotations

import time
from pathlib import Path

import pytest

from hil_utils import (
    DEFAULT_BAUD,
    detect_stlink_serial_port,
    flush_serial_input,
    openocd_flash_elf,
)


def pytest_addoption(parser: pytest.Parser) -> None:
    parser.addoption("--port", action="store", default=None, help="LPUART1 serial device path.")
    parser.addoption("--baud", action="store", type=int, default=DEFAULT_BAUD, help="LPUART1 baud rate.")
    parser.addoption(
        "--elf",
        action="store",
        default=str(Path(__file__).resolve().parents[2] / "build_debug" / "fw.elf"),
        help="Path to firmware ELF to flash.",
    )
    parser.addoption("--skip-flash", action="store_true", help="Do not flash target before running tests.")
    parser.addoption("--skip-audio", action="store_true", help="Skip ALSA audio streaming tests.")


@pytest.fixture(scope="session")
def serial_port(request: pytest.FixtureRequest) -> str:
    port = request.config.getoption("--port")
    return str(port) if port else detect_stlink_serial_port()


@pytest.fixture(scope="session")
def baud_rate(request: pytest.FixtureRequest) -> int:
    return int(request.config.getoption("--baud"))


@pytest.fixture(scope="session")
def elf_path(request: pytest.FixtureRequest) -> Path:
    return Path(str(request.config.getoption("--elf"))).resolve()


@pytest.fixture(scope="session")
def skip_audio(request: pytest.FixtureRequest) -> bool:
    return bool(request.config.getoption("--skip-audio"))


@pytest.fixture(scope="session", autouse=True)
def flashed_board(
    request: pytest.FixtureRequest,
    elf_path: Path,
    serial_port: str,
    baud_rate: int,
) -> None:
    if request.config.getoption("--skip-flash"):
        return
    openocd_flash_elf(elf_path)
    time.sleep(2.0)
    flush_serial_input(serial_port, baud=baud_rate)

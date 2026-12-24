#!/usr/bin/env python3
"""Pure-Python (stdlib-only) Linux usbdevfs verification script for CLAK2 WebUSB.

Exercises Interface 2 (Vendor Bulk, EP 0x02 OUT / 0x82 IN) and EP0 MS OS 2.0
vendor control descriptor on CLAK2 (0xCAFE:0x4010) without pyusb.
"""

from __future__ import annotations

import ctypes
import errno
import fcntl
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

USB_VID = "cafe"
USB_PID = "4010"

ITF_VENDOR_WEBUSB = 2
EP_OUT_VENDOR = 0x02
EP_IN_VENDOR = 0x82

VENDOR_REQ_MS_OS_20 = 0x02
MS_OS_20_DESC_LEN = 0x00B2  # 178 bytes

WEBUSB_MAGIC = b"C2"
WEBUSB_PROTO_VER = 1
WEBUSB_HEADER_BYTES = 8
WEBUSB_CRC_BYTES = 4
WEBUSB_MAX_PAYLOAD = 192

OP_GET_INFO = 0x01
OP_GET_DSP_CONFIG = 0x02
OP_SET_DSP_CONFIG = 0x03
OP_SET_EQ_BAND = 0x04
OP_SET_GLOBAL = 0x05
OP_RESET_DSP = 0x06
OP_NVM_SAVE = 0x10
OP_UNKNOWN_TEST = 0x7F

STATUS_OK = 0x00
STATUS_BAD_LEN = 0x01
STATUS_BAD_ARG = 0x02
STATUS_UNKNOWN_OP = 0x03
STATUS_NO_CHANGE = 0x04
STATUS_RATE_LIMITED = 0x05
STATUS_FLASH_ERROR = 0x06
STATUS_NOT_SUPPORTED = 0xFE

FLAG_HAS_NVM = 0x0001

INFO_PAYLOAD_BYTES = 44
DSP_CONFIG_BYTES = 88
EQ_BAND_BYTES = 8
GLOBAL_BYTES = 6
NVM_SAVE_RSP_BYTES = 9

EXPECTED_FW_VERSION = (2, 1, 0)
EXPECTED_MAX_BANDS = 10

UDEV_INSTALL_CMD = (
    "sudo cp firmware/web/99-clak2-webusb.rules /etc/udev/rules.d/ && "
    "sudo udevadm control --reload-rules && sudo udevadm trigger"
)

# Linux <asm-generic/ioctl.h> encoding
_IOC_NONE = 0
_IOC_WRITE = 1
_IOC_READ = 2


def _ioc(direction: int, req_type: str, nr: int, size: int) -> int:
    return (direction << 30) | (size << 16) | (ord(req_type) << 8) | nr


class UsbDevfsCtrlTransfer(ctypes.Structure):
    """Mirrors struct usbdevfs_ctrltransfer in <linux/usbdevice_fs.h>."""

    _fields_ = [
        ("bRequestType", ctypes.c_uint8),
        ("bRequest", ctypes.c_uint8),
        ("wValue", ctypes.c_uint16),
        ("wIndex", ctypes.c_uint16),
        ("wLength", ctypes.c_uint16),
        ("timeout", ctypes.c_uint32),
        ("data", ctypes.c_void_p),
    ]


class UsbDevfsBulkTransfer(ctypes.Structure):
    """Mirrors struct usbdevfs_bulktransfer in <linux/usbdevice_fs.h>."""

    _fields_ = [
        ("ep", ctypes.c_uint),
        ("len", ctypes.c_uint),
        ("timeout", ctypes.c_uint),
        ("data", ctypes.c_void_p),
    ]


USBDEVFS_CONTROL = _ioc(_IOC_READ | _IOC_WRITE, "U", 0, ctypes.sizeof(UsbDevfsCtrlTransfer))
USBDEVFS_BULK = _ioc(_IOC_READ | _IOC_WRITE, "U", 2, ctypes.sizeof(UsbDevfsBulkTransfer))
USBDEVFS_CLAIMINTERFACE = _ioc(_IOC_READ, "U", 15, ctypes.sizeof(ctypes.c_uint))
USBDEVFS_RELEASEINTERFACE = _ioc(_IOC_READ, "U", 16, ctypes.sizeof(ctypes.c_uint))


def find_clak2_usbdevfs_path() -> tuple[Path, str]:
    """Finds CLAK2 (cafe:4010) via sysfs and returns (/dev/bus/usb/BBB/DDD, info)."""
    sysfs_root = Path("/sys/bus/usb/devices")
    if not sysfs_root.exists():
        raise FileNotFoundError("/sys/bus/usb/devices not available")

    for dev_dir in sorted(sysfs_root.iterdir()):
        vid_file = dev_dir / "idVendor"
        pid_file = dev_dir / "idProduct"
        if not (vid_file.exists() and pid_file.exists()):
            continue
        vid = vid_file.read_text(encoding="utf-8").strip().lower()
        pid = pid_file.read_text(encoding="utf-8").strip().lower()
        if vid == USB_VID and pid == USB_PID:
            busnum = int((dev_dir / "busnum").read_text(encoding="utf-8").strip())
            devnum = int((dev_dir / "devnum").read_text(encoding="utf-8").strip())
            serial_path = dev_dir / "serial"
            serial_str = serial_path.read_text(encoding="utf-8").strip() if serial_path.exists() else ""
            dev_node = Path(f"/dev/bus/usb/{busnum:03d}/{devnum:03d}")
            desc = f"{dev_dir.name} ({dev_node}, serial={serial_str or 'n/a'})"
            return dev_node, desc

    raise FileNotFoundError(f"USB device {USB_VID}:{USB_PID} not found in /sys/bus/usb/devices")


class UsbDevfsDevice:
    """Thin stdlib-only wrapper around Linux usbdevfs ioctls."""

    def __init__(self, dev_node: Path) -> None:
        self.dev_node = dev_node
        self.fd = os.open(str(dev_node), os.O_RDWR)
        self.claimed_interfaces: set[int] = set()
        self._seq = 0

    def close(self) -> None:
        for itf in sorted(self.claimed_interfaces, reverse=True):
            try:
                self.release_interface(itf)
            except OSError:
                pass
        if self.fd >= 0:
            os.close(self.fd)
            self.fd = -1

    def reopen(self, dev_node: Path) -> None:
        self.close()
        self.dev_node = dev_node
        self.fd = os.open(str(dev_node), os.O_RDWR)
        self.claimed_interfaces.clear()
        self._seq = 0

    def claim_interface(self, interface: int) -> None:
        arg = ctypes.c_uint(interface)
        fcntl.ioctl(self.fd, USBDEVFS_CLAIMINTERFACE, arg)
        self.claimed_interfaces.add(interface)

    def release_interface(self, interface: int) -> None:
        arg = ctypes.c_uint(interface)
        fcntl.ioctl(self.fd, USBDEVFS_RELEASEINTERFACE, arg)
        self.claimed_interfaces.discard(interface)

    def control_in(
        self,
        bm_request_type: int,
        b_request: int,
        w_value: int,
        w_index: int,
        w_length: int,
        timeout_ms: int = 1000,
    ) -> bytes:
        buf = (ctypes.c_uint8 * w_length)()
        xfer = UsbDevfsCtrlTransfer(
            bRequestType=bm_request_type,
            bRequest=b_request,
            wValue=w_value,
            wIndex=w_index,
            wLength=w_length,
            timeout=timeout_ms,
            data=ctypes.addressof(buf),
        )
        nbytes = fcntl.ioctl(self.fd, USBDEVFS_CONTROL, xfer)
        return bytes(buf[:nbytes])

    def bulk_out(self, ep: int, data: bytes, timeout_ms: int = 1000) -> int:
        buf = ctypes.create_string_buffer(data, len(data))
        xfer = UsbDevfsBulkTransfer(
            ep=ep,
            len=len(data),
            timeout=timeout_ms,
            data=ctypes.addressof(buf),
        )
        return int(fcntl.ioctl(self.fd, USBDEVFS_BULK, xfer))

    def bulk_in(self, ep: int, max_len: int = 256, timeout_ms: int = 1000) -> bytes:
        buf = (ctypes.c_uint8 * max_len)()
        xfer = UsbDevfsBulkTransfer(
            ep=ep,
            len=max_len,
            timeout=timeout_ms,
            data=ctypes.addressof(buf),
        )
        nbytes = fcntl.ioctl(self.fd, USBDEVFS_BULK, xfer)
        return bytes(buf[:nbytes])

    def next_seq(self) -> int:
        self._seq = (self._seq + 1) & 0xFFFF
        return self._seq

    def send_frame(self, opcode: int, payload: bytes = b"", seq: int | None = None, timeout_ms: int = 1000) -> int:
        if seq is None:
            seq = self.next_seq()
        frame = build_frame(opcode, seq, payload)
        written = self.bulk_out(EP_OUT_VENDOR, frame, timeout_ms=timeout_ms)
        if written != len(frame):
            raise IOError(f"Short bulk OUT write: {written} != {len(frame)}")
        return seq

    def recv_frame(self, timeout_ms: int = 1000) -> tuple[int, int, bytes]:
        deadline = time.monotonic() + (timeout_ms / 1000.0)
        rx = bytearray()
        while True:
            rem_ms = max(1, int((deadline - time.monotonic()) * 1000))
            chunk = self.bulk_in(EP_IN_VENDOR, max_len=256, timeout_ms=rem_ms)
            rx.extend(chunk)
            if len(rx) >= WEBUSB_HEADER_BYTES:
                if rx[:2] != WEBUSB_MAGIC:
                    raise ValueError(f"Bad response magic: {bytes(rx[:2])!r}")
                payload_len = struct.unpack_from("<H", rx, 6)[0]
                if payload_len > WEBUSB_MAX_PAYLOAD:
                    raise ValueError(f"Response payload too large: {payload_len}")
                total_len = WEBUSB_HEADER_BYTES + payload_len + WEBUSB_CRC_BYTES
                if len(rx) >= total_len:
                    return parse_frame(bytes(rx[:total_len]))
            if time.monotonic() >= deadline:
                raise TimeoutError(f"Timed out waiting for complete WebUSB frame (got {len(rx)} B)")

    def xfer_frame(self, opcode: int, payload: bytes = b"", timeout_ms: int = 1000) -> bytes:
        sent_seq = self.send_frame(opcode, payload, timeout_ms=timeout_ms)
        rsp_op, rsp_seq, rsp_payload = self.recv_frame(timeout_ms=timeout_ms)
        if rsp_op != opcode:
            raise AssertionError(f"Opcode mismatch: expected 0x{opcode:02X}, got 0x{rsp_op:02X}")
        if rsp_seq != sent_seq:
            raise AssertionError(f"Seq mismatch: expected {sent_seq}, got {rsp_seq}")
        return rsp_payload


def build_frame(opcode: int, seq: int, payload: bytes = b"") -> bytes:
    if len(payload) > WEBUSB_MAX_PAYLOAD:
        raise ValueError(f"Payload exceeds {WEBUSB_MAX_PAYLOAD} B: {len(payload)}")
    body = struct.pack("<2sBBHH", WEBUSB_MAGIC, WEBUSB_PROTO_VER, opcode, seq & 0xFFFF, len(payload)) + payload
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return body + struct.pack("<I", crc)


def parse_frame(raw: bytes) -> tuple[int, int, bytes]:
    if len(raw) < WEBUSB_HEADER_BYTES + WEBUSB_CRC_BYTES:
        raise ValueError(f"Frame too short: {len(raw)} B")
    magic, ver, opcode, seq, payload_len = struct.unpack_from("<2sBBHH", raw, 0)
    if magic != WEBUSB_MAGIC:
        raise ValueError(f"Invalid magic: {magic!r}")
    if ver != WEBUSB_PROTO_VER:
        raise ValueError(f"Invalid proto_ver: {ver}")
    expected_len = WEBUSB_HEADER_BYTES + payload_len + WEBUSB_CRC_BYTES
    if len(raw) != expected_len:
        raise ValueError(f"Length mismatch: got {len(raw)}, expected {expected_len}")
    expected_crc = zlib.crc32(raw[:-WEBUSB_CRC_BYTES]) & 0xFFFFFFFF
    actual_crc = struct.unpack_from("<I", raw, len(raw) - WEBUSB_CRC_BYTES)[0]
    if expected_crc != actual_crc:
        raise ValueError(f"CRC32 mismatch: expected 0x{expected_crc:08X}, got 0x{actual_crc:08X}")
    return opcode, seq, raw[WEBUSB_HEADER_BYTES : WEBUSB_HEADER_BYTES + payload_len]


def decode_info(payload: bytes) -> dict[str, int]:
    if len(payload) != INFO_PAYLOAD_BYTES:
        raise AssertionError(f"GET_INFO payload len {len(payload)} != {INFO_PAYLOAD_BYTES}")
    fields = struct.unpack("<BBHBBBBIBBBBIIIIIII", payload)
    return {
        "proto_ver": fields[0],
        "max_bands": fields[1],
        "flags": fields[2],
        "fw_major": fields[3],
        "fw_minor": fields[4],
        "fw_patch": fields[5],
        "sample_rate_hz": fields[7],
        "streaming": fields[8],
        "vol_reg": fields[9],
        "power_state": fields[10],
        "dma_cyc": fields[12],
        "isr_cyc": fields[13],
        "usb_cyc": fields[14],
        "stk_used": fields[15],
        "underruns": fields[16],
        "nvm_writes": fields[17],
        "nvm_erases": fields[18],
    }


def encode_eq_band_cfg(band_type: int, freq_hz: int, q_x100: int, gain_x10: int) -> bytes:
    """Encodes an 8-byte band slot as embedded inside 88-byte DspConfig."""
    return struct.pack("<BBHHh", band_type & 0xFF, 0, freq_hz & 0xFFFF, q_x100 & 0xFFFF, gain_x10)


def encode_set_eq_band_req(band_idx: int, band_type: int, freq_hz: int, q_x100: int, gain_x10: int) -> bytes:
    """Encodes an 8-byte SET_EQ_BAND (0x04) request payload (band_idx at [0], type at [1])."""
    return struct.pack("<BBHHh", band_idx & 0xFF, band_type & 0xFF, freq_hz & 0xFFFF, q_x100 & 0xFFFF, gain_x10)


def decode_eq_band_cfg(raw: bytes) -> tuple[int, int, int, int]:
    """Decodes an 8-byte band slot from DspConfig -> (type, freq_hz, q_x100, gain_x10)."""
    btype, _res, freq_hz, q_x100, gain_x10 = struct.unpack("<BBHHh", raw)
    return btype, freq_hz, q_x100, gain_x10


def encode_dsp_config(
    crossfeed: int,
    soft_clipper: int,
    eq_enabled: int,
    preamp_x10: int,
    bands: list[tuple[int, int, int, int]],
) -> bytes:
    if len(bands) != EXPECTED_MAX_BANDS:
        raise ValueError(f"Expected {EXPECTED_MAX_BANDS} bands, got {len(bands)}")
    header = struct.pack("<BBBBhH", crossfeed & 0xFF, soft_clipper & 0xFF, eq_enabled & 0xFF, EXPECTED_MAX_BANDS, preamp_x10, 0)
    return header + b"".join(encode_eq_band_cfg(*b) for b in bands)


def test_1_ms_os_20(dev: UsbDevfsDevice) -> None:
    desc = dev.control_in(
        bm_request_type=0xC0,
        b_request=VENDOR_REQ_MS_OS_20,
        w_value=0,
        w_index=7,
        w_length=MS_OS_20_DESC_LEN,
    )
    assert len(desc) == MS_OS_20_DESC_LEN, f"len={len(desc)}, expected {MS_OS_20_DESC_LEN}"
    hdr_len, desc_type, _win_ver, total_len = struct.unpack_from("<HHIH", desc, 0)
    assert hdr_len == 0x000A, f"hdr_len=0x{hdr_len:04X}, expected 0x000A"
    assert desc_type == 0x0000, f"desc_type=0x{desc_type:04X}, expected 0x0000"
    assert total_len == MS_OS_20_DESC_LEN, f"total_len=0x{total_len:04X}, expected 0x{MS_OS_20_DESC_LEN:04X}"
    assert b"WINUSB" in desc, "MS OS 2.0 descriptor does not contain 'WINUSB'"
    print(f"[PASS] Test 1: MS OS 2.0 descriptor ({len(desc)} B, hdr=0x{hdr_len:04X}, total=0x{total_len:04X}, WINUSB present)")


def test_2_get_info(dev: UsbDevfsDevice) -> dict[str, int]:
    payload = dev.xfer_frame(OP_GET_INFO)
    info = decode_info(payload)
    assert info["proto_ver"] == WEBUSB_PROTO_VER, f"proto_ver={info['proto_ver']}"
    assert info["max_bands"] == EXPECTED_MAX_BANDS, f"max_bands={info['max_bands']}"
    fw = (info["fw_major"], info["fw_minor"], info["fw_patch"])
    assert fw == EXPECTED_FW_VERSION, f"fw_ver={fw}, expected {EXPECTED_FW_VERSION}"
    assert (info["flags"] & FLAG_HAS_NVM) != 0, (
        f"Expected FLAG_HAS_NVM (0x{FLAG_HAS_NVM:04X}) in flags=0x{info['flags']:04X}"
    )
    print(
        "[PASS] Test 2: GET_INFO "
        f"fw={fw[0]}.{fw[1]}.{fw[2]} proto={info['proto_ver']} bands={info['max_bands']} "
        f"flags=0x{info['flags']:04X} | "
        f"sample_rate_hz={info['sample_rate_hz']} streaming={info['streaming']} vol_reg=0x{info['vol_reg']:02X} "
        f"dma_cyc={info['dma_cyc']} isr_cyc={info['isr_cyc']} usb_cyc={info['usb_cyc']} "
        f"stk_used={info['stk_used']} underruns={info['underruns']} "
        f"nvm_writes={info['nvm_writes']} nvm_erases={info['nvm_erases']}"
    )
    return info


def test_3_dsp_protocol(dev: UsbDevfsDevice, orig_cfg: bytes) -> None:
    assert len(orig_cfg) == DSP_CONFIG_BYTES, f"orig_cfg len={len(orig_cfg)}"

    # SET_GLOBAL (0x05)
    g_req = struct.pack("<BBBBh", 2, 1, 1, 0, -35)
    g_rsp = dev.xfer_frame(OP_SET_GLOBAL, g_req)
    assert len(g_rsp) == 1 + GLOBAL_BYTES, f"SET_GLOBAL rsp len={len(g_rsp)}"
    assert g_rsp[0] == STATUS_OK, f"SET_GLOBAL status=0x{g_rsp[0]:02X}"
    assert g_rsp[1:] == g_req, f"SET_GLOBAL echo mismatch: {g_rsp[1:].hex()} != {g_req.hex()}"

    # SET_EQ_BAND (0x04): valid band + clamping + out-of-range band index
    band_req = encode_set_eq_band_req(band_idx=3, band_type=1, freq_hz=1250, q_x100=141, gain_x10=45)
    band_rsp = dev.xfer_frame(OP_SET_EQ_BAND, band_req)
    assert len(band_rsp) == 1 + EQ_BAND_BYTES, f"SET_EQ_BAND rsp len={len(band_rsp)}"
    assert band_rsp[0] == STATUS_OK, f"SET_EQ_BAND status=0x{band_rsp[0]:02X}"
    assert band_rsp[1:] == band_req, f"SET_EQ_BAND echo mismatch: {band_rsp[1:].hex()} != {band_req.hex()}"

    bad_idx_rsp = dev.xfer_frame(OP_SET_EQ_BAND, encode_set_eq_band_req(10, 1, 1000, 100, 0))
    assert bad_idx_rsp == bytes([STATUS_BAD_ARG]), f"Expected BAD_ARG (0x02), got {bad_idx_rsp.hex()}"

    # SET_DSP_CONFIG (0x03) round-trip + clamping verification
    unclamped_bands = [
        (1, 1000, 141, 45),        # exact
        (99, 5, 5000, 500),        # clamps to (5, 10, 2000, 240)
        (2, 30000, 1, -500),       # clamps to (2, 22000, 10, -240)
    ] + [(0, 1000, 100, 0)] * (EXPECTED_MAX_BANDS - 3)

    expected_bands = [
        (1, 1000, 141, 45),
        (5, 10, 2000, 240),
        (2, 22000, 10, -240),
    ] + [(0, 1000, 100, 0)] * (EXPECTED_MAX_BANDS - 3)

    raw_cfg_req = encode_dsp_config(crossfeed=9, soft_clipper=1, eq_enabled=1, preamp_x10=150, bands=unclamped_bands)
    expected_cfg = encode_dsp_config(crossfeed=4, soft_clipper=1, eq_enabled=1, preamp_x10=60, bands=expected_bands)

    set_cfg_rsp = dev.xfer_frame(OP_SET_DSP_CONFIG, raw_cfg_req)
    assert len(set_cfg_rsp) == 1 + DSP_CONFIG_BYTES, f"SET_DSP_CONFIG rsp len={len(set_cfg_rsp)}"
    assert set_cfg_rsp[0] == STATUS_OK, f"SET_DSP_CONFIG status=0x{set_cfg_rsp[0]:02X}"
    assert set_cfg_rsp[1:] == expected_cfg, "SET_DSP_CONFIG clamping mismatch"

    got_cfg = dev.xfer_frame(OP_GET_DSP_CONFIG)
    assert got_cfg == expected_cfg, "GET_DSP_CONFIG round-trip after SET_DSP_CONFIG mismatch"

    # RESET_DSP (0x06)
    reset_rsp = dev.xfer_frame(OP_RESET_DSP)
    assert len(reset_rsp) == 1 + DSP_CONFIG_BYTES, f"RESET_DSP rsp len={len(reset_rsp)}"
    assert reset_rsp[0] == STATUS_OK, f"RESET_DSP status=0x{reset_rsp[0]:02X}"
    cf, sc, eq_en, max_b, preamp_x10, _res = struct.unpack_from("<BBBBhH", reset_rsp, 1)
    assert (cf, sc, eq_en, max_b, preamp_x10) == (0, 0, 0, EXPECTED_MAX_BANDS, 0), (
        f"Unexpected RESET_DSP globals: {(cf, sc, eq_en, max_b, preamp_x10)}"
    )
    for idx in range(EXPECTED_MAX_BANDS):
        btype, _freq, _q, gain_x10 = decode_eq_band_cfg(reset_rsp[9 + idx * EQ_BAND_BYTES : 9 + (idx + 1) * EQ_BAND_BYTES])
        assert btype == 0 and gain_x10 == 0, f"RESET_DSP band {idx} not reset: type={btype}, gain_x10={gain_x10}"
    assert dev.xfer_frame(OP_GET_DSP_CONFIG) == reset_rsp[1:], "GET_DSP_CONFIG mismatch after RESET_DSP"

    # Unknown opcode (0x7F -> 0x03)
    unk_rsp = dev.xfer_frame(OP_UNKNOWN_TEST)
    assert unk_rsp == bytes([STATUS_UNKNOWN_OP]), f"Unknown op rsp={unk_rsp.hex()}, expected 03"

    # Bad CRC32 silently ignored without breaking the next valid request
    bad_frame = bytearray(build_frame(OP_GET_INFO, dev.next_seq()))
    bad_frame[-1] ^= 0xFF
    written = dev.bulk_out(EP_OUT_VENDOR, bytes(bad_frame), timeout_ms=1000)
    assert written == len(bad_frame), f"Bad CRC write len={written}"
    try:
        spurious = dev.bulk_in(EP_IN_VENDOR, max_len=256, timeout_ms=150)
        raise AssertionError(f"Expected bad-CRC frame to be ignored, but got {len(spurious)} B: {spurious.hex()}")
    except OSError as exc:
        if exc.errno not in (errno.ETIMEDOUT, errno.EAGAIN):
            raise

    recovery_info = decode_info(dev.xfer_frame(OP_GET_INFO))
    assert recovery_info["proto_ver"] == WEBUSB_PROTO_VER

    print("[PASS] Test 3: GET/SET_DSP_CONFIG clamping, SET_GLOBAL, SET_EQ_BAND, RESET_DSP, unknown op(0x03), bad CRC recovery")


def find_clak2_alsa_hw() -> str:
    """Finds hw:<card>,<dev> for CLAK2 using `aplay -l`."""
    proc = subprocess.run(["aplay", "-l"], capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"`aplay -l` failed (rc={proc.returncode}): {proc.stderr.strip()}")
    for line in proc.stdout.splitlines():
        m = re.match(r"^card\s+(\d+):.*CLAK2.*,\s*device\s+(\d+):", line, re.IGNORECASE)
        if m:
            return f"hw:{m.group(1)},{m.group(2)}"
    raise LookupError("CLAK2 audio device not found in `aplay -l` output")


def build_96khz_s24_3le_sine(duration_s: float = 2.5, freq_hz: float = 1000.0, dbfs: float = -24.0) -> bytes:
    """Builds exact phase-continuous 96 kHz stereo S24_3LE sine PCM quickly."""
    rate_hz = 96000
    period_frames = 96  # 1000 Hz at 96 kHz has an exact 96-frame period
    amp = 10.0 ** (dbfs / 20.0)
    scale = float((1 << 23) - 1) * amp
    one_period = bytearray()
    for i in range(period_frames):
        sample = int(scale * math.sin(2.0 * math.pi * freq_hz * i / float(rate_hz)))
        sbytes = (sample & 0xFFFFFF).to_bytes(3, "little")
        one_period.extend(sbytes)
        one_period.extend(sbytes)
    repeats = int(round((duration_s * rate_hz) / period_frames))
    return bytes(one_period) * repeats


def test_4_concurrent_audio(dev: UsbDevfsDevice) -> None:
    if shutil.which("aplay") is None:
        print("[SKIP] Test 4: `aplay` not available on host; skipping concurrent 96 kHz audio stress test")
        return

    hw_dev = find_clak2_alsa_hw()
    pcm_data = build_96khz_s24_3le_sine(duration_s=2.5)
    tmp_path: Path | None = None
    aplay_proc: subprocess.Popen[str] | None = None

    try:
        with tempfile.NamedTemporaryFile(prefix="clak2_96k_", suffix=".raw", delete=False) as tf:
            tf.write(pcm_data)
            tmp_path = Path(tf.name)

        aplay_proc = subprocess.Popen(
            ["aplay", "-q", "-D", hw_dev, "-t", "raw", "-f", "S24_3LE", "-r", "96000", "-c", "2", str(tmp_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

        # Wait for stream startup to reach steady-state 96 kHz streaming.
        deadline = time.monotonic() + 1.2
        steady_start_info: dict[str, int] | None = None
        while time.monotonic() < deadline:
            info = decode_info(dev.xfer_frame(OP_GET_INFO))
            if info["streaming"] == 1 and info["sample_rate_hz"] == 96000:
                steady_start_info = info
                break
            time.sleep(0.05)

        if steady_start_info is None:
            raise AssertionError("Device did not enter steady-state 96 kHz streaming during aplay")

        # Settle slightly into steady state before sampling baseline underrun counter.
        time.sleep(0.15)
        baseline_info = decode_info(dev.xfer_frame(OP_GET_INFO))
        assert baseline_info["streaming"] == 1, "Stream stopped prematurely before stress burst"
        uruns_start = baseline_info["underruns"]
        uruns_end = uruns_start

        for i in range(20):
            gain_x10 = -30 + ((i % 7) * 10)
            freq_hz = 500 + (i * 100)
            band_req = encode_set_eq_band_req(band_idx=0, band_type=1, freq_hz=freq_hz, q_x100=120, gain_x10=gain_x10)
            band_rsp = dev.xfer_frame(OP_SET_EQ_BAND, band_req)
            assert band_rsp[0] == STATUS_OK, f"Iteration {i} SET_EQ_BAND failed: 0x{band_rsp[0]:02X}"
            assert band_rsp[1:] == band_req, f"Iteration {i} SET_EQ_BAND echo mismatch"

            info = decode_info(dev.xfer_frame(OP_GET_INFO))
            assert info["sample_rate_hz"] == 96000, f"Sample rate changed during stream: {info['sample_rate_hz']}"
            if info["streaming"] == 1:
                uruns_end = info["underruns"]

        stdout, stderr = aplay_proc.communicate(timeout=5.0)
        if aplay_proc.returncode != 0:
            raise AssertionError(f"aplay exited with rc={aplay_proc.returncode}: {stderr.strip()} {stdout.strip()}")

        urun_delta = uruns_end - uruns_start
        assert urun_delta == 0, f"Steady-state underrun delta != 0: {urun_delta} (start={uruns_start}, end={uruns_end})"

        print(
            f"[PASS] Test 4: Concurrent 96 kHz S24_3LE playback ({hw_dev}) + 20 rapid GET_INFO/SET_EQ_BAND "
            f"(urun_delta={urun_delta})"
        )
    finally:
        if aplay_proc is not None and aplay_proc.poll() is None:
            aplay_proc.terminate()
            try:
                aplay_proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                aplay_proc.kill()
        if tmp_path is not None and tmp_path.exists():
            tmp_path.unlink(missing_ok=True)


def reopen_clak2_after_reset(dev: UsbDevfsDevice, timeout_s: float = 6.0) -> str:
    """Polls sysfs for cafe:4010 re-enumeration, reopens usbdevfs, and claims Interface 2."""
    deadline = time.monotonic() + timeout_s
    last_err: Exception | None = None
    while time.monotonic() < deadline:
        try:
            new_node, new_desc = find_clak2_usbdevfs_path()
            if not new_node.exists():
                time.sleep(0.1)
                continue
            dev.reopen(new_node)
            dev.claim_interface(ITF_VENDOR_WEBUSB)
            return new_desc
        except (FileNotFoundError, PermissionError, OSError) as exc:
            last_err = exc
            dev.close()
            time.sleep(0.1)
    raise TimeoutError(f"CLAK2 ({USB_VID}:{USB_PID}) did not re-enumerate within {timeout_s:.1f}s: {last_err}")


def hardware_reset_stm32_via_openocd() -> None:
    """Triggers a hardware reset on STM32H7B0 via OpenOCD ST-LINK."""
    if shutil.which("openocd") is None:
        raise RuntimeError("`openocd` not found on PATH; cannot perform hardware reset in Test 5")
    proc = subprocess.run(
        ["openocd", "-f", "interface/stlink.cfg", "-f", "target/stm32h7x.cfg", "-c", "init; reset run; exit"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
        timeout=15.0,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"OpenOCD reset failed (rc={proc.returncode}): {proc.stderr.strip() or proc.stdout.strip()}"
        )


def test_5_nvm_persistence_and_guardrails(dev: UsbDevfsDevice) -> None:
    tmp_path: Path | None = None
    aplay_proc: subprocess.Popen[str] | None = None
    cleaned_up = False
    streaming_active = False
    uruns_start = 0
    urun_delta_str = "n/a"

    preset_bands = [
        (2, 120, 71, 40),    # Band 0: LowShelf 120 Hz, Q=0.71, +4.0 dB
        (1, 1000, 141, -30), # Band 1: Bell 1000 Hz, Q=1.41, -3.0 dB
        (3, 6000, 71, -45),  # Band 2: HighShelf 6000 Hz, Q=0.71, -4.5 dB
    ] + [(0, 1000, 100, 0)] * (EXPECTED_MAX_BANDS - 3)
    preset_cfg = encode_dsp_config(
        crossfeed=1,      # BS2B Default
        soft_clipper=1,   # ON
        eq_enabled=1,     # ON
        preamp_x10=-35,   # -3.5 dB
        bands=preset_bands,
    )

    try:
        # Step 5a: Optional background 96 kHz S24_3LE silence stream
        if shutil.which("aplay") is not None:
            try:
                hw_dev = find_clak2_alsa_hw()
            except (RuntimeError, LookupError):
                hw_dev = None
            if hw_dev is not None:
                silence_bytes = b"\x00" * (96000 * 2 * 3 * 5)  # 5.0 s stereo S24_3LE
                with tempfile.NamedTemporaryFile(prefix="clak2_nvm_96k_", suffix=".raw", delete=False) as tf:
                    tf.write(silence_bytes)
                    tmp_path = Path(tf.name)
                aplay_proc = subprocess.Popen(
                    ["aplay", "-q", "-D", hw_dev, "-t", "raw", "-f", "S24_3LE", "-r", "96000", "-c", "2", str(tmp_path)],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                )
                deadline = time.monotonic() + 1.2
                entered_stream = False
                while time.monotonic() < deadline:
                    info = decode_info(dev.xfer_frame(OP_GET_INFO))
                    if info["streaming"] == 1 and info["sample_rate_hz"] == 96000:
                        entered_stream = True
                        break
                    time.sleep(0.05)
                if not entered_stream:
                    raise AssertionError("Device did not enter 96 kHz streaming in Step 5a")
                time.sleep(0.5)
                info_5a = decode_info(dev.xfer_frame(OP_GET_INFO))
                assert info_5a["streaming"] == 1 and info_5a["sample_rate_hz"] == 96000, (
                    f"Stream lost before Step 5b: streaming={info_5a['streaming']} sr={info_5a['sample_rate_hz']}"
                )
                uruns_start = info_5a["underruns"]
                streaming_active = True

        # Step 5b: Upload distinctive preset and call NVM_SAVE during active 96 kHz playback
        set_rsp = dev.xfer_frame(OP_SET_DSP_CONFIG, preset_cfg)
        assert len(set_rsp) == 1 + DSP_CONFIG_BYTES, f"SET_DSP_CONFIG rsp len={len(set_rsp)}"
        assert set_rsp[0] == STATUS_OK, f"SET_DSP_CONFIG status=0x{set_rsp[0]:02X}"
        assert set_rsp[1:] == preset_cfg, "SET_DSP_CONFIG preset echo mismatch"

        rsp_5b = dev.xfer_frame(OP_NVM_SAVE, timeout_ms=5000)
        assert len(rsp_5b) == NVM_SAVE_RSP_BYTES, f"NVM_SAVE rsp len={len(rsp_5b)}"
        status_5b, writes_5b, erases_5b = struct.unpack("<BII", rsp_5b)
        assert status_5b in (STATUS_OK, STATUS_NO_CHANGE), (
            f"Step 5b NVM_SAVE expected OK (0x00) or NO_CHANGE (0x04), got 0x{status_5b:02X}"
        )

        if streaming_active:
            time.sleep(0.5)
            info_5b = decode_info(dev.xfer_frame(OP_GET_INFO))
            assert info_5b["streaming"] == 1 and info_5b["sample_rate_hz"] == 96000, (
                f"Stream interrupted during live NVM_SAVE: streaming={info_5b['streaming']} sr={info_5b['sample_rate_hz']}"
            )
            urun_delta = info_5b["underruns"] - uruns_start
            assert urun_delta == 0, (
                f"Underrun during live 96 kHz NVM_SAVE: urun_delta={urun_delta} "
                f"(start={uruns_start}, end={info_5b['underruns']})"
            )
            urun_delta_str = str(urun_delta)
            if aplay_proc is not None and aplay_proc.poll() is None:
                aplay_proc.terminate()
                try:
                    aplay_proc.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    aplay_proc.kill()
            aplay_proc = None

        # Step 5c: Identical config immediately -> NO_CHANGE (0x04)
        rsp_5c = dev.xfer_frame(OP_NVM_SAVE, timeout_ms=5000)
        assert len(rsp_5c) == NVM_SAVE_RSP_BYTES
        status_5c, writes_5c, erases_5c = struct.unpack("<BII", rsp_5c)
        assert status_5c == STATUS_NO_CHANGE, f"Step 5c expected NO_CHANGE (0x04), got 0x{status_5c:02X}"
        assert writes_5c == writes_5b and erases_5c == erases_5b, (
            f"Step 5c modified wear counters on NO_CHANGE: ({writes_5c}, {erases_5c}) != ({writes_5b}, {erases_5b})"
        )

        # Step 5d: Tweak Band 0 gain to +2.0 dB and immediately call NVM_SAVE -> RATE_LIMITED (0x05)
        tweak_req = encode_set_eq_band_req(band_idx=0, band_type=2, freq_hz=120, q_x100=71, gain_x10=20)
        tweak_rsp = dev.xfer_frame(OP_SET_EQ_BAND, tweak_req)
        assert tweak_rsp[0] == STATUS_OK, f"Step 5d SET_EQ_BAND failed: 0x{tweak_rsp[0]:02X}"

        rsp_5d = dev.xfer_frame(OP_NVM_SAVE, timeout_ms=5000)
        assert len(rsp_5d) == NVM_SAVE_RSP_BYTES
        status_5d, writes_5d, erases_5d = struct.unpack("<BII", rsp_5d)
        assert status_5d == STATUS_RATE_LIMITED, f"Step 5d expected RATE_LIMITED (0x05), got 0x{status_5d:02X}"
        assert writes_5d == writes_5b and erases_5d == erases_5b, (
            f"Step 5d modified wear counters on RATE_LIMITED: ({writes_5d}, {erases_5d}) != ({writes_5b}, {erases_5b})"
        )

        # Step 5e: Release USB handle, hardware-reset via OpenOCD, wait for re-enumeration, verify saved preset
        dev.close()
        hardware_reset_stm32_via_openocd()
        time.sleep(0.3)
        reopen_clak2_after_reset(dev, timeout_s=6.0)

        info_5e = decode_info(dev.xfer_frame(OP_GET_INFO))
        assert info_5e["nvm_writes"] >= 1, f"Expected nvm_writes >= 1 after reset, got {info_5e['nvm_writes']}"
        assert info_5e["nvm_writes"] == writes_5b, (
            f"Post-reset nvm_writes mismatch: {info_5e['nvm_writes']} != {writes_5b}"
        )
        assert info_5e["nvm_erases"] == erases_5b, (
            f"Post-reset nvm_erases mismatch: {info_5e['nvm_erases']} != {erases_5b}"
        )

        got_5e = dev.xfer_frame(OP_GET_DSP_CONFIG)
        assert len(got_5e) == DSP_CONFIG_BYTES, f"Post-reset GET_DSP_CONFIG len={len(got_5e)}"
        cf, sc, eq_en, max_b, preamp_x10, _res = struct.unpack_from("<BBBBhH", got_5e, 0)
        assert (cf, sc, eq_en, max_b, preamp_x10) == (1, 1, 1, EXPECTED_MAX_BANDS, -35), (
            f"Post-reset globals mismatch: {(cf, sc, eq_en, max_b, preamp_x10)}"
        )
        for idx, expected_band in enumerate(preset_bands[:3]):
            actual_band = decode_eq_band_cfg(got_5e[8 + idx * EQ_BAND_BYTES : 8 + (idx + 1) * EQ_BAND_BYTES])
            assert actual_band == expected_band, f"Post-reset Band {idx} mismatch: {actual_band} != {expected_band}"
        assert got_5e == preset_cfg, "Post-reset GET_DSP_CONFIG full-buffer mismatch"

        # Step 5f: Wait 2.2 s to clear cooldown, RESET_DSP, and NVM_SAVE clean transparent bypass
        time.sleep(2.2)
        reset_rsp = dev.xfer_frame(OP_RESET_DSP)
        assert len(reset_rsp) == 1 + DSP_CONFIG_BYTES and reset_rsp[0] == STATUS_OK, (
            f"Step 5f RESET_DSP failed: status=0x{reset_rsp[0]:02X}"
        )
        rsp_5f = dev.xfer_frame(OP_NVM_SAVE, timeout_ms=5000)
        assert len(rsp_5f) == NVM_SAVE_RSP_BYTES
        status_5f, writes_5f, erases_5f = struct.unpack("<BII", rsp_5f)
        assert status_5f in (STATUS_OK, STATUS_NO_CHANGE), (
            f"Step 5f NVM_SAVE failed: status=0x{status_5f:02X}"
        )
        cleaned_up = True

        print(
            "[PASS] Test 5: NVM persistence & guardrails "
            f"(writes={writes_5b}->{writes_5f}, erases={erases_5b}->{erases_5f}, urun_delta={urun_delta_str})"
        )
    finally:
        if aplay_proc is not None and aplay_proc.poll() is None:
            aplay_proc.terminate()
            try:
                aplay_proc.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                aplay_proc.kill()
        if tmp_path is not None and tmp_path.exists():
            tmp_path.unlink(missing_ok=True)
        if not cleaned_up:
            try:
                if dev.fd < 0 or ITF_VENDOR_WEBUSB not in dev.claimed_interfaces:
                    reopen_clak2_after_reset(dev, timeout_s=6.0)
                time.sleep(2.2)
                rst = dev.xfer_frame(OP_RESET_DSP)
                if rst[0] != STATUS_OK:
                    print(f"[WARN] Test 5 cleanup RESET_DSP status=0x{rst[0]:02X}", file=sys.stderr)
                nvm_rst = dev.xfer_frame(OP_NVM_SAVE, timeout_ms=5000)
                if nvm_rst[0] not in (STATUS_OK, STATUS_NO_CHANGE):
                    print(f"[WARN] Test 5 cleanup NVM_SAVE status=0x{nvm_rst[0]:02X}", file=sys.stderr)
            except Exception as exc:
                print(f"[WARN] Test 5 cleanup failed to restore clean bypass: {exc}", file=sys.stderr)


def main() -> int:
    try:
        dev_node, dev_desc = find_clak2_usbdevfs_path()
    except FileNotFoundError as exc:
        print(f"[FAIL] {exc}", file=sys.stderr)
        return 1

    try:
        dev = UsbDevfsDevice(dev_node)
    except PermissionError:
        print(
            f"[FAIL] Permission denied opening {dev_node} ({dev_desc}).\n"
            "Install the udev rule and re-plug the device:\n"
            f"  {UDEV_INSTALL_CMD}",
            file=sys.stderr,
        )
        return 2
    except OSError as exc:
        if exc.errno == errno.EACCES:
            print(
                f"[FAIL] Permission denied opening {dev_node} ({dev_desc}).\n"
                "Install the udev rule and re-plug the device:\n"
                f"  {UDEV_INSTALL_CMD}",
                file=sys.stderr,
            )
            return 2
        print(f"[FAIL] Failed to open {dev_node}: {exc}", file=sys.stderr)
        return 1

    print(f"Found CLAK2: {dev_desc}")
    orig_cfg: bytes | None = None
    test_5_started = False
    failures = 0

    def run_test_5() -> None:
        nonlocal test_5_started
        test_5_started = True
        test_5_nvm_persistence_and_guardrails(dev)

    try:
        dev.claim_interface(ITF_VENDOR_WEBUSB)

        # Capture original DSP config upfront so `finally` can restore it if Test 5 does not run.
        orig_cfg = dev.xfer_frame(OP_GET_DSP_CONFIG)

        tests = [
            ("Test 1 (MS OS 2.0)", lambda: test_1_ms_os_20(dev)),
            ("Test 2 (GET_INFO)", lambda: test_2_get_info(dev)),
            ("Test 3 (DSP Protocol)", lambda: test_3_dsp_protocol(dev, orig_cfg)),
            ("Test 4 (Concurrent 96 kHz Audio)", lambda: test_4_concurrent_audio(dev)),
            ("Test 5 (NVM Persistence & Guardrails)", run_test_5),
        ]
        for name, fn in tests:
            try:
                fn()
            except Exception as exc:
                failures += 1
                print(f"[FAIL] {name}: {exc}")
    except Exception as exc:
        failures += 1
        print(f"[FAIL] Setup/teardown error: {exc}", file=sys.stderr)
    finally:
        if not test_5_started and orig_cfg is not None and ITF_VENDOR_WEBUSB in dev.claimed_interfaces:
            try:
                rsp = dev.xfer_frame(OP_SET_DSP_CONFIG, orig_cfg)
                if rsp[0] != STATUS_OK:
                    print(f"[WARN] Failed to restore original DSP config: status=0x{rsp[0]:02X}", file=sys.stderr)
            except Exception as exc:
                print(f"[WARN] Failed to restore original DSP config: {exc}", file=sys.stderr)
        dev.close()

    if failures == 0:
        print("All WebUSB HIL checks passed.")
        return 0
    print(f"{failures} WebUSB HIL check(s) failed.", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())

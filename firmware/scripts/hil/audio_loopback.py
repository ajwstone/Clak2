#!/usr/bin/env python3
"""Repeatable round-trip analog loopback audio quality suite for CLAK2 USB DAC.

Plays test signals through CLAK2 (ALSA card matched by "CLAK2 USB DAC") and
records them from a PC Line-In capture device (default: ALC892 Analog hw:1,0).
Saves and restores original ALSA mixer settings automatically and tolerates
absent ST-LINK/LPUART1 so the same script runs with or without a debugger.

Usage:
    # Normal pot-attenuated firmware (e.g. pot ~50% / -20 dB)
    python3 firmware/scripts/hil/audio_loopback.py

    # Unity-gain (0 dB) bypass firmware (avoid overloading ALC892 ~1 Vrms input)
    python3 firmware/scripts/hil/audio_loopback.py --level-dbfs -18.0

    # Fast 12-segment time-sequenced L/R channel routing check only
    python3 firmware/scripts/hil/audio_loopback.py --lr-only
"""

from __future__ import annotations

import argparse
import json
import math
import re
import subprocess
import sys
import tempfile
import time
import wave
from pathlib import Path
from typing import Any

import numpy as np
from scipy import optimize, signal

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

try:
    import serial  # type: ignore
except Exception:
    serial = None

try:
    import hil_utils  # type: ignore
except Exception:
    hil_utils = None

try:
    import dsp_ab  # type: ignore
except Exception:
    dsp_ab = None

USB_MODES: tuple[tuple[int, str, int], ...] = (
    (96000, "S24_3LE", 96000),
    (48000, "S24_3LE", 48000),
    (48000, "S16_LE", 48000),
)

LR_SEQUENCE: tuple[tuple[str, float, float], ...] = (
    ("Seg1 L=440/R=0   ", 440.0, 0.0),
    ("Seg2 L=0/R=880   ", 0.0, 880.0),
    ("Seg3 L=1320/R=1760", 1320.0, 1760.0),
    ("Seg4 L=660/R=0   ", 660.0, 0.0),
)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Round-trip analog loopback & L/R channel verification for CLAK2 USB DAC."
    )
    parser.add_argument(
        "--capture-card",
        default="1",
        help="ALSA capture card index for Line-In (default: 1, ALC892 Analog).",
    )
    parser.add_argument(
        "--capture-device",
        default="0",
        help="ALSA capture device index on --capture-card (default: 0).",
    )
    parser.add_argument(
        "--level-dbfs",
        type=float,
        default=-3.0,
        help=(
            "Digital stimulus level in dBFS (default: -3.0 for pot ~50%% / -20 dB; "
            "use -18.0 when DAC is at 0.0 dB unity to stay below ALC892 ~1 Vrms ceiling)."
        ),
    )
    parser.add_argument(
        "--lr-only",
        action="store_true",
        help="Run only gain calibration and the 12-segment time-sequenced L/R routing check.",
    )
    parser.add_argument(
        "--dsp-check",
        action="store_true",
        help="Run gain calibration followed by DSP crossfeed selectivity/parity and soft-clipper checks.",
    )
    parser.add_argument(
        "--eq-check",
        action="store_true",
        help="Run gain calibration followed by Cytomic SVF parametric EQ response, parity, and 10-band load checks.",
    )
    return parser.parse_args()


def run_cmd(cmd: list[str], check: bool = True) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, capture_output=True, text=True, check=check)


def find_clak2_playback() -> tuple[str, str]:
    out = run_cmd(["aplay", "-l"]).stdout
    for line in out.splitlines():
        m = re.match(r"card\s+(\d+):.*\[CLAK2 USB DAC\],\s+device\s+(\d+):", line)
        if m:
            return m.group(1), f"hw:{m.group(1)},{m.group(2)}"
    raise RuntimeError(f"CLAK2 USB DAC not found in aplay -l:\n{out}")


def get_amixer_pair(card: str, control: str) -> tuple[int, int]:
    out = run_cmd(["amixer", "-c", card, "sget", control]).stdout
    fl = re.search(r"Front Left:.*?(?:Playback|Capture)?\s*(\d+)\s*\[", out)
    fr = re.search(r"Front Right:.*?(?:Playback|Capture)?\s*(\d+)\s*\[", out)
    if fl and fr:
        return int(fl.group(1)), int(fr.group(1))
    raise RuntimeError(f"Could not parse '{control}' on card {card}:\n{out}")


def get_amixer_db(card: str, control: str) -> str:
    out = run_cmd(["amixer", "-c", card, "sget", control]).stdout
    m = re.search(r"Front Left:.*?\[([+-]?[0-9.]+dB)\]", out)
    return m.group(1) if m else "?"


def read_telemetry(timeout_s: float = 1.5) -> dict[str, Any] | None:
    if hil_utils is None:
        return None
    try:
        port = hil_utils.detect_stlink_serial_port()
        hil_utils.flush_serial_input(port, settle_s=0.05)
        with hil_utils.TelemetryReader(port, timeout_s=0.5) as reader:
            deadline = time.monotonic() + timeout_s
            last = None
            while time.monotonic() < deadline:
                frame = reader.read_frame(timeout_s=0.6)
                if frame is not None:
                    last = frame
                    if frame.get("pwr") == 2:
                        return frame
            return last
    except FileNotFoundError:
        return None
    except Exception as exc:
        print(f"[WARN] telemetry read skipped: {exc}")
        return None


def encode_pcm(samples_lr: np.ndarray, fmt: str) -> bytes:
    """Encodes float64 stereo array in [-1, 1] to raw S24_3LE or S16_LE bytes."""
    clipped = np.clip(samples_lr, -1.0, 1.0 - 1e-12)
    flat = clipped.reshape(-1)
    if fmt == "S24_3LE":
        i32 = np.rint(flat * 8388607.0).astype(np.int32)
        u32 = i32.view(np.uint32)
        raw = np.empty((u32.size, 3), dtype=np.uint8)
        raw[:, 0] = (u32 & 0xFF).astype(np.uint8)
        raw[:, 1] = ((u32 >> 8) & 0xFF).astype(np.uint8)
        raw[:, 2] = ((u32 >> 16) & 0xFF).astype(np.uint8)
        return raw.tobytes()
    if fmt == "S16_LE":
        return np.rint(flat * 32767.0).astype("<i2").tobytes()
    raise ValueError(f"Unsupported format: {fmt}")


def apply_fade(samples_lr: np.ndarray, rate: int, fade_ms: float = 50.0) -> np.ndarray:
    n_fade = min(int(rate * fade_ms / 1000.0), samples_lr.shape[0] // 4)
    if n_fade <= 0:
        return samples_lr
    w = 0.5 * (1.0 - np.cos(np.linspace(0.0, math.pi, n_fade)))
    out = samples_lr.copy()
    out[:n_fade, :] *= w[:, None]
    out[-n_fade:, :] *= w[::-1, None]
    return out


def apply_fade_1d(samples: np.ndarray, rate: int, fade_ms: float = 20.0) -> np.ndarray:
    n_fade = min(int(rate * fade_ms / 1000.0), samples.size // 4)
    if n_fade <= 0:
        return samples
    w = 0.5 * (1.0 - np.cos(np.linspace(0.0, math.pi, n_fade)))
    out = samples.copy()
    out[:n_fade] *= w
    out[-n_fade:] *= w[::-1]
    return out


def play_and_record(
    play_dev: str,
    cap_dev: str,
    play_fmt: str,
    play_rate: int,
    samples_lr: np.ndarray,
    cap_rate: int,
    lead_s: float = 0.25,
    tail_s: float = 0.25,
) -> np.ndarray:
    """Plays raw PCM from a temp file while recording S32_LE stereo from cap_dev."""
    dur_s = samples_lr.shape[0] / play_rate
    total_cap_s = dur_s + lead_s + tail_s
    pcm_bytes = encode_pcm(samples_lr, play_fmt)

    with tempfile.NamedTemporaryFile(suffix=".wav", delete=False) as tf_wav, tempfile.NamedTemporaryFile(
        suffix=".raw", delete=False
    ) as tf_raw:
        wav_path = tf_wav.name
        raw_path = tf_raw.name
        tf_raw.write(pcm_bytes)
    try:
        cap_cmd = [
            "arecord",
            "-D",
            cap_dev,
            "-f",
            "S32_LE",
            "-r",
            str(cap_rate),
            "-c",
            "2",
            "-t",
            "wav",
            "-d",
            str(math.ceil(total_cap_s)),
            "-q",
            wav_path,
        ]
        play_cmd = [
            "aplay",
            "-D",
            play_dev,
            "-t",
            "raw",
            "-f",
            play_fmt,
            "-r",
            str(play_rate),
            "-c",
            "2",
            "-q",
            raw_path,
        ]
        cap_proc = subprocess.Popen(cap_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        time.sleep(lead_s)
        play_proc = subprocess.Popen(play_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        play_rc = play_proc.wait(timeout=dur_s + 10.0)
        cap_rc = cap_proc.wait(timeout=total_cap_s + 10.0)
        if play_rc != 0:
            err = play_proc.stderr.read().decode() if play_proc.stderr else ""
            raise RuntimeError(f"aplay failed (rc={play_rc}): {err}")
        if cap_rc != 0:
            err = cap_proc.stderr.read().decode() if cap_proc.stderr else ""
            raise RuntimeError(f"arecord failed (rc={cap_rc}): {err}")

        with wave.open(wav_path, "rb") as wf:
            assert wf.getnchannels() == 2
            assert wf.getsampwidth() == 4
            assert wf.getframerate() == cap_rate
            raw = wf.readframes(wf.getnframes())
        return np.frombuffer(raw, dtype="<i4").reshape(-1, 2).astype(np.float64) / 2147483648.0
    finally:
        Path(wav_path).unlink(missing_ok=True)
        Path(raw_path).unlink(missing_ok=True)


def dbfs(val: float) -> float:
    return 20.0 * math.log10(max(val, 1e-12))


def a_weight_power(freqs: np.ndarray) -> np.ndarray:
    """Computes IEC 61672-1 A-weighting squared magnitude response at freqs (Hz)."""
    f2 = np.maximum(freqs, 1e-6) ** 2
    num = (12194.0**2) * (f2**2)
    den = (
        (f2 + 20.6**2)
        * np.sqrt((f2 + 107.7**2) * (f2 + 737.9**2))
        * (f2 + 12194.0**2)
    )
    ra = num / np.maximum(den, 1e-30)
    f1k = 1000.0**2
    ra_1k = ((12194.0**2) * (f1k**2)) / (
        (f1k + 20.6**2)
        * math.sqrt((f1k + 107.7**2) * (f1k + 737.9**2))
        * (f1k + 12194.0**2)
    )
    return (ra / ra_1k) ** 2


def find_active_region(data: np.ndarray, rate: int, expected_dur_s: float) -> tuple[int, int]:
    """Finds steady-state region inside active playback with generous fade margin."""
    mag = np.max(np.abs(data), axis=1)
    peak = float(np.max(mag))
    if peak < 1e-5:
        return int(0.5 * rate), min(data.shape[0], int((expected_dur_s - 0.5) * rate))
    active = np.where(mag > peak * 0.25)[0]
    start_idx = int(active[0])
    end_idx = int(active[-1])
    margin = int(0.45 * rate)
    s0 = min(start_idx + margin, data.shape[0] - 1)
    s1 = max(s0 + 1, min(end_idx - margin, data.shape[0]))
    if s1 - s0 > int(3.0 * rate):
        mid = (s0 + s1) // 2
        half = int(1.5 * rate)
        s0, s1 = mid - half, mid + half
    if s1 - s0 < int(0.5 * rate):
        return int(0.5 * rate), min(data.shape[0], int((expected_dur_s - 0.5) * rate))
    return s0, s1


def dominant_freq(x: np.ndarray, rate: int) -> tuple[float, float]:
    n = x.size
    win = signal.windows.blackmanharris(n)
    x_ac = x - np.mean(x)
    spec = np.abs(np.fft.rfft(x_ac * win))
    spec[: max(3, int(20.0 * n / rate))] = 0.0
    k = int(np.argmax(spec))
    if 0 < k < spec.size - 1:
        y0, y1, y2 = np.log(spec[k - 1 : k + 2] + 1e-20)
        denom = y0 - 2.0 * y1 + y2
        delta = 0.5 * (y0 - y2) / denom if abs(denom) > 1e-18 else 0.0
    else:
        delta = 0.0
    f_est = (k + delta) * rate / n
    cg = np.sum(win) / 2.0
    return float(f_est), float(spec[k] / cg)


def analyze_silence(x: np.ndarray, rate: int) -> dict[str, Any]:
    n = x.size
    dc = float(np.mean(x))
    x_ac = x - dc
    peak = float(np.max(np.abs(x_ac)))
    win = signal.windows.blackmanharris(n)
    cg = np.sum(win) / 2.0
    enbw = n * np.sum(win**2) / (np.sum(win) ** 2)
    spec = np.fft.rfft(x_ac * win)
    mag = np.abs(spec) / cg
    pwr = (np.abs(spec) ** 2) / (cg**2 * enbw)
    freqs = np.fft.rfftfreq(n, 1.0 / rate)

    band = (freqs >= 20.0) & (freqs <= min(20000.0, rate * 0.48))
    rms_unw = math.sqrt(max(float(np.sum(pwr[band])) / 2.0, 1e-24))
    aw = a_weight_power(freqs)
    rms_a = math.sqrt(max(float(np.sum(pwr[band] * aw[band])) / 2.0, 1e-24))

    def spur_at(f0: float) -> float:
        m = (freqs >= f0 - 3.0) & (freqs <= f0 + 3.0)
        return dbfs(float(np.max(mag[m]))) if np.any(m) else -200.0

    band_no_sof = band.copy()
    for k in range(1, 20):
        band_no_sof &= ~((freqs >= k * 1000.0 - 3.0) & (freqs <= k * 1000.0 + 3.0))
    rms_no_sof = math.sqrt(max(float(np.sum(pwr[band_no_sof])) / 2.0, 1e-24))

    return {
        "rms_20_20k": dbfs(rms_unw),
        "rms_a": dbfs(rms_a),
        "rms_no_sof": dbfs(rms_no_sof),
        "peak": dbfs(peak),
        "dc_dbfs": dbfs(abs(dc)),
        "sof_1k": spur_at(1000.0),
        "sof_2k": spur_at(2000.0),
        "sof_3k": spur_at(3000.0),
    }


def analyze_tone(x: np.ndarray, rate: int, f_nom: float) -> dict[str, Any]:
    n = x.size
    dc = float(np.mean(x))
    x_ac = x - dc
    peak = float(np.max(np.abs(x)))
    clipped = int(np.sum(np.abs(x) >= 0.999))

    win = signal.windows.blackmanharris(n)
    cg = np.sum(win) / 2.0
    enbw = n * np.sum(win**2) / (np.sum(win) ** 2)
    spec = np.fft.rfft(x_ac * win)
    mag = np.abs(spec) / cg
    pwr = (np.abs(spec) ** 2) / (cg**2 * enbw)
    freqs = np.fft.rfftfreq(n, 1.0 / rate)

    f_mask = (freqs >= f_nom * 0.95) & (freqs <= f_nom * 1.05)
    idx_candidates = np.where(f_mask)[0]
    k0 = int(idx_candidates[np.argmax(mag[idx_candidates])])
    if 0 < k0 < mag.size - 1:
        y0, y1, y2 = np.log(mag[k0 - 1 : k0 + 2] + 1e-20)
        denom = y0 - 2.0 * y1 + y2
        delta = 0.5 * (y0 - y2) / denom if abs(denom) > 1e-18 else 0.0
    else:
        delta = 0.0
    f_meas = float((k0 + delta) * rate / n)
    ppm = (f_meas - f_nom) / f_nom * 1e6

    half_bw = 6
    fund_slice = slice(max(0, k0 - half_bw), min(pwr.size, k0 + half_bw + 1))
    fund_pwr = float(np.sum(pwr[fund_slice]))
    fund_rms_dbfs = 10.0 * math.log10(max(fund_pwr / 2.0, 1e-24))

    harm_pwr = 0.0
    harm_db_list = []
    for h in range(2, 11):
        fh = h * f_meas
        if fh >= min(20000.0, rate * 0.48):
            break
        kh = int(round(fh * n / rate))
        sl = slice(max(0, kh - half_bw), min(pwr.size, kh + half_bw + 1))
        hp = float(np.sum(pwr[sl]))
        harm_pwr += hp
        harm_db_list.append(10.0 * math.log10(max(hp / max(fund_pwr, 1e-24), 1e-24)))

    thd_db = 10.0 * math.log10(max(harm_pwr / max(fund_pwr, 1e-24), 1e-24))
    thd_pct = 100.0 * math.sqrt(max(harm_pwr / max(fund_pwr, 1e-24), 0.0))

    band = (freqs >= 20.0) & (freqs <= min(20000.0, rate * 0.48))
    band_no_fund = band.copy()
    band_no_fund[fund_slice] = False
    noise_dist_pwr = float(np.sum(pwr[band_no_fund]))
    sinad_db = 10.0 * math.log10(max(fund_pwr / max(noise_dist_pwr, 1e-24), 1e-24))

    band_no_sof = band_no_fund.copy()
    for k in range(1, 20):
        band_no_sof &= ~((freqs >= k * 1000.0 - 3.0) & (freqs <= k * 1000.0 + 3.0))
    noise_no_sof_pwr = float(np.sum(pwr[band_no_sof]))
    sinad_no_sof_db = 10.0 * math.log10(max(fund_pwr / max(noise_no_sof_pwr, 1e-24), 1e-24))

    sfdr_mask = band.copy()
    sfdr_mask[max(0, k0 - 10) : min(mag.size, k0 + 11)] = False
    fund_amp = math.sqrt(max(fund_pwr, 1e-24))
    spur_idx = int(np.where(sfdr_mask)[0][np.argmax(mag[sfdr_mask])])
    sfdr_db = 20.0 * math.log10(max(fund_amp / max(float(mag[spur_idx]), 1e-12), 1e-12))
    spur_freq = float(freqs[spur_idx])

    sfdr_ns_mask = sfdr_mask & band_no_sof
    spur_ns_idx = int(np.where(sfdr_ns_mask)[0][np.argmax(mag[sfdr_ns_mask])])
    sfdr_no_sof_db = 20.0 * math.log10(max(fund_amp / max(float(mag[spur_ns_idx]), 1e-12), 1e-12))
    spur_no_sof_freq = float(freqs[spur_ns_idx])

    t = np.arange(n, dtype=np.float64) / rate

    def fit_sse(freq: float) -> tuple[float, np.ndarray, np.ndarray]:
        w = 2.0 * math.pi * freq * t
        mat = np.column_stack((np.cos(w), np.sin(w), np.ones(n)))
        coeffs, *_ = np.linalg.lstsq(mat, x, rcond=None)
        res = x - mat @ coeffs
        return float(np.dot(res, res)), res, coeffs

    grid = np.linspace(f_meas - 0.08, f_meas + 0.08, 21)
    best_f = float(min(grid, key=lambda f: fit_sse(float(f))[0]))
    opt = optimize.minimize_scalar(
        lambda f: fit_sse(float(f))[0],
        bounds=(best_f - 0.012, best_f + 0.012),
        method="bounded",
        options={"xatol": 1e-6},
    )
    f_fit = float(opt.x)
    _, residual, coeffs = fit_sse(f_fit)
    phase_rad = math.atan2(float(coeffs[0]), float(coeffs[1]))

    sos = signal.butter(4, 100.0, btype="highpass", fs=rate, output="sos")
    res_hp = signal.sosfiltfilt(sos, residual)
    edge = int(0.02 * rate)
    res_hp = res_hp[edge:-edge] if res_hp.size > 2 * edge else res_hp

    res_rms = float(np.sqrt(np.mean(res_hp**2)))
    res_peak = float(np.max(np.abs(res_hp)))
    crest = res_peak / max(res_rms, 1e-12)

    win_len = int(0.01 * rate)
    n_wins = res_hp.size // win_len
    if n_wins >= 3:
        blocks = res_hp[: n_wins * win_len].reshape(n_wins, win_len)
        block_rms = np.sqrt(np.mean(blocks**2, axis=1))
        med_rms = float(np.median(block_rms))
        thresh = med_rms * (10.0 ** (12.0 / 20.0))
        glitches = int(np.sum(block_rms > thresh))
        max_block_rel_db = float(20.0 * math.log10(max(np.max(block_rms) / max(med_rms, 1e-12), 1e-12)))
    else:
        glitches = 0
        max_block_rel_db = 0.0

    return {
        "f_meas": f_meas,
        "f_fit": f_fit,
        "ppm": ppm,
        "phase_rad": phase_rad,
        "peak_dbfs": dbfs(peak),
        "fund_rms_dbfs": fund_rms_dbfs,
        "dc_dbfs": dbfs(abs(dc)),
        "clipped": clipped,
        "thd_db": thd_db,
        "thd_pct": thd_pct,
        "h2_db": harm_db_list[0] if len(harm_db_list) > 0 else float("nan"),
        "h3_db": harm_db_list[1] if len(harm_db_list) > 1 else float("nan"),
        "sinad_db": sinad_db,
        "sinad_no_sof_db": sinad_no_sof_db,
        "sfdr_db": sfdr_db,
        "spur_freq": spur_freq,
        "sfdr_no_sof_db": sfdr_no_sof_db,
        "spur_no_sof_freq": spur_no_sof_freq,
        "res_rms_dbfs": dbfs(res_rms),
        "res_peak_dbfs": dbfs(res_peak),
        "res_crest": crest,
        "glitches_10ms": glitches,
        "max_block_rel_db": max_block_rel_db,
    }


def make_sine(rate: int, dur_s: float, amp_l: float, freq_l: float, amp_r: float, freq_r: float) -> np.ndarray:
    n = int(rate * dur_s)
    t = np.arange(n, dtype=np.float64) / rate
    l = amp_l * np.sin(2.0 * math.pi * freq_l * t)
    r = amp_r * np.sin(2.0 * math.pi * freq_r * t)
    return apply_fade(np.column_stack((l, r)), rate)


def wrap_angle_deg(rad: float) -> float:
    deg = math.degrees(rad)
    while deg > 180.0:
        deg -= 360.0
    while deg < -180.0:
        deg += 360.0
    return deg


def run_lr_sequence(play_dev: str, cap_dev: str, amp: float) -> bool:
    """Runs 4-segment time-sequenced L/R channel routing check across all 3 USB modes."""
    all_ok = True
    for play_rate, fmt, cap_rate in USB_MODES:
        t1 = np.arange(play_rate, dtype=np.float64) / play_rate
        segs = []
        for _, fl, fr in LR_SEQUENCE:
            l = apply_fade_1d(amp * np.sin(2.0 * math.pi * fl * t1), play_rate) if fl > 0 else np.zeros(play_rate)
            r = apply_fade_1d(amp * np.sin(2.0 * math.pi * fr * t1), play_rate) if fr > 0 else np.zeros(play_rate)
            segs.append(np.column_stack((l, r)))
        wf_data = np.vstack(segs)
        rec = play_and_record(play_dev, cap_dev, fmt, play_rate, wf_data, cap_rate)

        mag = np.max(np.abs(rec), axis=1)
        pk = float(np.max(mag))
        active = np.where(mag > pk * 0.25)[0]
        if active.size == 0:
            print(f"\n  {play_rate} Hz {fmt}: FAIL (no signal detected)")
            all_ok = False
            continue
        onset = int(active[0])
        print(f"\n  {play_rate} Hz {fmt} (onset={onset/cap_rate:.3f}s, pk={dbfs(pk):.2f} dBFS):")
        for idx, (label, fl_exp, fr_exp) in enumerate(LR_SEQUENCE):
            s0 = onset + int((idx + 0.2) * cap_rate)
            s1 = onset + int((idx + 0.8) * cap_rate)
            sl = rec[s0:s1, 0]
            sr_ch = rec[s0:s1, 1]
            rl = dbfs(float(np.sqrt(np.mean((sl - np.mean(sl)) ** 2))))
            rr = dbfs(float(np.sqrt(np.mean((sr_ch - np.mean(sr_ch)) ** 2))))
            fl_meas = dominant_freq(sl, cap_rate)[0] if rl > -40.0 else 0.0
            fr_meas = dominant_freq(sr_ch, cap_rate)[0] if rr > -40.0 else 0.0
            fl_str = f"{fl_meas:7.2f} Hz" if rl > -40.0 else "  (silent)"
            fr_str = f"{fr_meas:7.2f} Hz" if rr > -40.0 else "  (silent)"
            ok = True
            ok &= (rl > -25.0 and abs(fl_meas - fl_exp) < 5.0) if fl_exp > 0 else (rl < -50.0)
            ok &= (rr > -25.0 and abs(fr_meas - fr_exp) < 5.0) if fr_exp > 0 else (rr < -50.0)
            iso = ""
            if fl_exp > 0 and fr_exp == 0:
                iso = f" | iso={rr - rl:.2f} dB"
            elif fr_exp > 0 and fl_exp == 0:
                iso = f" | iso={rl - rr:.2f} dB"
            all_ok &= ok
            print(f"    {label}: L={rl:6.2f} dBFS {fl_str} | R={rr:6.2f} dBFS {fr_str}{iso} -> {'PASS' if ok else 'FAIL'}")
    return all_ok


def measure_tone_bin_db(samples_1d: np.ndarray, fs: int, freq_hz: float) -> float:
    """Measures tone power in dBFS using ENBW-normalized Blackman-Harris mainlobe integration."""
    n = samples_1d.size
    if n <= 0 or fs <= 0:
        return -240.0
    x_ac = samples_1d.astype(np.float64, copy=False) - float(np.mean(samples_1d))
    win = signal.windows.blackmanharris(n)
    win_sum = float(np.sum(win))
    cg = win_sum / 2.0
    if cg <= 0.0:
        return -240.0
    enbw = n * float(np.sum(win**2)) / (win_sum**2)
    spec = np.fft.rfft(x_ac * win)
    pwr = (np.abs(spec) ** 2) / (cg**2 * enbw)
    freqs = np.fft.rfftfreq(n, 1.0 / fs)
    bw_hz = max(3.0, freq_hz * 0.001)
    mask = (freqs >= freq_hz - bw_hz) & (freqs <= freq_hz + bw_hz)
    idx_candidates = np.where(mask)[0]
    if idx_candidates.size > 0:
        k0 = int(idx_candidates[int(np.argmax(pwr[idx_candidates]))])
    else:
        k0 = int(np.clip(round(freq_hz * n / fs), 0, pwr.size - 1))
    half_bw = 6
    sl = slice(max(0, k0 - half_bw), min(pwr.size, k0 + half_bw + 1))
    tone_pwr = float(np.sum(pwr[sl]))
    return 10.0 * math.log10(max(tone_pwr, 1e-24))


def svf_mag_db(
    freqs: np.ndarray | list[float] | tuple[float, ...] | float,
    fs: float,
    preamp_db: float,
    bands: list[tuple[int, float, float, float]] | tuple[tuple[int, float, float, float], ...],
) -> np.ndarray:
    """Computes analytical Cytomic/ZDF SVF cascade magnitude response in dB matching firmware SvfEq."""
    f = np.asarray(freqs, dtype=np.float64)
    if fs <= 0.0:
        return np.zeros_like(f, dtype=np.float64)

    preamp_clamped = max(-24.0, min(6.0, float(preamp_db)))
    init_gain = 10.0 ** (preamp_clamped / 20.0) if abs(preamp_clamped) >= 1.0e-3 else 1.0
    total_mag = np.full(f.shape, init_gain, dtype=np.float64)

    max_freq = max(10.0, 0.45 * float(fs))
    for ftype, fc_raw, q_raw, gain_raw in bands:
        if ftype == 0:
            continue
        fc = max(10.0, min(max_freq, float(fc_raw)))
        q = max(0.1, min(20.0, float(q_raw)))
        gain_db = max(-24.0, min(24.0, float(gain_raw)))
        if ftype in (1, 2, 3) and abs(gain_db) < 1.0e-3:
            continue

        g0 = math.tan(math.pi * fc / fs)
        a = 10.0 ** (gain_db / 40.0)
        g = g0
        k = 1.0 / q

        if ftype == 1:  # Bell
            k = 1.0 / (q * a)
            m0, m1, m2 = 1.0, k * ((a * a) - 1.0), 0.0
        elif ftype == 2:  # LowShelf
            sqrt_a = math.sqrt(a)
            g = g0 / sqrt_a
            m0, m1, m2 = 1.0, k * (a - 1.0), (a * a) - 1.0
        elif ftype == 3:  # HighShelf
            sqrt_a = math.sqrt(a)
            g = g0 * sqrt_a
            m0, m1, m2 = a * a, k * (1.0 - a) * a, 1.0 - (a * a)
        elif ftype == 4:  # LowPass
            m0, m1, m2 = 0.0, 0.0, 1.0
        elif ftype == 5:  # HighPass
            m0, m1, m2 = 1.0, -k, -1.0
        else:
            continue

        s = 1j * (np.tan(math.pi * f / fs) / g)
        denom = (s * s) + (k * s) + 1.0
        h = ((m0 * denom) + (m1 * s) + m2) / denom
        total_mag *= np.abs(h)

    return 20.0 * np.log10(np.maximum(total_mag, 1e-12))


def _make_multitone(
    rate: int,
    dur_s: float,
    tones: tuple[float, ...],
    level_dbfs: float,
) -> np.ndarray:
    """Generates a stereo multi-tone waveform normalized safely under level_dbfs."""
    n = int(rate * dur_s)
    t = np.arange(n, dtype=np.float64) / rate
    amp_per_tone = (10.0 ** (level_dbfs / 20.0)) / float(max(1, len(tones)))
    rng = np.random.default_rng(42)
    phases = rng.uniform(0.0, 2.0 * math.pi, size=len(tones))
    wave_1d = np.zeros(n, dtype=np.float64)
    for freq_hz, phase in zip(tones, phases):
        wave_1d += amp_per_tone * np.sin((2.0 * math.pi * freq_hz * t) + phase)
    return apply_fade(np.column_stack((wave_1d, wave_1d)), rate)


def _read_telem_on_serial(ser: Any, timeout_s: float = 2.0) -> dict[str, Any] | None:
    """Reads the next non-dsp_ack NDJSON telemetry frame from an already-open serial port."""
    ser.reset_input_buffer()
    ser.readline()
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        raw = ser.readline()
        if not raw:
            continue
        text = raw.decode("utf-8", errors="ignore").strip()
        if not (text.startswith("{") and text.endswith("}")):
            continue
        try:
            frame = json.loads(text)
        except json.JSONDecodeError:
            continue
        if isinstance(frame, dict) and "dsp_ack" not in frame and "dma_cyc" in frame:
            return frame
    return None


def _send_eq_profile(
    ser: Any,
    preamp_tenths_db: int,
    band_cmds: list[tuple[int, int, int, int, int]],
) -> dict[str, Any]:
    """Resets EQ, programs preamp + bands, enables EQ, and returns final dsp_ack."""
    cmds = ["ER", f"EP{preamp_tenths_db}"]
    for idx, ftype, freq_hz, q_x100, gain_x10 in band_cmds:
        cmds.append(f"EB{idx},{ftype},{freq_hz},{q_x100},{gain_x10}")
    cmds.append("E1")

    last_ack: dict[str, Any] | None = None
    for cmd in cmds:
        ack = dsp_ab.send_line_cmd(ser, cmd)
        if ack is None:
            raise RuntimeError(f"Timed out waiting for dsp_ack to :{cmd}")
        last_ack = ack
    assert last_ack is not None
    return last_ack


def run_eq_check(
    playback_dev: str,
    capture_dev: str,
    level_dbfs: float,
    telem_before: dict[str, Any] | None,
) -> bool:
    """Verifies Cytomic SVF EQ frequency response, 48k/96k parity, and 10-band CPU headroom."""
    if serial is None or hil_utils is None or dsp_ab is None:
        print("[ERROR] --eq-check requires pyserial, hil_utils, and dsp_ab.")
        return False

    try:
        port = hil_utils.detect_stlink_serial_port()
    except Exception as exc:
        print(f"[ERROR] --eq-check could not find ST-LINK serial port: {exc}")
        return False

    tones = (101.0, 317.0, 967.0, 3163.0, 7919.0)
    rates = ((96000, "S24_3LE", 96000), (48000, "S24_3LE", 48000))
    dur_s = 2.5

    ref_preamp_db = -6.0
    ref_bands_cmd = [
        (0, 2, 150, 71, 60),
        (1, 1, 1000, 141, 60),
        (2, 3, 6000, 71, -60),
    ]
    ref_bands_svf = [
        (2, 150.0, 0.71, 6.0),
        (1, 1000.0, 1.41, 6.0),
        (3, 6000.0, 0.71, -6.0),
    ]

    all_ok = True
    with serial.Serial(port, hil_utils.DEFAULT_BAUD, timeout=0.05) as ser:
        time.sleep(0.05)
        orig_ack = dsp_ab.send_cmd(ser, "?")
        if orig_ack is None:
            print("[ERROR] Timed out querying initial DSP status '?'")
            return False

        orig_cf = int(orig_ack.get("cf", 0))
        orig_sc = int(orig_ack.get("sc", 0))

        try:
            # Step 1: Baseline (Crossfeed Bypass, Clipper OFF, EQ Reset + Disabled)
            print(f"\n=== EQ Check Step 1: Baseline ({level_dbfs:.1f} dBFS multi-tone, EQ OFF) ===")
            for cmd_fn, cmd_arg in (
                (dsp_ab.send_cmd, "0"),
                (dsp_ab.send_cmd, "x"),
                (dsp_ab.send_line_cmd, "ER"),
                (dsp_ab.send_line_cmd, "E0"),
            ):
                if cmd_fn(ser, cmd_arg) is None:
                    raise RuntimeError(f"Timed out sending baseline command {cmd_arg!r}")

            baseline_db: dict[int, dict[float, tuple[float, float]]] = {}
            for play_rate, fmt, cap_rate in rates:
                sig = _make_multitone(play_rate, dur_s, tones, level_dbfs)
                rec = play_and_record(playback_dev, capture_dev, fmt, play_rate, sig, cap_rate)
                s0, s1 = find_active_region(rec, cap_rate, dur_s)
                per_tone: dict[float, tuple[float, float]] = {}
                for f_hz in tones:
                    l_db = measure_tone_bin_db(rec[s0:s1, 0], cap_rate, f_hz)
                    r_db = measure_tone_bin_db(rec[s0:s1, 1], cap_rate, f_hz)
                    per_tone[f_hz] = (l_db, r_db)
                baseline_db[play_rate] = per_tone
                summary_str = ", ".join(
                    f"{f_hz:.0f}Hz=({per_tone[f_hz][0]:.2f}/{per_tone[f_hz][1]:.2f})"
                    for f_hz in tones
                )
                print(f"  {play_rate} Hz {fmt} baseline L/R dBFS: {summary_str}")

            # Step 2: 3-band reference EQ vs analytical Cytomic SVF + 48k/96k parity
            print("\n=== EQ Check Step 2: 3-Band Reference EQ vs Analytical Cytomic SVF ===")
            ack_eq = _send_eq_profile(ser, -60, ref_bands_cmd)
            print(f"  Device ack: {dsp_ab.format_ack_status(ack_eq)}")

            delta_avg_by_rate: dict[int, dict[float, float]] = {}
            for play_rate, fmt, cap_rate in rates:
                sig = _make_multitone(play_rate, dur_s, tones, level_dbfs)
                rec = play_and_record(playback_dev, capture_dev, fmt, play_rate, sig, cap_rate)
                s0, s1 = find_active_region(rec, cap_rate, dur_s)
                expected_arr = svf_mag_db(tones, float(play_rate), ref_preamp_db, ref_bands_svf)
                delta_avg_by_rate[play_rate] = {}
                print(f"  {play_rate} Hz {fmt}:")
                for f_hz, exp_db in zip(tones, expected_arr):
                    eq_l = measure_tone_bin_db(rec[s0:s1, 0], cap_rate, f_hz)
                    eq_r = measure_tone_bin_db(rec[s0:s1, 1], cap_rate, f_hz)
                    base_l, base_r = baseline_db[play_rate][f_hz]
                    delta_l = eq_l - base_l
                    delta_r = eq_r - base_r
                    delta_avg = 0.5 * (delta_l + delta_r)
                    delta_avg_by_rate[play_rate][f_hz] = delta_avg
                    err_l = delta_l - float(exp_db)
                    err_r = delta_r - float(exp_db)
                    ok_tone = (abs(err_l) <= 0.5) and (abs(err_r) <= 0.5)
                    all_ok &= ok_tone
                    print(
                        f"    {f_hz:6.1f} Hz: L={delta_l:+6.2f} dB (err={err_l:+.2f}), "
                        f"R={delta_r:+6.2f} dB (err={err_r:+.2f}), "
                        f"expected={float(exp_db):+6.2f} dB -> {'PASS' if ok_tone else 'FAIL'}"
                    )

            print("  48k/96k parity (<= 0.30 dB):")
            for f_hz in tones:
                parity_diff = abs(delta_avg_by_rate[96000][f_hz] - delta_avg_by_rate[48000][f_hz])
                ok_parity = parity_diff <= 0.3
                all_ok &= ok_parity
                print(
                    f"    {f_hz:6.1f} Hz: |{delta_avg_by_rate[96000][f_hz]:+.2f} - "
                    f"{delta_avg_by_rate[48000][f_hz]:+.2f}| = {parity_diff:.3f} dB "
                    f"-> {'PASS' if ok_parity else 'FAIL'}"
                )

            # Step 3: Worst-case 10-band EQ + ITD Preset 4 + Soft Clipper ON CPU headroom check
            print("\n=== EQ Check Step 3: 10-Band EQ + ITD Preset 4 + SoftClipper ON (96 kHz, 2.5 s) ===")
            full_10_bands = [
                (0, 2, 80, 71, 30),
                (1, 1, 160, 120, -20),
                (2, 1, 320, 141, 15),
                (3, 1, 640, 150, -15),
                (4, 1, 1250, 141, 25),
                (5, 1, 2500, 160, -20),
                (6, 1, 5000, 141, 20),
                (7, 3, 8000, 71, -30),
                (8, 4, 18000, 71, 0),
                (9, 5, 25, 71, 0),
            ]
            ack_10 = _send_eq_profile(ser, -40, full_10_bands)
            if dsp_ab.send_cmd(ser, "4") is None:
                raise RuntimeError("Timed out setting ITD Preset 4 ('4')")
            ack_full = dsp_ab.send_cmd(ser, "s")
            if ack_full is None:
                raise RuntimeError("Timed out enabling Soft Clipper ('s')")
            print(f"  Active DSP config: {dsp_ab.format_ack_status(ack_full)} (nb={ack_10.get('nb')})")

            sig_stress = _make_multitone(96000, 2.5, tones, level_dbfs)
            raw_stress = encode_pcm(sig_stress, "S24_3LE")
            stream_samples: list[dict[str, Any]] = []
            with tempfile.NamedTemporaryFile(suffix=".raw") as tmp_raw:
                tmp_raw.write(raw_stress)
                tmp_raw.flush()
                ser.reset_input_buffer()
                aplay_proc = subprocess.Popen(
                    ["aplay", "-D", playback_dev, "-f", "S24_3LE", "-c", "2", "-r", "96000", "-t", "raw", tmp_raw.name],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.PIPE,
                    text=True,
                )
                try:
                    t_start = time.monotonic()
                    while aplay_proc.poll() is None:
                        elapsed = time.monotonic() - t_start
                        raw_line = ser.readline()
                        if not raw_line:
                            continue
                        text = raw_line.decode("utf-8", errors="ignore").strip()
                        if not (text.startswith("{") and text.endswith("}")):
                            continue
                        try:
                            frame = json.loads(text)
                        except json.JSONDecodeError:
                            continue
                        if (
                            isinstance(frame, dict)
                            and frame.get("stream") == 1
                            and 0.5 <= elapsed <= 2.0
                        ):
                            stream_samples.append(frame)
                finally:
                    aplay_proc.wait(timeout=10.0)

            if len(stream_samples) < 2:
                print(f"  [FAIL] Insufficient steady-state telemetry frames ({len(stream_samples)}) during 10-band stress run")
                all_ok = False
            else:
                t_first = stream_samples[0]
                t_last = stream_samples[-1]
                dma_cyc = max(int(s.get("dma_cyc", 0)) for s in stream_samples)
                isr_cyc = max(int(s.get("isr_cyc", 0)) for s in stream_samples)
                usb_cyc = max(int(s.get("usb_cyc", 0)) for s in stream_samples)
                stk_used = max(int(s.get("stk_used", 0)) for s in stream_samples)
                urun_delta = int(t_last.get("urun", 0)) - int(t_first.get("urun", 0))
                ok_cyc = dma_cyc < 60000
                ok_urun = urun_delta == 0
                ok_load = ok_cyc and ok_urun
                all_ok &= ok_load
                print(
                    f"  Telemetry ({len(stream_samples)} steady-state frames): "
                    f"dma_cyc={dma_cyc} (< 60000), isr_cyc={isr_cyc}, "
                    f"usb_cyc={usb_cyc}, stk_used={stk_used}, urun_delta={urun_delta} (== 0) "
                    f"-> {'PASS' if ok_load else 'FAIL'}"
                )
        finally:
            dsp_ab.send_line_cmd(ser, "ER")
            dsp_ab.send_line_cmd(ser, "E0")
            cf_cmd = str(orig_cf) if 0 <= orig_cf <= 4 else "0"
            dsp_ab.send_cmd(ser, cf_cmd)
            dsp_ab.send_cmd(ser, "s" if orig_sc == 1 else "x")

    return all_ok


def run_dsp_check(
    playback_dev: str,
    capture_dev: str,
    level_dbfs: float,
    telem_before: dict[str, Any] | None,
) -> bool:
    """Verifies DSP crossfeed selectivity/parity (Part A) and soft-clipper knee (Part B)."""
    all_ok = True
    ser: Any = None
    orig_cf = 0
    orig_sc = 0
    orig_eq = 0

    if serial is not None and hil_utils is not None and dsp_ab is not None:
        try:
            port = hil_utils.detect_stlink_serial_port()
            ser = serial.Serial(port, hil_utils.DEFAULT_BAUD, timeout=0.05)
            time.sleep(0.05)
            orig_ack = dsp_ab.send_cmd(ser, "?")
            if orig_ack is not None:
                orig_cf = int(orig_ack.get("cf", 0))
                orig_sc = int(orig_ack.get("sc", 0))
                orig_eq = int(orig_ack.get("eq", 0))
            dsp_ab.send_line_cmd(ser, "E0")
            dsp_ab.send_cmd(ser, "1")
            ack_on = dsp_ab.send_cmd(ser, "s")
            if ack_on is not None:
                print(f"  DSP check active config: {dsp_ab.format_ack_status(ack_on)}")
        except Exception as exc:
            print(f"  [WARN] Could not configure DSP via ST-LINK ({exc}); testing current state.")
            if ser is not None:
                ser.close()
                ser = None

    try:
        return _run_dsp_check_body(playback_dev, capture_dev, level_dbfs, telem_before, all_ok)
    finally:
        if ser is not None:
            try:
                cf_cmd = str(orig_cf) if 0 <= orig_cf <= 4 else "0"
                dsp_ab.send_cmd(ser, cf_cmd)
                dsp_ab.send_cmd(ser, "s" if orig_sc == 1 else "x")
                dsp_ab.send_line_cmd(ser, "E1" if orig_eq == 1 else "E0")
            finally:
                ser.close()


def _run_dsp_check_body(
    playback_dev: str,
    capture_dev: str,
    level_dbfs: float,
    telem_before: dict[str, Any] | None,
    all_ok: bool,
) -> bool:

    # Part A: Crossfeed selectivity & 48k/96k parity
    print(f"\n=== DSP Check Part A: Crossfeed Selectivity & 48k/96k Parity ({level_dbfs:.1f} dBFS) ===")
    amp_a = 10.0 ** (level_dbfs / 20.0)
    dur_a_s = 2.0
    bleed_100hz_by_rate: dict[int, float] = {}

    for play_rate, fmt, cap_rate in ((96000, "S24_3LE", 96000), (48000, "S24_3LE", 48000)):
        n_a = int(play_rate * dur_a_s)
        t_a = np.arange(n_a, dtype=np.float64) / play_rate
        zeros_a = np.zeros(n_a, dtype=np.float64)
        bleed_by_freq: dict[float, float] = {}

        for freq_hz in (100.0, 8000.0):
            l_sig = apply_fade_1d(amp_a * np.sin(2.0 * math.pi * freq_hz * t_a), play_rate)
            wf_lr = np.column_stack((l_sig, zeros_a))
            rec = play_and_record(playback_dev, capture_dev, fmt, play_rate, wf_lr, cap_rate)
            s0, s1 = find_active_region(rec, cap_rate, dur_a_s)
            l_db = measure_tone_bin_db(rec[s0:s1, 0], cap_rate, freq_hz)
            r_db = measure_tone_bin_db(rec[s0:s1, 1], cap_rate, freq_hz)
            bleed_db = r_db - l_db
            bleed_by_freq[freq_hz] = bleed_db
            print(
                f"  {play_rate} Hz {fmt} L-only {freq_hz:6.1f} Hz: "
                f"L={l_db:6.2f} dBFS, R={r_db:6.2f} dBFS, bleed={bleed_db:+6.2f} dB"
            )

        bleed_100 = bleed_by_freq[100.0]
        bleed_8k = bleed_by_freq[8000.0]
        bleed_100hz_by_rate[play_rate] = bleed_100
        sel_db = bleed_100 - bleed_8k
        ok_range = -14.0 <= bleed_100 <= -2.0
        ok_sel = sel_db >= 10.0
        all_ok &= ok_range and ok_sel
        print(
            f"  {play_rate} Hz summary: bleed_100hz={bleed_100:+.2f} dB ([-14.0, -2.0] -> "
            f"{'PASS' if ok_range else 'FAIL'}), selectivity(100Hz-8kHz)={sel_db:+.2f} dB (>= 10.0 -> "
            f"{'PASS' if ok_sel else 'FAIL'})"
        )

    parity_diff = abs(bleed_100hz_by_rate[96000] - bleed_100hz_by_rate[48000])
    ok_parity = parity_diff <= 0.5
    all_ok &= ok_parity
    print(
        f"  48k/96k parity: |{bleed_100hz_by_rate[96000]:+.2f} - {bleed_100hz_by_rate[48000]:+.2f}| = "
        f"{parity_diff:.3f} dB (<= 0.50 -> {'PASS' if ok_parity else 'FAIL'})"
    )

    # Part B: Soft-clipper linearity vs. knee compression (96 kHz S24_3LE)
    print("\n=== DSP Check Part B: Soft-Clipper Linearity vs. Knee Compression (96 kHz S24_3LE) ===")
    if telem_before is not None:
        vol = telem_before.get("vol", 255)
        if vol is not None and vol <= 55:
            print(
                f"  [WARN] DAC volume (vol={vol} <= 55) is near unity; "
                "ALC892 Line-In may clip before the soft clipper!"
            )

    dur_b_s = 3.0
    low_dbfs = -12.0
    high_dbfs = -0.2
    amp_low = 10.0 ** (low_dbfs / 20.0)
    amp_high = 10.0 ** (high_dbfs / 20.0)

    sig_low = make_sine(96000, dur_b_s, amp_low, 997.0, amp_low, 997.0)
    rec_low = play_and_record(playback_dev, capture_dev, "S24_3LE", 96000, sig_low, 96000)
    s0_l, s1_l = find_active_region(rec_low, 96000, dur_b_s)
    seg_low = rec_low[s0_l:s1_l]

    sig_high = make_sine(96000, dur_b_s, amp_high, 997.0, amp_high, 997.0)
    rec_high = play_and_record(playback_dev, capture_dev, "S24_3LE", 96000, sig_high, 96000)
    s0_h, s1_h = find_active_region(rec_high, 96000, dur_b_s)
    seg_high = rec_high[s0_h:s1_h]

    for ch, name in enumerate(("L", "R")):
        m_low = analyze_tone(seg_low[:, ch], 96000, 997.0)
        m_high = analyze_tone(seg_high[:, ch], 96000, 997.0)

        low_fund_db = float(m_low["fund_rms_dbfs"])
        high_fund_db = float(m_high["fund_rms_dbfs"])
        expected_high_db = low_fund_db + (high_dbfs - low_dbfs)
        gain_drop_db = expected_high_db - high_fund_db
        h2_high = float(m_high["h2_db"])
        h3_high = float(m_high["h3_db"])
        h3_low = float(m_low["h3_db"])

        ok_low = (m_low["thd_db"] < -68.0) and (m_low["glitches_10ms"] == 0)
        ok_drop = 0.02 <= gain_drop_db <= 0.15
        ok_h3 = (
            (-52.0 <= h3_high <= -42.0)
            and ((h3_high - h3_low) >= 20.0)
            and ((h3_high - h2_high) >= 15.0)
        )
        ok_high = ok_drop and ok_h3 and (m_high["glitches_10ms"] == 0)
        all_ok &= ok_low and ok_high

        print(
            f"  {name} below-knee ({low_dbfs:.1f} dBFS): fund={low_fund_db:.2f} dBFS, "
            f"THD={m_low['thd_db']:.2f} dB ({m_low['thd_pct']:.4f}%, H2={m_low['h2_db']:.1f}, "
            f"H3={m_low['h3_db']:.1f}), pk={m_low['peak_dbfs']:.2f} dBFS, clip={m_low['clipped']}, "
            f"glitches={m_low['glitches_10ms']} -> {'PASS' if ok_low else 'FAIL'}"
        )
        print(
            f"  {name} above-knee ({high_dbfs:.1f} dBFS): fund={high_fund_db:.2f} dBFS "
            f"(expected={expected_high_db:.2f} dBFS, gain_drop={gain_drop_db:+.3f} dB [0.02, 0.15]), "
            f"THD={m_high['thd_db']:.2f} dB ({m_high['thd_pct']:.4f}%, H2={h2_high:.1f}, "
            f"H3={h3_high:.1f} [-52, -42], dH3={h3_high - h3_low:+.1f} >= 20, "
            f"H3-H2={h3_high - h2_high:+.1f} >= 15), "
            f"pk={m_high['peak_dbfs']:.2f} dBFS, clip={m_high['clipped']}, "
            f"glitches={m_high['glitches_10ms']} -> {'PASS' if ok_high else 'FAIL'}"
        )

    return all_ok


def main() -> int:
    args = parse_args()
    cap_card = str(args.capture_card)
    cap_dev = f"hw:{cap_card},{args.capture_device}"
    level_dbfs = float(args.level_dbfs)
    ccif_tone_dbfs = level_dbfs - 6.0

    play_card, play_dev = find_clak2_playback()
    print(f"CLAK2 playback: {play_dev} (card {play_card}), Capture: {cap_dev} (level={level_dbfs:.1f} dBFS)")

    pcm_info = run_cmd(["amixer", "-c", play_card, "sget", "PCM"]).stdout
    if "[off]" in pcm_info:
        raise RuntimeError(f"CLAK2 PCM is muted:\n{pcm_info}")

    orig_line_boost = get_amixer_pair(cap_card, "Line Boost")
    orig_capture = get_amixer_pair(cap_card, "Capture,0")
    print(f"Saved card {cap_card} mixer: Line Boost={orig_line_boost}, Capture,0={orig_capture}")

    severe_issue = False
    try:
        run_cmd(["amixer", "-c", cap_card, "sset", "Input Source,0", "Line"])
        line_boost = 0
        cap_gain = 16
        run_cmd(["amixer", "-c", cap_card, "sset", "Line Boost", f"{line_boost}"])
        run_cmd(["amixer", "-c", cap_card, "sset", "Capture,0", f"{cap_gain}", "cap"])

        telem_before = read_telemetry()
        if telem_before:
            print(f"Telemetry before: {json.dumps(telem_before)}")
        else:
            print("Telemetry before: unavailable (ST-LINK/LPUART1 disconnected)")

        # 1. Gain calibration
        print(f"\n=== 1. Capture Gain Calibration ({level_dbfs:.1f} dBFS 997 Hz @ 96 kHz) ===")
        amp_test = 10.0 ** (level_dbfs / 20.0)
        cal_sig = make_sine(96000, 1.5, amp_test, 997.0, amp_test, 997.0)
        for _ in range(8):
            rec_cal = play_and_record(play_dev, cap_dev, "S24_3LE", 96000, cal_sig, 96000)
            s0, s1 = find_active_region(rec_cal, 96000, 1.5)
            pk_l = dbfs(float(np.max(np.abs(rec_cal[s0:s1, 0]))))
            pk_r = dbfs(float(np.max(np.abs(rec_cal[s0:s1, 1]))))
            pk_max = max(pk_l, pk_r)
            clips = int(np.sum(np.abs(rec_cal[s0:s1]) >= 0.999))
            print(
                f"  Line Boost={line_boost} ({get_amixer_db(cap_card, 'Line Boost')}), "
                f"Capture,0={cap_gain} ({get_amixer_db(cap_card, 'Capture,0')}): "
                f"peak L={pk_l:.2f} dBFS, R={pk_r:.2f} dBFS, clip={clips}"
            )
            if pk_max < -60.0:
                print("[ERROR] Captured audio is silence (< -60 dBFS)!")
                return 2
            if clips == 0 and -7.0 <= pk_max <= -3.5:
                break
            if clips > 0 and cap_gain == 0:
                print("[ERROR] Line-In clips even at Line Boost=0, Capture,0=0 (-16 dB); lower --level-dbfs.")
                return 4
            if pk_max < -10.0 and cap_gain == 46 and line_boost < 3:
                line_boost += 1
                cap_gain = 16
                run_cmd(["amixer", "-c", cap_card, "sset", "Line Boost", f"{line_boost}"])
                run_cmd(["amixer", "-c", cap_card, "sset", "Capture,0", f"{cap_gain}", "cap"])
                continue
            delta_db = -5.0 - pk_max
            new_gain = int(max(0, min(46, round(cap_gain + delta_db))))
            if new_gain == cap_gain:
                break
            cap_gain = new_gain
            run_cmd(["amixer", "-c", cap_card, "sset", "Capture,0", f"{cap_gain}", "cap"])

        if args.dsp_check:
            dsp_ok = run_dsp_check(play_dev, cap_dev, level_dbfs, telem_before)
            telem_after = read_telemetry()
            if telem_after:
                print("\n=== Telemetry After (--dsp-check) ===")
                print(
                    f"  dma_cyc={telem_after.get('dma_cyc')} "
                    f"isr_cyc={telem_after.get('isr_cyc')} "
                    f"usb_cyc={telem_after.get('usb_cyc')} "
                    f"stk_used={telem_after.get('stk_used')}"
                )
            else:
                print("\n=== Telemetry After (--dsp-check): unavailable (ST-LINK/LPUART1 disconnected) ===")
            print(f"\n=== DSP CHECK {'PASSED' if dsp_ok else 'FAILED'} ===")
            return 0 if dsp_ok else 3

        if args.eq_check:
            eq_ok = run_eq_check(play_dev, cap_dev, level_dbfs, telem_before)
            print(f"\n=== EQ CHECK {'PASSED' if eq_ok else 'FAILED'} ===")
            return 0 if eq_ok else 3

        # Time-sequenced L/R check (runs in both --lr-only and full modes)
        print(f"\n=== 2. Time-Sequenced L/R Channel Routing ({level_dbfs:.1f} dBFS) ===")
        if not run_lr_sequence(play_dev, cap_dev, amp_test):
            severe_issue = True

        if args.lr_only:
            print(f"\n=== L/R SEQUENCE {'PASSED' if not severe_issue else 'FAILED'} ===")
            return 0 if not severe_issue else 3

        # 3. Calibrated silence noise floor
        print(
            f"\n=== 3. Silence Noise Floor @ Calibrated Gain "
            f"(Line Boost={get_amixer_db(cap_card, 'Line Boost')}, "
            f"Capture,0={get_amixer_db(cap_card, 'Capture,0')}) ==="
        )
        sil = np.zeros((int(96000 * 2.5), 2), dtype=np.float64)
        rec_sil = play_and_record(play_dev, cap_dev, "S24_3LE", 96000, sil, 96000)
        mid = rec_sil[int(0.5 * 96000) : int(2.4 * 96000)]
        for ch, name in enumerate(("L", "R")):
            sm = analyze_silence(mid[:, ch], 96000)
            print(
                f"  {name}: rms(20-20k)={sm['rms_20_20k']:.2f} dBFS | A-wt={sm['rms_a']:.2f} dBFS | "
                f"SOF-notched={sm['rms_no_sof']:.2f} dBFS | pk={sm['peak']:.2f} | dc={sm['dc_dbfs']:.2f} | "
                f"SOF(1k/2k/3k)={sm['sof_1k']:.1f}/{sm['sof_2k']:.1f}/{sm['sof_3k']:.1f} dBFS"
            )

        # 4. Crosstalk & dual-tone identity
        print(f"\n=== 4. Crosstalk & Dual-Tone Identity (96 kHz S24_3LE, {level_dbfs:.1f} dBFS) ===")
        l_only = make_sine(96000, 2.0, amp_test, 997.0, 0.0, 997.0)
        rec_l = play_and_record(play_dev, cap_dev, "S24_3LE", 96000, l_only, 96000)
        s0, s1 = find_active_region(rec_l, 96000, 2.0)
        l_pk = dbfs(float(np.max(np.abs(rec_l[s0:s1, 0]))))
        l_rms = dbfs(float(np.sqrt(np.mean(rec_l[s0:s1, 0] ** 2))))
        r_xt_rms = dbfs(float(np.sqrt(np.mean((rec_l[s0:s1, 1] - np.mean(rec_l[s0:s1, 1])) ** 2))))
        print(f"  L-only 997 Hz : L peak={l_pk:.2f} dBFS (rms={l_rms:.2f}), R leakage={r_xt_rms:.2f} dBFS (rel={r_xt_rms - l_rms:.2f} dB)")

        r_only = make_sine(96000, 2.0, 0.0, 1993.0, amp_test, 1993.0)
        rec_r = play_and_record(play_dev, cap_dev, "S24_3LE", 96000, r_only, 96000)
        s0, s1 = find_active_region(rec_r, 96000, 2.0)
        r_pk = dbfs(float(np.max(np.abs(rec_r[s0:s1, 1]))))
        r_rms = dbfs(float(np.sqrt(np.mean(rec_r[s0:s1, 1] ** 2))))
        l_xt_rms = dbfs(float(np.sqrt(np.mean((rec_r[s0:s1, 0] - np.mean(rec_r[s0:s1, 0])) ** 2))))
        print(f"  R-only 1993 Hz: R peak={r_pk:.2f} dBFS (rms={r_rms:.2f}), L leakage={l_xt_rms:.2f} dBFS (rel={l_xt_rms - r_rms:.2f} dB)")

        dual = make_sine(96000, 2.0, amp_test, 997.0, amp_test, 1993.0)
        rec_d = play_and_record(play_dev, cap_dev, "S24_3LE", 96000, dual, 96000)
        s0, s1 = find_active_region(rec_d, 96000, 2.0)
        fl, _ = dominant_freq(rec_d[s0:s1, 0], 96000)
        fr, _ = dominant_freq(rec_d[s0:s1, 1], 96000)
        swapped = not (abs(fl - 997.0) < 5.0 and abs(fr - 1993.0) < 5.0)
        print(f"  Dual L=997/R=1993: measured L={fl:.2f} Hz, R={fr:.2f} Hz ({'SWAP!' if swapped else 'OK'})")
        if swapped:
            severe_issue = True

        # 5. Spectral purity, phase skew & glitch detection
        print(f"\n=== 5. Spectral Purity, Phase Skew & Glitch Detection (4.0 s, 997 Hz @ {level_dbfs:.1f} dBFS) ===")
        for play_rate, fmt, cap_rate in USB_MODES:
            sig = make_sine(play_rate, 4.0, amp_test, 997.0, amp_test, 997.0)
            rec = play_and_record(play_dev, cap_dev, fmt, play_rate, sig, cap_rate)
            s0, s1 = find_active_region(rec, cap_rate, 4.0)
            seg = rec[s0:s1]
            print(f"\n  Mode: {play_rate} Hz {fmt} (window={(s1-s0)/cap_rate:.2f} s, {s1-s0} samples)")
            ch_res = []
            for ch, name in enumerate(("L", "R")):
                m = analyze_tone(seg[:, ch], cap_rate, 997.0)
                ch_res.append(m)
                print(
                    f"    {name}: f={m['f_fit']:.5f} Hz ({m['ppm']:+.2f} ppm) pk={m['peak_dbfs']:.2f} clip={m['clipped']} "
                    f"THD={m['thd_db']:.2f} dB ({m['thd_pct']:.4f}%, H2={m['h2_db']:.1f}, H3={m['h3_db']:.1f})\n"
                    f"       SINAD={m['sinad_db']:.2f} dB (SOF-notched={m['sinad_no_sof_db']:.2f} dB) | "
                    f"SFDR={m['sfdr_db']:.2f} dB (@{m['spur_freq']:.0f} Hz), SOF-notched={m['sfdr_no_sof_db']:.2f} dB (@{m['spur_no_sof_freq']:.0f} Hz)\n"
                    f"       res_rms={m['res_rms_dbfs']:.2f} res_pk={m['res_peak_dbfs']:.2f} crest={m['res_crest']:.2f} "
                    f"glitches={m['glitches_10ms']} (max_blk={m['max_block_rel_db']:+.1f} dB)"
                )
                if m["thd_db"] > -60.0 or m["glitches_10ms"] > 0 or abs(m["ppm"]) > 500.0:
                    severe_issue = True
            dphi_deg = wrap_angle_deg(ch_res[1]["phase_rad"] - ch_res[0]["phase_rad"])
            dt_us = (dphi_deg / 360.0) / 997.0 * 1e6
            dt_samp = dt_us * 1e-6 * cap_rate
            print(f"    L-R skew: {dphi_deg:+.3f} deg ({dt_us:+.2f} us / {dt_samp:+.3f} samples)")

        # 6. CCIF 19 kHz + 20 kHz twin-tone IMD
        print(f"\n=== 6. CCIF Twin-Tone IMD (19 kHz + 20 kHz @ {ccif_tone_dbfs:.1f} dBFS each, 96 kHz S24_3LE) ===")
        n_imd = int(96000 * 3.0)
        t_imd = np.arange(n_imd, dtype=np.float64) / 96000.0
        amp_imd = 10.0 ** (ccif_tone_dbfs / 20.0)
        imd_wave = amp_imd * (np.sin(2.0 * math.pi * 19000.0 * t_imd) + np.sin(2.0 * math.pi * 20000.0 * t_imd))
        imd_sig = apply_fade(np.column_stack((imd_wave, imd_wave)), 96000)
        rec_imd = play_and_record(play_dev, cap_dev, "S24_3LE", 96000, imd_sig, 96000)
        s0, s1 = find_active_region(rec_imd, 96000, 3.0)
        seg_imd = rec_imd[s0:s1]
        win_imd = signal.windows.blackmanharris(seg_imd.shape[0])
        cg_imd = np.sum(win_imd) / 2.0
        freqs_imd = np.fft.rfftfreq(seg_imd.shape[0], 1.0 / 96000.0)
        for ch, name in enumerate(("L", "R")):
            spec = np.abs(np.fft.rfft((seg_imd[:, ch] - np.mean(seg_imd[:, ch])) * win_imd)) / cg_imd

            def pk_near(ft: float, hw: float = 5.0) -> float:
                mk = (freqs_imd >= ft - hw) & (freqs_imd <= ft + hw)
                return dbfs(float(np.max(spec[mk])))

            f19 = float(freqs_imd[(freqs_imd >= 18980) & (freqs_imd <= 19020)][np.argmax(spec[(freqs_imd >= 18980) & (freqs_imd <= 19020)])])
            f20 = float(freqs_imd[(freqs_imd >= 19980) & (freqs_imd <= 20020)][np.argmax(spec[(freqs_imd >= 19980) & (freqs_imd <= 20020)])])
            p19 = pk_near(f19)
            p20 = pk_near(f20)
            ref = 0.5 * (p19 + p20)
            d2 = pk_near(f20 - f19)
            d3_lo = pk_near(2.0 * f19 - f20)
            d3_hi = pk_near(2.0 * f20 - f19)
            print(
                f"  {name}: f19={p19:.2f} dBFS, f20={p20:.2f} dBFS | "
                f"D2(1k)={d2 - ref:+.2f} dBc | D3(18k)={d3_lo - ref:+.2f} dBc, D3(21k)={d3_hi - ref:+.2f} dBc"
            )

        # 7. Multi-tone frequency response (96 kHz S24_3LE)
        print("\n=== 7. Multi-Tone Frequency Response (96 kHz S24_3LE, -24 dBFS/tone) ===")
        tones = [43.0, 101.0, 401.0, 997.0, 3001.0, 9973.0, 18013.0, 24007.0, 35023.0]
        rng = np.random.default_rng(12345)
        phases = rng.uniform(0.0, 2.0 * math.pi, size=len(tones))
        n_mt = int(96000 * 3.0)
        t_mt = np.arange(n_mt, dtype=np.float64) / 96000.0
        amp_mt = 10.0 ** (-24.0 / 20.0)
        mt_wave = np.zeros(n_mt, dtype=np.float64)
        for f, ph in zip(tones, phases):
            mt_wave += amp_mt * np.sin(2.0 * math.pi * f * t_mt + ph)
        mt_sig = apply_fade(np.column_stack((mt_wave, mt_wave)), 96000)
        rec_mt = play_and_record(play_dev, cap_dev, "S24_3LE", 96000, mt_sig, 96000)
        s0, s1 = find_active_region(rec_mt, 96000, 3.0)
        seg_mt = rec_mt[s0:s1]
        win_mt = signal.windows.blackmanharris(seg_mt.shape[0])
        cg_mt = np.sum(win_mt) / 2.0
        freqs_mt = np.fft.rfftfreq(seg_mt.shape[0], 1.0 / 96000.0)
        spec_l = np.abs(np.fft.rfft((seg_mt[:, 0] - np.mean(seg_mt[:, 0])) * win_mt)) / cg_mt
        spec_r = np.abs(np.fft.rfft((seg_mt[:, 1] - np.mean(seg_mt[:, 1])) * win_mt)) / cg_mt

        def tone_level(spec_arr: np.ndarray, f_target: float) -> float:
            mask = (freqs_mt >= f_target - 5.0) & (freqs_mt <= f_target + 5.0)
            return dbfs(float(np.max(spec_arr[mask])))

        ref_l = tone_level(spec_l, 997.0)
        ref_r = tone_level(spec_r, 997.0)
        print(f"  Ref 997 Hz: L={ref_l:.2f} dBFS, R={ref_r:.2f} dBFS")
        for f in tones:
            lv_l = tone_level(spec_l, f) - ref_l
            lv_r = tone_level(spec_r, f) - ref_r
            print(f"  {f:8.1f} Hz : L={lv_l:+6.2f} dB, R={lv_r:+6.2f} dB")

        # 8. Telemetry after
        telem_after = read_telemetry()
        if telem_after:
            print("\n=== 8. Telemetry After ===")
            print(f"  {json.dumps(telem_after)}")
            if telem_before:
                urun_delta = telem_after.get("urun", 0) - telem_before.get("urun", 0)
                print(
                    f"  urun_delta={urun_delta} dma_err={telem_after.get('dma_err')} "
                    f"sai_err={telem_after.get('sai_err')} flt={telem_after.get('flt')} "
                    f"vol={telem_after.get('vol')} dma_max={telem_after.get('dma_cyc')} "
                    f"usb_max={telem_after.get('usb_cyc')}"
                )
        else:
            print("\n=== 8. Telemetry After: unavailable (ST-LINK/LPUART1 disconnected) ===")

        if severe_issue:
            print("\n[WARN] Severe issue flagged during loopback test!")
            return 3
        print("\n=== LOOPBACK SUITE PASSED ===")
        return 0
    finally:
        print(f"\nRestoring card {cap_card} mixer: Line Boost={orig_line_boost}, Capture,0={orig_capture}")
        run_cmd(
            ["amixer", "-c", cap_card, "sset", "Line Boost", f"{orig_line_boost[0]},{orig_line_boost[1]}"],
            check=False,
        )
        run_cmd(
            ["amixer", "-c", cap_card, "sset", "Capture,0", f"{orig_capture[0]},{orig_capture[1]}", "cap"],
            check=False,
        )


if __name__ == "__main__":
    raise SystemExit(main())

// @ts-check
/**
 * Interactive HTML5 Canvas Bode plot for the 10-band Cytomic/ZDF SVF EQ.
 *
 * Features:
 * - ResizeObserver-backed HiDPI canvas rendering
 * - Drag handles to adjust frequency and gain
 * - Mouse wheel on a hovered/dragged handle to adjust Q (1.05× / ÷1.05 step, min ±0.01)
 * - Escape key cancels an in-progress drag and restores the pre-drag band
 * - Dimmed curve and handles when EQ is bypassed
 */

import { BAND_COLORS, BOUNDS, FILTER_TYPES, NUM_BANDS, clamp } from "./protocol.js";
import { evalCascadeDbAtFreq, sampleCascadeResponse } from "./svf_math.js";

const PLOT = Object.freeze({
  padL: 48,
  padR: 18,
  padT: 16,
  padB: 28,
  minFreq: 20,
  maxFreq: 20000,
  minDb: -24,
  maxDb: 12,
});

const FREQ_TICKS = [20, 30, 50, 100, 200, 300, 500, 1000, 2000, 3000, 5000, 10000, 20000];
const MAJOR_FREQ_LABELS = new Set([20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000]);
const DEFAULT_READOUT =
  "Hover plot for frequency & magnitude · Drag dots to edit · Wheel to adjust Q";

function freqToX(freq, plotW) {
  const t =
    Math.log10(clamp(freq, PLOT.minFreq, PLOT.maxFreq) / PLOT.minFreq) /
    Math.log10(PLOT.maxFreq / PLOT.minFreq);
  return PLOT.padL + t * plotW;
}

function xToFreq(x, plotW) {
  const t = clamp((x - PLOT.padL) / plotW, 0, 1);
  return PLOT.minFreq * (PLOT.maxFreq / PLOT.minFreq) ** t;
}

function dbToY(db, plotH) {
  const t = (PLOT.maxDb - clamp(db, PLOT.minDb, PLOT.maxDb)) / (PLOT.maxDb - PLOT.minDb);
  return PLOT.padT + t * plotH;
}

function yToDb(y, plotH) {
  const t = clamp((y - PLOT.padT) / plotH, 0, 1);
  return PLOT.maxDb - t * (PLOT.maxDb - PLOT.minDb);
}

/** Interactive HTML5 Canvas Bode plot for the 10-band SVF EQ. */
export class BodePlot {
  /**
   * @param {HTMLCanvasElement} canvas
   * @param {HTMLElement | null} readoutEl
   * @param {{ onBandEdit?: (bandIdx: number, patch: Partial<import("./protocol.js").EqBand>) => void, onBandCommit?: (bandIdx: number) => void }} [options]
   */
  constructor(
    canvas,
    readoutEl,
    { onBandEdit = () => {}, onBandCommit = () => {} } = {},
  ) {
    this.canvas = canvas;
    this.readoutEl = readoutEl;
    this.onBandEdit = onBandEdit;
    this.onBandCommit = onBandCommit;

    this.config = null;
    this.sampleRateHz = 48000;
    this.hoverFreq = null;
    this.hoverBand = -1;
    this.dragBand = -1;
    this.dragOrigin = null;
    this.dragPointerId = null;
    this._cachedCoeffs = null;

    this._onPointerDown = this.#handlePointerDown.bind(this);
    this._onPointerMove = this.#handlePointerMove.bind(this);
    this._onPointerUp = this.#handlePointerUp.bind(this);
    this._onPointerLeave = this.#handlePointerLeave.bind(this);
    this._onWheel = this.#handleWheel.bind(this);
    this._onKeyDown = this.#handleKeyDown.bind(this);
    this._onResize = () => this.draw();

    canvas.addEventListener("pointerdown", this._onPointerDown);
    canvas.addEventListener("pointermove", this._onPointerMove);
    canvas.addEventListener("pointerup", this._onPointerUp);
    canvas.addEventListener("pointercancel", this._onPointerUp);
    canvas.addEventListener("pointerleave", this._onPointerLeave);
    canvas.addEventListener("wheel", this._onWheel, { passive: false });
    window.addEventListener("keydown", this._onKeyDown);
    window.addEventListener("resize", this._onResize);

    if (typeof globalThis.ResizeObserver === "function") {
      this._resizeObserver = new ResizeObserver(this._onResize);
      this._resizeObserver.observe(canvas.parentElement || canvas);
    } else {
      this._resizeObserver = null;
    }
  }

  /**
   * @param {import("./protocol.js").DspConfig | null} config
   * @param {number} sampleRateHz
   * @returns {void}
   */
  setData(config, sampleRateHz) {
    this.config = config;
    this.sampleRateHz = Number.isFinite(sampleRateHz) && sampleRateHz > 0 ? sampleRateHz : 48000;
    this.draw();
  }

  #getCanvasPos(ev) {
    const rect = this.canvas.getBoundingClientRect();
    return {
      x: ev.clientX - rect.left,
      y: ev.clientY - rect.top,
      plotW: rect.width - PLOT.padL - PLOT.padR,
      plotH: rect.height - PLOT.padT - PLOT.padB,
    };
  }

  #findNearestHandle(x, y, plotW, plotH, maxDist = 18) {
    if (!this.config) return -1;
    let bestIdx = -1;
    let bestDist = maxDist;
    for (let b = 0; b < NUM_BANDS; b += 1) {
      const band = this.config.bands[b];
      if (!band || band.type === 0) continue;
      const meta = FILTER_TYPES[band.type] || FILTER_TYPES[0];
      const bx = freqToX(band.freqHz, plotW);
      const by = dbToY(meta.hasGain ? band.gainDb : 0, plotH);
      const d = Math.hypot(x - bx, y - by);
      if (d < bestDist) {
        bestDist = d;
        bestIdx = b;
      }
    }
    return bestIdx;
  }

  #updateReadout(freq) {
    if (!this.readoutEl || !this.config) return;
    const total = evalCascadeDbAtFreq(this.config, this.sampleRateHz, freq, this._cachedCoeffs);
    const activeBandIdx = this.dragBand !== -1 ? this.dragBand : this.hoverBand;
    let suffix = "";
    if (activeBandIdx !== -1) {
      const b = this.config.bands[activeBandIdx];
      suffix = ` · Band ${activeBandIdx + 1} (Q ${b.q.toFixed(2)})`;
    }
    this.readoutEl.textContent = `${freq} Hz · Response: ${total >= 0 ? "+" : ""}${total.toFixed(2)} dB${suffix}`;
  }

  #handlePointerDown(ev) {
    if (!this.config) return;
    const { x, y, plotW, plotH } = this.#getCanvasPos(ev);
    if (plotW <= 0 || plotH <= 0) return;
    const idx = this.#findNearestHandle(x, y, plotW, plotH);
    if (idx !== -1) {
      this.dragBand = idx;
      this.dragOrigin = { ...this.config.bands[idx] };
      this.dragPointerId = ev.pointerId;
      try {
        this.canvas.setPointerCapture(ev.pointerId);
      } catch {
        // ignore if synthetic pointer
      }
      this.draw();
    }
  }

  #handlePointerMove(ev) {
    if (!this.config) return;
    const { x, y, plotW, plotH } = this.#getCanvasPos(ev);
    if (plotW <= 0 || plotH <= 0) return;
    const freq = Math.round(xToFreq(x, plotW));
    const db = yToDb(y, plotH);

    if (this.dragBand !== -1) {
      const b = this.dragBand;
      const band = this.config.bands[b];
      const meta = FILTER_TYPES[band.type] || FILTER_TYPES[0];
      const patch = { freqHz: clamp(freq, BOUNDS.freqMin, BOUNDS.freqMax) };
      if (meta.hasGain) {
        patch.gainDb = clamp(Math.round(db * 10) / 10, BOUNDS.gainMin, BOUNDS.gainMax);
      }
      this.onBandEdit(b, patch);
    } else {
      this.hoverBand = this.#findNearestHandle(x, y, plotW, plotH);
    }

    if (x >= PLOT.padL && x <= PLOT.padL + plotW && y >= PLOT.padT && y <= PLOT.padT + plotH) {
      this.hoverFreq = freq;
      this.#updateReadout(freq);
    } else {
      this.hoverFreq = null;
    }
    this.draw();
  }

  #handlePointerUp(ev) {
    if (this.dragBand !== -1) {
      const b = this.dragBand;
      this.dragBand = -1;
      this.dragOrigin = null;
      this.dragPointerId = null;
      this.onBandCommit(b);
      this.draw();
    }
    try {
      this.canvas.releasePointerCapture(ev.pointerId);
    } catch {
      // ignore if capture already lost
    }
  }

  #handlePointerLeave() {
    if (this.dragBand === -1) {
      this.hoverFreq = null;
      this.hoverBand = -1;
      if (this.readoutEl) {
        this.readoutEl.textContent = DEFAULT_READOUT;
      }
      this.draw();
    }
  }

  #handleWheel(ev) {
    if (!this.config) return;
    const { x, y, plotW, plotH } = this.#getCanvasPos(ev);
    if (plotW <= 0 || plotH <= 0) return;
    const targetBand =
      this.dragBand !== -1 ? this.dragBand : this.#findNearestHandle(x, y, plotW, plotH, 24);
    if (targetBand === -1) return;

    const band = this.config.bands[targetBand];
    const meta = FILTER_TYPES[band.type] || FILTER_TYPES[0];
    if (!meta.hasQ) return;

    ev.preventDefault();
    const factor = ev.deltaY < 0 ? 1.05 : 1 / 1.05;
    let nextQ = Math.round(band.q * factor * 100) / 100;
    if (nextQ === band.q) {
      nextQ = ev.deltaY < 0 ? band.q + 0.01 : band.q - 0.01;
    }
    nextQ = clamp(Math.round(nextQ * 100) / 100, BOUNDS.qMin, BOUNDS.qMax);
    this.hoverBand = targetBand;
    this.onBandEdit(targetBand, { q: nextQ });
    if (this.hoverFreq !== null) {
      this.#updateReadout(this.hoverFreq);
    }
  }

  #handleKeyDown(ev) {
    if (ev.key !== "Escape" || this.dragBand === -1) return;
    const b = this.dragBand;
    const origin = this.dragOrigin;
    const pid = this.dragPointerId;
    this.dragBand = -1;
    this.dragOrigin = null;
    this.dragPointerId = null;
    if (pid !== null) {
      try {
        this.canvas.releasePointerCapture(pid);
      } catch {
        // ignore if capture already lost
      }
    }
    if (origin) {
      this.onBandEdit(b, origin);
      this.onBandCommit(b);
    }
    this.draw();
  }

  /**
   * @returns {void}
   */
  draw() {
    if (!this.config) return;
    const canvas = this.canvas;
    const rect = canvas.getBoundingClientRect();
    if (rect.width === 0 || rect.height === 0) return;

    const dpr = globalThis.devicePixelRatio || 1;
    const w = Math.round(rect.width * dpr);
    const h = Math.round(rect.height * dpr);
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }

    const ctx = canvas.getContext("2d");
    if (!ctx) return;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);

    const W = rect.width;
    const H = rect.height;
    const plotW = W - PLOT.padL - PLOT.padR;
    const plotH = H - PLOT.padT - PLOT.padB;
    if (plotW <= 0 || plotH <= 0) return;

    ctx.fillStyle = "#090c11";
    ctx.fillRect(0, 0, W, H);

    // Horizontal dB grid
    ctx.font = "11px ui-monospace, SFMono-Regular, Menlo, monospace";
    ctx.textAlign = "right";
    ctx.textBaseline = "middle";
    for (let db = PLOT.minDb; db <= PLOT.maxDb; db += 6) {
      const y = Math.round(dbToY(db, plotH)) + 0.5;
      ctx.strokeStyle = db === 0 ? "#3b4c6b" : "#182030";
      ctx.lineWidth = db === 0 ? 1.2 : 1;
      ctx.beginPath();
      ctx.moveTo(PLOT.padL, y);
      ctx.lineTo(PLOT.padL + plotW, y);
      ctx.stroke();

      ctx.fillStyle = db === 0 ? "#9fb0cc" : "#5e6d88";
      ctx.fillText(`${db > 0 ? "+" : ""}${db}`, PLOT.padL - 7, y);
    }

    // Vertical log frequency grid
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    for (const f of FREQ_TICKS) {
      const x = Math.round(freqToX(f, plotW)) + 0.5;
      ctx.strokeStyle = MAJOR_FREQ_LABELS.has(f) ? "#1e273a" : "#131926";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(x, PLOT.padT);
      ctx.lineTo(x, PLOT.padT + plotH);
      ctx.stroke();

      if (MAJOR_FREQ_LABELS.has(f)) {
        ctx.fillStyle = "#5e6d88";
        ctx.fillText(f >= 1000 ? `${f / 1000}k` : `${f}`, x, PLOT.padT + plotH + 7);
      }
    }

    const cfg = this.config;
    const steps = Math.max(220, Math.floor(plotW));
    const sampled = sampleCascadeResponse(cfg, this.sampleRateHz, {
      minFreq: PLOT.minFreq,
      maxFreq: PLOT.maxFreq,
      steps,
    });
    this._cachedCoeffs = sampled.bandCoeffs;

    ctx.save();
    ctx.beginPath();
    ctx.rect(PLOT.padL, PLOT.padT, plotW, plotH);
    ctx.clip();

    // Preamp dashed reference line
    if (cfg.eqEnabled && Math.abs(sampled.preampDb) >= 0.05) {
      const py = dbToY(sampled.preampDb, plotH);
      ctx.save();
      ctx.setLineDash([4, 4]);
      ctx.strokeStyle = "rgba(251, 191, 36, 0.55)";
      ctx.lineWidth = 1.2;
      ctx.beginPath();
      ctx.moveTo(PLOT.padL, py);
      ctx.lineTo(PLOT.padL + plotW, py);
      ctx.stroke();
      ctx.restore();
    }

    // Individual band curves
    const bandAlpha = cfg.eqEnabled ? "44" : "22";
    for (let b = 0; b < NUM_BANDS; b += 1) {
      const curve = sampled.bandDb[b];
      if (!curve) continue;
      ctx.strokeStyle = (BAND_COLORS[b] ?? "#94a3b8") + bandAlpha;
      ctx.lineWidth = 1.25;
      ctx.beginPath();
      for (let i = 0; i <= steps; i += 1) {
        const x = PLOT.padL + (i / steps) * plotW;
        const y = dbToY(curve[i], plotH);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.stroke();
    }

    // Combined cascade curve + fill
    ctx.beginPath();
    const zeroY = dbToY(0, plotH);
    for (let i = 0; i <= steps; i += 1) {
      const x = PLOT.padL + (i / steps) * plotW;
      const y = dbToY(sampled.totalDb[i], plotH);
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.strokeStyle = cfg.eqEnabled ? "#38bdf8" : "#64748b";
    ctx.lineWidth = 2.4;
    ctx.stroke();

    ctx.lineTo(PLOT.padL + plotW, zeroY);
    ctx.lineTo(PLOT.padL, zeroY);
    ctx.closePath();
    ctx.fillStyle = cfg.eqEnabled ? "rgba(56, 189, 248, 0.10)" : "rgba(100, 116, 139, 0.08)";
    ctx.fill();

    // Hover crosshair
    if (this.hoverFreq !== null) {
      const hx = freqToX(this.hoverFreq, plotW);
      const hDb = evalCascadeDbAtFreq(cfg, this.sampleRateHz, this.hoverFreq, sampled.bandCoeffs);
      const hy = dbToY(hDb, plotH);
      ctx.strokeStyle = "rgba(255,255,255,0.18)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(hx, PLOT.padT);
      ctx.lineTo(hx, PLOT.padT + plotH);
      ctx.stroke();

      ctx.fillStyle = cfg.eqEnabled ? "#fff" : "#94a3b8";
      ctx.beginPath();
      ctx.arc(hx, hy, 3.5, 0, Math.PI * 2);
      ctx.fill();
    }

    ctx.restore();

    // Band handles (dimmed when EQ is bypassed)
    ctx.save();
    ctx.globalAlpha = cfg.eqEnabled ? 1.0 : 0.45;
    for (let b = 0; b < NUM_BANDS; b += 1) {
      const band = cfg.bands[b];
      if (!band || band.type === 0) continue;
      const meta = FILTER_TYPES[band.type] || FILTER_TYPES[0];
      const hx = freqToX(band.freqHz, plotW);
      const hy = dbToY(meta.hasGain ? band.gainDb : 0, plotH);
      const isActive = this.dragBand === b || this.hoverBand === b;

      ctx.fillStyle = BAND_COLORS[b] ?? "#94a3b8";
      ctx.beginPath();
      ctx.arc(hx, hy, isActive ? 7.5 : 5.5, 0, Math.PI * 2);
      ctx.fill();

      ctx.lineWidth = 1.5;
      ctx.strokeStyle = "#090c11";
      ctx.stroke();

      ctx.fillStyle = "#e6ecf5";
      ctx.font = "bold 10px ui-monospace, SFMono-Regular, Menlo, monospace";
      ctx.textAlign = "center";
      ctx.textBaseline = "bottom";
      ctx.fillText(`${b + 1}`, hx, hy - 8);
    }
    ctx.restore();

    ctx.strokeStyle = "#263147";
    ctx.lineWidth = 1;
    ctx.strokeRect(PLOT.padL + 0.5, PLOT.padT + 0.5, plotW - 1, plotH - 1);
  }

  /**
   * @returns {void}
   */
  destroy() {
    this.canvas.removeEventListener("pointerdown", this._onPointerDown);
    this.canvas.removeEventListener("pointermove", this._onPointerMove);
    this.canvas.removeEventListener("pointerup", this._onPointerUp);
    this.canvas.removeEventListener("pointercancel", this._onPointerUp);
    this.canvas.removeEventListener("pointerleave", this._onPointerLeave);
    this.canvas.removeEventListener("wheel", this._onWheel);
    window.removeEventListener("keydown", this._onKeyDown);
    window.removeEventListener("resize", this._onResize);
    if (this._resizeObserver) {
      this._resizeObserver.disconnect();
      this._resizeObserver = null;
    }
  }
}

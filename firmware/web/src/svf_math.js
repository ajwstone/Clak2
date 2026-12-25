// @ts-check
/**
 * Exact analytical Cytomic / ZDF State Variable Filter (SVF) magnitude math.
 * Mirrors firmware/inc/clak2/dsp/svf_eq.hpp trapezoidal recurrence.
 */

import { NUM_BANDS, clamp } from "./protocol.js";

export function computeSvfBandCoeffs(band, fs) {
  if (!band || band.type === 0 || !Number.isFinite(fs) || fs <= 0) {
    return { active: false };
  }
  const maxFreq = Math.max(10, 0.45 * fs);
  const freq = clamp(band.freqHz, 10, maxFreq);
  const q = clamp(band.q, 0.1, 20.0);
  const gainDb = clamp(band.gainDb, -24.0, 24.0);

  const isGainType = band.type === 1 || band.type === 2 || band.type === 3;
  if (isGainType && Math.abs(gainDb) < 1e-3) {
    return { active: false };
  }

  const g0 = Math.tan((Math.PI * freq) / fs);
  const a = 10 ** (gainDb * 0.025);
  let g = g0;
  let k = 1.0 / q;
  let m0 = 1.0;
  let m1 = 0.0;
  let m2 = 0.0;

  switch (band.type) {
    case 4: // LowPass
      m0 = 0.0;
      m1 = 0.0;
      m2 = 1.0;
      break;
    case 5: // HighPass
      m0 = 1.0;
      m1 = -k;
      m2 = -1.0;
      break;
    case 1: // Bell
      k = 1.0 / (q * a);
      m0 = 1.0;
      m1 = k * (a * a - 1.0);
      m2 = 0.0;
      break;
    case 2: {
      // LowShelf
      const sqrtA = Math.sqrt(a);
      g = g0 / sqrtA;
      m0 = 1.0;
      m1 = k * (a - 1.0);
      m2 = a * a - 1.0;
      break;
    }
    case 3: {
      // HighShelf
      const sqrtA = Math.sqrt(a);
      g = g0 * sqrtA;
      m0 = a * a;
      m1 = k * (1.0 - a) * a;
      m2 = 1.0 - a * a;
      break;
    }
    default:
      return { active: false };
  }

  const a1 = 1.0 / (1.0 + g * (g + k));
  const a2 = g * a1;
  const a3 = g * a2;
  return { active: true, a1, a2, a3, m0, m1, m2 };
}

/**
 * Exact z-domain evaluation of the trapezoidal SVF state recurrence:
 *   z*ic1 = (2*a1 - 1)*ic1 - 2*a2*ic2 + 2*a2*x
 *   z*ic2 = 2*a2*ic1 + (1 - 2*a3)*ic2 + 2*a3*x
 *   y     = m0*x + m1*(a1*ic1 - a2*ic2 + a2*x) + m2*(a2*ic1 + (1 - a3)*ic2 + a3*x)
 */
export function evalBandMagSq(c, cosW, sinW) {
  if (!c || !c.active) return 1.0;
  const m11r = cosW - (2 * c.a1 - 1);
  const m11i = sinW;
  const m12r = 2 * c.a2;
  const m21r = -2 * c.a2;
  const m22r = cosW - (1 - 2 * c.a3);
  const m22i = sinW;

  const detR = m11r * m22r - m11i * m22i - m12r * m21r;
  const detI = m11r * m22i + m11i * m22r;
  const detMagSq = detR * detR + detI * detI;
  if (detMagSq < 1e-24) return 1.0;

  const b1 = 2 * c.a2;
  const b2 = 2 * c.a3;

  const num1R = m22r * b1 - m12r * b2;
  const num1I = m22i * b1;
  const num2R = -m21r * b1 + m11r * b2;
  const num2I = m11i * b2;

  const ic1R = (num1R * detR + num1I * detI) / detMagSq;
  const ic1I = (num1I * detR - num1R * detI) / detMagSq;
  const ic2R = (num2R * detR + num2I * detI) / detMagSq;
  const ic2I = (num2I * detR - num2R * detI) / detMagSq;

  const v1R = c.a1 * ic1R - c.a2 * ic2R + c.a2;
  const v1I = c.a1 * ic1I - c.a2 * ic2I;
  const v2R = c.a2 * ic1R + (1 - c.a3) * ic2R + c.a3;
  const v2I = c.a2 * ic1I + (1 - c.a3) * ic2I;

  const hR = c.m0 + c.m1 * v1R + c.m2 * v2R;
  const hI = c.m1 * v1I + c.m2 * v2I;
  return Math.max(1e-12, hR * hR + hI * hI);
}

export function evalBandDbAtFreq(c, freqHz, fs) {
  if (!c || !c.active) return 0.0;
  const omega = (2 * Math.PI * freqHz) / fs;
  return 10 * Math.log10(evalBandMagSq(c, Math.cos(omega), Math.sin(omega)));
}

export function evalCascadeDbAtFreq(config, fs, freqHz, precomputedCoeffs = null) {
  if (!config || !config.eqEnabled) {
    return 0.0;
  }
  const coeffs = precomputedCoeffs || config.bands.map((b) => computeSvfBandCoeffs(b, fs));
  let total = Number.isFinite(config.preampDb) ? config.preampDb : 0.0;
  for (let i = 0; i < coeffs.length; i += 1) {
    total += evalBandDbAtFreq(coeffs[i], freqHz, fs);
  }
  return total;
}

export function sampleCascadeResponse(
  config,
  fs,
  { minFreq = 20, maxFreq = 20000, steps = 256 } = {},
) {
  const safeFs = Number.isFinite(fs) && fs > 0 ? fs : 48000;
  const bandCoeffs = config.bands.map((b) => computeSvfBandCoeffs(b, safeFs));
  const preampDb = config.eqEnabled ? config.preampDb : 0.0;

  const freqs = new Float64Array(steps + 1);
  const totalDb = new Float64Array(steps + 1);
  const ratio = maxFreq / minFreq;

  for (let i = 0; i <= steps; i += 1) {
    freqs[i] = minFreq * ratio ** (i / steps);
    totalDb[i] = preampDb;
  }

  const bandDb = Array.from({ length: NUM_BANDS }, () => null);
  for (let b = 0; b < NUM_BANDS; b += 1) {
    const c = bandCoeffs[b];
    if (!c || !c.active) continue;
    const arr = new Float64Array(steps + 1);
    for (let i = 0; i <= steps; i += 1) {
      const db = evalBandDbAtFreq(c, freqs[i], safeFs);
      arr[i] = db;
      if (config.eqEnabled) {
        totalDb[i] += db;
      }
    }
    bandDb[b] = arr;
  }

  return { freqs, totalDb, bandDb, bandCoeffs, preampDb };
}

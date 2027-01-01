import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { makeDefaultConfig } from "../src/protocol.js";
import {
  computeSvfBandCoeffs,
  evalBandDbAtFreq,
  evalBandMagSq,
  evalCascadeDbAtFreq,
  sampleCascadeResponse,
} from "../src/svf_math.js";

function approxEq(actual, expected, tol = 0.08, msg = "") {
  assert.ok(
    Math.abs(actual - expected) <= tol,
    `${msg} expected ${expected} ± ${tol}, got ${actual}`,
  );
}

describe("Cytomic/ZDF SVF analytical response", () => {
  it("returns inactive for bypass, invalid fs, and near-zero gain", () => {
    assert.equal(computeSvfBandCoeffs({ type: 0, freqHz: 1000, q: 1, gainDb: 6 }, 96000).active, false);
    assert.equal(computeSvfBandCoeffs({ type: 1, freqHz: 1000, q: 1, gainDb: 0 }, 96000).active, false);
    assert.equal(computeSvfBandCoeffs({ type: 1, freqHz: 1000, q: 1, gainDb: 6 }, 0).active, false);
    assert.equal(evalBandDbAtFreq({ active: false }, 1000, 96000), 0);
    assert.equal(evalBandMagSq({ active: false }, 1, 0), 1);
  });

  it("matches Bell filter gain at fc and unity away from fc", () => {
    const fs = 96000;
    const boost = computeSvfBandCoeffs({ type: 1, freqHz: 1000, q: 1.4, gainDb: 6.0 }, fs);
    approxEq(evalBandDbAtFreq(boost, 1000, fs), 6.0, 0.05, "Bell +6 dB @ fc");
    approxEq(evalBandDbAtFreq(boost, 20, fs), 0.0, 0.05, "Bell +6 dB @ 20 Hz");
    approxEq(evalBandDbAtFreq(boost, 40000, fs), 0.0, 0.05, "Bell +6 dB @ 40 kHz");

    const cut = computeSvfBandCoeffs({ type: 1, freqHz: 3000, q: 2.0, gainDb: -12.0 }, fs);
    approxEq(evalBandDbAtFreq(cut, 3000, fs), -12.0, 0.05, "Bell -12 dB @ fc");
  });

  it("matches LowShelf and HighShelf endpoints and midpoint gain", () => {
    const fs = 96000;
    const ls = computeSvfBandCoeffs({ type: 2, freqHz: 200, q: 0.7071, gainDb: 6.0 }, fs);
    approxEq(evalBandDbAtFreq(ls, 5, fs), 6.0, 0.05, "LowShelf DC");
    approxEq(evalBandDbAtFreq(ls, 200, fs), 3.0, 0.08, "LowShelf @ fc");
    approxEq(evalBandDbAtFreq(ls, 40000, fs), 0.0, 0.05, "LowShelf near Nyquist");

    const hs = computeSvfBandCoeffs({ type: 3, freqHz: 4000, q: 0.7071, gainDb: 6.0 }, fs);
    approxEq(evalBandDbAtFreq(hs, 20, fs), 0.0, 0.05, "HighShelf DC");
    approxEq(evalBandDbAtFreq(hs, 4000, fs), 3.0, 0.08, "HighShelf @ fc");
    approxEq(evalBandDbAtFreq(hs, 45000, fs), 6.0, 0.1, "HighShelf near Nyquist");
  });

  it("matches Butterworth LowPass and HighPass -3.01 dB corner and slope", () => {
    const fs = 96000;
    const lp = computeSvfBandCoeffs({ type: 4, freqHz: 1000, q: 0.7071, gainDb: 0 }, fs);
    approxEq(evalBandDbAtFreq(lp, 100, fs), 0.0, 0.05, "LP passband");
    approxEq(evalBandDbAtFreq(lp, 1000, fs), -3.01, 0.05, "LP -3 dB corner");
    assert.ok(evalBandDbAtFreq(lp, 10000, fs) < -35, "LP stopband attenuation");

    const hp = computeSvfBandCoeffs({ type: 5, freqHz: 1000, q: 0.7071, gainDb: 0 }, fs);
    approxEq(evalBandDbAtFreq(hp, 10000, fs), 0.0, 0.05, "HP passband");
    approxEq(evalBandDbAtFreq(hp, 1000, fs), -3.01, 0.05, "HP -3 dB corner");
    assert.ok(evalBandDbAtFreq(hp, 100, fs) < -35, "HP stopband attenuation");
  });

  it("maintains 48 kHz vs 96 kHz parity across audio band", () => {
    const band = { type: 1, freqHz: 3163, q: 1.5, gainDb: -6.0 };
    const c48 = computeSvfBandCoeffs(band, 48000);
    const c96 = computeSvfBandCoeffs(band, 96000);
    for (const f of [101, 317, 967, 3163, 7919]) {
      const db48 = evalBandDbAtFreq(c48, f, 48000);
      const db96 = evalBandDbAtFreq(c96, f, 96000);
      approxEq(db48, db96, 0.25, `48k/96k parity @ ${f} Hz`);
    }
  });

  it("superposes cascade and preamp, and flattens when eqEnabled=false", () => {
    const cfg = makeDefaultConfig();
    cfg.eqEnabled = true;
    cfg.preampDb = -3.0;
    cfg.bands[0] = { type: 1, freqHz: 1000, q: 1.0, gainDb: 6.0 };
    cfg.bands[1] = { type: 1, freqHz: 1000, q: 1.0, gainDb: -2.0 };

    approxEq(evalCascadeDbAtFreq(cfg, 96000, 1000), 1.0, 0.05, "Cascade + preamp");

    const sampled = sampleCascadeResponse(cfg, 96000, { steps: 100 });
    assert.equal(sampled.freqs.length, 101);
    assert.equal(sampled.totalDb.length, 101);
    assert.ok(sampled.bandDb[0] !== null);
    assert.equal(sampled.bandDb[2], null);

    cfg.eqEnabled = false;
    assert.equal(evalCascadeDbAtFreq(cfg, 96000, 1000), 0.0);
    const bypassed = sampleCascadeResponse(cfg, 96000, { steps: 10 });
    assert.equal(bypassed.totalDb[5], 0.0);
  });

  it("handles null config and invalid sweep parameters in sampleCascadeResponse", () => {
    const res = sampleCascadeResponse(null, 0, { minFreq: -10, maxFreq: 5, steps: 0 });
    assert.equal(res.freqs.length, 257);
    assert.equal(res.totalDb.length, 257);
    assert.equal(res.preampDb, 0.0);
    assert.ok(res.freqs.every((f) => Number.isFinite(f) && f > 0));
    assert.ok(res.totalDb.every((db) => db === 0.0));
  });
});

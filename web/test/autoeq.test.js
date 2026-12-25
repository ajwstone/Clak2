import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { exportAutoEqText, parseAutoEqText } from "../src/autoeq.js";
import { makeDefaultConfig } from "../src/protocol.js";

describe("AutoEQ parser and exporter", () => {
  it("parses standard AutoEQ / Oratory1990 text with comments and optional fields", () => {
    const text = [
      "# HD600 Harman preset",
      "Preamp: -4.2 dB",
      "Filter 1: ON LSC Fc 105 Hz Gain 4.0 dB Q 0.71",
      "Filter 2: ON PK Fc 1000 Hz Gain -2.5 dB Q 1.40",
      "Filter 3: ON LP Fc 18000 Hz",
      "Filter 4: ON HSC Fc 10000 Hz Gain 2.0 dB Q 0.70",
    ].join("\n");

    const parsed = parseAutoEqText(text);
    assert.equal(parsed.preampDb, -4.2);
    assert.equal(parsed.activeCount, 4);
    assert.equal(parsed.skippedOffCount, 0);
    assert.equal(parsed.truncatedCount, 0);
    assert.equal(parsed.warnings.length, 0);
    assert.deepEqual(parsed.bands[0], { type: 2, freqHz: 105, q: 0.71, gainDb: 4.0 });
    assert.deepEqual(parsed.bands[1], { type: 1, freqHz: 1000, q: 1.4, gainDb: -2.5 });
    assert.deepEqual(parsed.bands[2], { type: 4, freqHz: 18000, q: 0.71, gainDb: 0.0 });
    assert.deepEqual(parsed.bands[3], { type: 3, freqHz: 10000, q: 0.7, gainDb: 2.0 });
    assert.equal(parsed.bands[4].type, 0);
  });

  it("skips OFF filters so the 10th active ON band is not dropped", () => {
    const lines = [
      "Preamp: -3.0 dB",
      "Filter 1: OFF PK Fc 50 Hz Gain 2.0 dB Q 1.00",
      "Filter 2: OFF PK Fc 80 Hz Gain 1.0 dB Q 1.00",
    ];
    for (let i = 0; i < 10; i += 1) {
      lines.push(`Filter ${i + 3}: ON PK Fc ${100 * (i + 1)} Hz Gain ${(i - 4).toFixed(1)} dB Q 1.41`);
    }

    const parsed = parseAutoEqText(lines.join("\n"));
    assert.equal(parsed.skippedOffCount, 2);
    assert.equal(parsed.activeCount, 10);
    assert.equal(parsed.truncatedCount, 0);
    assert.equal(parsed.bands[9].freqHz, 1000);
    assert.equal(parsed.bands[9].type, 1);
  });

  it("reports truncation, clamping, and unsupported filter type warnings", () => {
    const lines = [
      "Preamp: -30.0 dB",
      "Filter 1: ON NOPE Fc 500 Hz Gain 2.0 dB Q 1.0",
    ];
    for (let i = 0; i < 12; i += 1) {
      lines.push(`Filter ${i + 2}: ON PEQ Fc ${200 + i * 500} Hz Gain 1.0 dB Q 1.2`);
    }

    const parsed = parseAutoEqText(lines.join("\n"));
    assert.equal(parsed.preampDb, -24.0);
    assert.equal(parsed.activeCount, 10);
    assert.equal(parsed.truncatedCount, 2);
    assert.ok(parsed.warnings.some((w) => w.includes("clamped")));
    assert.ok(parsed.warnings.some((w) => w.includes("NOPE")));
    assert.ok(parsed.warnings.some((w) => w.includes("2 extra dropped")));
  });

  it("round-trips exportAutoEqText -> parseAutoEqText cleanly", () => {
    const cfg = makeDefaultConfig();
    cfg.eqEnabled = true;
    cfg.preampDb = -2.5;
    cfg.bands[0] = { type: 2, freqHz: 105, q: 0.71, gainDb: 3.5 };
    cfg.bands[1] = { type: 1, freqHz: 2500, q: 3.2, gainDb: -4.0 };
    cfg.bands[2] = { type: 5, freqHz: 30, q: 0.71, gainDb: 0.0 };

    const exported = exportAutoEqText(cfg);
    const parsed = parseAutoEqText(exported);
    assert.equal(parsed.preampDb, -2.5);
    assert.equal(parsed.activeCount, 3);
    assert.equal(parsed.skippedOffCount, 7);
    assert.deepEqual(parsed.bands[0], cfg.bands[0]);
    assert.deepEqual(parsed.bands[1], cfg.bands[1]);
    assert.deepEqual(parsed.bands[2], cfg.bands[2]);
  });
});

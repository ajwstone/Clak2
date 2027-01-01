// @ts-check
/**
 * AutoEQ .txt parser and canonical exporter.
 *
 * Skips `OFF` filters cleanly so they never consume the 10-band active budget
 * and silently drop later `ON` bands.
 */

import {
  BOUNDS,
  FILTER_TYPES,
  NUM_BANDS,
  clamp,
  makeDefaultBand,
  sanitizeBand,
  sanitizeConfig,
} from "./protocol.js";

const AUTOEQ_TYPE_MAP = Object.freeze({
  PK: 1,
  PEQ: 1,
  LSC: 2,
  LS: 2,
  LOWSHELF: 2,
  HSC: 3,
  HS: 3,
  HIGHSHELF: 3,
  LP: 4,
  LPQ: 4,
  LOWPASS: 4,
  HP: 5,
  HPQ: 5,
  HIGHPASS: 5,
});

const PREAMP_RE = /^Preamp:\s*([+-]?\d+(?:\.\d+)?)\s*dB/i;
const FILTER_RE =
  /^Filter(?:\s+\d+)?\s*:\s*(ON|OFF)\s+([A-Za-z]+)\s+Fc\s+([+-]?\d+(?:\.\d+)?)\s*Hz(?:\s+Gain\s+([+-]?\d+(?:\.\d+)?)\s*dB)?(?:\s+Q\s+([+-]?\d+(?:\.\d+)?))?/i;

/**
 * @typedef {object} AutoEqParseResult
 * @property {number} preampDb
 * @property {import("./protocol.js").EqBand[]} bands
 * @property {number} activeCount
 * @property {number} skippedOffCount
 * @property {number} truncatedCount
 * @property {string[]} warnings
 */

/**
 * @param {string | null | undefined} text
 * @returns {AutoEqParseResult}
 */
export function parseAutoEqText(text) {
  const lines = String(text ?? "").split(/\r?\n/);
  let preampDb = 0.0;
  const activeBands = [];
  const warnings = [];
  let skippedOffCount = 0;
  let truncatedCount = 0;

  for (let idx = 0; idx < lines.length; idx += 1) {
    const line = lines[idx].trim();
    if (!line || line.startsWith("#")) continue;

    const preMatch = line.match(PREAMP_RE);
    if (preMatch) {
      const rawPre = Number.parseFloat(preMatch[1]);
      preampDb = clamp(Math.round(rawPre * 10) / 10, BOUNDS.preampMin, BOUNDS.preampMax);
      if (rawPre !== preampDb) {
        warnings.push(`Line ${idx + 1}: Preamp ${rawPre} dB clamped to ${preampDb} dB`);
      }
      continue;
    }

    const filtMatch = line.match(FILTER_RE);
    if (!filtMatch) continue;

    const isOn = filtMatch[1].toUpperCase() === "ON";
    if (!isOn) {
      skippedOffCount += 1;
      continue;
    }

    const code = filtMatch[2].toUpperCase();
    const type = AUTOEQ_TYPE_MAP[code];
    if (type === undefined) {
      warnings.push(`Line ${idx + 1}: Unsupported filter type "${code}" skipped`);
      continue;
    }

    if (activeBands.length >= NUM_BANDS) {
      truncatedCount += 1;
      continue;
    }

    const freqHz = Number.parseFloat(filtMatch[3]);
    const gainDb = filtMatch[4] !== undefined ? Number.parseFloat(filtMatch[4]) : 0.0;
    const q = filtMatch[5] !== undefined ? Number.parseFloat(filtMatch[5]) : 0.71;
    activeBands.push(sanitizeBand({ type, freqHz, q, gainDb }));
  }

  if (truncatedCount > 0) {
    warnings.push(
      `Only the first ${NUM_BANDS} active filters were imported (${truncatedCount} extra dropped).`,
    );
  }

  const bands = activeBands.slice(0, NUM_BANDS);
  while (bands.length < NUM_BANDS) {
    bands.push(makeDefaultBand());
  }

  return {
    preampDb,
    bands,
    activeCount: activeBands.length,
    skippedOffCount,
    truncatedCount,
    warnings,
  };
}

/**
 * @param {import("./protocol.js").DspConfig} cfg
 * @returns {string}
 */
export function exportAutoEqText(cfg) {
  const c = sanitizeConfig(cfg);
  const out = [`Preamp: ${c.preampDb.toFixed(1)} dB`];
  for (let i = 0; i < NUM_BANDS; i += 1) {
    const b = c.bands[i];
    const meta = FILTER_TYPES[b.type] || FILTER_TYPES[0];
    if (b.type === 0) {
      out.push(`Filter ${i + 1}: OFF PK Fc ${b.freqHz} Hz Gain 0.0 dB Q ${b.q.toFixed(2)}`);
    } else {
      out.push(
        `Filter ${i + 1}: ON ${meta.autoEq} Fc ${b.freqHz} Hz Gain ${b.gainDb.toFixed(1)} dB Q ${b.q.toFixed(2)}`,
      );
    }
  }
  return out.join("\n");
}

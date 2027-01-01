// @ts-check
/**
 * CLAK2 WebUSB DSP wire protocol constants, IEEE 802.3 CRC-32, framing,
 * sanitization, and binary codecs.
 *
 * Mirrors:
 *   - firmware/inc/clak2/svc/dsp_codec.hpp
 *   - firmware/inc/clak2/svc/webusb_protocol.hpp
 */

/**
 * @typedef {object} EqBand
 * @property {number} type
 * @property {number} freqHz
 * @property {number} q
 * @property {number} gainDb
 */

/**
 * @typedef {object} GlobalsConfig
 * @property {number} crossfeed
 * @property {boolean} softClipper
 * @property {boolean} eqEnabled
 * @property {number} preampDb
 */

/**
 * @typedef {object} DspConfig
 * @property {number} crossfeed
 * @property {boolean} softClipper
 * @property {boolean} eqEnabled
 * @property {number} preampDb
 * @property {EqBand[]} bands
 */

/**
 * @typedef {object} DeviceInfo
 * @property {number} protoVer
 * @property {number} maxBands
 * @property {number} flags
 * @property {number} fwMajor
 * @property {number} fwMinor
 * @property {number} fwPatch
 * @property {number} sampleRateHz
 * @property {boolean} streaming
 * @property {number} volReg
 * @property {number} powerState
 * @property {number} dmaCycles
 * @property {number} isrCycles
 * @property {number} usbCycles
 * @property {number} stackUsedBytes
 * @property {number} underruns
 * @property {number} nvmWrites
 * @property {number} nvmErases
 */

/**
 * @typedef {object} NvmSaveResponse
 * @property {number} status
 * @property {number | null} writes
 * @property {number | null} erases
 */

/**
 * @typedef {object} WireFrame
 * @property {number} opcode
 * @property {number} seq
 * @property {Uint8Array} payload
 */

/**
 * @typedef {object} ExtractResult
 * @property {WireFrame | null} frame
 * @property {Uint8Array} remaining
 * @property {number | null} versionMismatch
 */

/**
 * @typedef {object} SetEqBandAck
 * @property {number} status
 * @property {number} bandIdx
 * @property {EqBand} band
 */

/**
 * @typedef {object} PowerStateMeta
 * @property {number} id
 * @property {string} label
 * @property {string} severity
 */

export const USB_VID = 0xcafe;
export const USB_PID = 0x4010;
export const USB_ITF_VENDOR = 2;
export const USB_EP_OUT = 2;
export const USB_EP_IN = 2;

export const MAGIC_0 = 0x43; // 'C'
export const MAGIC_1 = 0x32; // '2'
export const PROTO_VER = 1;
export const HEADER_BYTES = 8;
export const CRC_BYTES = 4;
export const MAX_PAYLOAD_BYTES = 192;
export const NUM_BANDS = 10;

export const DSP_CONFIG_BYTES = 88;
export const EQ_BAND_BYTES = 8;
export const GLOBAL_BYTES = 6;
export const INFO_PAYLOAD_BYTES = 44;
export const NVM_SAVE_RSP_BYTES = 9;

export const CPU_CLOCK_HZ = 122_880_000;
export const DMA_HALF_FRAMES = 96;
export const NVM_COOLDOWN_MS = 2000;

export const BOUNDS = Object.freeze({
  freqMin: 10,
  freqMax: 22000,
  qMin: 0.1,
  qMax: 20.0,
  gainMin: -24.0,
  gainMax: 24.0,
  preampMin: -24.0,
  preampMax: 6.0,
  maxCrossfeed: 4,
  maxFilterType: 5,
});

export const INFO_FLAGS = Object.freeze({
  HAS_NVM: 0x0001,
});

export const OPCODE = Object.freeze({
  GET_INFO: 0x01,
  GET_DSP_CONFIG: 0x02,
  SET_DSP_CONFIG: 0x03,
  SET_EQ_BAND: 0x04,
  SET_GLOBAL: 0x05,
  RESET_DSP: 0x06,
  NVM_SAVE: 0x10,
});

export const STATUS = Object.freeze({
  OK: 0x00,
  BAD_LEN: 0x01,
  BAD_ARG: 0x02,
  UNKNOWN_OP: 0x03,
  NO_CHANGE: 0x04,
  RATE_LIMITED: 0x05,
  FLASH_ERROR: 0x06,
  NOT_SUPPORTED: 0xfe,
});

export const POWER_STATES = Object.freeze([
  { id: 0, label: "Boot", severity: "warn" },
  { id: 1, label: "Rails Stabilizing", severity: "warn" },
  { id: 2, label: "Ready", severity: "ok" },
  { id: 3, label: "Streaming", severity: "ok" },
  { id: 4, label: "Rail Fault", severity: "err" },
  { id: 5, label: "Thermal Fault", severity: "err" },
]);

export const CROSSFEED_PRESETS = Object.freeze([
  { id: 0, label: "0 · Bypass" },
  { id: 1, label: "1 · BS2B Default (700 Hz, 4.5 dB)" },
  { id: 2, label: "2 · C.Moy (700 Hz, 6.0 dB)" },
  { id: 3, label: "3 · J.Meier (650 Hz, 9.5 dB)" },
  { id: 4, label: "4 · Speaker ±30° ITD (260 µs)" },
]);

export const FILTER_TYPES = Object.freeze([
  { id: 0, name: "Bypass", autoEq: "OFF", hasGain: false, hasQ: false },
  { id: 1, name: "Bell", autoEq: "PK", hasGain: true, hasQ: true },
  { id: 2, name: "LowShelf", autoEq: "LSC", hasGain: true, hasQ: true },
  { id: 3, name: "HighShelf", autoEq: "HSC", hasGain: true, hasQ: true },
  { id: 4, name: "LowPass", autoEq: "LP", hasGain: false, hasQ: true },
  { id: 5, name: "HighPass", autoEq: "HP", hasGain: false, hasQ: true },
]);

export const BAND_COLORS = Object.freeze([
  "#38bdf8",
  "#34d399",
  "#f472b6",
  "#fbbf24",
  "#a78bfa",
  "#fb7185",
  "#2dd4bf",
  "#f97316",
  "#60a5fa",
  "#c084fc",
]);

const CRC32_TABLE = (() => {
  const tbl = new Uint32Array(256);
  for (let i = 0; i < 256; i += 1) {
    let c = i;
    for (let b = 0; b < 8; b += 1) {
      c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    }
    tbl[i] = c >>> 0;
  }
  return tbl;
})();

/**
 * @param {number} value
 * @param {number} lo
 * @param {number} hi
 * @returns {number}
 */
export function clamp(value, lo, hi) {
  return Math.min(hi, Math.max(lo, value));
}

/**
 * Parses `value` to a finite number, falling back ONLY for missing/non-finite
 * values (null, undefined, "", whitespace, NaN, ±Infinity). Unlike `Number(v) || fallback`,
 * numeric `0` and `"0"` are preserved so callers can clamp them explicitly.
 *
 * @param {unknown} value
 * @param {number} fallback
 * @returns {number}
 */
export function finiteOr(value, fallback) {
  if (value === null || value === undefined || value === "") {
    return fallback;
  }
  if (typeof value === "string" && value.trim() === "") {
    return fallback;
  }
  const n = Number(value);
  return Number.isFinite(n) ? n : fallback;
}

/**
 * @param {Uint8Array} bytes
 * @param {number} [len=bytes.length]
 * @returns {number}
 */
export function computeCrc32(bytes, len = bytes.length) {
  if (!Number.isInteger(len) || len < 0 || len > bytes.length) {
    throw new RangeError(
      `CRC-32 length ${len} out of bounds for buffer of length ${bytes.length}`,
    );
  }
  let crc = 0xffffffff;
  for (let i = 0; i < len; i += 1) {
    crc = CRC32_TABLE[(crc ^ bytes[i]) & 0xff] ^ (crc >>> 8);
  }
  return (~crc) >>> 0;
}

/** @returns {EqBand} */
export function makeDefaultBand() {
  return {
    type: 0,
    freqHz: 1000,
    q: 0.71,
    gainDb: 0.0,
  };
}

/** @returns {DspConfig} */
export function makeDefaultConfig() {
  return {
    crossfeed: 0,
    softClipper: false,
    eqEnabled: false,
    preampDb: 0.0,
    bands: Array.from({ length: NUM_BANDS }, () => makeDefaultBand()),
  };
}

/**
 * @param {unknown} band
 * @returns {EqBand}
 */
export function sanitizeBand(band) {
  const src = /** @type {Record<string, unknown>} */ (band && typeof band === "object" ? band : {});
  return {
    type: clamp(Math.round(finiteOr(src.type, 0)), 0, BOUNDS.maxFilterType),
    freqHz: clamp(Math.round(finiteOr(src.freqHz, 1000)), BOUNDS.freqMin, BOUNDS.freqMax),
    q: clamp(Math.round(finiteOr(src.q, 0.71) * 100) / 100, BOUNDS.qMin, BOUNDS.qMax),
    gainDb: clamp(Math.round(finiteOr(src.gainDb, 0.0) * 10) / 10, BOUNDS.gainMin, BOUNDS.gainMax),
  };
}

/**
 * @param {unknown} cfg
 * @returns {DspConfig}
 */
export function sanitizeConfig(cfg) {
  const src = /** @type {Record<string, unknown>} */ (cfg && typeof cfg === "object" ? cfg : {});
  const srcBands = Array.isArray(src.bands) ? src.bands : [];
  return {
    crossfeed: clamp(Math.round(finiteOr(src.crossfeed, 0)), 0, BOUNDS.maxCrossfeed),
    softClipper: Boolean(src.softClipper),
    eqEnabled: Boolean(src.eqEnabled),
    preampDb: clamp(
      Math.round(finiteOr(src.preampDb, 0.0) * 10) / 10,
      BOUNDS.preampMin,
      BOUNDS.preampMax,
    ),
    bands: Array.from({ length: NUM_BANDS }, (_, i) => sanitizeBand(srcBands[i])),
  };
}

/**
 * @param {DspConfig} cfg
 * @returns {DspConfig}
 */
export function cloneConfig(cfg) {
  return sanitizeConfig(cfg);
}

/**
 * Compares two configs by their canonical sanitized wire representation.
 *
 * @param {unknown} a
 * @param {unknown} b
 * @returns {boolean}
 */
export function configEquals(a, b) {
  const ca = sanitizeConfig(a);
  const cb = sanitizeConfig(b);
  if (
    ca.crossfeed !== cb.crossfeed ||
    ca.softClipper !== cb.softClipper ||
    ca.eqEnabled !== cb.eqEnabled ||
    Math.round(ca.preampDb * 10) !== Math.round(cb.preampDb * 10)
  ) {
    return false;
  }
  for (let i = 0; i < NUM_BANDS; i += 1) {
    const ba = ca.bands[i];
    const bb = cb.bands[i];
    if (
      ba.type !== bb.type ||
      ba.freqHz !== bb.freqHz ||
      Math.round(ba.q * 100) !== Math.round(bb.q * 100) ||
      Math.round(ba.gainDb * 10) !== Math.round(bb.gainDb * 10)
    ) {
      return false;
    }
  }
  return true;
}

function assertBytesAvailable(buf, off, needed, label) {
  if (!buf || off < 0 || off + needed > buf.byteLength) {
    throw new RangeError(`${label} requires ${needed} bytes at offset ${off}, got ${buf?.byteLength ?? 0}`);
  }
}

function encodeEqBandCanonical(band, view, off) {
  const b = sanitizeBand(band);
  view.setUint8(off + 0, b.type);
  view.setUint8(off + 1, 0);
  view.setUint16(off + 2, b.freqHz, true);
  view.setUint16(off + 4, Math.round(b.q * 100), true);
  view.setInt16(off + 6, Math.round(b.gainDb * 10), true);
}

function decodeEqBandCanonical(view, off) {
  return sanitizeBand({
    type: view.getUint8(off + 0),
    freqHz: view.getUint16(off + 2, true),
    q: view.getUint16(off + 4, true) / 100,
    gainDb: view.getInt16(off + 6, true) / 10,
  });
}

/**
 * @param {DspConfig} cfg
 * @returns {Uint8Array}
 */
export function encodeDspConfig(cfg) {
  const c = sanitizeConfig(cfg);
  const buf = new Uint8Array(DSP_CONFIG_BYTES);
  const view = new DataView(buf.buffer);
  view.setUint8(0, c.crossfeed);
  view.setUint8(1, c.softClipper ? 1 : 0);
  view.setUint8(2, c.eqEnabled ? 1 : 0);
  view.setUint8(3, NUM_BANDS);
  view.setInt16(4, Math.round(c.preampDb * 10), true);
  view.setUint16(6, 0, true);
  for (let i = 0; i < NUM_BANDS; i += 1) {
    encodeEqBandCanonical(c.bands[i], view, 8 + i * EQ_BAND_BYTES);
  }
  return buf;
}

/**
 * @param {Uint8Array} payload
 * @param {number} [off=0]
 * @returns {DspConfig}
 */
export function decodeDspConfig(payload, off = 0) {
  assertBytesAvailable(payload, off, DSP_CONFIG_BYTES, "decodeDspConfig");
  const view = new DataView(payload.buffer, payload.byteOffset + off, DSP_CONFIG_BYTES);
  const bands = [];
  for (let i = 0; i < NUM_BANDS; i += 1) {
    bands.push(decodeEqBandCanonical(view, 8 + i * EQ_BAND_BYTES));
  }
  return sanitizeConfig({
    crossfeed: view.getUint8(0),
    softClipper: view.getUint8(1) !== 0,
    eqEnabled: view.getUint8(2) !== 0,
    preampDb: view.getInt16(4, true) / 10,
    bands,
  });
}

/**
 * @param {GlobalsConfig | DspConfig} cfg
 * @returns {Uint8Array}
 */
export function encodeGlobals(cfg) {
  const c = sanitizeConfig(cfg);
  const buf = new Uint8Array(GLOBAL_BYTES);
  const view = new DataView(buf.buffer);
  view.setUint8(0, c.crossfeed);
  view.setUint8(1, c.softClipper ? 1 : 0);
  view.setUint8(2, c.eqEnabled ? 1 : 0);
  view.setUint8(3, 0);
  view.setInt16(4, Math.round(c.preampDb * 10), true);
  return buf;
}

/**
 * @param {Uint8Array} payload
 * @param {number} [off=0]
 * @returns {GlobalsConfig}
 */
export function decodeGlobals(payload, off = 0) {
  assertBytesAvailable(payload, off, GLOBAL_BYTES, "decodeGlobals");
  const view = new DataView(payload.buffer, payload.byteOffset + off, GLOBAL_BYTES);
  return {
    crossfeed: clamp(view.getUint8(0), 0, BOUNDS.maxCrossfeed),
    softClipper: view.getUint8(1) !== 0,
    eqEnabled: view.getUint8(2) !== 0,
    preampDb: clamp(view.getInt16(4, true) / 10, BOUNDS.preampMin, BOUNDS.preampMax),
  };
}

/**
 * SET_EQ_BAND wire layout:
 * [0]=band_idx, [1]=type, [2..3]=freq_hz(u16 LE), [4..5]=q*100(u16 LE), [6..7]=gain*10(i16 LE)
 *
 * @param {number} bandIdx
 * @param {EqBand} band
 * @returns {Uint8Array}
 */
export function encodeSetEqBand(bandIdx, band) {
  if (!Number.isInteger(bandIdx) || bandIdx < 0 || bandIdx >= NUM_BANDS) {
    throw new RangeError(`bandIdx must be integer in [0, ${NUM_BANDS - 1}], got ${bandIdx}`);
  }
  const b = sanitizeBand(band);
  const buf = new Uint8Array(EQ_BAND_BYTES);
  const view = new DataView(buf.buffer);
  view.setUint8(0, bandIdx);
  view.setUint8(1, b.type);
  view.setUint16(2, b.freqHz, true);
  view.setUint16(4, Math.round(b.q * 100), true);
  view.setInt16(6, Math.round(b.gainDb * 10), true);
  return buf;
}

/**
 * @param {Uint8Array} payload
 * @param {number} [off=0]
 * @returns {SetEqBandAck}
 */
export function decodeSetEqBandAck(payload, off = 0) {
  assertBytesAvailable(payload, off, 1 + EQ_BAND_BYTES, "decodeSetEqBandAck");
  const view = new DataView(payload.buffer, payload.byteOffset + off, 1 + EQ_BAND_BYTES);
  return {
    status: view.getUint8(0),
    bandIdx: view.getUint8(1),
    band: sanitizeBand({
      type: view.getUint8(2),
      freqHz: view.getUint16(3, true),
      q: view.getUint16(5, true) / 100,
      gainDb: view.getInt16(7, true) / 10,
    }),
  };
}

/**
 * @param {Uint8Array} payload
 * @param {number} [off=0]
 * @returns {DeviceInfo}
 */
export function decodeInfo(payload, off = 0) {
  assertBytesAvailable(payload, off, INFO_PAYLOAD_BYTES, "decodeInfo");
  const view = new DataView(payload.buffer, payload.byteOffset + off, INFO_PAYLOAD_BYTES);
  return {
    protoVer: view.getUint8(0),
    maxBands: view.getUint8(1),
    flags: view.getUint16(2, true),
    fwMajor: view.getUint8(4),
    fwMinor: view.getUint8(5),
    fwPatch: view.getUint8(6),
    sampleRateHz: view.getUint32(8, true),
    streaming: view.getUint8(12) !== 0,
    volReg: view.getUint8(13),
    powerState: view.getUint8(14),
    dmaCycles: view.getUint32(16, true),
    isrCycles: view.getUint32(20, true),
    usbCycles: view.getUint32(24, true),
    stackUsedBytes: view.getUint32(28, true),
    underruns: view.getUint32(32, true),
    nvmWrites: view.getUint32(36, true),
    nvmErases: view.getUint32(40, true),
  };
}

/**
 * @param {Uint8Array} payload
 * @param {number} [off=0]
 * @returns {NvmSaveResponse}
 */
export function decodeNvmSaveResponse(payload, off = 0) {
  assertBytesAvailable(payload, off, 1, "decodeNvmSaveResponse");
  const status = payload[off];
  if (payload.byteLength - off < NVM_SAVE_RSP_BYTES) {
    return { status, writes: null, erases: null };
  }
  const view = new DataView(payload.buffer, payload.byteOffset + off, NVM_SAVE_RSP_BYTES);
  return {
    status,
    writes: view.getUint32(1, true),
    erases: view.getUint32(5, true),
  };
}

/**
 * @param {number} opcode
 * @param {number} seq
 * @param {Uint8Array} [payload]
 * @returns {Uint8Array}
 */
export function buildFrame(opcode, seq, payload = new Uint8Array(0)) {
  if (payload.byteLength > MAX_PAYLOAD_BYTES) {
    throw new RangeError(
      `Payload length ${payload.byteLength} exceeds MAX_PAYLOAD_BYTES (${MAX_PAYLOAD_BYTES})`,
    );
  }
  const total = HEADER_BYTES + payload.byteLength + CRC_BYTES;
  const frame = new Uint8Array(total);
  const view = new DataView(frame.buffer);
  frame[0] = MAGIC_0;
  frame[1] = MAGIC_1;
  frame[2] = PROTO_VER;
  frame[3] = opcode & 0xff;
  view.setUint16(4, seq & 0xffff, true);
  view.setUint16(6, payload.byteLength, true);
  frame.set(payload, HEADER_BYTES);
  const crc = computeCrc32(frame, HEADER_BYTES + payload.byteLength);
  view.setUint32(HEADER_BYTES + payload.byteLength, crc, true);
  return frame;
}

/**
 * Single-pass offset scanner that extracts the next valid CLAK2 frame from `rxBuf`.
 * Keeps trailing bytes when an incomplete frame or lone MAGIC_0 byte is present.
 * Surfaces `versionMismatch` when a CRC-valid frame arrives with an unexpected `PROTO_VER`.
 *
 * @param {Uint8Array} rxBuf
 * @returns {ExtractResult}
 */
export function tryExtractFrame(rxBuf) {
  const len = rxBuf.length;
  let start = 0;

  while (start + 1 < len) {
    if (rxBuf[start] !== MAGIC_0 || rxBuf[start + 1] !== MAGIC_1) {
      start += 1;
      continue;
    }
    const avail = len - start;
    if (avail < HEADER_BYTES) {
      return { frame: null, remaining: rxBuf.slice(start), versionMismatch: null };
    }
    const ver = rxBuf[start + 2] ?? 0;
    const opcode = rxBuf[start + 3] ?? 0;
    const view = new DataView(rxBuf.buffer, rxBuf.byteOffset + start, avail);
    const seq = view.getUint16(4, true);
    const payloadLen = view.getUint16(6, true);
    if (payloadLen > MAX_PAYLOAD_BYTES) {
      start += 1;
      continue;
    }
    const total = HEADER_BYTES + payloadLen + CRC_BYTES;
    if (avail < total) {
      if (ver !== PROTO_VER) {
        start += 1;
        continue;
      }
      return { frame: null, remaining: rxBuf.slice(start), versionMismatch: null };
    }
    const expectedCrc = computeCrc32(rxBuf.subarray(start, start + HEADER_BYTES + payloadLen));
    const actualCrc = view.getUint32(HEADER_BYTES + payloadLen, true);
    if (expectedCrc !== actualCrc) {
      start += 1;
      continue;
    }
    if (ver !== PROTO_VER) {
      return { frame: null, remaining: rxBuf.slice(start + total), versionMismatch: ver };
    }
    return {
      frame: {
        opcode,
        seq,
        payload: rxBuf.slice(start + HEADER_BYTES, start + HEADER_BYTES + payloadLen),
      },
      remaining: rxBuf.slice(start + total),
      versionMismatch: null,
    };
  }

  const remaining = len > 0 && rxBuf[len - 1] === MAGIC_0 ? rxBuf.slice(len - 1) : new Uint8Array(0);
  return { frame: null, remaining, versionMismatch: null };
}

/**
 * @param {number} sampleRateHz
 * @returns {number}
 */
export function computeBudgetCycles(sampleRateHz) {
  if (!Number.isFinite(sampleRateHz) || sampleRateHz <= 0) {
    return Math.round((CPU_CLOCK_HZ * DMA_HALF_FRAMES) / 96000);
  }
  return Math.round((CPU_CLOCK_HZ * DMA_HALF_FRAMES) / sampleRateHz);
}

/**
 * @param {number} volReg
 * @returns {string}
 */
export function formatVolumeDb(volReg) {
  if (volReg === 0xff) {
    return "Muted";
  }
  const volDb = 24.0 - 0.5 * volReg;
  return `${volDb >= 0 ? "+" : ""}${volDb.toFixed(1)} dB`;
}

/**
 * @param {number} powerState
 * @returns {PowerStateMeta}
 */
export function getPowerStateMeta(powerState) {
  return (
    POWER_STATES[powerState] || {
      id: powerState,
      label: `Unknown (${powerState})`,
      severity: "warn",
    }
  );
}

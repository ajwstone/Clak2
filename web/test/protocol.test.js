import assert from "node:assert/strict";
import path from "node:path";
import { describe, it } from "node:test";

import { resolveStaticPath } from "../serve.mjs";
import {
  DSP_CONFIG_BYTES,
  EQ_BAND_BYTES,
  GLOBAL_BYTES,
  INFO_FLAGS,
  INFO_PAYLOAD_BYTES,
  MAX_PAYLOAD_BYTES,
  NUM_BANDS,
  NVM_SAVE_RSP_BYTES,
  OPCODE,
  PROTO_VER,
  STATUS,
  buildFrame,
  computeBudgetCycles,
  computeCrc32,
  configEquals,
  decodeDspConfig,
  decodeGlobals,
  decodeInfo,
  decodeNvmSaveResponse,
  decodeSetEqBandAck,
  encodeDspConfig,
  encodeGlobals,
  encodeSetEqBand,
  finiteOr,
  formatVolumeDb,
  getPowerStateMeta,
  makeDefaultConfig,
  sanitizeBand,
  sanitizeConfig,
  tryExtractFrame,
} from "../src/protocol.js";

function concatBytes(...arrays) {
  const total = arrays.reduce((sum, a) => sum + a.length, 0);
  const out = new Uint8Array(total);
  let offset = 0;
  for (const a of arrays) {
    out.set(a, offset);
    offset += a.length;
  }
  return out;
}

describe("protocol CRC-32", () => {
  it("matches standard IEEE 802.3 test vectors", () => {
    const vector = new TextEncoder().encode("123456789");
    assert.equal(computeCrc32(vector), 0xcbf43926);
    assert.equal(computeCrc32(new Uint8Array(0)), 0x00000000);
  });

  it("produces valid CRC over a GET_INFO frame body", () => {
    const frame = buildFrame(OPCODE.GET_INFO, 7);
    assert.equal(frame.length, 12);
    assert.equal(frame[0], 0x43); // 'C'
    assert.equal(frame[1], 0x32); // '2'
    assert.equal(frame[2], PROTO_VER);
    assert.equal(frame[3], OPCODE.GET_INFO);
    const view = new DataView(frame.buffer);
    assert.equal(view.getUint16(4, true), 7);
    assert.equal(view.getUint16(6, true), 0);
    assert.equal(view.getUint32(8, true), computeCrc32(frame.subarray(0, 8)));
  });
});

describe("finiteOr and sanitization", () => {
  it("preserves numeric zero while falling back for missing/non-finite values", () => {
    assert.equal(finiteOr(0, 1000), 0);
    assert.equal(finiteOr("0", 1000), 0);
    assert.equal(finiteOr(null, 1000), 1000);
    assert.equal(finiteOr(undefined, 1000), 1000);
    assert.equal(finiteOr("", 1000), 1000);
    assert.equal(finiteOr("   ", 1000), 1000);
    assert.equal(finiteOr(Number.NaN, 1000), 1000);
    assert.equal(finiteOr(Number.POSITIVE_INFINITY, 1000), 1000);
  });

  it("clamps zero and out-of-range band fields to dsp_codec.hpp limits", () => {
    assert.deepEqual(sanitizeBand({ type: 0, freqHz: 0, q: 0, gainDb: 0 }), {
      type: 0,
      freqHz: 10,
      q: 0.1,
      gainDb: 0,
    });
    assert.deepEqual(sanitizeBand({ type: 99, freqHz: 50000, q: 99, gainDb: -40 }), {
      type: 5,
      freqHz: 22000,
      q: 20,
      gainDb: -24,
    });
    assert.deepEqual(sanitizeBand({ type: "", freqHz: Number.NaN, q: null, gainDb: undefined }), {
      type: 0,
      freqHz: 1000,
      q: 0.71,
      gainDb: 0,
    });
    assert.deepEqual(sanitizeBand(null), {
      type: 0,
      freqHz: 1000,
      q: 0.71,
      gainDb: 0,
    });
  });

  it("sanitizes full config and compares canonical wire equality", () => {
    const cfg = sanitizeConfig({
      crossfeed: 9,
      softClipper: 1,
      eqEnabled: true,
      preampDb: 12,
      bands: [{ type: 1, freqHz: 1000, q: 1.414, gainDb: -3.26 }],
    });
    assert.equal(cfg.crossfeed, 4);
    assert.equal(cfg.softClipper, true);
    assert.equal(cfg.preampDb, 6);
    assert.equal(cfg.bands.length, NUM_BANDS);
    assert.equal(cfg.bands[0].q, 1.41);
    assert.equal(cfg.bands[0].gainDb, -3.3);

    const a = makeDefaultConfig();
    const b = makeDefaultConfig();
    assert.equal(configEquals(a, b), true);
    b.bands[3].gainDb = 0.04; // rounds to 0.0 on wire
    assert.equal(configEquals(a, b), true);
    b.bands[3].gainDb = 0.2;
    assert.equal(configEquals(a, b), false);
    b.bands[3].gainDb = 0;
    b.preampDb = -1.5;
    assert.equal(configEquals(a, b), false);
  });
});

describe("binary wire codecs", () => {
  it("round-trips 88-byte DspConfig matching firmware layout", () => {
    const cfg = makeDefaultConfig();
    cfg.crossfeed = 4;
    cfg.softClipper = true;
    cfg.eqEnabled = true;
    cfg.preampDb = -4.5;
    cfg.bands[0] = { type: 2, freqHz: 105, q: 0.71, gainDb: 5.5 };
    cfg.bands[9] = { type: 3, freqHz: 12000, q: 1.25, gainDb: -2.3 };

    const bytes = encodeDspConfig(cfg);
    assert.equal(bytes.byteLength, DSP_CONFIG_BYTES);
    assert.equal(bytes[0], 4);
    assert.equal(bytes[1], 1);
    assert.equal(bytes[2], 1);
    assert.equal(bytes[3], NUM_BANDS);

    const decoded = decodeDspConfig(bytes);
    assert.deepEqual(decoded, cfg);
    assert.throws(() => decodeDspConfig(new Uint8Array(87)), RangeError);
  });

  it("round-trips 6-byte Globals", () => {
    const cfg = { crossfeed: 3, softClipper: true, eqEnabled: false, preampDb: -6.2 };
    const bytes = encodeGlobals(cfg);
    assert.equal(bytes.byteLength, GLOBAL_BYTES);
    assert.deepEqual(decodeGlobals(bytes), cfg);
    assert.throws(() => decodeGlobals(new Uint8Array(5)), RangeError);
  });

  it("encodes 8-byte SET_EQ_BAND and decodes 9-byte ACK", () => {
    const band = { type: 1, freqHz: 3163, q: 2.5, gainDb: -4.8 };
    const bytes = encodeSetEqBand(5, band);
    assert.equal(bytes.byteLength, EQ_BAND_BYTES);
    assert.equal(bytes[0], 5);
    assert.equal(bytes[1], 1);

    const ack = new Uint8Array(9);
    ack[0] = STATUS.OK;
    ack.set(bytes, 1);
    assert.deepEqual(decodeSetEqBandAck(ack), { status: STATUS.OK, bandIdx: 5, band });

    assert.throws(() => encodeSetEqBand(-1, band), RangeError);
    assert.throws(() => encodeSetEqBand(10, band), RangeError);
    assert.throws(() => decodeSetEqBandAck(new Uint8Array(8)), RangeError);
  });

  it("decodes 44-byte GET_INFO payload", () => {
    const buf = new Uint8Array(INFO_PAYLOAD_BYTES);
    const v = new DataView(buf.buffer);
    v.setUint8(0, 1);
    v.setUint8(1, 10);
    v.setUint16(2, INFO_FLAGS.HAS_NVM, true);
    v.setUint8(4, 2);
    v.setUint8(5, 1);
    v.setUint8(6, 0);
    v.setUint32(8, 96000, true);
    v.setUint8(12, 1);
    v.setUint8(13, 48);
    v.setUint8(14, 3);
    v.setUint32(16, 48275, true);
    v.setUint32(20, 51467, true);
    v.setUint32(24, 2623, true);
    v.setUint32(28, 1764, true);
    v.setUint32(32, 0, true);
    v.setUint32(36, 4, true);
    v.setUint32(40, 1, true);

    assert.deepEqual(decodeInfo(buf), {
      protoVer: 1,
      maxBands: 10,
      flags: 0x0001,
      fwMajor: 2,
      fwMinor: 1,
      fwPatch: 0,
      sampleRateHz: 96000,
      streaming: true,
      volReg: 48,
      powerState: 3,
      dmaCycles: 48275,
      isrCycles: 51467,
      usbCycles: 2623,
      stackUsedBytes: 1764,
      underruns: 0,
      nvmWrites: 4,
      nvmErases: 1,
    });
    assert.throws(() => decodeInfo(new Uint8Array(43)), RangeError);
  });

  it("decodes 9-byte and 1-byte NVM_SAVE responses", () => {
    const full = new Uint8Array(NVM_SAVE_RSP_BYTES);
    const v = new DataView(full.buffer);
    v.setUint8(0, STATUS.OK);
    v.setUint32(1, 12, true);
    v.setUint32(5, 2, true);
    assert.deepEqual(decodeNvmSaveResponse(full), { status: STATUS.OK, writes: 12, erases: 2 });

    assert.deepEqual(decodeNvmSaveResponse(new Uint8Array([STATUS.NOT_SUPPORTED])), {
      status: STATUS.NOT_SUPPORTED,
      writes: null,
      erases: null,
    });
    assert.throws(() => decodeNvmSaveResponse(new Uint8Array(0)), RangeError);
  });
});

describe("framing and resynchronization", () => {
  it("rejects oversized payload in buildFrame", () => {
    assert.throws(
      () => buildFrame(OPCODE.SET_DSP_CONFIG, 1, new Uint8Array(MAX_PAYLOAD_BYTES + 1)),
      RangeError,
    );
  });

  it("resyncs past garbage, bad version, oversized length, and corrupt CRC", () => {
    const badVer = buildFrame(OPCODE.GET_INFO, 1);
    badVer[2] = 99;

    const badLen = buildFrame(OPCODE.GET_INFO, 2);
    new DataView(badLen.buffer).setUint16(6, 250, true);

    const badCrc = buildFrame(OPCODE.GET_INFO, 3);
    badCrc[badCrc.length - 1] ^= 0xff;

    const good1 = buildFrame(OPCODE.GET_INFO, 10, new Uint8Array([0xaa, 0xbb]));
    const good2 = buildFrame(OPCODE.RESET_DSP, 11, new Uint8Array([0x00]));
    const stream = concatBytes(new Uint8Array([0x00, 0xff, 0x43]), badVer, badLen, badCrc, good1, good2);

    const r1 = tryExtractFrame(stream);
    assert.ok(r1.frame);
    assert.equal(r1.frame.opcode, OPCODE.GET_INFO);
    assert.equal(r1.frame.seq, 10);
    assert.deepEqual(Array.from(r1.frame.payload), [0xaa, 0xbb]);

    const r2 = tryExtractFrame(r1.remaining);
    assert.ok(r2.frame);
    assert.equal(r2.frame.opcode, OPCODE.RESET_DSP);
    assert.equal(r2.frame.seq, 11);
    assert.deepEqual(Array.from(r2.frame.payload), [0x00]);
    assert.equal(r2.remaining.length, 0);
  });

  it("preserves partial frames and trailing MAGIC_0 byte across chunks", () => {
    const full = buildFrame(OPCODE.SET_GLOBAL, 42, new Uint8Array([1, 2, 3]));
    const half1 = full.subarray(0, 5);
    const half2 = full.subarray(5);

    const r1 = tryExtractFrame(half1);
    assert.equal(r1.frame, null);
    assert.equal(r1.remaining.length, 5);

    const r2 = tryExtractFrame(concatBytes(r1.remaining, half2));
    assert.ok(r2.frame);
    assert.equal(r2.frame.seq, 42);
    assert.deepEqual(Array.from(r2.frame.payload), [1, 2, 3]);

    const lone = tryExtractFrame(new Uint8Array([0x11, 0x22, 0x43]));
    assert.equal(lone.frame, null);
    assert.equal(lone.versionMismatch, null);
    assert.deepEqual(Array.from(lone.remaining), [0x43]);
  });

  it("surfaces versionMismatch for a CRC-valid frame with unexpected PROTO_VER", () => {
    const v2 = buildFrame(OPCODE.GET_INFO, 7);
    v2[2] = 2;
    const crc = computeCrc32(v2, v2.length - 4);
    new DataView(v2.buffer).setUint32(v2.length - 4, crc, true);

    const res = tryExtractFrame(v2);
    assert.equal(res.frame, null);
    assert.equal(res.versionMismatch, 2);
    assert.equal(res.remaining.length, 0);
  });
});

describe("telemetry and static path helpers", () => {
  it("computes sample-rate-aware DMA cycle budgets", () => {
    assert.equal(computeBudgetCycles(48000), 245760);
    assert.equal(computeBudgetCycles(96000), 122880);
    assert.equal(computeBudgetCycles(0), 122880);
  });

  it("formats PCM5122 volume register and PowerState metadata", () => {
    assert.equal(formatVolumeDb(0xff), "Muted");
    assert.equal(formatVolumeDb(48), "+0.0 dB");
    assert.equal(formatVolumeDb(0), "+24.0 dB");
    assert.equal(formatVolumeDb(88), "-20.0 dB");
    assert.equal(getPowerStateMeta(2).label, "Ready");
    assert.equal(getPowerStateMeta(4).severity, "err");
    assert.equal(getPowerStateMeta(99).severity, "warn");
  });

  it("rejects path traversal and null bytes in resolveStaticPath", () => {
    const root = "/srv/clak2/web";
    assert.equal(resolveStaticPath(root, "/"), path.resolve(root, "index.html"));
    assert.equal(resolveStaticPath(root, "/src/protocol.js?v=1"), path.resolve(root, "src/protocol.js"));
    assert.equal(resolveStaticPath(root, "/../etc/passwd"), null);
    assert.equal(resolveStaticPath(root, "/%2e%2e/secret"), null);
    assert.equal(resolveStaticPath(root, "/index.html\0.txt"), null);
    assert.equal(resolveStaticPath(root, "/%E0%A4%A"), null);
  });

  it("rejects out-of-bounds or invalid length in computeCrc32", () => {
    const sample = new Uint8Array([1, 2, 3, 4]);
    assert.throws(() => computeCrc32(sample, -1), RangeError);
    assert.throws(() => computeCrc32(sample, 1.5), RangeError);
    assert.throws(() => computeCrc32(sample, 5), RangeError);
  });
});

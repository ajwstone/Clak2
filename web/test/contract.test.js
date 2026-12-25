import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import readline from "node:readline";
import { after, describe, it } from "node:test";
import { fileURLToPath } from "node:url";

import {
  BOUNDS,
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
  USB_EP_IN,
  USB_EP_OUT,
  USB_ITF_VENDOR,
  USB_PID,
  USB_VID,
  buildFrame,
  configEquals,
  decodeDspConfig,
  decodeGlobals,
  decodeInfo,
  decodeNvmSaveResponse,
  decodeSetEqBandAck,
  encodeDspConfig,
  encodeGlobals,
  encodeSetEqBand,
  makeDefaultConfig,
  tryExtractFrame,
} from "../src/protocol.js";
import { Clak2Transport } from "../src/transport.js";

const TEST_DIR = path.dirname(fileURLToPath(import.meta.url));
const WEB_DIR = path.resolve(TEST_DIR, "..");
const FW_DIR = path.resolve(WEB_DIR, "..", "firmware");
const BRIDGE_PATH =
  process.env.CLAK2_WEBUSB_BRIDGE ||
  path.join(FW_DIR, "build_host", "clak2_webusb_bridge");
const REQUIRE_CONTRACT = process.env.CLAK2_REQUIRE_CONTRACT === "1";
const PY_HIL_PATH = path.join(FW_DIR, "scripts", "hil", "webusb_test.py");

function toHex(bytes) {
  return Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength).toString("hex");
}

function fromHex(hex) {
  const buf = Buffer.from(hex, "hex");
  return new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength);
}

class BridgeClient {
  constructor(binaryPath) {
    this.proc = spawn(binaryPath, [], { stdio: ["pipe", "pipe", "pipe"] });
    this.rl = readline.createInterface({ input: this.proc.stdout });
    this.pending = [];
    this.stderr = "";
    this.closed = false;

    this.proc.stderr.on("data", (chunk) => {
      this.stderr += chunk.toString("utf8");
    });

    this.rl.on("line", (line) => {
      const waiter = this.pending.shift();
      if (waiter) {
        waiter.resolve(line.trim());
      }
    });

    this.proc.on("close", (code) => {
      this.closed = true;
      while (this.pending.length > 0) {
        const waiter = this.pending.shift();
        waiter.reject(new Error(`Bridge exited (code=${code}): ${this.stderr}`));
      }
    });
  }

  sendLine(line) {
    if (this.closed) {
      return Promise.reject(new Error(`Bridge already closed: ${this.stderr}`));
    }
    return new Promise((resolve, reject) => {
      this.pending.push({ resolve, reject });
      this.proc.stdin.write(`${line}\n`);
    });
  }

  async setTime(ms) {
    const rsp = await this.sendLine(`TIME ${ms}`);
    assert.equal(rsp, "OK");
  }

  async sendRawFrame(bytes) {
    const line = await this.sendLine(`FRAME ${toHex(bytes)}`);
    if (line === "EMPTY") {
      return new Uint8Array(0);
    }
    assert.ok(line.startsWith("RSP "), `Unexpected bridge reply: ${line}`);
    return fromHex(line.slice(4));
  }

  async roundTrip(opcode, seq, payload = new Uint8Array(0)) {
    const tx = buildFrame(opcode, seq, payload);
    const rx = await this.sendRawFrame(tx);
    assert.ok(rx.byteLength > 0, `Expected reply for opcode 0x${opcode.toString(16)}`);
    const { frame, remaining } = tryExtractFrame(rx);
    assert.ok(frame !== null, `Failed to decode C++ reply for opcode 0x${opcode.toString(16)}`);
    assert.equal(remaining.byteLength, 0);
    assert.equal(frame.opcode, opcode);
    assert.equal(frame.seq, seq);
    return frame.payload;
  }

  async close() {
    if (!this.closed) {
      try {
        this.proc.stdin.write("QUIT\n");
        this.proc.stdin.end();
      } catch {
        // ignore if pipe already closed
      }
      await new Promise((resolve) => this.proc.once("close", resolve));
    }
    this.rl.close();
  }
}

const bridgeExists = fs.existsSync(BRIDGE_PATH);

describe("C++ <-> JS WebUSB protocol contract", () => {
  if (!bridgeExists && REQUIRE_CONTRACT) {
    it("requires built clak2_webusb_bridge binary when CLAK2_REQUIRE_CONTRACT=1", () => {
      assert.fail(
        `Missing ${BRIDGE_PATH}. Build host-tests preset (cmake --build --preset host-tests) first.`,
      );
    });
    return;
  }

  if (!bridgeExists) {
    it("skipped because clak2_webusb_bridge is not built", { skip: true }, () => {});
    return;
  }

  const bridge = new BridgeClient(BRIDGE_PATH);
  after(async () => {
    await bridge.close();
  });

  it("decodes GET_INFO across all 17 fields identically", async () => {
    const payload = await bridge.roundTrip(OPCODE.GET_INFO, 1);
    assert.equal(payload.byteLength, INFO_PAYLOAD_BYTES);
    const info = decodeInfo(payload);
    assert.deepEqual(info, {
      protoVer: PROTO_VER,
      maxBands: NUM_BANDS,
      flags: INFO_FLAGS.HAS_NVM,
      fwMajor: 2,
      fwMinor: 1,
      fwPatch: 0,
      sampleRateHz: 96000,
      streaming: true,
      volReg: 48,
      powerState: 3,
      dmaCycles: 38065,
      isrCycles: 41256,
      usbCycles: 2625,
      stackUsedBytes: 824,
      underruns: 0,
      nvmWrites: 0,
      nvmErases: 0,
    });
  });

  it("round-trips a full 10-band mixed DSP config across SET/GET_DSP_CONFIG", async () => {
    const cfg = {
      crossfeed: 4,
      softClipper: true,
      eqEnabled: true,
      preampDb: -7.5,
      bands: [
        { type: 2, freqHz: 105, q: 0.71, gainDb: 5.5 },
        { type: 1, freqHz: 215, q: 1.4, gainDb: -2.3 },
        { type: 1, freqHz: 640, q: 2.0, gainDb: 1.2 },
        { type: 1, freqHz: 1850, q: 3.5, gainDb: -4.1 },
        { type: 1, freqHz: 3400, q: 1.15, gainDb: 3.0 },
        { type: 3, freqHz: 8500, q: 0.71, gainDb: -1.5 },
        { type: 4, freqHz: 18000, q: 0.71, gainDb: 0.0 },
        { type: 5, freqHz: 25, q: 0.71, gainDb: 0.0 },
        { type: 0, freqHz: 1000, q: 0.71, gainDb: 0.0 },
        { type: 1, freqHz: 12000, q: 5.25, gainDb: -6.0 },
      ],
    };

    const setPayload = await bridge.roundTrip(OPCODE.SET_DSP_CONFIG, 2, encodeDspConfig(cfg));
    assert.equal(setPayload.byteLength, 1 + DSP_CONFIG_BYTES);
    assert.equal(setPayload[0], STATUS.OK);
    const echoed = decodeDspConfig(setPayload, 1);
    assert.ok(configEquals(echoed, cfg), "SET_DSP_CONFIG echo mismatch");

    const getPayload = await bridge.roundTrip(OPCODE.GET_DSP_CONFIG, 3);
    assert.equal(getPayload.byteLength, DSP_CONFIG_BYTES);
    const fetched = decodeDspConfig(getPayload);
    assert.ok(configEquals(fetched, cfg), "GET_DSP_CONFIG readback mismatch");
  });

  it("handles SET_EQ_BAND valid update and out-of-range BAD_ARG rejection", async () => {
    const band = { type: 1, freqHz: 4200, q: 2.75, gainDb: 3.5 };
    const ackPayload = await bridge.roundTrip(OPCODE.SET_EQ_BAND, 4, encodeSetEqBand(3, band));
    assert.equal(ackPayload.byteLength, 1 + EQ_BAND_BYTES);
    const ack = decodeSetEqBandAck(ackPayload);
    assert.equal(ack.status, STATUS.OK);
    assert.equal(ack.bandIdx, 3);
    assert.deepEqual(ack.band, band);

    const readback = decodeDspConfig(await bridge.roundTrip(OPCODE.GET_DSP_CONFIG, 5));
    assert.deepEqual(readback.bands[3], band);

    // Raw invalid band index (10) bypassing JS range check must trigger C++ BAD_ARG
    const badBandPayload = new Uint8Array(EQ_BAND_BYTES);
    badBandPayload[0] = NUM_BANDS;
    const errPayload = await bridge.roundTrip(OPCODE.SET_EQ_BAND, 6, badBandPayload);
    assert.deepEqual(Array.from(errPayload), [STATUS.BAD_ARG]);
  });

  it("handles SET_GLOBAL and RESET_DSP consistently", async () => {
    const globals = { crossfeed: 2, softClipper: false, eqEnabled: false, preampDb: -3.2 };
    const setPayload = await bridge.roundTrip(OPCODE.SET_GLOBAL, 7, encodeGlobals(globals));
    assert.equal(setPayload.byteLength, 1 + GLOBAL_BYTES);
    assert.equal(setPayload[0], STATUS.OK);
    assert.deepEqual(decodeGlobals(setPayload, 1), globals);

    const afterGlobal = decodeDspConfig(await bridge.roundTrip(OPCODE.GET_DSP_CONFIG, 8));
    assert.equal(afterGlobal.crossfeed, 2);
    assert.equal(afterGlobal.softClipper, false);
    assert.equal(afterGlobal.eqEnabled, false);
    assert.equal(afterGlobal.preampDb, -3.2);

    const resetPayload = await bridge.roundTrip(OPCODE.RESET_DSP, 9);
    assert.equal(resetPayload.byteLength, 1 + DSP_CONFIG_BYTES);
    assert.equal(resetPayload[0], STATUS.OK);
    assert.ok(configEquals(decodeDspConfig(resetPayload, 1), makeDefaultConfig()));
  });

  it("executes PresetNvmStore NVM_SAVE lifecycle (OK -> NO_CHANGE -> RATE_LIMITED -> OK)", async () => {
    await bridge.setTime(10000);
    const cfg1 = makeDefaultConfig();
    cfg1.eqEnabled = true;
    cfg1.preampDb = -2.0;
    await bridge.roundTrip(OPCODE.SET_DSP_CONFIG, 10, encodeDspConfig(cfg1));

    const save1 = decodeNvmSaveResponse(await bridge.roundTrip(OPCODE.NVM_SAVE, 11));
    assert.deepEqual(save1, { status: STATUS.OK, writes: 1, erases: 0 });

    const dedup = decodeNvmSaveResponse(await bridge.roundTrip(OPCODE.NVM_SAVE, 12));
    assert.deepEqual(dedup, { status: STATUS.NO_CHANGE, writes: 1, erases: 0 });

    await bridge.setTime(10500);
    const cfg2 = makeDefaultConfig();
    cfg2.crossfeed = 3;
    await bridge.roundTrip(OPCODE.SET_DSP_CONFIG, 13, encodeDspConfig(cfg2));

    const limited = decodeNvmSaveResponse(await bridge.roundTrip(OPCODE.NVM_SAVE, 14));
    assert.deepEqual(limited, { status: STATUS.RATE_LIMITED, writes: 1, erases: 0 });

    await bridge.setTime(12500);
    const save2 = decodeNvmSaveResponse(await bridge.roundTrip(OPCODE.NVM_SAVE, 15));
    assert.deepEqual(save2, { status: STATUS.OK, writes: 2, erases: 0 });

    const info = decodeInfo(await bridge.roundTrip(OPCODE.GET_INFO, 16));
    assert.equal(info.nvmWrites, 2);
    assert.equal(info.nvmErases, 0);
  });

  it("reports BAD_LEN, UNKNOWN_OP, and silently drops corrupted CRC-32 frames", async () => {
    const badLen = await bridge.roundTrip(OPCODE.GET_INFO, 20, new Uint8Array([0x01]));
    assert.deepEqual(Array.from(badLen), [STATUS.BAD_LEN]);

    const unknownOp = await bridge.roundTrip(0x7f, 21);
    assert.deepEqual(Array.from(unknownOp), [STATUS.UNKNOWN_OP]);

    const badCrc = buildFrame(OPCODE.GET_INFO, 22);
    badCrc[badCrc.length - 1] ^= 0xff;
    const dropped = await bridge.sendRawFrame(badCrc);
    assert.equal(dropped.byteLength, 0);
  });

  it("drives Clak2Transport with chunked 17-byte IN transfers against live C++ bridge", async () => {
    let pendingRx = new Uint8Array(0);
    const mockDevice = {
      vendorId: USB_VID,
      productId: USB_PID,
      productName: "CLAK2 Contract Mock",
      configuration: 1,
      opened: true,
      async open() {},
      async selectConfiguration() {},
      async claimInterface() {},
      async releaseInterface() {},
      async close() {},
      async transferOut(ep, data) {
        assert.equal(ep, USB_EP_OUT);
        const bytes = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
        pendingRx = await bridge.sendRawFrame(bytes);
        return { status: "ok", bytesWritten: bytes.byteLength };
      },
      async transferIn(ep, maxLen) {
        assert.equal(ep, USB_EP_IN);
        const n = Math.min(17, maxLen, pendingRx.byteLength);
        const chunk = pendingRx.slice(0, n);
        pendingRx = pendingRx.slice(n);
        return {
          status: "ok",
          data: new DataView(chunk.buffer, chunk.byteOffset, chunk.byteLength),
        };
      },
    };

    const transport = new Clak2Transport({ usb: null });
    await transport.connect(mockDevice);
    const info = await transport.getInfo();
    assert.equal(info.protoVer, PROTO_VER);
    assert.equal(info.nvmWrites, 2);

    const cfg = makeDefaultConfig();
    cfg.crossfeed = 1;
    cfg.eqEnabled = true;
    cfg.bands[0] = { type: 1, freqHz: 500, q: 1.25, gainDb: 2.5 };
    const setRes = await transport.setDspConfig(cfg);
    assert.equal(setRes.status, STATUS.OK);
    assert.ok(configEquals(setRes.config, cfg));

    const roundTripped = await transport.getDspConfig();
    assert.ok(configEquals(roundTripped, cfg));
    await transport.disconnect();
  });
});

describe("Python HIL webusb_test.py constant parity", () => {
  it("matches every wire constant declared in protocol.js", () => {
    const py = fs.readFileSync(PY_HIL_PATH, "utf8");
    const parseIntConst = (name) => {
      const m = py.match(new RegExp(`^${name}\\s*=\\s*(0x[0-9a-fA-F]+|\\d+)`, "m"));
      assert.ok(m, `Missing ${name} in webusb_test.py`);
      return Number(m[1]);
    };
    const parseStrConst = (name) => {
      const m = py.match(new RegExp(`^${name}\\s*=\\s*"([0-9a-fA-F]+)"`, "m"));
      assert.ok(m, `Missing ${name} in webusb_test.py`);
      return parseInt(m[1], 16);
    };

    assert.equal(parseStrConst("USB_VID"), USB_VID);
    assert.equal(parseStrConst("USB_PID"), USB_PID);
    assert.equal(parseIntConst("ITF_VENDOR_WEBUSB"), USB_ITF_VENDOR);
    assert.equal(parseIntConst("EP_OUT_VENDOR"), USB_EP_OUT);
    assert.equal(parseIntConst("EP_IN_VENDOR") & 0x7f, USB_EP_IN);

    assert.equal(parseIntConst("WEBUSB_PROTO_VER"), PROTO_VER);
    assert.equal(parseIntConst("WEBUSB_MAX_PAYLOAD"), MAX_PAYLOAD_BYTES);
    assert.equal(parseIntConst("EXPECTED_MAX_BANDS"), NUM_BANDS);
    assert.equal(parseIntConst("FLAG_HAS_NVM"), INFO_FLAGS.HAS_NVM);

    assert.equal(parseIntConst("INFO_PAYLOAD_BYTES"), INFO_PAYLOAD_BYTES);
    assert.equal(parseIntConst("DSP_CONFIG_BYTES"), DSP_CONFIG_BYTES);
    assert.equal(parseIntConst("EQ_BAND_BYTES"), EQ_BAND_BYTES);
    assert.equal(parseIntConst("GLOBAL_BYTES"), GLOBAL_BYTES);
    assert.equal(parseIntConst("NVM_SAVE_RSP_BYTES"), NVM_SAVE_RSP_BYTES);

    assert.equal(parseIntConst("OP_GET_INFO"), OPCODE.GET_INFO);
    assert.equal(parseIntConst("OP_GET_DSP_CONFIG"), OPCODE.GET_DSP_CONFIG);
    assert.equal(parseIntConst("OP_SET_DSP_CONFIG"), OPCODE.SET_DSP_CONFIG);
    assert.equal(parseIntConst("OP_SET_EQ_BAND"), OPCODE.SET_EQ_BAND);
    assert.equal(parseIntConst("OP_SET_GLOBAL"), OPCODE.SET_GLOBAL);
    assert.equal(parseIntConst("OP_RESET_DSP"), OPCODE.RESET_DSP);
    assert.equal(parseIntConst("OP_NVM_SAVE"), OPCODE.NVM_SAVE);

    assert.equal(parseIntConst("STATUS_OK"), STATUS.OK);
    assert.equal(parseIntConst("STATUS_BAD_LEN"), STATUS.BAD_LEN);
    assert.equal(parseIntConst("STATUS_BAD_ARG"), STATUS.BAD_ARG);
    assert.equal(parseIntConst("STATUS_UNKNOWN_OP"), STATUS.UNKNOWN_OP);
    assert.equal(parseIntConst("STATUS_NO_CHANGE"), STATUS.NO_CHANGE);
    assert.equal(parseIntConst("STATUS_RATE_LIMITED"), STATUS.RATE_LIMITED);
    assert.equal(parseIntConst("STATUS_FLASH_ERROR"), STATUS.FLASH_ERROR);
    assert.equal(parseIntConst("STATUS_NOT_SUPPORTED"), STATUS.NOT_SUPPORTED);

    assert.ok(BOUNDS.freqMin === 10 && BOUNDS.freqMax === 22000);
  });
});

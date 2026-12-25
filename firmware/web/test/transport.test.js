import assert from "node:assert/strict";
import { describe, it } from "node:test";

import {
  INFO_FLAGS,
  INFO_PAYLOAD_BYTES,
  OPCODE,
  STATUS,
  USB_PID,
  USB_VID,
  buildFrame,
  computeCrc32,
  encodeDspConfig,
  encodeGlobals,
  encodeSetEqBand,
  makeDefaultConfig,
  tryExtractFrame,
} from "../src/protocol.js";
import { Clak2Transport } from "../src/transport.js";

function toDataView(bytes) {
  return new DataView(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
}

function makeInfoPayload(overrides = {}) {
  const buf = new Uint8Array(INFO_PAYLOAD_BYTES);
  const v = new DataView(buf.buffer);
  v.setUint8(0, 1);
  v.setUint8(1, 10);
  v.setUint16(2, overrides.flags ?? INFO_FLAGS.HAS_NVM, true);
  v.setUint8(4, 2);
  v.setUint8(5, 1);
  v.setUint8(6, 0);
  v.setUint32(8, overrides.sampleRateHz ?? 96000, true);
  v.setUint8(12, overrides.streaming ? 1 : 0);
  v.setUint8(13, overrides.volReg ?? 48);
  v.setUint8(14, overrides.powerState ?? 2);
  return buf;
}

class MockUsbDevice {
  constructor(handler) {
    this.vendorId = USB_VID;
    this.productId = USB_PID;
    this.productName = "CLAK2 USB DAC";
    this.configuration = null;
    this.opened = false;
    this.claimed = [];
    this.released = [];
    this.handler = handler;
    this.inChunks = [];
  }

  async open() {
    this.opened = true;
  }
  async selectConfiguration() {
    this.configuration = { configurationValue: 1 };
  }
  async claimInterface(n) {
    this.claimed.push(n);
  }
  async releaseInterface(n) {
    this.released.push(n);
  }
  async close() {
    this.opened = false;
  }

  async transferOut(_ep, data) {
    const { frame } = tryExtractFrame(new Uint8Array(data));
    const replyChunks = this.handler(frame);
    this.inChunks.push(...replyChunks);
    return { status: "ok", bytesWritten: data.byteLength };
  }

  async transferIn() {
    const chunk = this.inChunks.shift() ?? new Uint8Array(0);
    return { status: "ok", data: toDataView(chunk) };
  }
}

class MockNavigatorUsb {
  constructor(device) {
    this.device = device;
    this.listeners = new Map();
  }
  async requestDevice() {
    return this.device;
  }
  async getDevices() {
    return [this.device, { vendorId: 0x1234, productId: 0x5678 }];
  }
  addEventListener(name, fn) {
    this.listeners.set(name, fn);
  }
  removeEventListener(name) {
    this.listeners.delete(name);
  }
  emitDisconnect(device) {
    const fn = this.listeners.get("disconnect");
    if (fn) fn({ device });
  }
}

describe("Clak2Transport", () => {
  it("connects, runs all 7 high-level RPCs, and disconnects cleanly", async () => {
    const cfg = makeDefaultConfig();
    cfg.eqEnabled = true;
    cfg.crossfeed = 2;
    cfg.bands[0] = { type: 1, freqHz: 1000, q: 1.4, gainDb: 3.0 };

    const device = new MockUsbDevice((req) => {
      switch (req.opcode) {
        case OPCODE.GET_INFO:
          return [buildFrame(req.opcode, req.seq, makeInfoPayload({ streaming: true }))];
        case OPCODE.GET_DSP_CONFIG:
          return [buildFrame(req.opcode, req.seq, encodeDspConfig(cfg))];
        case OPCODE.SET_DSP_CONFIG: {
          const rsp = new Uint8Array(89);
          rsp[0] = STATUS.OK;
          rsp.set(req.payload, 1);
          return [buildFrame(req.opcode, req.seq, rsp)];
        }
        case OPCODE.SET_EQ_BAND: {
          const rsp = new Uint8Array(9);
          rsp[0] = STATUS.OK;
          rsp.set(req.payload, 1);
          return [buildFrame(req.opcode, req.seq, rsp)];
        }
        case OPCODE.SET_GLOBAL: {
          const rsp = new Uint8Array(7);
          rsp[0] = STATUS.OK;
          rsp.set(req.payload, 1);
          return [buildFrame(req.opcode, req.seq, rsp)];
        }
        case OPCODE.RESET_DSP: {
          const rsp = new Uint8Array(89);
          rsp[0] = STATUS.OK;
          rsp.set(encodeDspConfig(makeDefaultConfig()), 1);
          return [buildFrame(req.opcode, req.seq, rsp)];
        }
        case OPCODE.NVM_SAVE: {
          const rsp = new Uint8Array(9);
          const v = new DataView(rsp.buffer);
          v.setUint8(0, STATUS.OK);
          v.setUint32(1, 5, true);
          v.setUint32(5, 0, true);
          return [buildFrame(req.opcode, req.seq, rsp)];
        }
        default:
          return [buildFrame(req.opcode, req.seq, new Uint8Array([STATUS.UNKNOWN_OP]))];
      }
    });

    const usb = new MockNavigatorUsb(device);
    const transport = new Clak2Transport({ usb });
    assert.equal(transport.isSupported(), true);

    const authorized = await transport.getAuthorizedDevices();
    assert.equal(authorized.length, 1);

    await transport.connect();
    assert.equal(transport.isConnected(), true);
    assert.equal(transport.getDeviceName(), "CLAK2 USB DAC");
    assert.deepEqual(device.claimed, [2]);

    const info = await transport.getInfo();
    assert.equal(info.sampleRateHz, 96000);
    assert.equal(info.streaming, true);

    assert.deepEqual(await transport.getDspConfig(), cfg);

    const setCfg = await transport.setDspConfig(cfg);
    assert.equal(setCfg.status, STATUS.OK);
    assert.deepEqual(setCfg.config, cfg);

    const setBand = await transport.setEqBand(0, cfg.bands[0]);
    assert.equal(setBand.status, STATUS.OK);
    assert.deepEqual(setBand.band, cfg.bands[0]);

    const setGlob = await transport.setGlobal(cfg);
    assert.equal(setGlob.status, STATUS.OK);
    assert.equal(setGlob.globals.crossfeed, 2);

    const reset = await transport.resetDsp();
    assert.equal(reset.status, STATUS.OK);
    assert.deepEqual(reset.config, makeDefaultConfig());

    const nvm = await transport.nvmSave();
    assert.deepEqual(nvm, { status: STATUS.OK, writes: 5, erases: 0 });

    await transport.disconnect();
    assert.equal(transport.isConnected(), false);
    assert.deepEqual(device.released, [2]);
  });

  it("serializes concurrent calls, reassembles split frames, and skips stale seq frames", async () => {
    const order = [];
    const device = new MockUsbDevice((req) => {
      order.push(req.seq);
      const stale = buildFrame(req.opcode, 999, new Uint8Array([0xff]));
      const real = buildFrame(req.opcode, req.seq, encodeSetEqBand(0, { type: 1, freqHz: 500, q: 1, gainDb: 2 }));
      // Split the real frame across two USB IN reads right after a stale frame
      const merged = new Uint8Array(stale.length + real.length);
      merged.set(stale, 0);
      merged.set(real, stale.length);
      return [merged.subarray(0, 10), merged.subarray(10)];
    });

    const transport = new Clak2Transport({ usb: new MockNavigatorUsb(device) });
    await transport.connect();

    const [r1, r2] = await Promise.all([
      transport.sendCommand(OPCODE.SET_EQ_BAND, encodeSetEqBand(0, { type: 1, freqHz: 500, q: 1, gainDb: 2 })),
      transport.sendCommand(OPCODE.SET_EQ_BAND, encodeSetEqBand(1, { type: 1, freqHz: 800, q: 1, gainDb: 1 })),
    ]);

    assert.deepEqual(order, [1, 2]);
    assert.equal(r1.byteLength, 8);
    assert.equal(r2.byteLength, 8);
    await transport.disconnect();
  });

  it("surfaces errors when disconnected, timed out, or on USB disconnect event", async () => {
    const device = new MockUsbDevice(() => []);
    const usb = new MockNavigatorUsb(device);
    const transport = new Clak2Transport({ usb });

    await assert.rejects(() => transport.getInfo(), /not connected/);

    let disconnectNotified = false;
    transport.attachDisconnectListener(() => {
      disconnectNotified = true;
    });

    await transport.connect();
    await assert.rejects(() => transport.sendCommand(OPCODE.GET_INFO, new Uint8Array(0), { maxReads: 2 }), /Timeout/);

    usb.emitDisconnect(device);
    await new Promise((r) => setTimeout(r, 10));
    assert.equal(disconnectNotified, true);
    assert.equal(transport.isConnected(), false);
  });

  it("handles missing navigator.usb, connect failure cleanup, and non-ok transfer statuses", async () => {
    const noUsb = new Clak2Transport({ usb: null });
    assert.equal(noUsb.isSupported(), false);
    assert.deepEqual(await noUsb.getAuthorizedDevices(), []);
    noUsb.attachDisconnectListener(() => {});
    noUsb.detachDisconnectListener();
    await assert.rejects(() => noUsb.connect(), /not supported/);

    // Failed claimInterface closes opened device cleanly
    const failDevice = new MockUsbDevice(() => []);
    failDevice.claimInterface = async () => {
      throw new Error("Interface busy");
    };
    const failTransport = new Clak2Transport({ usb: new MockNavigatorUsb(failDevice) });
    await assert.rejects(() => failTransport.connect(), /Interface busy/);
    assert.equal(failDevice.opened, false);

    // Non-ok OUT / IN statuses and unexpected RPC payload lengths
    const statusDevice = new MockUsbDevice(() => [new Uint8Array(0)]);
    const statusTransport = new Clak2Transport({ usb: new MockNavigatorUsb(statusDevice) });
    await statusTransport.connect();

    statusDevice.transferOut = async () => ({ status: "stall" });
    await assert.rejects(() => statusTransport.getInfo(), /USB OUT status: stall/);

    statusDevice.transferOut = async (_ep, data) => ({ status: "ok", bytesWritten: data.byteLength });
    statusDevice.transferIn = async () => ({ status: "babble" });
    await assert.rejects(() => statusTransport.getInfo(), /USB IN status: babble/);

    statusDevice.transferOut = async (_ep, data) => {
      const { frame } = tryExtractFrame(new Uint8Array(data));
      statusDevice.inChunks.push(buildFrame(frame.opcode, frame.seq, new Uint8Array([STATUS.BAD_LEN])));
      return { status: "ok", bytesWritten: data.byteLength };
    };
    statusDevice.transferIn = async () => ({
      status: "ok",
      data: toDataView(statusDevice.inChunks.shift() ?? new Uint8Array(0)),
    });

    await assert.rejects(() => statusTransport.getInfo(), /Unexpected GET_INFO/);
    await assert.rejects(() => statusTransport.getDspConfig(), /Unexpected GET_DSP_CONFIG/);
    assert.equal((await statusTransport.setDspConfig(makeDefaultConfig())).status, STATUS.BAD_LEN);
    assert.equal((await statusTransport.setEqBand(0, makeDefaultConfig().bands[0])).status, STATUS.BAD_LEN);
    assert.equal((await statusTransport.setGlobal(makeDefaultConfig())).status, STATUS.BAD_LEN);
    assert.equal((await statusTransport.resetDsp()).status, STATUS.BAD_LEN);
    assert.equal((await statusTransport.nvmSave()).status, STATUS.BAD_LEN);

    // CRC-valid unexpected protocol version rejects immediately
    statusDevice.transferOut = async (_ep, data) => {
      const { frame } = tryExtractFrame(new Uint8Array(data));
      const v2 = buildFrame(frame.opcode, frame.seq, new Uint8Array(0));
      v2[2] = 2;
      const crc = computeCrc32(v2, v2.length - 4);
      new DataView(v2.buffer).setUint32(v2.length - 4, crc, true);
      statusDevice.inChunks.push(v2);
      return { status: "ok", bytesWritten: data.byteLength };
    };
    await assert.rejects(() => statusTransport.getInfo(), /Protocol version mismatch: device speaks v2/);

    await statusTransport.disconnect();
  });
});

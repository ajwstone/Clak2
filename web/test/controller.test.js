import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { AppController, formatTelemetry } from "../src/controller.js";
import { ProfileStore } from "../src/profiles.js";
import { INFO_FLAGS, NVM_COOLDOWN_MS, STATUS, makeDefaultConfig } from "../src/protocol.js";

function makeFakeClock(startMs = 1000) {
  let nowMs = startMs;
  let nextId = 1;
  const jobs = new Map();

  const timers = {
    setTimeout(fn, ms) {
      const id = nextId++;
      jobs.set(id, { fn, due: nowMs + ms, interval: null });
      return id;
    },
    clearTimeout(id) {
      jobs.delete(id);
    },
    setInterval(fn, ms) {
      const id = nextId++;
      jobs.set(id, { fn, due: nowMs + ms, interval: ms });
      return id;
    },
    clearInterval(id) {
      jobs.delete(id);
    },
  };

  function advance(ms) {
    const target = nowMs + ms;
    while (true) {
      let earliest = null;
      let earliestId = null;
      for (const [id, job] of jobs.entries()) {
        if (job.due <= target && (earliest === null || job.due < earliest.due)) {
          earliest = job;
          earliestId = id;
        }
      }
      if (!earliest) break;
      nowMs = earliest.due;
      if (earliest.interval !== null) {
        earliest.due = nowMs + earliest.interval;
      } else {
        jobs.delete(earliestId);
      }
      earliest.fn();
    }
    nowMs = target;
  }

  return { timers, now: () => nowMs, advance };
}

function makeMemoryStorage() {
  const map = new Map();
  return {
    getItem: (k) => (map.has(k) ? map.get(k) : null),
    setItem: (k, v) => map.set(k, String(v)),
  };
}

class MockTransport {
  constructor() {
    this.supported = true;
    this.connected = false;
    this.authorizedDevices = [];
    this.calls = [];
    this.info = {
      protoVer: 1,
      maxBands: 10,
      flags: INFO_FLAGS.HAS_NVM,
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
      nvmWrites: 3,
      nvmErases: 0,
    };
    this.deviceConfig = makeDefaultConfig();
    this.nvmOutcome = { status: STATUS.OK, writes: 4, erases: 0 };
    this._onDisconnect = null;
  }

  isSupported() {
    return this.supported;
  }
  isConnected() {
    return this.connected;
  }
  getDeviceName() {
    return "CLAK2";
  }
  async getAuthorizedDevices() {
    return this.authorizedDevices;
  }
  attachDisconnectListener(cb) {
    this._onDisconnect = cb;
  }
  detachDisconnectListener() {
    this._onDisconnect = null;
  }
  async connect() {
    this.connected = true;
    this.calls.push(["connect"]);
  }
  async disconnect() {
    this.connected = false;
    this.calls.push(["disconnect"]);
  }
  async getInfo() {
    this.calls.push(["getInfo"]);
    return { ...this.info };
  }
  async getDspConfig() {
    this.calls.push(["getDspConfig"]);
    return structuredClone(this.deviceConfig);
  }
  async setDspConfig(cfg) {
    this.calls.push(["setDspConfig", structuredClone(cfg)]);
    this.deviceConfig = structuredClone(cfg);
    return { status: STATUS.OK, config: structuredClone(cfg) };
  }
  async setEqBand(idx, band) {
    this.calls.push(["setEqBand", idx, { ...band }]);
    this.deviceConfig.bands[idx] = { ...band };
    return { status: STATUS.OK, bandIdx: idx, band: { ...band } };
  }
  async setGlobal(cfg) {
    this.calls.push(["setGlobal", structuredClone(cfg)]);
    return {
      status: STATUS.OK,
      globals: {
        crossfeed: cfg.crossfeed,
        softClipper: cfg.softClipper,
        eqEnabled: cfg.eqEnabled,
        preampDb: cfg.preampDb,
      },
    };
  }
  async resetDsp() {
    this.calls.push(["resetDsp"]);
    this.deviceConfig = makeDefaultConfig();
    return { status: STATUS.OK, config: makeDefaultConfig() };
  }
  async nvmSave() {
    this.calls.push(["nvmSave"]);
    return { ...this.nvmOutcome };
  }
}

describe("formatTelemetry", () => {
  it("uses sample-rate-aware DMA cycle budgets and fault/underrun severities", () => {
    const t48 = formatTelemetry({
      sampleRateHz: 48000,
      streaming: true,
      volReg: 88,
      powerState: 3,
      dmaCycles: 24576,
      isrCycles: 25000,
      usbCycles: 2500,
      stackUsedBytes: 1200,
      underruns: 2,
      nvmWrites: 3,
      nvmErases: 0,
      fwMajor: 2,
      fwMinor: 1,
      fwPatch: 0,
    });
    assert.equal(t48.budgetCycles, 245760);
    assert.equal(t48.cpuText, "10.0%");
    assert.equal(t48.volText, "-20.0 dB");
    assert.equal(t48.underrunsSeverity, "warn");
    assert.equal(t48.powerSeverity, "ok");

    const tFault = formatTelemetry({
      sampleRateHz: 96000,
      streaming: false,
      volReg: 0xff,
      powerState: 4,
      dmaCycles: 6144,
      isrCycles: 6144,
      usbCycles: 2000,
      stackUsedBytes: 1000,
      underruns: 0,
      nvmWrites: 1,
      nvmErases: 0,
      fwMajor: 2,
      fwMinor: 1,
      fwPatch: 0,
    });
    assert.equal(tFault.budgetCycles, 122880);
    assert.equal(tFault.cpuText, "5.0%");
    assert.equal(tFault.volText, "Muted");
    assert.equal(tFault.powerText, "Rail Fault");
    assert.equal(tFault.powerSeverity, "err");
  });
});

describe("AppController", () => {
  it("connects, tracks dirty state, saves to NVM with cooldown, and cancels stale debounced pushes", async () => {
    const clock = makeFakeClock();
    const transport = new MockTransport();
    const profiles = new ProfileStore({ storage: makeMemoryStorage() });
    const toasts = [];
    const ctrl = new AppController({
      transport,
      profiles,
      timers: clock.timers,
      now: clock.now,
      debounceMs: 60,
      onToast: (msg, kind) => toasts.push({ msg, kind }),
    });

    assert.equal(await ctrl.connect(), true);
    assert.equal(ctrl.hasNvm, true);
    assert.equal(ctrl.isDirty(), false);

    // Debounced edit marks dirty immediately and cancels on resetDsp()
    ctrl.updateBand(0, { type: 1, freqHz: 1000, q: 1.4, gainDb: 3.0 });
    ctrl.updateGlobals({ preampDb: -2.0 });
    assert.equal(ctrl.isDirty(), true);

    await ctrl.resetDsp();
    clock.advance(200);
    const callNamesAfterReset = transport.calls.map((c) => c[0]);
    assert.equal(callNamesAfterReset.includes("setEqBand"), false);
    assert.equal(callNamesAfterReset.includes("setGlobal"), false);

    // Edit again and verify debounce fires once
    ctrl.updateBand(2, { type: 1, freqHz: 2500, q: 2.0, gainDb: -4.0 });
    clock.advance(65);
    await Promise.resolve();
    assert.equal(transport.calls.filter((c) => c[0] === "setEqBand").length, 1);

    // Save to NVM -> clears dirty and starts 2s cooldown
    const save1 = await ctrl.saveToNvm();
    assert.deepEqual(save1, { ok: true, status: STATUS.OK });
    assert.equal(ctrl.isDirty(), false);
    assert.equal(ctrl.isNvmCooldownActive(), true);

    // Immediate second save is blocked by cooldown
    const save2 = await ctrl.saveToNvm();
    assert.deepEqual(save2, { ok: false, status: STATUS.RATE_LIMITED });

    // After cooldown, NO_CHANGE still succeeds cleanly
    clock.advance(NVM_COOLDOWN_MS + 10);
    assert.equal(ctrl.isNvmCooldownActive(), false);
    transport.nvmOutcome = { status: STATUS.NO_CHANGE, writes: 4, erases: 0 };
    const save3 = await ctrl.saveToNvm();
    assert.deepEqual(save3, { ok: true, status: STATUS.NO_CHANGE });

    // Pending edit must NOT fire after disconnect
    ctrl.updateGlobals({ crossfeed: 4 });
    await ctrl.disconnect(true);
    clock.advance(200);
    assert.equal(transport.calls.filter((c) => c[0] === "setGlobal").length, 0);

    ctrl.dispose();
  });

  it("handles NVM error statuses and missing HAS_NVM flag without Wave 4 copy", async () => {
    const clock = makeFakeClock();
    const transport = new MockTransport();
    transport.info.flags = 0; // no NVM flag
    const toasts = [];
    const ctrl = new AppController({
      transport,
      profiles: new ProfileStore({ storage: makeMemoryStorage() }),
      timers: clock.timers,
      now: clock.now,
      onToast: (msg, kind) => toasts.push({ msg, kind }),
    });

    await ctrl.connect();
    assert.equal(ctrl.hasNvm, false);
    const res = await ctrl.saveToNvm();
    assert.equal(res.status, STATUS.NOT_SUPPORTED);
    assert.ok(toasts.every((t) => !t.msg.includes("Wave 4")));

    // Enable flag and test FLASH_ERROR + RATE_LIMITED
    ctrl.hasNvm = true;
    transport.nvmOutcome = { status: STATUS.FLASH_ERROR, writes: 4, erases: 1 };
    assert.equal((await ctrl.saveToNvm()).status, STATUS.FLASH_ERROR);
    transport.nvmOutcome = { status: STATUS.RATE_LIMITED, writes: 4, erases: 1 };
    assert.equal((await ctrl.saveToNvm()).status, STATUS.RATE_LIMITED);
    ctrl.dispose();
  });

  it("auto-reconnects, imports AutoEQ with warnings, and manages profiles", async () => {
    const clock = makeFakeClock();
    const transport = new MockTransport();
    transport.authorizedDevices = [{ vendorId: 0xcafe, productId: 0x4010 }];
    const ctrl = new AppController({
      transport,
      profiles: new ProfileStore({ storage: makeMemoryStorage() }),
      timers: clock.timers,
      now: clock.now,
    });

    assert.equal(await ctrl.tryAutoReconnect(), true);
    assert.equal(ctrl.connected, true);

    const parsed = await ctrl.importAutoEq(
      "Preamp: -3.0 dB\nFilter 1: ON PK Fc 1000 Hz Gain 2.0 dB Q 1.0",
    );
    assert.equal(parsed.activeCount, 1);
    assert.equal(ctrl.config.eqEnabled, true);
    assert.equal(ctrl.config.preampDb, -3.0);

    ctrl.saveProfile("Test Profile");
    assert.equal(ctrl.getSnapshot().profiles.length, 1);
    assert.equal(await ctrl.loadProfile(0), true);
    assert.equal(ctrl.deleteProfile(0), true);
    assert.equal(ctrl.getSnapshot().profiles.length, 0);

    ctrl.dispose();
  });

  it("handles unsupported USB, connect failures/cancel, polling, and unexpected disconnect", async () => {
    const clock = makeFakeClock();
    const transport = new MockTransport();
    const toasts = [];
    const ctrl = new AppController({
      transport,
      profiles: new ProfileStore({ storage: makeMemoryStorage() }),
      timers: clock.timers,
      now: clock.now,
      pollIntervalMs: 1000,
      onToast: (msg, kind) => toasts.push({ msg, kind }),
    });

    assert.equal(formatTelemetry(null).powerSeverity, "idle");
    assert.equal((await ctrl.saveToNvm()).status, null);
    assert.equal(await ctrl.importAutoEq("   "), null);
    assert.equal((await ctrl.importAutoEq("# comment only")).activeCount, 0);
    assert.equal(ctrl.saveProfile("   "), null);
    assert.equal(await ctrl.loadProfile(5), false);
    assert.equal(ctrl.deleteProfile(5), false);

    // Offline reset, AutoEQ import, and profile load/import
    assert.equal(await ctrl.resetDsp(), true);
    const localAutoEq = await ctrl.importAutoEq(
      "Preamp: -1.0 dB\nFilter 1: ON PK Fc 500 Hz Gain 1.5 dB Q 1.0",
    );
    assert.equal(localAutoEq.activeCount, 1);
    ctrl.saveProfile("Local");
    assert.equal(await ctrl.loadProfile(0), true);
    assert.equal(ctrl.importProfilesJson("not json"), null);
    assert.equal(
      ctrl.importProfilesJson(JSON.stringify([{ name: "Imported", config: makeDefaultConfig() }])).imported,
      1,
    );

    // Unsupported browser & cancelled/failed connect
    transport.supported = false;
    assert.equal(await ctrl.connect(), false);
    transport.supported = true;

    const origConnect = transport.connect.bind(transport);
    transport.connect = async () => {
      const err = new Error("cancelled");
      err.name = "NotFoundError";
      throw err;
    };
    assert.equal(await ctrl.connect(), false);

    transport.connect = async () => {
      throw new Error("boom");
    };
    assert.equal(await ctrl.connect(), false);

    // Restore connect, verify polling & unexpected disconnect
    transport.connect = origConnect;
    assert.equal(await ctrl.connect(), true);
    assert.equal(await ctrl.pollOnce(), true);

    const origGetInfo = transport.getInfo.bind(transport);
    transport.getInfo = async () => {
      throw new Error("poll failed");
    };
    assert.equal(await ctrl.pollOnce(), false);
    transport.getInfo = origGetInfo;

    // Trigger unexpected USB disconnect callback
    transport._onDisconnect();
    assert.equal(ctrl.connected, false);
    assert.equal(await ctrl.pollOnce(), false);
    ctrl.dispose();
  });

  it("handles RPC rejections, unknown NVM status, and NOT_SUPPORTED fallback", async () => {
    const clock = makeFakeClock();
    const transport = new MockTransport();
    const ctrl = new AppController({
      transport,
      profiles: new ProfileStore({ storage: makeMemoryStorage() }),
      timers: clock.timers,
      now: clock.now,
    });
    await ctrl.connect();

    // Invalid band index ignored safely
    ctrl.updateBand(-1, { freqHz: 100 });
    ctrl.updateBand(10, { freqHz: 100 });

    // Immediate global/band push with rejection and throw
    transport.setGlobal = async () => ({ status: STATUS.BAD_ARG, globals: null });
    assert.equal(await ctrl.pushGlobalsNow(), false);
    transport.setGlobal = async () => {
      throw new Error("usb err");
    };
    assert.equal(await ctrl.pushGlobalsNow(), false);

    transport.setEqBand = async () => ({ status: STATUS.BAD_ARG, bandIdx: 0, band: null });
    assert.equal(await ctrl.pushBandNow(0), false);
    transport.setEqBand = async () => {
      throw new Error("usb err");
    };
    assert.equal(await ctrl.pushBandNow(0), false);

    transport.setDspConfig = async () => ({ status: STATUS.BAD_LEN, config: null });
    assert.equal(await ctrl.pushFullConfig(), false);
    transport.setDspConfig = async () => {
      throw new Error("usb err");
    };
    assert.equal(await ctrl.pushFullConfig(), false);

    transport.resetDsp = async () => ({ status: STATUS.BAD_LEN, config: null });
    assert.equal(await ctrl.resetDsp(), false);
    transport.resetDsp = async () => {
      throw new Error("usb err");
    };
    assert.equal(await ctrl.resetDsp(), false);

    transport.nvmOutcome = { status: STATUS.BAD_LEN, writes: 4, erases: 0 };
    assert.equal((await ctrl.saveToNvm()).ok, false);
    transport.nvmOutcome = { status: STATUS.NOT_SUPPORTED, writes: null, erases: null };
    assert.equal((await ctrl.saveToNvm()).status, STATUS.NOT_SUPPORTED);
    assert.equal(ctrl.hasNvm, false);

    ctrl.hasNvm = true;
    transport.nvmSave = async () => {
      throw new Error("nvm err");
    };
    assert.equal((await ctrl.saveToNvm()).status, null);

    // Cooldown timer fires cleanly
    ctrl.nvmCooldownUntilMs = clock.now() + 10;
    clock.advance(20);
    assert.equal(ctrl.isNvmCooldownActive(), false);

    ctrl.dispose();
  });

  it("rejects and disconnects on unsupported protoVer or maxBands", async () => {
    const clock = makeFakeClock();
    const transport = new MockTransport();
    const toasts = [];
    const ctrl = new AppController({
      transport,
      profiles: new ProfileStore({ storage: makeMemoryStorage() }),
      timers: clock.timers,
      now: clock.now,
      onToast: (msg, kind) => toasts.push({ msg, kind }),
    });

    transport.info = { ...transport.info, protoVer: 9 };
    assert.equal(await ctrl.connect(), false);
    assert.equal(ctrl.connected, false);
    assert.ok(toasts.some((t) => /protocol v9/i.test(t.msg)));

    toasts.length = 0;
    transport.info = { ...transport.info, protoVer: 1, maxBands: 12 };
    assert.equal(await ctrl.connect(), false);
    assert.equal(ctrl.connected, false);
    assert.ok(toasts.some((t) => /band count 12/i.test(t.msg)));

    ctrl.dispose();
  });

  it("omits null wear counters in NVM toasts and handles null profiles store", async () => {
    const clock = makeFakeClock();
    const transport = new MockTransport();
    const toasts = [];
    const ctrl = new AppController({
      transport,
      profiles: null,
      timers: clock.timers,
      now: clock.now,
      onToast: (msg, kind) => toasts.push({ msg, kind }),
    });

    await ctrl.connect();
    transport.nvmOutcome = { status: STATUS.OK, writes: null, erases: null };
    assert.deepEqual(await ctrl.saveToNvm(), { ok: true, status: STATUS.OK });
    assert.ok(toasts.some((t) => t.msg === "Saved to DAC Flash."));

    clock.advance(NVM_COOLDOWN_MS + 10);
    transport.nvmOutcome = { status: STATUS.NO_CHANGE, writes: null, erases: null };
    assert.deepEqual(await ctrl.saveToNvm(), { ok: true, status: STATUS.NO_CHANGE });
    assert.ok(toasts.some((t) => t.msg === "Already saved (0 Flash writes)."));
    assert.ok(toasts.every((t) => !t.msg.includes("nullW")));

    assert.equal(ctrl.saveProfile("Test"), null);
    assert.equal(await ctrl.loadProfile(0), false);
    assert.equal(ctrl.deleteProfile(0), false);
    assert.equal(ctrl.importProfilesJson("[]"), null);

    ctrl.dispose();
  });
});

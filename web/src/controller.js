// @ts-check
/**
 * DOM-free application state & WebUSB workflow coordinator for CLAK2 Studio.
 */

import { parseAutoEqText } from "./autoeq.js";
import {
  INFO_FLAGS,
  NUM_BANDS,
  NVM_COOLDOWN_MS,
  PROTO_VER,
  STATUS,
  cloneConfig,
  computeBudgetCycles,
  configEquals,
  formatVolumeDb,
  getPowerStateMeta,
  makeDefaultConfig,
  sanitizeBand,
  sanitizeConfig,
} from "./protocol.js";

function defaultTimers() {
  return {
    setTimeout: (fn, ms) => globalThis.setTimeout(fn, ms),
    clearTimeout: (id) => globalThis.clearTimeout(id),
    setInterval: (fn, ms) => globalThis.setInterval(fn, ms),
    clearInterval: (id) => globalThis.clearInterval(id),
  };
}

/**
 * @typedef {"info" | "ok" | "warn" | "err"} ToastKind
 */

/**
 * @typedef {object} TelemetryView
 * @property {string} rateText
 * @property {string} streamText
 * @property {string} volText
 * @property {string} volRegText
 * @property {string} cpuText
 * @property {string} cyclesText
 * @property {number} budgetCycles
 * @property {string} isrText
 * @property {string} usbText
 * @property {string} stackText
 * @property {string} underrunsText
 * @property {string} underrunsSeverity
 * @property {string} powerText
 * @property {string} powerSeverity
 * @property {string} nvmText
 * @property {string} fwText
 */

/**
 * @typedef {object} TimerDriver
 * @property {(fn: () => void, ms: number) => number} setTimeout
 * @property {(id: number | undefined) => void} clearTimeout
 * @property {(fn: () => void, ms: number) => number} setInterval
 * @property {(id: number | undefined) => void} clearInterval
 */

/**
 * @typedef {object} TransportLike
 * @property {() => boolean} isSupported
 * @property {() => string} getDeviceName
 * @property {(existingDevice?: any) => Promise<any>} connect
 * @property {() => Promise<void>} disconnect
 * @property {() => Promise<import("./protocol.js").DeviceInfo>} getInfo
 * @property {() => Promise<import("./protocol.js").DspConfig>} getDspConfig
 * @property {(cfg: import("./protocol.js").DspConfig) => Promise<{ status: number, config: import("./protocol.js").DspConfig | null }>} setDspConfig
 * @property {(bandIdx: number, band: import("./protocol.js").EqBand) => Promise<{ status: number, bandIdx: number, band: import("./protocol.js").EqBand | null }>} setEqBand
 * @property {(cfg: import("./protocol.js").GlobalsConfig | import("./protocol.js").DspConfig) => Promise<{ status: number, globals: import("./protocol.js").GlobalsConfig | null }>} setGlobal
 * @property {() => Promise<{ status: number, config: import("./protocol.js").DspConfig | null }>} resetDsp
 * @property {() => Promise<import("./protocol.js").NvmSaveResponse>} nvmSave
 * @property {() => Promise<any[]>} [getAuthorizedDevices]
 * @property {(cb: (device: any) => void) => void} [attachDisconnectListener]
 * @property {() => void} [detachDisconnectListener]
 */

/**
 * @typedef {object} AppSnapshot
 * @property {boolean} connected
 * @property {string} statusLabel
 * @property {boolean} statusError
 * @property {number} sampleRateHz
 * @property {import("./protocol.js").DeviceInfo | null} info
 * @property {TelemetryView} telemetry
 * @property {boolean} hasNvm
 * @property {boolean} dirty
 * @property {number} nvmCooldownRemainingMs
 * @property {import("./protocol.js").DspConfig} config
 * @property {import("./profiles.js").ProfileEntry[]} profiles
 */

/**
 * @typedef {object} NvmSaveActionResult
 * @property {boolean} ok
 * @property {number | null} status
 */

/**
 * @param {import("./protocol.js").DeviceInfo | null | undefined} info
 * @returns {TelemetryView}
 */
export function formatTelemetry(info) {
  if (!info) {
    return {
      rateText: "—",
      streamText: "Idle",
      volText: "—",
      volRegText: "reg —",
      cpuText: "—",
      cyclesText: "dma — / 122,880",
      budgetCycles: computeBudgetCycles(0),
      isrText: "—",
      usbText: "usb —",
      stackText: "—",
      underrunsText: "underruns —",
      underrunsSeverity: "idle",
      powerText: "Disconnected",
      powerSeverity: "idle",
      nvmText: "—",
      fwText: "fw —",
    };
  }

  const budgetCycles = computeBudgetCycles(info.sampleRateHz);
  const cpuPct = (info.dmaCycles / budgetCycles) * 100;
  const power = getPowerStateMeta(info.powerState);
  const rateText =
    info.sampleRateHz > 0
      ? `${(info.sampleRateHz / 1000).toFixed(info.sampleRateHz % 1000 === 0 ? 0 : 1)} kHz`
      : "—";

  return {
    rateText,
    streamText: info.streaming ? "Streaming Active" : "Idle / Stopped",
    volText: formatVolumeDb(info.volReg),
    volRegText: `reg 0x${info.volReg.toString(16).toUpperCase().padStart(2, "0")}`,
    cpuText: `${cpuPct.toFixed(1)}%`,
    cyclesText: `dma ${info.dmaCycles.toLocaleString()} / ${budgetCycles.toLocaleString()}`,
    budgetCycles,
    isrText: `${info.isrCycles.toLocaleString()} cyc`,
    usbText: `usb ${info.usbCycles.toLocaleString()} cyc`,
    stackText: `${info.stackUsedBytes} B`,
    underrunsText: `underruns ${info.underruns}`,
    underrunsSeverity: info.underruns > 0 ? "warn" : "ok",
    powerText: power.label,
    powerSeverity: power.severity,
    nvmText: `${info.nvmWrites}W / ${info.nvmErases}E`,
    fwText: `fw ${info.fwMajor}.${info.fwMinor}.${info.fwPatch}`,
  };
}

/** DOM-free application state & WebUSB workflow coordinator for CLAK2 Studio. */
export class AppController {
  /**
   * @param {object} options
   * @param {TransportLike} options.transport
   * @param {import("./profiles.js").ProfileStore | null} [options.profiles]
   * @param {TimerDriver} [options.timers]
   * @param {() => number} [options.now]
   * @param {number} [options.debounceMs=60]
   * @param {number} [options.pollIntervalMs=1000]
   * @param {(snapshot: AppSnapshot) => void} [options.onStateChange]
   * @param {(message: string, kind: ToastKind, durationMs: number) => void} [options.onToast]
   */
  constructor({
    transport,
    profiles,
    timers = defaultTimers(),
    now = () => Date.now(),
    debounceMs = 60,
    pollIntervalMs = 1000,
    onStateChange = () => {},
    onToast = () => {},
  }) {
    this.transport = transport;
    this.profiles = profiles;
    this.timers = timers;
    this.now = now;
    this.debounceMs = debounceMs;
    this.pollIntervalMs = pollIntervalMs;
    this.onStateChange = onStateChange;
    this.onToast = onToast;

    this.connected = false;
    this.statusLabel = "Disconnected";
    this.statusError = false;
    this.sampleRateHz = 48000;
    this.info = null;
    this.hasNvm = false;
    this.config = makeDefaultConfig();
    this.savedConfig = null;
    this.nvmCooldownUntilMs = 0;

    this._pollTimer = null;
    this._cooldownTimer = null;
    this._globalTimer = null;
    this._bandTimers = new Array(NUM_BANDS).fill(null);

    if (typeof this.transport.attachDisconnectListener === "function") {
      this.transport.attachDisconnectListener(() => {
        this.#handleUnexpectedDisconnect();
      });
    }
  }

  #emit() {
    this.onStateChange(this.getSnapshot());
  }

  #toast(message, kind = "info", durationMs = 3600) {
    this.onToast(message, kind, durationMs);
  }

  /**
   * @returns {boolean}
   */
  isDirty() {
    return this.connected && this.savedConfig !== null && !configEquals(this.config, this.savedConfig);
  }

  /**
   * @returns {number}
   */
  getNvmCooldownRemainingMs() {
    return Math.max(0, this.nvmCooldownUntilMs - this.now());
  }

  /**
   * @returns {boolean}
   */
  isNvmCooldownActive() {
    return this.getNvmCooldownRemainingMs() > 0;
  }

  /**
   * @returns {AppSnapshot}
   */
  getSnapshot() {
    return {
      connected: this.connected,
      statusLabel: this.statusLabel,
      statusError: this.statusError,
      sampleRateHz: this.sampleRateHz,
      info: this.info,
      telemetry: formatTelemetry(this.info),
      hasNvm: this.hasNvm,
      dirty: this.isDirty(),
      nvmCooldownRemainingMs: this.getNvmCooldownRemainingMs(),
      config: cloneConfig(this.config),
      profiles: this.profiles ? this.profiles.list() : [],
    };
  }

  /**
   * @returns {void}
   */
  cancelPendingPushes() {
    if (this._globalTimer !== null) {
      this.timers.clearTimeout(this._globalTimer);
      this._globalTimer = null;
    }
    for (let i = 0; i < NUM_BANDS; i += 1) {
      if (this._bandTimers[i] !== null) {
        this.timers.clearTimeout(this._bandTimers[i]);
        this._bandTimers[i] = null;
      }
    }
  }

  #stopPolling() {
    if (this._pollTimer !== null) {
      this.timers.clearInterval(this._pollTimer);
      this._pollTimer = null;
    }
  }

  #clearCooldownTimer() {
    if (this._cooldownTimer !== null) {
      this.timers.clearTimeout(this._cooldownTimer);
      this._cooldownTimer = null;
    }
  }

  #startNvmCooldown(durationMs = NVM_COOLDOWN_MS) {
    this.#clearCooldownTimer();
    this.nvmCooldownUntilMs = this.now() + durationMs;
    this._cooldownTimer = this.timers.setTimeout(() => {
      this._cooldownTimer = null;
      this.#emit();
    }, durationMs);
  }

  #startPolling() {
    this.#stopPolling();
    this._pollTimer = this.timers.setInterval(() => {
      this.pollOnce();
    }, this.pollIntervalMs);
  }

  /**
   * @returns {Promise<boolean>}
   */
  async pollOnce() {
    if (!this.connected) return false;
    try {
      const info = await this.transport.getInfo();
      if (info.protoVer !== PROTO_VER) {
        throw new Error(
          `Unsupported firmware protocol v${info.protoVer} (studio expects v${PROTO_VER}).`,
        );
      }
      if (info.maxBands !== NUM_BANDS) {
        throw new Error(
          `Unsupported EQ band count ${info.maxBands} (studio expects ${NUM_BANDS}).`,
        );
      }
      this.info = info;
      this.hasNvm = Boolean(info.flags & INFO_FLAGS.HAS_NVM);
      if (info.sampleRateHz > 0) {
        this.sampleRateHz = info.sampleRateHz;
      }
      this.#emit();
      return true;
    } catch {
      return false;
    }
  }

  #handleUnexpectedDisconnect() {
    this.cancelPendingPushes();
    this.#stopPolling();
    this.#clearCooldownTimer();
    this.connected = false;
    this.statusLabel = "Disconnected";
    this.statusError = false;
    this.info = null;
    this.hasNvm = false;
    this.savedConfig = null;
    this.nvmCooldownUntilMs = 0;
    this.#emit();
    this.#toast("CLAK2 USB device disconnected.", "warn");
  }

  async #completeConnect(existingDevice = null, silentCancel = false) {
    this.cancelPendingPushes();
    try {
      await this.transport.connect(existingDevice);
      this.connected = true;
      this.statusError = false;
      this.statusLabel = `Connected · ${this.transport.getDeviceName()}`;

      const info = await this.transport.getInfo();
      if (info.protoVer !== PROTO_VER) {
        throw new Error(
          `Unsupported firmware protocol v${info.protoVer} (studio expects v${PROTO_VER}).`,
        );
      }
      if (info.maxBands !== NUM_BANDS) {
        throw new Error(
          `Unsupported EQ band count ${info.maxBands} (studio expects ${NUM_BANDS}).`,
        );
      }
      this.info = info;
      this.hasNvm = Boolean(info.flags & INFO_FLAGS.HAS_NVM);
      if (info.sampleRateHz > 0) {
        this.sampleRateHz = info.sampleRateHz;
      }

      const cfg = await this.transport.getDspConfig();
      this.config = sanitizeConfig(cfg);
      this.savedConfig = cloneConfig(this.config);

      this.#startPolling();
      this.#emit();
      this.#toast("CLAK2 connected and synced.", "ok");
      return true;
    } catch (err) {
      if (silentCancel && err && err.name === "NotFoundError") {
        return false;
      }
      this.statusError = true;
      this.#toast(`Connect failed: ${err?.message || err}`, "err", 5000);
      await this.disconnect(true);
      return false;
    }
  }

  /**
   * @returns {Promise<boolean>}
   */
  async connect() {
    if (!this.transport.isSupported()) {
      this.#toast(
        "WebUSB is not supported in this browser. Use Chromium, Chrome, or Edge.",
        "err",
        5000,
      );
      return false;
    }
    return this.#completeConnect(null, true);
  }

  /**
   * @returns {Promise<boolean>}
   */
  async tryAutoReconnect() {
    if (this.connected || typeof this.transport.getAuthorizedDevices !== "function") {
      return false;
    }
    try {
      const devices = await this.transport.getAuthorizedDevices();
      if (!devices || devices.length === 0) {
        return false;
      }
      return await this.#completeConnect(devices[0], true);
    } catch {
      return false;
    }
  }

  /**
   * @param {boolean} [silent=false]
   * @returns {Promise<void>}
   */
  async disconnect(silent = false) {
    this.cancelPendingPushes();
    this.#stopPolling();
    this.#clearCooldownTimer();
    this.connected = false;
    this.statusLabel = "Disconnected";
    this.statusError = false;
    this.info = null;
    this.hasNvm = false;
    this.savedConfig = null;
    this.nvmCooldownUntilMs = 0;

    await this.transport.disconnect();
    this.#emit();
    if (!silent) {
      this.#toast("Disconnected from CLAK2.", "info");
    }
  }

  #scheduleGlobalPush(immediate = false) {
    if (this._globalTimer !== null) {
      this.timers.clearTimeout(this._globalTimer);
      this._globalTimer = null;
    }
    if (!this.connected) return;
    if (immediate) {
      void this.pushGlobalsNow();
      return;
    }
    this._globalTimer = this.timers.setTimeout(() => {
      this._globalTimer = null;
      void this.pushGlobalsNow();
    }, this.debounceMs);
  }

  #scheduleBandPush(bandIdx, immediate = false) {
    if (this._bandTimers[bandIdx] !== null) {
      this.timers.clearTimeout(this._bandTimers[bandIdx]);
      this._bandTimers[bandIdx] = null;
    }
    if (!this.connected) return;
    if (immediate) {
      void this.pushBandNow(bandIdx);
      return;
    }
    this._bandTimers[bandIdx] = this.timers.setTimeout(() => {
      this._bandTimers[bandIdx] = null;
      void this.pushBandNow(bandIdx);
    }, this.debounceMs);
  }

  /**
   * @param {Partial<import("./protocol.js").GlobalsConfig>} patch
   * @param {{ immediate?: boolean }} [options]
   * @returns {void}
   */
  updateGlobals(patch, { immediate = false } = {}) {
    this.config = sanitizeConfig({ ...this.config, ...patch });
    this.#emit();
    this.#scheduleGlobalPush(immediate);
  }

  /**
   * @param {number} bandIdx
   * @param {Partial<import("./protocol.js").EqBand>} patch
   * @param {{ immediate?: boolean }} [options]
   * @returns {void}
   */
  updateBand(bandIdx, patch, { immediate = false } = {}) {
    if (!Number.isInteger(bandIdx) || bandIdx < 0 || bandIdx >= NUM_BANDS) {
      return;
    }
    const nextBands = this.config.bands.slice();
    nextBands[bandIdx] = sanitizeBand({ ...nextBands[bandIdx], ...patch });
    this.config = { ...this.config, bands: nextBands };
    this.#emit();
    this.#scheduleBandPush(bandIdx, immediate);
  }

  /**
   * @returns {Promise<boolean>}
   */
  async pushGlobalsNow() {
    if (!this.connected) return false;
    try {
      const res = await this.transport.setGlobal(this.config);
      if (res.status !== STATUS.OK) {
        this.#toast(`SET_GLOBAL rejected (status 0x${res.status.toString(16)})`, "err");
        return false;
      }
      return true;
    } catch (err) {
      this.#toast(`SET_GLOBAL error: ${err?.message || err}`, "err");
      return false;
    }
  }

  /**
   * @param {number} bandIdx
   * @returns {Promise<boolean>}
   */
  async pushBandNow(bandIdx) {
    if (!this.connected || !Number.isInteger(bandIdx) || bandIdx < 0 || bandIdx >= NUM_BANDS) {
      return false;
    }
    try {
      const res = await this.transport.setEqBand(bandIdx, this.config.bands[bandIdx]);
      if (res.status !== STATUS.OK) {
        this.#toast(
          `SET_EQ_BAND #${bandIdx + 1} rejected (status 0x${res.status.toString(16)})`,
          "err",
        );
        return false;
      }
      return true;
    } catch (err) {
      this.#toast(`SET_EQ_BAND error: ${err?.message || err}`, "err");
      return false;
    }
  }

  /**
   * @returns {Promise<boolean>}
   */
  async pushFullConfig() {
    this.cancelPendingPushes();
    if (!this.connected) return false;
    try {
      const res = await this.transport.setDspConfig(this.config);
      if (res.status === STATUS.OK && res.config) {
        this.config = sanitizeConfig(res.config);
        this.#emit();
        return true;
      }
      this.#toast(`SET_DSP_CONFIG failed (status 0x${res.status.toString(16)})`, "err");
      return false;
    } catch (err) {
      this.#toast(`SET_DSP_CONFIG error: ${err?.message || err}`, "err");
      return false;
    }
  }

  /**
   * @returns {Promise<boolean>}
   */
  async resetDsp() {
    this.cancelPendingPushes();
    if (!this.connected) {
      this.config = makeDefaultConfig();
      this.#emit();
      this.#toast("Reset local DSP configuration to flat.", "info");
      return true;
    }
    try {
      const res = await this.transport.resetDsp();
      if (res.status === STATUS.OK && res.config) {
        this.config = sanitizeConfig(res.config);
        this.#emit();
        this.#toast("DAC DSP reset to flat bypass.", "ok");
        return true;
      }
      this.#toast(`RESET_DSP failed (status 0x${res.status.toString(16)})`, "err");
      return false;
    } catch (err) {
      this.#toast(`RESET_DSP error: ${err?.message || err}`, "err");
      return false;
    }
  }

  /**
   * @returns {Promise<NvmSaveActionResult>}
   */
  async saveToNvm() {
    if (!this.connected) {
      this.#toast("Connect CLAK2 first to save to DAC Flash.", "warn");
      return { ok: false, status: null };
    }
    if (!this.hasNvm) {
      this.#toast("Device firmware does not support Flash NVM save.", "warn", 4500);
      return { ok: false, status: STATUS.NOT_SUPPORTED };
    }
    if (this.isNvmCooldownActive()) {
      const waitSec = (this.getNvmCooldownRemainingMs() / 1000).toFixed(1);
      this.#toast(`Cooldown active — wait ${waitSec}s before saving again.`, "warn");
      return { ok: false, status: STATUS.RATE_LIMITED };
    }

    try {
      const res = await this.transport.nvmSave();
      if (res.status === STATUS.NOT_SUPPORTED) {
        this.hasNvm = false;
        this.#emit();
        this.#toast("Device firmware does not support Flash NVM save.", "warn", 4500);
        return { ok: false, status: res.status };
      }

      if (res.writes !== null && res.erases !== null && this.info) {
        this.info = {
          ...this.info,
          nvmWrites: res.writes,
          nvmErases: res.erases,
        };
      }

      const hasCounters = res.writes !== null && res.erases !== null;
      if (res.status === STATUS.OK) {
        this.savedConfig = cloneConfig(this.config);
        this.#startNvmCooldown(NVM_COOLDOWN_MS);
        this.#emit();
        this.#toast(
          `Saved to DAC Flash${hasCounters ? ` (${res.writes}W / ${res.erases}E)` : ""}.`,
          "ok",
        );
        return { ok: true, status: res.status };
      }
      if (res.status === STATUS.NO_CHANGE) {
        this.savedConfig = cloneConfig(this.config);
        this.#emit();
        this.#toast(
          `Already saved (0 Flash writes${hasCounters ? ` — ${res.writes}W / ${res.erases}E` : ""}).`,
          "ok",
        );
        return { ok: true, status: res.status };
      }
      if (res.status === STATUS.RATE_LIMITED) {
        this.#startNvmCooldown(NVM_COOLDOWN_MS);
        this.#emit();
        this.#toast("Cooldown active — wait 2s before saving again.", "warn");
        return { ok: false, status: res.status };
      }
      if (res.status === STATUS.FLASH_ERROR) {
        this.#emit();
        this.#toast("Flash write error while saving preset.", "err");
        return { ok: false, status: res.status };
      }
      this.#emit();
      this.#toast(`NVM_SAVE returned status 0x${res.status.toString(16)}`, "err");
      return { ok: false, status: res.status };
    } catch (err) {
      this.#toast(`NVM_SAVE error: ${err?.message || err}`, "err");
      return { ok: false, status: null };
    }
  }

  /**
   * @param {string} text
   * @returns {Promise<import("./autoeq.js").AutoEqParseResult | null>}
   */
  async importAutoEq(text) {
    const trimmed = String(text ?? "").trim();
    if (!trimmed) {
      this.#toast("Paste AutoEQ .txt content first.", "warn");
      return null;
    }
    const parsed = parseAutoEqText(trimmed);
    if (parsed.activeCount === 0) {
      this.#toast("No active Filter lines found in AutoEQ text.", "warn");
      return parsed;
    }

    this.config = sanitizeConfig({
      ...this.config,
      eqEnabled: true,
      preampDb: parsed.preampDb,
      bands: parsed.bands,
    });
    this.#emit();

    if (this.connected) {
      const ok = await this.pushFullConfig();
      if (ok) {
        const suffix = parsed.truncatedCount > 0 ? ` (${parsed.truncatedCount} dropped)` : "";
        this.#toast(
          `Imported ${parsed.activeCount} AutoEQ bands & pushed to DAC${suffix}.`,
          parsed.warnings.length > 0 ? "warn" : "ok",
          parsed.warnings.length > 0 ? 5000 : 3600,
        );
      }
    } else {
      this.#toast(
        `Imported ${parsed.activeCount} AutoEQ bands locally.`,
        parsed.warnings.length > 0 ? "warn" : "info",
      );
    }

    for (const warning of parsed.warnings) {
      this.#toast(warning, "warn", 5000);
    }
    return parsed;
  }

  /**
   * @param {string} name
   * @returns {import("./profiles.js").ProfileEntry | null}
   */
  saveProfile(name) {
    if (!this.profiles) return null;
    const trimmed = String(name ?? "").trim();
    if (!trimmed) {
      this.#toast("Enter a profile name first.", "warn");
      return null;
    }
    const entry = this.profiles.save(trimmed, this.config);
    this.#emit();
    this.#toast(`Saved profile "${entry.name}" locally.`, "ok");
    return entry;
  }

  /**
   * @param {number} index
   * @returns {Promise<boolean>}
   */
  async loadProfile(index) {
    if (!this.profiles) return false;
    const list = this.profiles.list();
    const prof = list[index];
    if (!prof) return false;
    this.config = sanitizeConfig(prof.config);
    this.#emit();
    if (this.connected) {
      const ok = await this.pushFullConfig();
      if (ok) this.#toast(`Loaded & pushed "${prof.name}" to DAC.`, "ok");
      return ok;
    }
    this.#toast(`Loaded "${prof.name}" locally.`, "info");
    return true;
  }

  /**
   * @param {number} index
   * @returns {boolean}
   */
  deleteProfile(index) {
    if (!this.profiles) return false;
    const removed = this.profiles.remove(index);
    if (!removed) return false;
    this.#emit();
    this.#toast(`Deleted "${removed.name}".`, "info");
    return true;
  }

  /**
   * @param {string} jsonText
   * @returns {import("./profiles.js").ProfileImportResult | null}
   */
  importProfilesJson(jsonText) {
    if (!this.profiles) return null;
    try {
      const res = this.profiles.importJson(jsonText, { merge: true });
      this.#emit();
      this.#toast(`Imported ${res.imported} profile(s) (${res.total} total).`, "ok");
      return res;
    } catch (err) {
      this.#toast(`Profile import failed: ${err?.message || err}`, "err");
      return null;
    }
  }

  /**
   * @returns {void}
   */
  dispose() {
    this.cancelPendingPushes();
    this.#stopPolling();
    this.#clearCooldownTimer();
    if (typeof this.transport.detachDisconnectListener === "function") {
      this.transport.detachDisconnectListener();
    }
  }
}

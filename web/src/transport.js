// @ts-check
/**
 * Serialized WebUSB Vendor Bulk transport and high-level CLAK2 RPC client.
 */

import {
  DSP_CONFIG_BYTES,
  INFO_PAYLOAD_BYTES,
  OPCODE,
  PROTO_VER,
  USB_EP_IN,
  USB_EP_OUT,
  USB_ITF_VENDOR,
  USB_PID,
  USB_VID,
  buildFrame,
  decodeDspConfig,
  decodeGlobals,
  decodeInfo,
  decodeNvmSaveResponse,
  decodeSetEqBandAck,
  encodeDspConfig,
  encodeGlobals,
  encodeSetEqBand,
  tryExtractFrame,
} from "./protocol.js";

function mergeBytes(a, b) {
  if (a.length === 0) return b.slice();
  if (b.length === 0) return a;
  const merged = new Uint8Array(a.length + b.length);
  merged.set(a, 0);
  merged.set(b, a.length);
  return merged;
}

/**
 * @typedef {object} UsbOutResult
 * @property {string} status
 * @property {number} [bytesWritten]
 */

/**
 * @typedef {object} UsbInResult
 * @property {string} status
 * @property {DataView | null} [data]
 */

/**
 * @typedef {object} UsbDeviceLike
 * @property {number} [vendorId]
 * @property {number} [productId]
 * @property {string} [productName]
 * @property {boolean} [opened]
 * @property {unknown | null} configuration
 * @property {() => Promise<void>} open
 * @property {() => Promise<void>} close
 * @property {(configurationValue: number) => Promise<void>} selectConfiguration
 * @property {(interfaceNumber: number) => Promise<void>} claimInterface
 * @property {(interfaceNumber: number) => Promise<void>} releaseInterface
 * @property {(endpointNumber: number, data: BufferSource) => Promise<UsbOutResult>} transferOut
 * @property {(endpointNumber: number, length: number) => Promise<UsbInResult>} transferIn
 */

/**
 * @typedef {object} UsbDisconnectEvent
 * @property {UsbDeviceLike} [device]
 */

/**
 * @typedef {object} UsbLike
 * @property {(options: { filters: Array<{ vendorId?: number, productId?: number }> }) => Promise<UsbDeviceLike>} requestDevice
 * @property {() => Promise<UsbDeviceLike[]>} [getDevices]
 * @property {(type: string, listener: (ev: UsbDisconnectEvent) => void) => void} [addEventListener]
 * @property {(type: string, listener: (ev: UsbDisconnectEvent) => void) => void} [removeEventListener]
 */

/** Serialized WebUSB bulk RPC transport for CLAK2. */
export class Clak2Transport {
  /**
   * @param {{ usb?: UsbLike | null }} [options]
   */
  constructor({ usb = globalThis.navigator?.usb ?? null } = {}) {
    this.usb = usb;
    this.device = null;
    this.connected = false;
    this.seq = 1;
    this.queue = Promise.resolve();
    this.rxResidual = new Uint8Array(0);
    this._onDisconnectBound = null;
    this._disconnectCallback = null;
  }

  /**
   * @returns {boolean}
   */
  isSupported() {
    return Boolean(this.usb && typeof this.usb.requestDevice === "function");
  }

  /**
   * @returns {boolean}
   */
  isConnected() {
    return this.connected && this.device !== null;
  }

  /**
   * @returns {string}
   */
  getDeviceName() {
    return this.device?.productName || "CLAK2";
  }

  /**
   * @returns {Promise<UsbDeviceLike[]>}
   */
  async getAuthorizedDevices() {
    if (!this.usb || typeof this.usb.getDevices !== "function") {
      return [];
    }
    const devices = await this.usb.getDevices();
    return devices.filter((d) => d.vendorId === USB_VID && d.productId === USB_PID);
  }

  /**
   * @param {(device: UsbDeviceLike) => void} cb
   * @returns {void}
   */
  attachDisconnectListener(cb) {
    this.detachDisconnectListener();
    if (!this.usb || typeof this.usb.addEventListener !== "function") {
      return;
    }
    this._disconnectCallback = cb;
    this._onDisconnectBound = (ev) => {
      if (this.device && ev.device === this.device) {
        const lostDevice = this.device;
        this.disconnect().finally(() => {
          if (this._disconnectCallback) {
            this._disconnectCallback(lostDevice);
          }
        });
      }
    };
    this.usb.addEventListener("disconnect", this._onDisconnectBound);
  }

  /**
   * @returns {void}
   */
  detachDisconnectListener() {
    if (
      this.usb &&
      this._onDisconnectBound &&
      typeof this.usb.removeEventListener === "function"
    ) {
      this.usb.removeEventListener("disconnect", this._onDisconnectBound);
    }
    this._onDisconnectBound = null;
    this._disconnectCallback = null;
  }

  /**
   * @param {UsbDeviceLike | null} [existingDevice=null]
   * @returns {Promise<UsbDeviceLike>}
   */
  async connect(existingDevice = null) {
    if (!this.isSupported() && !existingDevice) {
      throw new Error("WebUSB is not supported in this browser. Use Chromium, Chrome, or Edge.");
    }

    const device =
      existingDevice ||
      (await this.usb.requestDevice({
        filters: [{ vendorId: USB_VID, productId: USB_PID }],
      }));

    try {
      await device.open();
      if (device.configuration === null) {
        await device.selectConfiguration(1);
      }
      await device.claimInterface(USB_ITF_VENDOR);
    } catch (err) {
      try {
        if (device.opened) {
          await device.close();
        }
      } catch {
        // ignore close errors during failed connect cleanup
      }
      throw err;
    }

    this.device = device;
    this.connected = true;
    this.rxResidual = new Uint8Array(0);
    return device;
  }

  /**
   * @returns {Promise<void>}
   */
  async disconnect() {
    const dev = this.device;
    this.device = null;
    this.connected = false;
    this.rxResidual = new Uint8Array(0);

    if (dev) {
      try {
        if (dev.opened) {
          try {
            await dev.releaseInterface(USB_ITF_VENDOR);
          } catch {
            // device may already be unplugged
          }
          await dev.close();
        }
      } catch {
        // ignore close errors on torn-down USB handle
      }
    }
  }

  #enqueue(fn) {
    const run = this.queue.then(fn, fn);
    this.queue = run.catch(() => {});
    return run;
  }

  #nextSeq() {
    const current = this.seq;
    this.seq = (this.seq + 1) & 0xffff;
    if (this.seq === 0) this.seq = 1;
    return current;
  }

  /**
   * @param {number} opcode
   * @param {Uint8Array} [payload]
   * @param {{ maxReads?: number }} [options]
   * @returns {Promise<Uint8Array>}
   */
  async sendCommand(opcode, payload = new Uint8Array(0), { maxReads = 8 } = {}) {
    return this.#enqueue(async () => {
      if (!this.device || !this.connected) {
        throw new Error("Device not connected");
      }

      const seq = this.#nextSeq();
      const txFrame = buildFrame(opcode, seq, payload);
      const outRes = await this.device.transferOut(USB_EP_OUT, txFrame);
      if (outRes.status !== "ok") {
        throw new Error(`USB OUT status: ${outRes.status}`);
      }

      let rxBuf = this.rxResidual;
      this.rxResidual = new Uint8Array(0);

      for (let attempt = 0; attempt < maxReads; attempt += 1) {
        const inRes = await this.device.transferIn(USB_EP_IN, 256);
        if (inRes.status !== "ok") {
          throw new Error(`USB IN status: ${inRes.status}`);
        }
        if (inRes.data && inRes.data.byteLength > 0) {
          const chunk = new Uint8Array(
            inRes.data.buffer,
            inRes.data.byteOffset,
            inRes.data.byteLength,
          );
          rxBuf = mergeBytes(rxBuf, chunk);

          while (rxBuf.length > 0) {
            const { frame, remaining, versionMismatch } = tryExtractFrame(rxBuf);
            rxBuf = remaining;
            if (versionMismatch !== null) {
              this.rxResidual = rxBuf;
              throw new Error(
                `Protocol version mismatch: device speaks v${versionMismatch}, studio expects v${PROTO_VER}.`,
              );
            }
            if (!frame) break;
            if (frame.opcode === opcode && frame.seq === seq) {
              this.rxResidual = rxBuf;
              return frame.payload;
            }
          }
        }
      }

      this.rxResidual = rxBuf;
      throw new Error(`Timeout waiting for reply to opcode 0x${opcode.toString(16)}`);
    });
  }

  /**
   * @returns {Promise<import("./protocol.js").DeviceInfo>}
   */
  async getInfo() {
    const rsp = await this.sendCommand(OPCODE.GET_INFO);
    if (rsp.byteLength !== INFO_PAYLOAD_BYTES) {
      throw new Error(`Unexpected GET_INFO payload length: ${rsp.byteLength}`);
    }
    return decodeInfo(rsp);
  }

  /**
   * @returns {Promise<import("./protocol.js").DspConfig>}
   */
  async getDspConfig() {
    const rsp = await this.sendCommand(OPCODE.GET_DSP_CONFIG);
    if (rsp.byteLength !== DSP_CONFIG_BYTES) {
      throw new Error(`Unexpected GET_DSP_CONFIG payload length: ${rsp.byteLength}`);
    }
    return decodeDspConfig(rsp);
  }

  /**
   * @param {import("./protocol.js").DspConfig} cfg
   * @returns {Promise<{ status: number, config: import("./protocol.js").DspConfig | null }>}
   */
  async setDspConfig(cfg) {
    const rsp = await this.sendCommand(OPCODE.SET_DSP_CONFIG, encodeDspConfig(cfg));
    if (rsp.byteLength === 1 + DSP_CONFIG_BYTES) {
      return { status: rsp[0] ?? 0xff, config: decodeDspConfig(rsp, 1) };
    }
    return { status: rsp[0] ?? 0xff, config: null };
  }

  /**
   * @param {number} bandIdx
   * @param {import("./protocol.js").EqBand} band
   * @returns {Promise<{ status: number, bandIdx: number, band: import("./protocol.js").EqBand | null }>}
   */
  async setEqBand(bandIdx, band) {
    const rsp = await this.sendCommand(OPCODE.SET_EQ_BAND, encodeSetEqBand(bandIdx, band));
    if (rsp.byteLength === 9) {
      return decodeSetEqBandAck(rsp);
    }
    return { status: rsp[0] ?? 0xff, bandIdx, band: null };
  }

  /**
   * @param {import("./protocol.js").GlobalsConfig | import("./protocol.js").DspConfig} cfg
   * @returns {Promise<{ status: number, globals: import("./protocol.js").GlobalsConfig | null }>}
   */
  async setGlobal(cfg) {
    const rsp = await this.sendCommand(OPCODE.SET_GLOBAL, encodeGlobals(cfg));
    if (rsp.byteLength === 7) {
      return { status: rsp[0] ?? 0xff, globals: decodeGlobals(rsp, 1) };
    }
    return { status: rsp[0] ?? 0xff, globals: null };
  }

  /**
   * @returns {Promise<{ status: number, config: import("./protocol.js").DspConfig | null }>}
   */
  async resetDsp() {
    const rsp = await this.sendCommand(OPCODE.RESET_DSP);
    if (rsp.byteLength === 1 + DSP_CONFIG_BYTES) {
      return { status: rsp[0] ?? 0xff, config: decodeDspConfig(rsp, 1) };
    }
    return { status: rsp[0] ?? 0xff, config: null };
  }

  /**
   * @returns {Promise<import("./protocol.js").NvmSaveResponse>}
   */
  async nvmSave() {
    const rsp = await this.sendCommand(OPCODE.NVM_SAVE);
    return decodeNvmSaveResponse(rsp);
  }
}

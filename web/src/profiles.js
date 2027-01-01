// @ts-check
/**
 * Browser localStorage profile library with JSON export/import and sanitization.
 */

import { sanitizeConfig } from "./protocol.js";

export const STORAGE_KEY = "clak2_webusb_profiles_v1";

/**
 * @typedef {object} ProfileEntry
 * @property {string} name
 * @property {string} savedAt
 * @property {import("./protocol.js").DspConfig} config
 */

/**
 * @typedef {object} ProfileStorage
 * @property {(key: string) => string | null} getItem
 * @property {(key: string, value: string) => void} setItem
 * @property {(key: string) => void} [removeItem]
 */

/**
 * @typedef {object} ProfileImportResult
 * @property {number} imported
 * @property {number} total
 */

function getDefaultStorage() {
  try {
    return globalThis.localStorage ?? null;
  } catch {
    return null;
  }
}

/** Persistent local profile store backed by `Storage`. */
export class ProfileStore {
  /**
   * @param {{ storage?: ProfileStorage | null, key?: string, now?: () => string }} [options]
   */
  constructor({
    storage = getDefaultStorage(),
    key = STORAGE_KEY,
    now = () => new Date().toISOString(),
  } = {}) {
    this.storage = storage;
    this.key = key;
    this.now = now;
  }

  /**
   * @returns {ProfileEntry[]}
   */
  list() {
    if (!this.storage) return [];
    try {
      const raw = this.storage.getItem(this.key);
      if (!raw) return [];
      const parsed = JSON.parse(raw);
      if (!Array.isArray(parsed)) return [];
      return parsed
        .filter((entry) => entry && typeof entry.name === "string" && entry.name.trim() !== "")
        .map((entry) => ({
          name: entry.name.trim(),
          savedAt: typeof entry.savedAt === "string" ? entry.savedAt : "",
          config: sanitizeConfig(entry.config),
        }));
    } catch {
      return [];
    }
  }

  #write(entries) {
    if (!this.storage) return;
    this.storage.setItem(this.key, JSON.stringify(entries));
  }

  /**
   * @param {string} name
   * @param {import("./protocol.js").DspConfig} config
   * @returns {ProfileEntry}
   */
  save(name, config) {
    const trimmed = String(name ?? "").trim();
    if (!trimmed) {
      throw new Error("Profile name cannot be empty.");
    }
    const entries = this.list();
    const entry = {
      name: trimmed,
      savedAt: this.now(),
      config: sanitizeConfig(config),
    };
    const existingIdx = entries.findIndex((p) => p.name.toLowerCase() === trimmed.toLowerCase());
    if (existingIdx >= 0) {
      entries[existingIdx] = entry;
    } else {
      entries.unshift(entry);
    }
    this.#write(entries);
    return entry;
  }

  /**
   * @param {number} index
   * @returns {ProfileEntry | null}
   */
  remove(index) {
    const entries = this.list();
    if (!Number.isInteger(index) || index < 0 || index >= entries.length) {
      return null;
    }
    const [removed] = entries.splice(index, 1);
    this.#write(entries);
    return removed;
  }

  /**
   * @returns {string}
   */
  exportJson() {
    return JSON.stringify(this.list(), null, 2);
  }

  /**
   * @param {string} jsonText
   * @param {{ merge?: boolean }} [options]
   * @returns {ProfileImportResult}
   */
  importJson(jsonText, { merge = true } = {}) {
    let parsed;
    try {
      parsed = JSON.parse(String(jsonText ?? ""));
    } catch {
      throw new Error("Invalid JSON in profile import.");
    }
    if (!Array.isArray(parsed)) {
      throw new Error("Profile import must be a JSON array.");
    }
    const incoming = parsed
      .filter((entry) => entry && typeof entry.name === "string" && entry.name.trim() !== "")
      .map((entry) => ({
        name: entry.name.trim(),
        savedAt: typeof entry.savedAt === "string" ? entry.savedAt : this.now(),
        config: sanitizeConfig(entry.config),
      }));

    if (!merge) {
      this.#write(incoming);
      return { imported: incoming.length, total: incoming.length };
    }

    const current = this.list();
    for (const entry of incoming) {
      const idx = current.findIndex((p) => p.name.toLowerCase() === entry.name.toLowerCase());
      if (idx >= 0) {
        current[idx] = entry;
      } else {
        current.push(entry);
      }
    }
    this.#write(current);
    return { imported: incoming.length, total: current.length };
  }
}

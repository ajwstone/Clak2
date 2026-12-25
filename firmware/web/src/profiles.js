// @ts-check
/**
 * Browser localStorage profile library with JSON export/import and sanitization.
 */

import { sanitizeConfig } from "./protocol.js";

export const STORAGE_KEY = "clak2_webusb_profiles_v1";

function getDefaultStorage() {
  try {
    return globalThis.localStorage ?? null;
  } catch {
    return null;
  }
}

export class ProfileStore {
  constructor({
    storage = getDefaultStorage(),
    key = STORAGE_KEY,
    now = () => new Date().toISOString(),
  } = {}) {
    this.storage = storage;
    this.key = key;
    this.now = now;
  }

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

  remove(index) {
    const entries = this.list();
    if (!Number.isInteger(index) || index < 0 || index >= entries.length) {
      return null;
    }
    const [removed] = entries.splice(index, 1);
    this.#write(entries);
    return removed;
  }

  exportJson() {
    return JSON.stringify(this.list(), null, 2);
  }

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

import assert from "node:assert/strict";
import { describe, it } from "node:test";

import { ProfileStore, STORAGE_KEY } from "../src/profiles.js";
import { makeDefaultConfig } from "../src/protocol.js";

function makeMemoryStorage() {
  const map = new Map();
  return {
    getItem(k) {
      return map.has(k) ? map.get(k) : null;
    },
    setItem(k, v) {
      map.set(k, String(v));
    },
    removeItem(k) {
      map.delete(k);
    },
  };
}

describe("ProfileStore", () => {
  it("saves, lists, case-insensitively overwrites, and removes profiles", () => {
    const storage = makeMemoryStorage();
    let tick = 0;
    const store = new ProfileStore({ storage, now: () => `2026-12-24T00:00:0${tick++}Z` });

    assert.throws(() => store.save("   ", makeDefaultConfig()), /cannot be empty/);

    const a = makeDefaultConfig();
    a.preampDb = -3.0;
    store.save("HD600 Harman", a);

    const b = makeDefaultConfig();
    b.crossfeed = 4;
    store.save("Speakers ITD", b);
    assert.equal(store.list().length, 2);
    assert.equal(store.list()[0].name, "Speakers ITD");

    // Case-insensitive overwrite keeps list length = 2
    const a2 = makeDefaultConfig();
    a2.preampDb = -6.0;
    store.save("hd600 harman", a2);
    const list = store.list();
    assert.equal(list.length, 2);
    assert.equal(list[1].name, "hd600 harman");
    assert.equal(list[1].config.preampDb, -6.0);

    assert.equal(store.remove(99), null);
    const removed = store.remove(0);
    assert.equal(removed.name, "Speakers ITD");
    assert.equal(store.list().length, 1);
  });

  it("handles corrupt localStorage JSON gracefully and sanitizes configs", () => {
    const storage = makeMemoryStorage();
    storage.setItem(STORAGE_KEY, "{not valid json");
    const store = new ProfileStore({ storage });
    assert.deepEqual(store.list(), []);

    storage.setItem(STORAGE_KEY, JSON.stringify([{ name: "Bad", config: { preampDb: 999 } }]));
    const loaded = store.list();
    assert.equal(loaded.length, 1);
    assert.equal(loaded[0].config.preampDb, 6.0);
  });

  it("exports and imports profile libraries as JSON with validation", () => {
    const src = new ProfileStore({ storage: makeMemoryStorage(), now: () => "2026-12-24T12:00:00Z" });
    const cfg = makeDefaultConfig();
    cfg.eqEnabled = true;
    cfg.bands[0] = { type: 1, freqHz: 1000, q: 1.4, gainDb: 3.0 };
    src.save("Reference", cfg);

    const json = src.exportJson();
    const dst = new ProfileStore({ storage: makeMemoryStorage(), now: () => "2026-12-24T12:00:00Z" });
    assert.deepEqual(dst.importJson(json), { imported: 1, total: 1 });
    assert.deepEqual(dst.list()[0].config, cfg);

    assert.throws(() => dst.importJson("{"), /Invalid JSON/);
    assert.throws(() => dst.importJson('{"not":"array"}'), /JSON array/);

    assert.deepEqual(dst.importJson(json, { merge: false }), { imported: 1, total: 1 });
  });
});

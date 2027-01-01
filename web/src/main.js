// @ts-check
/**
 * Thin DOM bootstrap connecting CLAK2 WebUSB Studio UI to AppController and BodePlot.
 */

import { exportAutoEqText } from "./autoeq.js";
import { BodePlot } from "./bode_plot.js";
import { AppController } from "./controller.js";
import { ProfileStore } from "./profiles.js";
import {
  BAND_COLORS,
  BOUNDS,
  CROSSFEED_PRESETS,
  FILTER_TYPES,
  NUM_BANDS,
  clamp,
  finiteOr,
} from "./protocol.js";
import { Clak2Transport } from "./transport.js";

/**
 * @param {string} id
 * @returns {HTMLElement}
 */
function requireEl(id) {
  const node = document.getElementById(id);
  if (!node) {
    throw new Error(`Missing required DOM element: #${id}`);
  }
  return node;
}

/** @param {string} id */
const requireInput = (id) => /** @type {HTMLInputElement} */ (requireEl(id));
/** @param {string} id */
const requireSelect = (id) => /** @type {HTMLSelectElement} */ (requireEl(id));
/** @param {string} id */
const requireButton = (id) => /** @type {HTMLButtonElement} */ (requireEl(id));
/** @param {string} id */
const requireCanvas = (id) => /** @type {HTMLCanvasElement} */ (requireEl(id));
/** @param {string} id */
const requireTextArea = (id) => /** @type {HTMLTextAreaElement} */ (requireEl(id));

const el = {
  statusPill: requireEl("statusPill"),
  statusText: requireEl("statusText"),
  btnConnect: requireButton("btnConnect"),
  btnDisconnect: requireButton("btnDisconnect"),
  telRate: requireEl("telRate"),
  telStream: requireEl("telStream"),
  telVol: requireEl("telVol"),
  telVolReg: requireEl("telVolReg"),
  telCpu: requireEl("telCpu"),
  telCycles: requireEl("telCycles"),
  telIsr: requireEl("telIsr"),
  telUsb: requireEl("telUsb"),
  telStack: requireEl("telStack"),
  telUnderruns: requireEl("telUnderruns"),
  telPower: requireEl("telPower"),
  telNvm: requireEl("telNvm"),
  telFw: requireEl("telFw"),
  selCrossfeed: requireSelect("selCrossfeed"),
  chkClipper: requireInput("chkClipper"),
  chkEqEnable: requireInput("chkEqEnable"),
  rngPreamp: requireInput("rngPreamp"),
  numPreamp: requireInput("numPreamp"),
  btnResetDsp: requireButton("btnResetDsp"),
  dirtyBadge: requireEl("dirtyBadge"),
  btnSaveDac: requireButton("btnSaveDac"),
  bodeCanvas: requireCanvas("bodeCanvas"),
  bodeReadout: requireEl("bodeReadout"),
  eqTableBody: requireEl("eqTableBody"),
  autoeqText: requireTextArea("autoeqText"),
  btnImportAutoEq: requireButton("btnImportAutoEq"),
  btnExportAutoEq: requireButton("btnExportAutoEq"),
  btnLoadFileAutoEq: requireButton("btnLoadFileAutoEq"),
  btnDownloadAutoEq: requireButton("btnDownloadAutoEq"),
  fileAutoEq: requireInput("fileAutoEq"),
  inpProfileName: requireInput("inpProfileName"),
  btnSaveProfile: requireButton("btnSaveProfile"),
  btnExportProfiles: requireButton("btnExportProfiles"),
  btnImportProfiles: requireButton("btnImportProfiles"),
  fileProfiles: requireInput("fileProfiles"),
  profileList: requireEl("profileList"),
  toastWrap: requireEl("toastWrap"),
};

/**
 * @param {string} msg
 * @param {import("./controller.js").ToastKind} [kind="info"]
 * @param {number} [durationMs=3600]
 * @returns {void}
 */
function showToast(msg, kind = "info", durationMs = 3600) {
  const node = document.createElement("div");
  node.className = `toast ${kind}`;
  node.textContent = msg;
  el.toastWrap.appendChild(node);
  window.setTimeout(() => node.remove(), durationMs);
}

/**
 * @param {string} filename
 * @param {string} content
 * @param {string} [mimeType="text/plain;charset=utf-8"]
 * @returns {void}
 */
function downloadTextFile(filename, content, mimeType = "text/plain;charset=utf-8") {
  const blob = new Blob([content], { type: mimeType });
  const url = URL.createObjectURL(blob);
  const a = document.createElement("a");
  a.href = url;
  a.download = filename;
  a.click();
  URL.revokeObjectURL(url);
}

/**
 * @returns {void}
 */
function buildCrossfeedOptions() {
  el.selCrossfeed.replaceChildren();
  for (const preset of CROSSFEED_PRESETS) {
    const opt = document.createElement("option");
    opt.value = String(preset.id);
    opt.textContent = preset.label;
    el.selCrossfeed.appendChild(opt);
  }
}

/** @type {Array<{tr: HTMLTableRowElement, selType: HTMLSelectElement, numFreq: HTMLInputElement, numQ: HTMLInputElement, rngGain: HTMLInputElement, numGain: HTMLInputElement}>} */
const bandRows = [];

/**
 * @param {AppController} controller
 * @returns {void}
 */
function buildEqTable(controller) {
  el.eqTableBody.replaceChildren();
  bandRows.length = 0;

  for (let i = 0; i < NUM_BANDS; i += 1) {
    const tr = document.createElement("tr");

    const tdIdx = document.createElement("td");
    const tag = document.createElement("span");
    tag.className = "band-tag";
    const dot = document.createElement("span");
    dot.className = "band-dot";
    dot.style.background = BAND_COLORS[i];
    tag.appendChild(dot);
    tag.appendChild(document.createTextNode(`B${i + 1}`));
    tdIdx.appendChild(tag);
    tr.appendChild(tdIdx);

    const tdType = document.createElement("td");
    const selType = document.createElement("select");
    for (const ft of FILTER_TYPES) {
      const opt = document.createElement("option");
      opt.value = String(ft.id);
      opt.textContent = ft.name;
      selType.appendChild(opt);
    }
    tdType.appendChild(selType);
    tr.appendChild(tdType);

    const tdFreq = document.createElement("td");
    const numFreq = document.createElement("input");
    numFreq.type = "number";
    numFreq.min = String(BOUNDS.freqMin);
    numFreq.max = String(BOUNDS.freqMax);
    numFreq.step = "1";
    tdFreq.appendChild(numFreq);
    tr.appendChild(tdFreq);

    const tdQ = document.createElement("td");
    const numQ = document.createElement("input");
    numQ.type = "number";
    numQ.min = BOUNDS.qMin.toFixed(2);
    numQ.max = BOUNDS.qMax.toFixed(2);
    numQ.step = "0.01";
    tdQ.appendChild(numQ);
    tr.appendChild(tdQ);

    const tdGain = document.createElement("td");
    tdGain.className = "gain-cell";
    const rngGain = document.createElement("input");
    rngGain.type = "range";
    rngGain.min = String(BOUNDS.gainMin);
    rngGain.max = String(BOUNDS.gainMax);
    rngGain.step = "0.1";
    const numGain = document.createElement("input");
    numGain.type = "number";
    numGain.min = String(BOUNDS.gainMin);
    numGain.max = String(BOUNDS.gainMax);
    numGain.step = "0.1";
    tdGain.appendChild(rngGain);
    tdGain.appendChild(numGain);
    tr.appendChild(tdGain);

    el.eqTableBody.appendChild(tr);
    bandRows.push({ tr, selType, numFreq, numQ, rngGain, numGain });

    selType.addEventListener("change", () => {
      controller.updateBand(i, { type: Number(selType.value) }, { immediate: true });
    });

    numFreq.addEventListener("input", () => {
      const val = finiteOr(numFreq.value, NaN);
      if (Number.isFinite(val)) {
        controller.updateBand(i, { freqHz: clamp(Math.round(val), BOUNDS.freqMin, BOUNDS.freqMax) });
      }
    });
    numFreq.addEventListener("change", () => {
      const fallback = controller.config.bands[i]?.freqHz ?? 1000;
      const val = finiteOr(numFreq.value, fallback);
      controller.updateBand(i, { freqHz: val }, { immediate: true });
    });

    numQ.addEventListener("input", () => {
      const val = finiteOr(numQ.value, NaN);
      if (Number.isFinite(val)) {
        controller.updateBand(i, { q: clamp(Math.round(val * 100) / 100, BOUNDS.qMin, BOUNDS.qMax) });
      }
    });
    numQ.addEventListener("change", () => {
      const fallback = controller.config.bands[i]?.q ?? 0.71;
      const val = finiteOr(numQ.value, fallback);
      controller.updateBand(i, { q: val }, { immediate: true });
    });

    rngGain.addEventListener("input", () => {
      controller.updateBand(i, { gainDb: Number(rngGain.value) });
    });
    rngGain.addEventListener("change", () => {
      controller.updateBand(i, { gainDb: Number(rngGain.value) }, { immediate: true });
    });

    numGain.addEventListener("input", () => {
      const val = finiteOr(numGain.value, NaN);
      if (Number.isFinite(val)) {
        controller.updateBand(
          i,
          { gainDb: clamp(Math.round(val * 10) / 10, BOUNDS.gainMin, BOUNDS.gainMax) },
        );
      }
    });
    numGain.addEventListener("change", () => {
      const fallback = controller.config.bands[i]?.gainDb ?? 0.0;
      const val = finiteOr(numGain.value, fallback);
      controller.updateBand(i, { gainDb: val }, { immediate: true });
    });
  }
}

/**
 * @param {HTMLInputElement} input
 * @param {string} value
 * @returns {void}
 */
function setValueIfUnfocused(input, value) {
  if (document.activeElement !== input) {
    input.value = value;
  }
}

/**
 * @param {import("./profiles.js").ProfileEntry[]} profiles
 * @param {AppController} controller
 * @returns {void}
 */
function renderProfiles(profiles, controller) {
  el.profileList.replaceChildren();
  if (profiles.length === 0) {
    const empty = document.createElement("div");
    empty.className = "profile-empty";
    empty.textContent = "No saved profiles yet. Save your current DSP setup locally.";
    el.profileList.appendChild(empty);
    return;
  }

  profiles.forEach((prof, idx) => {
    const item = document.createElement("div");
    item.className = "profile-item";

    const meta = document.createElement("div");
    meta.className = "profile-meta";
    const nameEl = document.createElement("div");
    nameEl.className = "profile-name";
    nameEl.textContent = prof.name;
    const activeBands = (prof.config?.bands || []).filter((b) => b.type !== 0).length;
    const subEl = document.createElement("div");
    subEl.className = "profile-sub";
    subEl.textContent = `${activeBands} bands · Pre ${Number(prof.config?.preampDb ?? 0).toFixed(1)} dB · CF ${prof.config?.crossfeed ?? 0}`;
    meta.appendChild(nameEl);
    meta.appendChild(subEl);

    const actions = document.createElement("div");
    actions.className = "profile-actions";

    const btnLoad = document.createElement("button");
    btnLoad.textContent = "Load";
    btnLoad.addEventListener("click", () => {
      void controller.loadProfile(idx);
    });

    const btnDel = document.createElement("button");
    btnDel.className = "danger";
    btnDel.textContent = "✕";
    btnDel.title = "Delete profile";
    btnDel.addEventListener("click", () => {
      controller.deleteProfile(idx);
    });

    actions.appendChild(btnLoad);
    actions.appendChild(btnDel);
    item.appendChild(meta);
    item.appendChild(actions);
    el.profileList.appendChild(item);
  });
}

/**
 * @param {import("./controller.js").AppSnapshot} snap
 * @param {BodePlot} bodePlot
 * @param {AppController} controller
 * @returns {void}
 */
function renderSnapshot(snap, bodePlot, controller) {
  // Connection controls & status pill
  el.btnConnect.disabled = snap.connected;
  el.btnDisconnect.disabled = !snap.connected;
  el.statusPill.classList.remove("connected", "error");
  if (snap.connected) {
    el.statusPill.classList.add("connected");
  } else if (snap.statusError) {
    el.statusPill.classList.add("error");
  }
  el.statusText.textContent = snap.statusLabel;

  // Telemetry grid
  const t = snap.telemetry;
  el.telRate.textContent = t.rateText;
  el.telStream.textContent = t.streamText;
  el.telVol.textContent = t.volText;
  el.telVolReg.textContent = t.volRegText;
  el.telCpu.textContent = t.cpuText;
  el.telCycles.textContent = t.cyclesText;
  el.telIsr.textContent = t.isrText;
  el.telUsb.textContent = t.usbText;
  el.telStack.textContent = t.stackText;
  el.telUnderruns.textContent = t.underrunsText;
  el.telUnderruns.classList.toggle("warn", t.underrunsSeverity === "warn");

  el.telPower.textContent = t.powerText;
  el.telPower.classList.remove("ok", "warn", "err");
  if (t.powerSeverity !== "idle") {
    el.telPower.classList.add(t.powerSeverity);
  }
  el.telNvm.textContent = t.nvmText;
  el.telFw.textContent = t.fwText;

  // Global DSP bar & Save to DAC badge
  const cfg = snap.config;
  el.selCrossfeed.value = String(cfg.crossfeed);
  el.chkClipper.checked = cfg.softClipper;
  el.chkEqEnable.checked = cfg.eqEnabled;
  setValueIfUnfocused(el.rngPreamp, String(cfg.preampDb));
  setValueIfUnfocused(el.numPreamp, cfg.preampDb.toFixed(1));

  const cooldownActive = snap.nvmCooldownRemainingMs > 0;
  el.btnSaveDac.disabled = !snap.connected || !snap.hasNvm || cooldownActive;
  el.btnSaveDac.textContent = cooldownActive
    ? `Wait ${(snap.nvmCooldownRemainingMs / 1000).toFixed(1)}s`
    : "Save to DAC";

  el.dirtyBadge.classList.remove("ok", "warn", "idle");
  if (!snap.connected) {
    el.dirtyBadge.textContent = "Offline";
    el.dirtyBadge.classList.add("idle");
  } else if (!snap.hasNvm) {
    el.dirtyBadge.textContent = "No NVM";
    el.dirtyBadge.classList.add("idle");
  } else if (snap.dirty) {
    el.dirtyBadge.textContent = "Unsaved";
    el.dirtyBadge.classList.add("warn");
  } else {
    el.dirtyBadge.textContent = "Saved";
    el.dirtyBadge.classList.add("ok");
  }

  // EQ table
  for (let i = 0; i < NUM_BANDS; i += 1) {
    const b = cfg.bands[i];
    const row = bandRows[i];
    const meta = FILTER_TYPES[b.type] || FILTER_TYPES[0];
    row.tr.classList.toggle("bypassed", b.type === 0);
    row.selType.value = String(b.type);
    setValueIfUnfocused(row.numFreq, String(b.freqHz));
    setValueIfUnfocused(row.numQ, b.q.toFixed(2));
    setValueIfUnfocused(row.rngGain, String(b.gainDb));
    setValueIfUnfocused(row.numGain, b.gainDb.toFixed(1));

    row.numFreq.disabled = b.type === 0;
    row.numQ.disabled = !meta.hasQ;
    row.rngGain.disabled = !meta.hasGain;
    row.numGain.disabled = !meta.hasGain;
  }

  // Plot & profiles
  bodePlot.setData(cfg, snap.sampleRateHz);
  renderProfiles(snap.profiles, controller);
}

// Bootstrap & event wiring
const transport = new Clak2Transport();
const profiles = new ProfileStore();

let controller = null;
const bodePlot = new BodePlot(el.bodeCanvas, el.bodeReadout, {
  onBandEdit: (bandIdx, patch) => controller.updateBand(bandIdx, patch),
  onBandCommit: (bandIdx) => controller.pushBandNow(bandIdx),
});

controller = new AppController({
  transport,
  profiles,
  onStateChange: (snap) => renderSnapshot(snap, bodePlot, controller),
  onToast: showToast,
});

buildCrossfeedOptions();
buildEqTable(controller);
renderSnapshot(controller.getSnapshot(), bodePlot, controller);

el.btnConnect.addEventListener("click", () => {
  void controller.connect();
});
el.btnDisconnect.addEventListener("click", () => {
  void controller.disconnect(false);
});

el.selCrossfeed.addEventListener("change", () => {
  controller.updateGlobals({ crossfeed: Number(el.selCrossfeed.value) }, { immediate: true });
});
el.chkClipper.addEventListener("change", () => {
  controller.updateGlobals({ softClipper: el.chkClipper.checked }, { immediate: true });
});
el.chkEqEnable.addEventListener("change", () => {
  controller.updateGlobals({ eqEnabled: el.chkEqEnable.checked }, { immediate: true });
});

el.rngPreamp.addEventListener("input", () => {
  controller.updateGlobals({ preampDb: Number(el.rngPreamp.value) });
});
el.rngPreamp.addEventListener("change", () => {
  controller.updateGlobals({ preampDb: Number(el.rngPreamp.value) }, { immediate: true });
});
el.numPreamp.addEventListener("input", () => {
  const val = finiteOr(el.numPreamp.value, NaN);
  if (Number.isFinite(val)) {
    controller.updateGlobals({ preampDb: val });
  }
});
el.numPreamp.addEventListener("change", () => {
  const val = finiteOr(el.numPreamp.value, controller.config.preampDb);
  controller.updateGlobals({ preampDb: val }, { immediate: true });
});

el.btnResetDsp.addEventListener("click", () => {
  void controller.resetDsp();
});
el.btnSaveDac.addEventListener("click", () => {
  void controller.saveToNvm();
});

el.btnImportAutoEq.addEventListener("click", () => {
  void controller.importAutoEq(el.autoeqText.value);
});
el.btnExportAutoEq.addEventListener("click", () => {
  el.autoeqText.value = exportAutoEqText(controller.config);
  showToast("Exported current EQ to AutoEQ text box.", "info");
});
el.btnLoadFileAutoEq.addEventListener("click", () => el.fileAutoEq.click());
el.fileAutoEq.addEventListener("change", async () => {
  const file = el.fileAutoEq.files?.[0];
  if (!file) return;
  try {
    el.autoeqText.value = await file.text();
    showToast(`Loaded "${file.name}". Click Import & Push to apply.`, "info");
  } catch (err) {
    showToast(`Failed to read file: ${err instanceof Error ? err.message : String(err)}`, "err");
  } finally {
    el.fileAutoEq.value = "";
  }
});
el.btnDownloadAutoEq.addEventListener("click", () => {
  const text = exportAutoEqText(controller.config);
  el.autoeqText.value = text;
  downloadTextFile("clak2_autoeq.txt", `${text}\n`);
});

el.btnSaveProfile.addEventListener("click", () => {
  const saved = controller.saveProfile(el.inpProfileName.value);
  if (saved) el.inpProfileName.value = "";
});
el.btnExportProfiles.addEventListener("click", () => {
  downloadTextFile("clak2_profiles.json", `${profiles.exportJson()}\n`, "application/json");
});
el.btnImportProfiles.addEventListener("click", () => el.fileProfiles.click());
el.fileProfiles.addEventListener("change", async () => {
  const file = el.fileProfiles.files?.[0];
  if (!file) return;
  try {
    const text = await file.text();
    controller.importProfilesJson(text);
  } catch (err) {
    showToast(`Failed to read file: ${err instanceof Error ? err.message : String(err)}`, "err");
  } finally {
    el.fileProfiles.value = "";
  }
});

void controller.tryAutoReconnect();

# CLAK2 WebUSB DSP Studio

Zero-dependency, offline-safe browser control UI for the **CLAK2 STM32H7B0VBT6** USB DAC (`VID:PID CAFE:4010`, Interface 2 Vendor Bulk). Built with native ES modules and tested using Node's built-in `node:test` runner (no `node_modules`, no bundler).

## 1. Linux udev Permissions

On Linux, install the provided udev rule so Chromium/Chrome/Edge can open the vendor bulk interface without root:

```bash
sudo cp 99-clak2-webusb.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger
```

Unplug and replug the DAC if it was already connected.

## 2. Launch Locally

Native ES modules and the WebUSB API require a secure origin (`http://127.0.0.1` or `https://`), not `file://`.

```bash
cd firmware/web
npm run serve
```

Then open <http://127.0.0.1:8080/> in Chromium, Chrome, or Edge. Override the port with `PORT=8090 npm run serve` or `node serve.mjs --port 8090`.

## 3. Run Tests & Coverage

Requires Node.js >= 22 (verified on Node v24):

```bash
cd firmware/web
npm test
npm run test:cov
```

## 4. Architecture

| File | Responsibility |
| :--- | :--- |
| `index.html` | Semantic HTML5 shell loading `./styles.css` and `./src/main.js`. |
| `styles.css` | Dark studio theme, responsive layout, status/dirty/warning badges. |
| `serve.mjs` | Zero-dependency `127.0.0.1` static dev server with traversal protection. |
| `src/protocol.js` | Wire constants, IEEE 802.3 CRC-32, framing, clamping codecs matching `dsp_codec.hpp` & `webusb_protocol.hpp`. |
| `src/svf_math.js` | Exact analytical Cytomic/ZDF SVF z-domain magnitude math matching `svf_eq.hpp`. |
| `src/autoeq.js` | AutoEQ `.txt` parser (skips `OFF` filters cleanly, reports truncations/warnings) & exporter. |
| `src/profiles.js` | `ProfileStore` (`localStorage` library + JSON import/export). |
| `src/transport.js` | `Clak2Transport` WebUSB bulk queue, frame reassembly, and 7 high-level RPCs. |
| `src/controller.js` | DOM-free `AppController` managing debounce, race-safe cancellation, dirty tracking, NVM cooldown, and telemetry. |
| `src/bode_plot.js` | Interactive Canvas Bode plot (`ResizeObserver`, drag freq/gain, wheel Q adjust, Escape cancel). |
| `src/main.js` | Thin DOM wiring connecting controls, table rows, plot, notifications, and auto-reconnect. |

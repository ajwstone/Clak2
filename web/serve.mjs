// @ts-check
import http from "node:http";
import fs from "node:fs/promises";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const MIME_TYPES = Object.freeze({
  ".html": "text/html; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".mjs": "text/javascript; charset=utf-8",
  ".json": "application/json; charset=utf-8",
  ".svg": "image/svg+xml",
  ".txt": "text/plain; charset=utf-8",
});

/**
 * Safely resolves a URL pathname under `webRoot`.
 * Returns `null` for null bytes, invalid URI encoding, or traversal outside `webRoot`.
 * @param {string} webRoot
 * @param {string} urlPath
 * @returns {string | null}
 */
export function resolveStaticPath(webRoot, urlPath) {
  if (typeof urlPath !== "string") {
    return null;
  }
  let decoded;
  try {
    decoded = decodeURIComponent(urlPath.split("?")[0].split("#")[0]);
  } catch {
    return null;
  }
  if (decoded.includes("\0")) {
    return null;
  }
  const normalizedRel = decoded === "/" ? "index.html" : decoded.replace(/^\/+/, "");
  if (normalizedRel === "") {
    return path.resolve(webRoot, "index.html");
  }
  const rootResolved = path.resolve(webRoot);
  const candidate = path.resolve(rootResolved, normalizedRel);
  if (candidate !== rootResolved && !candidate.startsWith(rootResolved + path.sep)) {
    return null;
  }
  return candidate;
}

/**
 * Resolves the HTTP listen port from CLI flags (`--port`) or `env.PORT`, defaulting to 8080.
 * @param {string[]} argv
 * @param {Record<string, string | undefined>} env
 * @returns {number}
 */
function parsePort(argv, env) {
  for (let i = 0; i < argv.length; i += 1) {
    if (argv[i] === "--port" && argv[i + 1]) {
      const n = Number(argv[i + 1]);
      if (Number.isInteger(n) && n > 0 && n <= 65535) return n;
    }
    if (argv[i].startsWith("--port=")) {
      const n = Number(argv[i].slice("--port=".length));
      if (Number.isInteger(n) && n > 0 && n <= 65535) return n;
    }
  }
  const envPort = Number(env.PORT);
  if (Number.isInteger(envPort) && envPort > 0 && envPort <= 65535) {
    return envPort;
  }
  return 8080;
}

/**
 * Creates a local static HTTP server rooted at `webRoot`.
 * @param {string} webRoot
 * @returns {http.Server}
 */
export function createStaticServer(webRoot) {
  return http.createServer(async (req, res) => {
    if (req.method !== "GET" && req.method !== "HEAD") {
      res.writeHead(405, { "Content-Type": "text/plain; charset=utf-8" });
      res.end("Method Not Allowed");
      return;
    }
    const target = resolveStaticPath(webRoot, req.url || "/");
    if (!target) {
      res.writeHead(403, { "Content-Type": "text/plain; charset=utf-8" });
      res.end("Forbidden");
      return;
    }
    try {
      const stat = await fs.stat(target);
      const filePath = stat.isDirectory() ? path.join(target, "index.html") : target;
      const data = await fs.readFile(filePath);
      const ext = path.extname(filePath).toLowerCase();
      res.writeHead(200, {
        "Content-Type": MIME_TYPES[ext] || "application/octet-stream",
        "Cache-Control": "no-store",
        "Content-Length": data.byteLength,
      });
      res.end(req.method === "HEAD" ? undefined : data);
    } catch {
      res.writeHead(404, { "Content-Type": "text/plain; charset=utf-8" });
      res.end("Not Found");
    }
  });
}

const isMain =
  process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href;

if (isMain) {
  const webRoot = path.dirname(fileURLToPath(import.meta.url));
  const port = parsePort(process.argv.slice(2), process.env);
  const server = createStaticServer(webRoot);
  server.listen(port, "127.0.0.1", () => {
    console.log(`CLAK2 WebUSB Studio serving at http://127.0.0.1:${port}/`);
  });
}

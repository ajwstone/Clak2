// @ts-check
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { describe, it } from "node:test";
import { fileURLToPath } from "node:url";

const TEST_DIR = path.dirname(fileURLToPath(import.meta.url));
const WEB_DIR = path.resolve(TEST_DIR, "..");
const SRC_DIR = path.join(WEB_DIR, "src");

const srcFiles = fs
  .readdirSync(SRC_DIR)
  .filter((f) => f.endsWith(".js"))
  .sort();

describe("WebUSB studio defensive JS hygiene", () => {
  it("enables strict checkJs in jsconfig.json", () => {
    const cfgPath = path.join(WEB_DIR, "jsconfig.json");
    assert.ok(fs.existsSync(cfgPath), "jsconfig.json must exist");
    const cfg = JSON.parse(fs.readFileSync(cfgPath, "utf8"));
    assert.equal(cfg.compilerOptions?.checkJs, true);
    assert.equal(cfg.compilerOptions?.strict, true);
    assert.equal(cfg.compilerOptions?.noUncheckedIndexedAccess, true);
  });

  it("enforces // @ts-check on every module in src/", () => {
    for (const file of srcFiles) {
      const content = fs.readFileSync(path.join(SRC_DIR, file), "utf8");
      assert.ok(
        content.startsWith("// @ts-check\n"),
        `src/${file} must start with '// @ts-check'`,
      );
    }
  });

  it("forbids innerHTML, eval, new Function, and loose equality in src/", () => {
    const banned = [
      { re: /\binnerHTML\b/, label: "innerHTML" },
      { re: /\bouterHTML\b/, label: "outerHTML" },
      { re: /\binsertAdjacentHTML\b/, label: "insertAdjacentHTML" },
      { re: /\beval\s*\(/, label: "eval()" },
      { re: /\bnew\s+Function\s*\(/, label: "new Function()" },
      { re: /(?<![=!])==(?!=)/, label: "loose ==" },
      { re: /(?<!!)!=(?!=)/, label: "loose !=" },
    ];

    for (const file of srcFiles) {
      const raw = fs.readFileSync(path.join(SRC_DIR, file), "utf8");
      // Strip block & line comments to avoid matching prose
      const stripped = raw
        .replace(/\/\*[\s\S]*?\*\//g, "")
        .replace(/^\s*\/\/.*$/gm, "");
      for (const { re, label } of banned) {
        assert.ok(!re.test(stripped), `Forbidden ${label} found in src/${file}`);
      }
    }
  });

  it("passes node --check syntax validation on all src/*.js and serve.mjs", () => {
    for (const file of srcFiles) {
      execFileSync(process.execPath, ["--check", path.join(SRC_DIR, file)], {
        stdio: "pipe",
      });
    }
    execFileSync(process.execPath, ["--check", path.join(WEB_DIR, "serve.mjs")], {
      stdio: "pipe",
    });
  });
});

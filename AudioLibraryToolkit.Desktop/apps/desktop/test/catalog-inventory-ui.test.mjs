import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import test from "node:test";
import electron from "electron";
import { build } from "vite";

test("Find renderer gates inventory/session loading and ignores stale connection results", { timeout: 60000 }, async () => {
  const desktop = fileURLToPath(new URL("..", import.meta.url));
  await build({
    configFile: fileURLToPath(new URL("../vite.config.ts", import.meta.url)),
    root: fileURLToPath(new URL("../renderer", import.meta.url)),
    logLevel: "error",
    build: { outDir: fileURLToPath(new URL("../build/renderer", import.meta.url)) },
  });
  const env = { ...process.env };
  delete env.ELECTRON_RUN_AS_NODE;
  const child = spawn(electron, [fileURLToPath(new URL("./catalog-inventory-ui-smoke.mjs", import.meta.url))],
    { cwd: desktop, env, stdio: ["ignore", "pipe", "pipe"] });
  let output = "";
  child.stdout.on("data", (data) => { output += data; });
  child.stderr.on("data", (data) => { output += data; });
  const timer = setTimeout(() => child.kill(), 45000);
  try {
    const code = await new Promise((resolve, reject) => {
      child.on("error", reject);
      child.on("exit", resolve);
    });
    assert.equal(code, 0, output);
    assert.match(output, /Catalog inventory renderer checks passed/);
  } finally {
    clearTimeout(timer);
  }
});

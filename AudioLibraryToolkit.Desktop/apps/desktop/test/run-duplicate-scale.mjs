import { spawn } from "node:child_process";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import electron from "electron";

// Chromium still holds cache files when Electron emits exit. Clean the isolated profile from its parent.
const directory = await mkdtemp(join(tmpdir(), "duplicate-large-report-"));
try {
  const child = spawn(electron, [
    fileURLToPath(new URL("./duplicate-large-report-benchmark.mjs", import.meta.url)), ...process.argv.slice(2),
  ], { stdio: "inherit", env: { ...process.env, DUPLICATE_BENCHMARK_DIRECTORY: directory } });
  process.exitCode = await new Promise((resolve, reject) => {
    child.once("error", reject);
    child.once("exit", (code) => resolve(code ?? 1));
  });
} finally {
  await rm(directory, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
}

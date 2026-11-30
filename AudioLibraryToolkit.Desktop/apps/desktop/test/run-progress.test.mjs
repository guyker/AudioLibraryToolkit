import test from "node:test";
import assert from "node:assert/strict";
import { fileURLToPath } from "node:url";
import React from "react";
import { renderToStaticMarkup } from "react-dom/server";
import { createServer } from "vite";

test("a newly displayed conversion file shows only overall progress with track details", async () => {
  const server = await createServer({
    configFile: false,
    root: fileURLToPath(new URL("../renderer", import.meta.url)),
    server: { middlewareMode: true },
    optimizeDeps: { noDiscovery: true, include: [] },
    appType: "custom",
  });
  try {
    const { RunProgress } = await server.ssrLoadModule("/src/RunProgress.tsx");
    for (const fraction of [0, 0.5, 1]) {
      const progress = {
        phase: "conversion.execution", label: "Conversion", unit: "files", detail: `Track [===] ${fraction * 100}%`,
        state: "running", phaseId: 1, sequence: 1, elapsedMs: 34000, phaseElapsedMs: 33000,
        completed: 43, total: 191, etaMs: null, overallFraction: 0.22,
        item: { path: "flac\\Mahler\\track 音.flac", stage: "Encoding", index: 44, total: 150, fraction },
      };
      const html = renderToStaticMarkup(React.createElement(RunProgress, {
        progress, state: "running", message: "", operation: "Conversion",
        elapsedMs: 34000, structuredAvailable: true,
      }));
      assert.equal((html.match(/role="progressbar"/g) ?? []).length, 1);
      assert.match(html, /aria-label="Estimated overall progress"/);
      assert.match(html, /Encoding \| Track 44\/150/);
      assert.match(html, /track 音\.flac/);
      assert.doesNotMatch(html, /\[===\]/);
      assert.equal(html.includes(`${fraction * 100}%`), false);
      assert.doesNotMatch(html, /Track encoding progress|item-progress/);
    }
  } finally {
    await server.close();
  }
});

import test from "node:test";
import assert from "node:assert/strict";
import { progressPresentation } from "../renderer/src/progressPresentation.mjs";

const progress = {
  phase: "conversion.execution", label: "Converting", unit: "files installed", detail: "",
  state: "running", phaseId: 1, sequence: 1, elapsedMs: 34000, phaseElapsedMs: 33000,
  completed: 43, total: 191, etaMs: 117000, overallFraction: .29,
  item: { path: "flac\\Mahler\\06__Langsam-Ruhevoll_音.flac", stage: "Encoding",
    index: 44, total: 150, fraction: 0 },
};

test("shows overall progress and track context without exposing the per-file percentage", () => {
  const display = progressPresentation(progress, "running", "(99%)", "Conversion", 34000, true);
  assert.equal(display.percent, 29);
  assert.equal(display.summary, "Converting: 43/191 files installed");
  assert.equal(display.filename, "06__Langsam-Ruhevoll_音.flac");
  assert.ok(display.fullDetail.includes(progress.item.path));
  assert.equal(display.detail, "Encoding | Track 44/150");
  assert.equal("itemPercent" in display, false);
  assert.equal(display.elapsed, "34s");
  assert.equal(display.eta, "1m 57s");
});

test("unknown totals and verification do not invent an ETA", () => {
  const display = progressPresentation({ ...progress, total: null, etaMs: null,
    item: { path: "album/track.flac", stage: "Verifying audio" } },
  "running", "", "Conversion", 65000, true);
  assert.equal(display.eta, null);
  assert.equal(display.filename, "track.flac");
  assert.equal(display.elapsed, "1m 5s");
});

test("legacy messages never become percentages, and terminal errors preserve their full text", () => {
  const legacy = progressPresentation(null, "running", "Processing (50%)", "Scan", 1000, false);
  assert.equal(legacy.percent, null);
  assert.match(legacy.detail, /unavailable/);
  const failed = progressPresentation(progress, "failed", "Output failed\nOpen logs", "Conversion", 5000, true);
  assert.equal(failed.summary, "Output failed\nOpen logs");
  assert.notEqual(failed.percent, 100);
  assert.equal(progressPresentation(progress, "succeeded", "Preview complete", "Preview", 5000, true).percent, 100);
});

test("elapsed time and cancellation never simulate work or complete an unfinished run", () => {
  const first = progressPresentation(progress, "running", "", "Conversion", 1000, true);
  const later = progressPresentation(progress, "running", "", "Conversion", 120000, true);
  assert.equal(first.percent, later.percent);
  assert.equal(first.detail, later.detail);
  assert.notEqual(first.elapsed, later.elapsed);
  const cancelled = progressPresentation(progress, "cancelled", "Stopped; verified outputs may remain",
    "Conversion", 120000, true);
  assert.equal(cancelled.percent, 29);
  assert.equal(cancelled.summary, "Stopped; verified outputs may remain");
});

test("conversion detail does not leak the worker's text bar, even between item updates", () => {
  const message = "Track 44/150 [=====     ] 50% - flac\\Mahler\\track.flac";
  const current = progressPresentation({ ...progress, detail: message },
    "running", "", "Conversion", 1000, true);
  assert.equal(current.fullDetail.includes("50%"), false);
  assert.equal(current.filename, "06__Langsam-Ruhevoll_音.flac");
  const waiting = progressPresentation({ ...progress, detail: message, item: undefined },
    "running", "", "Conversion", 1000, true);
  assert.equal(waiting.detail, "Working");
});

test("conversion keeps companion-copy context without an encoding percentage", () => {
  const companion = progressPresentation({ ...progress, detail: "Copying companions - album\\cover.jpg",
    item: { path: "album\\cover.jpg", stage: "Copying companion" } },
  "running", "", "Conversion", 1000, true);
  assert.equal(companion.detail, "Copying companion");
  assert.equal(companion.filename, "cover.jpg");
  assert.equal(companion.fullDetail, "Copying companion | album\\cover.jpg");
});

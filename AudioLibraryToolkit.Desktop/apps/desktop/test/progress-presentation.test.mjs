import test from "node:test";
import assert from "node:assert/strict";
import { progressPresentation, trackProgressItem } from "../renderer/src/progressPresentation.mjs";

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
  assert.equal(display.itemPercent, null);
  assert.equal(display.elapsed, "34s");
  assert.equal(display.eta, "1m 57s");
});

test("shows a pending pause message without losing current progress details", () => {
  const display = progressPresentation(progress, "running", "Pausing after the current file…",
    "Conversion", 34000, true);
  assert.equal(display.summary, "Pausing after the current file…");
  assert.equal(display.percent, 29);
  assert.equal(display.detail, "Encoding | Track 44/150");
  assert.equal(display.filename, "06__Langsam-Ruhevoll_音.flac");
});

test("unknown totals and verification do not invent an ETA", () => {
  const display = progressPresentation({ ...progress, total: null, etaMs: null,
    item: { path: "album/track.flac", stage: "Verifying audio" } },
  "running", "", "Conversion", 65000, true);
  assert.equal(display.eta, null);
  assert.equal(display.filename, "track.flac");
  assert.equal(display.elapsed, "1m 5s");
});

test("catalog resume stays indeterminate while loading saved records, then shows scan progress", () => {
  const preparation = { ...progress, phase: "scan.preparation", label: "Scan cache preparation",
    detail: "Reading previous catalog", unit: "records", completed: 0, total: null, overallFraction: 0,
    etaMs: null, item: undefined };
  const present = (snapshot, message = "") =>
    progressPresentation(snapshot, "running", message, "Resume: Catalog library", 113000, true);
  assert.equal(present(null, "Loading saved progress").percent, null);
  const loading = present(preparation);
  assert.equal(loading.percent, null);
  assert.equal(loading.summary, "Preparing catalog scan…");
  assert.match(loading.detail, /Loading saved records/);
  assert.equal(loading.elapsed, "1m 53s");
  const pausing = present(preparation, "Pause queued until scan preparation finishes…");
  assert.match(pausing.summary, /^Pause queued/);
  assert.equal(pausing.percent, null);
  const scanning = present({ ...preparation, phase: "scan.discovery", label: "Scan discovery",
    completed: 500, unit: "entries", overallFraction: 0.1 });
  assert.equal(scanning.percent, 10);
  assert.equal(scanning.summary, "Scan discovery: 500 entries");
});

test("unknown-total stages show a labelled layout estimate and approximate ETA", () => {
  const display = progressPresentation({ ...progress, phase: "scan.discovery", label: "Scan discovery",
    unit: "entries", total: null, completed: 52000, estimatedFraction: .4, etaMs: 90000, item: undefined },
  "running", "", "Scan", 60000, true);
  assert.equal(display.summary, "Scan discovery: 52000 entries (~40% estimated)");
  assert.equal(display.eta, "~1m 30s");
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

test("repair shows a file sub-bar only after the same measured file stays active for five seconds", () => {
  const snapshot = (phaseElapsedMs, item, phase = "repair.inspection") => ({
    phase, label: "Repair inspection", unit: "files", detail: "Inspecting files with up to 4 workers",
    state: "running", phaseId: 7, sequence: 1, elapsedMs: phaseElapsedMs, phaseElapsedMs,
    completed: 3, total: 10, etaMs: null, overallFraction: 0.3, item,
  });
  const decoding = { path: "Album\\long.flac", stage: "Strict decode", fraction: 0.374 };
  const present = (progress, clock) => progressPresentation(progress, "running", "", "Repair", 0, true, clock);

  let clock = trackProgressItem(null, snapshot(1000, { path: decoding.path, stage: "Inspecting (latest active file)" }));
  clock = trackProgressItem(clock, snapshot(4000, decoding));
  assert.equal(present(snapshot(4000, decoding), clock).itemPercent, null);
  clock = trackProgressItem(clock, snapshot(6000, decoding));
  const long = present(snapshot(6000, decoding), clock);
  assert.equal(long.itemPercent, 37);
  assert.match(long.fullDetail, /37% of file/);

  const other = { ...decoding, path: "Album\\other.flac" };
  clock = trackProgressItem(clock, snapshot(7000, other));
  assert.equal(present(snapshot(7000, other), clock).itemPercent, null);
  assert.equal(present(snapshot(7000, { path: other.path, stage: "Staging" }), { key: clock.key, since: 0 }).itemPercent, null);
  const scan = snapshot(9000, other, "scan.analysis");
  assert.equal(present(scan, { key: `${scan.phaseId}\u0000${other.path}`, since: 0 }).itemPercent, null);
});

test("conversion shows an encoding sub-bar only for a long measured file", () => {
  const at = (phaseElapsedMs, item) => ({ ...progress, phaseElapsedMs, item });
  const encoding = { ...progress.item, fraction: 0.42 };
  let clock = trackProgressItem(null, at(1000, encoding));
  assert.equal(progressPresentation(at(5999, encoding), "running", "", "Conversion", 0, true, clock).itemPercent, null);
  const long = progressPresentation(at(6000, encoding), "running", "", "Conversion", 0, true, clock);
  assert.equal(long.itemPercent, 42);
  assert.equal(long.detail, "Encoding | Track 44/150");
  const verifying = { path: encoding.path, stage: "Verifying audio", index: 44, total: 150 };
  clock = trackProgressItem(clock, at(7000, verifying));
  assert.equal(progressPresentation(at(7000, verifying), "running", "", "Conversion", 0, true, clock).itemPercent, null);
  const next = { ...encoding, path: "flac\\Mahler\\07.flac", index: 45 };
  clock = trackProgressItem(clock, at(8000, next));
  assert.equal(progressPresentation(at(8000, next), "running", "", "Conversion", 0, true, clock).itemPercent, null);
});

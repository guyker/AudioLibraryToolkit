import assert from "node:assert/strict";
import test from "node:test";
import { diagnosticRepairGroups, quickRepairPlan, relativeRepairPath, repairRecommendation } from "../renderer/src/quickRepair.mjs";

test("failure handoff resolves only FLAC/MP3 source files inside the original root", () => {
  const roots = ["C:\\Music", "C:\\Other"];
  const diagnostics = [
    { path: "\\\\?\\C:\\Music\\Album\\a.flac", code: "conversion-file-failed", message: "Conversion failed (AUDIO)" },
    { path: "C:\\Music\\Album\\a.flac", message: "Repeated diagnostic" },
    { path: "C:\\Music-other\\b.flac" }, { path: "C:\\Music\\..\\outside.flac" },
    { path: "C:\\Other\\c.wav" }, { message: "Output directory failure" },
  ];
  const groups = diagnosticRepairGroups(roots, diagnostics);
  assert.equal(groups.length, 1);
  assert.equal(groups[0].items.length, 1);
  assert.equal(groups[0].items[0].relativePath, "Album/a.flac");
  assert.equal(relativeRepairPath("C:\\Music", "C:\\Music2\\a.flac"), null);
  assert.equal(relativeRepairPath("\\\\server\\music", "\\\\?\\UNC\\SERVER\\music\\a.flac"), "a.flac");
  assert.equal(relativeRepairPath("", "/a.flac"), null);
});

test("track and album handoff preserve exact scope and reject unsafe or unsupported targets", () => {
  const item = { relativePath: "Album/a.flac", code: "flac.duplicate-comments", message: "Duplicate comments" };
  const track = quickRepairPlan("C:\\Music", [item]);
  assert.deepEqual(track.paths, ["Album/a.flac"]);
  assert.deepEqual(track.availablePaths, track.paths);
  assert.deepEqual(quickRepairPlan("C:\\Music", [item], true).paths, ["Album"]);
  for (const relativePath of ["../bad.flac", "/bad.flac", "Album\\a.flac", "a.wav"])
    assert.throws(() => quickRepairPlan("C:\\Music", [{ relativePath }]), /requires/);
  assert.throws(() => quickRepairPlan("C:\\Music", [{ relativePath: "a.flac" }], true), /individual tracks/);
  assert.throws(() => quickRepairPlan("C:\\Music", []), /No failed files/);
});

test("recommendations are advisory and never infer an integrity fix from an error", () => {
  assert.equal(repairRecommendation([{ code: "flac.duplicate-comments" }]).metadata, "fix");
  const corrupt = repairRecommendation([{ message: "CRC mismatch; corrupt frame" }]);
  assert.equal(corrupt.integrity, "detect");
  assert.equal(corrupt.decode, "detect");
  assert.equal(corrupt.metadata, "detect");
  const inaccessible = repairRecommendation([{ code: "access-denied" }]);
  assert.equal(inaccessible.metadata, "detect");
  assert.match(inaccessible.explanation, /non-repair solution/);
});

import assert from "node:assert/strict";
import test from "node:test";
import { describeCatalogRescanSummaries } from "../renderer/src/catalogRescanSummary.mjs";

test("describes quick and deep rescan counts per collection", () => {
  const text = describeCatalogRescanSummaries([
    { libraryId: "a", mode: "quick", reusedTracks: 5, readTracks: 1, removedFiles: 1 },
    { libraryId: "b", mode: "deep", reusedTracks: 0, readTracks: 2, removedFiles: 0 },
  ], (id) => (id === "a" ? "Music" : undefined));
  assert.equal(text,
    "Quick rescan of Music: 5 unchanged files reused, 1 file read, 1 missing file marked removed.\n" +
    "Deep rescan of b: 0 unchanged files reused, 2 files read, 0 missing files marked removed.");
});

test("returns no text without summaries", () => {
  assert.equal(describeCatalogRescanSummaries(undefined), "");
  assert.equal(describeCatalogRescanSummaries([]), "");
});

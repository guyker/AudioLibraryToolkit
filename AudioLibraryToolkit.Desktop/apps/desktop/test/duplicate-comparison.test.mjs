import { test } from "node:test";
import assert from "node:assert/strict";
import {
  companionRows, missingCommonTags, nestedTrackRows, pairDifferenceDetails, pairedTrackRows, summarizeAlbum,
  trackComparisonRows,
} from "../renderer/src/duplicateComparison.mjs";
import { comparisonReport } from "./fixtures/duplicate-comparison.mjs";

test("track rows use explicit pairings with reordered filenames and preserve unmatched tracks", () => {
  const group = comparisonReport().groups[0];
  const [left, right] = group.albumDetails;
  right.tracks.reverse();
  left.tracks.push({ ...structuredClone(left.tracks[0]), path: "left-only", name: "bonus.flac" });
  const rows = pairedTrackRows(left, right, group.pairs[0]);
  assert.equal(rows[0].right.name, "01 - So What.flac");
  assert.equal(rows[2].left.path, "left-only");
  assert.equal(rows[2].right, null);
  assert.equal(rows[2].method, "Unpaired");
});

test("tag, technical and artwork differences retain scopes, blanks and unknown evidence", () => {
  const [left, right] = comparisonReport().groups[0].albumDetails.map((album) => album.tracks[0]);
  right.current.tags.push({ scope: "audio", key: "COMMENT", value: "" });
  right.current.audio["bit depth"] = "unknown";
  const rows = trackComparisonRows(left, right);
  assert.equal(rows.find((row) => row.label === "format.date").status, "different");
  assert.equal(rows.find((row) => row.label === "audio.comment").right, "COMMENT: (empty)");
  assert.equal(rows.find((row) => row.label === "audio.comment").status, "missing");
  assert.equal(rows.find((row) => row.label === "bit depth").status, "unknown");
  assert.equal(rows.find((row) => row.label === "Integrity").status, "unknown");
  assert.equal(rows.find((row) => row.label === "Picture 1 dimensions").status, "different");
  assert.equal(rows.find((row) => row.label === "format.title").status, "equal");
});

test("unknown artwork resolution is not presented as an equal image descriptor", () => {
  const [left, right] = comparisonReport().groups[0].albumDetails.map((album) => album.tracks[0]);
  delete left.scan.pictures[0].width;
  delete right.scan.pictures[0].width;
  const rows = trackComparisonRows(left, right);
  assert.equal(rows.find((row) => row.label === "Picture 1 dimensions").status, "unknown");
});

test("empty or absent common tags are distinct from unavailable current metadata", () => {
  const track = comparisonReport().groups[0].albumDetails[0].tracks[0];
  track.current.tags.find((tag) => tag.key === "TITLE").value = "";
  assert.deepEqual(missingCommonTags(track), ["Title"]);
  track.current = null;
  assert.deepEqual(missingCommonTags(track), []);
  const rows = trackComparisonRows(track, null);
  assert.equal(rows.some((row) => row.section === "Current tags"), false);
});

test("companions include unmatched names and folders without pretending same-name files are equal", () => {
  const [left, right] = comparisonReport().groups[0].albumDetails;
  const rows = companionRows(left, right);
  assert.equal(rows.some((row) => row.name.endsWith(".flac")), false);
  assert.equal(rows.find((row) => row.name === "Booklet.pdf").left, null);
  assert.equal(rows.find((row) => row.name === "Bonus disc").right.kind, "directory");
  assert.notEqual(rows.find((row) => row.name === "cover.jpg").left.sizeBytes,
    rows.find((row) => row.name === "cover.jpg").right.sizeBytes);
});

test("pair differences list unmatched tracks and metadata, audio, nested and companion differences separately", () => {
  const group = comparisonReport().groups[0];
  const [left, right] = group.albumDetails;
  const pair = group.pairs[0];
  right.tracks[0].current.tags.find((tag) => tag.key === "TITLE").value = "Changed title";
  left.tracks[0].current.tags.push({ scope: "format", key: "UNIQUE", value: "Only on album 1" });
  right.tracks[0].current.audio["bit depth"] = "unknown";
  right.tracks[0].scan = null;
  left.tracks.push({ ...structuredClone(left.tracks[0]), path: "left-only", name: "bonus.flac" });
  left.nestedTracks = [{ ...structuredClone(left.tracks[0]), path: "left\\CD2\\bonus.flac", name: "CD2\\bonus.flac" }];
  right.nestedTracks = [{ ...structuredClone(right.tracks[0]), path: "right\\CD2\\bonus.flac", name: "CD2\\bonus.flac" }];
  right.nestedTracks[0].current.audio["sample rate"] = "48000 Hz";
  right.nestedTracks.push({
    ...structuredClone(right.nestedTracks[0]), path: "right\\CD3\\bonus.flac", name: "CD3\\bonus.flac",
  });

  const differences = pairDifferenceDetails(left, right, pair);
  assert.equal(differences.available, true);
  assert.ok(differences.trackDifferences.some((item) => item.label === "Current tags: format.title" &&
    item.left.includes("So What") && item.right.includes("Changed title")));
  assert.ok(differences.trackDifferences.some((item) => item.label === "Current tags: format.unique" &&
    item.left.includes("Only on album 1") && item.right === null));
  assert.ok(differences.unknownTrackFacts.some((item) => item.label === "Audio & file: bit depth"));
  assert.ok(differences.unknownTrackFacts.some((item) => item.label === "Scan evidence: FLAC MD5 (stored)"));
  assert.deepEqual(differences.unmatchedTracks, [{ album: "Album 1", name: "bonus.flac" }]);
  assert.ok(differences.nestedDifferences.some((item) => item.label === "Audio & file: sample rate"));
  assert.ok(differences.unmatchedNestedTracks.some((item) => item.name === "CD3\\bonus.flac"));
  assert.ok(differences.companionDifferences.some((item) => item.name === "Booklet.pdf"));
  assert.ok(differences.unknownCompanions.some((item) => item.name === "cover.jpg"));
});

test("album summaries expose stale/missing tracks and incomplete durations without zero-filled claims", () => {
  const album = comparisonReport().groups[0].albumDetails[0];
  album.tracks[0].status = "changed";
  album.tracks[0].current.durationSeconds = null;
  album.tracks[1].status = "missing";
  album.tracks[1].current = null;
  const summary = summarizeAlbum(album);
  assert.equal(summary.changed, 1);
  assert.equal(summary.missing, 1);
  assert.equal(summary.durationSeconds, null);
  assert.equal(summary.readable, 1);
});

test("nested artwork compares hashes, not sizes or names; nested tracks keep full relative paths", () => {
  const [left, right] = comparisonReport().groups[0].albumDetails;
  for (const [index, album] of [left, right].entries()) {
    album.recursive = true;
    album.nestedTracks = [{ ...structuredClone(album.tracks[0]),
      path: `${album.albumPath}\\CD2\\bonus.flac`, name: "CD2\\bonus.flac", scan: null }];
    album.entries.push(
      { name: "CD2\\bonus.flac", kind: "file", sizeBytes: 123, modifiedUtc: null },
      { name: "Art\\back.jpg", kind: "file", sizeBytes: 100, modifiedUtc: null, sha256: String(index).repeat(64) },
      { name: "Art\\same.jpg", kind: "file", sizeBytes: 100, modifiedUtc: null, sha256: "a".repeat(64) });
  }
  right.nestedTracks.push({ ...right.nestedTracks[0], path: "right-extra", name: "CD3\\bonus.flac" });
  const tracks = nestedTrackRows(left, right);
  assert.equal(tracks[0].left.name, "CD2\\bonus.flac");
  assert.match(tracks[0].method, /not a duplicate-matcher/);
  assert.equal(tracks[1].left, null);
  const companions = companionRows(left, right);
  assert.equal(companions.some((row) => row.name === "CD2\\bonus.flac"), false);
  assert.equal(companions.find((row) => row.name === "Art\\back.jpg").status, "different");
  assert.equal(companions.find((row) => row.name === "Art\\same.jpg").status, "equal");
  assert.equal(companions.find((row) => row.name === "cover.jpg").status, "unknown");
});

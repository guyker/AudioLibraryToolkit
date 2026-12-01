import { strict as assert } from "node:assert";
import { test } from "node:test";
import { autoSelectDuplicateAlbums, createDuplicateAutoSelector } from "../renderer/src/duplicateAutoSelect.mjs";
import { defaultDuplicateSelectionProfiles } from "../desktop/duplicate-selection-profiles.mjs";

const paths = ["C:\\Music\\Album FLAC", "C:\\Music\\Album MP3"];

function track(albumPath, name, codec, bitrate) {
  const isFlac = codec === "flac";
  return {
    path: `${albumPath}\\${name}`,
    name,
    status: "readable",
    current: {
      sizeBytes: isFlac ? 20000000 : 4000000,
      durationSeconds: 180,
      container: codec,
      audioStreamCount: 1,
      audio: { codec, "bitrate (reported)": bitrate, channels: "2", "sample rate": "44100 Hz" },
      tags: [
        { scope: "format", key: "ALBUM", value: "Sample Album" },
        { scope: "format", key: "ARTIST", value: "Sample Artist" },
        { scope: "format", key: "ALBUMARTIST", value: "Sample Artist" },
        { scope: "format", key: "TITLE", value: name.replace(/^\d+ - |\.flac$/gi, "") },
        { scope: "format", key: "TRACKNUMBER", value: name.startsWith("01") ? "1" : "2" },
        { scope: "format", key: "DATE", value: "2001" },
        { scope: "format", key: "DISCNUMBER", value: "1" },
      ],
    },
    scan: {
      file: { sizeBytes: isFlac ? 20000000 : 4000000, format: codec.toUpperCase() },
      technical: { ...(isFlac ? { flacMd5: "a".repeat(32) } : {}), tagVendor: "fixture" },
      rawTags: [],
      pictures: [],
      integrity: {
        status: isFlac ? "passed" : "not_run",
        decodeErrors: 0,
        ...(isFlac ? { flacMd5Matches: true } : {}),
      },
      findings: [],
      support: { tags: "supported", nativeInventory: "supported" },
    },
  };
}

function makeReport({ confidence = "strong", leftCodec = "flac", rightCodec = "mp3",
  leftBitrate = "800000 bit/s", rightBitrate = "128000 bit/s", leftDate = "2001",
  rightDate = "2001", extraRightEntries = [] } = {}) {
  const makeAlbum = (albumPath, codec, bitrate, date, entries) => {
    const tracks = ["01 - One.flac", "02 - Two.flac"].map((name) => {
      const item = track(albumPath, name, codec, bitrate);
      item.current.tags.find((tag) => tag.key === "DATE").value = date;
      return item;
    });
    return {
      albumPath,
      currentTrackCount: 2,
      entries: [
        ...tracks.map((item) => ({
          name: item.name, kind: "file", sizeBytes: item.current.sizeBytes, modifiedUtc: null,
        })),
        ...entries,
      ],
      tracks,
    };
  };
  const left = makeAlbum(paths[0], leftCodec, leftBitrate, leftDate, []);
  const right = makeAlbum(paths[1], rightCodec, rightBitrate, rightDate, extraRightEntries);
  return {
    groups: [{
      albums: paths,
      albumDetails: [left, right],
      pairs: [{
        album1: paths[0],
        album2: paths[1],
        confidence,
        evidence: ["fixture"],
        trackPairs: left.tracks.map((item, index) => ({
          track1: item.path, track2: right.tracks[index].path, method: "track-number",
        })),
        unmatchedTracks: [],
      }],
    }],
  };
}

function profile(id = "quality-first", overrides = {}) {
  return {
    ...defaultDuplicateSelectionProfiles().profiles[0],
    id,
    ...overrides,
  };
}

test("quality-first profile preselects the lower-quality copy and keeps one album", () => {
  const result = autoSelectDuplicateAlbums(makeReport(), profile());
  assert.deepEqual(result.selectedAlbums, [paths[1]]);
  assert.equal(result.groups[0].decisions[paths[0]].action, "keep");
  assert.equal(result.groups[0].decisions[paths[1]].action, "remove");
  assert.ok(result.groups[0].decisions[paths[1]].reasons[0].includes("point lead"));
});

test("MP3 preference can reverse the format recommendation", () => {
  const result = autoSelectDuplicateAlbums(
    makeReport(),
    profile("space-saver", { formatPreference: "mp3" }),
  );
  assert.deepEqual(result.selectedAlbums, [paths[0]]);
  assert.equal(result.groups[0].decisions[paths[1]].action, "keep");
});

test("ties, weak matches, and different release dates remain for review", () => {
  const tied = makeReport({ leftCodec: "flac", rightCodec: "flac" });
  assert.deepEqual(autoSelectDuplicateAlbums(tied, profile()).selectedAlbums, []);
  const weak = makeReport({ confidence: "partial" });
  assert.deepEqual(autoSelectDuplicateAlbums(weak, profile()).selectedAlbums, []);
  const differentDate = makeReport({ rightDate: "2011" });
  assert.deepEqual(autoSelectDuplicateAlbums(differentDate, profile()).selectedAlbums, []);
});

test("unique companion files and protected roots prevent unsafe candidate selection", () => {
  const uniqueCompanion = makeReport({
    extraRightEntries: [{ name: "Booklet.pdf", kind: "file", sizeBytes: 1200, modifiedUtc: null, sha256: "a".repeat(64) }],
  });
  assert.deepEqual(autoSelectDuplicateAlbums(uniqueCompanion, profile()).selectedAlbums, []);
  const protectedCopy = autoSelectDuplicateAlbums(
    makeReport(),
    profile("protected", { protectedRoots: ["C:\\Music\\Album FLAC"] }),
  );
  assert.deepEqual(protectedCopy.selectedAlbums, [paths[1]]);
  assert.equal(protectedCopy.groups[0].decisions[paths[0]].action, "keep");
});

test("profile artwork preference is explained and can tip a clear score margin", () => {
  const report = makeReport({
    rightCodec: "flac",
    extraRightEntries: [{
      name: "cover.jpg", kind: "file", sizeBytes: 500, modifiedUtc: null, sha256: "b".repeat(64),
    }],
  });
  const result = autoSelectDuplicateAlbums(
    report,
    profile("best-tagged", { preferExternalArtwork: true }),
  );
  assert.deepEqual(result.selectedAlbums, [paths[0]]);
  assert.ok(result.groups[0].decisions[paths[1]].reasons.some((reason) => reason.includes("External cover")));
});

test("different audio profiles, edited durations, and linked companions stay for review", () => {
  const differentSampleRate = makeReport();
  differentSampleRate.groups[0].albumDetails[1].tracks[0].current.audio["sample rate"] = "48000 Hz";
  assert.deepEqual(autoSelectDuplicateAlbums(differentSampleRate, profile()).selectedAlbums, []);

  const editedTrack = makeReport();
  editedTrack.groups[0].albumDetails[1].tracks[0].current.durationSeconds = 220;
  assert.deepEqual(autoSelectDuplicateAlbums(editedTrack, profile()).selectedAlbums, []);

  const linkedCompanion = makeReport({
    extraRightEntries: [{ name: "shared.cue", kind: "link", sizeBytes: 1200, modifiedUtc: null }],
  });
  assert.deepEqual(autoSelectDuplicateAlbums(linkedCompanion, profile()).selectedAlbums, []);
});

test("a report's reusable selector matches fresh selection for every profile, in any order", async () => {
  const report = makeReport({
    rightCodec: "flac",
    extraRightEntries: [{ name: "cover.jpg", kind: "file", sizeBytes: 500, modifiedUtc: null, sha256: "b".repeat(64) }],
  });
  const profiles = [
    ...defaultDuplicateSelectionProfiles().profiles,
    profile("artwork", { preferExternalArtwork: true }),
    profile("protected", { protectedRoots: [paths[0]] }),
  ];
  const select = createDuplicateAutoSelector(report);
  for (const item of [...profiles, ...profiles.toReversed()]) {
    assert.deepEqual(await select(item), autoSelectDuplicateAlbums(report, item), item.id);
  }
});

test("one-off selection is not affected by an earlier result for an edited report", () => {
  const report = makeReport();
  assert.deepEqual(autoSelectDuplicateAlbums(report, profile()).selectedAlbums, [paths[1]]);
  report.groups[0].albumDetails[1].tracks[0].current.audio["sample rate"] = "48000 Hz";
  assert.deepEqual(autoSelectDuplicateAlbums(report, profile()).selectedAlbums, []);
});

test("interleaved asynchronous selectors keep report/profile caches isolated", async (t) => {
  let time = 0;
  t.mock.method(performance, "now", () => time += 9);
  const first = makeReport();
  first.groups.push(structuredClone(first.groups[0]));
  const second = makeReport({ rightDate: "2011" });
  second.groups.push(structuredClone(second.groups[0]));
  const select = createDuplicateAutoSelector(first);
  const profiles = [profile(), profile("mp3", { formatPreference: "mp3" })];
  const results = await Promise.all([
    select(profiles[0]), createDuplicateAutoSelector(second)(profiles[0]), select(profiles[1]),
  ]);
  assert.deepEqual(results, [
    autoSelectDuplicateAlbums(first, profiles[0]), autoSelectDuplicateAlbums(second, profiles[0]),
    autoSelectDuplicateAlbums(first, profiles[1]),
  ]);
});

test("reported clipping and sample-count findings are reflected in quality evidence", () => {
  const clipped = makeReport();
  clipped.groups[0].albumDetails[1].tracks[0].scan.findings.push({ code: "CLIPPED_SAMPLES" });
  const clippedDecision = autoSelectDuplicateAlbums(clipped, profile()).groups[0].decisions[paths[1]];
  assert.ok(clippedDecision.reasons.some((reason) => reason.includes("clipping finding")));

  const integrityIssue = makeReport();
  integrityIssue.groups[0].albumDetails[0].tracks[0].scan.findings.push({ code: "SAMPLE_COUNT_MISMATCH" });
  const integrityDecision = autoSelectDuplicateAlbums(integrityIssue, profile()).groups[0].decisions[paths[0]];
  assert.ok(integrityDecision.reasons.some((reason) => reason.includes("Sample-count integrity finding")));
});

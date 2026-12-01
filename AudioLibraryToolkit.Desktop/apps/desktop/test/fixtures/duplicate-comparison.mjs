// Generated, non-user media examples for comparison behavior and visual checks.
export function comparisonReport() {
  const root = "C:\\generated-fixture\\library";
  const paths = [`${root}\\Kind of Blue (Legacy)`, `${root}\\Kind of Blue (Anniversary)`];
  const album = (albumPath, edition) => ({
    albumPath,
    currentTrackCount: 2,
    entries: [
      { name: "01 - So What.flac", kind: "file", sizeBytes: 24000000 + edition * 1000000, modifiedUtc: "2026-01-02T03:04:05Z" },
      { name: "02 - Freddie Freeloader.flac", kind: "file", sizeBytes: 27000000, modifiedUtc: "2026-01-02T03:04:05Z" },
      { name: "cover.jpg", kind: "file", sizeBytes: edition ? 2100000 : 120000, modifiedUtc: "2026-01-02T03:04:05Z" },
      ...(edition ? [{ name: "Booklet.pdf", kind: "file", sizeBytes: 6500000, modifiedUtc: null }] : []),
      { name: "Bonus disc", kind: "directory", sizeBytes: null, modifiedUtc: null },
    ],
    tracks: ["01 - So What.flac", "02 - Freddie Freeloader.flac"].map((name, index) => ({
      path: `${albumPath}\\${name}`, name, status: "readable",
      current: {
        sizeBytes: (index ? 27000000 : 24000000) + edition * 1000000,
        durationSeconds: index ? 586.13 : 562.52,
        container: "flac", audioStreamCount: 1,
        audio: {
          codec: "flac", "sample rate": edition ? "96000 Hz" : "44100 Hz",
          "bit depth": edition ? "24-bit" : "16-bit", channels: "2", "channel layout": "stereo",
          "bitrate (reported)": edition ? "2800000 bit/s" : "780000 bit/s",
        },
        tags: [
          { scope: "format", key: "TITLE", value: index ? "Freddie Freeloader" : "So What" },
          { scope: "format", key: "ARTIST", value: "Miles Davis" },
          { scope: "format", key: "ALBUM", value: "Kind of Blue" },
          { scope: "format", key: "TRACKNUMBER", value: String(index + 1) },
          { scope: "format", key: "DATE", value: edition ? "2009" : "1959" },
          ...(edition ? [{ scope: "format", key: "EDITION", value: "50th Anniversary" },
            { scope: "format", key: "COMMENT", value: "Stereo remaster\nBooklet included" }] : []),
        ],
      },
      scan: {
        file: { sizeBytes: 24000000, format: "FLAC", modifiedUtc: "2026-01-02T03:04:05Z" },
        technical: { flacMd5: (edition ? "b" : "a").repeat(32), tagVendor: "reference libFLAC 1.4.3" },
        rawTags: [
          { scope: "vorbis", key: "ALBUM", value: "Kind of Blue", ordinal: 0 },
          { scope: "vorbis", key: "DATE", value: edition ? "2009" : "1959", ordinal: 0 },
        ],
        pictures: [{
          type: 3, mime: "image/jpeg", width: edition ? 1500 : 300, height: edition ? 1500 : 300,
          sizeBytes: edition ? 2100000 : 120000, description: "Front cover",
        }],
        integrity: { status: "not_run", decodeErrors: 0 },
        findings: [],
        support: { tags: "supported", nativeInventory: "supported" },
      },
    })),
  });
  const details = paths.map(album);
  return {
    schemaVersion: 1, status: "completed", statistics: { pairsReported: 1 }, aliases: [],
    groups: [{
      albums: paths,
      albumDetails: details,
      pairs: [{
        album1: paths[0], album2: paths[1], confidence: "strong",
        evidence: ["Same normalized album name", "Artists match", "2/2 tracks matched"],
        trackPairs: details[0].tracks.map((track, index) => ({
          track1: track.path, track2: details[1].tracks[index].path, method: "disc-track",
        })),
        unmatchedTracks: [],
      }],
    }],
  };
}

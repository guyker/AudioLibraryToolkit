// Generated, non-user duplicate report sized like a real recursive Find result: about 11 tracks per album,
// 2-4 albums per group, ~25 native tags per track and one embedded picture. Used for scale checks only.
const rawTagKeys = ["ALBUM", "ALBUMARTIST", "ARTIST", "COPYRIGHT", "ENCODER", "DATE", "COMMENT", "GENRE",
  "ISRC", "TITLE", "TRACKNUMBER", "LABEL", "ALBUMSORT", "ARTISTSORT", "COMPOSER", "DISCNUMBER", "DISCTOTAL",
  "TRACKTOTAL", "MEDIA", "RELEASECOUNTRY", "BARCODE", "CATALOGNUMBER", "MUSICBRAINZ_ALBUMID",
  "MUSICBRAINZ_TRACKID", "REPLAYGAIN_TRACK_GAIN"];

function shape(groupIndex) {
  if (groupIndex % 23 === 18) return 4;
  return groupIndex % 7 === 3 || groupIndex % 7 === 5 ? 3 : 2;
}

function album(root, groupIndex, albumIndex) {
  // Every third group mixes formats or masters and needs review; the rest differ only in artwork and tags.
  const mixed = groupIndex % 3 === 0;
  const lossy = mixed && (groupIndex + albumIndex) % 3 === 2;
  const hiRes = mixed && albumIndex === 1 && groupIndex % 4 === 0;
  const extension = lossy ? "mp3" : "flac";
  const albumPath = `${root}\\Artist ${groupIndex % 97}\\Generated Album ${groupIndex} (Edition ${albumIndex + 1})`;
  const names = Array.from({ length: 11 }, (_, i) =>
    `${String(i + 1).padStart(2, "0")} - Generated Track ${i + 1}.${extension}`);
  const tracks = names.map((name, i) => {
    const title = `Generated Track ${i + 1}`;
    const tags = [["TITLE", title], ["ARTIST", `Artist ${groupIndex % 97}`],
      ["ALBUM", `Generated Album ${groupIndex}`], ["ALBUMARTIST", `Artist ${groupIndex % 97}`],
      ["TRACKNUMBER", String(i + 1)], ["TRACKTOTAL", "11"], ["DATE", String(1960 + (groupIndex % 60))],
      ["GENRE", "Jazz"], ["LABEL", "Generated Records"], ["COPYRIGHT", "Generated"],
      ["ENCODER", lossy ? "LAME3.100" : "reference libFLAC 1.4.3"],
      ...(albumIndex === 0 ? [] : [["COMMENT", "Generated comparison edition"]])];
    return {
      path: `${albumPath}\\${name}`, name, status: "readable",
      current: {
        sizeBytes: (lossy ? 9_000_000 : 28_000_000) + i * 10_000, durationSeconds: 240 + i * 7.25,
        container: extension, audioStreamCount: 1,
        audio: lossy
          ? { codec: "mp3", "sample rate": "44100 Hz", channels: "2", "channel layout": "stereo",
            "bitrate (reported)": "320000 bit/s" }
          : { codec: "flac", "sample rate": hiRes ? "96000 Hz" : "44100 Hz", "bit depth": hiRes ? "24-bit" : "16-bit",
            channels: "2", "channel layout": "stereo", "bitrate (reported)": hiRes ? "2800000 bit/s" : "900000 bit/s" },
        tags: tags.map(([key, value]) => ({ scope: "format", key, value })),
      },
      scan: {
        schemaVersion: 1, metadataInventoryVersion: 1,
        file: { relativePath: name, sizeBytes: 28_000_000, modifiedUtc: "2026-01-02T03:04:05.0000000Z", format: extension },
        technical: { durationSeconds: 240 + i * 7.25, bitRateKbps: lossy ? 320 : 900, sampleRateHz: 44100, channels: 2,
          ...(lossy ? {} : { flacMd5: `${groupIndex}${albumIndex}${i}`.padEnd(32, "a"), tagVendor: "reference libFLAC 1.4.3" }) },
        tags: { album: [`Generated Album ${groupIndex}`], artists: [`Artist ${groupIndex % 97}`], title: [title],
          trackNumber: [String(i + 1)], releaseDate: [String(1960 + (groupIndex % 60))] },
        rawTags: rawTagKeys.map((key, ordinal) => ({
          scope: lossy ? "id3v2" : "vorbis", key, value: `${key.toLowerCase()} value ${groupIndex}-${i}`,
          ordinal: 0, ...(lossy ? { frame: `T${String(ordinal).padStart(3, "0")}` } : {}),
        })),
        pictures: [{ type: 3, mime: "image/jpeg", description: "", sizeBytes: albumIndex ? 450_000 : 95_000,
          width: albumIndex ? 1400 : 500, height: albumIndex ? 1400 : 500 }],
        chapters: [],
        integrity: !mixed && albumIndex === 0 ? { status: "passed", decodeErrors: 0, flacMd5Matches: true }
          : { status: "not_run", decodeErrors: 0 },
        findings: i % 5 === 0 ? [{ code: "TAG_TEXT_TRAILING_WHITESPACE", severity: "warning", confidence: "high",
          evidence: "A generated tag value contains trailing whitespace in this fixture." }] : [],
        support: { tags: "supported", nativeInventory: "partial", decode: "partial", chapters: "supported" },
        audioAnalysis: { status: "not_run", tier: "catalog", measurements: {} },
      },
    };
  });
  const coverEdition = mixed ? albumIndex : 0;
  const entries = [...names.map((name, i) => ({ name, kind: "file", sizeBytes: tracks[i].current.sizeBytes,
    modifiedUtc: "2026-01-02T03:04:05Z" })),
  { name: "cover.jpg", kind: "file", sizeBytes: coverEdition ? 2_100_000 : 120_000, modifiedUtc: "2026-01-02T03:04:05Z",
    sha256: `${groupIndex}${coverEdition}`.padEnd(64, "c") },
  { name: "album.log", kind: "file", sizeBytes: 4_096, modifiedUtc: "2026-01-02T03:04:05Z",
    sha256: `${groupIndex}`.padEnd(64, "d") }];
  return { albumPath, currentTrackCount: tracks.length, recursive: true, entries, tracks, nestedTracks: [] };
}

export function largeDuplicateReport(groupCount, root = "C:\\generated-fixture\\large-library") {
  const groups = Array.from({ length: groupCount }, (_, groupIndex) => {
    const albumDetails = Array.from({ length: shape(groupIndex) }, (_, albumIndex) => album(root, groupIndex, albumIndex));
    const albums = albumDetails.map((details) => details.albumPath);
    const pairs = [];
    for (let a = 0; a < albums.length; a++) {
      for (let b = a + 1; b < albums.length; b++) {
        pairs.push({
          album1: albums[a], album2: albums[b], confidence: (groupIndex + b) % 4 === 0 ? "exact" : "strong",
          evidence: ["Same normalized album name", "Artists match", "11/11 tracks matched"],
          trackPairs: albumDetails[a].tracks.map((track, i) => ({
            track1: track.path, track2: albumDetails[b].tracks[i].path, method: "disc-track",
          })),
          unmatchedTracks: [],
        });
      }
    }
    return { albums, albumDetails, pairs };
  });
  const pairsReported = groups.reduce((count, group) => count + group.pairs.length, 0);
  return {
    schemaVersion: 1, status: "completed", aliases: [],
    statistics: { albumsConsidered: groups.reduce((n, group) => n + group.albums.length, 0), pairsReported,
      groups: groupCount },
    groups,
  };
}

// The toolkit writes reports with 4-space pretty printing; mirror it so file sizes match real output.
export function serializeLikeToolkit(report) {
  return JSON.stringify(report, null, 4);
}

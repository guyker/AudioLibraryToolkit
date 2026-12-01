export function leafName(path) {
  return path.replace(/[\\/]+$/, "").split(/[\\/]/).pop() || path;
}

export function formatBytes(value) {
  if (value === null || value === undefined) return "Unknown";
  if (value < 1024) return `${value} B`;
  const units = ["KiB", "MiB", "GiB", "TiB"];
  let amount = value / 1024;
  let unit = 0;
  while (amount >= 1024 && unit < units.length - 1) { amount /= 1024; unit++; }
  return `${amount.toFixed(1)} ${units[unit]}`;
}

export function formatDuration(value) {
  if (value === null || value === undefined) return "Unknown";
  const rounded = Math.round(value);
  return `${Math.floor(rounded / 60)}:${String(rounded % 60).padStart(2, "0")}`;
}

export function tagValue(track, keys) {
  const normalized = keys.map((key) => key.toLowerCase().replace(/[^a-z0-9]/g, ""));
  return track?.current?.tags.find((tag) =>
    normalized.includes(tag.key.toLowerCase().replace(/[^a-z0-9]/g, "")) && tag.value.trim())?.value ?? "";
}

export function missingCommonTags(track) {
  if (!track?.current) return [];
  return [["Title", ["title"]], ["Artist", ["artist"]], ["Album", ["album"]],
    ["Track number", ["track", "tracknumber"]]]
    .filter(([, keys]) => !tagValue(track, keys)).map(([label]) => label);
}

export function summarizeAlbum(details) {
  const tracks = details.tracks.filter((track) => track.current);
  const variants = (keys) => [...new Set(tracks.map((track) => tagValue(track, keys)).filter(Boolean))].join(" / ");
  const durations = tracks.map((track) => track.current.durationSeconds);
  const inventories = details.tracks.flatMap((track) => track.scan ? [track.scan] : []);
  const artworkInventories = inventories.filter((scan) => scan.support.tags === "supported" || scan.pictures.length);
  const pictureFormats = [...new Set(inventories.flatMap((scan) => scan.pictures.map((picture) =>
    `${picture.width ?? "?"} x ${picture.height ?? "?"} ${picture.mime ?? "MIME unknown"}`)))];
  return {
    title: variants(["album"]) || leafName(details.albumPath),
    artist: variants(["albumartist", "artist"]) || "Artist unknown",
    date: variants(["date", "year"]) || "Date unknown",
    formats: [...new Set(tracks.map((track) => [
      track.current.audio.codec, track.current.audio["sample rate"], track.current.audio["bit depth"],
    ].filter((value) => value && value !== "unknown").join(" / ")))].filter(Boolean).join("; ") || "Unknown",
    sizeBytes: tracks.reduce((total, track) => total + track.current.sizeBytes, 0),
    durationSeconds: durations.length && durations.every((value) => value !== null)
      ? durations.reduce((total, value) => total + value, 0) : null,
    readable: tracks.length,
    missing: details.tracks.filter((track) => track.status === "missing").length,
    changed: details.tracks.filter((track) => track.status === "changed").length,
    added: Math.max(0, details.currentTrackCount - tracks.length),
    missingTags: tracks.filter((track) => missingCommonTags(track).length > 0).length,
    artwork: artworkInventories.length
      ? `${artworkInventories.filter((scan) => scan.pictures.length > 0).length}/${artworkInventories.length} inventoried tracks with art` +
        (pictureFormats.length ? `; ${pictureFormats.join("; ")}` : "")
      : "Inventory unavailable",
    integrity: inventories.length ? [...new Set(inventories.map((scan) => scan.integrity.status))].join(", ") : "Unavailable",
    findings: inventories.reduce((total, scan) => total + scan.findings.length, 0),
  };
}

// Use the report's direct pairings, never filename/order guesses or transitive group membership.
export function pairedTrackRows(left, right, pair) {
  const leftTracks = new Map((left?.tracks ?? []).map((track) => [track.path, track]));
  const rightTracks = new Map((right?.tracks ?? []).map((track) => [track.path, track]));
  const rows = [];
  for (const match of pair.trackPairs ?? []) {
    const a = leftTracks.get(match.track1);
    const b = rightTracks.get(match.track2);
    if (a || b) rows.push({ left: a ?? null, right: b ?? null, method: match.method });
    leftTracks.delete(match.track1);
    rightTracks.delete(match.track2);
  }
  for (const track of leftTracks.values()) rows.push({ left: track, right: null, method: "Unpaired" });
  for (const track of rightTracks.values()) rows.push({ left: null, right: track, method: "Unpaired" });
  return rows;
}

export function companionRows(left, right) {
  const companions = (album) => {
    const trackNames = new Set([...(album?.tracks ?? []), ...(album?.nestedTracks ?? [])].map((track) => track.name));
    return new Map((album?.entries ?? []).filter((entry) => !trackNames.has(entry.name))
      .map((entry) => [entry.name, entry]));
  };
  const a = companions(left);
  const b = companions(right);
  return [...new Set([...a.keys(), ...b.keys()])].sort()
    .map((name) => {
      const left = a.get(name) ?? null, right = b.get(name) ?? null;
      const status = !left || !right ? "missing" : left.kind !== right.kind ? "different" :
        left.sha256 && right.sha256 ? left.sha256 === right.sha256 ? "equal" : "different" : "unknown";
      return { name, left, right, status };
    });
}

export function nestedTrackRows(left, right) {
  const a = new Map((left?.nestedTracks ?? []).map((track) => [track.name, track]));
  const b = new Map((right?.nestedTracks ?? []).map((track) => [track.name, track]));
  return [...new Set([...a.keys(), ...b.keys()])].sort()
    .map((name) => ({ left: a.get(name) ?? null, right: b.get(name) ?? null,
      method: "Same relative path only; not a duplicate-matcher pairing" }));
}

function missingTagIsConfirmed(row, left, right) {
  return row.section === "Current tags" &&
    left.status === "readable" && right.status === "readable" &&
    left.current !== null && right.current !== null;
}

export function pairDifferenceDetails(left, right, pair) {
  const result = {
    available: Boolean(left && right),
    trackDifferences: [],
    unknownTrackFacts: [],
    unmatchedTracks: [],
    companionDifferences: [],
    unknownCompanions: [],
    nestedDifferences: [],
    unknownNestedFacts: [],
    unmatchedNestedTracks: [],
  };
  if (!left || !right) return result;

  for (const track of pairedTrackRows(left, right, pair)) {
    if (!track.left || !track.right) {
      result.unmatchedTracks.push({
        album: track.left ? "Album 1" : "Album 2",
        name: (track.left ?? track.right).name,
      });
      continue;
    }
    for (const row of trackComparisonRows(track.left, track.right)) {
      if (row.status === "different" ||
          row.status === "missing" && missingTagIsConfirmed(row, track.left, track.right)) {
        result.trackDifferences.push({
          track: `${track.left.name} ↔ ${track.right.name}`,
          label: `${row.section}: ${row.label}`,
          left: row.left,
          right: row.right,
        });
      } else if (row.status === "unknown" || row.status === "missing") {
        result.unknownTrackFacts.push({
          track: `${track.left.name} ↔ ${track.right.name}`,
          label: `${row.section}: ${row.label}`,
          left: row.left,
          right: row.right,
        });
      }
    }
  }

  for (const track of nestedTrackRows(left, right)) {
    if (!track.left || !track.right) {
      result.unmatchedNestedTracks.push({
        album: track.left ? "Album 1" : "Album 2",
        name: (track.left ?? track.right).name,
      });
      continue;
    }
    for (const row of trackComparisonRows(track.left, track.right)) {
      if (row.status === "different" ||
          row.status === "missing" && missingTagIsConfirmed(row, track.left, track.right)) {
        result.nestedDifferences.push({
          track: track.left.name,
          label: `${row.section}: ${row.label}`,
          left: row.left,
          right: row.right,
        });
      } else if (row.status === "unknown" || row.status === "missing") {
        result.unknownNestedFacts.push({
          track: track.left.name,
          label: `${row.section}: ${row.label}`,
          left: row.left,
          right: row.right,
        });
      }
    }
  }

  for (const entry of companionRows(left, right)) {
    const item = {
      name: entry.name,
      status: entry.status,
      left: entry.left ? `${entry.left.kind}; ${formatBytes(entry.left.sizeBytes)}` : null,
      right: entry.right ? `${entry.right.kind}; ${formatBytes(entry.right.sizeBytes)}` : null,
    };
    if (entry.status === "missing" || entry.status === "different") result.companionDifferences.push(item);
    else if (entry.status === "unknown") result.unknownCompanions.push(item);
  }

  return result;
}

function trackFacts(track) {
  const result = new Map();
  const add = (section, label, value, known = true) => result.set(`${section}:${label}`, {
    section, label, value: String(value), known,
  });
  if (!track) return result;
  const current = track.current;
  if (current) {
    add("Audio & file", "File size", `${current.sizeBytes} B (${formatBytes(current.sizeBytes)})`);
    add("Audio & file", "Duration", current.durationSeconds === null ? "Unknown" :
      `${current.durationSeconds.toFixed(3)} s`, current.durationSeconds !== null);
    add("Audio & file", "Container", current.container ?? "Unknown", current.container !== null);
    add("Audio & file", "Audio streams", current.audioStreamCount);
    for (const [key, value] of Object.entries(current.audio)) {
      add("Audio & file", key, value, value !== "unknown" && value !== "");
    }
    const tags = new Map();
    for (const tag of current.tags) {
      const key = `${tag.scope}.${tag.key.toLowerCase()}`;
      const values = tags.get(key) ?? [];
      values.push(`${tag.key}: ${tag.value === "" ? "(empty)" : visibleText(tag.value)}`);
      tags.set(key, values);
    }
    for (const [key, values] of tags) add("Current tags", key, values.join("\n"));
    add("Current tags", "Common missing tags", missingCommonTags(track).join(", ") || "None");
  }
  const scan = track.scan;
  if (scan) {
    add("Scan evidence", "FLAC MD5 (stored)", scan.technical.flacMd5 ?? "Unavailable", !!scan.technical.flacMd5);
    add("Scan evidence", "Decoded PCM SHA-256", scan.integrity.pcmSha256 ?? "Unavailable", !!scan.integrity.pcmSha256);
    add("Scan evidence", "File SHA-256", scan.integrity.fileSha256 ?? "Unavailable", !!scan.integrity.fileSha256);
    add("Scan evidence", "Integrity", scan.integrity.status, !["not_run", "unsupported"].includes(scan.integrity.status));
    add("Scan evidence", "Decode errors", scan.integrity.decodeErrors,
      !["not_run", "unsupported"].includes(scan.integrity.status));
    if (scan.integrity.error) add("Scan evidence", "Integrity error", scan.integrity.error);
    add("Scan evidence", "Tag support", scan.support.tags);
    add("Scan evidence", "Native inventory support", scan.support.nativeInventory);
    add("Scan evidence", "Tag vendor", scan.technical.tagVendor ?? "Unknown", !!scan.technical.tagVendor);
    add("Scan evidence", "File modified", scan.file.modifiedUtc ?? "Unknown", !!scan.file.modifiedUtc);
    const artworkKnown = scan.support.tags === "supported" || scan.pictures.length > 0;
    add("Artwork (scan)", "Embedded pictures", scan.pictures.length, artworkKnown);
    scan.pictures.forEach((picture, index) => {
      const prefix = `Picture ${index + 1}`;
      add("Artwork (scan)", `${prefix} MIME`, picture.mime ?? "Unknown", !!picture.mime);
      add("Artwork (scan)", `${prefix} dimensions`, `${picture.width ?? "?"} x ${picture.height ?? "?"}`,
        !!picture.width && !!picture.height);
      add("Artwork (scan)", `${prefix} bytes`, `${picture.sizeBytes} B (${formatBytes(picture.sizeBytes)})`);
      add("Artwork (scan)", `${prefix} type`, picture.type ?? "Unknown", picture.type !== undefined);
      add("Artwork (scan)", `${prefix} description`, picture.description ?? "Not recorded", picture.description !== undefined);
    });
    for (const tag of scan.rawTags) {
      const label = `${tag.scope}.${tag.key} #${tag.ordinal}`;
      add("Native tags (scan)", label, [
        `Value: ${visibleText(tag.value) || "(empty)"}`,
        tag.frame === undefined ? "" : `Frame: ${tag.frame}`,
        tag.encoding === undefined ? "" : `Encoding: ${tag.encoding}`,
        tag.language === undefined ? "" : `Language: ${tag.language}`,
        tag.description === undefined ? "" : `Description: ${tag.description}`,
      ].filter(Boolean).join("\n"));
    }
    scan.findings.forEach((finding, index) =>
      add("Findings (scan)", `Finding ${index + 1}`, `${finding.severity}: ${finding.code}\n${finding.evidence}`));
  }
  return result;
}

export function visibleText(value) {
  return value.replace(/[\u0000-\u0008\u000b-\u001f\u007f]/g,
    (character) => `\\u${character.charCodeAt(0).toString(16).padStart(4, "0")}`);
}

export function trackComparisonRows(left, right) {
  const a = trackFacts(left);
  const b = trackFacts(right);
  return [...new Set([...a.keys(), ...b.keys()])].map((key) => {
    const first = a.get(key);
    const second = b.get(key);
    const status = !first || !second ? "missing" :
      !first.known || !second.known ? "unknown" : first.value === second.value ? "equal" : "different";
    return {
      key, section: (first ?? second).section, label: (first ?? second).label,
      left: first?.value ?? null, right: second?.value ?? null, status,
    };
  });
}

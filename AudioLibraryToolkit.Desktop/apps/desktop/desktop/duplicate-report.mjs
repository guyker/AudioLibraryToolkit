import { lstat, readFile } from "node:fs/promises";
import { Worker } from "node:worker_threads";

const object = (value) => typeof value === "object" && value !== null && !Array.isArray(value);
const count = (value) => Number.isSafeInteger(value) && value >= 0;
const strings = (value) => Array.isArray(value) && value.every((item) => typeof item === "string");
function check(valid) {
  if (!valid) throw new Error("The duplicate report contains invalid comparison details. Run Find duplicates again.");
}
function optionalFields(value, fields, predicate) {
  return fields.every((key) => value[key] === undefined || predicate(value[key]));
}

function scanDetails(scan) {
  if (scan === null) return null;
  check(object(scan) && object(scan.file) && count(scan.file.sizeBytes) &&
    typeof scan.file.format === "string" &&
    optionalFields(scan.file, ["modifiedUtc"], (v) => typeof v === "string") &&
    object(scan.technical) &&
    optionalFields(scan.technical, ["flacMd5", "tagVendor"], (v) => typeof v === "string") &&
    Array.isArray(scan.rawTags) && Array.isArray(scan.pictures) && Array.isArray(scan.findings) &&
    object(scan.integrity) && typeof scan.integrity.status === "string" && count(scan.integrity.decodeErrors) &&
    optionalFields(scan.integrity, ["error", "pcmSha256", "fileSha256"], (v) => typeof v === "string") &&
    optionalFields(scan.integrity, ["flacMd5Matches"], (v) => typeof v === "boolean") &&
    object(scan.support) && typeof scan.support.tags === "string" &&
    typeof scan.support.nativeInventory === "string");
  for (const tag of scan.rawTags) {
    check(object(tag) && ["scope", "key", "value"].every((key) => typeof tag[key] === "string") &&
      count(tag.ordinal) && optionalFields(tag, ["frame", "description", "language"], (v) => typeof v === "string") &&
      optionalFields(tag, ["encoding"], Number.isSafeInteger));
  }
  for (const picture of scan.pictures) {
    check(object(picture) && count(picture.sizeBytes) &&
      optionalFields(picture, ["type", "width", "height"], count) &&
      optionalFields(picture, ["mime", "description"], (v) => typeof v === "string"));
  }
  for (const finding of scan.findings) {
    check(object(finding) && ["code", "severity", "confidence", "evidence"]
      .every((key) => typeof finding[key] === "string"));
  }
  return {
    file: scan.file, technical: scan.technical, rawTags: scan.rawTags, pictures: scan.pictures,
    integrity: scan.integrity, findings: scan.findings, support: scan.support,
  };
}

function albumDetails(details, albums) {
  check(object(details) && albums.includes(details.albumPath) && count(details.currentTrackCount) &&
    Array.isArray(details.entries) && Array.isArray(details.tracks) &&
    (details.recursive === undefined || typeof details.recursive === "boolean") &&
    (details.nestedTracks === undefined || Array.isArray(details.nestedTracks)));
  const names = new Set();
  for (const entry of details.entries) {
    check(object(entry) && typeof entry.name === "string" && entry.name.length > 0 &&
      !names.has(entry.name) && ["file", "directory", "link", "other"].includes(entry.kind) &&
      (entry.sizeBytes === null || count(entry.sizeBytes)) &&
      (entry.sha256 === undefined || (typeof entry.sha256 === "string" && /^[a-f0-9]{64}$/.test(entry.sha256))) &&
      (entry.modifiedUtc === null || typeof entry.modifiedUtc === "string"));
    names.add(entry.name);
  }
  const paths = new Set();
  const parseTracks = (items) => items.map((track) => {
    check(object(track) && typeof track.path === "string" && track.path.length > 0 && !paths.has(track.path) &&
      typeof track.name === "string" && track.name.length > 0 &&
      ["readable", "changed", "missing"].includes(track.status));
    paths.add(track.path);
    const current = track.current;
    check((track.status === "missing") === (current === null));
    if (current !== null) {
      check(object(current) && count(current.sizeBytes) &&
        (current.durationSeconds === null ||
          (Number.isFinite(current.durationSeconds) && current.durationSeconds > 0)) &&
        (current.container === null || typeof current.container === "string") &&
        object(current.audio) && Object.values(current.audio).every((v) => typeof v === "string") &&
        count(current.audioStreamCount) && current.audioStreamCount > 0 &&
        Array.isArray(current.tags) && current.tags.every((tag) => object(tag) &&
          ["format", "audio"].includes(tag.scope) && typeof tag.key === "string" && typeof tag.value === "string"));
    }
    return { path: track.path, name: track.name, status: track.status, current, scan: scanDetails(track.scan) };
  });
  const tracks = parseTracks(details.tracks);
  const nestedTracks = parseTracks(details.nestedTracks ?? []);
  return {
    albumPath: details.albumPath, currentTrackCount: details.currentTrackCount,
    entries: details.entries, tracks,
    ...(details.recursive === undefined ? {} : { recursive: details.recursive }),
    ...(details.nestedTracks === undefined ? {} : { nestedTracks }),
  };
}

// Bound per-report memory use while accommodating hundreds of groups with full tag inventories.
export const maxDuplicateReportBytes = 256 * 1024 * 1024;

export function readDuplicateReportTransfer(reportPath, signal) {
  return new Promise((resolve, reject) => {
    if (signal?.aborted) {
      reject(new Error("Duplicate report loading was cancelled."));
      return;
    }
    const worker = new Worker(new URL("./duplicate-report-worker.mjs", import.meta.url), {
      workerData: { reportPath },
    });
    let result;
    const abort = () => { void worker.terminate(); };
    signal?.addEventListener("abort", abort, { once: true });
    worker.once("message", (value) => { result = value; });
    worker.once("error", reject);
    // Wait for exit as well as a result, so no worker is left running after the request finishes.
    worker.once("exit", (code) => {
      signal?.removeEventListener("abort", abort);
      if (signal?.aborted) reject(new Error("Duplicate report loading was cancelled."));
      else if (code === 0 && result) resolve(result);
      else reject(new Error(`Duplicate report reader stopped without a result (exit code ${code}).`));
    });
  });
}

export async function readDuplicateReport(reportPath) {
  if (typeof reportPath !== "string" || !reportPath.trim()) {
    throw new TypeError("A duplicate report path is required.");
  }
  const fileInfo = await lstat(reportPath);
  if (!fileInfo.isFile() || fileInfo.isSymbolicLink()) {
    throw new Error("The duplicate report must be a regular file.");
  }
  if (fileInfo.size > maxDuplicateReportBytes) {
    const mib = (bytes) => Math.ceil(bytes / (1024 * 1024));
    throw new Error(`The duplicate report is ${mib(fileInfo.size)} MiB; the Desktop app opens reports up to ` +
      `${mib(maxDuplicateReportBytes)} MiB. Run Find duplicates on a smaller library folder.`);
  }
  const parsed = JSON.parse(await readFile(reportPath, "utf8"));
  return validateDuplicateReport(parsed);
}

export function validateDuplicateReport(parsed) {
  if (typeof parsed !== "object" || parsed === null || parsed.schemaVersion !== 1 ||
      typeof parsed.status !== "string" || typeof parsed.statistics !== "object" ||
      parsed.statistics === null || !Array.isArray(parsed.groups)) {
    throw new Error("The selected file is not a supported duplicate report.");
  }
  const groups = parsed.groups.map((group) => {
    if (typeof group !== "object" || group === null || !Array.isArray(group.albums) ||
        !group.albums.every((album) => typeof album === "string") ||
        !Array.isArray(group.pairs)) {
      throw new Error("The duplicate report contains an invalid group.");
    }
    const pairs = group.pairs.map((pair) => {
      if (typeof pair !== "object" || pair === null ||
          typeof pair.album1 !== "string" || typeof pair.album2 !== "string" ||
          typeof pair.confidence !== "string" || !Array.isArray(pair.evidence) ||
          !pair.evidence.every((item) => typeof item === "string")) {
        throw new Error("The duplicate report contains an invalid match.");
      }
      if (pair.trackPairs !== undefined) {
        check(Array.isArray(pair.trackPairs) && pair.trackPairs.every((tracks) => object(tracks) &&
          ["track1", "track2", "method"].every((key) => typeof tracks[key] === "string")));
      }
      if (pair.unmatchedTracks !== undefined) check(strings(pair.unmatchedTracks));
      check(group.albums.includes(pair.album1) && group.albums.includes(pair.album2));
      return {
        album1: pair.album1,
        album2: pair.album2,
        confidence: pair.confidence,
        evidence: pair.evidence,
        ...(pair.trackPairs === undefined ? {} : { trackPairs: pair.trackPairs }),
        ...(pair.unmatchedTracks === undefined ? {} : { unmatchedTracks: pair.unmatchedTracks }),
      };
    });
    if (group.albumDetails !== undefined) {
      check(Array.isArray(group.albumDetails));
      const details = group.albumDetails.map((details) => albumDetails(details, group.albums));
      check(new Set(details.map((item) => item.albumPath)).size === details.length);
      const tracksByAlbum = new Map(details.map((item) =>
        [item.albumPath, new Set(item.tracks.map((track) => track.path))]));
      for (const pair of pairs) {
        const left = tracksByAlbum.get(pair.album1);
        const right = tracksByAlbum.get(pair.album2);
        const seenLeft = new Set();
        const seenRight = new Set();
        for (const track of pair.trackPairs ?? []) {
          check((!left || left.has(track.track1)) && (!right || right.has(track.track2)) &&
            !seenLeft.has(track.track1) && !seenRight.has(track.track2));
          seenLeft.add(track.track1);
          seenRight.add(track.track2);
        }
      }
      return { albums: group.albums, pairs, albumDetails: details };
    }
    return { albums: group.albums, pairs };
  });
  const statistics = {};
  for (const [key, value] of Object.entries(parsed.statistics)) {
    if (typeof value !== "number" || !Number.isSafeInteger(value) || value < 0) {
      throw new Error("The duplicate report contains invalid statistics.");
    }
    statistics[key] = value;
  }
  const context = reportContext(parsed.context);
  return { status: parsed.status, statistics, groups, ...(context ? { context } : {}) };
}

// The context block is descriptive only; an absent or malformed block is dropped rather than rejecting the report.
export function reportContext(value) {
  if (!object(value) || !Array.isArray(value.collections)) return undefined;
  const collections = [];
  for (const item of value.collections) {
    if (!object(item) || typeof item.catalogPath !== "string" || !item.catalogPath ||
        typeof item.libraryId !== "string" || !item.libraryId ||
        typeof item.sourcePath !== "string" || !item.sourcePath ||
        !["albums", "tracks", "albumsInGroups", "groups"].every((key) => count(item[key]))) {
      return undefined;
    }
    collections.push({
      catalogPath: item.catalogPath, sourcePath: item.sourcePath, libraryId: item.libraryId,
      albums: item.albums, tracks: item.tracks, albumsInGroups: item.albumsInGroups, groups: item.groups,
    });
  }
  return {
    createdUtc: typeof value.createdUtc === "string" ? value.createdUtc : null,
    collections,
  };
}

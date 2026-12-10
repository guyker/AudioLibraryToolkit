import test from "node:test";
import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import { PassThrough, Writable } from "node:stream";

import {
  WorkerClient,
  WorkerClientError,
  WorkerRunControl,
  WORKER_PROTOCOL_VERSION,
  parseCatalogInventory,
  parseDatabaseRecords,
  parseUnfinishedWork,
  parseWorkerEvent,
} from "../dist/index.js";

test("parses database records and ignores unknown or malformed lines", () => {
  const records = parseDatabaseRecords([
    "progress text",
    JSON.stringify({ type: "databaseOptimized", bytesBefore: 10, bytesAfter: 4 }),
    JSON.stringify({ type: "somethingElse", value: 1 }),
    JSON.stringify({ type: "missingFiles", libraryId: "a", missingPaths: ["x.flac", 3] }),
    JSON.stringify({ type: "missingFiles", libraryId: "b", missingPaths: ["y.flac"], missing: 1 }),
    "{not json",
  ].join("\r\n"));
  assert.deepEqual(records.map((record) => record.type), ["databaseOptimized", "missingFiles"]);
  assert.equal(records[1].libraryId, "b");
});

test("parses job, pause-request and paused completion events", () => {
  const parse = (value) => parseWorkerEvent(JSON.stringify({ protocolVersion: 1, requestId: "x", ...value }));
  assert.deepEqual(parse({ type: "job", jobId: "j-1", operation: "convert", resumed: true }),
    { protocolVersion: 1, requestId: "x", type: "job", jobId: "j-1", operation: "convert", resumed: true });
  assert.equal(parse({ type: "pauseRequested", scope: "item" }).scope, "item");
  assert.equal(parse({ type: "completed", exitCode: 3, status: "paused", jobId: "j-1" }).jobId, "j-1");
  assert.throws(() => parse({ type: "completed", exitCode: 3, status: "paused" }), /Invalid completion event/);
  assert.throws(() => parse({ type: "pauseRequested", scope: "forever" }));
  assert.throws(() => parse({ type: "job", jobId: 1, operation: "convert", resumed: false }));
});

test("parses catalog failure records and rejects malformed failures", () => {
  const failure = { path: "album/bad.flac", album: "album", stage: "metadata", code: "read-failed", message: "x",
    runId: "r", firstFailedUtc: "t", lastFailedUtc: "t", attempts: 2, hasPreviousRecord: true };
  const records = parseDatabaseRecords([
    JSON.stringify({ type: "catalogFailures", libraryId: "a", name: "A", sourcePath: "D:\\A", failed: 1,
      failures: [failure], truncated: false }),
    JSON.stringify({ type: "catalogFailures", libraryId: "b", failures: [{ path: 3 }] }),
    JSON.stringify({ type: "catalogFailures", failures: [] }),
  ].join("\n"));
  assert.equal(records.length, 1);
  assert.equal(records[0].failures[0].attempts, 2);
});

test("parses unfinished-work records and ignores other output", () => {
  const record = { jobId: "j-1", operation: "repair", status: "interrupted", total: 4, completed: 2 };
  const work = parseUnfinishedWork(`No header\n${JSON.stringify(record)}\n{not json\n{"jobId":1}\n`);
  assert.equal(work.length, 1);
  assert.equal(work[0].status, "interrupted");
  assert.deepEqual(work[0].suspects, []);
  assert.deepEqual(work[0].failedItems, []);
  const failed = parseUnfinishedWork(JSON.stringify({ ...record, status: "failed-items", failedItems: ["a.flac", 4] }));
  assert.deepEqual(failed[0].failedItems, ["a.flac"]);
});

test("parses catalog inventory records and ignores malformed or non-record output", () => {
  const ready = {
    name: "Library A", libraryId: "music-a", sourcePath: "D:\\Music\\A", catalogPath: "E:\\db\\catalog.sqlite",
    status: "ready", reason: "", contentKey: "music-a:1", active: true,
    albumCount: 12, trackCount: 48,
    generation: 4, lifecycleState: "active", configuredState: "disabled",
    lastFullRunUtc: "2026-01-02T03:04:05Z",
    conflicts: [{ libraryId: "music-b", name: "Library B", sourcePath: "D:\\Music", enabled: false }],
  };
  const unavailable = { ...ready, name: "Library B", libraryId: "music-b",
    status: "not-scanned", contentKey: "", active: false, albumCount: 0, trackCount: 0 };
  const forgotten = { ...ready, name: "Retired library", libraryId: "music-retired",
    status: "forgotten", reason: "Excluded from matching; saved catalog records remain.",
    lifecycleState: "forgotten", contentKey: "music-retired:5", active: false };
  const { libraryId: _libraryId, ...prototype } = ready;
  assert.deepEqual(parseCatalogInventory(
    `diagnostic output\n${JSON.stringify(ready)}\n{not json\n${JSON.stringify(prototype)}\n` +
      `${JSON.stringify(unavailable)}\n${JSON.stringify(forgotten)}\n`),
  [ready, unavailable, forgotten]);
  assert.deepEqual(parseCatalogInventory(`${JSON.stringify({ ...ready, status: "unrecognized" })}\n`), []);
  assert.deepEqual(parseCatalogInventory(`${JSON.stringify({ ...ready, albumCount: 1.5 })}\n`), []);
});

test("sends a pause control line for the running request and keeps the paused job id", async () => {
  const lines = [];
  const control = new WorkerRunControl();
  assert.equal(control.pause(), false);
  const spawnWorker = () => {
    const child = new EventEmitter();
    child.pid = undefined;
    child.kill = () => true;
    child.stdout = new PassThrough();
    child.stderr = new PassThrough();
    const send = (value) => child.stdout.write(JSON.stringify({ protocolVersion: 1, requestId: "p", ...value }) + "\n");
    child.stdin = new Writable({ write(chunk, _encoding, callback) {
      for (const line of chunk.toString().split("\n").filter(Boolean)) {
        const message = JSON.parse(line);
        lines.push(message);
        if (message.type === "run") setImmediate(() => send({ type: "started" }));
        if (message.type === "control") {
          setImmediate(() => send({ type: "completed", exitCode: 3, status: "paused", jobId: "j-9" }));
        }
      }
      callback();
    } });
    child.stdin.on("finish", () => setImmediate(() => {
      child.stdout.end();
      child.stderr.end();
      child.emit("close", 3, null);
    }));
    setImmediate(() => child.stdout.write(JSON.stringify({ protocolVersion: 1, requestId: "", type: "ready",
      capabilities: ["convert"], features: ["operation.pause.v1"] }) + "\n"));
    return child;
  };
  const result = await new WorkerClient("fixture-worker", process.env, spawnWorker).run(
    { operation: "convert", parameters: { inputPath: "fixture" } },
    { requestId: "p", control, onEvent: (event) => { if (event.type === "started") control.pause("item"); } });
  assert.deepEqual(lines[1], { protocolVersion: 1, requestId: "p", type: "control", action: "pause", scope: "item" });
  assert.equal(result.status, "paused");
  assert.equal(result.jobId, "j-9");
  assert.equal(control.pause(), false);
});

test("parses a compatible ready event and its advertised operations", () => {
  const event = parseWorkerEvent(JSON.stringify({
    protocolVersion: WORKER_PROTOCOL_VERSION,
    requestId: "",
    type: "ready",
    capabilities: ["convert", "catalog", "initializeDefaultConfig"],
  }));
  assert.equal(event.type, "ready");
  assert.deepEqual(event.capabilities, ["convert", "catalog", "initializeDefaultConfig"]);
});

test("rejects malformed, incompatible, and unknown events", () => {
  assert.throws(() => parseWorkerEvent("{"), WorkerClientError);
  assert.throws(() => parseWorkerEvent(JSON.stringify({
    protocolVersion: 99,
    requestId: "x",
    type: "ready",
    capabilities: [],
  })), /incompatible protocol event/);
  assert.throws(() => parseWorkerEvent(JSON.stringify({
    protocolVersion: 1,
    requestId: "x",
    type: "mystery",
  })), /Unknown backend event type/);
});

test("validates progress and completion payloads", () => {
  assert.equal(parseWorkerEvent(JSON.stringify({
    protocolVersion: 1,
    requestId: "x",
    type: "progress",
    message: "Scanning: 2/10 files (20%)",
  })).type, "progress");
  assert.throws(() => parseWorkerEvent(JSON.stringify({
    protocolVersion: 1,
    requestId: "x",
    type: "completed",
    exitCode: "0",
    status: "succeeded",
  })), /Invalid completion event/);
});

test("validates additive failure diagnostics while accepting legacy completion", () => {
  const parse = (diagnostics) => parseWorkerEvent(JSON.stringify({
    protocolVersion: 1, requestId: "x", type: "completed", exitCode: 1, status: "failed",
    ...(diagnostics === undefined ? {} : { diagnostics }),
  }));
  const diagnostic = { code: "conversion-output-incomplete", message: "Incomplete output.",
    path: "output\\音", actions: ["Wait for an active conversion.", "Choose a new output root."],
    recovery: "chooseOutput" };
  assert.deepEqual(parse([diagnostic]).diagnostics, [diagnostic]);
  assert.equal(parse(undefined).diagnostics, undefined);
  for (const invalid of [null, "error", [null], [{ ...diagnostic, actions: "delete" }],
    [{ ...diagnostic, recovery: "deleteSource" }], [{ ...diagnostic, path: 1 }],
    Array(35).fill(diagnostic)]) {
    assert.throws(() => parse(invalid), /Invalid completion diagnostics/);
  }
});

test("validates additive catalog rescan summaries", () => {
  const parse = (catalogSummaries) => parseWorkerEvent(JSON.stringify({
    protocolVersion: 1, requestId: "x", type: "completed", exitCode: 0, status: "succeeded", catalogSummaries,
  }));
  const summary = { libraryId: "lib", mode: "quick", reusedTracks: 5, readTracks: 1, removedFiles: 2 };
  assert.deepEqual(parse([summary]).catalogSummaries, [summary]);
  for (const invalid of [null, {}, [null], [{ ...summary, mode: "full" }], [{ ...summary, readTracks: -1 }],
    [{ ...summary, reusedTracks: 1.5 }], [{ ...summary, libraryId: 7 }]]) {
    assert.throws(() => parse(invalid), /Invalid completion catalog summaries/);
  }
});

test("returns failure diagnostics without interpreting stderr", async () => {
  const diagnostic = { code: "operation-error", message: "A real failure.", actions: [] };
  const spawnWorker = () => {
    const child = new EventEmitter();
    child.pid = undefined;
    child.kill = () => true;
    child.stdout = new PassThrough();
    child.stderr = new PassThrough();
    child.stdin = new Writable({ write(_chunk, _encoding, callback) { callback(); } });
    child.stdin.on("finish", () => setImmediate(() => {
      child.stderr.end("Arbitrary diagnostic text");
      child.stdout.end(JSON.stringify({ protocolVersion: 1, requestId: "failure", type: "completed",
        exitCode: 1, status: "failed", diagnostics: [diagnostic] }) + "\n");
      child.emit("close", 0, null);
    }));
    setImmediate(() => child.stdout.write(JSON.stringify({
      protocolVersion: 1, requestId: "", type: "ready", capabilities: ["convert"],
    }) + "\n"));
    return child;
  };
  const result = await new WorkerClient("fixture-worker", process.env, spawnWorker).run(
    { operation: "convert", parameters: { inputPath: "fixture" } }, { requestId: "failure" });
  assert.deepEqual(result.diagnostics, [diagnostic]);
  assert.equal(result.stderr, "Arbitrary diagnostic text");
  assert.equal(result.status, "failed");
});

test("validates structured progress without interpreting informational text", () => {
  const progress = {
    phase: "scan.metadata", label: "Reading tracks", unit: "tracks processed", detail: "",
    state: "running", phaseId: 1, sequence: 2, elapsedMs: 5000, phaseElapsedMs: 4000,
    completed: 2, total: 10, etaMs: null, overallFraction: .24,
    item: { path: "album/track.flac", stage: "Reading metadata", fraction: 0 },
  };
  const parse = (value) => parseWorkerEvent(JSON.stringify({
    protocolVersion: 1, requestId: "x", type: "progress",
    message: "Unrelated message (99%)", progress: value,
  }));
  assert.deepEqual(parse(progress).progress, progress);
  assert.equal(parse({ ...progress, total: null }).progress.total, null);
  assert.equal(parse({ ...progress, total: null, estimatedFraction: .4 }).progress.estimatedFraction, .4);
  for (const invalid of [
    { ...progress, estimatedFraction: 1.5 }, { ...progress, estimatedFraction: "x" },
    null, [], { ...progress, completed: -1 }, { ...progress, completed: 11 },
    { ...progress, overallFraction: 1.1 }, { ...progress, overallFraction: null },
    { ...progress, sequence: 0 }, { ...progress, elapsedMs: 1.5 },
    { ...progress, total: "10" }, { ...progress, etaMs: -1 },
    { ...progress, state: "succeeded" }, { ...progress, item: { fraction: 2 } },
    { ...progress, item: { path: "a", stage: "encoding", index: 2, total: 1 } },
  ]) assert.throws(() => parse(invalid), /Invalid structured progress/);
});
test("does not send an operation absent from the worker capability list", async () => {
  let requestText = "";
  const spawnWorker = () => {
    const child = new EventEmitter();
    child.pid = undefined;
    child.kill = () => true;
    child.stdout = new PassThrough();
    child.stderr = new PassThrough();
    child.stdin = new Writable({
      write(chunk, _encoding, callback) {
        requestText += chunk.toString();
        callback();
      },
    });
    child.stdin.on("finish", () => {
      setImmediate(() => {
        child.stdout.end();
        child.stderr.end();
        child.emit("close", 0, null);
      });
    });
    setImmediate(() => {
      child.stdout.write(JSON.stringify({
        protocolVersion: WORKER_PROTOCOL_VERSION,
        requestId: "",
        type: "ready",
        capabilities: ["readConfiguration"],
      }) + "\n");
      setImmediate(() => {
        child.stdout.end();
        child.stderr.end();
        child.emit("close", 0, null);
      });
    });
    return child;
  };
  const client = new WorkerClient("fixture-worker", process.env, spawnWorker);

  await assert.rejects(client.run({
    operation: "repair",
    parameters: { inputPath: "generated-fixture" },
  }), /does not advertise support for operation "repair"/);
  assert.equal(requestText, "");
});

test("does not send catalog group overrides without the advertised worker feature", async () => {
  let requestText = "";
  const spawnWorker = () => {
    const child = new EventEmitter();
    child.pid = undefined;
    child.kill = () => true;
    child.stdout = new PassThrough();
    child.stderr = new PassThrough();
    child.stdin = new Writable({
      write(chunk, _encoding, callback) {
        requestText += chunk.toString();
        callback();
      },
    });
    setImmediate(() => {
      child.stdout.write(JSON.stringify({
        protocolVersion: WORKER_PROTOCOL_VERSION,
        requestId: "",
        type: "ready",
        capabilities: ["catalog"],
        features: ["progress.structured.v1"],
      }) + "\n");
      setImmediate(() => {
        child.stdout.end();
        child.stderr.end();
        child.emit("close", 0, null);
      });
    });
    return child;
  };
  const client = new WorkerClient("fixture-worker", process.env, spawnWorker);

  await assert.rejects(client.run({
    operation: "catalog",
    parameters: { inputPath: "generated-fixture", groupOverrides: { rawTags: false } },
  }), /does not advertise support for catalog extraction-group overrides/);
  assert.equal(requestText, "");
});

test("does not send feature-dependent requests to older workers", async () => {
  for (const { operation, parameters, feature, mode } of [
    { operation: "catalog", parameters: { inputPath: "new-library",
      replaceCatalogs: [{ libraryId: "old-library", generation: 1 }], backupPath: "backup.sqlite" },
      feature: "catalog.replace.v1" },
    { operation: "trackDuplicates", parameters: { libraryIds: ["library"], reportPath: "tracks.json" },
      feature: "duplicates.tracks.v1" },
    { operation: "exportCatalogCsv", parameters: { libraryIds: ["library"] },
      feature: "catalog.csv-export.v1" },
    { operation: "exportCatalogCsv", parameters: { libraryIds: ["library"], format: "json" },
      feature: "catalog.export-options.v1" },
    { operation: "exportCatalogCsv", parameters: { libraryIds: ["library"] }, mode: "preview",
      feature: "catalog.export-options.v1" },
    { operation: "repair", parameters: {
      inputPath: "generated-fixture", catalogLibraryId: "library", catalogFindingCodes: ["MISSING_TITLE"],
    }, feature: "repair.catalog-findings.v1" },
    { operation: "pruneCatalog", parameters: { libraryId: "library", generation: "1" }, mode: "preview",
      feature: "database.maintenance.v1" },
    { operation: "databaseInfo", parameters: {}, feature: "database.maintenance.v1" },
    { operation: "convert", parameters: { inputPath: "generated-fixture", excludedFolders: ["omit"] },
      feature: "source.folder-scope.v1" },
    { operation: "duplicates", parameters: { libraryIds: ["library"], catalogExcludedFolders: { library: ["omit"] } },
      feature: "source.folder-scope.v1" },
    { operation: "resume", parameters: { jobId: "job", continueOnError: true },
      feature: "jobs.resume-error-policy.v1" },
    { operation: "repair", parameters: { inputPath: "library", repairPaths: ["album/a.flac"] },
      feature: "repair.paths.v1" },
    { operation: "repair", parameters: { inputPath: "library", repairCategories: { metadata: "detect" } },
      feature: "repair.categories.v1" },
  ]) {
    let requestText = "";
    const spawnWorker = () => {
      const child = new EventEmitter();
      child.pid = undefined;
      child.kill = () => true;
      child.stdout = new PassThrough();
      child.stderr = new PassThrough();
      child.stdin = new Writable({
        write(chunk, _encoding, callback) {
          requestText += chunk.toString();
          callback();
        },
      });
      setImmediate(() => {
        child.stdout.write(JSON.stringify({
          protocolVersion: WORKER_PROTOCOL_VERSION,
          requestId: "",
          type: "ready",
          capabilities: [operation],
          features: [],
        }) + "\n");
        setImmediate(() => {
          child.stdout.end();
          child.stderr.end();
          child.emit("close", 0, null);
        });
      });
      return child;
    };
    const client = new WorkerClient("fixture-worker", process.env, spawnWorker);
    await assert.rejects(client.run({ operation, parameters, ...(mode ? { mode } : {}) }),
      new RegExp(feature));
    assert.equal(requestText, "");
  }
});

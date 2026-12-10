import assert from "node:assert/strict";
import test from "node:test";
import path from "node:path";
import { sourceBatchPaths, runSourceBatch } from "../desktop/source-batch.mjs";

const paths = ["first", "second", "third"].map((name) => path.resolve(name));
const request = { requestId: "batch", operation: "convert", mode: "preview",
  inputPaths: paths, parameters: { inputPath: paths[0], target: "flac", configPath: "settings.json" } };
const success = { status: "succeeded", exitCode: 0, stdout: "preview", stderr: "" };
const options = (controller = new AbortController()) => ({
  signal: controller.signal, onSource() {}, onEvent() {},
});

test("source batches validate, preserve repeated paths and never accept other operations", () => {
  assert.deepEqual(sourceBatchPaths({ ...request, inputPaths: [...paths, paths[0]] }), [...paths, paths[0]]);
  const libraryIds = ["library-A", "library-B"];
  assert.deepEqual(sourceBatchPaths({ operation: "catalog", inputLibraryIds: libraryIds }), libraryIds);
  assert.equal(sourceBatchPaths({ operation: "repair" }), null);
  for (const inputPaths of [[], ["relative"], [null], "not-an-array"])
    assert.throws(() => sourceBatchPaths({ ...request, inputPaths }), /Source batches require/);
  assert.throws(() => sourceBatchPaths({ ...request, operation: "duplicates" }), /Source batches require/);
  assert.throws(() => sourceBatchPaths({ operation: "convert", inputLibraryIds: libraryIds }),
    /Catalog source batches require/);
  assert.throws(() => sourceBatchPaths({ ...request, inputPaths: paths, inputLibraryIds: libraryIds }),
    /Source batches require/);
});

test("catalog batches submit each stable library ID as the worker input selector", async () => {
  const libraryIds = ["library-A", "library-B"];
  const batch = { requestId: "catalog-batch", operation: "catalog", inputLibraryIds: libraryIds,
    parameters: { inputPath: "ignored-path", profile: "standard" } };
  const calls = [];
  const result = await runSourceBatch(batch, sourceBatchPaths(batch), async (value) => {
    calls.push(value.parameters.inputPath);
    return success;
  }, options());
  assert.deepEqual(calls, libraryIds);
  assert.equal(result.sourceBatch.completed, libraryIds.length);
});

test("repair batches preserve scope per library and refuse spreading targeted paths across sources", async () => {
  const batch = { ...request, operation: "repair", inputFolderExclusions: [["bonus"], ["live"], []],
    parameters: { ...request.parameters, excludedFolders: ["shared-must-not-leak"] } };
  assert.deepEqual(sourceBatchPaths(batch), paths);
  const calls = [];
  await runSourceBatch(batch, paths, async ({ parameters }) => { calls.push(parameters); return success; }, options());
  assert.deepEqual(calls.map((parameters) => parameters.inputPath), paths);
  assert.deepEqual(calls[0].excludedFolders, ["bonus"]);
  assert.deepEqual(calls[2].excludedFolders, []);
  assert.throws(() => sourceBatchPaths({ ...batch, parameters: { repairPaths: ["album/a.flac"] } }), /exactly one/);
  assert.deepEqual(sourceBatchPaths({ ...batch, inputPaths: [paths[0]], inputFolderExclusions: [[]],
    parameters: { repairPaths: ["album/a.flac"] } }), [paths[0]]);
});

test("catalog replacement approvals and backups apply only to their corresponding source", async () => {
  const replacement = { replaceCatalogs: [{ libraryId: "old", generation: 4 }],
    backupPath: path.resolve("replacement-backup.sqlite") };
  const batch = { operation: "catalog", inputLibraryIds: ["new", "other"],
    inputCatalogReplacements: [replacement, null], inputFolderExclusions: [["flac"], ["mp3"]],
    parameters: { profile: "standard" } };
  const calls = [];
  await runSourceBatch(batch, sourceBatchPaths(batch), async ({ parameters }) => {
    calls.push(parameters);
    return success;
  }, options());
  assert.deepEqual(calls[0].replaceCatalogs, replacement.replaceCatalogs);
  assert.equal(calls[0].backupPath, replacement.backupPath);
  assert.deepEqual(calls[0].excludedFolders, ["flac"]);
  assert.equal(calls[1].replaceCatalogs, undefined);
  assert.equal(calls[1].backupPath, undefined);
  assert.deepEqual(calls[1].excludedFolders, ["mp3"]);
  assert.throws(() => sourceBatchPaths({ ...batch, inputCatalogReplacements: [replacement] }), /per source/);
  assert.throws(() => sourceBatchPaths({ ...batch, inputCatalogReplacements: [replacement, replacement] }),
    /multiple sources/);
  assert.throws(() => sourceBatchPaths({ ...batch, inputCatalogReplacements: [replacement, {
    ...replacement, replaceCatalogs: [{ libraryId: "another-old", generation: 1 }],
  }] }), /separate backup file/);
});

test("folder exclusions follow source entries, including entries sharing a path", async () => {
  const batch = { ...request, inputPaths: [paths[0], paths[0]],
    inputFolderExclusions: [["first/outtakes"], ["second"]] };
  const calls = [];
  await runSourceBatch(batch, sourceBatchPaths(batch), async ({ parameters }) => {
    calls.push([parameters.inputPath, parameters.excludedFolders]);
    return success;
  }, options());
  assert.deepEqual(calls, [[paths[0], ["first/outtakes"]], [paths[0], ["second"]]]);
  assert.throws(() => sourceBatchPaths({ ...batch, inputFolderExclusions: [[]] }), /per source/);
});

test("repeated source entries are both previewed and executed in their selected order", async () => {
  const inputPaths = [paths[0], paths[0]];
  for (const mode of ["preview", "run"]) {
    const calls = [];
    const sources = [];
    const batch = { ...request, mode, inputPaths };
    const result = await runSourceBatch(batch, sourceBatchPaths(batch), async (value) => {
      calls.push(value.parameters.inputPath);
      return success;
    }, { ...options(), onSource: (source) => sources.push(source.index) });
    assert.deepEqual(calls, inputPaths);
    assert.deepEqual(sources, [1, 2]);
    assert.deepEqual(result.sourceBatch, { completed: 2, failed: 0, total: 2 });
  }
});

test("previews and runs process each selected source sequentially with the same options", async () => {
  for (const mode of ["preview", "run"]) {
    const calls = [];
    const sources = [];
    const events = [];
    let active = false;
    const result = await runSourceBatch({ ...request, mode }, paths, async (value, onEvent) => {
      assert.equal(active, false);
      active = true;
      calls.push(value);
      await new Promise((resolve) => setImmediate(resolve));
      onEvent({ type: "progress" });
      active = false;
      return success;
    }, { ...options(), onSource: (source) => sources.push(source), onEvent: (event, source) => events.push(source) });
    assert.deepEqual(calls.map((value) => value.parameters.inputPath), paths);
    assert.ok(calls.every((value) => value.mode === mode && value.parameters.target === "flac" &&
      value.parameters.configPath === "settings.json" && value.inputPaths === undefined));
    assert.deepEqual(events, sources);
    assert.deepEqual(result.sourceBatch, { completed: 3, failed: 0, total: 3 });
    assert.equal(result.status, "succeeded");
    for (const input of paths) assert.ok(result.stdout.includes(input));
  }
});

test("a failed source stops the batch and retains its diagnostics and previous logs", async () => {
  let calls = 0;
  const diagnostics = [{ code: "output", message: "Output exists" }];
  const result = await runSourceBatch(request, paths, async () => {
    return ++calls === 1 ? success : { ...success, status: "failed", exitCode: 3, diagnostics, stderr: "failure" };
  }, options());
  assert.equal(calls, 2);
  assert.equal(result.status, "failed");
  assert.equal(result.exitCode, 3);
  assert.deepEqual(result.diagnostics, diagnostics);
  assert.ok(result.stdout.includes(paths[0]) && result.stdout.includes(paths[1]));
  assert.equal(result.stderr, "failure");
  assert.deepEqual(result.sourceBatch, { completed: 1, failed: 0, total: 3 });
});

test("continueOnError conversion runs every source and reports sources with failed files", async () => {
  let calls = 0;
  const batch = { ...request, parameters: { ...request.parameters, continueOnError: true } };
  const result = await runSourceBatch(batch, paths, async () =>
    ++calls === 2 ? { ...success, status: "failed", exitCode: 1, stderr: "file failed" } : success, options());
  assert.equal(calls, 3);
  assert.equal(result.status, "failed");
  assert.equal(result.exitCode, 1);
  assert.deepEqual(result.sourceBatch, { completed: 2, failed: 1, total: 3 });
});

test("continueOnError catalog runs every collection after one completes with unreadable tracks", async () => {
  let calls = 0;
  const batch = { ...request, operation: "catalog", parameters: { ...request.parameters, continueOnError: true } };
  const result = await runSourceBatch(batch, paths, async () =>
    ++calls === 1 ? { ...success, status: "failed", exitCode: 1, stderr: "track failed" } : success, options());
  assert.equal(calls, 3);
  assert.equal(result.status, "failed");
  assert.deepEqual(result.sourceBatch, { completed: 2, failed: 1, total: 3 });
});

test("cancellation prevents subsequent sources even when the current source finished successfully", async () => {
  const controller = new AbortController();
  let calls = 0;
  const result = await runSourceBatch(request, paths, async () => {
    calls++;
    controller.abort();
    return success;
  }, options(controller));
  assert.equal(calls, 1);
  assert.equal(result.status, "cancelled");
  const beforeStart = await runSourceBatch(request, paths, () => assert.fail("Cancelled work started"), options(controller));
  assert.equal(beforeStart.status, "cancelled");
  assert.equal(beforeStart.sourceBatch.completed, 0);
});

test("a pause arriving at a source boundary prevents the next source from starting", async () => {
  const calls = [];
  const result = await runSourceBatch(request, paths, async (value) => {
    calls.push(value.parameters.inputPath);
    return success;
  }, { ...options(), shouldPause: () => calls.length === 1 });
  assert.deepEqual(calls, [paths[0]]);
  assert.equal(result.status, "paused");
  assert.deepEqual(result.sourceBatch, {
    completed: 1, failed: 0, total: paths.length, pausedBeforeNextSource: true,
  });
});

test("a queued pause after worker completion is observed before advancing the batch", async () => {
  const calls = [];
  let pausePending = false;
  const result = await runSourceBatch(request, paths, async (value) => {
    calls.push(value.parameters.inputPath);
    setImmediate(() => { pausePending = true; });
    return success;
  }, { ...options(), shouldPause: () => pausePending });
  assert.deepEqual(calls, [paths[0]]);
  assert.equal(result.status, "paused");
  assert.equal(result.sourceBatch.pausedBeforeNextSource, true);
});

test("a boundary pause after the final source does not label a completed batch paused", async () => {
  const result = await runSourceBatch(request, [paths[0]], async () => success, {
    ...options(), shouldPause: () => true,
  });
  assert.equal(result.status, "succeeded");
  assert.deepEqual(result.sourceBatch, { completed: 1, failed: 0, total: 1 });
});

test("launch/protocol failures name the failed source and retain raw diagnostics", async () => {
  const failure = new Error("Missing backend");
  failure.diagnostics = "raw protocol diagnostic";
  await assert.rejects(runSourceBatch(request, paths, async () => { throw failure; }, options()),
    (error) => error.message.includes(paths[0]) && error.diagnostics === failure.diagnostics);
});

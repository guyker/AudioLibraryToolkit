import test from "node:test";
import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import { PassThrough, Writable } from "node:stream";

import {
  WorkerClient,
  WorkerClientError,
  WORKER_PROTOCOL_VERSION,
  parseWorkerEvent,
} from "../dist/index.js";

test("parses a compatible ready event and its advertised operations", () => {
  const event = parseWorkerEvent(JSON.stringify({
    protocolVersion: WORKER_PROTOCOL_VERSION,
    requestId: "",
    type: "ready",
    capabilities: ["convert", "scan", "initializeDefaultConfig"],
  }));
  assert.equal(event.type, "ready");
  assert.deepEqual(event.capabilities, ["convert", "scan", "initializeDefaultConfig"]);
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
  for (const invalid of [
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

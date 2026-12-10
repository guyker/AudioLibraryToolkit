import assert from "node:assert/strict";
import { mkdtemp, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { test } from "node:test";
import {
  clearSessionActiveOperation,
  defaultSessionState,
  readSessionState,
  saveSessionNotifications,
  setSessionActiveOperation,
  validateSessionState,
} from "../desktop/session-state.mjs";

const connection = { backendPath: "C:\\Toolkit\\AudioLibraryToolkit.exe", configPath: "C:\\Music\\config.json" };

function taskError(id, message = "A task needs attention.") {
  return {
    id, kind: "taskError", owner: "catalog", createdAt: new Date().toISOString(),
    message, connection,
  };
}

test("session notifications survive reads and notification writes preserve the active-operation marker", async () => {
  const directory = await mkdtemp(path.join(tmpdir(), "desktop-session-state-"));
  const file = path.join(directory, "session-state.json");
  try {
    assert.deepEqual((await readSessionState(file)).state, defaultSessionState());
    await setSessionActiveOperation(file, {
      requestId: "request-1", operation: "catalog", owner: "catalog",
      startedAt: new Date().toISOString(), connection,
    });
    const notice = taskError("notice-1");
    await saveSessionNotifications(file, [notice]);
    assert.deepEqual((await readSessionState(file)).state, {
      version: 1,
      notifications: [notice],
      activeOperation: {
        requestId: "request-1", operation: "catalog", owner: "catalog",
        startedAt: (await readSessionState(file)).state.activeOperation.startedAt, connection,
      },
    });
    await clearSessionActiveOperation(file, "stale-request");
    assert.equal((await readSessionState(file)).state.activeOperation.requestId, "request-1");
    await clearSessionActiveOperation(file, "request-1");
    assert.equal((await readSessionState(file)).state.activeOperation, null);
    assert.equal(JSON.parse(await readFile(file, "utf8")).notifications[0].message, "A task needs attention.");
    assert.deepEqual((await readdir(directory)).filter((name) => name.endsWith(".tmp")), []);
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});

test("session state validates notification details and bounds retained history", () => {
  const notifications = Array.from({ length: 60 }, (_, index) => taskError(`notice-${index}`));
  const state = validateSessionState({ version: 1, notifications, activeOperation: null });
  assert.equal(state.notifications.length, 50);
  assert.equal(state.notifications[0].id, "notice-10");
  assert.throws(() => validateSessionState({
    version: 1, notifications: [taskError("invalid", "x".repeat(16_385))], activeOperation: null,
  }), /no longer than/);
  assert.throws(() => validateSessionState({
    version: 2, notifications: [], activeOperation: null,
  }), /version 1/);
});

test("corrupt session state is quarantined and returned as a non-blocking warning", async () => {
  const directory = await mkdtemp(path.join(tmpdir(), "desktop-session-state-"));
  const file = path.join(directory, "session-state.json");
  try {
    await writeFile(file, "{ broken", "utf8");
    const restored = await readSessionState(file);
    assert.deepEqual(restored.state, defaultSessionState());
    assert.match(restored.warning, /invalid/);
    const files = await readdir(directory);
    assert.equal(files.some((name) => name.startsWith("session-state.json.invalid-")), true);
    assert.equal(files.includes("session-state.json"), false);
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});

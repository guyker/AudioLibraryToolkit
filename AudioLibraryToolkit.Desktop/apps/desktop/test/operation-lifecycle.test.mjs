import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import test from "node:test";
import {
  createOperationShutdown,
  guardWindowClose,
  installAppWindowLifecycle,
} from "../desktop/operation-lifecycle.mjs";

test("shutdown pauses and waits for a pausable operation before stopping as fallback", async () => {
  let stopped = 0;
  const waits = [];
  const settle = createOperationShutdown({
    getActiveOperation: () => ({ requestId: "run", pausable: true }),
    requestPause: async () => true,
    stop: async () => { stopped++; },
    waitForCompletion: async (_id, timeout) => { waits.push(timeout); return waits.length > 1; },
    pauseTimeoutMs: 200,
    stopTimeoutMs: 50,
  });
  assert.equal(await settle(), true);
  assert.deepEqual(waits, [200, 50]);
  assert.equal(stopped, 1);
});

test("a successful pause avoids stopping the active worker", async () => {
  let stopped = 0;
  const settle = createOperationShutdown({
    getActiveOperation: () => ({ requestId: "run", pausable: true }),
    requestPause: async () => true,
    stop: async () => { stopped++; },
    waitForCompletion: async () => true,
  });
  assert.equal(await settle(), true);
  assert.equal(stopped, 0);
});

test("closing a window waits for the operation and retries close only after it is safe", async () => {
  const window = new EventEmitter();
  window.destroyed = false;
  window.isDestroyed = () => window.destroyed;
  window.close = () => {
    let prevented = false;
    window.emit("close", { preventDefault: () => { prevented = true; } });
    if (!prevented) {
      window.destroyed = true;
      window.emit("closed");
    }
    return !prevented;
  };
  let busy = true;
  let release;
  let failures = 0;
  guardWindowClose(window, {
    isBusy: () => busy,
    settle: () => new Promise((resolve) => { release = resolve; }),
    onFailure: () => { failures++; },
  });
  assert.equal(window.close(), false);
  assert.equal(window.destroyed, false);
  busy = false;
  release(true);
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(window.destroyed, true);
  assert.equal(failures, 0);
});

test("macOS activate recreates a closed main window without duplicating lifecycle listeners", () => {
  const app = new EventEmitter();
  let windows = 0;
  let created = 0;
  let quit = 0;
  app.quit = () => { quit++; };
  installAppWindowLifecycle(app, "darwin", () => windows, () => { windows++; created++; });
  app.emit("window-all-closed");
  assert.equal(quit, 0);
  app.emit("activate");
  app.emit("activate");
  assert.equal(created, 1);
  assert.equal(app.listenerCount("activate"), 1);
});

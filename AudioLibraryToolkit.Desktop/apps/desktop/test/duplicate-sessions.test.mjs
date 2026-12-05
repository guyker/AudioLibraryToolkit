import test from "node:test";
import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { createDuplicateSessionStore } from "../desktop/duplicate-sessions.mjs";

test("last completed duplicate report survives restart and stays scoped to backend, config and catalog", async () => {
  const directory = await mkdtemp(path.join(tmpdir(), "duplicate-sessions-"));
  const file = path.join(directory, "sessions.json");
  const context = { backendPath: path.join(directory, "toolkit"),
    configPath: "", catalogDirectory: path.join(directory, "catalog") };
  try {
    const store = createDuplicateSessionStore(file);
    assert.equal(await store.get(context), null);
    const first = await store.remember(context, path.join(directory, "first.json"));
    const restarted = createDuplicateSessionStore(file);
    assert.deepEqual(await restarted.get(context), first);
    for (const field of ["backendPath", "configPath", "catalogDirectory"])
      assert.equal(await restarted.get({ ...context, [field]: path.join(directory, field) }), null);
    const other = { ...context, catalogDirectory: path.join(directory, "second-catalog") };
    await store.remember(other, path.join(directory, "other.json"));
    const latest = await store.remember(context, path.join(directory, "latest.json"));
    assert.deepEqual(await restarted.get(context), latest);
    assert.equal((await restarted.get(other)).reportPath, path.join(directory, "other.json"));
    assert.equal(Object.keys(JSON.parse(await readFile(file, "utf8")).sessions).length, 2);
  } finally { await rm(directory, { recursive: true, force: true }); }
});

test("duplicate sessions are isolated by the selected catalog set and its content identity", async () => {
  const directory = await mkdtemp(path.join(tmpdir(), "duplicate-session-set-"));
  const file = path.join(directory, "sessions.json");
  const base = { backendPath: path.join(directory, "toolkit"), configPath: "" };
  const selectedSet = JSON.stringify({ collections: [
    { catalogPath: "C:\\catalog\\A", contentKey: "a1" },
    { catalogPath: "C:\\catalog\\D", contentKey: "d1" },
  ] });
  try {
    const store = createDuplicateSessionStore(file);
    const context = { ...base, catalogDirectory: selectedSet, catalogSetKey: selectedSet };
    const saved = await store.remember(context, path.join(directory, "set-report.json"));
    assert.deepEqual(await store.get(context), saved);
    assert.equal(await store.get({ ...context, catalogSetKey: `${selectedSet} changed` }), null);
    assert.equal(await store.get({
      ...context,
      catalogSetKey: JSON.stringify({ collections: [
        { catalogPath: "C:\\catalog\\A", contentKey: "a1" },
      ] }),
    }), null);
  } finally { await rm(directory, { recursive: true, force: true }); }
});

test("corrupt duplicate session preferences and invalid contexts fail explicitly", async () => {
  const directory = await mkdtemp(path.join(tmpdir(), "duplicate-sessions-invalid-"));
  const file = path.join(directory, "sessions.json");
  const context = { backendPath: "toolkit", configPath: "", catalogDirectory: "catalog" };
  try {
    const store = createDuplicateSessionStore(file);
    await assert.rejects(store.get({ ...context, catalogDirectory: "" }), /catalog identity/);
    for (const data of ["{", '{"version":2,"sessions":{}}',
      '{"version":1,"sessions":{"saved":{"reportPath":"relative","completedAt":"invalid"}}}']) {
      await writeFile(file, data);
      await assert.rejects(store.get(context));
      await assert.rejects(store.remember(context, "report.json"));
      assert.equal(await readFile(file, "utf8"), data);
    }
  } finally { await rm(directory, { recursive: true, force: true }); }
});

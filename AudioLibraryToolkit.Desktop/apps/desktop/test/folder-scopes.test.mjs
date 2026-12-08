import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { test } from "node:test";
import { readFolderScopes, saveFolderScope, validateFolderScopes } from "../desktop/folder-scopes.mjs";

test("folder exclusions persist separately and are restored on a later read", async () => {
  const directory = await mkdtemp(path.join(tmpdir(), "folder-scopes-"));
  const file = path.join(directory, "folder-scopes.json");
  const key = JSON.stringify(["config.json", "convert", "library-1", "C:\\music"]);
  try {
    assert.deepEqual(await readFolderScopes(file), { version: 1, scopes: {} });
    await saveFolderScope(file, key, ["Disc 1/Bonus", "Disc 1"]);
    assert.deepEqual(await readFolderScopes(file), {
      version: 1,
      scopes: { [key]: ["Disc 1", "Disc 1/Bonus"] },
    });
    assert.deepEqual(JSON.parse(await readFile(file, "utf8")), {
      version: 1,
      scopes: { [key]: ["Disc 1", "Disc 1/Bonus"] },
    });
    await saveFolderScope(file, key, []);
    assert.deepEqual(await readFolderScopes(file), { version: 1, scopes: {} });
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});

test("concurrent saves retain independent collection scopes", async () => {
  const directory = await mkdtemp(path.join(tmpdir(), "folder-scopes-"));
  const file = path.join(directory, "folder-scopes.json");
  const first = JSON.stringify(["config.json", "catalog", "library-1", "C:\\music\\one"]);
  const second = JSON.stringify(["config.json", "catalog", "library-2", "C:\\music\\two"]);
  try {
    await Promise.all([
      saveFolderScope(file, first, ["Album"]),
      saveFolderScope(file, second, ["Other"]),
    ]);
    assert.deepEqual((await readFolderScopes(file)).scopes, {
      [first]: ["Album"],
      [second]: ["Other"],
    });
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});

test("folder scopes reject absolute and parent-traversal exclusions", () => {
  const key = JSON.stringify(["", "repair", "repair", "C:\\music"]);
  for (const folder of ["/Album", "../outside", "Album/../outside", "Album\\Other"]) {
    assert.throws(() => validateFolderScopes({ version: 1, scopes: { [key]: [folder] } }),
      /relative folder paths/);
  }
});

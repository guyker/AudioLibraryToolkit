import assert from "node:assert/strict";
import test from "node:test";
import { mkdtemp, mkdir, rm, symlink } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { resolveSourcePaths, requireSeparateSourcePaths, catalogReplacementPlan } from "../desktop/source-selection.mjs";

test("source preflight rejects parent, repeated and missing roots without changing source folders", async () => {
  const root = await mkdtemp(path.join(tmpdir(), "catalog-overlap-"));
  try {
    const child = path.join(root, "child");
    const sibling = path.join(root, "sibling");
    await mkdir(child);
    await mkdir(sibling);
    await requireSeparateSourcePaths([child, sibling]);
    await assert.rejects(requireSeparateSourcePaths([root, child]), /overlap/);
    await assert.rejects(requireSeparateSourcePaths([child, child]), /overlap/);
    const alias = path.join(root, "alias");
    await symlink(child, alias, process.platform === "win32" ? "junction" : "dir");
    await assert.rejects(requireSeparateSourcePaths([alias, child]), /overlap/);
    const missing = path.join(root, "missing");
    const [result] = await resolveSourcePaths([missing]);
    assert.match(result.error, /Cannot check source folder/);
    await assert.rejects(requireSeparateSourcePaths([missing]), /Cannot check/);
  } finally {
    await rm(root, { recursive: true, force: true });
  }
});

test("replacement planning includes forgotten saved catalogs and canonical aliases but not configured-only rows", () => {
  const sources = [{ libraryId: "new", name: "Parent", sourcePath: "M:\\music",
    resolvedPath: "\\\\server\\share\\music" }];
  const saved = { libraryId: "old", sourcePath: "\\\\server\\share\\music\\flac",
    lifecycleState: "forgotten", generation: 3, conflicts: [] };
  const plan = catalogReplacementPlan(sources, [saved,
    { ...saved, libraryId: "configured", lifecycleState: "" },
    { ...saved, libraryId: "separate", sourcePath: "R:\\other" }]);
  assert.deepEqual(plan[0].collections, [saved]);
});

import { realpath, stat } from "node:fs/promises";
import { findSourcePathConflicts } from "./source-paths.mjs";

export async function resolveSourcePaths(paths) {
  if (!Array.isArray(paths) || paths.length > 10000 ||
      paths.some((value) => typeof value !== "string" || !value.trim()))
    throw new TypeError("Source folders must be non-empty paths.");
  return Promise.all([...new Set(paths)].map(async (path) => {
    try {
      const resolvedPath = await realpath(path);
      if (!(await stat(resolvedPath)).isDirectory()) throw new Error("The source is not a folder.");
      return { path, resolvedPath };
    } catch (error) {
      return { path, error: `Cannot check source folder "${path}": ${error.message}` };
    }
  }));
}

export async function requireSeparateSourcePaths(paths) {
  const resolved = await resolveSourcePaths(paths);
  const unavailable = resolved.find((entry) => entry.error);
  if (unavailable) throw new Error(unavailable.error);
  const byPath = new Map(resolved.map((entry) => [entry.path, entry]));
  const conflicts = findSourcePathConflicts(paths.map((path) => byPath.get(path)));
  if (conflicts.length) {
    const conflict = conflicts[0];
    const first = conflict.first ?? conflict.parent;
    const second = conflict.second ?? conflict.child;
    throw new Error(`Cannot process "${first.path}" and "${second.path}" together because their source folders overlap. Deselect one collection.`);
  }
  return paths.map((path) => byPath.get(path));
}

export function catalogReplacementPlan(sources, collections) {
  return sources.map((selected) => {
    const conflicts = collections.filter((entry) => entry.libraryId !== selected.libraryId &&
      entry.lifecycleState && (
        (entry.conflicts ?? []).some((conflict) => conflict.libraryId === selected.libraryId) ||
        findSourcePathConflicts([{ path: selected.sourcePath, resolvedPath: selected.resolvedPath },
          { path: entry.sourcePath }]).length > 0));
    return { libraryId: selected.libraryId, name: selected.name, sourcePath: selected.sourcePath, collections: conflicts };
  });
}

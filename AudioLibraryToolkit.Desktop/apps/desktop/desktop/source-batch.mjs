import path from "node:path";
import { findSourcePathConflicts } from "./source-paths.mjs";

export function sourceBatchPaths(request) {
  const hasPaths = request.inputPaths !== undefined;
  const hasLibraryIds = request.inputLibraryIds !== undefined;
  if (!hasPaths && !hasLibraryIds) return null;
  if (!["convert", "catalog"].includes(request.operation) || hasPaths && hasLibraryIds) {
    throw new TypeError("Source batches require conversion paths or catalog library IDs.");
  }
  const inputs = hasPaths ? request.inputPaths : request.inputLibraryIds;
  if (!Array.isArray(inputs) || inputs.length === 0 || inputs.some((input) =>
    typeof input !== "string" || !input.trim() || (hasPaths && !path.isAbsolute(input)) ||
    (hasLibraryIds && request.operation !== "catalog"))) {
    throw new TypeError(hasPaths
      ? "Source batches require conversion or cataloging and absolute source paths."
      : "Catalog source batches require non-empty library IDs.");
  }
  const exclusions = request.inputFolderExclusions;
  if (exclusions !== undefined && (!Array.isArray(exclusions) || exclusions.length !== inputs.length ||
      exclusions.some((folders) => !Array.isArray(folders) || folders.some((folder) => typeof folder !== "string")))) {
    throw new TypeError("Source batches require one folder exclusion list per source.");
  }
  const replacements = request.inputCatalogReplacements;
  if (request.parameters?.replaceCatalogs !== undefined)
    throw new TypeError("Source batches require replacement approval per source, not shared approvals.");
  if (replacements !== undefined && (request.operation !== "catalog" || !hasLibraryIds ||
      !Array.isArray(replacements) || replacements.length !== inputs.length ||
      replacements.some((entry) => entry !== null && (
        typeof entry !== "object" || !Array.isArray(entry.replaceCatalogs) || !entry.replaceCatalogs.length ||
        typeof entry.backupPath !== "string" || !path.isAbsolute(entry.backupPath) ||
        entry.replaceCatalogs.some((catalog) => !catalog || typeof catalog.libraryId !== "string" ||
          !catalog.libraryId.trim() || !Number.isSafeInteger(catalog.generation) || catalog.generation < 0))))) {
    throw new TypeError("Catalog replacement requires exact saved collection IDs, generations and a backup per source.");
  }
  if (replacements && replacements.some((entry, index) => entry && exclusions?.[index]?.length))
    throw new TypeError("Include all folders before replacing saved collections.");
  if (replacements && new Set(replacements.flatMap((entry) => entry?.replaceCatalogs.map((catalog) =>
    catalog.libraryId) ?? [])).size !== replacements.reduce((count, entry) =>
    count + (entry?.replaceCatalogs.length ?? 0), 0))
    throw new TypeError("A saved collection cannot be replaced by multiple sources in one batch.");
  if (replacements && findSourcePathConflicts(replacements.flatMap((entry) =>
    entry ? [{ path: entry.backupPath }] : [])).length)
    throw new TypeError("Choose a separate backup file for each replacing collection.");
  return [...inputs];
}

export async function runSourceBatch(request, paths, run, { signal, onSource, onEvent, shouldPause = () => false }) {
  let completed = 0;
  let failed = 0;
  let failure;
  // With continueOnError a source that finished with recorded file failures does not stop the batch.
  const continueAfterFailure = request.operation === "convert" && request.parameters?.continueOnError === true;
  let stdout = "";
  let stderr = "";
  let result;
  let pausedBeforeNextSource = false;
  for (const [index, inputPath] of paths.entries()) {
    if (signal.aborted) break;
    const source = { index: index + 1, total: paths.length, inputPath };
    onSource(source);
    try {
      result = await run({
        operation: request.operation,
        mode: request.mode,
        parameters: {
          ...request.parameters,
          ...(request.inputCatalogReplacements?.[index] ?? {}),
          inputPath,
          ...(request.inputFolderExclusions?.[index]?.length
            ? { excludedFolders: request.inputFolderExclusions[index] } : {}),
        },
      }, (event) => onEvent(event, source));
    } catch (error) {
      const failure = new Error(`Source ${source.index}/${source.total} (${inputPath}): ${
        error instanceof Error ? error.message : String(error)}`, { cause: error });
      if (error && typeof error === "object" && "diagnostics" in error) failure.diagnostics = error.diagnostics;
      throw failure;
    }
    stdout = (stdout + `\nSource ${source.index}/${source.total}: ${inputPath}\n` + result.stdout).slice(-200_000);
    stderr = (stderr + result.stderr).slice(-200_000);
    await new Promise((resolve) => setImmediate(resolve));
    if (result.status === "succeeded") {
      completed++;
      if (index < paths.length - 1 && !signal.aborted && shouldPause()) {
        pausedBeforeNextSource = true;
        result = { ...result, status: "paused" };
        break;
      }
      continue;
    }
    if (continueAfterFailure && result.status === "failed" && typeof result.exitCode === "number") {
      failed++;
      failure = result;
      if (index < paths.length - 1 && !signal.aborted && shouldPause()) {
        pausedBeforeNextSource = true;
        result = { ...result, status: "paused" };
        break;
      }
      continue;
    }
    break;
  }
  const final = result?.status === "succeeded" && failure ? failure : result;
  return {
    ...final,
    requestId: request.requestId,
    status: signal.aborted ? "cancelled" : final?.status,
    exitCode: final?.exitCode ?? null,
    stdout, stderr,
    sourceBatch: {
      completed, failed, total: paths.length,
      ...(pausedBeforeNextSource ? { pausedBeforeNextSource: true } : {}),
    },
  };
}

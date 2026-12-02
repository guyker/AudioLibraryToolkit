import path from "node:path";

export function sourceBatchPaths(request) {
  if (request.inputPaths === undefined) return null;
  if (!["convert", "scan"].includes(request.operation) || !Array.isArray(request.inputPaths) ||
      request.inputPaths.length === 0 || request.inputPaths.some((input) =>
        typeof input !== "string" || !input.trim() || !path.isAbsolute(input))) {
    throw new TypeError("Source batches require conversion or scan and absolute source paths.");
  }
  return [...new Set(request.inputPaths)];
}

export async function runSourceBatch(request, paths, run, { signal, onSource, onEvent }) {
  let completed = 0;
  let stdout = "";
  let stderr = "";
  let result;
  for (const [index, inputPath] of paths.entries()) {
    if (signal.aborted) break;
    const source = { index: index + 1, total: paths.length, inputPath };
    onSource(source);
    try {
      result = await run({
        operation: request.operation,
        mode: request.mode,
        parameters: { ...request.parameters, inputPath },
      }, (event) => onEvent(event, source));
    } catch (error) {
      const failure = new Error(`Source ${source.index}/${source.total} (${inputPath}): ${
        error instanceof Error ? error.message : String(error)}`, { cause: error });
      if (error && typeof error === "object" && "diagnostics" in error) failure.diagnostics = error.diagnostics;
      throw failure;
    }
    stdout = (stdout + `\nSource ${source.index}/${source.total}: ${inputPath}\n` + result.stdout).slice(-200_000);
    stderr = (stderr + result.stderr).slice(-200_000);
    if (result.status !== "succeeded") break;
    completed++;
  }
  return {
    ...result,
    requestId: request.requestId,
    status: signal.aborted ? "cancelled" : result.status,
    exitCode: result?.exitCode ?? null,
    stdout, stderr,
    sourceBatch: { completed, total: paths.length },
  };
}

export function formatProgressTime(milliseconds) {
  const seconds = Math.floor(milliseconds / 1000);
  if (seconds < 60) return `${seconds}s`;
  if (seconds < 3600) return `${Math.floor(seconds / 60)}m ${seconds % 60}s`;
  return `${Math.floor(seconds / 3600)}h ${Math.floor(seconds % 3600 / 60)}m`;
}

export function progressPresentation(progress, state, message, operation, elapsedMs, structuredAvailable) {
  const running = state === "running";
  const percent = state === "succeeded" ? 100
    : progress ? Math.floor(progress.overallFraction * 100 + Number.EPSILON * 100) : structuredAvailable ? 0 : null;
  const summary = running && progress
    ? `${progress.label}: ${progress.completed}${progress.total === null ? "" : `/${progress.total}`} ${progress.unit}`
    : message;
  const item = running ? progress?.item : undefined;
  const conversionExecution = progress?.phase === "conversion.execution";
  const filename = item?.path.split(/[\\/]/).at(-1) || "";
  const detail = item
    ? `${item.stage}${item.index === undefined ? "" : ` | Track ${item.index}${item.total === undefined ? "" : `/${item.total}`}`}`
    : running && progress ? (!conversionExecution && progress.detail) || (progress.state === "finished" ? "Finishing stage" : "Working")
      : running && structuredAvailable === false ? "Structured progress unavailable with this backend"
        : running ? "Waiting for progress details" : "View logs for full operation details";
  return {
    operation,
    percent,
    summary,
    detail,
    filename,
    fullDetail: item ? [detail, item.path, !conversionExecution && progress.detail].filter(Boolean).join(" | ") : detail,
    elapsed: formatProgressTime(elapsedMs),
    eta: running && progress?.etaMs !== null && progress?.etaMs !== undefined
      ? formatProgressTime(progress.etaMs) : null,
  };
}

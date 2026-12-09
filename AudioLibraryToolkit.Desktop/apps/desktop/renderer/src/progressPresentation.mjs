export function formatProgressTime(milliseconds) {
  const seconds = Math.floor(milliseconds / 1000);
  if (seconds < 60) return `${seconds}s`;
  if (seconds < 3600) return `${Math.floor(seconds / 60)}m ${seconds % 60}s`;
  return `${Math.floor(seconds / 3600)}h ${Math.floor(seconds % 3600 / 60)}m`;
}

export const LONG_ITEM_MS = 5000;

// Remembers when the displayed item first appeared, in worker phase time, so a sub-bar is shown only for
// repair or conversion files that stay active long enough to be worth tracking.
export function trackProgressItem(previous, progress) {
  const item = progress?.item;
  if (!item) return null;
  const key = `${progress.phaseId}\u0000${item.path}`;
  return previous?.key === key ? previous : { key, since: progress.phaseElapsedMs };
}

export function progressPresentation(progress, state, message, operation, elapsedMs, structuredAvailable, itemClock = null) {
  const running = state === "running";
  const preparingScan = running && progress?.phase === "scan.preparation" &&
    progress.total === null && progress.completed === 0;
  const percent = state === "succeeded" ? 100
    : running && (!progress || (preparingScan && progress.overallFraction === 0)) ? null
    : progress ? Math.floor(progress.overallFraction * 100 + Number.EPSILON * 100) : structuredAvailable ? 0 : null;
  const pausePending = running && typeof message === "string" &&
    (message.startsWith("Pausing") || message.startsWith("Pause queued"));
  const estimated = running && progress?.total === null && Number.isFinite(progress?.estimatedFraction);
  const summary = pausePending ? message : preparingScan ? "Preparing catalog scan…" : running && progress
    ? `${progress.label}: ${progress.completed}${progress.total === null ? "" : `/${progress.total}`} ${progress.unit}` +
      (estimated ? ` (~${Math.floor(progress.estimatedFraction * 100)}% estimated)` : "")
    : message;
  const item = running ? progress?.item : undefined;
  const conversionExecution = progress?.phase === "conversion.execution";
  const filename = item?.path.split(/[\\/]/).at(-1) || "";
  const longItem = Boolean(item && (progress.phase.startsWith("repair.") || conversionExecution) &&
    Number.isFinite(item.fraction) &&
    itemClock?.key === `${progress.phaseId}\u0000${item.path}` &&
    progress.phaseElapsedMs - itemClock.since >= LONG_ITEM_MS);
  const itemPercent = longItem ? Math.min(100, Math.max(0, Math.floor(item.fraction * 100))) : null;
  const detail = item
    ? `${item.stage}${item.index === undefined ? "" : ` | Track ${item.index}${item.total === undefined ? "" : `/${item.total}`}`}`
    : preparingScan ? "Loading saved records. Large collections may take several minutes."
      : running && progress ? (!conversionExecution && progress.detail) || (progress.state === "finished" ? "Finishing stage" : "Working")
      : running && structuredAvailable === false ? "Structured progress unavailable with this backend"
        : running ? "Waiting for progress details" : "View logs for full operation details";
  return {
    operation,
    percent,
    summary,
    detail,
    filename,
    itemPercent,
    fullDetail: item ? [detail, itemPercent === null ? "" : `${itemPercent}% of file`, item.path,
      !conversionExecution && progress.detail].filter(Boolean).join(" | ") : detail,
    elapsed: formatProgressTime(elapsedMs),
    eta: running && progress?.etaMs !== null && progress?.etaMs !== undefined
      ? `${estimated ? "~" : ""}${formatProgressTime(progress.etaMs)}` : null,
  };
}

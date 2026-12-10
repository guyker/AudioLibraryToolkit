import { useEffect, useState } from "react";
import type { CatalogFailure, CatalogFailuresRecord, DatabaseRecord } from "@audio-library/worker-client";

const shownFailures = 200;

function errorText(error: unknown) {
  return error instanceof Error ? error.message : String(error);
}

/**
 * Lists tracks that the latest catalog run of each selected collection could not read (error policy
 * "continue"), and prepares a quick rescan that re-reads them. Nothing is shown when there are none.
 */
export function CatalogFailuresPanel({ libraryIds, supported, busy, refreshKey, onRetry, onRepair }: {
  libraryIds: string[];
  supported: boolean;
  busy: boolean;
  /** Reloads when this changes, for example after a run finishes. */
  refreshKey: string;
  onRetry: (libraryIds: string[]) => void;
  onRepair?: (record: CatalogFailuresRecord, failures: CatalogFailure[], album: boolean) => void;
}) {
  const [records, setRecords] = useState<CatalogFailuresRecord[]>([]);
  const [message, setMessage] = useState("");
  const [prepared, setPrepared] = useState(false);
  const idsKey = JSON.stringify(libraryIds);

  useEffect(() => {
    if (busy) setPrepared(false);
    if (!supported || busy || libraryIds.length === 0) {
      setRecords([]);
      setMessage("");
      return;
    }
    let current = true;
    void window.audioLibrary.runDatabaseAction(crypto.randomUUID(), { action: "catalogFailures", libraryIds })
      .then((result) => {
        if (!current || result.canceled) return;
        setRecords(result.records.filter((record: DatabaseRecord): record is CatalogFailuresRecord =>
          record.type === "catalogFailures" && record.failed > 0));
        setMessage("");
      })
      .catch((error: unknown) => {
        if (!current) return;
        setRecords([]);
        const text = errorText(error);
        // Before the first catalog, or when a selected collection was never saved, there is nothing to review.
        setMessage(/No catalog database|No saved collection/i.test(text) ? "" :
          `Could not load unreadable tracks: ${text}`);
      });
    return () => { current = false; };
  }, [idsKey, supported, busy, refreshKey]);

  if (message) return <p className="field-note" role="status">{message}</p>;
  if (records.length === 0) return null;
  const total = records.reduce((sum, record) => sum + record.failed, 0);
  return (
    <section className="catalog-failures" aria-label="Tracks that could not be read">
      <div className="catalog-failures-head">
        <div>
          <h3>Tracks that could not be read</h3>
          <p>
            {total.toLocaleString()} {total === 1 ? "track" : "tracks"} in {records.length.toLocaleString()}
            {" "}{records.length === 1 ? "collection" : "collections"} could not be read by the latest catalog run.
            {" "}Their previous records, when there are any, are kept. Fix or replace the files, then retry: a quick
            {" "}rescan re-reads them and anything new or changed.
          </p>
        </div>
        <button className="quiet-button compact-button" type="button" disabled={busy}
          title="Selects these collections with Quick rescan and the record-failures policy. Review and run when ready."
          onClick={() => { onRetry(records.map((record) => record.libraryId)); setPrepared(true); }}>
          Retry unreadable tracks…
        </button>
      </div>
      {prepared && (
        <p className="field-note" role="status">
          Ready to retry: only these collections are selected, with Quick rescan and failures recorded. Start the catalog run when ready.
        </p>
      )}
      {records.map((record) => (
        <details key={record.libraryId} className="catalog-failures-collection">
          <summary>
            <strong>{record.name}</strong>
            <span>{record.failed.toLocaleString()} {record.failed === 1 ? "track" : "tracks"}</span>
          </summary>
          {onRepair && record.failures.some((failure) => /\.(flac|mp3)$/i.test(failure.path)) && (
            <button type="button" className="quiet-button compact-button" disabled={busy}
              onClick={() => onRepair(record, record.failures.filter((failure) => /\.(flac|mp3)$/i.test(failure.path)), false)}>
              Quick repair failed tracks…
            </button>
          )}
          <ul>
            {record.failures.slice(0, shownFailures).map((failure) => (
              <li key={failure.path}>
                <code title={failure.path}>{failure.path}</code>
                <span>{failure.message || failure.code}</span>
                <small>
                  {failure.attempts > 1 ? `Failed in ${failure.attempts} runs` : "Failed once"}
                  {failure.hasPreviousRecord ? "; previous record kept" : "; not in the catalog yet"}
                </small>
                {onRepair && /\.(flac|mp3)$/i.test(failure.path) && (
                  <div className="unfinished-actions">
                    <button type="button" className="quiet-button compact-button" disabled={busy}
                      onClick={() => onRepair(record, [failure], false)}>Quick repair this track…</button>
                    {failure.path.includes("/") && <button type="button" className="quiet-button compact-button" disabled={busy}
                      onClick={() => onRepair(record, [failure], true)}>Inspect this album for repair…</button>}
                  </div>
                )}
              </li>
            ))}
          </ul>
          {(record.truncated || record.failures.length > shownFailures) && (
            <p className="field-note">Only the first {Math.min(shownFailures, record.failures.length)} tracks are shown.</p>
          )}
        </details>
      ))}
    </section>
  );
}

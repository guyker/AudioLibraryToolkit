import { useCallback, useEffect, useState } from "react";
import { createPortal } from "react-dom";
import type {
  CatalogCollection,
  CatalogPruneRecord,
  CatalogStatisticsRecord,
  DatabaseInfoRecord,
  DatabaseRecord,
  MissingFilesRecord,
  WorkerProgressSnapshot,
} from "@audio-library/worker-client";
import type { DatabaseActionRequest } from "./bridge";
import { ActionIcon } from "./ActionIcon";

export type DatabaseTab = "overview" | "collections" | "export" | "maintenance";

export const databaseTabs: { tab: DatabaseTab; label: string }[] = [
  { tab: "overview", label: "Overview" },
  { tab: "collections", label: "Collections" },
  { tab: "export", label: "Export" },
  { tab: "maintenance", label: "Maintenance" },
];

function errorText(error: unknown) {
  return error instanceof Error ? error.message : String(error);
}

/** Runs one action; `null` means the user dismissed a required dialog. */
async function runDatabaseAction(request: DatabaseActionRequest,
  onProgress?: (progress: WorkerProgressSnapshot) => void): Promise<DatabaseRecord[] | null> {
  const result = await window.audioLibrary.runDatabaseAction(crypto.randomUUID(), request, onProgress);
  return result.canceled ? null : result.records;
}

function recordOf<T extends DatabaseRecord["type"]>(records: DatabaseRecord[], type: T) {
  return records.find((record) => record.type === type) as Extract<DatabaseRecord, { type: T }> | undefined;
}

export function formatBytes(bytes: number) {
  if (!Number.isFinite(bytes) || bytes < 1024) return `${Math.max(0, Math.round(bytes || 0))} B`;
  const units = ["KB", "MB", "GB", "TB"];
  let value = bytes / 1024;
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) { value /= 1024; unit += 1; }
  return `${value.toFixed(value >= 100 ? 0 : 1)} ${units[unit]}`;
}

export function formatDuration(seconds: number) {
  const total = Math.max(0, Math.round(seconds || 0));
  const hours = Math.floor(total / 3600);
  const minutes = Math.floor((total % 3600) / 60);
  return hours >= 24 ? `${Math.floor(hours / 24)} d ${hours % 24} h` : `${hours} h ${minutes} min`;
}

function topEntries(values: Record<string, number> | undefined, limit = 8) {
  return Object.entries(values ?? {}).sort((left, right) => right[1] - left[1]).slice(0, limit);
}

function Distribution({ title, values, suffix = "" }:
  { title: string; values: Record<string, number> | undefined; suffix?: string }) {
  const entries = topEntries(values);
  return (
    <div className="database-distribution">
      <h4>{title}</h4>
      {entries.length === 0 ? <p className="field-note">None recorded.</p> : (
        <dl>
          {entries.map(([key, count]) => (
            <div key={key}><dt>{key || "unknown"}{suffix}</dt><dd>{count.toLocaleString()}</dd></div>
          ))}
        </dl>
      )}
    </div>
  );
}

interface CommonProps {
  supported: boolean | null;
  /** True while another operation runs; mutating actions are disabled. */
  busy: boolean;
}

function UnsupportedNote({ supported }: { supported: boolean | null }) {
  return supported === false
    ? <p className="field-note" role="status">Update the AudioLibraryToolkit backend to use database tools.</p>
    : null;
}

export function DatabaseOverview({ supported, busy, collections, actionBar, onOpenCollections }: CommonProps & {
  collections: CatalogCollection[];
  actionBar: HTMLElement | null;
  onOpenCollections: () => void;
}) {
  const [info, setInfo] = useState<DatabaseInfoRecord | null>(null);
  const [statistics, setStatistics] = useState<CatalogStatisticsRecord | null>(null);
  const [loading, setLoading] = useState(false);
  const [working, setWorking] = useState("");
  const [message, setMessage] = useState("");

  const load = useCallback(async () => {
    if (supported === false) return;
    setLoading(true);
    setMessage("");
    try {
      const [infoRecords, statisticsRecords] = await Promise.all([
        runDatabaseAction({ action: "databaseInfo" }),
        runDatabaseAction({ action: "catalogStatistics" }),
      ]);
      setInfo(infoRecords ? recordOf(infoRecords, "databaseInfo") ?? null : null);
      setStatistics(statisticsRecords ? recordOf(statisticsRecords, "catalogStatistics") ?? null : null);
    } catch (error) {
      setMessage(errorText(error));
    } finally {
      setLoading(false);
    }
  }, [supported]);

  useEffect(() => { void load(); }, [load]);

  async function checkIntegrity() {
    setWorking("check");
    setMessage("");
    try {
      const records = await runDatabaseAction({ action: "checkDatabase" });
      if (records) setMessage(recordOf(records, "databaseCheck")?.ok
        ? "Integrity check passed: the database structure and references are consistent."
        : "Integrity check did not report success. View logs for details.");
    } catch (error) {
      setMessage(`Integrity check failed: ${errorText(error)}`);
    } finally {
      setWorking("");
    }
  }

  async function backUp() {
    setWorking("backup");
    setMessage("");
    try {
      const records = await runDatabaseAction({ action: "backupDatabase" });
      const backup = records ? recordOf(records, "databaseBackup") : undefined;
      if (backup) setMessage(`Verified backup saved to ${backup.backupPath}.`);
    } catch (error) {
      setMessage(`Backup failed: ${errorText(error)}`);
    } finally {
      setWorking("");
    }
  }

  const saved = collections.filter((collection) => collection.lifecycleState !== "");
  const notInSettings = saved.filter((collection) => collection.configuredState === "not-configured").length;
  const withConflicts = collections.filter((collection) => collection.conflicts.length > 0).length;
  const missingTags = topEntries(statistics?.missingTags, 6);

  return (
    <section className="database-panel" aria-label="Database overview">
      <UnsupportedNote supported={supported} />
      <div className="catalog-manager-toolbar">
        <button className="quiet-button compact-button" type="button"
          disabled={working !== "" || supported === false} aria-busy={working === "check"} onClick={() => void checkIntegrity()}
          title="Runs SQLite integrity and foreign-key checks. Read-only.">
          {working === "check" ? "Checking…" : "Check integrity"}
        </button>
        <button className="quiet-button compact-button" type="button"
          disabled={working !== "" || busy || supported === false} aria-busy={working === "backup"} onClick={() => void backUp()}
          title="Writes a verified copy of the database to a location you choose.">
          {working === "backup" ? "Backing up…" : "Back up now…"}
        </button>
      </div>
      {actionBar && createPortal(<>
        <span className="page-action-summary" role="status">
          {loading && !message ? "Loading database information…" : message || "Database overview"}
        </span>
        <button className="quiet-button" type="button" disabled={loading || supported === false}
          title="Refresh database information without scanning source files"
          onClick={() => void load()}><ActionIcon name="refresh" />Refresh</button>
      </>, actionBar)}

      {(notInSettings > 0 || withConflicts > 0) && (
        <div className="database-attention" role="note">
          <strong>Needs attention</strong>
          {notInSettings > 0 && <span>{notInSettings} saved collection{notInSettings === 1 ? " is" : "s are"} not in
            Settings and may block overlapping sources.</span>}
          {withConflicts > 0 && <span>{withConflicts} collection{withConflicts === 1 ? " overlaps" : "s overlap"} another
            root.</span>}
          <button className="quiet-button compact-button" type="button" onClick={onOpenCollections}>
            Review collections
          </button>
        </div>
      )}

      {info && info.exists === false && (
        <div className="database-summary">
          <p className="field-note">
            No catalog database yet. Build a catalog in Catalog library to create it at{" "}
            <code title={info.databasePath}>{info.databasePath}</code>.
          </p>
        </div>
      )}

      {info && info.exists !== false && (
        <div className="database-summary">
          <dl className="catalog-manager-facts">
            <div><dt>Collections</dt><dd>{info.activeCollections.toLocaleString()} active
              {info.forgottenCollections > 0 ? ` · ${info.forgottenCollections.toLocaleString()} excluded` : ""}</dd></div>
            <div><dt>Albums</dt><dd>{info.currentAlbums.toLocaleString()}</dd></div>
            <div><dt>Tracks</dt><dd>{info.currentFiles.toLocaleString()}</dd></div>
            <div><dt>Scan runs</dt><dd>{info.runs.toLocaleString()}</dd></div>
            <div><dt>Removed history</dt><dd>{info.removedAlbums.toLocaleString()} albums ·
              {" "}{info.removedFiles.toLocaleString()} tracks</dd></div>
          </dl>
          <dl className="catalog-manager-facts">
            <div><dt>File</dt><dd><code title={info.databasePath}>{info.databasePath}</code></dd></div>
            <div><dt>Size</dt><dd>{formatBytes(info.fileBytes)}{info.walBytes > 0 ? ` + ${formatBytes(info.walBytes)} WAL` : ""}</dd></div>
            <div><dt>Reclaimable</dt><dd>{formatBytes(info.freelistCount * info.pageSize)}</dd></div>
            <div><dt>Schema</dt><dd>v{info.schemaVersion} · SQLite {info.sqliteVersion}</dd></div>
            <div><dt>Created</dt><dd>{info.createdUtc || "Unknown"}</dd></div>
          </dl>
          <p className="field-note">The database file is chosen in Settings › Library &amp; paths.</p>
        </div>
      )}

      {statistics && info?.exists !== false && (
        <div className="database-statistics">
          <div className="section-heading">
            <h2>Library statistics</h2>
            <p>
              {statistics.albums.toLocaleString()} albums · {statistics.files.toLocaleString()} tracks ·
              {" "}{formatBytes(statistics.totalBytes)} · {formatDuration(statistics.totalDurationSeconds)}
            </p>
          </div>
          <div className="database-distributions">
            <Distribution title="Formats" values={statistics.formats} />
            <Distribution title="Sample rates" values={statistics.sampleRates} suffix=" Hz" />
            <Distribution title="Bit depths" values={statistics.bitDepths} suffix="-bit" />
            <Distribution title="Channels" values={statistics.channels} />
            <Distribution title="Finding severity" values={statistics.findingSeverities} />
            <Distribution title="Top findings" values={statistics.findingCodes} />
          </div>
          {missingTags.length > 0 && (
            <p className="field-note">
              Tracks missing key tags: {missingTags.map(([tag, count]) => `${tag} ${count.toLocaleString()}`).join(" · ")}
            </p>
          )}
        </div>
      )}
    </section>
  );
}

export function DatabaseMaintenance({ supported, busy, actionBar, onChanged }: CommonProps & {
  actionBar: HTMLElement | null;
  onChanged: () => void;
}) {
  const [working, setWorking] = useState("");
  const [message, setMessage] = useState("");

  async function optimize() {
    if (!window.confirm(
      "Optimize the catalog database?\n\nThis refreshes query statistics and compacts the file (VACUUM). " +
      "It needs free disk space about the size of the database and cannot run while a catalog job is active."))
      return;
    setWorking("optimize");
    setMessage("");
    try {
      const records = await runDatabaseAction({ action: "optimizeDatabase" });
      const result = records ? recordOf(records, "databaseOptimized") : undefined;
      if (result) setMessage(`Optimized: ${formatBytes(result.bytesBefore)} → ${formatBytes(result.bytesAfter)}.`);
    } catch (error) {
      setMessage(`Optimize failed: ${errorText(error)}`);
    } finally {
      setWorking("");
    }
  }

  async function restore() {
    if (!window.confirm(
      "Replace the current catalog database with a backup?\n\n" +
      "You will choose the backup file, then a location for a safety copy of the current database. " +
      "The backup is checked before it replaces the database. Scans saved after that backup will be lost " +
      "unless you restore the safety copy."))
      return;
    setWorking("restore");
    setMessage("");
    try {
      const records = await runDatabaseAction({ action: "restoreDatabase" });
      const result = records ? recordOf(records, "databaseRestored") : undefined;
      if (result) {
        setMessage(`Restored from ${result.restoredFrom}. The previous database was saved to ${result.backupPath}.`);
        onChanged();
      }
    } catch (error) {
      setMessage(`Restore failed: ${errorText(error)}`);
    } finally {
      setWorking("");
    }
  }

  const disabled = working !== "" || busy || supported === false;
  return (
    <section className="database-panel" aria-label="Database maintenance">
      <UnsupportedNote supported={supported} />
      {busy && <p className="field-note">Maintenance is unavailable while an operation is running.</p>}
      <div className="database-maintenance-list">
        <article className="catalog-manager-card">
          <div className="catalog-manager-card-head">
            <div>
              <h3>Optimize and compact</h3>
              <p className="field-note">Refreshes query statistics and reclaims free pages. Saved data is unchanged.</p>
            </div>
          </div>
        </article>
        <article className="catalog-manager-card">
          <div className="catalog-manager-card-head">
            <div>
              <h3>Restore from backup</h3>
              <p className="field-note">Validates a backup and swaps it in after saving a safety copy of the current database.</p>
            </div>
            <button className="quiet-button compact-button danger-text" type="button" disabled={disabled}
              aria-busy={working === "restore"}
              onClick={() => void restore()}>{working === "restore" ? "Restoring…" : "Restore…"}</button>
          </div>
        </article>
      </div>
      {actionBar && createPortal(<>
        <span className="page-action-summary" role="status">{message || "Database maintenance"}</span>
        <button className="quiet-button" type="button" disabled={disabled} aria-busy={working === "optimize"}
          onClick={() => void optimize()}>{working === "optimize" ? "Optimizing…" : "Optimize…"}</button>
      </>, actionBar)}
      <p className="safety-note">
        Database tools change only the catalog database and the backup files you choose. Source folders are never modified.
      </p>
    </section>
  );
}

export function CollectionDatabaseActions({ collection, supported, busy, onChanged, onRelocated, onRescan }:
  CommonProps & {
    collection: CatalogCollection;
    onChanged: () => void;
    onRelocated: (libraryId: string, sourcePath: string) => Promise<string>;
    onRescan?: (deep: boolean) => void;
  }) {
  const [working, setWorking] = useState("");
  const [message, setMessage] = useState("");
  const [missing, setMissing] = useState<MissingFilesRecord | null>(null);
  const [pruneEstimate, setPruneEstimate] = useState<CatalogPruneRecord | null>(null);
  const [progress, setProgress] = useState("");

  async function findMissing() {
    setWorking("missing");
    setMessage("");
    setMissing(null);
    try {
      const records = await runDatabaseAction({ action: "missingFiles", libraryIds: [collection.libraryId] },
        (snapshot) => setProgress(`${snapshot.completed.toLocaleString()}${snapshot.total === null ? "" :
          ` / ${snapshot.total.toLocaleString()}`} ${snapshot.unit}`));
      setMissing(records ? recordOf(records, "missingFiles") ?? null : null);
    } catch (error) {
      setMessage(`Missing-file check failed: ${errorText(error)}`);
    } finally {
      setWorking("");
      setProgress("");
    }
  }

  async function relocate() {
    if (!window.confirm(
      `Move "${collection.name}" to a new source folder?\n\nCurrent: ${collection.sourcePath}\n\n` +
      "Use this after moving or renaming the folder. Saved records keep their history; the new folder must not " +
      "overlap another collection. The Settings entry is updated to the new folder."))
      return;
    setWorking("relocate");
    setMessage("");
    try {
      const records = await runDatabaseAction({
        action: "relocateCatalog", libraryId: collection.libraryId, generation: String(collection.generation),
      });
      const result = records ? recordOf(records, "catalogRelocated") : undefined;
      if (result) {
        const settingsNote = await onRelocated(result.libraryId, result.sourcePath);
        setMessage(`Moved to ${result.sourcePath}. ${settingsNote}`.trim());
        onChanged();
      }
    } catch (error) {
      setMessage(`Relocate failed: ${errorText(error)}`);
    } finally {
      setWorking("");
    }
  }

  async function previewPrune() {
    setWorking("prune");
    setMessage("");
    setPruneEstimate(null);
    try {
      const records = await runDatabaseAction({
        action: "pruneCatalog", libraryId: collection.libraryId, generation: String(collection.generation),
        preview: true,
      });
      const estimate = records ? recordOf(records, "catalogPrune") ?? null : null;
      setPruneEstimate(estimate);
      if (estimate && estimate.files + estimate.albums + estimate.runs === 0)
        setMessage("Nothing to prune: there is no removed-item history or unused scan history.");
    } catch (error) {
      setMessage(`Prune preview failed: ${errorText(error)}`);
    } finally {
      setWorking("");
    }
  }

  async function applyPrune() {
    if (!pruneEstimate) return;
    if (!window.confirm(
      `Permanently prune history for "${collection.name}"?\n\n` +
      `Removed tracks: ${pruneEstimate.files} · Removed albums: ${pruneEstimate.albums} · ` +
      `Unused scan runs: ${pruneEstimate.runs}\n\nA verified backup is required first. Current tracks are kept. ` +
      "Older exports that reference pruned scan runs can no longer be verified against this database."))
      return;
    setWorking("prune");
    setMessage("");
    try {
      const records = await runDatabaseAction({
        action: "pruneCatalog", libraryId: collection.libraryId, generation: String(pruneEstimate.generation),
      });
      const result = records ? recordOf(records, "catalogPrune") : undefined;
      if (result) {
        setPruneEstimate(null);
        setMessage(`Pruned ${result.files} tracks, ${result.albums} albums and ${result.runs} scan runs. ` +
          `Backup: ${result.backupPath ?? "saved"}.`);
        onChanged();
      }
    } catch (error) {
      setMessage(`Prune failed: ${errorText(error)}`);
    } finally {
      setWorking("");
    }
  }

  const disabled = working !== "" || supported !== true;
  return (
    <div className="collection-database-actions">
      <div className="catalog-manager-actions">
        <button className="quiet-button compact-button" type="button" disabled={disabled}
          title="Checks whether saved tracks still exist in the source folder. Read-only."
          aria-busy={working === "missing"}
          onClick={() => void findMissing()}>
          {working === "missing" ? `Checking files… ${progress}` : "Find missing files"}
        </button>
        <button className="quiet-button compact-button" type="button" disabled={disabled || busy}
          aria-busy={working === "relocate"}
          onClick={() => void relocate()}>{working === "relocate" ? "Moving…" : "Change source folder…"}</button>
        <button className="quiet-button compact-button" type="button" disabled={disabled || busy}
          title="Shows how much removed-item and unused scan history can be pruned."
          aria-busy={working === "prune" && !pruneEstimate}
          onClick={() => void previewPrune()}>{working === "prune" && !pruneEstimate ? "Checking…" : "Prune history…"}</button>
        {onRescan && (
          <>
            <button className="quiet-button compact-button" type="button" disabled={busy} onClick={() => onRescan(false)}
              title="Opens Catalog library with only this collection selected and Quick rescan chosen: unchanged files reuse saved data; new and changed files are read.">
              Quick rescan…
            </button>
            <button className="quiet-button compact-button" type="button" disabled={busy} onClick={() => onRescan(true)}
              title="Opens Catalog library with only this collection selected and Deep rescan chosen: every file is read again.">
              Deep rescan…
            </button>
          </>
        )}
      </div>
      {missing && (
        <div className="database-result" role="status">
          {!missing.rootAvailable ? (
            <p>The source folder is not reachable, so no files were checked. Reconnect the drive or change the source folder.</p>
          ) : missing.missing === 0 ? (
            <p>All {missing.checked.toLocaleString()} saved tracks are present.</p>
          ) : (
            <>
              <p>
                {missing.missing.toLocaleString()} of {missing.checked.toLocaleString()} saved tracks are missing.
                {" "}Rescan this collection to record the removals.
              </p>
              <ul className="database-path-list">
                {missing.missingPaths.map((item) => <li key={item}><code>{item}</code></li>)}
              </ul>
              {missing.truncated && <p className="field-note">Only the first {missing.missingPaths.length} paths are shown.</p>}
            </>
          )}
        </div>
      )}
      {pruneEstimate && pruneEstimate.files + pruneEstimate.albums + pruneEstimate.runs > 0 && (
        <div className="database-result" role="status">
          <p>
            Prunable: {pruneEstimate.files.toLocaleString()} removed tracks · {pruneEstimate.albums.toLocaleString()}
            {" "}removed albums · {pruneEstimate.runs.toLocaleString()} unused scan runs.
          </p>
          <div className="catalog-manager-actions">
            <button className="quiet-button compact-button danger-text" type="button"
              disabled={working !== "" || busy} aria-busy={working === "prune"} onClick={() => void applyPrune()}>
              {working === "prune" ? "Pruning…" : "Back up and prune…"}
            </button>
            <button className="quiet-button compact-button" type="button" disabled={working !== ""}
              onClick={() => setPruneEstimate(null)}>Cancel</button>
          </div>
        </div>
      )}
      {message && <p className="inline-message" role="status">{message}</p>}
    </div>
  );
}

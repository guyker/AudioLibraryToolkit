import { spawn, type ChildProcessWithoutNullStreams } from "node:child_process";
import { randomUUID } from "node:crypto";
import { createInterface } from "node:readline";

export const WORKER_PROTOCOL_VERSION = 1;

export type WorkerOperation =
  | "convert"
  | "duplicates"
  | "trackDuplicates"
  | "exportCatalogCsv"
  | "catalog"
  | "repair";

export type WorkerRequestOperation = WorkerOperation | "initializeConfig" | "initializeDefaultConfig" |
  "readConfiguration" | "validateConfiguration" | "saveConfiguration" |
  "checkConfigurationUpgrade" | "migrateConfiguration" |
  "listUnfinishedWork" | "listCatalogs" | "listSourceFolders" | "forgetCatalog" | "deleteCatalog" | DatabaseOperation |
  "resume" | "dismissUnfinishedWork" | "retryFailedItems";

/** Database panel operations; all require `DATABASE_MAINTENANCE_FEATURE`. */
export type DatabaseOperation =
  | "databaseInfo" | "checkDatabase" | "backupDatabase" | "catalogStatistics" | "missingFiles"
  | "catalogFailures" | "optimizeDatabase" | "relocateCatalog" | "pruneCatalog" | "restoreDatabase";

export const DATABASE_OPERATIONS: readonly DatabaseOperation[] = [
  "databaseInfo", "checkDatabase", "backupDatabase", "catalogStatistics", "missingFiles",
  "catalogFailures", "optimizeDatabase", "relocateCatalog", "pruneCatalog", "restoreDatabase",
];

/** Where a requested pause stops: after the current album (default) or after the files already running. */
export type PauseScope = "album" | "item";

/** Workers advertising this feature accept pause control lines and report `paused` completions. */
export const PAUSE_FEATURE = "operation.pause.v1";
/**
 * Workers advertising this feature accept `maxErrors` for convert and catalog, catalog `continueOnError`,
 * and the `catalogFailures` database operation.
 */
export const ERROR_POLICY_FEATURE = "operation.error-policy.v1";
/** Workers advertising this feature honor catalog optional-group overrides. */
export const CATALOG_GROUP_OVERRIDES_FEATURE = "catalog.group-overrides.v1";
/** Workers advertising this feature support track-level duplicate reports. */
export const TRACK_DUPLICATES_FEATURE = "duplicates.tracks.v1";
/** Workers advertising this feature support the base committed-catalog export operation. */
export const CATALOG_CSV_EXPORT_FEATURE = "catalog.csv-export.v1";
/** Workers advertising this feature support configurable and previewable catalog exports. */
export const CATALOG_EXPORT_OPTIONS_FEATURE = "catalog.export-options.v1";
/** Workers advertising this feature support catalog-guided repair candidate selection. */
export const REPAIR_CATALOG_FINDINGS_FEATURE = "repair.catalog-findings.v1";
export const REPAIR_PATHS_FEATURE = "repair.paths.v1";
export const RESUME_MASS_REMOVAL_FEATURE = "jobs.resume-mass-removal.v1";
/** Workers advertising this feature accept a session-only `continueOnError`/`maxErrors` on `resume`. */
export const RESUME_ERROR_POLICY_FEATURE = "jobs.resume-error-policy.v1";
export const CATALOG_RESCAN_SUMMARY_FEATURE = "catalog.rescan-summary.v1";
export const CATALOG_REPLACE_FEATURE = "catalog.replace.v1";
/** Workers advertising this feature support the unfinished-work operations. */
export const JOBS_FEATURE = "jobs.resume.v1";
/** Workers advertising this feature support the database inspection and maintenance operations. */
export const DATABASE_MAINTENANCE_FEATURE = "database.maintenance.v1";

export interface DatabaseInfoRecord {
  type: "databaseInfo";
  databasePath: string;
  /** False when no catalog has been built yet; counts are then zero. Older workers omit it. */
  exists?: boolean;
  fileBytes: number;
  walBytes: number;
  pageSize: number;
  pageCount: number;
  freelistCount: number;
  journalMode: string;
  schemaVersion: string;
  createdUtc: string;
  sqliteVersion: string;
  activeCollections: number;
  forgottenCollections: number;
  runs: number;
  currentAlbums: number;
  currentFiles: number;
  removedAlbums: number;
  removedFiles: number;
}

export interface CatalogStatisticsRecord {
  type: "catalogStatistics";
  albums: number;
  files: number;
  totalBytes: number;
  totalDurationSeconds: number;
  formats: Record<string, number>;
  sampleRates: Record<string, number>;
  bitDepths: Record<string, number>;
  channels: Record<string, number>;
  missingTags: Record<string, number>;
  findingSeverities: Record<string, number>;
  findingCodes: Record<string, number>;
}

export interface MissingFilesRecord {
  type: "missingFiles";
  libraryId: string;
  name: string;
  sourcePath: string;
  rootAvailable: boolean;
  checked: number;
  savedFiles: number;
  missing: number;
  missingPaths: string[];
  truncated: boolean;
}

/** One track that the latest catalog run covering it could not read. */
export interface CatalogFailure {
  /** Library-relative path, `/` separated. */
  path: string;
  /** Library-relative album path; `.` for the library root. */
  album: string;
  stage: string;
  code: string;
  message: string;
  runId: string;
  firstFailedUtc: string;
  lastFailedUtc: string;
  attempts: number;
  /** A previously committed record of the track is still current in the catalog. */
  hasPreviousRecord: boolean;
}

export interface CatalogFailuresRecord {
  type: "catalogFailures";
  libraryId: string;
  name: string;
  sourcePath: string;
  failed: number;
  failures: CatalogFailure[];
  truncated: boolean;
}

export interface CatalogPruneRecord {
  type: "catalogPrune";
  libraryId: string;
  preview: boolean;
  files: number;
  albums: number;
  runs: number;
  generation: number;
  backupPath?: string;
}

export type DatabaseRecord =
  | DatabaseInfoRecord
  | CatalogStatisticsRecord
  | MissingFilesRecord
  | CatalogFailuresRecord
  | CatalogPruneRecord
  | { type: "databaseCheck"; ok: boolean }
  | { type: "databaseBackup"; backupPath: string }
  | { type: "databaseOptimized"; bytesBefore: number; bytesAfter: number }
  | { type: "databaseRestored"; restoredFrom: string; backupPath: string }
  | { type: "catalogRelocated"; libraryId: string; previousPath: string; sourcePath: string; generation: number };

const databaseRecordTypes = new Set([
  "databaseInfo", "catalogStatistics", "missingFiles", "catalogFailures", "catalogPrune", "databaseCheck", "databaseBackup",
  "databaseOptimized", "databaseRestored", "catalogRelocated",
]);

/** Parses database-operation output; non-record lines and unknown record types are ignored. */
export function parseDatabaseRecords(text: string): DatabaseRecord[] {
  const records: DatabaseRecord[] = [];
  for (const line of text.split(/\r?\n/)) {
    if (!line.trim().startsWith("{")) continue;
    try {
      const value = JSON.parse(line) as unknown;
      if (!isObject(value) || typeof value.type !== "string" || !databaseRecordTypes.has(value.type)) continue;
      if (value.type === "missingFiles" &&
          (typeof value.libraryId !== "string" || !Array.isArray(value.missingPaths) ||
           !value.missingPaths.every((item: unknown) => typeof item === "string"))) continue;
      if (value.type === "catalogFailures" &&
          (typeof value.libraryId !== "string" || !Array.isArray(value.failures) ||
           !value.failures.every((item: unknown) => isObject(item) && typeof item.path === "string"))) continue;
      records.push(value as unknown as DatabaseRecord);
    } catch {
      // Output may contain non-record text.
    }
  }
  return records;
}

/** One `listUnfinishedWork` record (a JSON line of the output text). */
export interface UnfinishedWork {
  jobId: string;
  operation: "convert" | "repair" | "catalog" | string;
  /** `paused`, `interrupted` (abnormal stop), `failed`, `failed-items`, `running` or `stale`. */
  status: string;
  state: string;
  input: string;
  output: string;
  created: string;
  updated: string;
  pauseReason: string;
  lastItem: string;
  pid: number;
  sessions: number;
  total: number;
  completed: number;
  failed: number;
  /** Output-relative items recorded as failed in this job (older workers may omit it). */
  failedItems?: string[];
  suspects: string[];
  invocation: Record<string, unknown>;
}

/** Parses `listUnfinishedWork` output; lines that are not records are ignored. */
export function parseUnfinishedWork(text: string): UnfinishedWork[] {
  const records: UnfinishedWork[] = [];
  for (const line of text.split(/\r?\n/)) {
    if (!line.trim().startsWith("{")) continue;
    try {
      const value = JSON.parse(line) as unknown;
      if (isObject(value) && typeof value.jobId === "string" && typeof value.status === "string" &&
          typeof value.operation === "string") {
        records.push({
          suspects: [], invocation: {}, ...value,
          failedItems: Array.isArray(value.failedItems)
            ? value.failedItems.filter((item: unknown): item is string => typeof item === "string") : [],
        } as unknown as UnfinishedWork);
      }
    } catch {
      // Output may contain non-record text.
    }
  }
  return records;
}

export interface CatalogCollection {
  name: string;
  libraryId: string;
  sourcePath: string;
  catalogPath: string;
  status: "ready" | "invalid" | "not-scanned" | "source-missing" | "forgotten";
  reason: string;
  contentKey: string;
  active: boolean;
  albumCount: number;
  trackCount: number;
  generation: number;
  lifecycleState: string;
  configuredState: "enabled" | "disabled" | "not-configured" | string;
  lastFullRunUtc: string;
  conflicts: { libraryId: string; name: string; sourcePath: string; enabled: boolean }[];
}

/** Parses `listCatalogs` output; lines that are not records are ignored. */
export function parseCatalogInventory(text: string): CatalogCollection[] {
  const records: CatalogCollection[] = [];
  for (const line of text.split(/\r?\n/)) {
    if (!line.trim().startsWith("{")) continue;
    try {
      const value = JSON.parse(line) as unknown;
      if (!isObject(value) || typeof value.name !== "string" ||
          typeof value.libraryId !== "string" || !value.libraryId.trim() ||
          typeof value.sourcePath !== "string" || typeof value.catalogPath !== "string" ||
          (value.status !== "ready" && value.status !== "invalid" &&
            value.status !== "not-scanned" && value.status !== "source-missing" &&
            value.status !== "forgotten") ||
          typeof value.reason !== "string" ||
          typeof value.contentKey !== "string" || typeof value.active !== "boolean" ||
          (value.status === "ready" && !value.contentKey) ||
          typeof value.albumCount !== "number" || !Number.isSafeInteger(value.albumCount) || value.albumCount < 0 ||
          typeof value.trackCount !== "number" || !Number.isSafeInteger(value.trackCount) || value.trackCount < 0) {
        continue;
      }
      const { name, libraryId, sourcePath, catalogPath, status, reason, contentKey, active, albumCount, trackCount } = value;
      const conflicts = Array.isArray(value.conflicts) ? value.conflicts.filter((item: unknown) =>
        isObject(item) && typeof item.libraryId === "string" && typeof item.name === "string" &&
        typeof item.sourcePath === "string" && typeof item.enabled === "boolean") : [];
      records.push({
        name, libraryId, sourcePath, catalogPath, status, reason, contentKey, active, albumCount, trackCount,
        lifecycleState: typeof value.lifecycleState === "string" ? value.lifecycleState : "",
        configuredState: typeof value.configuredState === "string" ? value.configuredState : "not-configured",
        lastFullRunUtc: typeof value.lastFullRunUtc === "string" ? value.lastFullRunUtc : "",
        generation: typeof value.generation === "number" &&
          Number.isSafeInteger(value.generation) && value.generation >= 0 ? value.generation : 0,
        conflicts,
      });
    } catch {
      // Output may contain non-record text.
    }
  }
  return records;
}

export type TagIssueKind =
  | "emptyValues"
  | "numericGenre"
  | "embeddedNul"
  | "flacOnlyBlocks"
  | "replayGain";

export type TagIssueAction = "apply" | "alternative" | "skipFiles" | "stop";

export interface DuplicateReviewPair {
  album1: string;
  album2: string;
  confidence: string;
  evidence: string[];
  trackPairs?: { track1: string; track2: string; method: string }[];
  unmatchedTracks?: string[];
}

export interface DuplicateTrackScan {
  file: { sizeBytes: number; format: string; modifiedUtc?: string };
  technical: { flacMd5?: string; tagVendor?: string };
  rawTags: {
    scope: string; key: string; value: string; ordinal: number;
    frame?: string; description?: string; language?: string; encoding?: number;
  }[];
  pictures: {
    type?: number; mime?: string; description?: string;
    width?: number; height?: number; sizeBytes: number;
  }[];
  integrity: {
    status: string; decodeErrors: number; error?: string;
    pcmSha256?: string; fileSha256?: string; flacMd5Matches?: boolean;
  };
  findings: { code: string; severity: string; confidence: string; evidence: string }[];
  support: { tags: string; nativeInventory: string };
}

export interface DuplicateTrackDetails {
  path: string;
  name: string;
  status: "readable" | "changed" | "missing";
  current: {
    sizeBytes: number;
    durationSeconds: number | null;
    container: string | null;
    audio: Record<string, string>;
    audioStreamCount: number;
    tags: { scope: "format" | "audio"; key: string; value: string }[];
  } | null;
  scan: DuplicateTrackScan | null;
}

export interface DuplicateAlbumDetails {
  albumPath: string;
  currentTrackCount: number;
  recursive?: boolean;
  nestedTracks?: DuplicateTrackDetails[];
  entries: {
    name: string; kind: "file" | "directory" | "link" | "other";
    sizeBytes: number | null; modifiedUtc: string | null; sha256?: string;
  }[];
  tracks: DuplicateTrackDetails[];
}

export interface DuplicateReviewGroup {
  albums: string[];
  pairs: DuplicateReviewPair[];
  albumDetails?: DuplicateAlbumDetails[];
}

export interface DuplicateReportCollection {
  catalogPath: string;
  sourcePath: string;
  libraryId: string;
  albums: number;
  tracks: number;
  albumsInGroups: number;
  groups: number;
}

/** Descriptive provenance from newer reports. It never authorizes moving albums. */
export interface DuplicateReportContext {
  createdUtc: string | null;
  collections: DuplicateReportCollection[];
}

export interface DuplicateReport {
  status: string;
  statistics: Record<string, number>;
  groups: DuplicateReviewGroup[];
  context?: DuplicateReportContext;
}

export interface WorkerOperationParameters {
  excludedFolders?: string[];
  catalogExcludedFolders?: Record<string, string[]>;
  parent?: string;
  inputPath?: string;
  libraryPath?: string;
  libraryIds?: string[];
  libraryId?: string;
  generation?: string;
  backupPath?: string;
  /** catalog only: replace exactly these overlapping saved collections after backup. */
  replaceCatalogs?: { libraryId: string; generation: number }[];
  /** relocateCatalog: the collection's new source folder. */
  newRoot?: string;
  /** restoreDatabase: the backup file to restore; `backupPath` receives a safety copy first. */
  restorePath?: string;
  format?: "csv" | "json";
  fields?: ("technical" | "normalizedTags" | "rawTags" | "structure" | "findings" | "verification")[];
  audioFormat?: string;
  findingCodes?: string[];
  exportJson?: boolean;
  outputDirectory?: string;
  configPath?: string;
  target?: "flac" | "mp3" | "opus" | "aac";
  /** Convert to FLAC: a partial `Tools.FFmpeg.Flac` object that overrides the configured settings for this run only. */
  flac?: Record<string, unknown>;
  mp3Quality?: number;
  /** Convert: Opus (6-510) or AAC (32-512) bitrate in kbit/s; only valid for those targets. */
  bitrate?: number;
  downmixToStereo?: boolean;
  overwrite?: boolean;
  /** Convert: keep outputs verified by a matching audit; replace stale outputs. Excludes overwrite. */
  update?: boolean;
  /** Convert with update: choose what to do with existing outputs that the audit cannot verify. */
  unverifiedOutputPolicy?: "rebuild" | "keep";
  /**
   * Convert: record a failed file and convert the rest instead of stopping. Catalog (with
   * `ERROR_POLICY_FEATURE`): publish readable tracks and record unreadable ones for review and retry.
   * Resume of a convert or catalog job (with `RESUME_ERROR_POLICY_FEATURE`): replaces the saved error policy,
   * together with `maxErrors`, for this session only.
   */
  continueOnError?: boolean;
  /**
   * With `continueOnError` and `ERROR_POLICY_FEATURE`: stop after this many failed items (0 = no limit);
   * a job pauses with reason `error-limit` and can be resumed.
   */
  maxErrors?: number;
  playlists?: boolean;
  /** Convert to MP3, Opus or AAC: cut single-file albums described by a .cue sheet into tracks. */
  splitCueSheets?: boolean;
  lossySources?: "skip" | "copy" | "transcode";
  replayGain?: "off" | "track" | "album";
  /** Convert: a configured `Conversion.Presets` name; fills only the options this request omits. */
  preset?: string;
  maxArtworkSize?: number;
  noMetadataSidecar?: boolean;
  /** Per-run sidecar format; overrides MetadataSidecars except that "none" is rejected when the policy is required. */
  metadataSidecar?: "none" | "binary" | "json" | "both";
  tagIssueResolutions?: Partial<Record<TagIssueKind, TagIssueAction>>;
  fullRescan?: boolean;
  /** catalog, or resume of a catalog job: one-off authorization above the reconciliation safety threshold. */
  allowMassRemoval?: boolean;
  profile?: "standard" | "verify" | "analyze";
  groupOverrides?: Partial<Record<"rawTags" | "findings" | "integrity" | "signal", boolean>>;
  archiveFlacMetadata?: boolean | "none" | "binary" | "json" | "both";
  dryRun?: boolean;
  removeId3v1?: boolean;
  jobs?: number;
  rules?: string[];
  /** Repair only: source-relative FLAC/MP3 file or album paths. Requires REPAIR_PATHS_FEATURE. */
  repairPaths?: string[];
  repairCategories?: {
    metadata?: "off" | "detect" | "fix";
    integrity?: "off" | "detect" | "fix";
    container?: "off" | "detect";
    decode?: "off" | "detect";
  };
  catalogLibraryId?: string;
  catalogFindingCodes?: string[];
  openFolders?: boolean;
  reportPath?: string;
  duplicateQuarantinePaths?: string[];
  configRevision?: string;
  configurationPatch?: string;
  /** Unfinished-work operations: the job to resume, dismiss or retry. */
  jobId?: string;
  /** listUnfinishedWork: also list jobs whose output no longer carries the in-progress marker. */
  includeStale?: boolean;
  /** resume: set aside files that were active when earlier sessions stopped abnormally. */
  skipSuspect?: boolean;
  /** resume: continue even though the configuration or tools changed since the job started. */
  acceptChanges?: boolean;
}

export interface WorkerOperationRequest {
  operation: WorkerRequestOperation;
  parameters: WorkerOperationParameters;
  mode?: "preview" | "run";
}

interface WorkerEventBase {
  protocolVersion: number;
  requestId: string;
  type: string;
}

export interface WorkerReadyEvent extends WorkerEventBase {
  type: "ready";
  capabilities: string[];
  features?: string[];
}

export interface WorkerStartedEvent extends WorkerEventBase {
  type: "started";
}

export interface WorkerProgressEvent extends WorkerEventBase {
  type: "progress";
  message: string;
  progress?: WorkerProgressSnapshot;
}

export interface WorkerProgressSnapshot {
  phase: string;
  label: string;
  unit: string;
  detail: string;
  state: "running" | "finished" | "stopped";
  phaseId: number;
  sequence: number;
  elapsedMs: number;
  phaseElapsedMs: number;
  completed: number;
  total: number | null;
  etaMs: number | null;
  /** Layout-based stage estimate in [0,1] when `total` is unknown; `etaMs` is then estimate-based. */
  estimatedFraction?: number;
  overallFraction: number;
  item?: {
    path: string;
    stage: string;
    index?: number;
    total?: number;
    fraction?: number;
  };
}

export interface WorkerOutputEvent extends WorkerEventBase {
  type: "output";
  stream: "stdout";
  text: string;
}

export interface WorkerDiagnostic {
  code: string;
  message: string;
  path?: string;
  actions: string[];
  recovery?: "chooseOutput";
}

export interface WorkerCatalogSummary {
  libraryId: string;
  /** `quick` reused unchanged files; `deep` re-read every file. */
  mode: "quick" | "deep";
  reusedTracks: number;
  readTracks: number;
  removedFiles: number;
}

export interface WorkerCompletedEvent extends WorkerEventBase {
  type: "completed";
  exitCode: number;
  /** `paused`: the run stopped at a pause point and `jobId` can be resumed. */
  status: "succeeded" | "failed" | "paused";
  jobId?: string;
  diagnostics?: WorkerDiagnostic[];
  /** Committed catalog publications, when `catalog.rescan-summary.v1` is advertised. */
  catalogSummaries?: WorkerCatalogSummary[];
}

/** The persistent job behind a resumable run. */
export interface WorkerJobEvent extends WorkerEventBase {
  type: "job";
  jobId: string;
  operation: string;
  resumed: boolean;
}

/** The worker accepted a pause; the run completes as `paused` at the next pause point. */
export interface WorkerPauseRequestedEvent extends WorkerEventBase {
  type: "pauseRequested";
  scope: PauseScope;
}

export interface WorkerErrorEvent extends WorkerEventBase {
  type: "error";
  message: string;
}

export type WorkerEvent =
  | WorkerReadyEvent
  | WorkerStartedEvent
  | WorkerProgressEvent
  | WorkerOutputEvent
  | WorkerCompletedEvent
  | WorkerJobEvent
  | WorkerPauseRequestedEvent
  | WorkerErrorEvent;

export interface WorkerResult {
  requestId: string;
  status: "succeeded" | "failed" | "cancelled" | "paused";
  exitCode: number | null;
  stdout: string;
  stderr: string;
  jobId?: string;
  diagnostics?: WorkerDiagnostic[];
}

/** Sends pause requests to the run it is passed to; inert until that run has started. */
export class WorkerRunControl {
  private sender: ((scope: PauseScope) => boolean) | undefined;

  /** @internal */
  bind(sender: ((scope: PauseScope) => boolean) | undefined): void {
    this.sender = sender;
  }

  /** Returns false when the run is not pausable now (not started, finished, or unsupported by the worker). */
  pause(scope: PauseScope = "album"): boolean {
    return this.sender?.(scope) ?? false;
  }
}

export interface RunOptions {
  requestId?: string;
  signal?: AbortSignal;
  onEvent?: (event: WorkerEvent) => void;
  env?: NodeJS.ProcessEnv;
  control?: WorkerRunControl;
}

export class WorkerClientError extends Error {
  constructor(message: string, readonly diagnostics = "") {
    super(message);
    this.name = "WorkerClientError";
  }
}

function isObject(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null;
}

function isCount(value: unknown): value is number {
  return typeof value === "number" && Number.isSafeInteger(value) && value >= 0;
}

function isFraction(value: unknown): value is number {
  return typeof value === "number" && Number.isFinite(value) && value >= 0 && value <= 1;
}

function isProgress(value: unknown): value is WorkerProgressSnapshot {
  if (!isObject(value) || Array.isArray(value) ||
      !["phase", "label", "unit", "detail"].every((key) => typeof value[key] === "string") ||
      !value.phase || !value.label ||
      (value.state !== "running" && value.state !== "finished" && value.state !== "stopped") ||
      !["phaseId", "sequence", "elapsedMs", "phaseElapsedMs", "completed"].every((key) => isCount(value[key])) ||
      value.phaseId === 0 || value.sequence === 0 ||
      !isFraction(value.overallFraction) ||
      (value.estimatedFraction !== undefined && !isFraction(value.estimatedFraction)) ||
      (value.total !== null && !isCount(value.total)) ||
      (value.etaMs !== null && !isCount(value.etaMs))) return false;
  if (typeof value.total === "number" && typeof value.completed === "number" &&
      value.completed > value.total) return false;
  if (value.item !== undefined) {
    const item = value.item;
    if (!isObject(item) || Array.isArray(item) || typeof item.path !== "string" ||
        typeof item.stage !== "string" ||
        (item.index !== undefined && (!isCount(item.index) || item.index === 0)) ||
        (item.total !== undefined && !isCount(item.total)) ||
        (item.fraction !== undefined && !isFraction(item.fraction)) ||
        (typeof item.index === "number" && typeof item.total === "number" && item.index > item.total)) return false;
  }
  return true;
}

export function parseWorkerEvent(line: string): WorkerEvent {
  let value: unknown;
  try {
    value = JSON.parse(line) as unknown;
  } catch (error) {
    throw new WorkerClientError(
      `Backend emitted invalid JSON: ${error instanceof Error ? error.message : String(error)}`,
    );
  }
  if (!isObject(value) || value.protocolVersion !== WORKER_PROTOCOL_VERSION ||
      typeof value.requestId !== "string" || typeof value.type !== "string") {
    throw new WorkerClientError("Backend emitted an invalid or incompatible protocol event.");
  }
  switch (value.type) {
    case "ready":
      if (!Array.isArray(value.capabilities) ||
          value.capabilities.some((item) => typeof item !== "string")) {
        throw new WorkerClientError("Backend ready event has invalid capabilities.");
      }
      if (value.features !== undefined && (!Array.isArray(value.features) ||
          value.features.some((item) => typeof item !== "string"))) {
        throw new WorkerClientError("Backend ready event has invalid features.");
      }
      return value as unknown as WorkerReadyEvent;
    case "started":
      return value as unknown as WorkerStartedEvent;
    case "progress":
      if (typeof value.message !== "string") throw new WorkerClientError("Invalid progress event.");
      if (value.progress !== undefined && !isProgress(value.progress)) {
        throw new WorkerClientError("Invalid structured progress event.");
      }
      return { protocolVersion: WORKER_PROTOCOL_VERSION, requestId: value.requestId, type: "progress",
        message: value.message, ...(value.progress === undefined ? {} : { progress: value.progress }) };
    case "output":
      if (value.stream !== "stdout" || typeof value.text !== "string") {
        throw new WorkerClientError("Invalid output event.");
      }
      return value as unknown as WorkerOutputEvent;
    case "completed":
      if (typeof value.exitCode !== "number" ||
          (value.status !== "succeeded" && value.status !== "failed" && value.status !== "paused") ||
          (value.jobId !== undefined && typeof value.jobId !== "string") ||
          (value.status === "paused" && (typeof value.jobId !== "string" || !value.jobId))) {
        throw new WorkerClientError("Invalid completion event.");
      }
      if (value.diagnostics !== undefined && (!Array.isArray(value.diagnostics) ||
          value.diagnostics.length > 34 || !value.diagnostics.every((diagnostic: unknown) =>
            isObject(diagnostic) && !Array.isArray(diagnostic) &&
            typeof diagnostic.code === "string" && typeof diagnostic.message === "string" &&
            (diagnostic.path === undefined || typeof diagnostic.path === "string") &&
            Array.isArray(diagnostic.actions) && diagnostic.actions.every((action: unknown) => typeof action === "string") &&
            (diagnostic.recovery === undefined || diagnostic.recovery === "chooseOutput")))) {
        throw new WorkerClientError("Invalid completion diagnostics.");
      }
      if (value.catalogSummaries !== undefined && (!Array.isArray(value.catalogSummaries) ||
          !value.catalogSummaries.every((summary: unknown) =>
            isObject(summary) && !Array.isArray(summary) && typeof summary.libraryId === "string" &&
            (summary.mode === "quick" || summary.mode === "deep") &&
            [summary.reusedTracks, summary.readTracks, summary.removedFiles].every((count) =>
              Number.isSafeInteger(count) && (count as number) >= 0)))) {
        throw new WorkerClientError("Invalid completion catalog summaries.");
      }
      return value as unknown as WorkerCompletedEvent;
    case "job":
      if (typeof value.jobId !== "string" || !value.jobId || typeof value.operation !== "string" ||
          typeof value.resumed !== "boolean") {
        throw new WorkerClientError("Invalid job event.");
      }
      return value as unknown as WorkerJobEvent;
    case "pauseRequested":
      if (value.scope !== "album" && value.scope !== "item") {
        throw new WorkerClientError("Invalid pauseRequested event.");
      }
      return value as unknown as WorkerPauseRequestedEvent;
    case "error":
      if (typeof value.message !== "string") throw new WorkerClientError("Invalid error event.");
      return value as unknown as WorkerErrorEvent;
    default:
      throw new WorkerClientError(`Unknown backend event type: ${value.type}`);
  }
}

export class WorkerClient {
  constructor(
    private readonly executablePath: string,
    private readonly baseEnvironment: NodeJS.ProcessEnv = process.env,
    private readonly spawnWorker: typeof spawn = spawn,
  ) {
    if (!executablePath.trim()) throw new TypeError("Backend executable path is required.");
  }

  run(
    request: WorkerOperationRequest,
    options: RunOptions = {},
  ): Promise<WorkerResult> {
    const requestId = options.requestId ?? randomUUID();
    const signal = options.signal;
    const child = this.spawnWorker(this.executablePath, ["--worker"], {
      stdio: ["pipe", "pipe", "pipe"],
      windowsHide: true,
      detached: process.platform !== "win32",
      env: { ...this.baseEnvironment, ...options.env },
    });
    return new Promise<WorkerResult>((resolve, reject) => {
      let completed: WorkerCompletedEvent | undefined;
      let ready = false;
      let started = false;
      let pausable = false;
      let cancelled = signal?.aborted ?? false;
      let settled = false;
      let stdout = "";
      let stderr = "";
      let protocolFailure: Error | undefined;
      const lines = createInterface({ input: child.stdout });

      const finishError = (error: Error) => {
        if (settled) return;
        settled = true;
        reject(error);
      };
      const stopWorker = () => {
        if (child.pid === undefined) return;
        try {
          if (process.platform === "win32") child.kill();
          else process.kill(-child.pid, "SIGTERM");
        } catch (error) {
          if (!(error instanceof Error) || !("code" in error) || error.code !== "ESRCH") {
            finishError(new WorkerClientError(
              `Could not stop backend worker: ${error instanceof Error ? error.message : String(error)}`,
              stderr,
            ));
          }
        }
      };
      const abort = () => {
        cancelled = true;
        stopWorker();
      };
      // Pause lines share stdin with the request, so stdin stays open until the run completes.
      options.control?.bind((scope) => {
        if (!pausable || !started || completed || cancelled || settled || !child.stdin.writable) return false;
        child.stdin.write(JSON.stringify({
          protocolVersion: WORKER_PROTOCOL_VERSION, requestId, type: "control", action: "pause", scope,
        }) + "\n");
        return true;
      });
      if (signal) {
        if (signal.aborted) abort();
        else signal.addEventListener("abort", abort, { once: true });
      }

      child.stderr.setEncoding("utf8");
      child.stderr.on("data", (chunk: string) => {
        stderr = (stderr + chunk).slice(-65_536);
      });
      child.stdin.on("error", (error) => {
        protocolFailure = new WorkerClientError(`Could not send request to backend: ${error.message}`, stderr);
        stopWorker();
      });

      lines.on("line", (line) => {
        try {
          const event = parseWorkerEvent(line);
          if (event.type === "ready") {
            if (ready) throw new WorkerClientError("Backend sent more than one ready event.", stderr);
            ready = true;
            if (!event.capabilities.includes(request.operation)) {
              throw new WorkerClientError(
                `Backend does not advertise support for operation "${request.operation}".`,
                stderr,
              );
            }
            const groupOverrides = request.operation === "catalog" ? request.parameters.groupOverrides : undefined;
            if (request.parameters.replaceCatalogs !== undefined &&
                !(event.features ?? []).includes(CATALOG_REPLACE_FEATURE)) {
              throw new WorkerClientError(
                `Backend does not advertise support for feature "${CATALOG_REPLACE_FEATURE}".`, stderr);
            }
            if ((request.parameters.excludedFolders?.length ||
                Object.keys(request.parameters.catalogExcludedFolders ?? {}).length) &&
                !(event.features ?? []).includes("source.folder-scope.v1")) {
              throw new WorkerClientError(
                "Backend does not advertise support for folder exclusions (source.folder-scope.v1).", stderr);
            }
            if (groupOverrides && Object.keys(groupOverrides).length > 0 &&
                !(event.features ?? []).includes(CATALOG_GROUP_OVERRIDES_FEATURE)) {
              throw new WorkerClientError(
                "Backend does not advertise support for catalog extraction-group overrides.",
                stderr,
              );
            }
            const exportOptionsRequested = request.operation === "exportCatalogCsv" &&
              (request.mode === "preview" || request.parameters.format !== undefined ||
               request.parameters.fields !== undefined ||
               request.parameters.audioFormat !== undefined || request.parameters.findingCodes !== undefined);
            const requiredFeature = request.operation === "trackDuplicates"
              ? TRACK_DUPLICATES_FEATURE
              : request.operation === "exportCatalogCsv"
                ? exportOptionsRequested ? CATALOG_EXPORT_OPTIONS_FEATURE : CATALOG_CSV_EXPORT_FEATURE
                : request.operation === "repair" &&
                    (request.parameters.catalogLibraryId !== undefined ||
                     request.parameters.catalogFindingCodes !== undefined)
                ? REPAIR_CATALOG_FINDINGS_FEATURE
                  : request.operation === "resume" && request.parameters.allowMassRemoval !== undefined
                    ? RESUME_MASS_REMOVAL_FEATURE
                  : (DATABASE_OPERATIONS as readonly string[]).includes(request.operation)
                    ? DATABASE_MAINTENANCE_FEATURE
                  : undefined;
            if (requiredFeature && !(event.features ?? []).includes(requiredFeature)) {
              throw new WorkerClientError(
                `Backend does not advertise support for feature "${requiredFeature}".`,
                stderr,
              );
            }
            if (request.operation === "resume" && request.parameters.continueOnError !== undefined &&
                !(event.features ?? []).includes(RESUME_ERROR_POLICY_FEATURE)) {
              throw new WorkerClientError(
                `Backend does not advertise support for feature "${RESUME_ERROR_POLICY_FEATURE}".`, stderr);
            }
            if (request.parameters.repairPaths !== undefined &&
                !(event.features ?? []).includes(REPAIR_PATHS_FEATURE)) {
              throw new WorkerClientError(
                `Backend does not advertise support for feature "${REPAIR_PATHS_FEATURE}".`, stderr);
            }
            if (request.parameters.repairCategories !== undefined &&
                !(event.features ?? []).includes("repair.categories.v1")) {
              throw new WorkerClientError(
                'Backend does not advertise support for feature "repair.categories.v1".', stderr);
            }
            if (cancelled) {
              child.stdin.end();
              stopWorker();
            } else {
              pausable = (event.features ?? []).includes(PAUSE_FEATURE) && request.mode !== "preview";
              child.stdin.write(JSON.stringify({
                protocolVersion: WORKER_PROTOCOL_VERSION,
                requestId,
                type: request.mode ?? "run",
                operation: request.operation,
                parameters: request.parameters,
              }) + "\n");
              if (!pausable) child.stdin.end();
            }
          } else if (event.requestId !== requestId) {
            throw new WorkerClientError("Backend event requestId does not match the active request.", stderr);
          } else if (event.type === "started") {
            started = true;
          } else if (event.type === "output") {
            stdout = (stdout + event.text).slice(-1_048_576);
          } else if (event.type === "completed") {
            completed = event;
            if (pausable) child.stdin.end();
          } else if (event.type === "error") {
            throw new WorkerClientError(event.message, stderr);
          }
          options.onEvent?.(event);
        } catch (error) {
          protocolFailure = error instanceof Error ? error : new Error(String(error));
          stopWorker();
        }
      });

      child.on("error", (error) => {
        finishError(new WorkerClientError(`Could not start backend: ${error.message}`, stderr));
      });
      child.on("close", (code, terminationSignal) => {
        signal?.removeEventListener("abort", abort);
        options.control?.bind(undefined);
        if (settled) return;
        if (protocolFailure) {
          finishError(new WorkerClientError(protocolFailure.message, stderr));
          return;
        }
        if (completed) {
          settled = true;
          resolve({
            requestId,
            status: completed.status,
            exitCode: completed.exitCode,
            stdout,
            stderr,
            ...(completed.jobId === undefined ? {} : { jobId: completed.jobId }),
            ...(completed.diagnostics === undefined ? {} : { diagnostics: completed.diagnostics }),
          });
          return;
        }
        if (cancelled) {
          settled = true;
          resolve({ requestId, status: "cancelled", exitCode: null, stdout, stderr });
          return;
        }
        if (!completed) {
          finishError(new WorkerClientError(
            `Backend exited without a completion event (code ${String(code)}, signal ${String(terminationSignal)}).`,
            stderr,
          ));
          return;
        }
      });
    });
  }
}

import type {
  DuplicateReport,
  CatalogCollection,
  DatabaseOperation,
  DatabaseRecord,
  PauseScope,
  UnfinishedWork,
  WorkerEvent,
  WorkerOperation,
  WorkerOperationParameters,
  WorkerResult,
  WorkerProgressSnapshot,
} from "@audio-library/worker-client";
import type { DuplicateSelectionProfile } from "./duplicateAutoSelect.mjs";

export interface DuplicateSelectionProfiles {
  version: 1;
  activeProfileId: string;
  profiles: DuplicateSelectionProfile[];
}

export interface FolderScopeStore {
  version: 1;
  scopes: Record<string, string[]>;
}

export interface SessionNotificationConnection {
  backendPath: string;
  configPath: string;
}

export type SessionNotificationOwner =
  | "convert" | "catalog" | "duplicates" | "trackDuplicates" | "exportCatalogCsv" | "repair"
  | "settings" | "catalogManager" | "database" | "databaseMaintenance";

interface SessionNotificationBase {
  id: string;
  createdAt: string;
  connection: SessionNotificationConnection;
}

export type SessionNotification = SessionNotificationBase & (
  | { kind: "operationFailure"; owner: SessionNotificationOwner; message: string;
      diagnostics: { message: string; path?: string; actions: string[] }[]; rawDiagnostics: string }
  | { kind: "taskError"; owner: SessionNotificationOwner; message: string }
  | { kind: "dismissedJob"; message: string }
  | { kind: "restoreWarning"; message: string }
  | { kind: "resumeSettingsChanged"; owner: SessionNotificationOwner; jobId: string; skipSuspect: boolean }
  | { kind: "closedDuringOperation"; owner: SessionNotificationOwner; operation: string; message: string }
);

export interface SessionState {
  version: 1;
  notifications: SessionNotification[];
  activeOperation: {
    requestId: string;
    operation: string;
    owner: SessionNotificationOwner;
    startedAt: string;
    connection: SessionNotificationConnection;
  } | null;
}

export interface CatalogReplacement {
  replaceCatalogs: { libraryId: string; generation: number }[];
  backupPath: string;
}

interface DesktopSettings {
  backendPath: string;
  configPath: string;
  outputDirectory: string;
  libraryPath: string;
  pauseScope: PauseScope;
}

export interface BackendConfigurationSnapshot {
  schemaVersion: 1;
  path: string;
  exists: boolean;
  revision: string;
  configuration: Record<string, unknown>;
}

interface OperationError {
  requestId: string;
  message: string;
  diagnostics: string;
}

export interface DatabaseActionRequest {
  action: DatabaseOperation;
  libraryId?: string;
  generation?: string;
  libraryIds?: string[];
  /** pruneCatalog only: report what would be removed without changing the database. */
  preview?: boolean;
}

export type DatabaseActionResult = { canceled: true; records?: undefined } |
  { canceled?: undefined; records: DatabaseRecord[] };

interface AudioLibraryBridge {
  getSettings(): Promise<DesktopSettings>;
  saveSettings(settings: DesktopSettings): Promise<DesktopSettings>;
  savePauseScope(pauseScope: PauseScope): Promise<DesktopSettings>;
  getDuplicateSelectionProfiles(): Promise<DuplicateSelectionProfiles>;
  getDefaultDuplicateSelectionProfiles(): Promise<DuplicateSelectionProfiles>;
  saveDuplicateSelectionProfiles(profiles: DuplicateSelectionProfiles): Promise<DuplicateSelectionProfiles>;
  getFolderScopes(): Promise<FolderScopeStore>;
  saveFolderScope(key: string, excludedFolders: string[]): Promise<FolderScopeStore>;
  getSessionState(): Promise<{ state: SessionState }>;
  saveSessionNotifications(notifications: SessionNotification[]): Promise<SessionState>;
  getOperationPaths(libraryPath: string, outputDirectory: string): Promise<{
    catalogDirectory: string;
    reportPath: string;
    trackDuplicateReportPath: string;
  }>;
  listCatalogCollections(requestId: string, onProgress: (progress: WorkerProgressSnapshot) => void):
    Promise<{ supported: boolean; maintenanceSupported?: boolean; databaseSupported?: boolean;
      collections: CatalogCollection[] }>;
  listSourceFolders(source: { inputPath: string } | { libraryId: string }, parent: string): Promise<string[]>;
  resolveSourcePaths(paths: string[]): Promise<{ path: string; resolvedPath?: string; error?: string }[]>;
  planCatalogReplacement(libraryIds: string[]): Promise<{
    supported: boolean;
    scopedSupported: boolean;
    sources: { libraryId: string; name: string; sourcePath: string; collections: CatalogCollection[] }[];
  }>;
  pickCatalogReplacementBackup(name: string): Promise<string | null>;
  forgetCatalogCollection(libraryId: string, generation: string): Promise<string>;
  deleteCatalogCollection(libraryId: string, generation: string, name: string): Promise<string | null>;
  /** Dialogs for backup, restore and relocate targets run in the main process. */
  runDatabaseAction(requestId: string, request: DatabaseActionRequest,
    onProgress?: (progress: WorkerProgressSnapshot) => void): Promise<DatabaseActionResult>;
  estimateSourceAlbums(paths: string[]): Promise<{ path: string; count?: number; error?: string }[]>;
  pickDirectory(): Promise<string | null>;
  pickFile(kind: "backend" | "config"): Promise<string | null>;
  discoverBackend(): Promise<string | null>;
  readBackendConfiguration(): Promise<BackendConfigurationSnapshot>;
  readBackendConfigurationDefaults(): Promise<Record<string, unknown>>;
  checkConfigurationUpgrade(): Promise<{
    path: string; revision: string; installedVersion: string; targetVersion: string; needsMigration: boolean;
  }>;
  migrateConfiguration(revision: string): Promise<BackendConfigurationSnapshot>;
  validateBackendConfiguration(
    revision: string,
    patch: Record<string, unknown>,
  ): Promise<BackendConfigurationSnapshot>;
  saveBackendConfiguration(
    revision: string,
    patch: Record<string, unknown>,
  ): Promise<BackendConfigurationSnapshot>;
  createDefaultBackendConfiguration(): Promise<BackendConfigurationSnapshot>;
  saveDuplicateReportPath(): Promise<string | null>;
  saveTrackDuplicateReportPath(defaultPath: string): Promise<string | null>;
  /** Validated off the main thread; a new report replaces the previous snapshot. */
  loadDuplicateReport(reportPath: string, requestId: string): Promise<{
    id: number;
    status: DuplicateReport["status"];
    statistics: DuplicateReport["statistics"];
    groupCount: number;
    context?: DuplicateReport["context"];
  }>;
  cancelDuplicateReport(requestId: string): Promise<boolean>;
  /** Releases the loaded report snapshot and the album folders it allowed opening. */
  closeDuplicateReport(): Promise<void>;
  /** A bounded batch of group JSON from the validated snapshot, without copying the full metadata graph. */
  readDuplicateReportGroups(id: number, offset: number): Promise<string[]>;
  openAlbumFolder(albumPath: string): Promise<void>;
  startOperation(request: {
    requestId: string;
    owner?: SessionNotificationOwner;
    operation: WorkerOperation | "initializeConfig" | "resume" | "retryFailedItems";
    mode?: "preview" | "run";
    parameters: WorkerOperationParameters;
    inputPaths?: string[];
    inputLibraryIds?: string[];
    inputFolderExclusions?: string[][];
    inputCatalogReplacements?: (CatalogReplacement | null)[];
  }): Promise<string>;
  cancelOperation(requestId: string): Promise<boolean>;
  /** Uses the saved Library work pause policy; false means there is no pausable operation. */
  pauseOperation(requestId: string): Promise<boolean>;
  listUnfinishedWork(): Promise<UnfinishedWork[]>;
  dismissUnfinishedWork(jobId: string): Promise<string | null>;
  getLogs(): Promise<{ revision: number; text: string }>;
  openLogWindow(): Promise<void>;
  onLogUpdate(handler: (update: { revision: number; reset: boolean; text: string }) => void): () => void;
  onOperationEvent(handler: (payload: { requestId: string; event: WorkerEvent;
    source?: { index: number; total: number; inputPath: string } }) => void): () => void;
  onOperationResult(handler: (result: WorkerResult & {
    sourceBatch?: {
      completed: number; failed?: number; total: number; pausedBeforeNextSource?: boolean;
    };
  }) => void): () => void;
  onOperationError(handler: (error: OperationError) => void): () => void;
  onSessionStateError(handler: (error: { message: string }) => void): () => void;
}

declare global {
  interface Window {
    audioLibrary: AudioLibraryBridge;
  }
}

export {};

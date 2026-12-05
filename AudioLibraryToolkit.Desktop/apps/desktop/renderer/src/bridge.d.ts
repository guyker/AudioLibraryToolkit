import type {
  DuplicateReport,
  CatalogCollection,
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

export interface DuplicateSession {
  reportPath: string;
  completedAt: string;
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

interface AudioLibraryBridge {
  getSettings(): Promise<DesktopSettings>;
  saveSettings(settings: DesktopSettings): Promise<DesktopSettings>;
  savePauseScope(pauseScope: PauseScope): Promise<DesktopSettings>;
  getDuplicateSelectionProfiles(): Promise<DuplicateSelectionProfiles>;
  getDefaultDuplicateSelectionProfiles(): Promise<DuplicateSelectionProfiles>;
  saveDuplicateSelectionProfiles(profiles: DuplicateSelectionProfiles): Promise<DuplicateSelectionProfiles>;
  getOperationPaths(libraryPath: string, outputDirectory: string): Promise<{
    catalogDirectory: string;
    reportPath: string;
  }>;
  listCatalogCollections(requestId: string, onProgress: (progress: WorkerProgressSnapshot) => void):
    Promise<{ supported: boolean; collections: CatalogCollection[] }>;
  /** Deletes an orphan catalog folder (generated files only); rejects with the backend's reason. */
  removeCatalogCollection(catalogPath: string): Promise<{ catalogPath: string; removed: boolean; reason: string }>;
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
  openDuplicateReportPath(): Promise<string | null>;
  getLastDuplicateSession(catalogDirectory: string, catalogSetKey?: string): Promise<DuplicateSession | null>;
  /** Validated off the main thread; a new report replaces the previous snapshot. */
  loadDuplicateReport(reportPath: string, requestId: string): Promise<{
    id: number;
    status: DuplicateReport["status"];
    statistics: DuplicateReport["statistics"];
    groupCount: number;
  }>;
  cancelDuplicateReport(requestId: string): Promise<boolean>;
  /** A bounded batch of group JSON from the validated snapshot, without copying the full metadata graph. */
  readDuplicateReportGroups(id: number, offset: number): Promise<string[]>;
  openAlbumFolder(albumPath: string): Promise<void>;
  startOperation(request: {
    requestId: string;
    operation: WorkerOperation | "initializeConfig" | "resume" | "retryFailedItems";
    mode?: "preview" | "run";
    parameters: WorkerOperationParameters;
    inputPaths?: string[];
    catalogSetKey?: string;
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
    duplicateSessionError?: string;
    sourceBatch?: {
      completed: number; failed?: number; total: number; pausedBeforeNextSource?: boolean;
    };
  }) => void): () => void;
  onOperationError(handler: (error: OperationError) => void): () => void;
}

declare global {
  interface Window {
    audioLibrary: AudioLibraryBridge;
  }
}

export {};

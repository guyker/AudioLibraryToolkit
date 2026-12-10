import { app, BrowserWindow, dialog, ipcMain, powerSaveBlocker, shell } from "electron";
import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { tmpdir } from "node:os";
import { existsSync } from "node:fs";
import { readFile, mkdir, writeFile, copyFile, rename } from "node:fs/promises";
import path from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath, pathToFileURL } from "node:url";
import { createAlbumFolderGate, openReportedAlbumFolder } from "./album-folders.mjs";
import { createDuplicateReportReader } from "./duplicate-report-reader.mjs";
import { getOperationPaths } from "./operation-paths.mjs";
import { sourceBatchPaths, runSourceBatch } from "./source-batch.mjs";
import { resolveSourcePaths, requireSeparateSourcePaths, catalogReplacementPlan } from "./source-selection.mjs";
import { estimateSourceAlbums } from "./album-estimates.mjs";
import {
  createOperationShutdown,
  guardWindowClose,
  installAppWindowLifecycle,
} from "./operation-lifecycle.mjs";
import {
  defaultDuplicateSelectionProfiles,
  validateDuplicateSelectionProfiles,
} from "./duplicate-selection-profiles.mjs";
import { readFolderScopes, saveFolderScope } from "./folder-scopes.mjs";
import {
  clearSessionActiveOperation,
  readSessionState,
  saveSessionNotifications,
  setSessionActiveOperation,
} from "./session-state.mjs";
import { getUnpackagedToolkitCandidate } from "./worker-candidates.mjs";
import { defaultDesktopSettings, normalizeDesktopSettings, updatePauseScope } from "./ui-settings.mjs";

const currentDirectory = path.dirname(fileURLToPath(import.meta.url));
app.setName("AudioLibraryToolkit Desktop");
const albumFolders = createAlbumFolderGate();
const duplicateReports = createDuplicateReportReader(albumFolders);
const runningOperations = new Map();
const operationCompletions = new Map();
let operationStarting = false;
let operationStartSettled = Promise.resolve();
let resolveOperationStart;
let windowClosePending = false;
let quitSafetyPending = false;
let quitAfterSafety = false;
let safetyPromise;
let WorkerClient;
let WorkerRunControl;
let parseUnfinishedWork;
let parseCatalogInventory;
let parseDatabaseRecords;
const runControls = new Map();
let powerSaveBlockerId = null;
const logLimit = 200_000;
let operationLog = "";
let operationLogRevision = 0;
let mainWindow = null;
let logWindow = null;
let albumEstimateController;

function waitForOperation(requestId, timeoutMs) {
  const completion = operationCompletions.get(requestId);
  if (!runningOperations.has(requestId) || !completion) return Promise.resolve(true);
  let timer;
  return Promise.race([
    completion.promise.then(() => true),
    new Promise((resolve) => { timer = setTimeout(() => resolve(false), timeoutMs); }),
  ]).finally(() => clearTimeout(timer));
}

const settleActiveOperation = createOperationShutdown({
  getActiveOperation: () => {
    const requestId = runningOperations.keys().next().value;
    if (!requestId) return null;
    const state = runControls.get(requestId);
    return { requestId, pausable: !!state?.pausable && state.pauseSupported !== false };
  },
  requestPause: async (requestId) => {
    const state = runControls.get(requestId);
    if (!state?.pausable || state.pauseSupported === false) return false;
    if (!state.control.pause(state.pauseScope)) state.pendingScope = state.pauseScope;
    return true;
  },
  stop: async (requestId) => { runningOperations.get(requestId)?.abort(); },
  waitForCompletion: waitForOperation,
});

async function makeOperationsSafe() {
  if (safetyPromise) return safetyPromise;
  safetyPromise = (async () => {
    if (operationStarting) {
      let timer;
      const started = await Promise.race([
        operationStartSettled.then(() => true),
        new Promise((resolve) => { timer = setTimeout(() => resolve(false), 5000); }),
      ]).finally(() => clearTimeout(timer));
      if (!started || operationStarting) return false;
    }
    return settleActiveOperation();
  })();
  try {
    return await safetyPromise;
  } finally {
    safetyPromise = undefined;
  }
}

function notifyMainRenderer(channel, payload) {
  if (mainWindow && !mainWindow.isDestroyed() && !mainWindow.webContents.isDestroyed()) {
    mainWindow.webContents.send(channel, payload);
  }
}

function publishLog(text, reset = false) {
  operationLog = (reset ? text : operationLog + text).slice(-logLimit);
  const update = { revision: ++operationLogRevision, reset, text };
  for (const window of [mainWindow, logWindow]) {
    if (window && !window.isDestroyed()) {
      window.webContents.send("logs:update", update);
    }
  }
}

function loadRenderer(window, hash) {
  if (process.env.VITE_DEV_SERVER_URL) {
    const url = new URL(process.env.VITE_DEV_SERVER_URL);
    if (hash) url.hash = hash;
    void window.loadURL(url.href);
  } else {
    void window.loadFile(path.join(currentDirectory, "../build/renderer/index.html"), hash ? { hash } : {});
  }
}

const rendererPreferences = () => ({
  preload: path.join(currentDirectory, "preload.cjs"),
  contextIsolation: true,
  nodeIntegration: false,
  sandbox: true,
});

function openLogWindow() {
  if (logWindow && !logWindow.isDestroyed()) {
    if (logWindow.isMinimized()) logWindow.restore();
    logWindow.focus();
    return;
  }
  logWindow = new BrowserWindow({
    width: 1040,
    height: 680,
    minWidth: 760,
    minHeight: 360,
    backgroundColor: "#132126",
    title: "AudioLibraryToolkit logs",
    webPreferences: rendererPreferences(),
  });
  logWindow.on("closed", () => { logWindow = null; });
  loadRenderer(logWindow, "logs");
}

async function loadWorkerClient() {
  const moduleUrl = app.isPackaged
    ? pathToFileURL(path.join(process.resourcesPath, "worker-client", "index.js")).href
    : new URL("../../../packages/worker-client/dist/index.js", import.meta.url).href;
  ({ WorkerClient, WorkerRunControl, parseUnfinishedWork, parseCatalogInventory, parseDatabaseRecords } =
    await import(moduleUrl));
}

function settingsFile() {
  return path.join(app.getPath("userData"), "ui-settings.json");
}

function duplicateSelectionProfilesFile() {
  return path.join(app.getPath("userData"), "duplicate-selection-profiles.json");
}

function folderScopesFile() {
  return path.join(app.getPath("userData"), "folder-scopes.json");
}

function sessionStateFile() {
  return path.join(app.getPath("userData"), "session-state.json");
}

async function getSessionState() {
  const file = sessionStateFile();
  const { state, warning } = await readSessionState(file);
  const notifications = [...state.notifications];
  if (state.activeOperation) {
    const { operation, owner, connection } = state.activeOperation;
    notifications.push({
      id: randomUUID(),
      kind: "closedDuringOperation",
      owner,
      operation,
      createdAt: new Date().toISOString(),
      message: `The app closed while ${owner} was running. Check Unfinished work for saved progress.`,
      connection,
    });
  }
  if (warning) {
    notifications.push({
      id: randomUUID(),
      kind: "restoreWarning",
      createdAt: new Date().toISOString(),
      message: warning,
    });
  }
  if (state.activeOperation || warning) {
    const saved = await saveSessionNotifications(file, notifications);
    if (state.activeOperation) {
      const cleared = await setSessionActiveOperation(file, null);
      return { state: cleared };
    }
    return { state: saved };
  }
  return { state };
}


async function migrateLegacySettings() {
  const file = settingsFile();
  if (existsSync(file)) return;
  const legacy = path.join(app.getPath("appData"), "@audio-library", "desktop", "ui-settings.json");
  if (!existsSync(legacy)) return;
  await mkdir(path.dirname(file), { recursive: true });
  await copyFile(legacy, file);
}

async function getSettings() {
  await migrateLegacySettings();
  const file = settingsFile();
  if (!existsSync(file)) {
    return { ...defaultDesktopSettings };
  }
  const parsed = JSON.parse(await readFile(file, "utf8"));
  return normalizeDesktopSettings(parsed);
}

function workerCandidates() {
  const executableName = process.platform === "win32" ? "AudioLibraryToolkit.exe" : "AudioLibraryToolkit";
  const developmentCandidate = getUnpackagedToolkitCandidate(app.isPackaged, currentDirectory, process.platform);
  const candidates = [
    path.join(path.dirname(process.execPath), executableName),
    path.join(process.resourcesPath, executableName),
    ...(developmentCandidate ? [developmentCandidate] : []),
    path.resolve(process.cwd(), executableName),
    ...(process.env.PATH ?? "").split(path.delimiter)
      .filter(Boolean).slice(0, 64).map((directory) => path.join(directory, executableName)),
  ];
  return [...new Set(candidates.map((candidate) => path.resolve(candidate)))];
}

async function probeBackend(candidate) {
  if (!existsSync(candidate)) return false;
  return new Promise((resolve) => {
    const child = spawn(candidate, ["--worker"], {
      stdio: ["pipe", "pipe", "ignore"],
      windowsHide: true,
    });
    const lines = createInterface({ input: child.stdout });
    let compatible = false;
    let settled = false;
    const finish = (result) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      lines.close();
      resolve(result);
    };
    const timer = setTimeout(() => {
      child.kill();
      finish(false);
    }, 5000);
    lines.on("line", (line) => {
      try {
        const event = JSON.parse(line);
        if (event.type !== "ready" || event.protocolVersion !== 1 ||
            !Array.isArray(event.capabilities) || !event.capabilities.includes("readConfiguration")) {
          finish(false);
          child.kill();
          return;
        }
        compatible = true;
        child.stdin.end();
      } catch {
        finish(false);
        child.kill();
      }
    });
    child.on("error", () => finish(false));
    child.on("close", (code) => finish(compatible && code === 0));
  });
}

async function discoverBackend() {
  for (const candidate of workerCandidates()) {
    try {
      if (await probeBackend(candidate)) return candidate;
    } catch {
      // A candidate is selected only when it answers the worker protocol.
    }
  }
  return null;
}

async function runConfigurationOperation(operation, revision, patch, defaults = false) {
  const settings = await getSettings();
  if (!settings.backendPath) throw new Error("Choose or discover the AudioLibraryToolkit executable first.");
  if (!["readConfiguration", "validateConfiguration", "saveConfiguration",
        "checkConfigurationUpgrade", "migrateConfiguration"].includes(operation)) {
    throw new TypeError("Unsupported configuration operation.");
  }
  const parameters = {
    ...(settings.configPath.trim() ? { configPath: settings.configPath.trim() } : {}),
  };
  if (defaults) {
    // The public read operation returns built-in defaults for a missing path without creating a file.
    parameters.configPath = path.join(tmpdir(), `AudioLibraryToolkit-defaults-${randomUUID()}.json`);
    if (existsSync(parameters.configPath)) throw new Error("The defaults query path already exists.");
  }
  if (["migrateConfiguration", "validateConfiguration", "saveConfiguration"].includes(operation)) {
    if (typeof revision !== "string" || !revision) throw new TypeError("A configuration revision is required.");
    parameters.configRevision = revision;
  }
  if (operation === "validateConfiguration" || operation === "saveConfiguration") {
    if (typeof patch !== "object" || patch === null || Array.isArray(patch))
      throw new TypeError("A configuration patch object is required.");
    parameters.configurationPatch = JSON.stringify(patch);
  }
  const result = await new WorkerClient(settings.backendPath).run({ operation, parameters });
  if (result.status !== "succeeded") {
    throw new Error(result.stderr.trim() || "Backend configuration operation failed.");
  }
  const snapshot = JSON.parse(result.stdout);
  if (defaults && (snapshot.exists !== false || !snapshot.configuration ||
      typeof snapshot.configuration !== "object" || Array.isArray(snapshot.configuration))) {
    throw new Error("The selected backend did not return its built-in configuration defaults.");
  }
  return snapshot;
}

async function createDefaultBackendConfiguration() {
  const settings = await getSettings();
  if (!settings.backendPath) throw new Error("Choose or discover the AudioLibraryToolkit executable first.");
  const parameters = settings.configPath.trim() ? { configPath: settings.configPath.trim() } : {};
  const result = await new WorkerClient(settings.backendPath).run({
    operation: "initializeDefaultConfig",
    parameters,
  });
  if (result.status !== "succeeded") {
    throw new Error(result.stderr.trim() || "Backend configuration creation failed.");
  }
  return runConfigurationOperation("readConfiguration");
}

// Unfinished work (paused or abnormally stopped jobs) lives in the backend's per-user job state.
async function runUnfinishedWorkOperation(operation, jobId) {
  const settings = await getSettings();
  if (!settings.backendPath) return operation === "listUnfinishedWork" ? [] : null;
  if (operation !== "listUnfinishedWork" && (typeof jobId !== "string" || !/^[A-Za-z0-9_-]{1,96}$/.test(jobId))) {
    throw new TypeError("A job id is required.");
  }
  const client = new WorkerClient(settings.backendPath);
  const result = await client.run({
    operation,
    parameters: {
      ...(settings.configPath.trim() ? { configPath: settings.configPath.trim() } : {}),
      ...(operation === "listUnfinishedWork" ? { includeStale: true } : { jobId }),
    },
  }).catch((error) => {
    // A toolkit without unfinished-work support has nothing to list.
    if (operation === "listUnfinishedWork" && String(error?.message).includes("does not advertise support")) {
      return null;
    }
    throw error;
  });
  if (result === null) return [];
  if (result.status !== "succeeded") {
    throw new Error(result.stderr.trim() || result.stdout.trim() || `Backend ${operation} failed.`);
  }
  return operation === "listUnfinishedWork" ? parseUnfinishedWork(result.stdout) : result.stdout.trim();
}

async function listCatalogCollections(event, requestId) {
  const settings = await getSettings();
  if (!settings.backendPath) return { supported: false, collections: [] };
  const parameters = {
    ...(settings.outputDirectory.trim() ? { outputDirectory: settings.outputDirectory.trim() } : {}),
    ...(settings.configPath.trim() ? { configPath: settings.configPath.trim() } : {}),
  };
  let libraryIdFeature = false;
  let maintenanceFeature = false;
  let databaseFeature = false;
  let replacementFeature = false;
  let scopedReplacementFeature = false;
  const result = await new WorkerClient(settings.backendPath).run({ operation: "listCatalogs", parameters }, {
    onEvent: (workerEvent) => {
      if (workerEvent.type === "ready") {
        libraryIdFeature = workerEvent.features?.includes("duplicates.libraryIds.v1") ?? false;
        maintenanceFeature = workerEvent.features?.includes("catalogs.maintenance.v1") ?? false;
        databaseFeature = workerEvent.features?.includes("database.maintenance.v1") ?? false;
        replacementFeature = workerEvent.features?.includes("catalog.replace.v1") ?? false;
        scopedReplacementFeature = workerEvent.features?.includes("catalog.replace-scoped.v1") ?? false;
      }
      if (workerEvent.type === "progress" && workerEvent.progress &&
          workerEvent.progress.phase.startsWith("catalog.inventory") && !event.sender.isDestroyed()) {
        event.sender.send("catalogs:progress", { requestId, progress: workerEvent.progress });
      }
    },
  })
    .catch((error) => {
      if (String(error?.message).includes('does not advertise support for operation "listCatalogs"')) return null;
      throw error;
    });
  if (result === null) return { supported: false, collections: [] };
  if (result.status !== "succeeded") {
    throw new Error(result.stderr.trim() || result.stdout.trim() || "Backend catalog inventory failed.");
  }
  if (!libraryIdFeature) {
    throw new Error("The selected backend is incompatible: catalog inventory requires stable library IDs. " +
      "Update the AudioLibraryToolkit backend and reload collections.");
  }
  return { supported: true, maintenanceSupported: maintenanceFeature, databaseSupported: databaseFeature,
    replacementSupported: replacementFeature, scopedReplacementSupported: scopedReplacementFeature,
    collections: parseCatalogInventory(result.stdout) };
}

async function selectedConfiguredSources(libraryIds) {
  if (!Array.isArray(libraryIds) || !libraryIds.length ||
      libraryIds.some((id) => typeof id !== "string" || !id.trim()))
    throw new TypeError("Select configured collection IDs.");
  const snapshot = await runConfigurationOperation("readConfiguration");
  const libraries = snapshot.configuration.Library?.MediaDirectoryList ??
    snapshot.configuration.MediaDirectoryList ?? [];
  return libraryIds.map((id) => {
    const library = libraries.find((entry) => entry.LibraryId === id);
    if (!library?.mediaPath) throw new Error("A selected collection is no longer configured. Reload Settings.");
    return { libraryId: id, name: library.mediaName || library.mediaPath, sourcePath: library.mediaPath };
  });
}

async function planCatalogReplacement(event, libraryIds) {
  const sources = await selectedConfiguredSources(libraryIds);
  const resolved = await requireSeparateSourcePaths(sources.map((source) => source.sourcePath));
  const inventory = await listCatalogCollections(event, randomUUID());
  if (!inventory.supported) throw new Error("Update the backend to inspect saved collections before cataloging.");
  return { supported: inventory.replacementSupported === true,
    scopedSupported: inventory.scopedReplacementSupported === true,
    sources: catalogReplacementPlan(sources.map((source, index) => ({
      ...source, resolvedPath: resolved[index].resolvedPath,
    })), inventory.collections) };
}

async function runCatalogMaintenance(operation, libraryId, generation, backupPath = "") {
  const settings = await getSettings();
  if (!settings.backendPath) throw new Error("Choose the AudioLibraryToolkit backend first.");
  let maintenanceFeature = false;
  const parameters = {
    libraryId,
    generation,
    ...(operation === "deleteCatalog" ? { backupPath } : {}),
    ...(settings.outputDirectory.trim() ? { outputDirectory: settings.outputDirectory.trim() } : {}),
    ...(settings.configPath.trim() ? { configPath: settings.configPath.trim() } : {}),
  };
  const result = await new WorkerClient(settings.backendPath).run({ operation, parameters }, {
    onEvent: (workerEvent) => {
      if (workerEvent.type === "ready")
        maintenanceFeature = workerEvent.features?.includes("catalogs.maintenance.v1") ?? false;
    },
  });
  if (!maintenanceFeature)
    throw new Error("This backend does not support saved-catalog management. Update the toolkit backend.");
  if (result.status !== "succeeded")
    throw new Error(result.stderr.trim() || result.stdout.trim() || "Saved-catalog operation failed.");
  return result.stdout.trim();
}

async function deleteCatalogCollection(_event, libraryId, generation, name) {
  if (typeof libraryId !== "string" || !libraryId.trim() ||
      typeof generation !== "string" || !generation.trim())
    throw new TypeError("Invalid saved-catalog selection.");
  const safeName = (typeof name === "string" ? name : "collection")
    .replace(/[<>:"/\\|?*\x00-\x1f]/g, "-").trim() || "collection";
  const result = await dialog.showSaveDialog({
    title: "Back up catalog before removal",
    defaultPath: path.join(app.getPath("documents"), `${safeName}-catalog-backup.sqlite`),
    filters: [{ name: "SQLite database", extensions: ["sqlite", "db"] }],
  });
  if (result.canceled || !result.filePath) return null;
  return runCatalogMaintenance("deleteCatalog", libraryId, generation, result.filePath);
}

const databaseActions = new Set(["databaseInfo", "checkDatabase", "backupDatabase", "catalogStatistics",
  "missingFiles", "catalogFailures", "optimizeDatabase", "relocateCatalog", "pruneCatalog", "restoreDatabase"]);

function timestampForFile() {
  return new Date().toISOString().replace(/[:.]/g, "-").replace("T", "_").slice(0, 19);
}

async function chooseDatabaseBackup(title, stem) {
  const result = await dialog.showSaveDialog({
    title,
    defaultPath: path.join(app.getPath("documents"), `${stem}-${timestampForFile()}.sqlite`),
    filters: [{ name: "SQLite database", extensions: ["sqlite", "db"] }],
  });
  return result.canceled || !result.filePath ? null : result.filePath;
}

/** Runs one Database panel action; returns `{ canceled: true }` when the user dismissed a required dialog. */
async function runDatabaseAction(event, requestId, request) {
  if (typeof request !== "object" || request === null || !databaseActions.has(request.action))
    throw new TypeError("Invalid database action.");
  const { action } = request;
  const needsCollection = action === "relocateCatalog" || action === "pruneCatalog";
  if (needsCollection && (typeof request.libraryId !== "string" || !request.libraryId.trim() ||
      typeof request.generation !== "string" || !request.generation.trim()))
    throw new TypeError("Invalid saved-catalog selection.");
  if (request.libraryIds !== undefined && (!Array.isArray(request.libraryIds) ||
      !request.libraryIds.every((id) => typeof id === "string" && id.trim())))
    throw new TypeError("Invalid collection list.");
  const settings = await getSettings();
  if (!settings.backendPath) throw new Error("Choose the AudioLibraryToolkit backend first.");

  const parameters = {
    ...(settings.outputDirectory.trim() ? { outputDirectory: settings.outputDirectory.trim() } : {}),
    ...(settings.configPath.trim() ? { configPath: settings.configPath.trim() } : {}),
    ...(needsCollection ? { libraryId: request.libraryId, generation: request.generation } : {}),
    ...(request.libraryIds?.length ? { libraryIds: request.libraryIds } : {}),
  };
  const preview = action === "pruneCatalog" && request.preview === true;
  if (action === "backupDatabase") {
    const backupPath = await chooseDatabaseBackup("Back up catalog database", "catalog-backup");
    if (!backupPath) return { canceled: true };
    parameters.backupPath = backupPath;
  } else if (action === "pruneCatalog" && !preview) {
    const backupPath = await chooseDatabaseBackup("Back up catalog database before pruning", "catalog-before-prune");
    if (!backupPath) return { canceled: true };
    parameters.backupPath = backupPath;
  } else if (action === "relocateCatalog") {
    const picked = await dialog.showOpenDialog({
      title: "Choose the collection's new source folder", properties: ["openDirectory"],
    });
    if (picked.canceled || !picked.filePaths[0]) return { canceled: true };
    parameters.newRoot = picked.filePaths[0];
  } else if (action === "restoreDatabase") {
    const picked = await dialog.showOpenDialog({
      title: "Choose the database backup to restore", properties: ["openFile"],
      filters: [{ name: "SQLite database", extensions: ["sqlite", "db"] }],
    });
    if (picked.canceled || !picked.filePaths[0]) return { canceled: true };
    parameters.restorePath = picked.filePaths[0];
    const backupPath = await chooseDatabaseBackup(
      "Save a safety copy of the current database first", "catalog-before-restore");
    if (!backupPath) return { canceled: true };
    parameters.backupPath = backupPath;
  }

  publishLog(`[database] ${action}${preview ? " (preview)" : ""}\n`);
  const result = await new WorkerClient(settings.backendPath).run(
    { operation: action, parameters, ...(preview ? { mode: "preview" } : {}) }, {
      onEvent: (workerEvent) => {
        if (workerEvent.type === "progress" && workerEvent.progress && !event.sender.isDestroyed())
          event.sender.send("database:progress", { requestId, progress: workerEvent.progress });
      },
    });
  if (result.status !== "succeeded") {
    const message = result.stderr.trim() || result.stdout.trim() || `Database action ${action} failed.`;
    publishLog(`[database] ${action} failed: ${message}\n`);
    throw new Error(message);
  }
  return { records: parseDatabaseRecords(result.stdout) };
}

function updatePowerSaveBlocker() {
  // Long library runs must not be interrupted by system sleep; display sleep stays allowed.
  if (runningOperations.size > 0 && powerSaveBlockerId === null) {
    powerSaveBlockerId = powerSaveBlocker.start("prevent-app-suspension");
  } else if (runningOperations.size === 0 && powerSaveBlockerId !== null) {
    powerSaveBlocker.stop(powerSaveBlockerId);
    powerSaveBlockerId = null;
  }
}

async function saveSettings(value) {
  const validated = normalizeDesktopSettings(value);
  const file = settingsFile();
  await mkdir(path.dirname(file), { recursive: true });
  await writeFile(file, JSON.stringify(validated, null, 2), "utf8");
  return validated;
}

async function savePauseScope(pauseScope) {
  const current = await getSettings();
  return saveSettings(updatePauseScope(current, pauseScope));
}

async function getDuplicateSelectionProfiles() {
  const file = duplicateSelectionProfilesFile();
  if (!existsSync(file)) return defaultDuplicateSelectionProfiles();
  try {
    return validateDuplicateSelectionProfiles(JSON.parse(await readFile(file, "utf8")));
  } catch (error) {
    throw new Error(
      `The duplicate-selection profiles file is invalid (${file}). Repair or remove it to restore the defaults. ` +
      `${error instanceof Error ? error.message : String(error)}`,
    );
  }
}

async function saveDuplicateSelectionProfiles(value) {
  const validated = validateDuplicateSelectionProfiles(value);
  const file = duplicateSelectionProfilesFile();
  const temporary = `${file}.${process.pid}.tmp`;
  await mkdir(path.dirname(file), { recursive: true });
  await writeFile(temporary, JSON.stringify(validated, null, 2), "utf8");
  await rename(temporary, file);
  return validated;
}

async function openAlbumFolder(albumPath) {
  await openReportedAlbumFolder(albumFolders, albumPath, (folder) => shell.openPath(folder));
}

function isOperationRequest(value) {
  const operations = ["convert", "catalog", "duplicates", "trackDuplicates", "exportCatalogCsv",
    "listCatalogs", "repair", "initializeConfig", "resume", "retryFailedItems"];
  return typeof value === "object" && value !== null &&
    operations.includes(value.operation) &&
    typeof value.parameters === "object" && value.parameters !== null &&
    !Array.isArray(value.parameters) &&
    (value.mode === undefined || value.mode === "preview" || value.mode === "run");
}

async function clearActiveSessionOperation(requestId) {
  if (windowClosePending || quitSafetyPending) return;
  try {
    await clearSessionActiveOperation(sessionStateFile(), requestId);
  } catch (error) {
    notifyMainRenderer("session-state:error", {
      message: `Could not update the saved operation state: ${error instanceof Error ? error.message : String(error)}`,
    });
  }
}

function createWindow() {
  windowClosePending = false;
  mainWindow = new BrowserWindow({
    width: 1440,
    height: 920,
    minWidth: 980,
    minHeight: 680,
    backgroundColor: "#17252a",
    title: "AudioLibraryToolkit",
    webPreferences: rendererPreferences(),
  });
  guardWindowClose(mainWindow, {
    isBusy: () => operationStarting || runningOperations.size > 0,
    settle: makeOperationsSafe,
    onCloseRequest: () => { windowClosePending = true; },
    onFailure: (error) => {
      windowClosePending = false;
      dialog.showErrorBox("AudioLibraryToolkit is still working",
        error ? String(error) : "The active operation could not be paused or stopped safely. Keep the window open and try again.");
    },
  });
  // The log window is auxiliary; it must not keep the application alive.
  mainWindow.on("closed", () => {
    mainWindow = null;
    albumEstimateController?.abort();
    duplicateReports.clear();
    if (logWindow && !logWindow.isDestroyed()) logWindow.close();
  });
  loadRenderer(mainWindow, "");
}

ipcMain.handle("settings:get", getSettings);
ipcMain.handle("settings:save", (_event, value) => saveSettings(value));
ipcMain.handle("settings:save-pause-scope", (_event, value) => savePauseScope(value));
ipcMain.handle("duplicates:selection-profiles:get", getDuplicateSelectionProfiles);
ipcMain.handle("duplicates:selection-profiles:defaults", defaultDuplicateSelectionProfiles);
ipcMain.handle("duplicates:selection-profiles:save", (_event, value) => saveDuplicateSelectionProfiles(value));
ipcMain.handle("folder-scopes:get", () => readFolderScopes(folderScopesFile()));
ipcMain.handle("folder-scopes:save", (_event, key, excludedFolders) =>
  saveFolderScope(folderScopesFile(), key, excludedFolders));
ipcMain.handle("session-state:get", getSessionState);
ipcMain.handle("session-state:save-notifications", (_event, notifications) =>
  saveSessionNotifications(sessionStateFile(), notifications));
ipcMain.handle("operation:paths", (_event, libraryPath, outputDirectory) =>
  getOperationPaths(libraryPath, outputDirectory));
ipcMain.handle("catalogs:list", listCatalogCollections);
ipcMain.handle("sources:resolve", (_event, paths) => resolveSourcePaths(paths));
ipcMain.handle("catalogs:replacement-plan", planCatalogReplacement);
ipcMain.handle("catalogs:replacement-backup", (_event, name) => {
  if (typeof name !== "string" || !name.trim()) throw new TypeError("Choose a collection to catalog.");
  const safeName = name.replace(/[<>:"/\\|?*\x00-\x1f]/g, "-").trim().slice(0, 60);
  return chooseDatabaseBackup(`Back up database before cataloging "${name}"`,
    `${safeName}-before-replacement-${randomUUID().slice(0, 8)}`);
});
ipcMain.handle("sources:folders", async (_event, source, parent) => {
  const settings = await getSettings();
  if (!settings.backendPath) throw new Error("Select a backend before browsing library folders.");
  const selector = typeof source?.libraryId === "string"
    ? { libraryId: source.libraryId } : { inputPath: source?.inputPath };
  const result = await new WorkerClient(settings.backendPath).run({
    operation: "listSourceFolders",
    parameters: { ...selector, parent, ...(settings.configPath.trim() ? { configPath: settings.configPath.trim() } : {}) },
  });
  if (result.status !== "succeeded")
    throw new Error(result.stderr.trim() || result.stdout.trim() || "Could not list source folders.");
  for (const line of result.stdout.split(/\r?\n/)) {
    if (!line.startsWith('{"sourceFolders":')) continue;
    const { sourceFolders } = JSON.parse(line);
    if (Array.isArray(sourceFolders) && sourceFolders.every((name) => typeof name === "string")) return sourceFolders;
  }
  throw new Error("The backend did not return a folder list.");
});
ipcMain.handle("catalogs:forget", (_event, libraryId, generation) =>
  runCatalogMaintenance("forgetCatalog", libraryId, generation));
ipcMain.handle("catalogs:delete", deleteCatalogCollection);
ipcMain.handle("database:run", runDatabaseAction);
ipcMain.handle("sources:estimate-albums", async (_event, paths) => {
  albumEstimateController?.abort();
  const controller = new AbortController();
  albumEstimateController = controller;
  try {
    return await estimateSourceAlbums(paths, controller.signal);
  } finally {
    if (albumEstimateController === controller) albumEstimateController = undefined;
  }
});
ipcMain.handle("backend:discover", discoverBackend);
ipcMain.handle("backend:configuration:read", () => runConfigurationOperation("readConfiguration"));
ipcMain.handle("backend:configuration:defaults", async () =>
  (await runConfigurationOperation("readConfiguration", undefined, undefined, true)).configuration);
ipcMain.handle("backend:configuration:check-upgrade", () => runConfigurationOperation("checkConfigurationUpgrade"));
ipcMain.handle("backend:configuration:migrate", (_event, revision) =>
  runConfigurationOperation("migrateConfiguration", revision));
ipcMain.handle("backend:configuration:validate", (_event, revision, patch) =>
  runConfigurationOperation("validateConfiguration", revision, patch));
ipcMain.handle("backend:configuration:save", (_event, revision, patch) =>
  runConfigurationOperation("saveConfiguration", revision, patch));
ipcMain.handle("backend:configuration:create-default", createDefaultBackendConfiguration);
ipcMain.handle("dialog:directory", async () => {
  const result = await dialog.showOpenDialog({ properties: ["openDirectory"] });
  return result.canceled ? null : result.filePaths[0];
});
ipcMain.handle("dialog:file", async (_event, kind) => {
  const filters = kind === "backend"
    ? process.platform === "win32"
      ? [{ name: "AudioLibraryToolkit", extensions: ["exe"] }]
      : [{ name: "AudioLibraryToolkit", extensions: ["*"] }]
    : [{ name: "Configuration", extensions: ["json"] }];
  const result = await dialog.showOpenDialog({ properties: ["openFile"], filters });
  return result.canceled ? null : result.filePaths[0];
});
ipcMain.handle("dialog:save-duplicate-report", async () => {
  const result = await dialog.showSaveDialog({
    title: "Save duplicate report",
    defaultPath: path.join(app.getPath("documents"), "audio-library-duplicates.json"),
    filters: [{ name: "JSON report", extensions: ["json"] }],
  });
  return result.canceled ? null : result.filePath;
});
ipcMain.handle("dialog:save-track-duplicate-report", async (_event, defaultPath) => {
  const result = await dialog.showSaveDialog({
    title: "Save track-duplicate report",
    defaultPath: typeof defaultPath === "string" && defaultPath.trim()
      ? defaultPath : path.join(app.getPath("documents"), "audio-library-track-duplicates.json"),
    filters: [{ name: "JSON", extensions: ["json"] }],
  });
  return result.canceled ? null : result.filePath;
});
ipcMain.handle("duplicates:read-report", (_event, reportPath, requestId) => duplicateReports.load(reportPath, requestId));
ipcMain.handle("duplicates:cancel-report", (_event, requestId) => duplicateReports.cancel(requestId));
ipcMain.handle("duplicates:close-report", () => { duplicateReports.clear(); });
ipcMain.handle("duplicates:read-groups", (_event, id, offset) => duplicateReports.readGroups(id, offset));
ipcMain.handle("duplicates:open-album-folder", (_event, albumPath) => openAlbumFolder(albumPath));
ipcMain.handle("logs:get", () => ({ revision: operationLogRevision, text: operationLog }));
ipcMain.handle("logs:open-window", () => openLogWindow());
ipcMain.handle("operation:start", async (event, request) => {
  if (!isOperationRequest(request) || typeof request.requestId !== "string" ||
      request.requestId.length === 0) {
    throw new TypeError("Invalid operation request.");
  }
  if (windowClosePending || quitSafetyPending) {
    throw new Error("The desktop is closing. Reopen it before starting another operation.");
  }
  if (operationStarting || runningOperations.size > 0 || event.sender.isDestroyed()) {
    throw new Error("Another backend operation is already running.");
  }
  const inputPaths = sourceBatchPaths(request);
  operationStarting = true;
  operationStartSettled = new Promise((resolve) => { resolveOperationStart = resolve; });
  const requestId = request.requestId;
  publishLog("", true);
  try {
    const settings = await getSettings().catch((error) => {
      publishLog(String(error instanceof Error ? error.message : error));
      throw error;
    });
    if (!settings.backendPath) {
      const message = "Choose the AudioLibraryToolkit backend executable in Settings.";
      publishLog(message);
      throw new Error(message);
    }
    if (inputPaths) {
      const sourcePaths = request.inputLibraryIds
        ? (await selectedConfiguredSources(inputPaths)).map((source) => source.sourcePath) : inputPaths;
      await requireSeparateSourcePaths(sourcePaths);
    }
    if (windowClosePending || quitSafetyPending) {
      throw new Error("The desktop is closing. Reopen it before starting another operation.");
    }

    const owner = request.owner ?? (request.operation === "initializeConfig" ? "settings" :
      request.operation === "listCatalogs" ? "database" :
        request.operation === "resume" || request.operation === "retryFailedItems" ? "catalog" : request.operation);
    await setSessionActiveOperation(sessionStateFile(), {
      requestId,
      operation: request.operation,
      owner,
      startedAt: new Date().toISOString(),
      connection: { backendPath: settings.backendPath, configPath: settings.configPath },
    });
    const controller = new AbortController();
    const control = new WorkerRunControl();
    let resolveCompletion;
    const completion = new Promise((resolve) => { resolveCompletion = resolve; });
    operationCompletions.set(requestId, { promise: completion, resolve: resolveCompletion });
    runningOperations.set(requestId, controller);
    runControls.set(requestId, { control, pendingScope: null, pauseScope: settings.pauseScope,
      pausable: request.mode !== "preview" &&
        ["convert", "catalog", "repair", "resume", "retryFailedItems"].includes(request.operation),
      pauseSupported: null });
    updatePowerSaveBlocker();
    void (async () => {
      try {
        const client = new WorkerClient(settings.backendPath);
        const parameters = {
          ...request.parameters,
          ...(settings.configPath ? { configPath: settings.configPath } : {}),
        };
        const run = (workerRequest, onEvent) => client.run(workerRequest, {
          requestId,
          signal: controller.signal,
          control,
          onEvent: (workerEvent) => {
            // A pause requested before this run started (or between batch sources) applies now.
            const state = runControls.get(requestId);
            if (workerEvent.type === "ready") {
              state.pauseSupported = workerEvent.features?.includes("operation.pause.v1") ?? false;
              if (!state.pauseSupported && state.pendingScope && (windowClosePending || quitSafetyPending)) {
                state.pendingScope = null;
                controller.abort();
              }
            }
            if (workerEvent.type === "started" && state?.pendingScope && control.pause(state.pendingScope)) {
              state.pendingScope = null;
            }
            onEvent(workerEvent);
          },
        });
        const forwardEvent = (workerEvent, source) => {
          if (workerEvent.type === "output") publishLog(workerEvent.text);
          notifyMainRenderer("operation:event", { requestId, event: workerEvent, source });
        };
        const result = inputPaths
          ? await runSourceBatch({ ...request, parameters }, inputPaths, run, {
            signal: controller.signal,
            onSource: (source) => {
              const text = `\nSource ${source.index}/${source.total}: ${source.inputPath}\n`;
              publishLog(text);
              forwardEvent({ type: "output", stream: "stdout", protocolVersion: 1, requestId, text: "" }, source);
            },
            onEvent: forwardEvent,
            shouldPause: () => {
              const state = runControls.get(requestId);
              if (!state?.pendingScope) return false;
              state.pendingScope = null;
              return true;
            },
          })
          : await run({ operation: request.operation, parameters, mode: request.mode }, forwardEvent);
        if (result.stderr) publishLog("\n" + result.stderr);
        await clearActiveSessionOperation(requestId);
        notifyMainRenderer("operation:result", result);
      } catch (error) {
        const failure = {
          requestId,
          message: error instanceof Error ? error.message : String(error),
          diagnostics: error && typeof error === "object" && "diagnostics" in error
            ? String(error.diagnostics)
            : "",
        };
        publishLog("\n" + failure.message + "\n" + failure.diagnostics);
        await clearActiveSessionOperation(requestId);
        notifyMainRenderer("operation:error", failure);
      } finally {
        runningOperations.delete(requestId);
        runControls.delete(requestId);
        const completionState = operationCompletions.get(requestId);
        completionState?.resolve();
        operationCompletions.delete(requestId);
        updatePowerSaveBlocker();
      }
    })();
    return requestId;
  } finally {
    operationStarting = false;
    resolveOperationStart?.();
    resolveOperationStart = undefined;
  }
});
ipcMain.handle("operation:cancel", (_event, requestId) => {
  const controller = runningOperations.get(requestId);
  if (!controller) return false;
  controller.abort();
  return true;
});
ipcMain.handle("operation:pause", (_event, requestId) => {
  const state = runControls.get(requestId);
  if (!state?.pausable) return false;
  const pauseScope = state.pauseScope;
  if (!state.control.pause(pauseScope)) state.pendingScope = pauseScope;
  return true;
});
ipcMain.handle("jobs:list", () => runUnfinishedWorkOperation("listUnfinishedWork"));
ipcMain.handle("jobs:dismiss", (_event, jobId) => runUnfinishedWorkOperation("dismissUnfinishedWork", jobId));

app.whenReady()
  .then(async () => {
    await loadWorkerClient();
    createWindow();
    installAppWindowLifecycle(app, process.platform, () => BrowserWindow.getAllWindows().length, createWindow);
  })
  .catch((error) => {
    dialog.showErrorBox("AudioLibraryToolkit could not start", String(error));
    app.quit();
  });

app.on("before-quit", (event) => {
  if (quitAfterSafety || (!operationStarting && runningOperations.size === 0)) return;
  event.preventDefault();
  if (quitSafetyPending) return;
  quitSafetyPending = true;
  void makeOperationsSafe().then((safe) => {
    quitSafetyPending = false;
    if (!safe) {
      dialog.showErrorBox("AudioLibraryToolkit is still working",
        "The active operation could not be paused or stopped safely. Keep the application open and try again.");
      return;
    }
    quitAfterSafety = true;
    app.quit();
  }).catch((error) => {
    quitSafetyPending = false;
    dialog.showErrorBox("AudioLibraryToolkit is still working", String(error));
  });
});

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
import { estimateSourceAlbums } from "./album-estimates.mjs";
import {
  defaultDuplicateSelectionProfiles,
  validateDuplicateSelectionProfiles,
} from "./duplicate-selection-profiles.mjs";
import { getUnpackagedToolkitCandidate } from "./worker-candidates.mjs";

const currentDirectory = path.dirname(fileURLToPath(import.meta.url));
app.setName("AudioLibraryToolkit Desktop");
const albumFolders = createAlbumFolderGate();
const duplicateReports = createDuplicateReportReader(albumFolders);
const runningOperations = new Map();
let operationStarting = false;
let WorkerClient;
let WorkerRunControl;
let parseUnfinishedWork;
const runControls = new Map();
let powerSaveBlockerId = null;
const logLimit = 200_000;
let operationLog = "";
let operationLogRevision = 0;
let mainWindow = null;
let logWindow = null;
let albumEstimateController;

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
  ({ WorkerClient, WorkerRunControl, parseUnfinishedWork } = await import(moduleUrl));
}

function settingsFile() {
  return path.join(app.getPath("userData"), "ui-settings.json");
}

function duplicateSelectionProfilesFile() {
  return path.join(app.getPath("userData"), "duplicate-selection-profiles.json");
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
    return { backendPath: "", configPath: "", outputDirectory: "", libraryPath: "" };
  }
  const parsed = JSON.parse(await readFile(file, "utf8"));
  if (typeof parsed !== "object" || parsed === null ||
      typeof parsed.backendPath !== "string" ||
      typeof parsed.configPath !== "string" ||
      typeof parsed.outputDirectory !== "string") {
    throw new Error("The desktop settings file is invalid. Remove or repair ui-settings.json.");
  }
  return { ...parsed, libraryPath: typeof parsed.libraryPath === "string" ? parsed.libraryPath : "" };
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
      ...(operation === "listUnfinishedWork" ? {} : { jobId }),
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
  if (typeof value !== "object" || value === null ||
      typeof value.backendPath !== "string" ||
      typeof value.configPath !== "string" ||
      typeof value.outputDirectory !== "string" ||
      typeof value.libraryPath !== "string") {
    throw new TypeError("Settings must contain backendPath, configPath, outputDirectory, and libraryPath strings.");
  }
  const file = settingsFile();
  await mkdir(path.dirname(file), { recursive: true });
  await writeFile(file, JSON.stringify(value, null, 2), "utf8");
  return value;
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
  const operations = ["convert", "scan", "duplicates", "databaseImport", "repair", "initializeConfig",
    "resume", "retryFailedItems"];
  return typeof value === "object" && value !== null &&
    operations.includes(value.operation) &&
    typeof value.parameters === "object" && value.parameters !== null &&
    !Array.isArray(value.parameters) &&
    (value.mode === undefined || value.mode === "preview" || value.mode === "run");
}

function createWindow() {
  mainWindow = new BrowserWindow({
    width: 1440,
    height: 920,
    minWidth: 980,
    minHeight: 680,
    backgroundColor: "#17252a",
    title: "AudioLibraryToolkit",
    webPreferences: rendererPreferences(),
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
ipcMain.handle("duplicates:selection-profiles:get", getDuplicateSelectionProfiles);
ipcMain.handle("duplicates:selection-profiles:defaults", defaultDuplicateSelectionProfiles);
ipcMain.handle("duplicates:selection-profiles:save", (_event, value) => saveDuplicateSelectionProfiles(value));
ipcMain.handle("operation:paths", (_event, libraryPath, outputDirectory) =>
  getOperationPaths(libraryPath, outputDirectory));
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
ipcMain.handle("duplicates:read-report", (_event, reportPath) => duplicateReports.load(reportPath));
ipcMain.handle("duplicates:read-groups", (_event, id, offset) => duplicateReports.readGroups(id, offset));
ipcMain.handle("duplicates:open-album-folder", (_event, albumPath) => openAlbumFolder(albumPath));
ipcMain.handle("logs:get", () => ({ revision: operationLogRevision, text: operationLog }));
ipcMain.handle("logs:open-window", () => openLogWindow());
ipcMain.handle("operation:start", async (event, request) => {
  if (!isOperationRequest(request) || typeof request.requestId !== "string" ||
      request.requestId.length === 0) {
    throw new TypeError("Invalid operation request.");
  }
  if (operationStarting || runningOperations.size > 0) {
    throw new Error("Another backend operation is already running.");
  }
  const inputPaths = sourceBatchPaths(request);
  operationStarting = true;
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

    const controller = new AbortController();
    const control = new WorkerRunControl();
    runningOperations.set(requestId, controller);
    runControls.set(requestId, { control, pendingScope: null });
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
            if (workerEvent.type === "started" && state?.pendingScope && control.pause(state.pendingScope)) {
              state.pendingScope = null;
            }
            onEvent(workerEvent);
          },
        });
        const forwardEvent = (workerEvent, source) => {
          if (workerEvent.type === "output") publishLog(workerEvent.text);
          if (!event.sender.isDestroyed()) {
            event.sender.send("operation:event", { requestId, event: workerEvent, source });
          }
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
          })
          : await run({ operation: request.operation, parameters, mode: request.mode }, forwardEvent);
        if (result.stderr) publishLog("\n" + result.stderr);
        if (!event.sender.isDestroyed()) event.sender.send("operation:result", result);
      } catch (error) {
        const failure = {
          requestId,
          message: error instanceof Error ? error.message : String(error),
          diagnostics: error && typeof error === "object" && "diagnostics" in error
            ? String(error.diagnostics)
            : "",
        };
        publishLog("\n" + failure.message + "\n" + failure.diagnostics);
        if (!event.sender.isDestroyed()) event.sender.send("operation:error", failure);
      } finally {
        runningOperations.delete(requestId);
        runControls.delete(requestId);
        updatePowerSaveBlocker();
      }
    })();
    return requestId;
  } finally {
    operationStarting = false;
  }
});
ipcMain.handle("operation:cancel", (_event, requestId) => {
  const controller = runningOperations.get(requestId);
  if (!controller) return false;
  controller.abort();
  return true;
});
ipcMain.handle("operation:pause", (_event, requestId, scope) => {
  const state = runControls.get(requestId);
  if (!state) return false;
  const pauseScope = scope === "item" ? "item" : "album";
  if (!state.control.pause(pauseScope)) state.pendingScope = pauseScope;
  return true;
});
ipcMain.handle("jobs:list", () => runUnfinishedWorkOperation("listUnfinishedWork"));
ipcMain.handle("jobs:dismiss", (_event, jobId) => runUnfinishedWorkOperation("dismissUnfinishedWork", jobId));

app.whenReady()
  .then(async () => {
    await loadWorkerClient();
    createWindow();
    app.on("activate", () => {
      if (BrowserWindow.getAllWindows().length === 0) createWindow();
    });
  })
  .catch((error) => {
    dialog.showErrorBox("AudioLibraryToolkit could not start", String(error));
    app.quit();
  });

app.on("window-all-closed", () => {
  if (process.platform !== "darwin") app.quit();
});

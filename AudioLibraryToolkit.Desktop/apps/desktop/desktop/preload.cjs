const { contextBridge, ipcRenderer } = require("electron");

contextBridge.exposeInMainWorld("audioLibrary", {
  getSettings: () => ipcRenderer.invoke("settings:get"),
  saveSettings: (settings) => ipcRenderer.invoke("settings:save", settings),
  savePauseScope: (pauseScope) => ipcRenderer.invoke("settings:save-pause-scope", pauseScope),
  getDuplicateSelectionProfiles: () => ipcRenderer.invoke("duplicates:selection-profiles:get"),
  getDefaultDuplicateSelectionProfiles: () => ipcRenderer.invoke("duplicates:selection-profiles:defaults"),
  saveDuplicateSelectionProfiles: (profiles) =>
    ipcRenderer.invoke("duplicates:selection-profiles:save", profiles),
  getFolderScopes: () => ipcRenderer.invoke("folder-scopes:get"),
  saveFolderScope: (key, excludedFolders) =>
    ipcRenderer.invoke("folder-scopes:save", key, excludedFolders),
  getSessionState: () => ipcRenderer.invoke("session-state:get"),
  saveSessionNotifications: (notifications) =>
    ipcRenderer.invoke("session-state:save-notifications", notifications),
  getOperationPaths: (libraryPath, outputDirectory) =>
    ipcRenderer.invoke("operation:paths", libraryPath, outputDirectory),
  listSourceFolders: (source, parent) => ipcRenderer.invoke("sources:folders", source, parent),
  resolveSourcePaths: (paths) => ipcRenderer.invoke("sources:resolve", paths),
  planCatalogReplacement: (libraryIds) => ipcRenderer.invoke("catalogs:replacement-plan", libraryIds),
  pickCatalogReplacementBackup: (name) => ipcRenderer.invoke("catalogs:replacement-backup", name),
  listCatalogCollections: (requestId, onProgress) => {
    const listener = (_event, payload) => {
      if (payload.requestId === requestId) onProgress(payload.progress);
    };
    ipcRenderer.on("catalogs:progress", listener);
    return ipcRenderer.invoke("catalogs:list", requestId)
      .finally(() => ipcRenderer.removeListener("catalogs:progress", listener));
  },
  forgetCatalogCollection: (libraryId, generation) =>
    ipcRenderer.invoke("catalogs:forget", libraryId, generation),
  deleteCatalogCollection: (libraryId, generation, name) =>
    ipcRenderer.invoke("catalogs:delete", libraryId, generation, name),
  runDatabaseAction: (requestId, request, onProgress) => {
    const listener = (_event, payload) => {
      if (payload.requestId === requestId && onProgress) onProgress(payload.progress);
    };
    ipcRenderer.on("database:progress", listener);
    return ipcRenderer.invoke("database:run", requestId, request)
      .finally(() => ipcRenderer.removeListener("database:progress", listener));
  },
  estimateSourceAlbums: (paths) => ipcRenderer.invoke("sources:estimate-albums", paths),
  pickDirectory: () => ipcRenderer.invoke("dialog:directory"),
  pickFile: (kind) => ipcRenderer.invoke("dialog:file", kind),
  discoverBackend: () => ipcRenderer.invoke("backend:discover"),
  readBackendConfiguration: () => ipcRenderer.invoke("backend:configuration:read"),
  readBackendConfigurationDefaults: () => ipcRenderer.invoke("backend:configuration:defaults"),
  checkConfigurationUpgrade: () => ipcRenderer.invoke("backend:configuration:check-upgrade"),
  migrateConfiguration: (revision) => ipcRenderer.invoke("backend:configuration:migrate", revision),
  validateBackendConfiguration: (revision, patch) =>
    ipcRenderer.invoke("backend:configuration:validate", revision, patch),
  saveBackendConfiguration: (revision, patch) =>
    ipcRenderer.invoke("backend:configuration:save", revision, patch),
  createDefaultBackendConfiguration: () =>
    ipcRenderer.invoke("backend:configuration:create-default"),
  saveDuplicateReportPath: () => ipcRenderer.invoke("dialog:save-duplicate-report"),
  saveTrackDuplicateReportPath: (defaultPath) =>
    ipcRenderer.invoke("dialog:save-track-duplicate-report", defaultPath),
  loadDuplicateReport: (reportPath, requestId) => ipcRenderer.invoke("duplicates:read-report", reportPath, requestId),
  cancelDuplicateReport: (requestId) => ipcRenderer.invoke("duplicates:cancel-report", requestId),
  closeDuplicateReport: () => ipcRenderer.invoke("duplicates:close-report"),
  readDuplicateReportGroups: (id, offset) => ipcRenderer.invoke("duplicates:read-groups", id, offset),
  openAlbumFolder: (albumPath) => ipcRenderer.invoke("duplicates:open-album-folder", albumPath),
  startOperation: (request) => ipcRenderer.invoke("operation:start", request),
  cancelOperation: (requestId) => ipcRenderer.invoke("operation:cancel", requestId),
  pauseOperation: (requestId) => ipcRenderer.invoke("operation:pause", requestId),
  listUnfinishedWork: () => ipcRenderer.invoke("jobs:list"),
  dismissUnfinishedWork: (jobId) => ipcRenderer.invoke("jobs:dismiss", jobId),
  getLogs: () => ipcRenderer.invoke("logs:get"),
  openLogWindow: () => ipcRenderer.invoke("logs:open-window"),
  onLogUpdate: (handler) => {
    const listener = (_event, payload) => handler(payload);
    ipcRenderer.on("logs:update", listener);
    return () => ipcRenderer.removeListener("logs:update", listener);
  },
  onOperationEvent: (handler) => {
    const listener = (_event, payload) => handler(payload);
    ipcRenderer.on("operation:event", listener);
    return () => ipcRenderer.removeListener("operation:event", listener);
  },
  onOperationResult: (handler) => {
    const listener = (_event, payload) => handler(payload);
    ipcRenderer.on("operation:result", listener);
    return () => ipcRenderer.removeListener("operation:result", listener);
  },
  onOperationError: (handler) => {
    const listener = (_event, payload) => handler(payload);
    ipcRenderer.on("operation:error", listener);
    return () => ipcRenderer.removeListener("operation:error", listener);
  },
  onSessionStateError: (handler) => {
    const listener = (_event, payload) => handler(payload);
    ipcRenderer.on("session-state:error", listener);
    return () => ipcRenderer.removeListener("session-state:error", listener);
  },
});

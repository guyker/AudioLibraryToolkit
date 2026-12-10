import assert from "node:assert/strict";
import { mkdtempSync, writeFileSync, unlinkSync, rmdirSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { app, BrowserWindow } from "electron";
import { defaultDuplicateSelectionProfiles } from "../desktop/duplicate-selection-profiles.mjs";

function installBridge(profiles, repeatedSources = false, tooltipFixture = false, overlappingSources = false,
  selectionFixture = "", slowRecovery = false, quickRepairFixture = false) {
  let operationResult;
  let operationEvent;
  const flacSettings = (extraEncoderOptions) => ({
    SampleRateMode: "fixed", SampleRateHz: 44100, BitDepthMode: "fixed", BitsPerSample: 16,
    Channels: { Downmix: "keep", MatrixEncoding: "none", CenterMixLevel: 0.707107, SurroundMixLevel: 0.707107,
      LfeMixLevel: 0, AssumeLayout: "auto" },
    CompressionLevel: -1, Encoder: { FrameSize: 0 }, ExtraEncoderOptions: extraEncoderOptions, ExistingFlac: "reencode",
    Sources: { ExtraFormats: [], LossySources: "copy", Hdcd: false, RemovePreEmphasis: false, DsdSampleRateHz: 0,
      DsdGainDb: 0, DsdLowPassHz: 0 },
    Tags: { NormalizeKeys: false, EncoderTag: "keep", ReplayGain: "keep" },
    Cue: "keep",
    Artwork: { MaxSize: 0, JpegQuality: 2, FrontCoverOnly: false, EmbedFolderArt: false },
    Resampler: { Engine: "swr", DitherMethod: "triangular", FilterSize: 32, PhaseShift: 10,
      LinearInterpolation: true, ExactRational: true, Cutoff: 0, Precision: 20 },
  });
  let snapshot = { path: "generated-config.json", revision: "fixture", exists: true, configuration: {
    Version: "1.11.0",
    Library: { OutDirectory: "C:\\generated-output", MediaDirectoryList: [
      { LibraryId: "f48c8cc2-4e8d-4c54-9ab8-0ad4a51e0841", mediaPath: "C:\\fixture\\First",
        mediaName: "First", isActive: true },
      { LibraryId: "d0d5f688-4e8d-4c54-9ab8-0ad4a51e0841", mediaPath: "C:\\fixture\\Second",
        mediaName: "Second", isActive: false, custom: 7 },
    ] },
    Scan: { ScanTier: "analysis", ScanFlacMetadataArchives: "binary" },
    Tools: { FFmpeg: { Flac: flacSettings({ lpc_type: 2 }),
      Mp3: { VbrQuality: 6 } } },
  } };
  if (repeatedSources)
    snapshot.configuration.Library.MediaDirectoryList[1].mediaPath = "C:\\fixture\\First";
  if (overlappingSources)
    snapshot.configuration.Library.MediaDirectoryList[1].mediaPath = "C:\\fixture\\First\\Nested";
  if (repeatedSources || overlappingSources)
    snapshot.configuration.Library.MediaDirectoryList[1].isActive = true;
  if (selectionFixture) {
    snapshot.configuration.Library.MediaDirectoryList[1].mediaPath = "C:\\fixture\\First\\Nested";
    snapshot.configuration.Library.MediaDirectoryList[1].isActive = selectionFixture === "enabled-overlap";
    snapshot.configuration.Library.MediaDirectoryList.push(
      { LibraryId: "unrelated-fixture", mediaPath: "C:\\fixture\\Unrelated", mediaName: "Unrelated", isActive: true },
      { LibraryId: "missing-fixture", mediaPath: "C:\\fixture\\Missing", mediaName: "Missing", isActive: false });
  }
  if (tooltipFixture) snapshot.configuration.Scan.Incremental = true;
  const copy = () => structuredClone(snapshot);
  window.addDuplicateRoot = () => {
    snapshot.configuration.Library.MediaDirectoryList.push({
      ...snapshot.configuration.Library.MediaDirectoryList[0],
      LibraryId: "ac210ac4-2355-487d-bd1f-ce7b425924bd", mediaName: "Duplicate root",
    });
    snapshot.revision += "-duplicate";
  };
  const merge = (target, patch) => {
    for (const [key, value] of Object.entries(patch)) {
      if (value && typeof value === "object" && !Array.isArray(value) && key !== "ExtraEncoderOptions")
        merge(target[key] ??= {}, value);
      else target[key] = structuredClone(value);
    }
  };
  window.defaultReads = 0;
  window.saveCount = 0;
  window.savedSecondSourceScope = JSON.stringify([
    "generated-config.json", "convert", "d0d5f688-4e8d-4c54-9ab8-0ad4a51e0841", "C:\\fixture\\Second",
  ]);
  window.staleFirstSourceScope = JSON.stringify([
    "generated-config.json", "convert", "f48c8cc2-4e8d-4c54-9ab8-0ad4a51e0841", "C:\\fixture\\OldFirst",
  ]);
  window.folderScopeStore = { version: 1, scopes: {
    [window.savedSecondSourceScope]: ["Album"], [window.staleFirstSourceScope]: ["Album"],
  } };
  window.folderScopeSaveCount = 0;
  window.sessionSaveCount = 0;
  window.operations = [];
  window.estimateRequests = [];
  window.jobListCalls = 0;
  window.holdUnfinishedWork = slowRecovery;
  window.runPrompts = [];
  window.restorePrompts = [];
  window.desktopSettings = { backendPath: "fixture-backend", configPath: "generated-config.json",
    outputDirectory: "", libraryPath: "", pauseScope: "album" };
  window.confirm = (message) => {
    if (message.startsWith("Restore defaults")) {
      window.restorePrompts.push(message);
      return !window.rejectRestore;
    }
    window.runPrompts.push(message);
    return !window.rejectRunPrompt;
  };
  window.audioLibrary = {
    getSessionState: async () => ({
      state: JSON.parse(localStorage.getItem("audio-library-session-state") ||
        '{"version":1,"notifications":[],"activeOperation":null}'),
    }),
    saveSessionNotifications: async (notifications) => {
      window.sessionSaveCount++;
      const state = JSON.parse(localStorage.getItem("audio-library-session-state") ||
        '{"version":1,"notifications":[],"activeOperation":null}');
      state.notifications = structuredClone(notifications);
      localStorage.setItem("audio-library-session-state", JSON.stringify(state));
      return state;
    },
    onSessionStateError: () => () => {},
    resolveSourcePaths: async (paths) => paths.map((path) => path === "C:\\fixture\\Missing"
      ? { path, error: `Cannot check source folder "${path}": ENOENT` }
      : { path, resolvedPath: path }),
    planCatalogReplacement: async (ids) => ({
      supported: window.replacementSupported !== false,
      scopedSupported: window.scopedReplacementSupported !== false,
      sources: ids.map((libraryId) => {
        const source = snapshot.configuration.Library.MediaDirectoryList.find((entry) => entry.LibraryId === libraryId);
        return { libraryId, name: source.mediaName, sourcePath: source.mediaPath,
          collections: window.replacementCollectionsByLibraryId?.[libraryId] ?? window.replacementCollections ?? [] };
      }),
    }),
    pickCatalogReplacementBackup: async () => window.cancelReplacementBackup ? null : "C:\\backup\\before-replacement.sqlite",
    getSettings: async () => structuredClone(window.desktopSettings),
    getFolderScopes: async () => structuredClone(window.folderScopeStore),
    saveFolderScope: async (key, excludedFolders) => {
      window.folderScopeSaveCount++;
      if (excludedFolders.length) window.folderScopeStore.scopes[key] = structuredClone(excludedFolders);
      else delete window.folderScopeStore.scopes[key];
      return structuredClone(window.folderScopeStore);
    },
    listSourceFolders: async (_source, parent) => parent === "" ? ["Album", "Other",
      ...(window.longFolderFixture ? ["Very long folder name ".repeat(12)] : [])] :
      parent === "Album" ? ["Bonus"] : [],
    listCatalogCollections: async () => ({ supported: tooltipFixture || quickRepairFixture,
      databaseSupported: quickRepairFixture, collections: tooltipFixture || quickRepairFixture ? [{
      libraryId: "f48c8cc2-4e8d-4c54-9ab8-0ad4a51e0841", name: "First",
      sourcePath: "C:\\fixture\\First", catalogPath: "C:\\generated-output\\catalog.sqlite",
      status: "ready", contentKey: "fixture:1", albumCount: 12, trackCount: 120,
    }] : [] }),
    runDatabaseAction: async (_id, request) => ({ records: quickRepairFixture && request.action === "catalogFailures"
      ? [{ type: "catalogFailures", libraryId: "f48c8cc2-4e8d-4c54-9ab8-0ad4a51e0841", name: "First",
        sourcePath: "C:\\fixture\\First", failed: 1, truncated: false, failures: [
          { path: "Album/failed.flac", code: "flac.duplicate-comments", message: "Duplicate comments",
            attempts: 1, hasPreviousRecord: true },
        ] }] : [] }),
    saveSettings: async (settings) => {
      window.desktopSettings = structuredClone(settings);
      return structuredClone(settings);
    },
    savePauseScope: async (pauseScope) => {
      window.desktopSettings = { ...window.desktopSettings, pauseScope };
      return structuredClone(window.desktopSettings);
    },
    pauseOperation: async () => window.pauseAccepted !== false,
    listUnfinishedWork: async () => {
      window.jobListCalls++;
      if (window.holdUnfinishedWork) await new Promise((resolve) => {
        window.releaseUnfinishedWork = () => {
          window.holdUnfinishedWork = false;
          window.releaseUnfinishedWork = undefined;
          resolve();
        };
      });
      if (window.rejectUnfinishedWork) throw Error("Fixture saved-job listing failed");
      return structuredClone(window.unfinishedJobs ?? []);
    },
    dismissUnfinishedWork: async (jobId) => {
      if (window.holdDismissal) await new Promise((resolve) => {
        window.releaseDismissal = () => { window.holdDismissal = false; resolve(); };
      });
      window.unfinishedJobs = window.unfinishedJobs.filter((job) => job.jobId !== jobId);
      return "Dismissed saved conversion. If an in-progress marker remains, choose another output folder.";
    },
    getDuplicateSelectionProfiles: async () => {
      const edited = structuredClone(profiles);
      edited.profiles[0].scoreMargin = 15;
      edited.profiles[0].protectedRoots = ["C:\\fixture\\Protected"];
      return edited;
    },
    getDefaultDuplicateSelectionProfiles: async () => structuredClone(profiles),
    saveDuplicateSelectionProfiles: async (value) => {
      window.savedProfiles = value;
      return value;
    },
    readBackendConfiguration: async () => copy(),
    readBackendConfigurationDefaults: async () => {
      window.defaultReads++;
      if (window.failDefaults) throw Error("Fixture backend defaults unavailable");
      return {
        Library: { OutDirectory: "", MediaDirectoryList: [] },
        Scan: { ScanTier: "catalog", ScanFlacMetadataArchives: "none" },
        Tools: { FFmpeg: { Flac: flacSettings({}), Mp3: { VbrQuality: 0 } } },
      };
    },
    validateBackendConfiguration: async () => copy(),
    saveBackendConfiguration: async (revision, patch) => {
      if (revision !== snapshot.revision) throw Error("Stale fixture revision");
      merge(snapshot.configuration, patch);
      snapshot.revision += "-saved";
      window.saveCount++;
      window.savedPatch = structuredClone(patch);
      return copy();
    },
    pickDirectory: async () => "C:\\fixture\\Third",
    getOperationPaths: async () => ({ catalogDirectory: "C:\\generated-output\\catalog", reportPath: "report.json" }),
    estimateSourceAlbums: async (paths) => {
      window.estimateRequests.push(paths);
      if (paths.includes("C:\\fixture\\Obsolete"))
        await new Promise((resolve) => { window.releaseEstimate = resolve; });
      return paths.map((path) => path.endsWith("Third") ? { path, error: "Fixture access denied" }
        : { path, count: paths.includes("C:\\fixture\\Obsolete") ? 999 : 12 });
    },
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: () => () => {},
    onOperationEvent: (handler) => { operationEvent = handler; return () => {}; },
    onOperationError: () => () => {},
    onOperationResult: (handler) => { operationResult = handler; return () => {}; },
    startOperation: async (request) => {
      if (window.rejectStartOperation) throw Error("Fixture worker launch failed");
      window.operation = request;
      window.operations.push(request);
      window.emitEvent = (event) => operationEvent({ requestId: request.requestId, event });
      window.emitSourceProgress = (index, sequence, overallFraction) => operationEvent({
        requestId: request.requestId,
        source: { index, total: request.inputPaths.length, inputPath: request.inputPaths[index - 1] },
        event: { type: "progress", progress: { sequence, overallFraction, label: "Fixture scan",
          completed: 1, total: 2, unit: "albums", phaseElapsedMs: 1, phase: "fixture", phaseId: "fixture" } },
      });
      window.completeOperation = () => operationResult({ requestId: request.requestId, status: "succeeded", exitCode: 0 });
      window.pauseResult = () => operationResult({ requestId: request.requestId, status: "paused", exitCode: 0 });
      window.failOperation = (stderr) => operationResult({
        requestId: request.requestId, status: "failed", exitCode: 1, stderr,
      });
      if (!window.holdOperation) queueMicrotask(window.completeOperation);
      return request.requestId;
    },
  };
}

async function libraryLayout() {
  const start = performance.now();
  while (!document.querySelector(".library-row")) {
    if (performance.now() - start > 5000) throw Error("Library rows did not load");
    await new Promise((resolve) => setTimeout(resolve, 10));
  }
  await document.fonts.ready;
  return [...document.querySelectorAll(".library-row")].map((row) => {
    const name = row.querySelector(".library-name input").getBoundingClientRect();
    const path = row.querySelector(".library-path input").getBoundingClientRect();
    const toggle = row.querySelector(".library-switch-track").getBoundingClientRect();
    const remove = row.querySelector(".library-remove-button");
    return { nameTop: name.top, pathTop: path.top, pathWidth: path.width, toggleWidth: toggle.width,
      removeIcon: !!remove?.querySelector("svg"), removeLabel: remove?.getAttribute("aria-label"),
      removeWidth: remove?.getBoundingClientRect().width, removeHeight: remove?.getBoundingClientRect().height,
      height: row.getBoundingClientRect().height, scrollWidth: row.scrollWidth, clientWidth: row.clientWidth };
  });
}

async function settingsTabsLayout(expectedWidth) {
  const start = performance.now();
  while (expectedWidth && innerWidth !== expectedWidth) {
    if (performance.now() - start > 5000) throw Error("Settings viewport did not resize");
    await new Promise((resolve) => setTimeout(resolve, 10));
  }
  await document.fonts.ready;
  const tabs = document.querySelector(".settings-tabs");
  const bounds = tabs.getBoundingClientRect();
  const workbench = document.querySelector(".workbench");
  const style = getComputedStyle(workbench);
  return {
    scrollWidth: tabs.scrollWidth, clientWidth: tabs.clientWidth,
    tabWidth: bounds.width,
    availableWidth: workbench.clientWidth - parseFloat(style.paddingLeft) - parseFloat(style.paddingRight),
    panelWidth: document.querySelector(".configuration-panel").getBoundingClientRect().width,
    groups: [...tabs.querySelectorAll('[role="tab"]')].map((button) => {
      const rect = button.getBoundingClientRect();
      return { label: button.textContent, top: rect.top,
        visible: rect.left >= bounds.left && rect.right <= bounds.right + 1 &&
          rect.top >= bounds.top && rect.bottom <= bounds.bottom + 1 &&
          button.scrollWidth <= button.clientWidth };
    }),
  };
}

async function exercisePauseSettings() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Pause UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (text) => [...document.querySelectorAll("button")]
    .find((item) => item.textContent.trim() === text);
  const policy = () => document.querySelector('[aria-label="Pause policy"]');
  const target = () => [...document.querySelectorAll(".operation-form select")]
    .find((select) => [...select.options].some((option) => option.value === "opus"));
  const input = (element, value) => {
    Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(element, value);
    element.dispatchEvent(new Event("input", { bubbles: true }));
  };
  await until(() => document.querySelector('.run-source-list input[name="operation-source"]:checked'));
  await until(() => window.jobListCalls >= 1);
  await until(() => window.releaseUnfinishedWork);
  const startupStatus = document.querySelector('[aria-label="Unfinished work"] .busy-status[role="status"]');
  if (!startupStatus?.textContent.includes("Checking for saved jobs before starting new work") ||
      [...document.querySelectorAll('[aria-label="Unfinished work"] button')].length ||
      !button("Preview plan").disabled) {
    throw Error("Startup recovery discovery must be a non-interactive status and prevent starting a competing job");
  }
  button("Preview plan").click();
  if (window.operations.length) throw Error("New work started before recovery discovery finished");
  window.releaseUnfinishedWork();
  await until(() => !document.querySelector('[aria-label="Unfinished work"]'));
  target().value = "flac";
  target().dispatchEvent(new Event("change", { bubbles: true }));
  const sessionCompression = await until(() => document.getElementById("session-Tools.FFmpeg.Flac.CompressionLevel"));
  input(sessionCompression, "8");
  await until(() => document.querySelector(".session-settings-status")?.textContent.startsWith("1 setting differs"));
  document.querySelector(".settings-link").click();
  await until(() => button("Library work"));
  button("Scanning").click();
  const tier = await until(() => document.getElementById("config-ScanTier"));
  tier.value = "catalog";
  tier.dispatchEvent(new Event("change", { bubbles: true }));
  button("Library work").click();
  await until(policy);
  policy().value = "item";
  policy().dispatchEvent(new Event("change", { bubbles: true }));
  const jobsBeforePreferenceSave = window.jobListCalls;
  const backendSavesBeforePreferenceSave = window.saveCount;
  await new Promise((resolve) => setTimeout(resolve, 10));
  button("Save library work settings").click();
  await until(() => window.desktopSettings.pauseScope === "item");
  button("Scanning").click();
  const configDraftPreserved = (await until(() => document.getElementById("config-ScanTier"))).value === "catalog";
  document.querySelector(".settings-link").click();
  button("Convert audio").click();
  const flacOverridePreserved = await until(() =>
    document.getElementById("session-Tools.FFmpeg.Flac.CompressionLevel")?.value === "8");
  const librarySaveWasIsolated = window.jobListCalls === jobsBeforePreferenceSave &&
    window.saveCount === backendSavesBeforePreferenceSave;
  document.querySelector(".settings-link").click();
  await until(() => button("Library work"));
  button("Library work").click();
  await until(policy);
  button("Restore defaults").click();
  await until(() => policy()?.value === "album");
  const draftOnly = window.desktopSettings.pauseScope === "item";
  button("Catalog library").click();
  await until(() => button("Build catalog"));
  window.holdOperation = true;
  button("Build catalog").click();
  await until(() => window.operation?.operation === "catalog");
  window.emitEvent({ type: "ready", features: ["operation.pause.v1"] });
  await until(() => button("Pause"));
  button("Convert audio").click();
  await until(() => document.querySelector(".page-head h1")?.textContent === "Convert audio");
  const activeTaskOffPage = document.querySelector(".run-chip")?.textContent.trim() === "Ready" &&
    button("View Catalog library") && document.querySelector(".run-progress-row")?.textContent.includes("Catalog library");
  button("View Catalog library").click();
  await until(() => document.querySelector(".page-head h1")?.textContent === "Catalog library" && button("Pause"));
  const singlePause = [...document.querySelectorAll("button")]
    .filter((item) => item.textContent.trim().startsWith("Pause")).length === 1;
  const savedTrackPolicy = button("Pause").title.includes("track");
  window.emitEvent({ type: "progress", progress: { sequence: 1, overallFraction: 0.1,
    label: "Scan discovery", completed: 1, total: 10, unit: "folders", phaseElapsedMs: 1,
    phase: "scan.discovery", phaseId: "scan.discovery" } });
  window.pauseAccepted = false;
  button("Pause").click();
  await until(() => document.body.innerText.includes("Could not pause:"));
  const rejectionIsExplicit = !document.body.innerText.includes("Pausing after") &&
    button("Pause")?.disabled === false;
  button("Convert audio").click();
  await until(() => document.querySelector(".task-global-notice")?.textContent.includes("Catalog library needs attention"));
  const pauseErrorOffPage = !document.querySelector(".alert") &&
    document.querySelector(".task-global-notice")?.textContent.includes("Could not pause");
  button("View details").click();
  await until(() => document.querySelector(".page-head h1")?.textContent === "Catalog library" &&
    document.querySelector(".alert")?.textContent.includes("Could not pause"));
  window.pauseAccepted = true;
  button("Pause").click();
  await until(() => button("Pausing…")?.disabled);
  window.emitEvent({ type: "started" });
  window.emitEvent({ type: "progress", message: "Must not replace the pause message" });
  await new Promise((resolve) => setTimeout(resolve, 10));
  const pendingSurvivesProgress = document.body.innerText.includes("Pausing scan inventory");
  window.completeOperation();
  await until(() => !button("Pausing…"));
  button("Convert audio").click();
  await until(() => button("Preview plan"));
  button("Preview plan").click();
  await until(() => window.operation?.mode === "preview");
  window.emitEvent({ type: "ready", features: ["operation.pause.v1"] });
  await new Promise((resolve) => setTimeout(resolve, 10));
  const previewNotPausable = !button("Pause");
  window.unfinishedJobs = [{ jobId: "catalog-fixture", operation: "catalog", status: "paused", state: "paused",
    input: "C:\\fixture\\First", output: "C:\\generated-output", created: "", updated: "", pauseReason: "user",
    lastItem: "", pid: 0, sessions: 1, total: 12, completed: 5, failed: 0, suspects: [], invocation: {} }];
  window.completeOperation();
  const unfinishedNotice = await until(() => document.querySelector(".unfinished-global"));
  const unfinishedScopedAway = !document.querySelector('[aria-label="Unfinished work"]') && !button("Resume") &&
    unfinishedNotice.textContent.includes("Catalog library has an unfinished job");
  unfinishedNotice.querySelector("button").click();
  await until(() => button("Resume"));
  const unfinishedOnOwner = document.querySelector(".page-head h1")?.textContent === "Catalog library" &&
    !document.querySelector(".unfinished-global");
  if (!unfinishedScopedAway || !unfinishedOnOwner)
    throw Error("Unfinished work must show its job only on the owning page and link there from other pages");
  const notifications = document.querySelector(".notification-center");
  if (!notifications.open) notifications.querySelector("summary").click();
  const scanResumeExplained = document.body.innerText.includes("checks the folder and track inventory again");
  button("Resume").click();
  await until(() => window.operation.operation === "resume" &&
    !document.querySelector('[aria-label="Unfinished work"]'));
  await until(() => !notifications.open);
  window.emitEvent({ type: "started" });
  await until(() => document.body.innerText.includes("Loading saved progress"));
  const resumeBar = await until(() => document.querySelector(".run-status .progress-track.indeterminate"));
  window.emitEvent({ type: "progress", progress: { sequence: 1, overallFraction: 0,
    label: "Scan cache preparation", completed: 0, total: null, unit: "records", phaseElapsedMs: 1,
    phase: "scan.preparation", phaseId: "scan.preparation" } });
  await until(() => document.querySelector(".run-status").textContent.includes("Preparing catalog scan"));
  if (!resumeBar.matches(".indeterminate") || resumeBar.hasAttribute("aria-valuenow") ||
      document.querySelector(".run-status").textContent.includes("0 records")) {
    throw Error("Catalog resume displayed unmeasured preparation as zero progress");
  }
  window.emitEvent({ type: "progress", progress: { sequence: 2, overallFraction: 0.1,
    label: "Scan discovery", completed: 1, total: 10, unit: "folders", phaseElapsedMs: 1,
    phase: "scan.discovery", phaseId: "scan.discovery" } });
  await until(() => resumeBar.getAttribute("aria-valuenow") === "10");
  const hiddenDuringResume = !document.querySelector('[aria-label="Unfinished work"]');
  window.completeOperation();
  await until(() => button("Resume"));
  window.runPrompts.length = 0;
  const changedSettingsMessage = "Job catalog-fixture was started with a different configuration " +
    "(output-shaping settings changed). Restore the configuration, or resume with --accept-changes to continue.";
  button("Resume").click();
  await until(() => window.operation?.operation === "resume" && !button("Resume"));
  window.failOperation(changedSettingsMessage);
  await until(() =>
    button("Resume with current settings…") && !button("Resume with current settings…").disabled);
  button("Resume with current settings…").click();
  await until(() => window.operation?.operation === "resume" && window.operation.parameters.acceptChanges === true);
  const acceptChangesWasConfirmed = window.runPrompts.some((message) =>
    message.includes("mix outputs made with different settings"));
  window.completeOperation();
  await until(() => button("Resume"));
  const catalogErrorPolicy = () => [...document.querySelectorAll("select")]
    .find((select) => [...select.options].some((option) => option.textContent === "Keep the previous catalog unchanged"));
  const choose = (select, value) => {
    Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, "value").set.call(select, value);
    select.dispatchEvent(new Event("change", { bubbles: true }));
  };
  choose(catalogErrorPolicy(), "continue");
  await until(() => catalogErrorPolicy().value === "continue");
  button("Resume").click();
  const policyAlert = await until(() =>
    document.querySelector('[aria-label="Error policy changed since the job started"]'));
  const policyAlertExplains = window.operation?.parameters?.continueOnError === undefined &&
    policyAlert.textContent.includes("Job's saved policy: keep the previous catalog unchanged") &&
    policyAlert.textContent.includes("This page: publish the readable tracks");
  button("Resume with this page's policy").click();
  await until(() => window.operation?.operation === "resume" && window.operation.parameters.continueOnError === true);
  window.completeOperation();
  await until(() => button("Resume"));
  button("Resume").click();
  await until(() => button("Revert to job's policy and resume"));
  button("Revert to job's policy and resume").click();
  await until(() => window.operation?.operation === "resume" && !button("Resume"));
  const resumePolicyReviewed = policyAlertExplains &&
    window.operation.parameters.continueOnError === undefined && catalogErrorPolicy().value === "stop";
  window.completeOperation();
  await until(() => button("Resume"));
  document.querySelector(".settings-link").click();
  await until(() => button("Backend connection"));
  button("Backend connection").click();
  const backendInput = await until(() => [...document.querySelectorAll(".path-field input")]
    .find((element) => element.value === "fixture-backend"));
  input(backendInput, "fixture-backend-reconnected");
  const jobsBeforeReconnect = window.jobListCalls;
  button("Save desktop settings").click();
  await until(() => window.desktopSettings.backendPath === "fixture-backend-reconnected" &&
    window.jobListCalls > jobsBeforeReconnect);
  window.rejectStartOperation = true;
  button("Catalog library").click();
  await until(() => button("Resume"));
  button("Resume").click();
  await until(() => document.body.innerText.includes("Fixture worker launch failed") && button("Resume"));
  const taskFailureVisible = !!document.querySelector(".operation-failure");
  button("Convert audio").click();
  await until(() => document.querySelector(".task-global-notice")?.textContent.includes("Catalog library needs attention"));
  const failureScopedAway = !document.querySelector(".operation-failure") &&
    document.querySelector(".task-global-notice")?.textContent.includes("Fixture worker launch failed") &&
    document.querySelector(".run-chip")?.textContent.trim() === "Ready";
  button("View details").click();
  await until(() => document.querySelector(".operation-failure") &&
    document.querySelector(".operation-failure h2")?.textContent.includes("Catalog library"));
  const failureReturnsToOwner = document.querySelector(".page-head h1")?.textContent === "Catalog library";
  document.querySelector(".operation-failure .failure-actions button:last-child").click();
  await until(() => !document.querySelector(".operation-failure"));
  if (!taskFailureVisible || !failureScopedAway || !failureReturnsToOwner)
    throw Error("Operation failure leaked across pages instead of linking back to its owning task");
  window.rejectStartOperation = false;
  const restoredAfterLaunchFailure = !!document.querySelector('[aria-label="Unfinished work"]');
  window.unfinishedJobs = [{ ...window.unfinishedJobs[0], operation: "convert", status: "stale" }];
  button("Refresh unfinished work").click();
  const convertNotice = await until(() => document.querySelector(".unfinished-global"));
  if (!convertNotice.textContent.includes("Convert audio")) throw Error("A job moved to another task must link to it");
  convertNotice.querySelector("button").click();
  await until(() => document.body.innerText.includes("Reconnect the output drive"));
  if (button("Resume") || !document.body.innerText.includes("Output: C:\\generated-output")) {
    throw Error("An unavailable job must show its output and must not offer Resume");
  }
  window.unfinishedJobs[0].status = "paused";
  button("Refresh unfinished work").click();
  await until(() => button("Resume") && !button("Resume").disabled);
  window.holdUnfinishedWork = true;
  button("Refresh unfinished work").click();
  await until(() => window.releaseUnfinishedWork);
  const refreshStatus = document.querySelector('[aria-label="Unfinished work"] .busy-status[role="status"]');
  if (!refreshStatus?.textContent.includes("Checking for saved jobs") || button("Refresh unfinished work") ||
      !button("Resume").disabled || !button("Dismiss").disabled || !button("Preview plan").disabled) {
    throw Error("Refresh must report activity as status text and disable competing actions until the check finishes");
  }
  window.rejectUnfinishedWork = true;
  window.releaseUnfinishedWork();
  await until(() => document.body.innerText.includes("Fixture saved-job listing failed"));
  if (button("Refresh unfinished work").disabled) throw Error("Failed discovery must allow a retry");
  window.rejectUnfinishedWork = false;
  button("Refresh unfinished work").click();
  await until(() => !document.body.innerText.includes("Fixture saved-job listing failed") &&
    button("Resume") && !button("Resume").disabled);
  window.runPrompts.length = 0;
  window.holdDismissal = true;
  button("Dismiss").click();
  await until(() => window.releaseDismissal);
  if (!document.body.innerText.includes("Dismissing saved job") || !button("Dismiss").disabled ||
      !button("Preview plan").disabled) {
    throw Error("Dismiss must report activity and prevent competing actions");
  }
  window.releaseDismissal();
  await until(() => document.body.innerText.includes("Dismissed saved conversion") && !button("Resume"));
  if (!window.runPrompts.some((message) => message.includes("in-progress marker"))) {
    throw Error("Dismiss confirmation must explain the output marker");
  }
  button("Clear notice").click();
  await until(() => !document.querySelector('[aria-label="Unfinished work"]'));
  return { activeTaskOffPage, pauseErrorOffPage, draftOnly, singlePause, savedTrackPolicy, librarySaveWasIsolated, configDraftPreserved,
    flacOverridePreserved, acceptChangesWasConfirmed, rejectionIsExplicit, pendingSurvivesProgress,
    previewNotPausable, scanResumeExplained, hiddenDuringResume, restoredAfterLaunchFailure, resumePolicyReviewed };
}

function assertSettingsTabsFit(layout) {
  assert.equal(layout.groups.length, 13);
  assert.ok(layout.groups.some((group) => group.label === "Library work"));
  assert.ok(layout.scrollWidth <= layout.clientWidth, JSON.stringify(layout));
  assert.ok(layout.groups.every((group) => group.visible), JSON.stringify(layout));
  assert.ok(Math.abs(layout.tabWidth - layout.availableWidth) < 1, "Settings tabs do not fill the page width");
  assert.ok(layout.panelWidth <= 900, "Settings fields exceeded their readable width");
}

async function workbenchScrollLayout(catalogViewport) {
  if (catalogViewport) {
    const [width, height, zoom] = catalogViewport;
    const start = performance.now();
    while (document.querySelector(".page-head h1")?.textContent !== "Catalog library" ||
        Math.abs(innerWidth - width / zoom) > 1 || Math.abs(innerHeight - height / zoom) > 1) {
      if (performance.now() - start > 5000) throw Error(`Catalog viewport did not resize: ${innerWidth}x${innerHeight}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
  }
  await document.fonts.ready;
  const root = document.scrollingElement;
  const workbench = document.querySelector(".workbench");
  const viewport = workbench.getBoundingClientRect();
  const heading = document.querySelector(".page-head").getBoundingClientRect();
  const dimensions = {
    rootHeight: root.clientHeight, rootScrollHeight: root.scrollHeight,
    rootWidth: root.clientWidth, rootScrollWidth: root.scrollWidth,
    workbenchHeight: workbench.clientHeight, workbenchScrollHeight: workbench.scrollHeight,
  };
  const action = document.querySelector(".page-action-bar > button");
  const before = action.getBoundingClientRect();
  workbench.scrollTop = workbench.scrollHeight;
  const after = action.getBoundingClientRect();
  const workbenchScrolled = workbench.scrollTop > 0;
  workbench.scrollTop = 0;
  return { ...dimensions, workbenchScrolled, actionRightOffset: before.right - heading.right,
    actionReachable: before.top >= viewport.bottom && before.bottom <= innerHeight &&
      before.top === after.top };
}

function assertWorkbenchScrollLayout(layout, page) {
  const details = `${page}: ${JSON.stringify(layout)}`;
  assert.ok(layout.rootScrollHeight <= layout.rootHeight && layout.rootScrollWidth <= layout.rootWidth, details);
  assert.ok(layout.workbenchScrolled && layout.workbenchScrollHeight > layout.workbenchHeight, details);
  assert.ok(layout.actionReachable && Math.abs(layout.actionRightOffset) <= 1, details);
}

async function exercise() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000)
        throw Error(`Timed out waiting for configuration UI: ${document.body.innerText.slice(0, 1800)}; ` +
          `sources=${JSON.stringify([...document.querySelectorAll('.run-source-list input[name="operation-source"]')].map((input) =>
            ({ value: input.value, checked: input.checked, name: input.name })))}, ` +
          `operations=${window.operations?.length}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (name) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === name);
  const change = (input, value) => {
    const prototype = input instanceof HTMLTextAreaElement ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
    Object.getOwnPropertyDescriptor(prototype, "value").set.call(input, value);
    input.dispatchEvent(new Event("input", { bubbles: true }));
  };
  await until(() => document.querySelector('.run-source-list input[name="operation-source"]:checked')?.value === "C:\\fixture\\First");
  const readSources = () => [...document.querySelectorAll(".run-source-option")]
    .map((label) => ({ text: label.textContent, disabled: label.querySelector("input").disabled }));
  const initialSources = readSources();
  const secondSource = () => document.querySelectorAll('.run-source-list input[name="operation-source"]')[1];
  const defaultSecondUnchecked = !secondSource().checked;
  secondSource().click();
  await until(() => document.querySelectorAll('.run-source-list input[name="operation-source"]:checked').length === 2);
  await until(() => !document.querySelector(".folder-scope-trigger").disabled);
  const restoredSecondSourceScope = document.querySelectorAll(".configured-picker-row")[1]
    .querySelector(".folder-scope-trigger").textContent.includes("1 excluded");
  const scopeRow = document.querySelector(".configured-picker-row");
  const scopeTrigger = scopeRow.querySelector(".folder-scope-trigger");
  const firstSourceScope = JSON.stringify([
    "generated-config.json", "convert", "f48c8cc2-4e8d-4c54-9ab8-0ad4a51e0841", "C:\\fixture\\First",
  ]);
  const compactRowHeight = scopeRow.getBoundingClientRect().height;
  const defaultScopeLabel = scopeTrigger.textContent.includes("All folders");
  scopeTrigger.click();
  const scopePopover = await until(() => {
    const popover = document.querySelector('.folder-scope-popover[aria-label="Included folders"]:not([hidden])');
    return popover?.querySelector("input[type=checkbox]") ? popover : null;
  });
  const includedFolder = [...scopePopover.querySelectorAll("label")]
    .find((label) => label.textContent.includes("Album"))?.querySelector("input");
  if (!includedFolder) throw Error("Folder scope popover did not list the generated source folders");
  includedFolder.click();
  await until(() => scopeTrigger.textContent.includes("1 excluded"));
  await until(() => window.folderScopeStore.scopes[firstSourceScope]?.length === 1);
  const folderScopeSavedOutsideConfiguration = window.folderScopeSaveCount === 1 &&
    window.saveCount === 0;
  const scopeStayedInline = Math.abs(scopeRow.getBoundingClientRect().height - compactRowHeight) < 1;
  const scopeDidNotChangeLibrarySelection =
    document.querySelectorAll('.run-source-list input[name="operation-source"]:checked').length === 2;
  scopePopover.querySelector(".folder-scope-reset").click();
  await until(() => scopeTrigger.textContent.includes("All folders"));
  await until(() => !Object.hasOwn(window.folderScopeStore.scopes, firstSourceScope));
  const folderScopeResetSaved = window.folderScopeSaveCount === 2 &&
    window.folderScopeStore.scopes[window.savedSecondSourceScope]?.[0] === "Album";
  scopeTrigger.click();
  await until(() => document.querySelector(".folder-scope-popover[hidden]"));
  const temporarySelectionNotSaved = window.saveCount === 0;
  await until(() => document.querySelector(".run-source-estimate")?.textContent.includes("12 albums"));
  const row = document.querySelector(".run-source-option");
  const nameBounds = row.querySelector("strong").getBoundingClientRect();
  const pathBounds = row.querySelector(".run-source-details > span").getBoundingClientRect();
  const singleLineSource = Math.abs(nameBounds.top - pathBounds.top) < 4;
  const format = [...document.querySelectorAll(".operation-form select")]
    .find((select) => [...select.options].some((option) => option.value === "opus"));
  format.value = "mp3";
  format.dispatchEvent(new Event("change", { bubbles: true }));
  const quality = await until(() => [...document.querySelectorAll(".operation-form select")]
    .find((select) => select.textContent.includes("highest")));
  const defaultQuality = quality.value;
  const convertHasManualSource = [...document.querySelectorAll(".operation-form .path-field")]
    .some((field) => field.textContent.includes("Library folder"));
  window.holdOperation = true;
  button("Preview plan").click();
  await until(() => window.operations.length === 1);
  window.emitSourceProgress(1, 50, 0.8);
  await until(() => document.querySelector(".progress-estimate")?.textContent.includes("40%"));
  window.emitSourceProgress(2, 1, 0.2);
  await until(() => document.querySelector(".progress-estimate")?.textContent.includes("60%"));
  const batchProgressReset = true;
  window.completeOperation();
  window.holdOperation = false;
  await until(() => button("Start conversion"));
  const previewBatch = structuredClone(window.operation);
  secondSource().click();
  await until(() => button("Preview plan"));
  const previewInvalidated = !button("Start conversion");
  secondSource().click();
  await until(() => document.querySelectorAll('.run-source-list input[name="operation-source"]:checked').length === 2);
  window.holdOperation = true;
  button("Preview plan").click();
  await until(() => window.operations.length === 2);
  document.querySelector(".settings-link").click();
  await until(() => document.querySelector(".settings-page"));
  button("Convert audio").click();
  await until(() => document.querySelector(".run-source-list"));
  window.completeOperation();
  window.holdOperation = false;
  await until(() => !document.querySelector(".run-source-list").disabled);
  const stalePreviewIgnored = !!button("Preview plan") && !button("Start conversion");
  button("Preview plan").click();
  await until(() => window.operations.length === 3 && button("Start conversion"));
  button("Start conversion").click();
  await until(() => window.operations.length === 4 && button("Start conversion"));
  const executionBatch = structuredClone(window.operation);
  document.querySelector(".settings-link").click();
  await until(() => document.querySelectorAll(".library-editor fieldset").length === 2);
  let rows = document.querySelectorAll(".library-editor fieldset");
  change(rows[0].querySelector(".library-path input"), "C:\\fixture\\Obsolete");
  await until(() => window.releaseEstimate);
  change(rows[0].querySelector(".library-path input"), "C:\\fixture\\First");
  await until(() => window.estimateRequests.length >= 3 &&
    !window.estimateRequests.at(-1).includes("C:\\fixture\\Obsolete"));
  window.releaseEstimate();
  button("Convert audio").click();
  await until(() => document.querySelector(".run-source-estimate")?.textContent.includes("12 albums"));
  const staleEstimateIgnored = !document.querySelector(".run-source-estimate").textContent.includes("999");
  document.querySelector(".settings-link").click();
  await until(() => document.querySelectorAll(".library-editor fieldset").length === 2);
  rows = document.querySelectorAll(".library-editor fieldset");
  rows[1].querySelector('[type="checkbox"]').click();
  change(rows[1].querySelector(".library-name input"), "Renamed");
  await until(() => document.querySelector('input[value="Renamed"]'));
  button("Add source library").click();
  await until(() => document.querySelectorAll(".library-editor fieldset").length === 3);
  rows = document.querySelectorAll(".library-editor fieldset");
  rows[2].querySelector(".browse-button").click();
  await until(() => [...document.querySelectorAll(".library-editor input")]
    .some((input) => input.value === "C:\\fixture\\Third"));
  rows[0].querySelector('[aria-label="Remove library 1"]').click();
  await until(() => document.querySelectorAll(".library-editor fieldset").length === 2);
  button("Validate and save backend settings").click();
  await until(() => window.savedPatch?.Library);
  const libraryPatch = structuredClone(window.savedPatch);
  button("FLAC output").click();
  const bits = await until(() => document.getElementById("config-Tools.FFmpeg.Flac.BitsPerSample"));
  bits.value = "24";
  bits.dispatchEvent(new Event("change", { bubbles: true }));
  change(document.getElementById("config-Tools.FFmpeg.Flac.ExtraEncoderOptions"), "{}");
  button("Validate and save backend settings").click();
  await until(() => window.savedPatch?.Tools?.FFmpeg?.Flac?.BitsPerSample === 24);
  const formatPatch = structuredClone(window.savedPatch);
  const savesBeforeRestore = window.saveCount;
  button("Scanning").click();
  const scanTier = await until(() => document.getElementById("config-ScanTier"));
  scanTier.value = "integrity";
  scanTier.dispatchEvent(new Event("change", { bubbles: true }));
  button("FLAC output").click();
  await until(() => document.getElementById("config-Tools.FFmpeg.Flac.BitsPerSample"));
  window.rejectRestore = true;
  button("Restore defaults").click();
  const cancelled = window.defaultReads === 0 &&
    document.getElementById("config-Tools.FFmpeg.Flac.BitsPerSample").value === "24";
  window.rejectRestore = false;
  window.failDefaults = true;
  button("Restore defaults").click();
  await until(() => document.querySelector(".page-action-summary")?.textContent.includes("defaults unavailable"));
  const failedRestorePreservesDraft = document.getElementById("config-Tools.FFmpeg.Flac.BitsPerSample").value === "24";
  window.failDefaults = false;
  button("Restore defaults").click();
  await until(() => document.getElementById("config-Tools.FFmpeg.Flac.BitsPerSample").value === "16");
  const restoreDidNotSave = window.saveCount === savesBeforeRestore;
  button("Scanning").click();
  const otherPagePreserved = (await until(() => document.getElementById("config-ScanTier"))).value === "integrity";
  button("Validate and save backend settings").click();
  await until(() => window.saveCount > savesBeforeRestore);
  const restoredFormatPatch = structuredClone(window.savedPatch);
  button("Restore defaults").click();
  await until(() => document.getElementById("config-ScanTier").value === "catalog");
  const savedBeforeScan = window.saveCount;
  button("Validate and save backend settings").click();
  await until(() => window.saveCount > savedBeforeScan);
  button("Catalog library").click();
  const buildCatalog = await until(() => button("Build catalog"));
  await until(() => document.querySelector(".page-action-summary")?.textContent.includes("2 libraries selected"));
  const scroller = document.querySelector(".workbench");
  const initialActionTop = buildCatalog.getBoundingClientRect().top;
  scroller.scrollTop = scroller.scrollHeight;
  if (!buildCatalog.closest(".page-action-bar") || scroller.contains(buildCatalog) ||
      initialActionTop < 0 || initialActionTop !== buildCatalog.getBoundingClientRect().top ||
      buildCatalog.getBoundingClientRect().bottom > innerHeight) {
    throw Error("Build catalog should stay visible outside the form scroller with the selection summary");
  }
  scroller.scrollTop = 0;
  const selectors = [...document.querySelectorAll(".operation-form select")];
  const tier = selectors.find((select) => select.textContent.includes("Analyze"));
  const archive = document.querySelector(".catalog-outputs select").value;
  const sources = readSources();
  const savesBeforeSelecting = window.saveCount;
  await until(() => document.querySelectorAll('.run-source-list input[name="operation-source"]:checked').length === 2);
  await until(() => [...document.querySelectorAll(".run-source-estimate")]
    .some((element) => element.textContent === "Estimate unavailable" && element.title === "Fixture access denied"));
  const estimateErrorVisible = true;
  const sourceSelectionNotSaved = window.saveCount === savesBeforeSelecting;
  const scanHasManualSource = [...document.querySelectorAll(".operation-form .path-field")]
    .some((field) => field.textContent.includes("Library folder"));
  const restoredTier = tier.value;
  const beforeScan = window.operations.length;
  button("Build catalog").click();
  await until(() => window.operations.length > beforeScan);
  const scanBatch = structuredClone(window.operation);
  document.querySelector(".settings-link").click();
  await until(() => document.querySelector(".settings-page"));
  button("Library & paths").click();
  await until(() => document.querySelectorAll(".library-row").length === 2);
  for (let index = 0; index < 2; index++) {
    document.querySelectorAll(".library-row")[index].querySelector('[role="switch"]').click();
    await until(() => !document.querySelectorAll(".library-row")[index].querySelector('[role="switch"]').checked);
  }
  const savesBeforeDisabling = window.saveCount;
  button("Validate and save backend settings").click();
  await until(() => window.saveCount > savesBeforeDisabling);
  button("Convert audio").click();
  await until(() => button("Preview plan") &&
    !document.querySelector('.run-source-list input[name="operation-source"]').disabled);
  const privateSelectionSurvivedSave =
    document.querySelectorAll('.run-source-list input[name="operation-source"]:checked').length === 1;
  for (const input of document.querySelectorAll('.run-source-list input[name="operation-source"]:checked')) input.click();
  await until(() => !document.querySelector('.run-source-list input[name="operation-source"]:checked'));
  const allDisabledBlocked = button("Preview plan").disabled &&
    !document.querySelector('.run-source-list input[name="operation-source"]:checked');
  document.querySelector('.run-source-list input[name="operation-source"]').click();
  await until(() => !button("Preview plan").disabled);
  const temporaryOverrideAvailable = window.saveCount === savesBeforeDisabling + 1;
  button("Manage libraries").click();
  await until(() => document.querySelectorAll(".library-row").length === 2);
  const savesBeforeLibraryReset = window.saveCount;
  button("Restore defaults").click();
  await until(() => document.querySelectorAll(".library-row").length === 0 &&
    document.getElementById("config-OutDirectory").value === "");
  const libraryResetDraftOnly = window.saveCount === savesBeforeLibraryReset;
  button("Validate and save backend settings").click();
  await until(() => window.saveCount > savesBeforeLibraryReset);
  const emptyLibraryPatch = structuredClone(window.savedPatch);
  button("Convert audio").click();
  await until(() => button("Preview plan"));
  const emptyConvertBlocked = button("Preview plan").disabled &&
    document.querySelectorAll('.run-source-list input[name="operation-source"]').length === 0;
  button("Catalog library").click();
  const emptyScanBlocked = (await until(() => button("Build catalog"))).disabled;
  button("Manage libraries").click();
  await until(() => document.querySelector(".settings-page"));
  button("Duplicate selection").click();
  await until(() => document.querySelector(".duplicate-profile-editor"));
  button("Restore defaults").click();
  await until(() => document.querySelector(".page-action-summary")?.textContent.includes("Profile defaults restored"));
  const profileResetDraftOnly = window.savedProfiles === undefined;
  button("Save duplicate-selection profiles").click();
  await until(() => window.savedProfiles);
  button("Backend connection").click();
  await until(() => document.querySelector('.configuration-panel input[placeholder="Select AudioLibraryToolkit.exe or the Linux executable"]'));
  button("Restore defaults").click();
  await until(() => [...document.querySelectorAll(".configuration-panel input")].every((input) => input.value === ""));
  const connectionCleared = [...document.querySelectorAll(".configuration-panel input")]
    .every((input) => input.value === "");
  return { libraryPatch, formatPatch, initialSources, defaultQuality, sources, tier: tier.value,
    archive, operation: window.operation, cancelled, failedRestorePreservesDraft, restoreDidNotSave,
    otherPagePreserved, restoredFormatPatch, restoredTier, convertHasManualSource, scanHasManualSource,
    libraryResetDraftOnly, emptyLibraryPatch, emptyConvertBlocked, emptyScanBlocked, connectionCleared,
    savedProfiles: window.savedProfiles, restorePrompts: window.restorePrompts, allDisabledBlocked, profileResetDraftOnly,
    defaultSecondUnchecked, temporarySelectionNotSaved, singleLineSource, previewBatch, executionBatch, batchProgressReset,
    defaultScopeLabel, scopeStayedInline, scopeDidNotChangeLibrarySelection,
    oldRootScopeIgnored: defaultScopeLabel,
    restoredSecondSourceScope, folderScopeSavedOutsideConfiguration, folderScopeResetSaved,
    previewInvalidated, stalePreviewIgnored, staleEstimateIgnored, scanBatch, estimateErrorVisible, privateSelectionSurvivedSave,
    temporaryOverrideAvailable, runPrompts: window.runPrompts, sourceSelectionNotSaved };
}

async function exerciseRepeatedSources() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Repeated-source UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (name) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === name);
  const inputs = () => [...document.querySelectorAll('.run-source-list input[name="operation-source"]')];
  await until(() => inputs().length === 2 && !inputs()[0].disabled);
  const initialChecks = inputs().map((input) => input.checked);
  const startupNotice = document.querySelector(".source-repeat-warning")?.textContent;
  inputs()[1].click();
  await until(() => !inputs()[0].checked && inputs()[1].checked);
  inputs()[0].click();
  await until(() => document.querySelector(".source-repeat-warning"));
  const warning = document.querySelector(".source-repeat-warning").textContent;
  const refused = !inputs()[0].checked && inputs()[1].checked;
  await until(() => !button("Preview plan").disabled);
  button("Preview plan").click();
  await until(() => window.operations.length === 1);
  const preview = structuredClone(window.operation);
  await until(() => button("Start conversion"));
  button("Catalog library").click();
  await until(() => button("Build catalog"));
  button("Build catalog").click();
  await until(() => window.operations.length === 2);
  const scan = structuredClone(window.operation);
  await until(() => !document.querySelector(".run-source-list").disabled);
  inputs()[1].click();
  inputs()[0].click();
  await until(() => inputs()[0].checked && !inputs()[1].checked);
  return { initialChecks, startupNotice, refused, warning, preview, scan, saved: window.saveCount };
}

async function exerciseOverlappingSources() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Overlapping-source UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const inputs = () => [...document.querySelectorAll('.run-source-list input[name="operation-source"]')];
  await until(() => inputs().length === 2 && !inputs()[0].disabled);
  const initialChecks = inputs().map((input) => input.checked);
  inputs()[0].click();
  await until(() => inputs()[0].checked);
  inputs()[1].click();
  const warning = await until(() => document.querySelector(".source-repeat-warning")?.textContent);
  const warningNamesBothRoots = warning.includes("First") &&
    warning.includes("C:\\fixture\\First\\Nested") && warning.includes("Deselect");
  const refused = inputs()[0].checked && !inputs()[1].checked;
  inputs()[0].click();
  await until(() => !document.querySelector(".source-repeat-warning"));
  const warningClearsWhenResolved = !document.querySelector(".source-repeat-warning");
  inputs()[1].click();
  await until(() => inputs()[1].checked);
  return { initialChecks, warningNamesBothRoots, warningClearsWhenResolved, refused };
}

async function exerciseSelectionPolicy() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Selection-policy UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (name) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === name);
  const inputs = () => [...document.querySelectorAll('.run-source-list input[name="operation-source"]')];
  await until(() => inputs().length === 4 && !inputs()[0].disabled);
  const initialChecks = inputs().map((input) => input.checked);
  const initialRunNotice = document.querySelector(".source-repeat-warning")?.textContent ?? "";
  const settingsNotice = document.querySelector(".source-settings-notice")?.textContent ?? "";
  const missingDisabled = inputs()[3].disabled && !inputs()[3].checked;
  const actionBar = document.querySelector(".source-actions");
  const recheckBounds = button("Recheck source folders").getBoundingClientRect();
  const manageBounds = button("Manage libraries").getBoundingClientRect();
  const actionsTogether = actionBar.contains(button("Recheck source folders")) &&
    actionBar.contains(button("Manage libraries")) && recheckBounds.top === manageBounds.top &&
    actionBar.compareDocumentPosition(document.querySelector(".run-source-list")) & Node.DOCUMENT_POSITION_FOLLOWING;
  if (!inputs()[0].checked) inputs()[0].click();
  inputs()[1].click();
  await until(() => document.querySelector(".source-repeat-warning")?.textContent.includes("Cannot select"));
  const conflictIsRunSelection = document.querySelector(".source-repeat-warning").textContent.startsWith("Current run selection:");
  const conflictRefused = inputs()[0].checked && !inputs()[1].checked && inputs()[2].checked;
  inputs()[0].click();
  inputs()[1].click();
  await until(() => inputs()[1].checked && !document.querySelector(".source-repeat-warning"));
  button("Recheck source folders").click();
  await new Promise((resolve) => setTimeout(resolve, 20));
  await until(() => !inputs()[0].disabled);
  const recheckPreserved = !inputs()[0].checked && inputs()[1].checked && inputs()[2].checked;
  const missingNotRunError = !document.querySelector(".source-repeat-warning") &&
    !document.body.innerText.includes("Could not complete the operation");
  button("Manage libraries").click();
  await until(() => document.querySelectorAll(".library-row").length === 4);
  const rows = () => [...document.querySelectorAll(".library-row")];
  await until(() => rows()[3].textContent.includes("Source folder unavailable"));
  const settingsOverlap = rows()[0].textContent.includes('Overlaps "Second"') &&
    rows()[1].textContent.includes('Overlaps "First"');
  const missingSettingsOnly = rows()[3].textContent.includes("This disabled entry does not block") &&
    rows()[3].querySelector("details")?.textContent.includes("ENOENT");
  if (!rows()[1].querySelector('[role="switch"]').checked) {
    rows()[1].querySelector('[role="switch"]').click();
    await until(() => rows()[1].textContent.includes("Both are enabled"));
  }
  const enabledWarning = rows()[0].textContent.includes("Both are enabled") &&
    rows()[1].textContent.includes("Both are enabled");
  button("Catalog library").click();
  await until(() => inputs().length === 4 && !inputs()[0].disabled);
  const unsavedDraftDidNotChangeRun = !inputs()[0].checked && inputs()[1].checked && inputs()[2].checked;
  return { initialChecks, initialRunNotice, settingsNotice, missingDisabled, actionsTogether: !!actionsTogether, conflictIsRunSelection,
    conflictRefused, recheckPreserved, missingNotRunError, settingsOverlap, missingSettingsOnly,
    enabledWarning, unsavedDraftDidNotChangeRun, saved: window.saveCount, operations: window.operations.length };
}

async function exerciseCatalogTiming() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Catalog timing UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (name) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === name);
  const guide = () => document.querySelector(".catalog-depth-guide").textContent;
  const unavailable = () => guide().includes("No matching run measured");
  await until(() => document.querySelector('.run-source-list input:checked'));
  button("Catalog library").click();
  await until(() => button("Build catalog") && !button("Build catalog").disabled);
  const guidePanel = document.querySelector("#catalog-depth-guide");
  const guideTrigger = button("Scan guide");
  const initiallyClosed = guidePanel.hidden && guideTrigger.getAttribute("aria-expanded") === "false" &&
    guideTrigger.getAttribute("aria-controls") === guidePanel.id;
  const depthSelect = [...document.querySelectorAll(".operation-form select")]
    .find((select) => select.textContent.includes("Analyze"));
  const guideBesideDepth = depthSelect.parentElement.contains(guideTrigger) &&
    Math.abs(depthSelect.getBoundingClientRect().top - guideTrigger.getBoundingClientRect().top) < 10;
  guideTrigger.click();
  await until(() => !guidePanel.hidden && button("Hide guide")?.getAttribute("aria-expanded") === "true");
  button("Hide guide").click();
  await until(() => guidePanel.hidden && button("Scan guide")?.getAttribute("aria-expanded") === "false");
  button("Scan guide").click();
  await until(() => !guidePanel.hidden);
  const explanations = ["Standard:", "Verify:", "Analyze:", "Quick", "Deep"].every((text) => guide().includes(text));
  const firstUnavailable = unavailable();
  window.holdOperation = true;
  button("Build catalog").click();
  await until(() => window.operations.length === 1);
  window.failOperation("fixture failure");
  await until(() => !button("Build catalog").disabled);
  const failedUnavailable = unavailable();
  button("Build catalog").click();
  await until(() => window.operations.length === 2);
  window.pauseResult();
  await until(() => !button("Build catalog").disabled);
  const pausedUnavailable = unavailable();
  button("Build catalog").click();
  await until(() => window.operations.length === 3);
  window.completeOperation();
  await until(() => guide().includes("last successful matching run"));
  const measured = true;
  const tier = [...document.querySelectorAll(".operation-form select")].find((select) => select.textContent.includes("Analyze"));
  const initialTier = tier.value;
  tier.value = "catalog";
  tier.dispatchEvent(new Event("change", { bubbles: true }));
  await until(unavailable);
  const tierInvalidates = unavailable() && !guide().includes("Integrity, Signal analysis");
  tier.value = initialTier;
  tier.dispatchEvent(new Event("change", { bubbles: true }));
  await until(() => guide().includes("last successful matching run"));
  const tierRestores = guide().includes("last successful matching run");
  document.querySelector(".advanced-extraction summary").click();
  const integrity = [...document.querySelectorAll(".advanced-extraction label")]
    .find((label) => label.textContent.includes("Integrity:"));
  integrity.querySelector("input").click();
  await until(unavailable);
  const overrideInvalidates = unavailable() && !guide().includes("Integrity, Signal analysis");
  button("Reset to defaults").click();
  await until(() => guide().includes("last successful matching run"));
  const overrideRestores = guide().includes("last successful matching run");
  const rescan = [...document.querySelectorAll(".operation-form select")]
    .find((select) => select.textContent.includes("Deep: re-read"));
  const initialRescan = rescan.value;
  rescan.value = initialRescan === "quick" ? "deep" : "quick";
  rescan.dispatchEvent(new Event("change", { bubbles: true }));
  await until(unavailable);
  const rescanInvalidates = true;
  rescan.value = initialRescan;
  rescan.dispatchEvent(new Event("change", { bubbles: true }));
  await until(() => guide().includes("last successful matching run"));
  const secondSource = document.querySelectorAll('.run-source-list input[name="operation-source"]')[1];
  secondSource.click();
  await until(unavailable);
  const sourceInvalidates = true;
  secondSource.click();
  await until(() => guide().includes("last successful matching run"));
  const picker = document.querySelector(".folder-scope-picker");
  picker.querySelector("button").click();
  await until(() => picker.querySelectorAll(".folder-scope-list input").length === 2);
  picker.querySelector(".folder-scope-list input").click();
  await until(unavailable);
  const folderInvalidates = unavailable();
  picker.querySelector(".folder-scope-list input").click();
  await until(() => guide().includes("last successful matching run"));
  const folderRestores = guide().includes("last successful matching run");
  picker.querySelector("button").click();
  return { initiallyClosed, guideBesideDepth, explanations, firstUnavailable, failedUnavailable, pausedUnavailable, measured, tierInvalidates,
    tierRestores, overrideInvalidates, overrideRestores, rescanInvalidates, sourceInvalidates, folderInvalidates, folderRestores };
}

async function exerciseFolderPickerLayout() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Folder picker UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  await until(() => document.querySelector('.run-source-list input:checked'));
  window.longFolderFixture = true;
  const trigger = document.querySelector(".folder-scope-trigger");
  trigger.scrollIntoView({ block: "center" });
  trigger.click();
  const panel = await until(() => {
    const current = document.querySelector('.folder-scope-popover:not([hidden])');
    return current?.querySelectorAll(".folder-scope-list input").length === 3 ? current : null;
  });
  const bounds = panel.getBoundingClientRect();
  const withinViewport = bounds.left >= 0 && bounds.right <= innerWidth &&
    bounds.top >= 0 && bounds.bottom <= innerHeight;
  const expandedWidth = bounds.width >= 500;
  const longLabel = [...panel.querySelectorAll("label")].find((label) => label.textContent.startsWith("Very long"));
  const tree = panel.querySelector(".folder-scope-tree");
  const noWrapping = getComputedStyle(longLabel).whiteSpace === "nowrap" &&
    tree.scrollWidth > tree.clientWidth && longLabel.title.includes("Very long");
  const expand = panel.querySelector('[aria-label="Expand Album"]');
  expand.click();
  const nested = await until(() => [...panel.querySelectorAll("label")].find((label) => label.title === "Album/Bonus"));
  const album = panel.querySelector('label[title="Album"] input');
  nested.querySelector("input").click();
  await until(() => album.indeterminate);
  const mixedState = album.indeterminate;
  album.click();
  await until(() => !album.checked && nested.querySelector("input").disabled);
  const inheritedState = nested.querySelector("input").disabled && !nested.querySelector("input").checked;
  panel.querySelector(".folder-scope-reset").click();
  await until(() => album.checked && nested.querySelector("input").checked);
  panel.querySelector('[aria-label="Close folder selection"]').click();
  await until(() => panel.hidden);
  const closeRestoresFocus = panel.hidden && document.activeElement === trigger;
  trigger.click();
  await until(() => !panel.hidden);
  document.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", bubbles: true }));
  await until(() => panel.hidden);
  const escapeRestoresFocus = panel.hidden && document.activeElement === trigger;
  return { withinViewport, expandedWidth, noWrapping, mixedState, inheritedState, closeRestoresFocus, escapeRestoresFocus };
}

async function exerciseCatalogReplacement() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Replacement UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (name) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === name);
  await until(() => document.querySelector('.run-source-list input:checked'));
  button("Catalog library").click();
  await until(() => button("Build catalog") && !button("Build catalog").disabled);
  window.replacementCollections = [{
    libraryId: "old-library", generation: 7, name: "Old parent", sourcePath: "C:\\fixture",
    albumCount: 4, trackCount: 20,
  }];
  window.rejectRunPrompt = true;
  button("Build catalog").click();
  await until(() => window.runPrompts.length === 1 && !button("Build catalog").disabled);
  const declined = window.operations.length === 0;
  const confirmation = window.runPrompts[0];
  window.rejectRunPrompt = false;
  window.cancelReplacementBackup = true;
  button("Build catalog").click();
  await until(() => window.runPrompts.length === 2 && !button("Build catalog").disabled);
  const canceledBackup = window.operations.length === 0;
  window.cancelReplacementBackup = false;
  window.replacementSupported = false;
  button("Build catalog").click();
  await until(() => document.body.innerText.includes("This backend cannot replace") && !button("Build catalog").disabled);
  const incompatibleBlocked = window.operations.length === 0;
  window.replacementSupported = true;
  const picker = document.querySelector(".folder-scope-picker");
  picker.querySelector("button").click();
  await until(() => picker.querySelectorAll(".folder-scope-list input").length === 2);
  picker.querySelector(".folder-scope-list input").click();
  picker.querySelector("button").click();
  await until(() => !button("Build catalog").disabled);
  const savedScopes = structuredClone(window.folderScopeStore);
  const scopeSaves = window.folderScopeSaveCount;
  window.scopedReplacementSupported = false;
  button("Build catalog").click();
  await until(() => document.body.innerText.includes("cannot replace saved collections using selected folders") &&
    !button("Build catalog").disabled);
  const oldBackendBlocked = window.operations.length === 0;
  window.scopedReplacementSupported = true;
  window.rejectRunPrompt = true;
  button("Build catalog").click();
  await until(() => window.runPrompts.length === 3 && !button("Build catalog").disabled);
  const scopedDeclined = window.operations.length === 0;
  const scopedConfirmation = window.runPrompts.at(-1);
  window.rejectRunPrompt = false;
  window.cancelReplacementBackup = true;
  button("Build catalog").click();
  await until(() => window.runPrompts.length === 4 && !button("Build catalog").disabled);
  const scopedBackupCanceled = window.operations.length === 0 &&
    JSON.stringify(window.folderScopeStore) === JSON.stringify(savedScopes);
  window.cancelReplacementBackup = false;
  button("Build catalog").click();
  await until(() => window.operations.length === 1 && !button("Build catalog").disabled);
  const request = structuredClone(window.operation);
  const scopesPreserved = window.folderScopeSaveCount === scopeSaves &&
    JSON.stringify(window.folderScopeStore) === JSON.stringify(savedScopes) &&
    !picker.querySelector(".folder-scope-trigger").textContent.includes("All folders");
  const replacementNotMeasured = document.querySelector(".catalog-depth-guide").textContent.includes("No matching run measured");
  window.replacementCollections = [];
  button("Build catalog").click();
  await until(() => window.operations.length === 2 && !button("Build catalog").disabled);
  const ordinaryRequest = structuredClone(window.operation);
  document.querySelectorAll('.run-source-list input[name="operation-source"]')[1].click();
  await until(() => document.querySelectorAll(".folder-scope-picker").length === 2);
  const secondPicker = document.querySelectorAll(".folder-scope-picker")[1];
  secondPicker.querySelector("button").click();
  await until(() => secondPicker.querySelectorAll(".folder-scope-list input").length === 2);
  secondPicker.querySelector(".folder-scope-list input").click();
  secondPicker.querySelector("button").click();
  await until(() => !button("Build catalog").disabled);
  window.replacementCollectionsByLibraryId = {
    "f48c8cc2-4e8d-4c54-9ab8-0ad4a51e0841": [{
      libraryId: "old-library", generation: 7, name: "Old child", sourcePath: "C:\\fixture\\First\\Child",
      albumCount: 4, trackCount: 20,
    }],
  };
  button("Build catalog").click();
  await until(() => window.operations.length === 3);
  return { declined, canceledBackup, incompatibleBlocked, oldBackendBlocked, scopedDeclined, scopedBackupCanceled, replacementNotMeasured,
    scopedConfirmation, scopesPreserved, confirmation, request,
    ordinaryRequest, mixedRequest: structuredClone(window.operation), saved: window.saveCount };
}

async function exerciseAddedDuplicateRoot() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Added-root UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (name) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === name);
  const inputs = () => [...document.querySelectorAll('.run-source-list input[name="operation-source"]')];
  await until(() => inputs()[0]?.checked);
  window.addDuplicateRoot();
  document.querySelector(".settings-link").click();
  await until(() => button("Backend connection"));
  button("Backend connection").click();
  await until(() => button("Use existing configuration"));
  button("Use existing configuration").click();
  await until(() => document.body.innerText.includes("Loaded backend configuration"));
  button("Catalog library").click();
  await until(() => inputs().length === 3 && !inputs()[0].disabled);
  return { checked: inputs().map((input) => input.checked),
    warned: document.body.innerText.includes("Some collections enabled in Settings overlap"),
    saved: window.saveCount };
}

const timeout = setTimeout(() => { console.error("Configuration UI timed out"); app.exit(1); }, 60000);

async function exerciseFlacSession() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`FLAC session UI timed out: ${document.body.innerText.slice(0, 1500)}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (name) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === name);
  const field = (key) => document.getElementById(`session-Tools.FFmpeg.Flac.${key}`);
  const input = (element, value) => {
    const prototype = element instanceof HTMLTextAreaElement ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
    Object.getOwnPropertyDescriptor(prototype, "value").set.call(element, value);
    element.dispatchEvent(new Event("input", { bubbles: true }));
  };
  const choose = (select, value) => {
    select.value = value;
    select.dispatchEvent(new Event("change", { bubbles: true }));
  };
  const status = () => document.querySelector(".session-settings-status")?.textContent;
  const target = () => [...document.querySelectorAll(".operation-form select")]
    .find((select) => [...select.options].some((option) => option.value === "opus"));
  const previewOnce = async (expected) => {
    await until(() => button("Preview plan"));
    button("Preview plan").click();
    await until(() => window.operations.length === expected);
    await until(() => button("Start conversion"));
    return structuredClone(window.operation.parameters);
  };
  await until(() => document.querySelector('.run-source-list input[name="operation-source"]:checked'));
  choose(target(), "mp3");
  await until(() => !document.querySelector(".session-settings"));
  const hiddenForLossy = true;
  choose(target(), "flac");
  await until(() => document.querySelector(".session-settings"));
  const sections = [...document.querySelectorAll(".session-group > summary > span:first-child")].map((item) => item.textContent);
  const savedValues = { compression: field("CompressionLevel").value, cue: field("Cue").value,
    encoder: JSON.parse(field("ExtraEncoderOptions").value), resampler: field("Resampler.Engine").value };
  const untouchedStatus = status();
  const resetDisabledInitially = button("Use saved values").disabled;
  const untouchedParameters = await previewOnce(1);

  input(field("CompressionLevel"), "8");
  choose(field("Cue"), "split");
  choose(field("Resampler.Engine"), "soxr");
  await until(() => status().startsWith("3 settings differ"));
  const editedBadge = [...document.querySelectorAll(".session-group > summary > small")].map((item) => item.textContent);
  input(field("ExtraEncoderOptions"), "{");
  await until(() => document.querySelector(".session-settings-error"));
  const invalidMessage = document.querySelector(".session-settings-error").textContent;
  button("Preview plan").click();
  await until(() => document.body.innerText.includes("Fix the FLAC settings for this run first"));
  const blockedWhileInvalid = window.operations.length === 1;
  input(field("ExtraEncoderOptions"), '{"lpc_type": 2}');
  await until(() => !document.querySelector(".session-settings-error"));
  const editedParameters = await previewOnce(2);
  button("Start conversion").click();
  await until(() => window.operations.length === 3);
  const runPrompt = window.runPrompts.at(-1);
  const runParameters = structuredClone(window.operation.parameters);

  choose(target(), "mp3");
  await until(() => !document.querySelector(".session-settings"));
  const lossyParameters = await previewOnce(4);
  choose(target(), "flac");
  await until(() => document.querySelector(".session-settings"));
  const keptWhenReturning = status().startsWith("3 settings differ");
  button("Use saved values").click();
  await until(() => status() === "Using the saved FLAC settings.");
  const restoredValues = { compression: field("CompressionLevel").value, cue: field("Cue").value,
    engine: field("Resampler.Engine").value };
  const restoredParameters = await previewOnce(5);
  return { hiddenForLossy, sections, savedValues, untouchedStatus, resetDisabledInitially, untouchedParameters,
    editedBadge, invalidMessage, blockedWhileInvalid, editedParameters, runPrompt, runParameters, lossyParameters,
    keptWhenReturning, restoredValues, restoredParameters, saves: window.saveCount };
}

async function exerciseQuickRepair() {
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Quick repair UI timed out: ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  await until(() => button("Preview plan") && !button("Preview plan").disabled);
  const originalSources = [...document.querySelectorAll('.run-source-list input[name="operation-source"]:checked')]
    .map((input) => input.value);
  window.holdOperation = true;
  button("Preview plan").click();
  await until(() => window.operation?.operation === "convert");
  const source = window.operation.inputPaths[0];
  window.emitEvent({ type: "completed", status: "succeeded", exitCode: 0, diagnostics: [
    { code: "conversion-file-failed", message: "CRC mismatch in audio frame",
      path: `${source}\\Album\\failed.flac`, actions: [] },
  ] });
  window.completeOperation();
  await until(() => button("Quick repair this track…"));
  const count = window.operations.length;
  button("Quick repair this track…").click();
  await until(() => document.body.innerText.includes("Quick repair selection") &&
    button("Preview plan") && !button("Preview plan").disabled);
  if (window.operations.length !== count) throw Error("Repair handoff started work without review");
  const selected = [...document.querySelectorAll('.run-source-list input[name="operation-source"]:checked')]
    .map((input) => input.value);
  if (selected.length !== 1 || selected[0] !== source) throw Error("Repair changed the original source scope");
  const target = [...document.querySelectorAll('fieldset input[type="checkbox"]')]
    .find((input) => input.closest("label")?.textContent.includes("Album/failed.flac"));
  target.click();
  await until(() => button("Preview plan").disabled);
  target.click();
  await until(() => !button("Preview plan").disabled);
  button("Preview plan").click();
  await until(() => window.operations.length === count + 1);
  const preview = window.operation;
  if (preview.operation !== "repair" || preview.parameters.repairPaths?.[0] !== "Album/failed.flac" ||
      preview.parameters.repairCategories.integrity !== "detect" ||
      preview.parameters.repairCategories.decode !== "detect")
    throw Error(`Incorrect reviewed repair request: ${JSON.stringify(preview)}`);
  window.completeOperation();
  await until(() => button("Start repair") && !button("Start repair").disabled);
  button("Start repair").click();
  await until(() => window.operations.length === count + 2);
  if (window.operation.mode !== "run" || window.operation.parameters.repairPaths[0] !== "Album/failed.flac")
    throw Error("Repair run lost the selected file");
  window.completeOperation();
  button("Convert audio").click();
  await until(() => button("Preview plan") && !button("Preview plan").disabled);
  const restored = [...document.querySelectorAll('.run-source-list input[name="operation-source"]:checked')]
    .map((input) => input.value);
  if (JSON.stringify(restored) !== JSON.stringify(originalSources)) throw Error("Repair changed conversion selection");
  if (window.saveCount !== 0) throw Error("Quick repair changed saved settings");
  button("Catalog library").click();
  await until(() => document.querySelector(".catalog-failures"));
  document.querySelector(".catalog-failures-collection summary").click();
  await until(() => button("Inspect this album for repair…"));
  const beforeAlbum = window.operations.length;
  button("Inspect this album for repair…").click();
  await until(() => document.body.innerText.includes("Quick repair selection") &&
    button("Preview plan") && !button("Preview plan").disabled);
  if (window.operations.length !== beforeAlbum) throw Error("Catalog failure handoff started repair");
  button("Preview plan").click();
  await until(() => window.operations.length === beforeAlbum + 1);
  if (JSON.stringify(window.operation.parameters.repairPaths) !== '["Album"]' ||
      window.operation.parameters.repairCategories.metadata !== "fix")
    throw Error("Catalog failure album handoff lost scope or recommendations");
  window.completeOperation();
  return true;
}

async function exerciseTooltips() {
  const until = async (probe, detail = "") => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Tooltip UI timed out: ${detail}; focus=${document.activeElement?.outerHTML}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const check = (condition, message) => { if (!condition) throw Error(message); };
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  const helpButton = (label) => [...document.querySelectorAll(".help-button")]
    .find((item) => item.getAttribute("aria-label") === `About ${label}`);
  const visit = async (name, label) => {
    button(name).click();
    await until(() => helpButton(label));
  };
  const readHelp = async (label) => {
    const trigger = helpButton(label);
    check(trigger, `Missing help: ${label}`);
    check(!trigger.closest("label"), `Help button must not toggle a field: ${label}`);
    trigger.scrollIntoView({ block: "center" });
    trigger.focus();
    trigger.dispatchEvent(new FocusEvent("focusin", { bubbles: true }));
    const bubble = document.getElementById(trigger.getAttribute("aria-describedby"));
    await until(() => !bubble.hidden, `${label}: focus opens ${bubble.outerHTML}`);
    check(bubble.getAttribute("role") === "tooltip", "Help must identify itself as a tooltip");
    const rect = bubble.getBoundingClientRect();
    check(rect.left >= 0 && rect.right <= innerWidth && rect.top >= 0 && rect.bottom <= innerHeight,
      `Tooltip outside viewport: ${label}: ${JSON.stringify(rect.toJSON())}`);
    trigger.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", bubbles: true }));
    await until(() => bubble.hidden);
    check(document.activeElement === trigger, "Escape should retain focus");
    trigger.click();
    await until(() => !bubble.hidden);
    const text = bubble.textContent;
    trigger.blur();
    trigger.dispatchEvent(new FocusEvent("focusout", { bubbles: true, relatedTarget: document.body }));
    await until(() => bubble.hidden);
    trigger.dispatchEvent(new PointerEvent("pointerover", { bubbles: true, pointerType: "mouse" }));
    await until(() => !bubble.hidden);
    trigger.dispatchEvent(new PointerEvent("pointerout", { bubbles: true, relatedTarget: document.body }));
    await until(() => bubble.hidden);
    return text;
  };
  const selectsHaveHelp = () => {
    for (const select of document.querySelectorAll(".operation-form select")) {
      check(select.labels.length > 0, "Select is missing an associated label");
      check(document.getElementById(select.getAttribute("aria-describedby")), "Select is missing contextual help");
    }
  };
  await until(() => document.querySelector('.run-source-list input[name="operation-source"]:checked'));
  const output = {};
  output.convert = await readHelp("Existing output files");
  selectsHaveHelp();
  const target = [...document.querySelectorAll(".operation-form select")]
    .find((select) => [...select.options].some((option) => option.value === "mp3"));
  target.value = "mp3";
  target.dispatchEvent(new Event("change", { bubbles: true }));
  await until(() => helpButton("MP3 quality (VBR)"));
  selectsHaveHelp();
  output.sidecar = await readHelp("Metadata sidecars");
  await visit("Catalog library", "Rescan");
  const rescan = [...document.querySelectorAll(".operation-form select")]
    .find((select) => [...select.options].some((option) => option.value === "deep"));
  const before = rescan.value;
  check(before === "quick", "Catalog library must default to a quick rescan");
  output.rescan = await readHelp("Rescan");
  check(rescan.value === before, "Reading help changed the rescan mode");
  check(/Quick/.test(output.rescan) && /Deep/.test(output.rescan), "Rescan help must explain Quick and Deep");
  output.database = await readHelp("Catalog database (always saved)");
  output.archive = await readHelp("Original FLAC metadata archive");
  selectsHaveHelp();
  await visit("Find duplicates", "cataloged collections");
  output.collections = await readHelp("cataloged collections");
  output.filter = await readHelp("collection availability");
  await visit("Repair metadata", "Preview only (don't write repaired files)");
  output.repair = await readHelp("Preview only (don't write repaired files)");
  selectsHaveHelp();
  document.querySelector(".settings-link").click();
  await until(() => button("Duplicate selection"));
  button("Duplicate selection").click();
  await until(() => helpButton("Protected library roots (one path per line)"));
  output.protected = await readHelp("Protected library roots (one path per line)");
  button("Scanning").click();
  await until(() => document.getElementById("config-ScanTier"));
  output.incremental = await readHelp("Incremental");
  const ids = [...document.querySelectorAll("[id]")].map((element) => element.id);
  check(new Set(ids).size === ids.length, "Duplicate help/control IDs");
  check(window.saveCount === 0 && window.operations.length === 0, "Help must not save settings or start work");
  return output;
}

async function exerciseNotifications() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error("Notification UI did not reach expected state");
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  await until(() => document.querySelector(".session-group") &&
    document.querySelector('.run-source-list input:checked') && button("Build catalog") === undefined);
  const priorityButton = () => document.querySelector(".priority-notification-button");
  if (window.holdUnfinishedWork) {
    await until(() => window.releaseUnfinishedWork && document.querySelector(".notification-checking"));
    if (priorityButton()) throw Error("Routine saved-job checking must not show a priority alert");
    window.releaseUnfinishedWork();
  }
  await until(() => !document.querySelector(".notification-checking"));
  await until(() => window.sessionSaveCount > 0);
  if (priorityButton()) throw Error("An empty notification list must not show a priority alert");
  const group = document.querySelector(".session-group");
  const summary = group.querySelector("summary");
  if (group.open || getComputedStyle(summary, "::before").content === "none" ||
      getComputedStyle(summary.querySelector(".when-collapsed")).display === "none")
    throw Error("Collapsed FLAC section lacks visible expansion cues");
  summary.click();
  if (!group.open || getComputedStyle(summary.querySelector(".when-expanded")).display === "none" ||
      getComputedStyle(summary.querySelector(".when-collapsed")).display !== "none")
    throw Error("Expanded FLAC section lacks a visible collapse state");
  summary.click();
  if (group.open) throw Error("FLAC section did not collapse");

  button("Catalog library").click();
  await until(() => button("Build catalog") && !button("Build catalog").disabled);
  window.rejectStartOperation = true;
  button("Build catalog").click();
  const center = await until(() => {
    const element = document.querySelector(".notification-center");
    return element?.open && element.textContent.includes("Fixture worker launch failed") && element;
  });
  const priority = await until(priorityButton);
  if (!priority.classList.contains("is-error") || !priority.querySelector("svg") ||
      !priority.textContent.includes("Catalog library: Fixture worker launch failed") ||
      !priority.closest(".application-status") || priority.closest(".workbench"))
    throw Error("Failure needs a contextual error icon and summary in the shared header");
  await until(() => JSON.parse(localStorage.getItem("audio-library-session-state")).notifications
    .some((item) => item.kind === "operationFailure" &&
      item.message === "Fixture worker launch failed" && item.connection.backendPath === "fixture-backend"));
  const priorityBounds = priority.getBoundingClientRect();
  if (priorityBounds.left < 0 || priorityBounds.right > innerWidth || priorityBounds.height > 44 ||
      priority.scrollWidth > priority.clientWidth + 1)
    throw Error(`Priority notification is not compact or exceeds the viewport: ${JSON.stringify(priorityBounds.toJSON())}`);
  if (document.querySelector(".workbench .alert, .workbench .operation-failure, .workbench .task-global-notice"))
    throw Error("Operation-level messages still appear below the page title");
  const bounds = center.querySelector(".notification-drawer").getBoundingClientRect();
  if (bounds.left < 0 || bounds.right > innerWidth || bounds.bottom > innerHeight)
    throw Error(`Notifications exceed viewport: ${JSON.stringify(bounds.toJSON())}`);
  const before = document.querySelector(".page-head").getBoundingClientRect().top;
  button("Convert audio").click();
  await until(() => document.querySelector(".notification-drawer .task-global-notice"));
  if (!center.textContent.includes("Catalog library needs attention"))
    throw Error("Other-page failure lost its owning task");
  button("View details").click();
  await until(() => document.querySelector(".page-head h1")?.textContent === "Catalog library");
  button("Close").click();
  if (center.open || document.activeElement !== center.querySelector("summary"))
    throw Error("Closing notifications failed to return focus");
  if (!priorityButton()) throw Error("Closing details must not dismiss the priority alert");
  priorityButton().focus();
  priorityButton().click();
  await until(() => center.open && priorityButton().getAttribute("aria-expanded") === "true");
  if (document.querySelector(".page-head h1")?.textContent !== "Catalog library" ||
      !center.contains(document.activeElement))
    throw Error("Priority alert must open and focus the existing drawer without navigating");
  center.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", bubbles: true }));
  if (center.open || document.activeElement !== center.querySelector("summary"))
    throw Error("Escape failed to close notifications and return focus");
  if (document.querySelector(".page-head").getBoundingClientRect().top !== before)
    throw Error("Opening notifications moved the page title");
  for (const page of ["Settings", "Database", "Convert audio"]) {
    (page === "Settings" ? document.querySelector(".settings-link") : button(page)).click();
    await until(() => document.querySelector(".page-head h1")?.textContent === page);
    if (!priorityButton()?.textContent.includes("Catalog library: Fixture worker launch failed"))
      throw Error(`Priority notification lost its owning context on ${page}`);
  }
  const dismiss = await until(() => document.querySelector(".task-global-notice button[aria-label^='Dismiss']"));
  center.querySelector("summary").click();
  dismiss.click();
  await until(() => center.querySelector(".notification-count").textContent === "0" && !center.open);
  center.querySelector("summary").click();
  if (center.open || center.querySelector("summary").getAttribute("aria-disabled") !== "true")
    throw Error("Empty notifications can still be opened");
  if (priorityButton()) throw Error("Resolved errors must remove the priority alert");

  button("Catalog library").click();
  await until(() => button("Build catalog") && !button("Build catalog").disabled);
  window.rejectStartOperation = false;
  window.unfinishedJobs = [{ jobId: "priority-fixture", operation: "catalog", status: "paused", state: "paused",
    pauseReason: "user", input: "C:\\fixture\\First", output: "C:\\fixture-output", completed: 1, total: 3,
    failed: 0, suspects: [] }];
  button("Build catalog").click();
  await until(() => document.querySelector(".unfinished-paused") && !document.querySelector(".notification-checking"));
  if (priorityButton()) throw Error("A user-paused job must stay in the drawer without a priority alert");
  center.querySelector("summary").click();
  for (const [status, pauseReason, expected] of [
    ["interrupted", undefined, "Stopped unexpectedly"],
    ["failed", undefined, "Stopped after a failure"],
    ["failed-items", undefined, "Finished with failed files"],
    ["stale", undefined, "Output or recovery data unavailable"],
    ["paused", "low-disk-space", "output drive is almost full"],
    ["paused", "output-unavailable", "output folder became unavailable"],
    ["paused", "error-limit", "failure limit was reached"],
    ["paused", "user", "paused by you"],
    ["running", undefined, "Running in another window"],
  ]) {
    window.unfinishedJobs[0] = { ...window.unfinishedJobs[0], status, pauseReason };
    button("Refresh unfinished work").click();
    await until(() => document.querySelector(`.unfinished-${status}`)?.textContent.includes(expected) &&
      document.querySelector('[aria-label="Unfinished work"]').getAttribute("aria-busy") === "false");
    const shouldAlert = status !== "running" && pauseReason !== "user";
    if (Boolean(priorityButton()) !== shouldAlert)
      throw Error(`Incorrect priority classification for ${status}/${pauseReason}`);
    if (shouldAlert && !priorityButton().textContent.includes(expected))
      throw Error(`Priority alert lost the recovery context for ${status}/${pauseReason}`);
  }
  window.unfinishedJobs = [
    { ...window.unfinishedJobs[0], status: "interrupted" },
    { ...window.unfinishedJobs[0], jobId: "priority-fixture-2", status: "stale" },
  ];
  button("Refresh unfinished work").click();
  await until(() => priorityButton()?.textContent.includes("Needs attention (2)"));
  if (!priorityButton().classList.contains("is-warning")) throw Error("Recovery notices need a warning context icon");
  window.unfinishedJobs = [];
  button("Refresh unfinished work").click();
  await until(() => center.querySelector(".notification-count").textContent === "0" && !center.open);
  if (priorityButton()) throw Error("Resolving the last recovery issue must remove the shared alert");
  if (window.saveCount !== 0) throw Error("Reviewing notifications or FLAC sections saved configuration");
  return { width: innerWidth, notificationCount: center.querySelector(".notification-count").textContent };
}

app.whenReady().then(async () => {
  const directory = mkdtempSync(join(tmpdir(), "configuration-ui-"));
  const preload = join(directory, "fixture.cjs");
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles(), false,
      process.argv.includes("--tooltips-only"), false, "", process.argv.includes("--notifications-only")])}
  });`);
  process.on("exit", () => { unlinkSync(preload); rmdirSync(directory); });
  const window = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "configuration-smoke", backgroundThrottling: false } });
  await window.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  if (process.argv.includes("--notifications-only")) {
    for (const width of [1360, 760]) {
      window.setContentSize(width, 900);
      if (width === 760) await window.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
      console.log(await window.webContents.executeJavaScript(`(${exerciseNotifications})()`));
      await window.webContents.executeJavaScript(`window.audioLibrary.saveSessionNotifications([{
        id: "restored-task-error", kind: "taskError", owner: "catalog",
        createdAt: new Date().toISOString(), message: "Restored fixture error",
        connection: { backendPath: "C:\\\\previous\\\\AudioLibraryToolkit.exe", configPath: "C:\\\\previous\\\\config.json" }
      }])`);
      const reloaded = new Promise((resolve) => window.webContents.once("did-finish-load", resolve));
      await window.webContents.reload();
      await reloaded;
      const restored = await window.webContents.executeJavaScript(`(async () => {
        const until = async (probe) => {
          const start = performance.now();
          while (!probe()) {
            if (performance.now() - start > 5000) throw Error("Restored notification did not appear");
            await new Promise((resolve) => setTimeout(resolve, 10));
          }
          return probe();
        };
        await until(() => document.querySelector(".priority-notification-button"));
        const center = document.querySelector(".notification-center");
        const notice = document.querySelector(".restored-notification");
        if (center.open) throw Error("Restored notifications must leave the drawer closed on startup");
        if (!notice?.textContent.includes("From previous session") ||
            !notice.textContent.includes("Different connection") ||
            !notice.textContent.includes("previous\\\\AudioLibraryToolkit.exe"))
          throw Error("Restored notification lost its timestamp or source connection label");
        if (!document.querySelector(".page-head h1")?.textContent.includes("Convert audio"))
          throw Error("Restoring a notification changed the default page");
        document.querySelector(".notification-trigger").click();
        const dismiss = notice.querySelector("button[aria-label^='Dismiss']");
        dismiss.click();
        const start = performance.now();
        while (JSON.parse(localStorage.getItem("audio-library-session-state")).notifications.length !== 0) {
          if (performance.now() - start > 5000) throw Error("Dismissing a restored notice did not clear storage");
          await new Promise((resolve) => setTimeout(resolve, 10));
        }
        return { restored: true, connection: notice.querySelector(".restored-notification-connection").textContent };
      })()`);
      if (!restored.restored) throw Error("Notification session restoration failed");
    }
    clearTimeout(timeout);
    app.exit(0);
    return;
  }
  if (process.argv.includes("--tooltips-only")) {
    for (const width of [1360, 760]) {
      window.setContentSize(width, 900);
      if (width === 760) await window.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
      const help = await window.webContents.executeJavaScript(`(${exerciseTooltips})()`);
      assert.match(help.rescan, /unchanged files/);
      assert.match(help.rescan, /suspect stale data/);
      assert.match(help.rescan, /slower/);
      assert.match(help.database, /not the optional JSON/);
      assert.match(help.archive, /does not back up audio samples/);
      assert.match(help.filter, /keeps checked collections selected/);
      assert.match(help.repair, /Reports or logs may still be written/);
    }
    console.log("Workflow tooltips: keyboard, click, hover, Escape, viewport, labels and no side effects passed at 1360px and 760px.");
    clearTimeout(timeout);
    app.exit(0);
    return;
  }
  await window.webContents.executeJavaScript(`(async () => {
    const start = performance.now();
    while (!document.querySelector(".configured-source-field")) {
      if (performance.now() - start > 5000) throw Error("Configuration did not load");
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    document.querySelector(".settings-link").click();
  })()`);
  const wide = await window.webContents.executeJavaScript(`(${libraryLayout})()`);
  assert.ok(wide.every((row) => row.pathWidth >= 352 && row.toggleWidth >= 32 &&
    row.removeIcon && row.removeLabel && row.removeWidth >= 36 && row.removeHeight >= 36 &&
    Math.abs(row.nameTop - row.pathTop) < 1 && row.height <= 105), JSON.stringify(wide));
  assertSettingsTabsFit(await window.webContents.executeJavaScript(`(${settingsTabsLayout})()`));
  window.setContentSize(1920, 900);
  const expanded = await window.webContents.executeJavaScript(`(${settingsTabsLayout})(1920)`);
  assertSettingsTabsFit(expanded);
  assert.equal(new Set(expanded.groups.map((group) => group.top)).size, 1,
    "Settings groups wrapped despite sufficient page width");
  assert.equal(expanded.panelWidth, 900);
  for (const width of [900, 760]) {
    window.setContentSize(width, 900);
    const tabs = await window.webContents.executeJavaScript(`(${settingsTabsLayout})(${width})`);
    assertSettingsTabsFit(tabs);
    assert.ok(new Set(tabs.groups.map((group) => group.top)).size > 1, "Settings groups did not wrap on a narrow page");
    const narrow = await window.webContents.executeJavaScript(`(${libraryLayout})()`);
    assert.ok(narrow.every((row) => row.pathWidth >= 352 && row.scrollWidth <= row.clientWidth + 1),
      JSON.stringify(narrow));
  }
  for (const width of [1280, 760]) {
    window.setContentSize(width, 600);
    await window.webContents.executeJavaScript(`(${settingsTabsLayout})(${width})`);
    const scrolling = await window.webContents.executeJavaScript(`(${workbenchScrollLayout})()`);
    assertWorkbenchScrollLayout(scrolling, `Settings at ${width}px`);
  }
  await window.webContents.executeJavaScript(
    '[...document.querySelectorAll(".nav-item")].find((item) => item.textContent.trim() === "Catalog library").click()');
  for (const [width, height, zoom] of [[1280, 670, 1], [1360, 741, 1.25], [980, 681, 1.25]]) {
    window.setContentSize(width, height);
    window.webContents.setZoomFactor(zoom);
    const scrolling = await window.webContents.executeJavaScript(`(${workbenchScrollLayout})([${width}, ${height}, ${zoom}])`);
    assertWorkbenchScrollLayout(scrolling, `Catalog at ${width}×${height}, zoom ${zoom}`);
  }
  window.webContents.setZoomFactor(1);
  window.setContentSize(1360, 900);
  await window.webContents.executeJavaScript('document.querySelector(".glyph-convert").parentElement.click()');
  const result = await window.webContents.executeJavaScript(`(${exercise})()`);
  assert.deepEqual(result.libraryPatch.Library.MediaDirectoryList, [
    { LibraryId: "d0d5f688-4e8d-4c54-9ab8-0ad4a51e0841", mediaPath: "C:\\fixture\\Second",
      mediaName: "Renamed", isActive: true, custom: 7 },
    { LibraryId: result.libraryPatch.Library.MediaDirectoryList[1].LibraryId,
      mediaPath: "C:\\fixture\\Third", mediaName: null, isActive: true },
  ]);
  assert.match(result.libraryPatch.Library.MediaDirectoryList[1].LibraryId,
    /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i);
  assert.deepEqual(result.formatPatch, { Tools: { FFmpeg: { Flac: { BitsPerSample: 24, ExtraEncoderOptions: {} } } } });
  assert.deepEqual(result.initialSources.map((source) => source.disabled), [false, false]);
  assert.ok(result.initialSources[0].text.includes("First") && result.initialSources[1].text.includes("Second"));
  assert.equal(result.defaultQuality, "6");
  assert.equal(result.sources.length, 2);
  assert.ok(result.sources.every((source) => !source.disabled));
  assert.equal(result.restoredTier, "catalog");
  assert.equal(result.archive, "none");
  assert.deepEqual(result.scanBatch.inputLibraryIds, [
    "d0d5f688-4e8d-4c54-9ab8-0ad4a51e0841",
    result.libraryPatch.Library.MediaDirectoryList[1].LibraryId,
  ]);
  assert.ok(result.defaultSecondUnchecked && result.temporarySelectionNotSaved && result.sourceSelectionNotSaved);
  assert.ok(result.defaultScopeLabel && result.scopeStayedInline && result.scopeDidNotChangeLibrarySelection,
    "Folder scope should stay compact and separate from collection selection");
  assert.ok(result.oldRootScopeIgnored && result.restoredSecondSourceScope &&
    result.folderScopeSavedOutsideConfiguration &&
    result.folderScopeResetSaved,
    "Folder exclusions should persist separately from backend configuration and reset durably");
  assert.deepEqual(result.previewBatch.inputPaths, ["C:\\fixture\\First", "C:\\fixture\\Second"]);
  assert.equal(result.previewBatch.mode, "preview");
  assert.ok(result.batchProgressReset);
  assert.deepEqual(result.executionBatch.inputPaths, result.previewBatch.inputPaths);
  assert.equal(result.executionBatch.mode, "run");
  assert.ok(result.previewInvalidated && result.stalePreviewIgnored && result.staleEstimateIgnored &&
    result.singleLineSource && result.estimateErrorVisible);
  assert.ok(result.privateSelectionSurvivedSave && result.temporaryOverrideAvailable);
  assert.ok(result.runPrompts.some((prompt) => prompt.includes("Selected sources (2)") &&
    prompt.includes("C:\\fixture\\First") && prompt.includes("C:\\fixture\\Second")));
  assert.equal(result.operation.parameters.outputDirectory, undefined);
  assert.equal(result.convertHasManualSource, false);
  assert.equal(result.scanHasManualSource, false);
  assert.ok(result.cancelled && result.failedRestorePreservesDraft && result.restoreDidNotSave && result.otherPagePreserved);
  assert.deepEqual(result.restoredFormatPatch, {
    Scan: { ScanTier: "integrity" },
    Tools: { FFmpeg: { Flac: { BitsPerSample: 16 } } },
  });
  assert.ok(result.libraryResetDraftOnly && result.emptyConvertBlocked && result.emptyScanBlocked && result.connectionCleared);
  assert.ok(result.allDisabledBlocked && result.profileResetDraftOnly);
  assert.deepEqual(result.emptyLibraryPatch, { Library: { OutDirectory: "", MediaDirectoryList: [] } });
  assert.equal(result.savedProfiles.profiles[0].scoreMargin, 8);
  assert.deepEqual(result.savedProfiles.profiles[0].protectedRoots, []);
  assert.ok(result.restorePrompts.some((prompt) => prompt.includes("No folders or files are deleted")));
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles(), true])}
  });`);
  const repeatedWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "repeated-source-smoke", backgroundThrottling: false } });
  await repeatedWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const repeated = await repeatedWindow.webContents.executeJavaScript(`(${exerciseRepeatedSources})()`);
  assert.deepEqual(repeated.initialChecks, [false, false]);
  assert.ok(repeated.startupNotice.includes("left unchecked") && repeated.refused && repeated.warning.includes("Deselect"));
  assert.deepEqual(repeated.preview.inputPaths, ["C:\\fixture\\First"]);
  assert.deepEqual(repeated.scan.inputLibraryIds, ["d0d5f688-4e8d-4c54-9ab8-0ad4a51e0841"]);
  assert.equal(repeated.scan.inputFolderExclusions, undefined);
  assert.equal(repeated.scan.parameters.archiveFlacMetadata, "binary");
  assert.equal(repeated.saved, 0);
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles(), false, false, true])}
  });`);
  const overlappingWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "overlapping-source-smoke", backgroundThrottling: false } });
  await overlappingWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const overlapping = await overlappingWindow.webContents.executeJavaScript(`(${exerciseOverlappingSources})()`);
  assert.deepEqual(overlapping.initialChecks, [false, false]);
  assert.ok(overlapping.warningNamesBothRoots && overlapping.warningClearsWhenResolved && overlapping.refused);
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles()])}
  });`);
  const addedRootWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "added-root-smoke", backgroundThrottling: false } });
  await addedRootWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const addedRoot = await addedRootWindow.webContents.executeJavaScript(`(${exerciseAddedDuplicateRoot})()`);
  assert.deepEqual(addedRoot.checked, [false, false, false]);
  assert.ok(addedRoot.warned);
  assert.equal(addedRoot.saved, 0);
  for (const fixture of ["disabled-overlap", "enabled-overlap"]) {
    writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
      func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles(), false, false, false, fixture])}
    });`);
    const selectionWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
      webPreferences: { preload, partition: `selection-${fixture}-smoke`, backgroundThrottling: false } });
    await selectionWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
    const selection = await selectionWindow.webContents.executeJavaScript(`(${exerciseSelectionPolicy})()`);
    assert.deepEqual(selection.initialChecks, [fixture === "disabled-overlap", false, true, false]);
    if (fixture === "disabled-overlap") assert.equal(selection.initialRunNotice, "");
    else assert.match(selection.initialRunNotice, /enabled in Settings overlap.*left unchecked for this session/);
    assert.match(selection.settingsNotice, /Settings notice:.*Unselected entries do not block this run/);
    for (const name of ["missingDisabled", "actionsTogether", "conflictIsRunSelection", "conflictRefused", "recheckPreserved",
      "missingNotRunError", "settingsOverlap", "missingSettingsOnly", "enabledWarning", "unsavedDraftDidNotChangeRun"])
      assert.equal(selection[name], true, `${fixture}: ${name}`);
    assert.equal(selection.saved, 0);
    assert.equal(selection.operations, 0);
    selectionWindow.destroy();
  }
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles()])}
  });`);
  const flacWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "flac-session-smoke", backgroundThrottling: false } });
  await flacWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const flacSession = await flacWindow.webContents.executeJavaScript(`(${exerciseFlacSession})()`);
  assert.ok(flacSession.hiddenForLossy);
  assert.deepEqual(flacSession.sections, ["Sample rate", "Bit depth", "Channels", "Encoder", "Existing FLAC files",
    "Sources and decoding", "Tags", "Cue sheets", "Artwork", "FLAC resampler"]);
  assert.deepEqual(flacSession.savedValues, { compression: "-1", cue: "keep", encoder: { lpc_type: 2 }, resampler: "swr" });
  assert.equal(flacSession.untouchedStatus, "Using the saved FLAC settings.");
  assert.ok(flacSession.resetDisabledInitially);
  assert.equal(flacSession.untouchedParameters.flac, undefined);
  assert.match(flacSession.invalidMessage, /is not valid JSON/);
  assert.ok(flacSession.blockedWhileInvalid);
  assert.deepEqual(flacSession.editedBadge.sort(), ["1 edited", "1 edited", "1 edited"]);
  assert.deepEqual(flacSession.editedParameters.flac,
    { CompressionLevel: 8, Cue: "split", Resampler: { Engine: "soxr" } });
  assert.deepEqual(flacSession.runParameters.flac, flacSession.editedParameters.flac);
  assert.ok(flacSession.runPrompt.includes("FLAC settings changed for this run only") &&
    flacSession.runPrompt.includes("8") && flacSession.runPrompt.includes("split") && flacSession.runPrompt.includes("soxr"));
  assert.equal(flacSession.lossyParameters.flac, undefined);
  assert.ok(flacSession.keptWhenReturning);
  assert.deepEqual(flacSession.restoredValues, { compression: "-1", cue: "keep", engine: "swr" });
  assert.equal(flacSession.restoredParameters.flac, undefined);
  assert.equal(flacSession.saves, 0);
  const timingWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "catalog-timing-smoke", backgroundThrottling: false } });
  await timingWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const timing = await timingWindow.webContents.executeJavaScript(`(${exerciseCatalogTiming})()`);
  assert.ok(Object.values(timing).every(Boolean), JSON.stringify(timing));
  timingWindow.destroy();
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles(), false, false, false, "", false, true])}
  });`);
  const repairWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "quick-repair-smoke", backgroundThrottling: false } });
  await repairWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  assert.ok(await repairWindow.webContents.executeJavaScript(`(${exerciseQuickRepair})()`));
  repairWindow.destroy();
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles()])}
  });`);
  const folderWindow = new BrowserWindow({ show: false, width: 760, height: 700,
    webPreferences: { preload, partition: "folder-picker-layout-smoke", backgroundThrottling: false } });
  await folderWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const folderLayout = await folderWindow.webContents.executeJavaScript(`(${exerciseFolderPickerLayout})()`);
  assert.ok(Object.values(folderLayout).every(Boolean), JSON.stringify(folderLayout));
  folderWindow.destroy();
  const replacementWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "catalog-replacement-smoke", backgroundThrottling: false } });
  await replacementWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const replacement = await replacementWindow.webContents.executeJavaScript(`(${exerciseCatalogReplacement})()`);
  assert.ok(replacement.declined && replacement.canceledBackup && replacement.incompatibleBlocked && replacement.oldBackendBlocked &&
    replacement.scopedDeclined && replacement.scopedBackupCanceled && replacement.scopesPreserved && replacement.replacementNotMeasured);
  assert.match(replacement.scopedConfirmation, /Included folders and files directly in the collection root/);
  assert.match(replacement.scopedConfirmation, /unchecked folders from the replaced collections will not be retained/);
  assert.deepEqual(replacement.request.inputFolderExclusions, [["Album"]]);
  assert.deepEqual(replacement.ordinaryRequest.inputFolderExclusions, [["Album"]]);
  assert.deepEqual(replacement.mixedRequest.inputFolderExclusions, [["Album"], ["Album"]]);
  assert.equal(replacement.mixedRequest.inputCatalogReplacements[1], null);
  assert.match(replacement.confirmation, /Old parent.*C:\\fixture/);
  assert.match(replacement.confirmation, /4 albums, 20 tracks/);
  assert.match(replacement.confirmation, /including data outside/);
  assert.deepEqual(replacement.request.inputCatalogReplacements, [{
    replaceCatalogs: [{ libraryId: "old-library", generation: 7 }],
    backupPath: "C:\\backup\\before-replacement.sqlite",
  }]);
  assert.equal(replacement.saved, 0);
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles(), false, false, false, "", true])}
  });`);
  const pauseWindow = new BrowserWindow({ show: false, width: 1360, height: 900,
    webPreferences: { preload, partition: "pause-settings-smoke", backgroundThrottling: false } });
  await pauseWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const pauseSettings = await pauseWindow.webContents.executeJavaScript(`(${exercisePauseSettings})()`);
  assert.ok(Object.values(pauseSettings).every(Boolean), JSON.stringify(pauseSettings));
  console.log("Configuration UI: compact folder scope, wrapping settings tabs, page defaults and configured-only sources passed.");
  clearTimeout(timeout);
  app.exit(0);
}).catch((error) => { console.error(error); app.exit(1); });

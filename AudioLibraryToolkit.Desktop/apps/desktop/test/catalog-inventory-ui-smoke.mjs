import { mkdirSync, writeFileSync, rmSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { join } from "node:path";
import { app, BrowserWindow } from "electron";
import { comparisonReport } from "./fixtures/duplicate-comparison.mjs";
import { defaultDuplicateSelectionProfiles } from "../desktop/duplicate-selection-profiles.mjs";

function installBridge(report, profiles) {
  const settings = { backendPath: "backend-a", configPath: "config", outputDirectory: "out",
    libraryPath: "", pauseScope: "album" };
  window.inventoryRequests = [];
  window.operationRequests = [];
  window.reportRequests = [];
  window.cancelledReports = [];
  window.groupRequests = [];
  window.forgetRequests = [];
  window.deleteRequests = [];
  window.databaseRequests = [];
  window.databaseResponses = {
    databaseInfo: () => [{ type: "databaseInfo", databasePath: "out\\catalog-v2.sqlite", fileBytes: 4194304,
      walBytes: 0, pageSize: 4096, pageCount: 1024, freelistCount: 256, journalMode: "wal", schemaVersion: "2",
      createdUtc: "2026-01-01T00:00:00Z", sqliteVersion: "3.46.0", activeCollections: 1, forgottenCollections: 1,
      runs: 3, currentAlbums: 12000, currentFiles: 100000, removedAlbums: 2, removedFiles: 9 }],
    catalogStatistics: () => [{ type: "catalogStatistics", albums: 12000, files: 100000, totalBytes: 2e12,
      totalDurationSeconds: 3.6e7, formats: { flac: 90000, mp3: 10000 }, sampleRates: { 44100: 80000 },
      bitDepths: { 16: 70000 }, channels: { 2: 100000 }, missingTags: { title: 3 },
      findingSeverities: { warning: 4 }, findingCodes: { MISSING_TITLE: 3 } }],
    missingFiles: (request) => [{ type: "missingFiles", libraryId: request.libraryIds[0], name: "Ready collection",
      sourcePath: "source", rootAvailable: true, checked: 100000, savedFiles: 100000, missing: 2,
      missingPaths: ["source\\gone-1.flac", "source\\gone-2.flac"], truncated: false }],
    pruneCatalog: (request) => [{ type: "catalogPrune", libraryId: request.libraryId, preview: request.preview === true,
      files: 9, albums: 2, runs: 1, generation: 4, ...(request.preview ? {} : { backupPath: "backup.sqlite" }) }],
    relocateCatalog: (request) => [{ type: "catalogRelocated", libraryId: request.libraryId, previousPath: "source",
      sourcePath: "moved-source", generation: 5 }],
    optimizeDatabase: () => [{ type: "databaseOptimized", bytesBefore: 4194304, bytesAfter: 2097152 }],
  };
  window.holdGroups = false;
  window.openedFolders = [];
  window.resultReport = report;
  window.groupData = report.groups;
  window.sessionState = { version: 1, notifications: [], activeOperation: null };
  window.findRequests = [];
  window.cancelledFinds = [];
  window.confirm = () => true;
  window.audioLibrary = {
    getSettings: async () => settings,
    getFolderScopes: async () => ({ version: 1, scopes: {} }),
    getSessionState: async () => ({ state: window.sessionState }),
    saveSessionNotifications: async (notifications) => {
      window.sessionState = { ...window.sessionState, notifications };
      return window.sessionState;
    },
    onSessionStateError: () => () => {},
    resolveSourcePaths: async (paths) => paths.map((path) => ({ path, resolvedPath: path })),
    planCatalogReplacement: async (ids) => ({ supported: true,
      sources: ids.map((libraryId) => ({ libraryId, collections: [] })) }),
    saveFolderScope: async () => ({ version: 1, scopes: {} }),
    saveSettings: async (value) => Object.assign(settings, value),
    discoverBackend: async () => "backend-b",
    readBackendConfiguration: async () => ({ schemaVersion: 1, path: "config", exists: true,
      revision: "revision", configuration: { OutDirectory: "out", MediaDirectoryList: [] } }),
    listUnfinishedWork: async () => [],
    getDuplicateSelectionProfiles: async () => profiles,
    getOperationPaths: async () => ({
      catalogDirectory: "catalog", reportPath: "out/report.json",
      trackDuplicateReportPath: "out/track-duplicates.json",
    }),
    listCatalogCollections: (_id, progress) => new Promise((resolve, reject) => {
      window.inventoryRequests.push({ resolve, reject, progress, backend: settings.backendPath });
    }),
    forgetCatalogCollection: async (libraryId, generation) => {
      window.forgetRequests.push({ libraryId, generation });
      return "Collection excluded from matching. Its records and root reservation remain.";
    },
    deleteCatalogCollection: async (libraryId, generation, name) => {
      window.deleteRequests.push({ libraryId, generation, name });
      return "Saved catalog data removed after backup.";
    },
    runDatabaseAction: async (_id, request) => {
      window.databaseRequests.push(request);
      return { records: window.databaseResponses[request.action]?.(request) ?? [] };
    },
    estimateSourceAlbums: async () => [],
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: () => () => {},
    onOperationEvent: () => () => {},
    onOperationError: () => () => {},
    onOperationResult: (handler) => { window.completeFind = handler; return () => {}; },
    startOperation: async (request) => {
      window.operationRequests.push(request);
      window.findRequests.push(request);
    },
    cancelOperation: async (requestId) => { window.cancelledFinds.push(requestId); },
    loadDuplicateReport: (path, id) => new Promise((resolve, reject) =>
      window.reportRequests.push({ path, id, resolve, reject })),
    cancelDuplicateReport: async (id) => { window.cancelledReports.push(id); return true; },
    closeDuplicateReport: async () => { window.closedReports = (window.closedReports ?? 0) + 1; },
    readDuplicateReportGroups: (_id, offset) => window.holdGroups
      ? new Promise((resolve) => window.groupRequests.push({ resolve }))
      : Promise.resolve(window.groupData.slice(offset, offset + 8).map(JSON.stringify)),
    openAlbumFolder: async (folder) => { window.openedFolders.push(folder); },
  };
}

async function exercise() {
  const check = (value, message) => { if (!value) throw Error(message); };
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  const find = () => [...document.querySelectorAll(".page-action-bar button")]
    .find((item) => /^(Find duplicates|Update results|Search again)(?: \(|$)/.test(item.textContent.trim()));
  const checks = () => [...document.querySelectorAll('input[name$="-catalog"]')];
  const filter = (label) => [...document.querySelectorAll(".catalog-picker-filter button")]
    .find((item) => item.textContent.trim().startsWith(label));
  const catalogPath = () => document.querySelector('input[placeholder="Path to generated catalog JSON"]');
  const report = () => document.querySelector(".duplicate-review");
  const resultPath = () => document.querySelector(".duplicate-results-file")?.dataset.reportPath;
  const alerts = () => [...document.querySelectorAll('[role="alert"]')].map((item) => item.textContent).join("\n");
  const until = async (probe, message) => {
    const start = Date.now();
    while (!probe()) {
      if (Date.now() - start > 12000) throw Error(`Timed out: ${message}\n${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const settle = () => new Promise((resolve) => setTimeout(resolve, 80));
  const idle = () => new Promise((resolve) => setTimeout(resolve, 700));
  const ready = { name: "Ready collection", libraryId: "catalog-A", catalogPath: "shared.sqlite",
    sourcePath: "\\\\?\\R:\\tmp\\24",
    active: true, status: "ready", contentKey: "content-A", albumCount: 12000, trackCount: 100000,
    generation: 4, lifecycleState: "active", configuredState: "enabled",
    lastFullRunUtc: "2026-01-02T03:04:05Z", conflicts: [] };
  const readyB = { ...ready, name: "Second collection", libraryId: "catalog-B", contentKey: "content-B",
    sourcePath: "R:\\tmp\\25\\flac" };
  const unavailable = { ...ready, name: "Incomplete collection", libraryId: "catalog-incomplete",
    status: "not-scanned", reason: "No committed run" };
  const inventory = { supported: true, collections: [ready, readyB, unavailable] };
  const finishFind = (request) => window.completeFind({
    requestId: request.requestId, status: "succeeded", exitCode: 0, stdout: "", stderr: "",
  });
  let snapshotId = 0;
  const finishReport = (request) => request.resolve({ id: ++snapshotId, status: window.resultReport.status,
    statistics: window.resultReport.statistics, groupCount: window.groupData.length });

  await until(() => document.querySelector(".page-head h1")?.textContent === "Convert audio", "settings load");
  await settle();
  button("Find duplicates").click();
  await until(() => window.inventoryRequests.length === 1 && find(), "initial inventory request");
  check(document.querySelector(".duplicate-session").textContent.includes("Checking catalog readiness") &&
    document.querySelector(".run-chip").textContent.trim() === "Checking", "Readiness must be visible immediately");
  check(!catalogPath() && find().disabled,
    `Unknown support must not expose legacy inputs or allow Find (path=${Boolean(catalogPath())}, ` +
    `findDisabled=${find()?.disabled})`);
  check(![...document.querySelectorAll("button")].some((item) =>
    /Open (saved results|a different saved results file|existing report)/.test(item.textContent)) &&
    !("openDuplicateReportPath" in window.audioLibrary), "Saved-file loading is not exposed");
  check(!button("Open last completed session") && !button("Skip automatic loading") &&
    !button("Resume automatic loading"), "No saved-session or automatic-loading controls");
  window.inventoryRequests[0].progress({ phase: "catalog.inventory", label: "Reading SQLite catalog inventory",
    completed: 3, total: null, unit: "collections" });
  await until(() => document.querySelector(".duplicate-session").textContent.includes("3 collections"), "collection count");
  check(find().disabled && !document.querySelector(".duplicate-session").textContent.includes("100%"),
    "Finishing one batch must not imply readiness");
  window.inventoryRequests[0].progress({ phase: "catalog.inventory.discovery", label: "Discovering catalogs",
    detail: "", completed: 2, total: null, unit: "collections" });
  await until(() => document.querySelector(".duplicate-session").textContent.includes("2 collections"), "unknown total");
  window.inventoryRequests[0].reject(Error("Initial catalog check failed"));
  await until(() => alerts().includes("Initial catalog check failed"), "initial error");
  check(!catalogPath() && find().disabled && document.querySelector(".run-chip").textContent.trim() === "Needs attention",
    "Failed readiness must not enable a fallback");
  button("Refresh collections").click();
  await until(() => window.inventoryRequests.length === 2, "inventory retry");
  window.inventoryRequests[1].resolve({ supported: false, collections: [] });
  await until(() => alerts().includes("The selected backend does not provide SQLite catalog inventory."), "unsupported backend");
  check(!catalogPath() && find().disabled, "Unsupported backend cannot search a prototype JSON folder");
  button("Refresh collections").click();
  await until(() => window.inventoryRequests.length === 3, "inventory recheck");
  check(find().disabled && !catalogPath(), "Recheck keeps Find disabled without exposing a JSON path");
  window.inventoryRequests[2].reject(Error("Inventory unavailable"));
  await until(() => alerts().includes("Inventory unavailable"), "recheck failure");
  check(find().disabled, "Inventory failure blocks Find");
  button("Refresh collections").click();
  await until(() => window.inventoryRequests.length === 4, "inventory recovery");
  window.inventoryRequests[3].resolve(inventory);
  await until(() => checks().length === 2, "ready inventory");
  check(checks().every((item) => !item.checked && !item.disabled) && find().disabled &&
    filter("Ready only").getAttribute("aria-pressed") === "true" &&
    filter("Ready only").textContent.includes("(2)") &&
    filter("Not ready").textContent.includes("(1)") &&
    filter("All collections").textContent.includes("(3)") &&
    document.querySelector(".catalog-filter-summary").textContent.includes("Showing 2 of 3"),
    "Ready only is the visible default with accurate availability counts; collections start unchecked");
  const availability = document.querySelector(".catalog-picker-filter");
  check(availability.scrollWidth <= availability.clientWidth + 1 &&
    getComputedStyle(filter("Ready only")).borderColor !== getComputedStyle(filter("Not ready")).borderColor,
    "Availability buttons fit the workbench and visibly distinguish the active choice");
  filter("Not ready").focus();
  check(document.activeElement === filter("Not ready"), "Availability filters are keyboard-focusable");
  filter("Not ready").click();
  await until(() => checks().length === 1 && checks()[0].disabled, "not-ready filter");
  check(filter("Not ready").getAttribute("aria-pressed") === "true" &&
    document.querySelector(".catalog-filter-summary").textContent.includes("Showing 1 of 3"),
    "Not ready applies immediately and retains the unavailable reason");
  filter("All collections").click();
  await until(() => checks().length === 3, "all collections filter");
  check(checks().every((item) => !item.checked) && checks()[2].disabled,
    "All collections reveals unready catalogs without enabling them");
  filter("Ready only").click();
  await until(() => checks().length === 2, "return to ready collections");
  check(document.querySelector(".duplicate-results-status--none")?.textContent.includes("Not searched yet") &&
    find().textContent.trim() === "Find duplicates" && !document.querySelector(".operation-form .primary-button"),
    "Before any search the status panel owns the only search action");
  await idle();
  check(window.findRequests.length === 0 && window.reportRequests.length === 0, "No automatic initial work");

  checks()[0].click();
  checks()[1].click();
  checks()[0].click();
  checks()[0].click();
  await idle();
  check(!document.querySelector(".source-repeat-warning"),
    "Separate saved roots do not show overlap warnings");
  check(!find().disabled && window.findRequests.length === 0 && window.reportRequests.length === 0,
    "Selection warnings update without searching or loading reports");
  filter("Not ready").click();
  await until(() => checks().length === 1, "hide selected ready collections");
  check(!find().disabled && find().textContent.includes("(2 collections)"),
    "Hiding ready collections keeps them selected for the next search");
  filter("All collections").click();
  await until(() => checks().length === 3, "show retained selections");
  check(checks()[0].checked && checks()[1].checked && !checks()[2].checked &&
    window.findRequests.length === 0 && window.reportRequests.length === 0,
    "Availability filters change visibility only, without selection loss or automatic work");
  filter("Ready only").click();
  await until(() => checks().length === 2, "restore ready filter");
  checks()[1].click();
  await settle();
  find().click();
  await until(() => window.findRequests.length === 1, "explicit first search");
  const first = window.findRequests[0];
  check(JSON.stringify(first.parameters.libraryIds) === JSON.stringify(["catalog-A"]) && !first.parameters.jsonDirectories,
    "Find uses the submitted collection set");
  checks()[1].click();
  await idle();
  check(window.findRequests.length === 1 && window.cancelledFinds.length === 0 &&
    JSON.stringify(first.parameters.libraryIds) === JSON.stringify(["catalog-A"]),
    "Changing draft selection must not cancel or change the in-flight search");
  finishFind(first);
  await until(() => window.reportRequests.length === 1, "first report loading");
  checks()[0].click();
  await settle();
  check(window.cancelledReports.length === 0 && button("Stop loading"),
    "Draft changes must not abort submitted report preparation");
  finishReport(window.reportRequests[0]);
  await until(() => report() && !button("Stop loading"), "submitted results displayed");
  check(document.body.textContent.includes("Out of date") &&
    document.body.textContent.includes("selected collections changed") &&
    button("Update results (1 collection)") && document.querySelector(".duplicate-results-outdated") &&
    !document.querySelector(".duplicate-group-summary") &&
    [...document.querySelectorAll(".catalog-picker-row")][0].textContent.includes("In results") &&
    [...document.querySelectorAll(".copy-button")].every((item) => item.disabled),
    "Out-of-date results explain selection drift, collapse and disable copies");
  check(document.querySelector(".duplicate-results-notice")?.textContent.includes("(out of date)") &&
    button("View results"), "The results notice distinguishes a stale search");
  const originalPath = resultPath();

  find().click();
  await until(() => window.findRequests.length === 2, "explicit updated search");
  check(JSON.stringify(window.findRequests[1].parameters.libraryIds) === JSON.stringify(["catalog-B"]) &&
    resultPath() === originalPath, "Only the final selected set runs; previous results stay visible");
  finishFind(window.findRequests[1]);
  await until(() => window.reportRequests.length === 2, "replacement preparation");
  window.holdGroups = true;
  finishReport(window.reportRequests[1]);
  await until(() => window.groupRequests.length === 1, "replacement group transfer");
  check(resultPath() === originalPath && document.body.textContent.includes("displayed report is unavailable"),
    "Previous results are inert while the reader owns a replacement snapshot");
  button("Stop loading").click();
  window.groupRequests[0].resolve(window.groupData.map(JSON.stringify));
  await idle();
  check(resultPath() === originalPath && window.findRequests.length === 2 && window.reportRequests.length === 2 &&
    document.body.textContent.includes("displayed report is unavailable"), "Stopping must not load late groups or retry");
  window.holdGroups = false;
  find().click();
  await until(() => window.findRequests.length === 3, "explicit retry");
  check(JSON.stringify(window.findRequests[2].parameters.libraryIds) === JSON.stringify(["catalog-B"]),
    "The retry submits the current selected collection");
  finishFind(window.findRequests[2]);
  await until(() => window.reportRequests.length === 3, "retry report");
  finishReport(window.reportRequests[2]);
  await until(() => document.querySelector(".duplicate-results-status")?.textContent.includes("Up to date"),
    "current results ready");
  check(document.querySelector(".duplicate-results-status")?.textContent.includes("Up to date") &&
    find().textContent.trim() === "Search again" &&
    [...document.querySelectorAll(".catalog-picker-row")][1].textContent.includes("In results"),
    `Current results identify the matching collection and offer a count-specific search action ` +
    `(status=${document.querySelector(".duplicate-results-status")?.textContent}, button=${find()?.textContent}, ` +
    `row=${[...document.querySelectorAll(".catalog-picker-row")][1]?.textContent})`);
  document.querySelector(".duplicate-group-summary").click();
  const choice = await until(() => document.querySelector(".duplicate-album-choice input:not(:disabled)"), "current report choices");
  if (!choice.checked) choice.click();
  await until(() => [...document.querySelectorAll(".copy-button")].some((item) => !item.disabled), "current copies allowed");
  checks()[1].click();
  await idle();
  check(report() && find().disabled && window.findRequests.length === 3 && window.cancelledFinds.length === 0,
    "Deselecting everything retains the report without running an empty search");
  check([...document.querySelectorAll(".copy-button")].every((item) => item.disabled), "Empty draft cannot copy albums");
  checks()[1].click();
  await settle();
  check([...document.querySelectorAll(".copy-button")].some((item) => !item.disabled), "Returning to the report's set needs no search");
  button("Repair metadata").click();
  await until(() => !find(), "leave Find");
  button("Find duplicates").click();
  await until(() => window.inventoryRequests.length === 5 && report(), "navigation recheck");
  check((!find() || find().disabled) && resultPath() === originalPath, "Navigation preserves results during readiness checks");
  window.inventoryRequests[4].resolve(inventory);
  await until(() => find() && !find().disabled, "navigation readiness complete");
  await idle();
  check(checks()[1].checked && window.findRequests.length === 3 && window.reportRequests.length === 3,
    "Navigation preserves selections without searching or reopening");

  button("Refresh collections").click();
  await until(() => window.inventoryRequests.length === 6, "old-connection request");
  document.querySelector(".settings-link").click();
  await until(() => button("Backend connection"), "settings");
  button("Backend connection").click();
  const discover = await until(() => [...document.querySelectorAll("button")].find((item) =>
    item.textContent.includes("Discover")), "backend discovery");
  discover.click();
  await until(() => [...document.querySelectorAll("input")].some((item) => item.value === "backend-b"), "backend changed");
  await settle();
  button("Find duplicates").click();
  await until(() => window.inventoryRequests.length === 7, "new-connection request");
  window.inventoryRequests[5].progress({ phase: "catalog.inventory", label: "Old connection", detail: "",
    completed: 1, total: 1, unit: "collections" });
  window.inventoryRequests[5].resolve({ supported: false, collections: [] });
  await settle();
  check(!document.querySelector(".duplicate-session").textContent.includes("Old connection") &&
    !catalogPath() && find().disabled && !report(), "Old responses cannot overwrite new connection state");
  window.inventoryRequests[6].resolve(inventory);
  await until(() => checks().length === 2 && !checks()[0].disabled, "new inventory");
  check(checks().every((item) => !item.checked), "New connection starts unchecked");
  checks()[0].click();
  await settle();
  find().click();
  await until(() => window.findRequests.length === 4, "new-connection search");
  finishFind(window.findRequests[3]);
  await until(() => window.reportRequests.length === 4 && button("Stop loading"), "search report loading");
  const cancellationsBefore = window.cancelledReports.length;
  button("Stop loading").click();
  await until(() => window.cancelledReports.length > cancellationsBefore && !button("Stop loading"),
    "cancel search report loading");
  finishReport(window.reportRequests[3]);
  await idle();
  check(!report() && window.findRequests.length === 4, "A cancelled reader cannot restore results or retry");
  find().click();
  await until(() => window.findRequests.length === 5, "explicit search retry");
  finishFind(window.findRequests[4]);
  await until(() => window.reportRequests.length === 5, "retry loading");
  window.reportRequests[4].resolve({ id: ++snapshotId, status: window.resultReport.status,
    statistics: window.resultReport.statistics, groupCount: window.groupData.length,
    context: { createdUtc: "2025-01-02T03:04:05Z", collections: [{ catalogPath: ready.catalogPath,
      sourcePath: ready.sourcePath, libraryId: ready.libraryId, albums: ready.albumCount,
      tracks: 140, albumsInGroups: 2, groups: 1 }] } });
  await until(() => report() && !button("Stop loading") &&
    document.querySelector(".duplicate-results-status")?.textContent.includes("Up to date"),
    "search report displayed");
  const contextRow = document.querySelector(".duplicate-report-collections tbody tr")?.textContent ?? "";
  check(contextRow.includes(ready.sourcePath) && contextRow.includes("12000") && contextRow.includes("140"),
    "Generated results retain collection paths and counts");
  check(document.querySelector(".duplicate-report-summary-heading h3")?.textContent.includes("Search results") &&
    document.querySelector(".duplicate-results-file")?.textContent.includes("created"),
    "Generated results retain their filename and creation time");
  const successfulPath = resultPath();
  find().click();
  await until(() => window.findRequests.length === 6, "replacement search");
  finishFind(window.findRequests[5]);
  await until(() => window.reportRequests.length === 6, "replacement report loading");
  window.reportRequests[5].reject(Error("Generated report could not be read"));
  await until(() => alerts().includes("Generated report could not be read") && !button("Stop loading"),
    "report loading error");
  check(resultPath() === successfulPath && document.body.textContent.includes("Run the search again from the status panel above") &&
    [...document.querySelectorAll(".copy-button")].every((item) => item.disabled),
    "Reader failures keep prior results inert and explain search-only recovery");

  window.groupData = Array.from({ length: 80 }, () => window.resultReport.groups[0]);
  find().click();
  await until(() => window.findRequests.length === 7, "scoring search");
  finishFind(window.findRequests[6]);
  await until(() => window.reportRequests.length === 7, "scoring cancellation report");
  const clock = performance.now.bind(performance);
  const animationFrame = window.requestAnimationFrame;
  window.requestAnimationFrame = (callback) => setTimeout(() => callback(clock()), 0);
  let clockOffset = 0;
  Object.defineProperty(performance, "now", { configurable: true, value: () => clock() + (clockOffset += 10) });
  finishReport(window.reportRequests.at(-1));
  await until(() => document.querySelector(".duplicate-preparation")?.textContent.includes("Preparing album suggestions"),
    "suggestion scoring in progress");
  button("Stop loading").click();
  delete performance.now;
  window.requestAnimationFrame = animationFrame;
  await until(() => !button("Stop loading"), "scoring stopped");
  check(report() && !document.body.textContent.includes("displayed report is unavailable"),
    "Stopping suggestions keeps the validated report");
  check(document.body.textContent.includes("created before collection details were recorded"),
    "Older results without context are explained");
  button("Close results").click();
  await until(() => !report() && !resultPath() && window.closedReports === 1, "close results");
  check(window.findRequests.length === 7 && !button("Close results") && !button("View results"),
    "Closing results removes their notice without searching");
  button("Repair metadata").click();
  await until(() => !find(), "leave closed results");
  button("Find duplicates").click();
  await until(() => window.inventoryRequests.length === 8, "closed results navigation check");
  window.inventoryRequests[7].resolve(inventory);
  await until(() => !find().disabled, "closed results navigation ready");
  check(!report() && window.findRequests.length === 7 && window.reportRequests.length === 7 &&
    filter("Ready only").getAttribute("aria-pressed") === "true",
    "Navigation preserves the availability filter without restoring closed results");

  button("Refresh collections").click();
  await until(() => window.inventoryRequests.length === 9, "all-ready inventory");
  window.inventoryRequests[8].resolve({ supported: true, collections: [ready, readyB] });
  await until(() => !find().disabled, "all-ready inventory complete");
  filter("Not ready").click();
  await until(() => checks().length === 0 && document.body.textContent.includes("All collections are ready."),
    "empty not-ready filter");
  check(!find().disabled, "An empty filtered view does not clear selected ready inputs");
  button("Refresh collections").click();
  await until(() => window.inventoryRequests.length === 10, "unready inventory");
  window.inventoryRequests[9].resolve({ supported: true, collections: [unavailable] });
  await until(() => checks().length === 1 && checks()[0].disabled, "filter retained on inventory refresh");
  check(filter("Not ready").getAttribute("aria-pressed") === "true",
    "Inventory refresh retains the chosen filter");
  filter("Ready only").click();
  await until(() => checks().length === 0 &&
    document.body.textContent.includes("Choose Not ready to see what needs attention."),
    "empty ready filter");
  check(find().disabled && filter("Ready only").textContent.includes("(0)") &&
    window.findRequests.length === 7 && window.reportRequests.length === 7,
    "Unready inventory stays unselectable and availability changes never start work");

  const operationRequestOffset = window.operationRequests.length;
  button("Find track duplicates").click();
  await until(() => window.inventoryRequests.length === 11, "track-duplicate inventory");
  window.inventoryRequests[10].resolve({ supported: true,
    collections: [ready, { ...readyB, sourcePath: "R:\\tmp\\24\\flac" }] });
  await until(() => checks().length === 2 && !checks()[0].disabled, "track-duplicate collection");
  checks()[0].click();
  await settle();
  checks()[1].click();
  await until(() => alerts().includes("overlaps another selected collection"), "saved overlap refusal");
  check(checks()[0].checked && !checks()[1].checked,
    "Overlapping saved collections cannot be selected together");
  await settle();
  document.querySelector(".page-action-bar .primary-button").click();
  await until(() => window.operationRequests.length === operationRequestOffset + 1, "track-duplicate request");
  const trackRequest = window.operationRequests[operationRequestOffset];
  check(trackRequest.operation === "trackDuplicates" && trackRequest.mode === "run" &&
    trackRequest.parameters.libraryIds.includes(ready.libraryId) &&
    trackRequest.parameters.reportPath === "out/track-duplicates.json",
    "Track duplicate UI sends selected collection IDs and its default report path");
  window.completeFind({ requestId: trackRequest.requestId, status: "succeeded", exitCode: 0, stdout: "", stderr: "" });
  await until(() => document.querySelector(".run-chip")?.textContent.includes("Complete"),
    "track-duplicate completion");

  let inventoryCount = window.inventoryRequests.length;
  const resolveInventory = async (value, message) => {
    await until(() => window.inventoryRequests.length > inventoryCount, message);
    inventoryCount = window.inventoryRequests.length;
    window.inventoryRequests.at(-1).resolve(value);
    await settle();
  };
  const tab = (label) => [...document.querySelectorAll('.database-tabs [role="tab"]')]
    .find((item) => item.textContent.trim() === label);
  const pageText = () => document.querySelector(".workbench").textContent;

  button("Catalog library").click();
  const databaseLink = () => [...document.querySelectorAll(".page-head button")]
    .find((item) => /^(Open Database|Database · )/.test(item.textContent.trim()));
  await until(databaseLink, "Database link on Catalog library");
  check(!button("Manage saved collections…") && !button("Export saved catalog…"),
    "Catalog library no longer hosts database actions");
  databaseLink().click();
  const savedCollection = { ...ready, conflicts: [{
    libraryId: "catalog-retired", name: "Retired collection", sourcePath: "source\\old", enabled: false,
  }] };
  const forgottenCollection = { ...ready, name: "Retired collection", libraryId: "catalog-retired",
    sourcePath: "source\\old", status: "forgotten", lifecycleState: "forgotten",
    configuredState: "not-configured", generation: 7, contentKey: "content-retired:7",
    reason: "Excluded from matching; saved catalog records remain.", conflicts: [] };
  const managerInventory = [savedCollection, forgottenCollection];
  const managerResult = { supported: true, maintenanceSupported: true, databaseSupported: true,
    collections: managerInventory };
  await resolveInventory(managerResult, "saved collection inventory");
  await until(() => document.querySelectorAll(".catalog-manager-card").length === 2, "saved collection cards");
  check(document.querySelector(".page-head h1").textContent === "Database" &&
    tab("Collections")?.getAttribute("aria-selected") === "true" &&
    document.querySelector(".nav-item.selected")?.textContent.includes("Database"),
    "Database link opens the Collections tab with the Database rail item selected");
  check(document.querySelector(".catalog-manager-panel").textContent.includes("Retired collection") &&
    document.querySelector(".catalog-manager-conflicts")?.textContent.includes("source\\old") &&
    [...document.querySelectorAll(".catalog-manager-card")][1].textContent.includes("Excluded from matching"),
    "Manager displays saved-root conflicts and forgotten, unconfigured collections");
  check(document.querySelectorAll(".collection-database-actions").length === 1,
    "Per-collection database actions appear only for non-forgotten saved collections");

  button("Find missing files").click();
  await until(() => pageText().includes("2 of 100,000 saved tracks are missing"), "missing-file result");
  check(window.databaseRequests.at(-1).action === "missingFiles" &&
    window.databaseRequests.at(-1).libraryIds[0] === ready.libraryId &&
    pageText().includes("source\\gone-2.flac"), "Missing-file check targets the collection and lists paths");

  button("Prune history…").click();
  await until(() => button("Back up and prune…"), "prune preview");
  check(window.databaseRequests.at(-1).action === "pruneCatalog" && window.databaseRequests.at(-1).preview === true &&
    pageText().includes("9 removed tracks"), "Prune previews before any change");
  button("Back up and prune…").click();
  await until(() => pageText().includes("Pruned 9 tracks"), "prune result");
  const pruneRun = window.databaseRequests.at(-1);
  check(pruneRun.action === "pruneCatalog" && !pruneRun.preview && pruneRun.generation === "4",
    "Prune applies with the previewed generation");
  await resolveInventory(managerResult, "refresh after prune");

  button("Change source folder…").click();
  await until(() => pageText().includes("Moved to moved-source"), "relocate result");
  check(window.databaseRequests.at(-1).action === "relocateCatalog" &&
    window.databaseRequests.at(-1).libraryId === ready.libraryId, "Relocate targets the selected collection");
  await resolveInventory(managerResult, "refresh after relocate");

  tab("Overview").click();
  await resolveInventory(managerResult, "overview inventory");
  await until(() => pageText().includes("Library statistics"), "database overview");
  check(pageText().includes("out\\catalog-v2.sqlite") && pageText().includes("Needs attention") &&
    pageText().includes("flac"), "Overview shows database facts, attention items and statistics");

  tab("Maintenance").click();
  await until(() => button("Optimize…")?.closest(".page-action-bar"), "persistent maintenance action");
  button("Optimize…").click();
  await until(() => document.querySelector(".page-action-summary")?.textContent.includes("Optimized: 4.0 MB → 2.0 MB"),
    "optimize result");

  tab("Export").click();
  await until(() => window.inventoryRequests.length > inventoryCount || checks().length > 0, "export inventory");
  if (window.inventoryRequests.length > inventoryCount)
    await resolveInventory({ supported: true, databaseSupported: true, collections: [ready] }, "export inventory");
  await until(() => checks().length >= 1 && !checks()[0].disabled, "CSV export collection");
  if (!checks()[0].checked) checks()[0].click();
  await settle();
  check(!document.querySelector(".page-action-bar .primary-button").disabled, "Export is ready to preview");
  document.querySelector(".page-action-bar .primary-button").click();
  await until(() => window.operationRequests.length === operationRequestOffset + 2, "CSV export preview request");
  const exportPreviewRequest = window.operationRequests[operationRequestOffset + 1];
  check(exportPreviewRequest.operation === "exportCatalogCsv" && exportPreviewRequest.mode === "preview" &&
    exportPreviewRequest.parameters.format === "csv" &&
    exportPreviewRequest.parameters.fields.includes("normalizedTags"),
    "Export saved catalog previews the selected format and data groups");
  window.completeFind({
    requestId: exportPreviewRequest.requestId, status: "succeeded", exitCode: 0,
    stdout: JSON.stringify({
      matchingTrackCount: 1, scannedTrackCount: 1, sampleTracks: [],
      extractionCoverage: { technical: { availableTracks: 1, unavailableTracks: 0 } },
    }), stderr: "",
  });
  await until(() => document.querySelector(".export-preview")?.textContent.includes("1 matching tracks"),
    "catalog export preview result");
  document.querySelector(".page-action-bar .primary-button").click();
  await until(() => window.operationRequests.length === operationRequestOffset + 3, "CSV export request");
  const exportRequest = window.operationRequests[operationRequestOffset + 2];
  check(exportRequest.operation === "exportCatalogCsv" && exportRequest.mode === "run" &&
    exportRequest.parameters.libraryIds.includes(ready.libraryId),
    "CSV export UI sends the selected collection IDs after preview");
  check(!("outputDirectory" in exportRequest.parameters),
    "CSV export omits an unchanged output-directory override");
  window.completeFind({ requestId: exportRequest.requestId, status: "succeeded", exitCode: 0, stdout: "", stderr: "" });
  await until(() => document.querySelector(".run-chip")?.textContent.includes("Complete"),
    "CSV export completion");

  tab("Collections").click();
  await resolveInventory(managerResult, "collections inventory");
  await until(() => document.querySelectorAll(".catalog-manager-card").length === 2, "saved collection cards again");
  document.querySelector(".catalog-manager-card").querySelector("button").click();
  await until(() => window.forgetRequests.length === 1, "forget saved collection");
  check(window.forgetRequests[0].libraryId === ready.libraryId && window.forgetRequests[0].generation === "4",
    "Forget uses the selected stable ID and generation");
  await resolveInventory({ supported: true, maintenanceSupported: true, databaseSupported: true,
    collections: managerInventory.map((item) => ({ ...item, status: "forgotten", lifecycleState: "forgotten" })) },
    "refresh after forget");
  await until(() => document.querySelectorAll(".catalog-manager-card").length === 2 &&
    document.querySelector('.catalog-manager-panel [role="status"]')?.textContent.includes("excluded"),
    "forgotten inventory refreshed");
  document.querySelector(".catalog-manager-card").querySelector("button.danger-text").click();
  await until(() => window.deleteRequests.length === 1, "delete saved collection");
  check(window.deleteRequests[0].libraryId === ready.libraryId &&
    window.deleteRequests[0].generation === "4" && window.deleteRequests[0].name === ready.name,
    "Delete sends the selected stable ID, generation and display name");
  await resolveInventory({ supported: true, maintenanceSupported: true, collections: [] }, "refresh after delete");
  await until(() => document.querySelector(".catalog-manager-panel").textContent.includes("No configured or saved"),
    "empty manager after deletion");

  button("Repair metadata").click();
  await resolveInventory({ supported: true, collections: [ready] }, "repair inventory");
  button("Use another folder…").click();
  await settle();
  const repairInput = document.querySelector('input[placeholder="Path to the audio library"]');
  Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(repairInput, ready.sourcePath);
  repairInput.dispatchEvent(new Event("input", { bubbles: true }));
  await settle();
  const repairCatalogLabel = [...document.querySelectorAll("label")]
    .find((item) => item.textContent.includes("Catalog finding filter"));
  const repairCatalogSelect = document.getElementById(repairCatalogLabel.htmlFor);
  Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, "value").set.call(repairCatalogSelect, ready.libraryId);
  repairCatalogSelect.dispatchEvent(new Event("change", { bubbles: true }));
  const findingCodes = document.querySelector("#repair-catalog-codes");
  Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(findingCodes,
    "MISSING_TITLE, BAD_DATE, MISSING_TITLE");
  findingCodes.dispatchEvent(new Event("input", { bubbles: true }));
  await settle();
  document.querySelector(".page-action-bar .primary-button").click();
  await until(() => window.operationRequests.length === operationRequestOffset + 4, "catalog-guided repair preview");
  const repairRequest = window.operationRequests[operationRequestOffset + 3];
  check(repairRequest.operation === "repair" && repairRequest.mode === "preview" &&
    repairRequest.parameters.inputPath === ready.sourcePath &&
    repairRequest.parameters.catalogLibraryId === ready.libraryId &&
    JSON.stringify(repairRequest.parameters.catalogFindingCodes) === JSON.stringify(["MISSING_TITLE", "BAD_DATE"]),
    "Catalog-guided repair UI sends matching collection and deduplicated exact finding codes");
}

const scratch = fileURLToPath(new URL("../build/catalog-inventory-fixture", import.meta.url));
const timeout = setTimeout(() => { console.error("Catalog renderer timed out"); app.exit(1); }, 35000);
app.whenReady().then(async () => {
  mkdirSync(scratch, { recursive: true });
  const preload = join(scratch, "preload.cjs");
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([comparisonReport(), defaultDuplicateSelectionProfiles()])}
  });`);
  const window = new BrowserWindow({ show: false, webPreferences: {
    preload, partition: "catalog-inventory-test", backgroundThrottling: false,
  } });
  await window.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  await window.webContents.executeJavaScript(`(${exercise})()`);
  console.log("Catalog inventory renderer checks passed");
  clearTimeout(timeout);
  window.destroy();
  rmSync(scratch, { recursive: true, force: true });
  app.exit(0);
}).catch((error) => {
  console.error(error);
  clearTimeout(timeout);
  rmSync(scratch, { recursive: true, force: true });
  app.exit(1);
});

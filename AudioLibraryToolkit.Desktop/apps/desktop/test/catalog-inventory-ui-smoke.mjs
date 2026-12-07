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
  window.reportRequests = [];
  window.cancelledReports = [];
  window.groupRequests = [];
  window.holdGroups = false;
  window.openedFolders = [];
  window.resultReport = report;
  window.groupData = report.groups;
  window.findRequests = [];
  window.cancelledFinds = [];
  window.confirm = () => true;
  window.audioLibrary = {
    getSettings: async () => settings,
    saveSettings: async (value) => Object.assign(settings, value),
    discoverBackend: async () => "backend-b",
    readBackendConfiguration: async () => ({ schemaVersion: 1, path: "config", exists: true,
      revision: "revision", configuration: { OutDirectory: "out", MediaDirectoryList: [] } }),
    listUnfinishedWork: async () => [],
    getDuplicateSelectionProfiles: async () => profiles,
    getOperationPaths: async () => ({ catalogDirectory: "catalog", reportPath: "out/report.json" }),
    listCatalogCollections: (_id, progress) => new Promise((resolve, reject) => {
      window.inventoryRequests.push({ resolve, reject, progress, backend: settings.backendPath });
    }),
    estimateSourceAlbums: async () => [],
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: () => () => {},
    onOperationEvent: () => () => {},
    onOperationError: () => () => {},
    onOperationResult: (handler) => { window.completeFind = handler; return () => {}; },
    startOperation: async (request) => { window.findRequests.push(request); },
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
  const find = () => [...document.querySelectorAll(".duplicate-results-status button")]
    .find((item) => /^(Find duplicates|Update results|Search again)(?: \(|$)/.test(item.textContent.trim()));
  const checks = () => [...document.querySelectorAll('input[name="duplicate-catalog"]')];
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
  const ready = { name: "Ready collection", libraryId: "catalog-A", catalogPath: "shared.sqlite", sourcePath: "source",
    active: true, status: "ready", contentKey: "content-A", albumCount: 12000, trackCount: 100000 };
  const readyB = { ...ready, name: "Second collection", libraryId: "catalog-B", contentKey: "content-B" };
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
  button("Reload collection list").click();
  await until(() => window.inventoryRequests.length === 2, "inventory retry");
  window.inventoryRequests[1].resolve({ supported: false, collections: [] });
  await until(() => alerts().includes("The selected backend does not provide SQLite catalog inventory."), "unsupported backend");
  check(!catalogPath() && find().disabled, "Unsupported backend cannot search a prototype JSON folder");
  button("Reload collection list").click();
  await until(() => window.inventoryRequests.length === 3, "inventory recheck");
  check(find().disabled && !catalogPath(), "Recheck keeps Find disabled without exposing a JSON path");
  window.inventoryRequests[2].reject(Error("Inventory unavailable"));
  await until(() => alerts().includes("Inventory unavailable"), "recheck failure");
  check(find().disabled, "Inventory failure blocks Find");
  button("Reload collection list").click();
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
    find().textContent.trim() === "Find duplicates" && !document.querySelector(".form-actions .primary-button"),
    "Before any search the status panel owns the only search action");
  await idle();
  check(window.findRequests.length === 0 && window.reportRequests.length === 0, "No automatic initial work");

  checks()[0].click();
  checks()[1].click();
  checks()[0].click();
  checks()[0].click();
  await idle();
  check(!find().disabled && window.findRequests.length === 0 && window.reportRequests.length === 0,
    "Repeated checkbox changes must not search or load reports");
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

  button("Reload collection list").click();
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

  button("Reload collection list").click();
  await until(() => window.inventoryRequests.length === 9, "all-ready inventory");
  window.inventoryRequests[8].resolve({ supported: true, collections: [ready, readyB] });
  await until(() => !find().disabled, "all-ready inventory complete");
  filter("Not ready").click();
  await until(() => checks().length === 0 && document.body.textContent.includes("All collections are ready."),
    "empty not-ready filter");
  check(!find().disabled, "An empty filtered view does not clear selected ready inputs");
  button("Reload collection list").click();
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

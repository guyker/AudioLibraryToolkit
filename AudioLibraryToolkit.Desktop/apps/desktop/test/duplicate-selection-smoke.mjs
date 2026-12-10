import assert from "node:assert/strict";
import { mkdtempSync, writeFileSync, unlinkSync, rmdirSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { app, BrowserWindow } from "electron";
import { comparisonReport } from "./fixtures/duplicate-comparison.mjs";
import { defaultDuplicateSelectionProfiles } from "../desktop/duplicate-selection-profiles.mjs";

// Exercise the built renderer's Find-result listener, not just the standalone scorer.
const reviewOnly = comparisonReport();
const eligible = comparisonReport();
const [left, right] = eligible.groups[0].albumDetails;
for (const album of [left, right]) album.entries = album.entries.filter((entry) => entry.name.endsWith(".flac"));
right.tracks.forEach((track, i) => {
  track.current.tags = left.tracks[i].current.tags;
  track.current.audio = { ...left.tracks[i].current.audio, codec: "mp3", "bitrate (reported)": "320000 bit/s" };
});
for (const report of [eligible, reviewOnly]) {
  const albums = ["C:\\generated-fixture\\Concert A", "C:\\generated-fixture\\Concert B"];
  report.groups.push({ albums, pairs: [{ album1: albums[0], album2: albums[1], confidence: "strong", evidence: ["Same title"] }] });
  report.statistics.pairsReported++;
}

function installBridge(reports, profiles) {
  let runs = 0;
  let result;
  const scopes = {};
  window.savedFolderScopes = scopes;
  window.folderRequests = [];
  window.copyPrompts = [];
  window.copyRequests = [];
  window.copyAttempts = 0;
  window.rejectNextCopy = false;
  window.findRuns = 0;
  window.confirm = (message) => {
    if (message.startsWith("Copy ")) window.copyPrompts.push(message);
    if (message.startsWith("Copy ") && window.rejectNextCopy) {
      window.rejectNextCopy = false;
      return false;
    }
    return message.includes("No album is copied, moved or deleted") ||
      message.includes("Source albums are never moved or deleted");
  };
  window.audioLibrary = {
    getSettings: async () => ({ backendPath: "", configPath: "", libraryPath: "", outputDirectory: "out" }),
    getFolderScopes: async () => ({ version: 1, scopes }),
    getSessionState: async () => ({ state: { version: 1, notifications: [], activeOperation: null } }),
    saveSessionNotifications: async () => ({ version: 1, notifications: [], activeOperation: null }),
    onSessionStateError: () => () => {},
    resolveSourcePaths: async (paths) => paths.map((path) => ({ path, resolvedPath: path })),
    saveFolderScope: async (key, folders) => {
      if (folders.length) scopes[key] = folders;
      else delete scopes[key];
      return { version: 1, scopes };
    },
    listSourceFolders: async (source, parent) => {
      window.folderRequests.push({ source, parent });
      return ["Included", "Excluded"];
    },
    getDuplicateSelectionProfiles: () => new Promise((resolve) => {
      window.finishLoadingProfile = () => resolve(profiles);
    }),
    getOperationPaths: async () => ({ catalogDirectory: "catalog", reportPath: "out/report.json" }),
    listCatalogCollections: async () => ({ supported: true, collections: [{
      libraryId: "catalog-A", name: "Music", sourcePath: "source", catalogPath: "catalog.sqlite",
      status: "ready", contentKey: "catalog-A:1", albumCount: 4, trackCount: 4,
    }] }),
    listUnfinishedWork: async () => [],
    estimateSourceAlbums: async () => [],
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: () => () => {}, onOperationEvent: () => () => {}, onOperationError: () => () => {},
    onOperationResult: (handler) => { result = handler; return () => { result = undefined; }; },
    startOperation: async ({ requestId, parameters }) => {
      window.lastFindParameters = parameters;
      if (parameters.duplicateSelectionAction || parameters.duplicateQuarantinePaths) {
        window.copyAttempts++;
        window.copyRequests.push(parameters);
        result({ requestId, status: "succeeded", exitCode: 0 });
        return requestId;
      }
      runs++;
      window.findRuns = runs;
      if (window.deferNextResult) {
        window.completeFind = () => result({ requestId, status: "succeeded", exitCode: 0 });
      } else result({ requestId, status: "succeeded", exitCode: 0 });
      return requestId;
    },
    loadDuplicateReport: async () => {
      const report = reports[runs - 1];
      const header = { id: runs - 1, status: report.status, statistics: report.statistics, groupCount: report.groups.length };
      return window.deferNextReport ? new Promise((resolve) => { window.releaseReport = () => resolve(header); }) : header;
    },
    readDuplicateReportGroups: async (id, offset) => reports[id].groups.slice(offset, offset + 8)
      .map((group) => JSON.stringify(group)),
    cancelDuplicateReport: async () => true,
  };
}

async function exercise() {
  const until = async (probe, description) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(
        `Timed out: ${description}; summary=${summary()?.textContent ?? "none"}; ` +
        `selection=${document.querySelector(".selection-origin")?.textContent ?? "none"}; ` +
        `alert=${document.querySelector('[role="alert"]')?.textContent ?? "none"}; ` +
        `runs=${window.findRuns}; status=${document.querySelector(".run-status")?.textContent ?? "none"}; ` +
        `body=${document.body.innerText.slice(0, 1000)}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  const summary = () => document.querySelector(".duplicate-group-summary");
  const checks = () => [...document.querySelectorAll(".duplicate-album-choice input")].map((item) => item.checked);
  await until(() => window.finishLoadingProfile && document.querySelector(".settings-page"), "profile loading");
  button("Find duplicates").click();
  const find = () => [...document.querySelectorAll(".page-action-bar button")].find((item) => /^(Find duplicates|Update results|Search again)(?: \(|$)/.test(item.textContent.trim()));
  await until(find, "Find screen");
  await until(() => document.querySelector('input[name="duplicates-catalog"]'), "ready catalog");
  document.querySelector('input[name="duplicates-catalog"]').click();
  const waitingForProfile = find().disabled;
  window.finishLoadingProfile();
  await until(() => !find().disabled, "saved profile ready");
  const workbench = document.querySelector(".workbench");
  workbench.scrollTop = 0;
  const initialScroll = workbench.scrollTop;
  find().click();
  await until(() => summary()?.textContent.includes("1 auto-selected for review"), "automatic check after Find");
  await until(() => button("View results"), "results availability notice");
  await new Promise((resolve) => setTimeout(resolve, 50));
  const initialResultsDoNotScroll = Math.abs(workbench.scrollTop - initialScroll) <= 1;
  const availabilityNotice = document.querySelector(".duplicate-results-notice").textContent;
  workbench.scrollTop = 40;
  const manualScrollingWorks = workbench.scrollTop > 0;
  workbench.scrollTop = initialScroll;
  button("View results").click();
  const results = document.getElementById("duplicate-results");
  await until(() => workbench.scrollTop > initialScroll && document.activeElement === results,
    "user-requested results navigation");
  const heading = document.querySelector(".duplicate-report-summary-heading").getBoundingClientRect();
  const viewResultsWorks = heading.top >= document.querySelector(".run-status").getBoundingClientRect().bottom &&
    heading.top < workbench.getBoundingClientRect().bottom;
  const findOutsideResults = !!find().closest(".page-action-bar") && !workbench.contains(find());
  const matchHelp = document.querySelector('button[aria-label="About direct matches and confidence"]');
  matchHelp.focus();
  const tip = document.getElementById(matchHelp.getAttribute("aria-describedby"));
  await until(() => getComputedStyle(tip).display !== "none", "focused match tooltip");
  const tooltipVisible = tip.textContent.includes("counts pairs") && !summary().parentElement.open;
  matchHelp.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", bubbles: true }));
  await until(() => getComputedStyle(tip).display === "none", "Escape dismisses the tooltip");
  const keptFocus = document.activeElement === matchHelp;
  summary().click();
  await until(() => checks().length === 2, "album checkboxes");
  const initial = checks();
  const label = document.querySelector(".duplicate-album-choice").textContent;
  const allAlbumsCanBeSelected = [...document.querySelectorAll(".duplicate-album-choice input")]
    .every((input) => !input.disabled);
  document.querySelector(".duplicate-album-choice input:checked").click();
  await until(() => summary().textContent.includes("0 auto-selected"), "manual override");
  const afterUncheck = checks();
  workbench.scrollTop = 0;
  find().click();
  await until(() => window.findRuns === 2 && summary()?.textContent.includes("Needs review") &&
    !document.querySelector(".duplicate-preparation"), "review-only report");
  await new Promise((resolve) => setTimeout(resolve, 50));
  const replacementResultsDoNotScroll = workbench.scrollTop <= 1;
  if (!summary().parentElement.open) summary().click();
  await until(() => checks().length === 2, "review-only album checkboxes");
  const review = checks();
  const evidenceDeferred = !document.querySelector(".pair-difference-review");
  document.querySelector(".duplicate-evidence > summary").click();
  await until(() => document.querySelector(".pair-difference-review")?.textContent.includes("Differences found"),
    "pair difference evidence");
  const differenceText = document.querySelector(".pair-difference-review").textContent;
  const dateRow = [...document.querySelectorAll(".pair-facts tr")].find((row) => row.cells[0].textContent === "Current tags: format.date");
  const dates = [...dateRow.cells].slice(1).map((cell) => cell.textContent);

  document.querySelector(".duplicate-album-choice input").click();
  document.querySelectorAll(".duplicate-group-summary")[1].click();
  await until(() => checks().length === 4, "legacy group expanded alongside detailed group");
  document.querySelectorAll(".duplicate-album-choice input")[2].click();
  await until(() => button("Copy 2 selected for review across groups"), "global selection count");
  const groupCopy = button("Copy 1 selected for review in this group");
  window.rejectNextCopy = true;
  groupCopy.click();
  const declinedCopyWasNotStarted = window.copyAttempts === 0;
  groupCopy.click();
  await until(() => document.querySelector(".run-status")?.textContent.includes("Copied 1 album(s) for review"),
    "copy-for-review completion status");
  const copyCompletionSafe = document.querySelector(".run-status").textContent.includes("source albums and catalog data are unchanged") &&
    document.querySelector(".duplicate-group-summary").textContent.includes("1 copied for review");
  const filter = document.querySelector(".duplicate-review-filter select");
  filter.value = "auto-decided";
  filter.dispatchEvent(new Event("change", { bubbles: true }));
  await until(() => !document.querySelector(".duplicate-group:not([hidden])"), "groups hidden by filter");
  const scopeVisible = document.querySelector(".duplicate-copy-footer").textContent.includes("hidden by the filter");
  button("Copy 1 selected for review across groups").click();
  window.deferNextReport = true;
  find().click();
  await until(() => window.releaseReport && document.querySelector(".duplicate-preparation"), "report loading state");
  const loadingProtected = find().disabled && [...document.querySelectorAll(".duplicate-album-choice input")]
    .every((input) => input.disabled);
  const previousReport = summary()?.textContent;
  button("Stop loading").click();
  await until(() => !document.querySelector(".duplicate-preparation"), "cancel report preparation");
  window.releaseReport();
  await new Promise((resolve) => setTimeout(resolve, 50));
  const staleReportIgnored = summary()?.textContent === previousReport &&
    !document.querySelector(".duplicate-preparation") && !document.querySelector(".alert");
  window.deferNextReport = false;
  window.deferNextResult = true;
  find().click();
  await until(() => window.completeFind, "pending Find");
  button("Repair metadata").click();
  await until(() => document.querySelector(".page-head h1")?.textContent === "Repair metadata", "navigate during Find");
  window.completeFind();
  await new Promise((resolve) => setTimeout(resolve, 50));
  button("Find duplicates").click();
  await until(() => summary(), "completed Find survives page navigation");
  const resultSurvivesNavigation = !!summary();
  const runsBeforeNavigation = window.findRuns;
  button("Repair metadata").click();
  await until(() => !find(), "leave Find page");
  workbench.scrollTop = 0;
  button("Find duplicates").click();
  await until(() => summary() && find() &&
    !document.querySelector(".duplicate-preparation"), "results retained after navigation");
  if (button("Open last completed session") || button("Start a fresh session"))
    throw Error("Saved-session controls must not remain");
  const noSavedFileLoading = ![...document.querySelectorAll("button")].some((item) =>
    /Open (saved results|a different saved results file|existing report)/.test(item.textContent)) &&
    !("openDuplicateReportPath" in window.audioLibrary);
  const nextReport = [...document.querySelectorAll(".duplicate-search .path-field input")].at(-1);
  Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(nextReport, "out/next-results.json");
  nextReport.dispatchEvent(new Event("input", { bubbles: true }));
  await new Promise((resolve) => setTimeout(resolve, 50));
  const navigationDoesNotScroll = workbench.scrollTop <= 1;
  const retainedWithoutSearch = !!summary() && window.findRuns === runsBeforeNavigation;
  return { waitingForProfile, findOutsideResults, tooltipVisible, keptFocus, initial, label, allAlbumsCanBeSelected,
    afterUncheck, review, evidenceDeferred, differenceText, dates, scopeVisible, loadingProtected, staleReportIgnored,
    resultSurvivesNavigation, retainedWithoutSearch, noSavedFileLoading,
    initialResultsDoNotScroll, availabilityNotice, manualScrollingWorks, viewResultsWorks,
    replacementResultsDoNotScroll, navigationDoesNotScroll,
    prompts: window.copyPrompts, attempts: window.copyAttempts, requests: window.copyRequests,
    declinedCopyWasNotStarted, copyCompletionSafe };

}

async function exerciseScopedGroups() {
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  const until = async (probe, description) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000) throw Error(`Scoped selection timed out: ${description}; ${document.body.innerText}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  await until(() => window.finishLoadingProfile && document.querySelector(".settings-page"), "initial load");
  window.finishLoadingProfile();
  button("Find duplicates").click();
  await until(() => document.querySelector('input[name="duplicates-catalog"]'), "collection list");
  const collection = document.querySelector('input[name="duplicates-catalog"]');
  const picker = () => document.querySelector(".folder-scope-trigger");
  if (!picker()?.disabled) throw Error("Folder selection must be visible but disabled until its collection is checked");
  collection.click();
  await until(() => !picker().disabled, "folder picker enabled");
  picker().click();
  await until(() => document.querySelectorAll(".folder-scope-tree input").length === 2, "root folders");
  const folder = [...document.querySelectorAll(".folder-scope-row label")]
    .find((label) => label.textContent.trim() === "Excluded").querySelector("input");
  folder.click();
  await until(() => picker().textContent.includes("1 excluded") &&
    Object.values(window.savedFolderScopes).some((folders) => folders.includes("Excluded")), "folder scope saved");
  if (window.findRuns !== 0) throw Error("Changing folder selection must not start a search");
  collection.click();
  await until(() => picker().disabled, "folder picker disabled when unchecked");
  collection.click();
  await until(() => !picker().disabled && picker().textContent.includes("1 excluded"), "scope retained");
  document.querySelector('[aria-label="Close folder selection"]').click();
  const find = () => [...document.querySelectorAll(".page-action-bar button")]
    .find((item) => /^(Find duplicates|Update results|Search again)(?: \(|$)/.test(item.textContent.trim()));
  await until(() => find() && !find().disabled, "search enabled");
  find().click();
  await until(() => document.querySelectorAll(".duplicate-group-summary").length === 4 &&
    !document.querySelector(".duplicate-preparation"), "four result groups");
  const submittedScope = window.lastFindParameters.catalogExcludedFolders;
  const folderRequest = window.folderRequests[0];
  if (folderRequest.source.libraryId !== "catalog-A" || folderRequest.parent !== "")
    throw Error("Folder browsing must use the selected saved collection ID");
  for (const summary of document.querySelectorAll(".duplicate-group-summary")) summary.click();
  await until(() => document.querySelectorAll(".duplicate-album-choice input").length === 8, "eight albums");
  const firstChoices = [...document.querySelectorAll(".duplicate-group")].map((group) =>
    group.querySelector(".duplicate-album-choice input"));
  await until(() => firstChoices.every((input) => !input.disabled), "manual selection with exclusions");
  for (const input of firstChoices) input.click();
  await until(() => firstChoices.every((input) => input.checked), "one selection in each group");
  const scopedCopy = button("Copy 4 selected for review across groups");
  const copiesBlocked = scopedCopy?.disabled && [...document.querySelectorAll(".copy-button")]
    .every((item) => item.disabled);
  const warning = document.querySelector(".duplicate-review")?.textContent.includes(
    "Include all folders and search again");
  firstChoices[0].click();
  await until(() => !firstChoices[0].checked, "unchecking a scoped selection");
  document.querySelector(".folder-scope-trigger").click();
  await until(() => document.querySelector(".folder-scope-reset"), "folder picker");
  document.querySelector(".folder-scope-reset").click();
  await until(() => document.querySelector(".folder-scope-trigger").textContent.includes("All folders") &&
    find() && !find().disabled, "scope reset");
  const staleReview = document.querySelector(".duplicate-review-summary");
  if (!staleReview.parentElement.open) staleReview.click();
  await until(() => button("Copy 3 selected for review across groups"), "stale review copy action");
  const oldCopy = button("Copy 3 selected for review across groups");
  const staleCopiesBlocked = oldCopy?.disabled === true;
  find().click();
  await until(() => window.findRuns === 2 && document.querySelectorAll(".duplicate-group-summary").length === 4 &&
    !document.querySelector(".duplicate-preparation") &&
    document.querySelector(".duplicate-output-chip")?.textContent.trim() === "Up to date", "fresh full search");
  for (const summary of document.querySelectorAll(".duplicate-group-summary")) {
    if (!summary.parentElement.open) summary.click();
  }
  await until(() => document.querySelectorAll(".duplicate-album-choice input").length === 8, "new album choices");
  const freshChoice = document.querySelector(".duplicate-album-choice input");
  freshChoice.click();
  await until(() => button("Copy 1 selected for review across groups")?.disabled === false, "copy restored");
  return { submittedScope, copiesBlocked, warning, staleCopiesBlocked };
}

let phase = "Electron startup";
const timeout = setTimeout(() => { console.error(`Duplicate selection smoke test timed out: ${phase}`); app.exit(1); }, 20000);
app.whenReady().then(async () => {
  const profiles = { ...defaultDuplicateSelectionProfiles(), activeProfileId: "space-saver" };
  const dir = mkdtempSync(join(tmpdir(), "duplicate-selection-smoke-"));
  const preload = join(dir, "fixture.cjs");
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([[eligible, reviewOnly, eligible, eligible], profiles])}
  });`);
  process.on("exit", () => { unlinkSync(preload); rmdirSync(dir); });
  const window = new BrowserWindow({ show: false, webPreferences: { preload, partition: "duplicate-smoke", backgroundThrottling: false } });
  window.webContents.on("console-message", ({ level, message }) => {
    if (level === "error") console.error(message);
  });
  phase = "renderer load";
  await window.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  // Hidden Electron windows update activeElement but do not dispatch keyboard focus events without emulation.
  window.webContents.debugger.attach();
  await window.webContents.debugger.sendCommand("Emulation.setFocusEmulationEnabled", { enabled: true });
  phase = "Find interaction";
  const ui = await window.webContents.executeJavaScript(`(${exercise})()`);
  assert.equal(ui.waitingForProfile, true);
  assert.equal(ui.findOutsideResults, true);
  assert.equal(ui.tooltipVisible, true);
  assert.equal(ui.keptFocus, true);
  assert.deepEqual(ui.initial, [true, false]); // The saved portable profile keeps the MP3.
  assert.match(ui.label, /Auto-selected for review/);
  assert.equal(ui.allAlbumsCanBeSelected, false);
  assert.deepEqual(ui.afterUncheck, [false, false]);
  assert.deepEqual(ui.review, [false, false]);
  assert.equal(ui.evidenceDeferred, true);
  assert.deepEqual(ui.dates, ["DATE: 1959", "DATE: 2009"]);
  assert.match(ui.differenceText, /Audio & file: sample rate/);
  assert.match(ui.differenceText, /Booklet\.pdf/);
  assert.equal(ui.scopeVisible, true);
  assert.equal(ui.prompts.length, 3);
  assert.match(ui.prompts[0], /Copy 1 selected album folder\(s\) from Group 1 only for review/);
  assert.match(ui.prompts[1], /Copy 1 selected album folder\(s\) from Group 1 only for review/);
  assert.match(ui.prompts[2], /Copy 1 selected album folder\(s\) for review/);
  assert.ok(ui.prompts.every((prompt) => prompt.includes("Source albums are never moved or deleted")));
  assert.equal(ui.declinedCopyWasNotStarted, true);
  assert.equal(ui.copyCompletionSafe, true);
  assert.equal(ui.attempts, 2);
  assert.ok(ui.requests.every(({ duplicateSelectionAction }) => duplicateSelectionAction === undefined));
  assert.deepEqual(ui.requests.map(({ duplicateQuarantinePaths }) => duplicateQuarantinePaths.length), [1, 1]);
  assert.deepEqual(ui.requests.map(({ libraryIds }) => libraryIds), [["catalog-A"], ["catalog-A"]]);
  assert.equal(ui.loadingProtected, true);
  assert.equal(ui.staleReportIgnored, true);
  assert.equal(ui.resultSurvivesNavigation, true);
  assert.equal(ui.retainedWithoutSearch, true);
  assert.equal(ui.noSavedFileLoading, true);
  assert.equal(ui.initialResultsDoNotScroll, true);
  assert.match(ui.availabilityNotice, /Results available below · 2 duplicate groups/);
  assert.equal(ui.manualScrollingWorks, true);
  assert.equal(ui.viewResultsWorks, true);
  assert.equal(ui.replacementResultsDoNotScroll, true);
  assert.equal(ui.navigationDoesNotScroll, true);
  phase = "path field layout";
  for (const width of [1920, 1440, 1280, 980, 400]) {
    await window.webContents.debugger.sendCommand("Emulation.setDeviceMetricsOverride",
      { width, height: 900, deviceScaleFactor: 1, mobile: false });
    const layout = await window.webContents.executeJavaScript(`(() => {
      const panel = document.querySelector(".page-head").getBoundingClientRect();
      const fields = [...document.querySelectorAll(".duplicate-search .path-control")];
      const [field] = fields;
      const input = field.querySelector("input").getBoundingClientRect();
      const choose = field.querySelector("button").getBoundingClientRect();
      const gap = parseFloat(getComputedStyle(field).columnGap);
      return { count: fields.length, inputMin: input.width, unusedInputSpace: choose.left - input.right - gap,
        firstStart: input.left - panel.left, lastEnd: panel.right - choose.right };
    })()`);
    assert.equal(layout.count, 1, `only the report path is editable at ${width}px`);
    assert.ok(Math.abs(layout.firstStart) <= 1 && Math.abs(layout.lastEnd) <= 1, `fill the panel at ${width}px`);
    assert.ok(Math.abs(layout.unusedInputSpace) <= 1, `inputs stretch to their buttons at ${width}px`);
    if (width > 1280) assert.ok(layout.inputMin >= 416, `the report path has enough reading space at ${width}px`);
  }
  phase = "scoped four-group selection";
  const scopedReport = {
    ...reviewOnly,
    groups: Array.from({ length: 4 }, (_, index) => {
      const albums = [`C:\\generated-fixture\\Album ${index + 1} A`, `C:\\generated-fixture\\Album ${index + 1} B`];
      return { albums, pairs: [{ album1: albums[0], album2: albums[1], confidence: "strong", evidence: ["Same title"] }] };
    }),
    statistics: { ...reviewOnly.statistics, pairsReported: 4 },
  };
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([[scopedReport, scopedReport], profiles])}
  });`);
  const scopedWindow = new BrowserWindow({ show: false, webPreferences: {
    preload, partition: "scoped-duplicate-smoke", backgroundThrottling: false,
  } });
  await scopedWindow.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const scopedUi = await scopedWindow.webContents.executeJavaScript(`(${exerciseScopedGroups})()`);
  assert.deepEqual(scopedUi.submittedScope, { "catalog-A": ["Excluded"] });
  assert.ok(scopedUi.copiesBlocked && scopedUi.warning && scopedUi.staleCopiesBlocked, JSON.stringify(scopedUi));
  console.log("Duplicate review: selection, scoped four-group choices, copy safety, keyboard help and responsive paths passed.");
  clearTimeout(timeout);
  app.exit(0);
}).catch((error) => {
  console.error(error);
  app.exit(1);
});

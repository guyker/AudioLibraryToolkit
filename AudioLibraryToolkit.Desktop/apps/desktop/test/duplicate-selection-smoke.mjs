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
  window.movePrompts = [];
  window.moveAttempts = 0;
  window.findRuns = 0;
  window.confirm = (message) => {
    if (message.startsWith("Move ")) window.movePrompts.push(message);
    return message.includes("No album is copied, moved or deleted");
  };
  window.audioLibrary = {
    getSettings: async () => ({ backendPath: "", configPath: "", libraryPath: "", outputDirectory: "out" }),
    getDuplicateSelectionProfiles: () => new Promise((resolve) => {
      window.finishLoadingProfile = () => resolve(profiles);
    }),
    getOperationPaths: async () => ({ catalogDirectory: "catalog", reportPath: "out/report.json" }),
    listCatalogCollections: async () => ({ supported: false, collections: [] }),
    estimateSourceAlbums: async () => [],
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: () => () => {}, onOperationEvent: () => () => {}, onOperationError: () => () => {},
    onOperationResult: (handler) => { result = handler; return () => { result = undefined; }; },
    startOperation: async ({ requestId, parameters }) => {
      if (parameters.duplicateSelectionAction || parameters.duplicateQuarantinePaths) {
        window.moveAttempts++;
        throw Error("Unexpected move");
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
      if (performance.now() - start > 5000) throw Error(`Timed out: ${description}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  const summary = () => document.querySelector(".duplicate-group-summary");
  const checks = () => [...document.querySelectorAll(".duplicate-album-choice input")].map((item) => item.checked);
  await until(() => window.finishLoadingProfile && document.querySelector(".settings-page"), "profile loading");
  button("Find duplicates").click();
  const find = () => [...document.querySelectorAll(".duplicate-results-status button")].find((item) => /^(Find duplicates|Update results|Search again)(?: \(|$)/.test(item.textContent.trim()));
  await until(find, "Find screen");
  const waitingForProfile = find().disabled;
  window.finishLoadingProfile();
  await until(() => !find().disabled, "saved profile ready");
  const workbench = document.querySelector(".workbench");
  workbench.scrollTop = 0;
  const initialScroll = workbench.scrollTop;
  find().click();
  await until(() => summary()?.textContent.includes("1 auto-selected to move"), "automatic check after Find");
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
  const reviewRegion = document.querySelector(".duplicate-review");
  const findBeforeResults = !reviewRegion.contains(find()) && !!(find().compareDocumentPosition(reviewRegion) & Node.DOCUMENT_POSITION_FOLLOWING);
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
  const lastCopyProtected = document.querySelector(".duplicate-album-choice input:not(:checked)").disabled;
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
  await until(() => button("Move 2 selected across groups"), "global selection count");
  button("Move 1 selected in this group").click();
  const filter = document.querySelector(".duplicate-review-filter select");
  filter.value = "auto-decided";
  filter.dispatchEvent(new Event("change", { bubbles: true }));
  await until(() => !document.querySelector(".duplicate-group:not([hidden])"), "groups hidden by filter");
  const scopeVisible = document.querySelector(".duplicate-move-footer").textContent.includes("hidden by the filter");
  button("Move 2 selected across groups").click();
  window.deferNextReport = true;
  find().click();
  await until(() => window.releaseReport && document.querySelector(".duplicate-preparation"), "report loading state");
  const loadingProtected = find().disabled && [...document.querySelectorAll(".duplicate-album-choice input")]
    .every((input) => input.disabled);
  const catalog = document.querySelector(".duplicate-search input");
  Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(catalog, "another-catalog");
  catalog.dispatchEvent(new Event("input", { bubbles: true }));
  await until(() => !document.querySelector(".duplicate-review") && !document.querySelector(".duplicate-preparation"),
    "changing the catalog cancels preparation");
  window.releaseReport();
  await new Promise((resolve) => setTimeout(resolve, 50));
  const staleReportIgnored = !summary() && !document.querySelector(".duplicate-preparation") && !document.querySelector(".alert");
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
  return { waitingForProfile, findBeforeResults, tooltipVisible, keptFocus, initial, label, lastCopyProtected,
    afterUncheck, review, evidenceDeferred, differenceText, dates, scopeVisible, loadingProtected, staleReportIgnored,
    resultSurvivesNavigation, retainedWithoutSearch, noSavedFileLoading,
    initialResultsDoNotScroll, availabilityNotice, manualScrollingWorks, viewResultsWorks,
    replacementResultsDoNotScroll, navigationDoesNotScroll,
    prompts: window.movePrompts, attempts: window.moveAttempts };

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
  assert.equal(ui.findBeforeResults, true);
  assert.equal(ui.tooltipVisible, true);
  assert.equal(ui.keptFocus, true);
  assert.deepEqual(ui.initial, [true, false]); // The saved portable profile keeps the MP3.
  assert.match(ui.label, /Auto-selected to move/);
  assert.equal(ui.lastCopyProtected, true);
  assert.deepEqual(ui.afterUncheck, [false, false]);
  assert.deepEqual(ui.review, [false, false]);
  assert.equal(ui.evidenceDeferred, true);
  assert.deepEqual(ui.dates, ["DATE: 1959", "DATE: 2009"]);
  assert.match(ui.differenceText, /Audio & file: sample rate/);
  assert.match(ui.differenceText, /Booklet\.pdf/);
  assert.equal(ui.scopeVisible, true);
  assert.equal(ui.prompts.length, 2);
  assert.match(ui.prompts[0], /Move 1 selected album folder\(s\) from Group 1 only/);
  assert.match(ui.prompts[1], /Move 2 selected album folder\(s\) out of your library/);
  assert.equal(ui.attempts, 0);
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
      const [a, b] = fields.map(field => field.querySelector("input").getBoundingClientRect());
      const [browse, choose] = fields.map(field => field.querySelector("button").getBoundingClientRect());
      const gap = parseFloat(getComputedStyle(fields[0]).columnGap);
      return { stacked: b.top > a.bottom, inputMin: Math.min(a.width, b.width),
        unusedInputSpace: Math.max(browse.left - a.right, choose.left - b.right) - gap,
        firstStart: a.left - panel.left, lastEnd: panel.right - choose.right,
        firstEnd: panel.right - browse.right, secondStart: b.left - panel.left };
    })()`);
    const stacked = width <= 1280;
    assert.equal(layout.stacked, stacked, `path layout at ${width}px`);
    assert.ok(Math.abs(layout.firstStart) <= 1 && Math.abs(layout.lastEnd) <= 1, `fill the panel at ${width}px`);
    assert.ok(Math.abs(layout.unusedInputSpace) <= 1, `inputs stretch to their buttons at ${width}px`);
    if (stacked) assert.ok(Math.abs(layout.firstEnd) <= 1 && Math.abs(layout.secondStart) <= 1, `full-width rows at ${width}px`);
    else assert.ok(layout.inputMin >= 416, `both path inputs have enough reading space at ${width}px`);
  }
  console.log("Duplicate review: selection, keyboard help, side-by-side differences, move scopes and responsive paths passed.");
  clearTimeout(timeout);
  app.exit(0);
}).catch((error) => {
  console.error(error);
  app.exit(1);
});

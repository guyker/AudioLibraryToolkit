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
  window.sessionRequests = [];
  window.findRuns = 0;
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
    listCatalogCollections: () => new Promise((resolve, reject) => {
      window.inventoryRequests.push({ resolve, reject, backend: settings.backendPath });
    }),
    getLastDuplicateSession: (identity) => new Promise((resolve, reject) => {
      window.sessionRequests.push({ resolve, reject, identity });
    }),
    estimateSourceAlbums: async () => [],
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: () => () => {},
    onOperationEvent: () => () => {},
    onOperationError: () => () => {},
    onOperationResult: () => () => {},
    startOperation: async () => { window.findRuns++; throw Error("Unexpected search"); },
    loadDuplicateReport: async () => ({ id: 1, status: report.status, statistics: report.statistics,
      groupCount: report.groups.length }),
    readDuplicateReportGroups: async (_id, offset) => report.groups.slice(offset, offset + 8).map(JSON.stringify),
  };
}

async function exercise() {
  const check = (value, message) => { if (!value) throw Error(message); };
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  const until = async (probe, message) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 7000) throw Error(`Timed out: ${message}\n${
        JSON.stringify({ inventories: window.inventoryRequests.length, sessions: window.sessionRequests.length,
          runs: window.findRuns, page: document.querySelector(".page-head")?.textContent,
          state: document.querySelector(".duplicate-session")?.textContent, disabled: find()?.disabled })}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
    return probe();
  };
  const settle = () => new Promise((resolve) => setTimeout(resolve, 80));
  const find = () => button("Find duplicate albums") || button("Start a fresh session");
  const catalogPath = () => document.querySelector('input[placeholder="Path to generated catalog JSON"]');
  const checks = () => [...document.querySelectorAll('input[name="duplicate-catalog"]')];
  const alerts = () => [...document.querySelectorAll('[role="alert"]')].map((item) => item.textContent).join("\n");
  const report = () => document.querySelector(".duplicate-review");
  const resultPath = () => document.querySelector(".duplicate-result-path")?.textContent;
  const ready = { name: "Ready collection", catalogPath: "catalog-ready", sourcePath: "source",
    active: true, status: "ready", contentKey: "content", albumCount: 12000, trackCount: 100000 };
  const unavailable = { ...ready, name: "Incomplete collection", catalogPath: "catalog-incomplete",
    status: "incomplete", reason: "Missing manifest" };
  const readyInventory = { supported: true, collections: [ready, unavailable] };

  await until(() => document.querySelector(".page-head h1")?.textContent === "Convert audio", "settings load");
  await settle();
  button("Find duplicates").click();
  await until(() => window.inventoryRequests.length === 1 && find(), "initial inventory request");
  check(document.querySelector(".duplicate-session").textContent.includes("Checking catalog readiness"),
    "Initial loading must be visible outside the picker");
  check(document.querySelector(".run-chip").textContent.trim() === "Checking", "Initial state must not say Ready");
  check(!catalogPath() && find().disabled && button("Open existing report").disabled,
    "Do not expose fallback paths or Find while capability is unknown");
  check(window.sessionRequests.length === 0 && window.findRuns === 0, "No speculative fallback lookup/search");

  window.inventoryRequests[0].reject(Error("Initial catalog check failed"));
  await until(() => alerts().includes("Initial catalog check failed"), "initial inventory error");
  check(!catalogPath() && find().disabled &&
    document.querySelector(".run-chip").textContent.trim() === "Needs attention",
    "Initial failure must remain visible without implying unsupported inventory or Ready");
  window.inventoryRequests.length = 0;
  button("Recheck catalog status").click();
  await until(() => window.inventoryRequests.length === 1, "initial inventory retry");
  window.inventoryRequests[0].resolve({ supported: false, collections: [] });
  await until(() => window.sessionRequests.length === 1 && catalogPath(), "legacy session lookup");
  check(catalogPath().disabled && find().disabled &&
    document.querySelector(".duplicate-session").textContent.includes("Checking for a completed session"),
    "Saved lookup must visibly block legacy input and Find");
  window.sessionRequests[0].reject(Error("Session storage unavailable"));
  await until(() => alerts().includes("Session storage unavailable") && !find().disabled, "lookup failure");
  check(!catalogPath().disabled, "A lookup error must leave the fresh-run path available");

  button("Recheck catalog status").click();
  await until(() => window.inventoryRequests.length === 2, "legacy recheck");
  check(find().disabled && catalogPath().disabled, "Rechecks must block legacy input and Find");
  window.inventoryRequests[1].reject(Error("Inventory unavailable"));
  await until(() => alerts().includes("Inventory unavailable"), "inventory failure outside picker");
  check(find().disabled, "Inventory failure must not imply readiness");

  button("Recheck catalog status").click();
  await until(() => window.inventoryRequests.length === 3, "inventory recovery");
  window.inventoryRequests[2].resolve(readyInventory);
  await until(() => checks().length === 2 && window.sessionRequests.length === 2, "supported inventory");
  check(!catalogPath() && find().disabled && checks()[0].checked && checks().every((item) => item.matches(":disabled")),
    "Only ready active defaults may be checked; lookup still blocks interaction");
  window.sessionRequests[1].resolve({ reportPath: "out/saved.json", completedAt: "2026-12-05T12:00:00Z" });
  await until(() => report() && !document.querySelector(".duplicate-preparation"), "saved report restored");
  check(checks()[1].disabled && !checks()[1].checked, "Incomplete catalogs cannot be selected");
  check(window.findRuns === 0, "Restoring a session must not run Find");
  document.querySelector(".duplicate-group-summary").click();
  const albumChoice = await until(() => document.querySelector(".duplicate-album-choice input:not(:disabled)"),
    "manual report selection");
  if (!albumChoice.checked) albumChoice.click();
  await until(() => [...document.querySelectorAll(".duplicate-album-choice input")].some((item) => item.checked),
    "album selected for review");
  const savedPath = resultPath();
  checks()[0].click();
  await until(() => !checks()[0].checked, "private selection edit");
  button("Repair metadata").click();
  await until(() => !find(), "leave duplicate page");
  button("Find duplicates").click();
  await until(() => window.inventoryRequests.length === 4 && report(), "navigation recheck");
  check(resultPath() === savedPath && find().disabled, "Previous report stays visible while rechecking");
  check([...document.querySelectorAll(".duplicate-album-choice input")].every((item) => item.disabled),
    "Previous report selection/move actions must be disabled while inventory is pending");
  window.inventoryRequests[3].resolve(readyInventory);
  await until(() => !document.querySelector(".duplicate-session").textContent.includes("Checking catalog readiness"),
    "navigation inventory completed");
  check(!checks()[0].checked && find().disabled, "Navigation must not reset private catalog choices");

  checks()[0].click();
  await until(() => window.sessionRequests.length === 3, "reselected catalog lookup");
  window.sessionRequests[2].resolve({ reportPath: "out/saved.json", completedAt: "2026-12-05T12:00:00Z" });
  await until(() => !find().disabled, "same completed session reused");
  button("Recheck catalog status").click();
  await until(() => window.inventoryRequests.length === 5, "old-connection request");
  document.querySelector(".settings-link").click();
  await until(() => button("Backend connection"), "settings");
  button("Backend connection").click();
  const discover = await until(() => [...document.querySelectorAll("button")].find((item) =>
    item.textContent.includes("Discover")), "discovery control");
  discover.click();
  await until(() => document.querySelector('input[placeholder="Path to AudioLibraryToolkit executable"]')?.value === "backend-b" ||
    document.querySelector(".configuration-page")?.textContent.includes("backend-b") ||
    [...document.querySelectorAll("input")].some((item) => item.value === "backend-b"), "new connection saved");
  await settle();
  button("Find duplicates").click();
  await until(() => window.inventoryRequests.length === 6, "new connection must not skip refresh");
  check(window.inventoryRequests[5].backend === "backend-b" && !catalogPath() && find().disabled,
    "New connection begins in unknown/blocked state");
  window.inventoryRequests[5].resolve({ supported: true, collections: [
    { ...ready, name: "New backend collection", catalogPath: "new-catalog", contentKey: "new-content" },
  ] });
  await until(() => checks()[0]?.value === "new-catalog" && window.sessionRequests.length === 4, "new inventory accepted");
  window.inventoryRequests[4].resolve({ supported: false, collections: [] });
  await settle();
  check(checks()[0]?.value === "new-catalog" && !catalogPath() && find().disabled,
    "Late old inventory must not overwrite support, selection or loading");

  button("Repair metadata").click();
  await until(() => !find(), "leave page during lookup");
  button("Find duplicates").click();
  await until(() => window.inventoryRequests.length === 7, "lookup invalidated by recheck");
  const supersededLookups = window.sessionRequests.length;
  window.sessionRequests[3].resolve({ reportPath: "out/stale.json", completedAt: "old" });
  window.inventoryRequests[6].resolve({ supported: true, collections: [
    { ...ready, name: "New backend collection", catalogPath: "new-catalog", contentKey: "new-content" },
  ] });
  await until(() => window.sessionRequests.length > supersededLookups, "replacement session lookup");
  window.sessionRequests.at(-1).reject(Error("New session lookup failed"));
  await until(() => alerts().includes("New session lookup failed") && !find().disabled, "new lookup error");
  check(!resultPath()?.includes("stale.json") && !button("Open last completed session"),
    "Late saved-session results must not restore stale pointers or reports");
  check(window.findRuns === 0, "No search ran before inventory/session decisions");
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

// Measures the Find duplicates review with large generated reports through the real main-process reader,
// IPC and contextBridge copy, auto-selection, React rendering and common interactions.
// Usage: node test/run-duplicate-scale.mjs [--groups=25,100,300,500] [--check]
// --check gates load-time blocking, interaction latency and real scroll frame gaps as well as total load time.
import { mkdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { app, BrowserWindow, ipcMain } from "electron";
import { createDuplicateReportReader } from "../desktop/duplicate-report-reader.mjs";
import { createAlbumFolderGate } from "../desktop/album-folders.mjs";
import { defaultDuplicateSelectionProfiles } from "../desktop/duplicate-selection-profiles.mjs";
import { autoSelectDuplicateAlbums } from "../renderer/src/duplicateAutoSelect.mjs";
import { largeDuplicateReport, serializeLikeToolkit } from "./fixtures/large-duplicate-report.mjs";

const argument = (name) => process.argv.find((item) => item.startsWith(`--${name}`));
const sizes = (argument("groups")?.split("=")[1] ?? "25,100,300,500").split(",").map(Number);
const check = !!argument("check");
const budgets = { findMs: 3000, interactionMs: 100, blockingMs: 100, scrollP95Ms: 40, frameGapMs: 100 };
const dir = process.env.DUPLICATE_BENCHMARK_DIRECTORY;
if (!dir) throw new Error("Run this benchmark with node test/run-duplicate-scale.mjs.");
mkdirSync(join(dir, "electron"));
app.setPath("userData", join(dir, "electron"));
let phase = "startup";
const timeout = setTimeout(() => {
  console.error(`Duplicate scale benchmark timed out: ${phase}`);
  app.exit(1);
}, 120000);

function installBridge(profiles) {
  let result;
  let logHandler;
  let logRevision = 0;
  window.confirm = () => true;
  window.benchmark = {
    readMs: 0,
    log: () => logHandler?.({ revision: ++logRevision, reset: false, text: "progress line\n" }),
  };
  window.audioLibrary = {
    getSettings: async () => ({ backendPath: "", configPath: "", libraryPath: "", outputDirectory: "out" }),
    getFolderScopes: async () => ({ version: 1, scopes: {} }),
    getSessionState: async () => ({ state: { version: 1, notifications: [], activeOperation: null } }),
    saveSessionNotifications: async () => ({ version: 1, notifications: [], activeOperation: null }),
    onSessionStateError: () => () => {},
    resolveSourcePaths: async (paths) => paths.map((path) => ({ path, resolvedPath: path })),
    saveFolderScope: async () => ({ version: 1, scopes: {} }),
    getDuplicateSelectionProfiles: async () => profiles,
    getOperationPaths: async () => ({ catalogDirectory: "catalog", reportPath: "out/report.json" }),
    estimateSourceAlbums: async () => [],
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: (handler) => { logHandler = handler; return () => { logHandler = undefined; }; },
    onOperationEvent: () => () => {}, onOperationError: () => () => {},
    onOperationResult: (handler) => { result = handler; return () => { result = undefined; }; },
    openAlbumFolder: async () => {},
    startOperation: async ({ requestId }) => {
      result({ requestId, status: "succeeded", exitCode: 0 });
      return requestId;
    },
    loadDuplicateReport: async () => {
      const start = performance.now();
      try { return await window.benchmarkIpc.readReport(); }
      finally { window.benchmark.readMs += performance.now() - start; }
    },
    readDuplicateReportGroups: async (id, offset) => {
      const start = performance.now();
      try { return await window.benchmarkIpc.readGroups(id, offset); }
      finally { window.benchmark.readMs += performance.now() - start; }
    },
  };
}

async function exercise(groupCount) {
  const tick = () => new Promise((resolve) => setTimeout(resolve, 0));
  const paint = () => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
  const until = async (probe, description, limit = 120000) => {
    const start = performance.now();
    for (;;) {
      const value = probe();
      if (value) return value;
      if (performance.now() - start > limit) throw Error(`Timed out: ${description}`);
      await tick();
    }
  };
  const longTasks = [];
  const observer = new PerformanceObserver((list) => longTasks.push(...list.getEntries()));
  observer.observe({ type: "longtask" });
  const blocking = (start) => {
    longTasks.push(...observer.takeRecords());
    return longTasks.filter((task) => task.startTime >= start - 1)
      .reduce((worst, task) => Math.max(worst, task.duration), 0);
  };
  // Wait for paint as well as the state change, and flush the observer before evaluating the budget.
  async function measure(action, condition, description) {
    const start = performance.now();
    action();
    await until(condition, description);
    document.body.getBoundingClientRect();
    await paint();
    await tick();
    return { ms: performance.now() - start, longestTaskMs: blocking(start) };
  }
  async function repeat(times, run) {
    const samples = [];
    for (let i = 0; i < times; i++) samples.push(await run(i));
    samples.sort((a, b) => a.ms - b.ms);
    return { medianMs: samples[Math.floor(samples.length / 2)].ms, maxMs: samples.at(-1).ms,
      longestTaskMs: Math.max(...samples.map((sample) => sample.longestTaskMs)) };
  }
  const button = (text) => [...document.querySelectorAll("button")].find((item) => item.textContent.trim() === text);
  const summaries = () => document.querySelectorAll(".duplicate-group:not([hidden]) > .duplicate-group-summary");
  const alert = () => document.querySelector(".alert");
  await until(() => document.querySelector(".settings-page"), "start page");
  button("Find duplicates").click();
  const find = () => [...document.querySelectorAll(".page-action-bar button")].find((item) => /^(Find duplicates|Update results|Search again)(?: \(|$)/.test(item.textContent.trim()));
  await until(find, "Find screen");
  await until(() => !find().disabled, "profile ready");
  await document.fonts.ready;
  await paint();

  const findStart = performance.now();
  const slowFrames = [];
  const frameObserver = new PerformanceObserver((list) => slowFrames.push(...list.getEntries()));
  frameObserver.observe({ type: "long-animation-frame" });
  const findFrames = [];
  let lastFrame;
  let frameHandle;
  const frame = (now) => {
    if (lastFrame !== undefined) findFrames.push(now - lastFrame);
    lastFrame = now;
    frameHandle = requestAnimationFrame(frame);
  };
  frameHandle = requestAnimationFrame(frame);
  find().click();
  await until(() => summaries().length === groupCount || alert(), "report rendered");
  if (alert()) {
    cancelAnimationFrame(frameHandle);
    observer.disconnect();
    frameObserver.disconnect();
    return { rejected: alert().textContent, readMs: window.benchmark.readMs };
  }
  await until(() => !document.querySelector(".duplicate-preparation"), "suggestions complete");
  document.body.getBoundingClientRect();
  await paint();
  await tick();
  cancelAnimationFrame(frameHandle);
  slowFrames.push(...frameObserver.takeRecords());
  frameObserver.disconnect();
  const findResult = { ms: performance.now() - findStart, longestTaskMs: blocking(findStart),
    maxFrameGapMs: Math.max(0, ...findFrames), readMs: window.benchmark.readMs,
    slowFrames: slowFrames.map((frame) => ({
      duration: frame.duration, blocking: frame.blockingDuration,
      layout: frame.styleAndLayoutStart ? frame.startTime + frame.duration - frame.styleAndLayoutStart : 0,
      scripts: frame.scripts.map((script) => ({ duration: script.duration, invoker: script.invoker,
        function: script.sourceFunctionName })),
    })) };

  const logUpdate = await repeat(9, () => measure(() => window.benchmark.log(), () => true, "log update"));
  const openFolders = [...document.querySelectorAll("label")].find((item) => item.textContent.includes("Open album folders as matches"))
    .querySelector("input");
  const formToggle = await repeat(6, () => {
    const target = !openFolders.checked;
    return measure(() => openFolders.click(), () => openFolders.checked === target, "form toggle");
  });
  const middle = Math.floor(groupCount / 2);
  const expandGroup = await measure(() => summaries()[middle].click(),
    () => summaries()[middle].parentElement.querySelector(".duplicate-group-body"), "group expanded");
  const checkboxes = () => [...summaries()[middle].parentElement.querySelectorAll(".duplicate-album-choice input")];
  const checkbox = await repeat(6, () => {
    const box = checkboxes().find((item) => !item.disabled);
    const target = !box.checked;
    return measure(() => box.click(), () => box.checked === target, "checkbox toggle");
  });
  const filter = document.querySelector(".duplicate-review-filter select");
  // React tracks the last value it rendered; only the native setter makes the change event observable.
  const setFilter = (value) => {
    Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, "value").set.call(filter, value);
    filter.dispatchEvent(new Event("change", { bubbles: true }));
  };
  const noMatches = () => [...document.querySelectorAll(".duplicate-groups .inline-message")]
    .some((item) => item.textContent.includes("No groups match"));
  const filterToReview = await measure(() => setFilter("needs-review"),
    () => summaries().length < groupCount || noMatches(), "filter");
  const filterToAll = await measure(() => setFilter("all"), () => summaries().length === groupCount, "unfilter");
  const applyProfile = await measure(() => button("Apply profile").click(),
    () => !document.querySelector(".duplicate-preparation") && !button("Apply profile").disabled &&
      !summaries()[middle].parentElement.textContent.includes("Manually"), "apply profile");
  const selectedCount = Number(document.querySelector(".review-tally").textContent.match(/\d+/)[0]);
  const listSummary = document.querySelector(".duplicate-review-summary");
  await measure(() => listSummary.click(), () => summaries().length === 0, "collapse list");
  const reopenList = await measure(() => listSummary.click(), () => summaries().length === groupCount, "reopen list");
  if (Number(document.querySelector(".review-tally").textContent.match(/\d+/)[0]) !== selectedCount) {
    throw new Error("Collapsing the list changed its selections.");
  }
  observer.disconnect();
  return {
    find: findResult, logUpdate, formToggle, expandGroup, checkbox, filterToReview, filterToAll, applyProfile, reopenList,
    domNodes: document.getElementsByTagName("*").length,
    selectedCount: Number(document.querySelector(".review-tally").textContent.match(/\d+/)[0]),
  };
}

// Observe real compositor-driven scrolling rather than timing synchronous scrollTop assignments.
async function beginScroll(expanded) {
  const paint = () => new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
  const groups = [...document.querySelectorAll(".duplicate-group")];
  for (const group of groups) if (group.open) group.querySelector("summary").click();
  await paint();
  if (expanded) {
    for (const index of [0, Math.floor(groups.length / 2), groups.length - 1]) {
      groups[index].querySelector("summary").click();
    }
    await paint();
    for (const group of groups.filter((item) => item.open)) {
      group.querySelector(".duplicate-compare-disclosure > summary").click();
      group.querySelector(".duplicate-evidence > summary").click();
    }
    await paint();
  }
  const scroller = document.querySelector(".workbench");
  scroller.scrollTop = 0;
  await paint();
  const rect = scroller.getBoundingClientRect();
  const maxScroll = scroller.scrollHeight - scroller.clientHeight;
  const intervals = [];
  const tasks = [];
  let previous;
  let previousTop = 0;
  let movingFrames = 0;
  let furthest = 0;
  let handle;
  const observer = new PerformanceObserver((list) => tasks.push(...list.getEntries()));
  observer.observe({ type: "longtask" });
  const frame = (now) => {
    if (previous !== undefined) intervals.push(now - previous);
    previous = now;
    if (scroller.scrollTop !== previousTop) movingFrames++;
    previousTop = scroller.scrollTop;
    furthest = Math.max(furthest, previousTop);
    handle = requestAnimationFrame(frame);
  };
  handle = requestAnimationFrame(frame);
  window.benchmark.finishScroll = async () => {
    await paint();
    cancelAnimationFrame(handle);
    tasks.push(...observer.takeRecords());
    observer.disconnect();
    intervals.sort((a, b) => a - b);
    return { maxScroll, furthest, end: scroller.scrollTop, movingFrames,
      p95FrameMs: intervals[Math.floor(intervals.length * .95)] ?? 0,
      maxFrameGapMs: Math.max(0, ...intervals),
      longestTaskMs: Math.max(0, ...tasks.map((task) => task.duration)) };
  };
  return { x: Math.round(rect.left + rect.width / 2), y: Math.round(rect.top + rect.height / 2), maxScroll };
}

async function scrollPage(window, expanded) {
  const { x, y, maxScroll } = await window.webContents.executeJavaScript(`(${beginScroll})(${expanded})`);
  // Travel the whole list in both directions, including first/middle/last expanded comparisons.
  let bottomGap;
  for (const direction of [-1, 1]) {
    await window.webContents.debugger.sendCommand("Input.synthesizeScrollGesture", {
      x, y, yDistance: direction * (maxScroll * 1.1 + 1000), speed: Math.max(1200, Math.round(maxScroll / 1.5)),
      gestureSourceType: "mouse", preventFling: true,
    });
    if (direction === -1) bottomGap = await window.webContents.executeJavaScript(`(() => {
      const scroller = document.querySelector(".workbench");
      return scroller.scrollHeight - scroller.clientHeight - scroller.scrollTop;
    })()`);
  }
  return { ...await window.webContents.executeJavaScript("window.benchmark.finishScroll()"), bottomGap };
}

const format = (value) => typeof value === "number" ? `${value.toFixed(0)} ms` : value;

// Each size uses a fresh window; keep the app alive while the previous one is destroyed.
app.on("window-all-closed", () => {});

app.whenReady().then(async () => {
  const profiles = defaultDuplicateSelectionProfiles();
  const profile = profiles.profiles.find((item) => item.id === profiles.activeProfileId);
  const preload = join(dir, "fixture.cjs");
  writeFileSync(preload, `const { contextBridge, ipcRenderer } = require("electron");
    contextBridge.exposeInMainWorld("benchmarkIpc", {
      readReport: () => ipcRenderer.invoke("benchmark:read-report"),
      readGroups: (id, offset) => ipcRenderer.invoke("benchmark:read-groups", id, offset)
    });
    contextBridge.executeInMainWorld({ func: ${installBridge}, args: ${JSON.stringify([profiles])} });`);
  let reportPath = "";
  let mainMs = 0;
  const reader = createDuplicateReportReader(createAlbumFolderGate());
  ipcMain.handle("benchmark:read-report", async () => {
    const start = performance.now();
    try {
      return await reader.load(reportPath);
    } finally { mainMs = performance.now() - start; }
  });
  ipcMain.handle("benchmark:read-groups", (_event, id, offset) => reader.readGroups(id, offset));
  const failures = [];
  for (const groups of sizes) {
    phase = `${groups} groups: fixture`;
    const report = largeDuplicateReport(groups);
    reportPath = join(dir, `duplicates-${groups}.json`);
    const text = serializeLikeToolkit(report);
    writeFileSync(reportPath, text);
    const autoStart = performance.now();
    const selection = autoSelectDuplicateAlbums(report, profile);
    const autoSelectMs = performance.now() - autoStart;
    const window = new BrowserWindow({ show: false, width: 1440, height: 900,
      webPreferences: { preload, partition: `duplicate-benchmark-${groups}`,
        backgroundThrottling: false } });
    // A visible, unfocused surface is needed for compositor scroll gestures on Electron/Windows.
    window.showInactive();
    window.webContents.on("console-message", ({ level, message }) => { if (level === "error") console.error(message); });
    await window.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
    window.webContents.debugger.attach();
    await window.webContents.debugger.sendCommand("Emulation.setFocusEmulationEnabled", { enabled: true });
    await window.webContents.debugger.sendCommand("Performance.enable");
    let mainDelay = 0;
    let lastTick = performance.now();
    const heartbeat = setInterval(() => {
      const now = performance.now();
      mainDelay = Math.max(mainDelay, now - lastTick - 10);
      lastTick = now;
    }, 10);
    let ui;
    try {
      phase = `${groups} groups: load and interactions`;
      ui = await window.webContents.executeJavaScript(`(${exercise})(${groups})`);
      if (!ui.rejected) {
        phase = `${groups} groups: collapsed scroll`;
        ui.scrollCollapsed = await scrollPage(window, false);
        phase = `${groups} groups: expanded scroll`;
        ui.scrollExpanded = await scrollPage(window, true);
      }
    } finally { clearInterval(heartbeat); }
    await window.webContents.debugger.sendCommand("HeapProfiler.collectGarbage");
    const { metrics } = await window.webContents.debugger.sendCommand("Performance.getMetrics");
    const metric = (name) => metrics.find((item) => item.name === name)?.value ?? 0;
    window.destroy();
    const albums = report.groups.reduce((count, group) => count + group.albums.length, 0);
    console.log(`\n${groups} groups, ${albums} albums, report ${(text.length / 2 ** 20).toFixed(1)} MiB ` +
      `(${selection.selectedAlbums.length} auto-selected)`);
    if (ui.rejected) {
      console.log(`  REJECTED after ${format(ui.readMs)}: ${ui.rejected}`);
      failures.push(`${groups} groups: report rejected`);
      continue;
    }
    console.log(`  Find -> painted: ${format(ui.find.ms)} (background read+validate ${format(mainMs)}, ` +
      `IPC+bridge ${format(ui.find.readMs - mainMs)}, auto-select ~${format(autoSelectMs)}, longest task ${format(ui.find.longestTaskMs)})`);
    console.log(`  Loading frame gap ${format(ui.find.maxFrameGapMs)}, main event-loop delay ${format(mainDelay)}`);
    if (ui.find.maxFrameGapMs > budgets.frameGapMs) console.log(`  Slow loading frames: ${JSON.stringify(ui.find.slowFrames)}`);
    for (const name of ["logUpdate", "formToggle", "expandGroup", "checkbox", "filterToReview", "filterToAll", "applyProfile", "reopenList"]) {
      const value = ui[name];
      const typical = value.medianMs ?? value.ms;
      console.log(`  ${name.padEnd(15)} ${format(typical)}${value.maxMs ? ` (max ${format(value.maxMs)})` : ""}` +
        `${value.longestTaskMs ? `, longest task ${format(value.longestTaskMs)}` : ""}`);
      if ((value.maxMs ?? value.ms) > budgets.interactionMs) failures.push(`${groups} groups: ${name} ${format(value.maxMs ?? value.ms)}`);
      if (value.longestTaskMs > budgets.blockingMs) failures.push(`${groups} groups: ${name} blocked ${format(value.longestTaskMs)}`);
    }
    for (const name of ["scrollCollapsed", "scrollExpanded"]) {
      const scroll = ui[name];
      console.log(`  ${name}: ${scroll.movingFrames} moving frames, p95 ${format(scroll.p95FrameMs)}, ` +
        `max gap ${format(scroll.maxFrameGapMs)}, longest task ${format(scroll.longestTaskMs)}, ` +
        `reached ${Math.round(scroll.furthest)} px (bottom gap ${Math.round(scroll.bottomGap)} px), returned to ${Math.round(scroll.end)} px`);
      if (scroll.maxScroll <= 0 || scroll.bottomGap > 2 || scroll.end > 2 || scroll.movingFrames < 20) {
        failures.push(`${groups} groups: ${name} did not traverse the list in both directions`);
      }
      if (scroll.p95FrameMs > budgets.scrollP95Ms || scroll.maxFrameGapMs > budgets.frameGapMs ||
          scroll.longestTaskMs > budgets.blockingMs) failures.push(`${groups} groups: ${name} exceeded frame/blocking budget`);
    }
    console.log(`  DOM elements ${ui.domNodes}, JS heap ${(metric("JSHeapUsedSize") / 2 ** 20).toFixed(0)} MiB`);
    if (ui.find.ms > budgets.findMs) failures.push(`${groups} groups: Find ${format(ui.find.ms)}`);
    if (ui.find.longestTaskMs > budgets.blockingMs) failures.push(`${groups} groups: Find blocked ${format(ui.find.longestTaskMs)}`);
    if (ui.find.maxFrameGapMs > budgets.frameGapMs) failures.push(`${groups} groups: Find frame gap ${format(ui.find.maxFrameGapMs)}`);
    if (mainDelay > budgets.blockingMs) failures.push(`${groups} groups: main thread blocked ${format(mainDelay)}`);
    if (ui.selectedCount !== selection.selectedAlbums.length) failures.push(`${groups} groups: suggestions changed`);
    reader.clear();
  }
  if (check && failures.length) {
    console.error(`\nBudget failures:\n  ${failures.join("\n  ")}`);
    app.exit(1);
    return;
  }
  clearTimeout(timeout);
  app.exit(0);
}).catch((error) => {
  console.error(error);
  app.exit(1);
});

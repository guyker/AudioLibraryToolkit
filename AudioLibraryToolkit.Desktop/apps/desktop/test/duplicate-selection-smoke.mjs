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

function installBridge(reports, profiles) {
  let runs = 0;
  let result;
  window.confirm = (message) => message.includes("No album is copied, moved or deleted");
  window.audioLibrary = {
    getSettings: async () => ({ backendPath: "", configPath: "", libraryPath: "", outputDirectory: "out" }),
    getDuplicateSelectionProfiles: () => new Promise((resolve) => {
      window.finishLoadingProfile = () => resolve(profiles);
    }),
    getOperationPaths: async () => ({ catalogDirectory: "catalog", reportPath: "out/report.json" }),
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: () => () => {}, onOperationEvent: () => () => {}, onOperationError: () => () => {},
    onOperationResult: (handler) => { result = handler; return () => { result = undefined; }; },
    startOperation: async ({ requestId, parameters }) => {
      if (parameters.duplicateSelectionAction || parameters.duplicateQuarantinePaths) throw Error("Unexpected move");
      runs++;
      result({ requestId, status: "succeeded", exitCode: 0 });
      return requestId;
    },
    readDuplicateReport: async () => reports[runs - 1],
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
  await until(() => window.finishLoadingProfile && button("Find duplicates"), "profile loading");
  button("Find duplicates").click();
  const find = await until(() => button("Find duplicate albums"), "Find screen");
  const waitingForProfile = find.disabled;
  window.finishLoadingProfile();
  await until(() => !find.disabled, "saved profile ready");
  find.click();
  await until(() => summary()?.textContent.includes("1 auto-selected to move"), "automatic check after Find");
  const matchHelp = summary().querySelector(".help-button");
  matchHelp.focus();
  const tip = document.getElementById(matchHelp.getAttribute("aria-describedby"));
  const tooltipVisible = getComputedStyle(tip).display !== "none" && tip.textContent.includes("counts pairs");
  summary().click();
  await until(() => checks().length === 2, "album checkboxes");
  const initial = checks();
  const label = document.querySelector(".duplicate-album-choice").textContent;
  document.querySelector(".duplicate-album-choice input:checked").click();
  await until(() => summary().textContent.includes("0 auto-selected"), "manual override");
  const afterUncheck = checks();
  find.click();
  await until(() => summary()?.textContent.includes("Needs review"), "review-only report");
  const review = checks();
  document.querySelector(".duplicate-evidence > summary").click();
  await until(() => document.querySelector(".pair-difference-review")?.textContent.includes("Differences found"),
    "pair difference evidence");
  const differenceText = document.querySelector(".pair-difference-review").textContent;
  return { waitingForProfile, tooltipVisible, initial, label, afterUncheck, review, differenceText };
}

let phase = "Electron startup";
const timeout = setTimeout(() => { console.error(`Duplicate selection smoke test timed out: ${phase}`); app.exit(1); }, 20000);
app.whenReady().then(async () => {
  const profiles = { ...defaultDuplicateSelectionProfiles(), activeProfileId: "space-saver" };
  const dir = mkdtempSync(join(tmpdir(), "duplicate-selection-smoke-"));
  const preload = join(dir, "fixture.cjs");
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([[eligible, reviewOnly], profiles])}
  });`);
  process.on("exit", () => { unlinkSync(preload); rmdirSync(dir); });
  const window = new BrowserWindow({ show: false, webPreferences: { preload, partition: "duplicate-smoke", backgroundThrottling: false } });
  window.webContents.on("console-message", ({ level, message }) => {
    if (level === "error") console.error(message);
  });
  phase = "renderer load";
  await window.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  phase = "Find interaction";
  const ui = await window.webContents.executeJavaScript(`(${exercise})()`);
  assert.equal(ui.waitingForProfile, true);
  assert.equal(ui.tooltipVisible, true);
  assert.deepEqual(ui.initial, [true, false]); // The saved portable profile keeps the MP3.
  assert.match(ui.label, /Auto-selected to move/);
  assert.deepEqual(ui.afterUncheck, [false, false]);
  assert.deepEqual(ui.review, [false, false]);
  assert.match(ui.differenceText, /Current tags: format\.date/);
  assert.match(ui.differenceText, /1959/);
  assert.match(ui.differenceText, /2009/);
  assert.match(ui.differenceText, /Audio & file: sample rate/);
  assert.match(ui.differenceText, /Booklet\.pdf/);
  console.log("Find selection and Match evidence differences passed in the renderer.");
  clearTimeout(timeout);
  app.exit(0);
}).catch((error) => {
  console.error(error);
  app.exit(1);
});

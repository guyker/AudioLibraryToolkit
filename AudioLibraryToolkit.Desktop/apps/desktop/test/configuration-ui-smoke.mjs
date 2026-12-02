import assert from "node:assert/strict";
import { mkdtempSync, writeFileSync, unlinkSync, rmdirSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { app, BrowserWindow } from "electron";
import { defaultDuplicateSelectionProfiles } from "../desktop/duplicate-selection-profiles.mjs";

function installBridge(profiles) {
  let snapshot = { path: "generated-config.json", revision: "fixture", exists: true, configuration: {
    Version: "1.2.0",
    Library: { OutDirectory: "C:\\generated-output", MediaDirectoryList: [
      { mediaPath: "C:\\fixture\\First", mediaName: "First", isActive: true },
      { mediaPath: "C:\\fixture\\Second", mediaName: "Second", isActive: false, custom: 7 },
    ] },
    Scan: { ScanTier: "analysis", ScanFlacMetadataArchives: true },
    Tools: { FFmpeg: { Flac: { BitsPerSample: 16, ExtraEncoderOptions: { lpc_type: 2 } },
      Mp3: { VbrQuality: 6 } } },
  } };
  const copy = () => structuredClone(snapshot);
  const merge = (target, patch) => {
    for (const [key, value] of Object.entries(patch)) {
      if (value && typeof value === "object" && !Array.isArray(value) && key !== "ExtraEncoderOptions")
        merge(target[key] ??= {}, value);
      else target[key] = structuredClone(value);
    }
  };
  window.confirm = () => true;
  window.audioLibrary = {
    getSettings: async () => ({ backendPath: "fixture-backend", configPath: "generated-config.json",
      outputDirectory: "", libraryPath: "" }),
    getDuplicateSelectionProfiles: async () => profiles,
    readBackendConfiguration: async () => copy(),
    validateBackendConfiguration: async () => copy(),
    saveBackendConfiguration: async (revision, patch) => {
      if (revision !== snapshot.revision) throw Error("Stale fixture revision");
      merge(snapshot.configuration, patch);
      snapshot.revision += "-saved";
      window.savedPatch = structuredClone(patch);
      return copy();
    },
    pickDirectory: async () => "C:\\fixture\\Third",
    getOperationPaths: async () => ({ catalogDirectory: "C:\\generated-output\\catalog", reportPath: "report.json" }),
    getLogs: async () => ({ revision: 0, text: "" }),
    onLogUpdate: () => () => {}, onOperationEvent: () => () => {},
    onOperationError: () => () => {}, onOperationResult: () => () => {},
    startOperation: async (request) => { window.operation = request; return request.requestId; },
  };
}

async function exercise() {
  const until = async (probe) => {
    const start = performance.now();
    while (!probe()) {
      if (performance.now() - start > 5000)
        throw Error(`Timed out waiting for configuration UI: ${document.body.innerText.slice(0, 1800)}`);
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
  await until(() => document.querySelector(".operation-form select")?.value === "C:\\fixture\\First");
  const initialSources = [...document.querySelector(".operation-form select").options]
    .slice(1).map((option) => ({ text: option.textContent, disabled: option.disabled }));
  const format = [...document.querySelectorAll(".operation-form select")]
    .find((select) => select.textContent === "FLACMP3");
  format.value = "mp3";
  format.dispatchEvent(new Event("change", { bubbles: true }));
  const quality = await until(() => [...document.querySelectorAll(".operation-form select")]
    .find((select) => select.textContent.includes("highest")));
  const defaultQuality = quality.value;
  document.querySelector(".settings-link").click();
  await until(() => document.querySelectorAll(".library-editor fieldset").length === 2);
  let rows = document.querySelectorAll(".library-editor fieldset");
  rows[1].querySelector('[type="checkbox"]').click();
  change(rows[1].querySelectorAll("input")[1], "Renamed");
  await until(() => document.querySelector('input[value="Renamed"]'));
  button("Add source library").click();
  await until(() => document.querySelectorAll(".library-editor fieldset").length === 3);
  rows = document.querySelectorAll(".library-editor fieldset");
  rows[2].querySelector(".browse-button").click();
  await until(() => [...document.querySelectorAll(".library-editor input")]
    .some((input) => input.value === "C:\\fixture\\Third"));
  rows[0].querySelector(".quiet-button").click();
  await until(() => document.querySelectorAll(".library-editor fieldset").length === 2);
  button("Validate and save backend settings").click();
  await until(() => window.savedPatch?.Library);
  const libraryPatch = structuredClone(window.savedPatch);
  button("FFmpeg & formats").click();
  const bits = await until(() => document.getElementById("config-Tools.FFmpeg.Flac.BitsPerSample"));
  bits.value = "24";
  bits.dispatchEvent(new Event("change", { bubbles: true }));
  change(document.getElementById("config-Tools.FFmpeg.Flac.ExtraEncoderOptions"), "{}");
  button("Validate and save backend settings").click();
  await until(() => window.savedPatch?.Tools?.FFmpeg?.Flac?.BitsPerSample === 24);
  const formatPatch = structuredClone(window.savedPatch);
  button("Build a catalog").click();
  await until(() => button("Start scan"));
  const selectors = [...document.querySelectorAll(".operation-form select")];
  const source = selectors.find((select) => select.textContent.includes("Renamed"));
  const tier = selectors.find((select) => select.textContent.includes("Audio analysis"));
  const archive = [...document.querySelectorAll(".operation-form label")]
    .find((label) => label.textContent.includes("Archive original FLAC metadata")).querySelector("input").checked;
  const sources = [...source.options].slice(1).map((option) => ({ text: option.textContent, disabled: option.disabled }));
  button("Start scan").click();
  await until(() => window.operation);
  return { libraryPatch, formatPatch, initialSources, defaultQuality, sources, tier: tier.value,
    archive, operation: window.operation };
}

const timeout = setTimeout(() => { console.error("Configuration UI timed out"); app.exit(1); }, 20000);
app.whenReady().then(async () => {
  const directory = mkdtempSync(join(tmpdir(), "configuration-ui-"));
  const preload = join(directory, "fixture.cjs");
  writeFileSync(preload, `require("electron").contextBridge.executeInMainWorld({
    func: ${installBridge}, args: ${JSON.stringify([defaultDuplicateSelectionProfiles()])}
  });`);
  process.on("exit", () => { unlinkSync(preload); rmdirSync(directory); });
  const window = new BrowserWindow({ show: false,
    webPreferences: { preload, partition: "configuration-smoke", backgroundThrottling: false } });
  await window.loadFile(fileURLToPath(new URL("../build/renderer/index.html", import.meta.url)));
  const result = await window.webContents.executeJavaScript(`(${exercise})()`);
  assert.deepEqual(result.libraryPatch.Library.MediaDirectoryList, [
    { mediaPath: "C:\\fixture\\Second", mediaName: "Renamed", isActive: true, custom: 7 },
    { mediaPath: "C:\\fixture\\Third", mediaName: null, isActive: true },
  ]);
  assert.deepEqual(result.formatPatch, { Tools: { FFmpeg: { Flac: { BitsPerSample: 24, ExtraEncoderOptions: {} } } } });
  assert.deepEqual(result.initialSources.map((source) => source.disabled), [false, true]);
  assert.ok(result.initialSources[0].text.includes("First") && result.initialSources[1].text.includes("Second"));
  assert.equal(result.defaultQuality, "6");
  assert.equal(result.sources.length, 2);
  assert.ok(result.sources.every((source) => !source.disabled));
  assert.equal(result.tier, "analysis");
  assert.equal(result.archive, true);
  assert.equal(result.operation.parameters.inputPath, "C:\\fixture\\Second");
  assert.equal(result.operation.parameters.outputDirectory, undefined);
  console.log("Configuration UI: full library edits, grouped format patches and configured scan defaults passed.");
  clearTimeout(timeout);
  app.exit(0);
}).catch((error) => { console.error(error); app.exit(1); });

import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtemp, mkdir, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { WorkerClient, parseCatalogInventory, parseDatabaseRecords } from "@audio-library/worker-client";

const [executable, ffmpeg] = process.argv.slice(2);
assert.ok(executable && ffmpeg, "Usage: node pause-resume-ui-integration.mjs <toolkit> <ffmpeg>");
if (!process.versions.electron) {
  const root = await mkdtemp(path.join(tmpdir(), "desktop-pause-ui-"));
  let status = 1;
  try {
    const electron = (await import("electron")).default;
    const child = spawnSync(electron, [fileURLToPath(import.meta.url), executable, ffmpeg], {
      stdio: "inherit", env: { ...process.env, AUDIO_PAUSE_UI_ROOT: root },
    });
    status = child.status ?? 1;
  } finally {
    await rm(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
  }
  process.exit(status);
}
const { app, BrowserWindow } = await import("electron");
async function runIntegration() {
  const root = process.env.AUDIO_PAUSE_UI_ROOT;
  assert.ok(root, "Run this harness with Node so its parent can clean up Electron's locked profile after exit");
  await mkdir(path.join(root, "profile"));
  app.setPath("userData", path.join(root, "profile"));
  process.env.AUDIOLIBRARYTOOLKIT_STATE_DIR = path.join(root, "state");
  process.env.LOCALAPPDATA = path.join(root, "local-app-data");
  delete process.env.VITE_DEV_SERVER_URL;
  let window;
  const timeout = setTimeout(() => { console.error("Pause/resume UI integration timed out"); app.exit(1); }, 120_000);
  try {
    console.log("Preparing generated UI fixture");
    const inputPath = path.join(root, "library");
    const fixture = path.join(root, "fixture.flac");
    await mkdir(inputPath, { recursive: true });
    const generated = spawnSync(ffmpeg, ["-hide_banner", "-loglevel", "error", "-f", "lavfi",
      "-i", "sine=frequency=440:duration=5", "-ac", "2", "-ar", "44100", "-sample_fmt", "s16",
      "-c:a", "flac", fixture], { encoding: "utf8", windowsHide: true });
    assert.equal(generated.status, 0, generated.stderr);
    const audio = await readFile(fixture);
    for (let folder = 0; folder < 2048; folder++)
      await mkdir(path.join(inputPath, `empty-${folder}`));
    for (let album = 0; album < 4; album++) {
      const directory = path.join(inputPath, `album-${album}`);
      await mkdir(directory, { recursive: true });
      for (let track = 0; track < 5; track++) await writeFile(path.join(directory, `${track}.flac`), audio);
    }
    const configPath = path.join(root, "config.json");
    const defaults = await new WorkerClient(executable).run({ operation: "readConfiguration", parameters: { configPath } });
    console.log("Read backend defaults");
    assert.equal(defaults.status, "succeeded", defaults.stderr);
    const configuration = JSON.parse(defaults.stdout).configuration;
    configuration.Library.OutDirectory = path.join(root, "output");
    configuration.Library.MediaDirectoryList = [{ LibraryId: "6f1c2d3e-4a5b-4c6d-8e7f-90a1b2c3d4e5", mediaPath: inputPath, isActive: true }];
    configuration.Scan.AlbumsSplitThreshold = 1000;
    configuration.Scan.MetadataScanMaxThreads = 1;
    configuration.Scan.DecodeWorkers = 1;
    configuration.Scan.ScanTier = "analysis";
    configuration.Conversion.ParallelJobs = 1;
    await writeFile(configPath, JSON.stringify(configuration));
    await mkdir(app.getPath("userData"), { recursive: true });
    await writeFile(path.join(app.getPath("userData"), "ui-settings.json"), JSON.stringify({
      backendPath: executable, configPath, outputDirectory: "", libraryPath: inputPath, pauseScope: "item",
    }));
    const loaded = new Promise((resolve) => app.once("browser-window-created", (_event, created) => {
      window = created;
      created.hide();
      created.webContents.once("did-finish-load", resolve);
    }));
    await import("../desktop/main.mjs");
    console.log("Loaded actual Electron main process");
    await loaded;
    console.log("Loaded actual Desktop renderer");
    const resolvedSources = await window.webContents.executeJavaScript(
      `window.audioLibrary.resolveSourcePaths(${JSON.stringify([inputPath])})`);
    assert.equal(resolvedSources.length, 1);
    assert.equal(resolvedSources[0].error, undefined);
    assert.ok(resolvedSources[0].resolvedPath);
    const replacementPlan = await window.webContents.executeJavaScript(
      `window.audioLibrary.planCatalogReplacement(["6f1c2d3e-4a5b-4c6d-8e7f-90a1b2c3d4e5"])`);
    assert.equal(replacementPlan.sources.length, 1);
    assert.deepEqual(replacementPlan.sources[0].collections, []);
    const folderScopeKey = JSON.stringify([
      configPath, "convert", "6f1c2d3e-4a5b-4c6d-8e7f-90a1b2c3d4e5", inputPath,
    ]);
    assert.deepEqual(await window.webContents.executeJavaScript("window.audioLibrary.getFolderScopes()"),
      { version: 1, scopes: {} });
    await window.webContents.executeJavaScript(
      `window.audioLibrary.saveFolderScope(${JSON.stringify(folderScopeKey)}, ["Disc 1/Bonus"])`);
    const folderScopeFile = path.join(app.getPath("userData"), "folder-scopes.json");
    assert.deepEqual(JSON.parse(await readFile(folderScopeFile, "utf8")), {
      version: 1, scopes: { [folderScopeKey]: ["Disc 1/Bonus"] },
    });
    assert.deepEqual(await window.webContents.executeJavaScript("window.audioLibrary.getFolderScopes()"),
      { version: 1, scopes: { [folderScopeKey]: ["Disc 1/Bonus"] } });
    assert.equal(JSON.parse(await readFile(path.join(app.getPath("userData"), "ui-settings.json"), "utf8"))
      .folderScopes, undefined);
    await window.webContents.executeJavaScript(
      `window.audioLibrary.saveFolderScope(${JSON.stringify(folderScopeKey)}, [])`);
    assert.deepEqual(await window.webContents.executeJavaScript("window.audioLibrary.getFolderScopes()"),
      { version: 1, scopes: {} });
    const initial = await window.webContents.executeJavaScript(`(${async function exercise() {
      const until = async (probe) => {
        const start = performance.now();
        while (!probe()) {
          if (performance.now() - start > 45_000)
            throw Error(`UI timed out: ${document.body.innerText.slice(0, 4000)}\n${await window.audioLibrary.getLogs().then((x) => x.text.slice(-4000))}`);
          await new Promise((resolve) => setTimeout(resolve, 10));
        }
        return probe();
      };
      const button = (text) => [...document.querySelectorAll("button")]
        .find((item) => item.textContent.trim() === text);
      window.confirm = () => true;
      const results = [];
      window.audioLibrary.onOperationResult((result) => results.push(result));
      const failures = [];
      window.audioLibrary.onOperationError((failure) => failures.push(failure));
      let mode = "pause";
      let requested = false;
      window.audioLibrary.onOperationEvent(({ event }) => {
        if (requested || event.type !== "progress" || !event.progress?.completed ||
            !["scan.discovery", "scan.metadata", "conversion.execution"].includes(event.progress.phase)) return;
        requested = true;
        setTimeout(() => button(mode === "pause" ? "Pause" : "Stop")?.click(), 0);
      });
      await until(() => document.querySelector(".run-source-list input:checked"));
      button("Preview plan").click();
      await until(() => button("Start conversion") && !button("Start conversion").disabled);
      button("Start conversion").click();
      await until(() => results.some((result) => result.status === "paused") || failures.length);
      if (failures.length) throw Error(JSON.stringify(failures));
      await until(() => button("Resume") && !button("Resume").disabled);
      button("Resume").click();
      await until(() => results.at(-1)?.status === "succeeded" || failures.length);
      if (failures.length) throw Error(JSON.stringify(failures));
      const converted = results.at(-1);
      document.querySelectorAll(".nav-item").forEach((item) => {
        if (item.textContent.includes("Catalog library")) item.click();
      });
      requested = false;
      await until(() => button("Build catalog") && !button("Build catalog").disabled);
      const tier = [...document.querySelectorAll(".operation-form select")]
        .find((item) => [...item.options].some((option) => option.value === "analysis"));
      tier.value = "analysis";
      tier.dispatchEvent(new Event("change", { bubbles: true }));
      await new Promise((resolve) => setTimeout(resolve, 10));
      button("Build catalog").click();
      await until(() => results.at(-1)?.status === "paused" || failures.length);
      if (failures.length) throw Error(JSON.stringify(failures));
      await until(() => button("Resume") && !button("Resume").disabled);
      button("Resume").click();
      await until(() => results.at(-1)?.status === "succeeded" || failures.length);
      if (failures.length) throw Error(JSON.stringify(failures));
      const scanned = results.at(-1);
      // A force-stop leaves an interrupted job; its actual Resume button uses the same IPC path.
      requested = false;
      mode = "stop";
      const rescanMode = [...document.querySelectorAll("select")].find((select) =>
        [...select.options].some((option) => option.value === "deep"));
      if (rescanMode) {
        rescanMode.value = "deep";
        rescanMode.dispatchEvent(new Event("change", { bubbles: true }));
      }
      await until(() => button("Build catalog") && !button("Build catalog").disabled);
      button("Build catalog").click();
      await until(() => requested);
      await until(() => results.at(-1)?.status === "cancelled" || failures.length);
      if (failures.length) throw Error(JSON.stringify(failures));
      await until(() => button("Resume") && !button("Resume").disabled);
      return { converted: converted.status, scanned: scanned.status, results: results.map((item) => item.status) };
    }.toString()})()`);
    const reloaded = new Promise((resolve) => window.webContents.once("did-finish-load", resolve));
    window.webContents.reload();
    await reloaded;
    const result = await window.webContents.executeJavaScript(`(${async function recoverAfterReload() {
      const until = async (probe) => {
        const start = performance.now();
        while (!probe()) {
          if (performance.now() - start > 45_000) throw Error(`Recovery UI timed out: ${document.body.innerText}`);
          await new Promise((resolve) => setTimeout(resolve, 10));
        }
        return probe();
      };
      const button = (text) => [...document.querySelectorAll("button")]
        .find((item) => item.textContent.trim() === text);
      window.confirm = () => true;
      const results = [];
      const failures = [];
      window.audioLibrary.onOperationResult((result) => results.push(result));
      window.audioLibrary.onOperationError((failure) => failures.push(failure));
      await until(() => button("Resume") || document.querySelector(".unfinished-global button"));
      document.querySelector(".unfinished-global button")?.click();
      await until(() => button("Resume") && !button("Resume").disabled);
      button("Resume").click();
      await until(() => results.at(-1)?.status === "succeeded" || failures.length);
      if (failures.length) throw Error(JSON.stringify(failures));
      document.querySelector(".settings-link").click();
      await until(() => button("Library work"));
      button("Library work").click();
      await until(() => document.querySelector('[aria-label="Pause policy"]'));
      const select = document.querySelector('[aria-label="Pause policy"]');
      const initialPolicy = select.value;
      select.value = "album";
      select.dispatchEvent(new Event("change", { bubbles: true }));
      await new Promise((resolve) => setTimeout(resolve, 10));
      button("Save library work settings").click();
      await new Promise((resolve) => setTimeout(resolve, 200));
      const savedPolicy = (await window.audioLibrary.getSettings()).pauseScope;
      return { recovered: results.at(-1).status, initialPolicy, savedPolicy };
    }.toString()})()`);
    assert.equal(initial.converted, "succeeded");
    assert.equal(initial.scanned, "succeeded");
    assert.equal(result.recovered, "succeeded");
    assert.equal(result.initialPolicy, "item");
    assert.equal(result.savedPolicy, "album");
    assert.equal((await readdir(inputPath, { recursive: true })).length, 2072,
      "Source tree gained or lost entries");
    for (let album = 0; album < 4; album++) {
      for (let track = 0; track < 5; track++)
        assert.deepEqual(await readFile(path.join(inputPath, `album-${album}`, `${track}.flac`)), audio);
    }
    assert.deepEqual(JSON.parse(await readFile(configPath, "utf8")), configuration,
      "Desktop pause policy must not rewrite backend configuration");
    const newLibraryId = "a61c2d3e-4a5b-4c6d-8e7f-90a1b2c3d4e5";
    const replacementConfiguration = structuredClone(configuration);
    replacementConfiguration.Library.MediaDirectoryList.push({
      LibraryId: newLibraryId, mediaPath: path.join(inputPath, "album-0"), mediaName: "Nested replacement", isActive: false,
    });
    await writeFile(configPath, JSON.stringify(replacementConfiguration));
    const conflictingIds = [configuration.Library.MediaDirectoryList[0].LibraryId, newLibraryId];
    await assert.rejects(window.webContents.executeJavaScript(
      `window.audioLibrary.planCatalogReplacement(${JSON.stringify(conflictingIds)})`), /overlap/);
    await assert.rejects(window.webContents.executeJavaScript(
      `window.audioLibrary.startOperation(${JSON.stringify({
        requestId: "overlap-refusal", operation: "catalog", mode: "run", parameters: {},
        inputLibraryIds: conflictingIds,
      })})`), /overlap/);
    const plannedReplacement = await window.webContents.executeJavaScript(
      `window.audioLibrary.planCatalogReplacement([${JSON.stringify(newLibraryId)}])`);
    assert.equal(plannedReplacement.supported, true);
    assert.equal(plannedReplacement.sources[0].collections.length, 1);
    const saved = plannedReplacement.sources[0].collections[0];
    assert.equal(saved.libraryId, configuration.Library.MediaDirectoryList[0].LibraryId);
    assert.equal(saved.trackCount, 20);
    const replacementBackup = path.join(root, "before-replacement.sqlite");
    const replacementRequest = {
      requestId: "replacement-ipc", operation: "catalog", mode: "run", parameters: { profile: "standard" },
      inputLibraryIds: [newLibraryId], inputCatalogReplacements: [{
        replaceCatalogs: [{ libraryId: saved.libraryId, generation: saved.generation }], backupPath: replacementBackup,
      }],
    };
    const replaced = await window.webContents.executeJavaScript(`(async () => {
      const request = ${JSON.stringify(replacementRequest)};
      return new Promise((resolve, reject) => {
        const timer = setTimeout(() => { cleanup(); reject(Error("Replacement IPC timed out")); }, 45000);
        const offResult = window.audioLibrary.onOperationResult((result) => {
          if (result.requestId === request.requestId) { cleanup(); resolve(result); }
        });
        const offError = window.audioLibrary.onOperationError((error) => {
          if (error.requestId === request.requestId) { cleanup(); reject(Error(error.message)); }
        });
        function cleanup() { clearTimeout(timer); offResult(); offError(); }
        window.audioLibrary.startOperation(request).catch((error) => { cleanup(); reject(error); });
      });
    })()`);
    assert.equal(replaced.status, "succeeded", replaced.stderr);
    assert.equal((await readFile(replacementBackup)).subarray(0, 15).toString(), "SQLite format 3");
    const inventory = await new WorkerClient(executable).run({ operation: "listCatalogs", parameters: { configPath } });
    assert.equal(inventory.status, "succeeded", inventory.stderr);
    const savedCollections = parseCatalogInventory(inventory.stdout).filter((entry) => entry.lifecycleState);
    assert.equal(savedCollections.length, 1);
    assert.equal(savedCollections[0].libraryId, newLibraryId);
    assert.equal(savedCollections[0].trackCount, 5);
    const info = await new WorkerClient(executable).run({ operation: "databaseInfo", parameters: { configPath } });
    assert.equal(info.status, "succeeded", info.stderr);
    const databaseInfo = parseDatabaseRecords(info.stdout).find((record) => record.type === "databaseInfo");
    assert.equal(databaseInfo.activeCollections, 1);
    assert.equal(databaseInfo.currentFiles, 5);
    const parentId = configuration.Library.MediaDirectoryList[0].LibraryId;
    const parentPlan = await window.webContents.executeJavaScript(
      `window.audioLibrary.planCatalogReplacement([${JSON.stringify(parentId)}])`);
    assert.equal(parentPlan.scopedSupported, true);
    const nestedSaved = parentPlan.sources[0].collections[0];
    assert.equal(nestedSaved.libraryId, newLibraryId);
    const scopedBackup = path.join(root, "before-scoped-replacement.sqlite");
    const scopedRequest = {
      requestId: "scoped-replacement-ipc", operation: "catalog", mode: "run", parameters: { profile: "standard" },
      inputLibraryIds: [parentId], inputFolderExclusions: [["album-1", "album-2", "album-3"]],
      inputCatalogReplacements: [{
        replaceCatalogs: [{ libraryId: nestedSaved.libraryId, generation: nestedSaved.generation }],
        backupPath: scopedBackup,
      }],
    };
    const scopedResult = await window.webContents.executeJavaScript(`(async () => {
      const request = ${JSON.stringify(scopedRequest)};
      return new Promise((resolve, reject) => {
        const timer = setTimeout(() => { cleanup(); reject(Error("Scoped replacement IPC timed out")); }, 45000);
        const offResult = window.audioLibrary.onOperationResult((result) => {
          if (result.requestId === request.requestId) { cleanup(); resolve(result); }
        });
        const offError = window.audioLibrary.onOperationError((error) => {
          if (error.requestId === request.requestId) { cleanup(); reject(Error(error.message)); }
        });
        function cleanup() { clearTimeout(timer); offResult(); offError(); }
        window.audioLibrary.startOperation(request).catch((error) => { cleanup(); reject(error); });
      });
    })()`);
    assert.equal(scopedResult.status, "succeeded", scopedResult.stderr);
    assert.equal((await readFile(scopedBackup)).subarray(0, 15).toString(), "SQLite format 3");
    const scopedInventory = await new WorkerClient(executable).run({ operation: "listCatalogs", parameters: { configPath } });
    assert.equal(scopedInventory.status, "succeeded", scopedInventory.stderr);
    const scopedSaved = parseCatalogInventory(scopedInventory.stdout).filter((entry) => entry.lifecycleState);
    assert.equal(scopedSaved.length, 1);
    assert.equal(scopedSaved[0].libraryId, parentId);
    assert.equal(scopedSaved[0].albumCount, 1);
    assert.equal(scopedSaved[0].trackCount, 5);
    for (let album = 0; album < 4; album++)
      for (let track = 0; track < 5; track++)
        assert.deepEqual(await readFile(path.join(inputPath, `album-${album}`, `${track}.flac`)), audio);
    assert.deepEqual(JSON.parse(await readFile(configPath, "utf8")), replacementConfiguration,
      "Catalog replacement must not edit Settings");
    console.log("Actual Electron buttons, preload, IPC, worker: " + JSON.stringify({ ...initial, ...result }));
  } catch (error) {
    console.error(error);
    process.exitCode = 1;
  } finally {
    clearTimeout(timeout);
    // Only test-created windows and the explicitly isolated fixture directory are owned here.
    app.removeAllListeners("window-all-closed");
    for (const owned of BrowserWindow.getAllWindows()) owned.destroy();
    app.exit(process.exitCode ?? 0);
  }
}

void runIntegration().catch((error) => { console.error(error); app.exit(1); });

import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtemp, mkdir, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { WorkerClient } from "@audio-library/worker-client";

const [executable, ffmpeg] = process.argv.slice(2);
assert.ok(executable && ffmpeg, "Usage: node duplicate-worker-ui-integration.mjs <toolkit> <ffmpeg>");
if (!process.versions.electron) {
  const root = await mkdtemp(path.join(tmpdir(), "desktop-duplicate-ui-"));
  let status = 1;
  try {
    const electron = (await import("electron")).default;
    const child = spawnSync(electron, [fileURLToPath(import.meta.url), path.resolve(executable), path.resolve(ffmpeg)], {
      stdio: "inherit", env: { ...process.env, AUDIO_DUPLICATE_UI_ROOT: root },
    });
    status = child.status ?? 1;
  } finally {
    await rm(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
  }
  process.exit(status);
}

const { app } = await import("electron");
async function runIntegration() {
  const root = process.env.AUDIO_DUPLICATE_UI_ROOT;
  assert.ok(root, "Run this harness with Node so it can clean up Electron's locked profile after exit.");
  app.setPath("userData", path.join(root, "profile"));
  process.env.AUDIOLIBRARYTOOLKIT_STATE_DIR = path.join(root, "state");
  process.env.LOCALAPPDATA = path.join(root, "local-app-data");
  delete process.env.VITE_DEV_SERVER_URL;
  const timeout = setTimeout(() => { console.error("Duplicate worker UI integration timed out"); app.exit(1); }, 90_000);
  let window;
  try {
    console.log("Preparing generated duplicate fixture");
    const libraryPath = path.join(root, "library");
    const outputDirectory = path.join(root, "output");
    const fixture = path.join(root, "fixture.flac");
    const generated = spawnSync(ffmpeg, ["-hide_banner", "-loglevel", "error", "-f", "lavfi",
      "-i", "sine=frequency=440:duration=1", "-ar", "44100", "-ac", "2", "-c:a", "flac",
      "-metadata", "album=Generated Album", "-metadata", "artist=Generated Artist",
      "-metadata", "title=Generated Track", "-metadata", "track=1", fixture],
    { encoding: "utf8", windowsHide: true });
    assert.equal(generated.status, 0, generated.stderr);
    const audio = await readFile(fixture);
    for (const album of ["first", "second"]) {
      await mkdir(path.join(libraryPath, album), { recursive: true });
      await writeFile(path.join(libraryPath, album, "track.flac"), audio);
    }
    const configPath = path.join(root, "config.json");
    const client = new WorkerClient(executable);
    const defaults = await client.run({ operation: "readConfiguration", parameters: { configPath } });
    assert.equal(defaults.status, "succeeded", defaults.stderr);
    const configuration = JSON.parse(defaults.stdout).configuration;
    configuration.Library.OutDirectory = outputDirectory;
    configuration.Library.MediaDirectoryList = [{
      LibraryId: "6f1c2d3e-4a5b-4c6d-8e7f-90a1b2c3d4e5", mediaPath: libraryPath, isActive: true,
    }];
    await writeFile(configPath, JSON.stringify(configuration));
    const catalog = await client.run({ operation: "catalog",
      parameters: { configPath, inputPath: libraryPath, profile: "standard", exportJson: true } });
    assert.equal(catalog.status, "succeeded", catalog.stderr);
    console.log("Generated catalog ready");
    await mkdir(app.getPath("userData"), { recursive: true });
    await writeFile(path.join(app.getPath("userData"), "ui-settings.json"), JSON.stringify({
      backendPath: executable, configPath, libraryPath, outputDirectory, pauseScope: "album",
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
    const first = await window.webContents.executeJavaScript(`(${async function findDuplicates() {
      const until = async (probe) => {
        const start = performance.now();
        while (!probe()) {
          if (performance.now() - start > 20_000)
            throw Error(`UI timed out: ${document.body.innerText}\n${(await window.audioLibrary.getLogs()).text}`);
          await new Promise((resolve) => setTimeout(resolve, 10));
        }
        return probe();
      };
      const button = (text) => [...document.querySelectorAll("button")]
        .find((item) => item.textContent.trim() === text);
      const find = () => [...document.querySelectorAll(".page-action-bar button")]
        .find((item) => /^(Find duplicates|Update results|Search again)(?: \(|$)/.test(item.textContent.trim()));
      window.confirm = () => true;
      await until(() => document.querySelector(".run-source-list input:checked"));
      button("Find duplicates").click();
      const collection = await until(() => document.querySelector('.catalog-picker input:not(:disabled)'));
      if (collection.checked) throw Error("Collections must start unchecked");
      if (!document.querySelector(".folder-scope-trigger")?.disabled)
        throw Error("Folder selection must be visible before the collection is checked");
      collection.click();
      await until(() => find() && !find().disabled);
      const picker = () => document.querySelector(".folder-scope-trigger");
      picker().click();
      const excluded = await until(() => [...document.querySelectorAll(".folder-scope-row label")]
        .find((label) => label.textContent.trim() === "second")?.querySelector("input"));
      excluded.click();
      await until(() => picker().textContent.includes("1 excluded") && !find().disabled);
      document.querySelector('[aria-label="Close folder selection"]').click();
      find().click();
      await until(() => document.querySelector(".duplicate-output-chip")?.textContent.trim() === "Up to date");
      if (document.querySelector(".duplicate-group-summary")) throw Error("Excluded album was still matched");
      const scopedReportPath = document.querySelector(".duplicate-results-file").dataset.reportPath;
      picker().click();
      await until(() => document.querySelector(".folder-scope-reset"));
      document.querySelector(".folder-scope-reset").click();
      await until(() => picker().textContent.includes("All folders") && !find().disabled &&
        document.querySelector(".duplicate-output-chip")?.textContent.trim() === "Out of date");
      document.querySelector('[aria-label="Close folder selection"]').click();
      const workbench = document.querySelector(".workbench");
      workbench.scrollTop = 0;
      find().click();
      await until(() => document.querySelector(".duplicate-group-summary"));
      await until(() => !button("Stop loading") && button("View results"));
      await new Promise((resolve) => setTimeout(resolve, 50));
      return { summary: document.querySelector(".duplicate-review").textContent,
        scopedReportPath,
        reportPath: document.querySelector(".duplicate-results-file").dataset.reportPath,
        collections: [...document.querySelectorAll(".duplicate-report-collections tbody tr")].length,
        resultsDoNotScroll: workbench.scrollTop <= 1,
        notice: document.querySelector(".duplicate-results-notice").textContent };
    }.toString()})()`);
    assert.match(first.summary, /Generated Album/i);
    assert.equal(first.collections, 1, "the results show the compared collection");
    assert.equal(first.resultsDoNotScroll, true, "Generated search results preserve the viewport");
    assert.match(first.notice, /Results available below · 1 duplicate group/);
    console.log("Actual Find displayed duplicate groups");
    const scopedReport = JSON.parse(await readFile(first.scopedReportPath, "utf8"));
    assert.equal(scopedReport.groups.length, 0, "Excluding one edition removes the duplicate pair");
    const firstReport = await readFile(first.reportPath, "utf8");
    assert.equal(JSON.parse(firstReport).groups.length, 1);
    const reloaded = new Promise((resolve) => window.webContents.once("did-finish-load", resolve));
    window.webContents.reload();
    await reloaded;
    const restarted = await window.webContents.executeJavaScript(`(${async function restartDuplicates(previousReportPath) {
      const until = async (probe) => {
        const start = performance.now();
        while (!probe()) {
          if (performance.now() - start > 20_000) throw Error(
            `Restart UI timed out (${runs} completed runs): ${document.body.innerText}`);
          await new Promise((resolve) => setTimeout(resolve, 10));
        }
        return probe();
      };
      const button = (text) => [...document.querySelectorAll("button")]
        .find((item) => item.textContent.trim() === text);
      const find = () => [...document.querySelectorAll(".page-action-bar button")]
        .find((item) => /^(Find duplicates|Update results|Search again)(?: \(|$)/.test(item.textContent.trim()));
      let runs = 0;
      window.audioLibrary.onOperationResult(() => runs++);
      await until(() => document.querySelector(".run-source-list input:checked"));
      button("Find duplicates").click();
      await until(() => document.querySelector('.catalog-picker input:not(:disabled)'));
      if (button("Open last completed session") || button("Start a fresh session"))
        throw Error("Saved-session controls remain");
      const collection = document.querySelector('.catalog-picker input:not(:disabled)');
      const findButton = find();
      const startsUnchecked = !collection.checked && (!findButton || findButton.disabled);
      await new Promise((resolve) => setTimeout(resolve, 700));
      const noRestoredResults = runs === 0 && !document.querySelector(".duplicate-results-file");
      const noSavedFileLoading = ![...document.querySelectorAll("button")].some((item) =>
        /Open (saved results|a different saved results file|existing report)/.test(item.textContent)) &&
        !("openDuplicateReportPath" in window.audioLibrary);
      collection.click();
      await new Promise((resolve) => setTimeout(resolve, 700));
      const selectionDidNotSearch = runs === 0;
      window.confirm = () => true;
      await until(() => find() && !find().disabled);
      find().click();
      await until(() => runs === 1 &&
        document.querySelector(".duplicate-results-status")?.textContent.includes("Up to date"));
      if (document.querySelector('[role="alert"]')) throw Error(document.querySelector('[role="alert"]').innerText);
      await until(() => document.querySelector(".duplicate-group-summary"));
      const latestPath = document.querySelector(".duplicate-results-file").dataset.reportPath;
      const reportInput = [...document.querySelectorAll(".duplicate-search .path-field input")].at(-1);
      Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(reportInput, latestPath);
      reportInput.dispatchEvent(new Event("input", { bubbles: true }));
      await until(() => find() && !find().disabled && reportInput.value === latestPath);
      find().click();
      await until(() => runs === 2 && document.querySelector(".operation-failure"));
      return { startsUnchecked, noRestoredResults, noSavedFileLoading, selectionDidNotSearch,
        freshUsedNewReport: latestPath !== previousReportPath,
        failedFindKeptReport: document.querySelector(".duplicate-results-file").dataset.reportPath === latestPath,
        closed: await (async () => {
          button("Close results").click();
          await until(() => !document.querySelector(".duplicate-results-file"));
          return !document.querySelector(".duplicate-group-summary");
        })() };
    }.toString()})(${JSON.stringify(first.reportPath)})`);
    assert.deepEqual(restarted, { startsUnchecked: true, noRestoredResults: true, noSavedFileLoading: true,
      selectionDidNotSearch: true,
      freshUsedNewReport: true, failedFindKeptReport: true, closed: true });
    assert.equal(await readFile(first.reportPath, "utf8"), firstReport, "New searches preserve earlier JSON files");
    await assert.rejects(readFile(path.join(app.getPath("userData"), "duplicate-sessions.json")), { code: "ENOENT" });
    for (const album of ["first", "second"])
      assert.deepEqual(await readFile(path.join(libraryPath, album, "track.flac")), audio);
    console.log("Actual Electron, IPC and worker: search-only results, restart, report ownership and no searches on checkbox changes.");
    clearTimeout(timeout);
    window.destroy();
    app.exit(0);
  } catch (error) {
    console.error(error);
    clearTimeout(timeout);
    window?.destroy();
    app.exit(1);
  }
}
void runIntegration().catch((error) => { console.error(error); app.exit(1); });

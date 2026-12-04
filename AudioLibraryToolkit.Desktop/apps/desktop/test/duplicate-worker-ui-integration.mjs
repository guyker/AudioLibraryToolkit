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
    configuration.Library.MediaDirectoryList = [{ mediaPath: libraryPath, isActive: true }];
    await writeFile(configPath, JSON.stringify(configuration));
    const scan = await client.run({ operation: "scan", parameters: { configPath, inputPath: libraryPath } });
    assert.equal(scan.status, "succeeded", scan.stderr);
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
      window.confirm = () => true;
      await until(() => document.querySelector(".run-source-list input:checked"));
      button("Find duplicates").click();
      await until(() => button("Find duplicate albums") && !button("Find duplicate albums").disabled);
      button("Find duplicate albums").click();
      await until(() => document.querySelector(".duplicate-group-summary"));
      await until(() => button("Open last completed session") && !document.querySelector(".duplicate-preparation"));
      return { summary: document.querySelector(".duplicate-review").textContent,
        catalog: document.querySelector(".duplicate-search input").value };
    }.toString()})()`);
    assert.match(first.summary, /Generated Album/i);
    console.log("Actual Find displayed duplicate groups");
    const preferences = JSON.parse(await readFile(path.join(app.getPath("userData"), "duplicate-sessions.json"), "utf8"));
    const [session] = Object.values(preferences.sessions);
    assert.equal(JSON.parse(await readFile(session.reportPath, "utf8")).groups.length, 1);
    const reloaded = new Promise((resolve) => window.webContents.once("did-finish-load", resolve));
    window.webContents.reload();
    await reloaded;
    const reopened = await window.webContents.executeJavaScript(`(${async function reopenDuplicates(catalog) {
      const until = async (probe) => {
        const start = performance.now();
        while (!probe()) {
          if (performance.now() - start > 20_000) throw Error(`Reopen UI timed out: ${document.body.innerText}`);
          await new Promise((resolve) => setTimeout(resolve, 10));
        }
        return probe();
      };
      const button = (text) => [...document.querySelectorAll("button")]
        .find((item) => item.textContent.trim() === text);
      let runs = 0;
      window.audioLibrary.onOperationResult(() => runs++);
      await until(() => document.querySelector(".run-source-list input:checked"));
      button("Find duplicates").click();
      await until(() => button("Open last completed session") && !button("Open last completed session").disabled);
      const saved = await window.audioLibrary.getLastDuplicateSession(catalog);
      const freshAvailable = !!button("Start a fresh session");
      button("Open last completed session").click();
      await until(() => document.querySelector(".duplicate-group-summary") && !document.querySelector(".duplicate-preparation"));
      const reopenedWithoutWorker = runs === 0;
      window.confirm = () => true;
      button("Start a fresh session").click();
      await until(() => runs === 1 && !document.querySelector(".duplicate-preparation"));
      if (document.querySelector('[role="alert"]')) throw Error(document.querySelector('[role="alert"]').innerText);
      await until(() => document.querySelector(".duplicate-group-summary"));
      const latest = await window.audioLibrary.getLastDuplicateSession(catalog);
      const reportInput = [...document.querySelectorAll(".duplicate-search .path-field input")].at(-1);
      Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, "value").set.call(reportInput, latest.reportPath);
      reportInput.dispatchEvent(new Event("input", { bubbles: true }));
      await new Promise((resolve) => setTimeout(resolve, 10));
      button("Start a fresh session").click();
      await until(() => runs === 2 && document.querySelector(".operation-failure"));
      const afterFailure = await window.audioLibrary.getLastDuplicateSession(catalog);
      return { freshAvailable, reopenedWithoutWorker, freshUsedNewReport: latest.reportPath !== saved.reportPath,
        failedFindKeptLast: afterFailure.reportPath === latest.reportPath };
    }.toString()})(${JSON.stringify(first.catalog)})`);
    assert.deepEqual(reopened, { freshAvailable: true, reopenedWithoutWorker: true,
      freshUsedNewReport: true, failedFindKeptLast: true });
    for (const album of ["first", "second"])
      assert.deepEqual(await readFile(path.join(libraryPath, album, "track.flac")), audio);
    console.log("Actual Electron, IPC and worker: duplicate groups displayed, reopened after reload without a search, and fresh Find retained the old report.");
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

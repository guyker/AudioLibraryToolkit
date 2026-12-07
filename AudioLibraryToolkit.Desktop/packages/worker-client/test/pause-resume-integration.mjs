import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { spawnSync } from "node:child_process";
import { mkdtemp, mkdir, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { WorkerClient, WorkerRunControl, parseUnfinishedWork } from "../dist/index.js";

const [executable, ffmpeg] = process.argv.slice(2);
assert.ok(executable && ffmpeg, "Usage: pause-resume-integration.mjs <toolkit executable> <ffmpeg executable>");
const root = await mkdtemp(path.join(tmpdir(), "audio-pause-resume-"));
try {
  const inputPath = path.join(root, "library");
  const tracks = [];
  for (let album = 0; album < 3; album++) {
    const directory = path.join(inputPath, `album-${album}`);
    await mkdir(directory, { recursive: true });
    for (let track = 0; track < 4; track++) {
      const file = path.join(directory, `track-${track}.flac`);
      const generated = spawnSync(ffmpeg, ["-hide_banner", "-loglevel", "error", "-f", "lavfi",
        "-i", "sine=frequency=440:duration=2", "-ac", "2", "-ar", "44100", "-sample_fmt", "s16",
        "-c:a", "flac", file], { encoding: "utf8", windowsHide: true });
      assert.equal(generated.status, 0, generated.error?.message ?? generated.stderr);
      tracks.push(file);
    }
  }
  const hashes = () => Promise.all(tracks.map(async (file) =>
    createHash("sha256").update(await readFile(file)).digest("hex")));
  const originals = await hashes();
  const client = new WorkerClient(executable, {
    ...process.env, LOCALAPPDATA: path.join(root, "local-app-data"),
    AUDIOLIBRARYTOOLKIT_STATE_DIR: path.join(root, "state"),
  });
  const configPath = path.join(root, "config.json");
  const defaults = await client.run({ operation: "readConfiguration", parameters: { configPath } });
  assert.equal(defaults.status, "succeeded", defaults.stderr);
  const configuration = JSON.parse(defaults.stdout).configuration;
  configuration.Library.OutDirectory = path.join(root, "output");
  configuration.Library.MediaDirectoryList = [{ mediaPath: inputPath, isActive: true }];
  configuration.Scan.AlbumsSplitThreshold = 1000;
  configuration.Scan.MetadataScanMaxThreads = 1;
  configuration.Scan.DecodeWorkers = 1;
  await writeFile(configPath, JSON.stringify(configuration));

  const run = async (request, onEvent) => {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 30_000);
    const control = new WorkerRunControl();
    try {
      return await client.run(request, {
        signal: controller.signal, control,
        onEvent: (event) => onEvent?.(event, control),
      });
    } finally {
      clearTimeout(timeout);
    }
  };
  for (const [operation, scope] of [
    ["convert", "item"], ["catalog", "item"], ["convert", "album"], ["catalog", "album"],
  ]) {
    let sent = false;
    const events = [];
    const paused = await run({
      operation,
      parameters: { inputPath, configPath, outputDirectory: path.join(root, `${operation}-${scope}`),
        ...(operation === "convert"
        ? { target: "mp3", jobs: 1 } : { profile: "analyze", exportJson: true }) },
    }, (event, control) => {
      events.push(event);
      const pausePoint = event.type === "progress" && event.progress?.completed > 0 &&
        event.progress.phase === (operation === "convert" ? "conversion.execution" : "scan.metadata");
      if (!sent && pausePoint) {
        sent = control.pause(scope);
        assert.ok(sent, `${operation}: control was not bound`);
      }
    });
    assert.ok(sent, `${operation}: no pause point reached`);
    assert.ok(events.some((event) => event.type === "pauseRequested"), `${operation}: no acknowledgement`);
    assert.equal(paused.status, "paused", `${operation}: ${paused.stderr}\n${paused.stdout}`);
    const listed = await run({ operation: "listUnfinishedWork", parameters: {} });
    const [job] = parseUnfinishedWork(listed.stdout);
    assert.equal(job.jobId, paused.jobId);
    assert.equal(job.status, "paused");
    if (operation === "catalog") {
      const journal = await readFile(path.join(root, "state", "jobs", job.jobId, "journal.jsonl"), "utf8");
      const saved = journal.trim().split("\n").map((line) => JSON.parse(line.slice(line.indexOf(" ") + 1)))
        .filter((entry) => entry.e === "scanned");
      assert.ok(saved.length > 0 && saved.length < tracks.length, "Pause must preserve completed, not unclaimed tracks");
      if (scope === "album") assert.equal(saved.length % 4, 0, "Album pause must finish the active album");
    }
    if (scope === "item") {
      const pausedAgain = await run({ operation: "resume", parameters: { jobId: job.jobId } }, (event, control) => {
        if (event.type === "job") assert.ok(control.pause("item"), "Resumed run must remain pausable");
      });
      assert.equal(pausedAgain.status, "paused", pausedAgain.stderr + pausedAgain.stdout);
    }
    const resumed = await run({ operation: "resume", parameters: { jobId: job.jobId } });
    assert.equal(resumed.status, "succeeded", `${operation}: ${resumed.stderr}\n${resumed.stdout}`);
    if (operation === "catalog") {
      const catalog = path.join(root, `${operation}-${scope}`, "catalog-json", "library");
      const parts = (await readdir(catalog)).filter((file) => /^media_out_.*\.json$/.test(file));
      const albums = (await Promise.all(parts.map(async (file) =>
        JSON.parse(await readFile(path.join(catalog, file), "utf8"))))).flat();
      assert.equal(albums.reduce((count, album) => count + album.Tracks.length, 0), tracks.length,
        "Resuming a partial album must publish every track exactly once");
    }
    const after = await run({ operation: "listUnfinishedWork", parameters: {} });
    assert.deepEqual(parseUnfinishedWork(after.stdout), []);
    console.log(`${operation}/${scope}: real client pause, discovery and fresh-process resume passed`);
  }
  assert.deepEqual(await hashes(), originals, "Source audio changed");
  assert.equal((await readdir(path.join(root, "state", "jobs"))).length, 0);
} finally {
  await rm(root, { recursive: true, force: true });
}

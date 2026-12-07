import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, mkdir, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { WorkerClient } from "@audio-library/worker-client";
import { runSourceBatch, sourceBatchPaths } from "../desktop/source-batch.mjs";
import { estimateAlbums } from "../desktop/album-estimates.mjs";

const [executable, ffmpeg] = process.argv.slice(2);
assert.ok(executable && ffmpeg, "Usage: source-batch-integration.mjs <toolkit executable> <ffmpeg executable>");
const root = await mkdtemp(path.join(tmpdir(), "desktop-source-batch-"));
try {
  const paths = [path.join(root, "first"), path.join(root, "second")];
  const tracks = [];
  for (const [index, source] of paths.entries()) {
    const album = path.join(source, `Album ${index + 1}`);
    await mkdir(album, { recursive: true });
    const track = path.join(album, "track.flac");
    const generated = spawnSync(ffmpeg, ["-hide_banner", "-loglevel", "error", "-f", "lavfi",
      "-i", "sine=frequency=440:duration=0.1", "-ac", "2", "-ar", "44100", "-sample_fmt", "s16",
      "-metadata", "artist=Fixture artist", "-metadata", `album=Album ${index + 1}`,
      "-metadata", "title=Fixture track", "-metadata", "track=1", "-metadata", "date=2026",
      "-c:a", "flac", track], { encoding: "utf8", windowsHide: true });
    assert.equal(generated.status, 0, generated.error?.message ?? generated.stderr);
    tracks.push(track);
  }
  const hashes = () => Promise.all(tracks.map(async (track) =>
    createHash("sha256").update(await readFile(track)).digest("hex")));
  const originals = await hashes();
  const client = new WorkerClient(executable);
  const configPath = path.join(root, "config.json");
  const initialized = await client.run({ operation: "initializeConfig",
    parameters: { libraryPath: paths[0], outputDirectory: path.join(root, "output"), configPath } });
  assert.equal(initialized.status, "succeeded", initialized.stderr);
  const loaded = await client.run({ operation: "readConfiguration", parameters: { configPath } });
  assert.equal(loaded.status, "succeeded", loaded.stderr);
  const revision = JSON.parse(loaded.stdout).revision;
  const saved = await client.run({ operation: "saveConfiguration", parameters: {
    configPath, configRevision: revision, configurationPatch: JSON.stringify({
      Library: { MediaDirectoryList: paths.map((mediaPath) => ({ mediaPath, isActive: false, mediaName: null })) },
    }),
  } });
  assert.equal(saved.status, "succeeded", saved.stderr);
  const originalConfig = await readFile(configPath, "utf8");
  for (const [operation, mode] of [["convert", "preview"], ["convert", "run"], ["catalog", "run"]]) {
    const request = { requestId: `${operation}-${mode}`, operation, mode, inputPaths: paths,
      parameters: { configPath, inputPath: paths[0], ...(operation === "convert" ? { target: "flac" } : { profile: "standard", exportJson: true }) } };
    const result = await runSourceBatch(request, sourceBatchPaths(request),
      (workerRequest, onEvent) => client.run(workerRequest, { requestId: request.requestId, onEvent }),
      { signal: new AbortController().signal, onSource() {}, onEvent() {} });
    assert.equal(result.status, "succeeded", result.stderr || result.stdout);
    assert.deepEqual(result.sourceBatch, { completed: 2, total: 2 });
  }
  for (const source of paths)
    assert.equal(await estimateAlbums(source, new AbortController().signal), 1);
  assert.deepEqual(await hashes(), originals, "Source audio changed.");
  assert.equal(await readFile(configPath, "utf8"), originalConfig, "Session choices changed the saved configuration.");
  console.log("Generated inactive sources: two-source previews, conversion, catalog and estimates passed; config/audio unchanged.");
} finally {
  await rm(root, { recursive: true, force: true });
}

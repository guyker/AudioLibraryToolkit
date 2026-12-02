import assert from "node:assert/strict";
import test from "node:test";
import { mkdtemp, mkdir, writeFile, rm, symlink } from "node:fs/promises";
import { tmpdir } from "node:os";
import path from "node:path";
import { estimateAlbums, estimateSourceAlbums } from "../desktop/album-estimates.mjs";

test("estimates count audio folders, not tracks or nested bonus material, without reading audio", async () => {
  const root = await mkdtemp(path.join(tmpdir(), "album-estimates-"));
  try {
    for (const name of [path.join("Artist", "Album", "Bonus"), path.join("Artist", "Other"), "Artwork", "Empty"])
      await mkdir(path.join(root, name), { recursive: true });
    for (const name of [path.join("Artist", "Album", "01.FLAC"), path.join("Artist", "Album", "02.mp3"),
      path.join("Artist", "Album", "Bonus", "extra.wav"), path.join("Artist", "Other", "01.opus"),
      path.join("Artwork", "front.jpg")])
      await writeFile(path.join(root, name), "not actual audio");
    assert.equal(await estimateAlbums(root, new AbortController().signal), 2);
    assert.equal(await estimateAlbums(path.join(root, "Empty"), new AbortController().signal), 0);
  } finally { await rm(root, { recursive: true, force: true }); }
});

test("unreadable/invalid sources stay errors rather than zero-album successes", async () => {
  const root = await mkdtemp(path.join(tmpdir(), "album-errors-"));
  try {
    const missing = path.join(root, "missing");
    const result = await estimateSourceAlbums([missing, "relative", root, root], new AbortController().signal);
    assert.equal(result.length, 3);
    assert.ok(result[0].error && result[1].error);
    assert.equal(result[0].count, undefined);
    assert.deepEqual(result[2], { path: root, count: 0 });
  } finally { await rm(root, { recursive: true, force: true }); }
});

test("linked source directories and child junctions are not traversed", async () => {
  const root = await mkdtemp(path.join(tmpdir(), "album-links-"));
  try {
    const target = path.join(root, "target");
    const source = path.join(root, "source");
    await mkdir(target);
    await mkdir(source);
    await writeFile(path.join(target, "track.flac"), "");
    const link = path.join(source, "linked");
    await symlink(target, link, process.platform === "win32" ? "junction" : "dir");
    assert.equal(await estimateAlbums(source, new AbortController().signal), 0);
    await assert.rejects(estimateAlbums(link, new AbortController().signal), /symbolic link/);
  } finally { await rm(root, { recursive: true, force: true }); }
});

test("obsolete album scans can be cancelled", async () => {
  const controller = new AbortController();
  controller.abort();
  await assert.rejects(estimateSourceAlbums([path.resolve("source")], controller.signal), { name: "AbortError" });
});

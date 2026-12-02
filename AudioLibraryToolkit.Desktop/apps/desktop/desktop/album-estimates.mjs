import { lstat, opendir } from "node:fs/promises";
import path from "node:path";

const audioExtensions = new Set([
  ".flac", ".mp3", ".wav", ".m4a", ".aac", ".ogg", ".opus", ".aif", ".aiff", ".wma", ".ape", ".wv",
  ".alac", ".dsf", ".dff", ".mp4", ".mka",
]);

export async function estimateAlbums(sourcePath, signal) {
  if (typeof sourcePath !== "string" || !path.isAbsolute(sourcePath))
    throw new TypeError("An absolute source folder is required.");
  signal.throwIfAborted();
  const root = await lstat(sourcePath);
  if (!root.isDirectory() || root.isSymbolicLink())
    throw new Error("The source must be a directory, not a file or symbolic link.");
  const pending = [sourcePath];
  let count = 0;
  while (pending.length) {
    signal.throwIfAborted();
    const directory = pending.pop();
    const children = [];
    let hasAudio = false;
    for await (const entry of await opendir(directory)) {
      signal.throwIfAborted();
      if (entry.isFile() && audioExtensions.has(path.extname(entry.name).toLowerCase())) {
        hasAudio = true;
        break;
      }
      if (entry.isDirectory() && !entry.isSymbolicLink()) children.push(path.join(directory, entry.name));
    }
    // One audio-containing folder is one estimated album; nested bonus folders are not counted again.
    if (hasAudio) count++;
    else for (const child of children) pending.push(child);
  }
  return count;
}

export async function estimateSourceAlbums(paths, signal) {
  if (!Array.isArray(paths) || paths.some((value) => typeof value !== "string"))
    throw new TypeError("Source estimates require folder paths.");
  const results = [];
  for (const sourcePath of new Set(paths)) {
    signal.throwIfAborted();
    try {
      results.push({ path: sourcePath, count: await estimateAlbums(sourcePath, signal) });
    } catch (error) {
      signal.throwIfAborted();
      results.push({ path: sourcePath, error: error instanceof Error ? error.message : String(error) });
    }
  }
  return results;
}

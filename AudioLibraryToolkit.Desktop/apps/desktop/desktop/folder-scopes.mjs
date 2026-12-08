import { randomUUID } from "node:crypto";
import { mkdir, readFile, rename, rm, writeFile } from "node:fs/promises";
import path from "node:path";

const operations = new Set([
  "convert", "catalog", "duplicates", "trackDuplicates", "exportCatalogCsv", "repair",
]);
const writeQueues = new Map();

export function defaultFolderScopes() {
  return { version: 1, scopes: {} };
}

function validateScopeKey(key) {
  if (typeof key !== "string" || key.length > 65536) {
    throw new TypeError("A folder-selection key is invalid.");
  }
  let parts;
  try {
    parts = JSON.parse(key);
  } catch {
    throw new TypeError("A folder-selection key is invalid.");
  }
  if (!Array.isArray(parts) || parts.length !== 4 ||
      parts.some((part) => typeof part !== "string" || part.length > 32768) ||
      !operations.has(parts[1]) || !parts[2].trim() || !parts[3].trim()) {
    throw new TypeError("A folder-selection key must identify a configuration, operation, collection and root.");
  }
  return key;
}

function validateExcludedFolders(value) {
  if (!Array.isArray(value) || value.length > 10000 ||
      !value.every((folder) => typeof folder === "string" && folder.length > 0 &&
        folder.length <= 4096 && !folder.includes("\\") && !folder.includes("\0") &&
        folder.split("/").every((part) => part.length > 0 && part !== "." && part !== ".."))) {
    throw new TypeError("Folder exclusions must be relative folder paths.");
  }
  return [...new Set(value)].sort();
}

export function validateFolderScopes(value) {
  if (typeof value !== "object" || value === null || Array.isArray(value) ||
      value.version !== 1 || typeof value.scopes !== "object" || value.scopes === null ||
      Array.isArray(value.scopes) || Object.keys(value.scopes).length > 10000) {
    throw new TypeError("Folder selections must use version 1 and contain a valid scopes object.");
  }
  const scopes = {};
  for (const [key, folders] of Object.entries(value.scopes)) {
    validateScopeKey(key);
    scopes[key] = validateExcludedFolders(folders);
    if (scopes[key].length === 0) delete scopes[key];
  }
  return { version: 1, scopes };
}

async function readStoreFile(file) {
  let contents;
  try {
    contents = await readFile(file, "utf8");
  } catch (error) {
    if (error?.code === "ENOENT") return defaultFolderScopes();
    throw error;
  }
  try {
    return validateFolderScopes(JSON.parse(contents));
  } catch (error) {
    throw new Error(
      `The folder-selection file is invalid (${file}). Repair or remove it to restore default folder selections. ` +
      `${error instanceof Error ? error.message : String(error)}`,
    );
  }
}

async function writeStoreFile(file, value) {
  const temporary = `${file}.${process.pid}.${randomUUID()}.tmp`;
  await mkdir(path.dirname(file), { recursive: true });
  try {
    await writeFile(temporary, JSON.stringify(value, null, 2), "utf8");
    await rename(temporary, file);
  } catch (error) {
    await rm(temporary, { force: true }).catch(() => {});
    throw error;
  }
}

function serializeWrite(file, operation) {
  const previous = writeQueues.get(file) ?? Promise.resolve();
  const result = previous.then(operation);
  const settled = result.then(() => undefined, () => undefined);
  writeQueues.set(file, settled);
  void settled.then(() => {
    if (writeQueues.get(file) === settled) writeQueues.delete(file);
  });
  return result;
}

export async function readFolderScopes(file) {
  await writeQueues.get(file);
  return readStoreFile(file);
}

export function saveFolderScope(file, key, excludedFolders) {
  validateScopeKey(key);
  const folders = validateExcludedFolders(excludedFolders);
  return serializeWrite(file, async () => {
    const store = await readStoreFile(file);
    if (folders.length === 0) delete store.scopes[key];
    else store.scopes[key] = folders;
    await writeStoreFile(file, store);
    return store;
  });
}

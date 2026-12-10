import { randomUUID } from "node:crypto";
import { mkdir, readFile, rename, rm, writeFile } from "node:fs/promises";
import path from "node:path";

const owners = new Set([
  "convert", "catalog", "duplicates", "trackDuplicates", "exportCatalogCsv", "repair",
  "settings", "catalogManager", "database", "databaseMaintenance",
]);
const operations = new Set([
  "convert", "catalog", "duplicates", "trackDuplicates", "exportCatalogCsv", "repair",
  "listCatalogs", "initializeConfig", "resume", "retryFailedItems",
]);
const notificationKinds = new Set([
  "operationFailure", "taskError", "dismissedJob", "resumeSettingsChanged", "closedDuringOperation",
  "restoreWarning",
]);
const writeQueues = new Map();
const maxNotifications = 50;
const maxStateBytes = 512 * 1024;
const maxText = 16_384;

export function defaultSessionState() {
  return { version: 1, notifications: [], activeOperation: null };
}

function boundedString(value, name, maximum = maxText) {
  if (typeof value !== "string" || value.length > maximum)
    throw new TypeError(`${name} must be a string no longer than ${maximum} characters.`);
  return value;
}

function validTimestamp(value) {
  return typeof value === "string" && value.length <= 64 && Number.isFinite(Date.parse(value));
}

function validateConnection(value) {
  if (value === undefined) return { backendPath: "", configPath: "" };
  if (typeof value !== "object" || value === null || Array.isArray(value))
    throw new TypeError("A session notification connection must be an object.");
  return {
    backendPath: boundedString(value.backendPath ?? "", "Backend path", 4096),
    configPath: boundedString(value.configPath ?? "", "Configuration path", 4096),
  };
}

function validateNotification(value) {
  if (typeof value !== "object" || value === null || Array.isArray(value) ||
      !notificationKinds.has(value.kind) || typeof value.id !== "string" || value.id.length > 128 ||
      !value.id || !validTimestamp(value.createdAt)) {
    throw new TypeError("A session notification has an invalid identity, kind or timestamp.");
  }
  const common = {
    id: value.id,
    kind: value.kind,
    createdAt: value.createdAt,
    connection: validateConnection(value.connection),
  };
  if (value.kind === "operationFailure") {
    if (!owners.has(value.owner) || !Array.isArray(value.diagnostics) || value.diagnostics.length > 200)
      throw new TypeError("An operation-failure notification has invalid task or diagnostic details.");
    const diagnostics = value.diagnostics.map((diagnostic) => {
      if (typeof diagnostic !== "object" || diagnostic === null || Array.isArray(diagnostic) ||
          !Array.isArray(diagnostic.actions) || diagnostic.actions.length > 20)
        throw new TypeError("An operation-failure diagnostic is invalid.");
      return {
        message: boundedString(diagnostic.message, "Diagnostic message", 8192),
        ...(diagnostic.path === undefined ? {} : { path: boundedString(diagnostic.path, "Diagnostic path", 4096) }),
        actions: diagnostic.actions.map((action) => boundedString(action, "Diagnostic action", 2048)),
      };
    });
    return {
      ...common,
      owner: value.owner,
      message: boundedString(value.message, "Failure message"),
      diagnostics,
      rawDiagnostics: boundedString(value.rawDiagnostics ?? "", "Backend diagnostics", 65_536),
    };
  }
  if (value.kind === "taskError") {
    if (!owners.has(value.owner)) throw new TypeError("A task-error notification has an invalid owner.");
    return { ...common, owner: value.owner, message: boundedString(value.message, "Task error") };
  }
  if (value.kind === "dismissedJob" || value.kind === "restoreWarning")
    return { ...common, message: boundedString(value.message, "Notification message") };
  if (value.kind === "resumeSettingsChanged") {
    if (!owners.has(value.owner) || typeof value.jobId !== "string" || !value.jobId ||
        value.jobId.length > 256 || typeof value.skipSuspect !== "boolean")
      throw new TypeError("A resume-settings notification has invalid job details.");
    return { ...common, owner: value.owner, jobId: value.jobId, skipSuspect: value.skipSuspect };
  }
  if (!owners.has(value.owner) || !operations.has(value.operation))
    throw new TypeError("A closed-operation notification has invalid task details.");
  return {
    ...common,
    owner: value.owner,
    operation: value.operation,
    message: boundedString(value.message, "Closed-operation message"),
  };
}

function normalizeNotifications(value) {
  if (!Array.isArray(value)) throw new TypeError("Session notifications must be an array.");
  const items = value.map(validateNotification).slice(-maxNotifications);
  while (items.length > 0 && Buffer.byteLength(JSON.stringify(items), "utf8") > maxStateBytes)
    items.shift();
  return items;
}

function validateActiveOperation(value) {
  if (value === null) return null;
  if (typeof value !== "object" || Array.isArray(value) || !operations.has(value.operation) ||
      !owners.has(value.owner) || typeof value.requestId !== "string" || !value.requestId ||
      value.requestId.length > 128 || !validTimestamp(value.startedAt))
    throw new TypeError("The active operation marker is invalid.");
  return {
    requestId: value.requestId,
    operation: value.operation,
    owner: value.owner,
    startedAt: value.startedAt,
    connection: validateConnection(value.connection),
  };
}

export function validateSessionState(value) {
  if (typeof value !== "object" || value === null || Array.isArray(value) || value.version !== 1)
    throw new TypeError("Desktop session state must use version 1.");
  return {
    version: 1,
    notifications: normalizeNotifications(value.notifications),
    activeOperation: validateActiveOperation(value.activeOperation ?? null),
  };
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

async function quarantineInvalidFile(file) {
  const suffix = new Date().toISOString().replaceAll(":", "-");
  const invalidFile = `${file}.invalid-${suffix}`;
  try {
    await rename(file, invalidFile);
    return `The previous session state was invalid and has been moved to ${invalidFile}.`;
  } catch (error) {
    return `The previous session state was invalid and could not be preserved: ${
      error instanceof Error ? error.message : String(error)}`;
  }
}

async function readStoreFile(file) {
  let contents;
  try {
    contents = await readFile(file, "utf8");
  } catch (error) {
    if (error?.code === "ENOENT") return { state: defaultSessionState(), warning: "" };
    const warning = await quarantineInvalidFile(file);
    return { state: defaultSessionState(), warning };
  }
  try {
    return { state: validateSessionState(JSON.parse(contents)), warning: "" };
  } catch (error) {
    const warning = await quarantineInvalidFile(file);
    return {
      state: defaultSessionState(),
      warning: `${warning} ${error instanceof Error ? error.message : String(error)}`,
    };
  }
}

export async function readSessionState(file) {
  await writeQueues.get(file);
  return readStoreFile(file);
}

export function saveSessionNotifications(file, notifications) {
  const normalized = normalizeNotifications(notifications);
  return serializeWrite(file, async () => {
    const { state } = await readStoreFile(file);
    state.notifications = normalized;
    await writeStoreFile(file, state);
    return state;
  });
}

export function setSessionActiveOperation(file, operation) {
  const validated = validateActiveOperation(operation);
  return serializeWrite(file, async () => {
    const { state } = await readStoreFile(file);
    state.activeOperation = validated;
    await writeStoreFile(file, state);
    return state;
  });
}

export function clearSessionActiveOperation(file, requestId) {
  if (typeof requestId !== "string" || !requestId)
    throw new TypeError("An active operation request ID is required.");
  return serializeWrite(file, async () => {
    const { state } = await readStoreFile(file);
    if (state.activeOperation?.requestId === requestId) {
      state.activeOperation = null;
      await writeStoreFile(file, state);
    }
    return state;
  });
}


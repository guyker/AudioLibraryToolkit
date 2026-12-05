import { mkdir, readFile, rename, rm, writeFile } from "node:fs/promises";
import { randomUUID } from "node:crypto";
import { setTimeout as delay } from "node:timers/promises";
import path from "node:path";

function contextKey({ backendPath, configPath, catalogDirectory, catalogSetKey }) {
  const identity = typeof catalogSetKey === "string" && catalogSetKey.trim()
    ? catalogSetKey.trim() : catalogDirectory;
  if ([backendPath, identity].some((value) => typeof value !== "string") ||
      !backendPath.trim() || !identity.trim()) {
    throw new TypeError("A backend and catalog identity are required for a duplicate session.");
  }
  const normalize = (value) => {
    const resolved = path.resolve(value.trim());
    return process.platform === "win32" ? resolved.toLowerCase() : resolved;
  };
  return JSON.stringify([normalize(backendPath), configPath.trim() ? normalize(configPath) : "",
    typeof catalogSetKey === "string" && catalogSetKey.trim() ? identity : normalize(identity)]);
}

function validateSession(value) {
  if (!value || typeof value !== "object" || typeof value.reportPath !== "string" ||
      !path.isAbsolute(value.reportPath) || typeof value.completedAt !== "string" ||
      !Number.isFinite(Date.parse(value.completedAt))) {
    throw new Error("The saved duplicate session is invalid.");
  }
  return { reportPath: value.reportPath, completedAt: value.completedAt };
}

// Keep report pointers only; reports and album selections are never copied into Desktop preferences.
export function createDuplicateSessionStore(file) {
  async function read() {
    let text;
    try {
      text = await readFile(file, "utf8");
    } catch (error) {
      if (error.code === "ENOENT") return { version: 1, sessions: {} };
      throw error;
    }
    const data = JSON.parse(text);
    if (data?.version !== 1 || !data.sessions || typeof data.sessions !== "object" ||
        Array.isArray(data.sessions)) throw new Error("The saved duplicate sessions file is invalid.");
    for (const value of Object.values(data.sessions)) validateSession(value);
    return data;
  }

  return {
    async get(context) {
      const key = contextKey(context);
      return (await read()).sessions[key] ?? null;
    },
    async remember(context, reportPath) {
      const key = contextKey(context);
      if (typeof reportPath !== "string" || !reportPath.trim()) {
        throw new TypeError("A completed duplicate report path is required.");
      }
      const session = { reportPath: path.resolve(reportPath.trim()), completedAt: new Date().toISOString() };
      const data = await read();
      data.sessions[key] = session;
      await mkdir(path.dirname(file), { recursive: true });
      const temporary = `${file}.${randomUUID()}.tmp`;
      try {
        await writeFile(temporary, JSON.stringify(data, null, 2), "utf8");
        for (let attempt = 0; ; attempt++) {
          try {
            await rename(temporary, file);
            break;
          } catch (error) {
            if (process.platform !== "win32" || attempt >= 5 ||
                !["EPERM", "EACCES", "EBUSY"].includes(error.code)) throw error;
            await delay(50 * (attempt + 1));
          }
        }
      } finally {
        await rm(temporary, { force: true });
      }
      return session;
    },
  };
}

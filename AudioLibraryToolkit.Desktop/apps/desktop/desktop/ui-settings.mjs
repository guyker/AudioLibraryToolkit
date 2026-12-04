export const defaultDesktopSettings = {
  backendPath: "", configPath: "", outputDirectory: "", libraryPath: "", pauseScope: "album",
};

export function normalizeDesktopSettings(value) {
  if (!value || typeof value !== "object" || Array.isArray(value) ||
      ["backendPath", "configPath", "outputDirectory"].some((key) => typeof value[key] !== "string") ||
      (value.pauseScope !== undefined && !["album", "item"].includes(value.pauseScope))) {
    throw new TypeError("Invalid desktop settings. Pause policy must be album or item.");
  }
  return { ...value, libraryPath: typeof value.libraryPath === "string" ? value.libraryPath : "",
    pauseScope: value.pauseScope ?? "album" };
}

export function updatePauseScope(settings, pauseScope) {
  if (!["album", "item"].includes(pauseScope)) {
    throw new TypeError("Pause policy must be album or item.");
  }
  return { ...normalizeDesktopSettings(settings), pauseScope };
}

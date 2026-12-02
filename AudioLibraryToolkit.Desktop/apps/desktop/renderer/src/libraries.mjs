export function configuredLibraries(value) {
  if (!Array.isArray(value)) return [];
  for (const entry of value) {
    if (!entry || typeof entry !== "object" || Array.isArray(entry))
      throw new TypeError("Configured library entries must be objects.");
  }
  return value;
}

export function configuredLibraryPath(libraries, preferredPath = "") {
  const active = libraries.filter((library) => library.isActive !== false &&
    typeof library.mediaPath === "string" && library.mediaPath.trim().length > 0);
  return active.find((library) => library.mediaPath === preferredPath)?.mediaPath ??
    active[0]?.mediaPath ?? "";
}

export function libraryLabel(library) {
  const path = library.mediaPath ?? "";
  const name = library.mediaName || path.split(/[\\/]/).filter(Boolean).at(-1) || "Unnamed library";
  return `${library.isActive === false ? "Off" : "On"} · ${name} — ${path}`;
}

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

export function configuredLibraryRows(libraries) {
  // Repeated paths need separate session choices without tying other paths to their list positions.
  const occurrences = new Map();
  return libraries.map((library) => {
    const occurrence = occurrences.get(library.mediaPath) ?? 0;
    occurrences.set(library.mediaPath, occurrence + 1);
    return { key: JSON.stringify([library.mediaPath, occurrence]), library };
  });
}

export function libraryLabel(library) {
  const path = library.mediaPath ?? "";
  const name = library.mediaName || path.split(/[\\/]/).filter(Boolean).at(-1) || "Unnamed library";
  return `${library.isActive === false ? "Off" : "On"} · ${name} — ${path}`;
}

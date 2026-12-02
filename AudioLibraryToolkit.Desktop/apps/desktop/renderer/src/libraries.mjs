export function configuredLibraries(value) {
  if (!Array.isArray(value)) return [];
  for (const entry of value) {
    if (!entry || typeof entry !== "object" || Array.isArray(entry))
      throw new TypeError("Configured library entries must be objects.");
  }
  return value;
}

export function libraryLabel(library) {
  const path = library.mediaPath ?? "";
  const name = library.mediaName || path.split(/[\\/]/).filter(Boolean).at(-1) || "Unnamed library";
  return `${library.isActive === false ? "Off" : "On"} · ${name} — ${path}`;
}

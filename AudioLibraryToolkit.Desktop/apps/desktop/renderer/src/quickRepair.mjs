function normalizedRoot(value) {
  return value.replace(/^\\\\\?\\UNC\\/i, "\\\\").replace(/^\\\\\?\\/, "")
    .replaceAll("\\", "/").replace(/\/+$/, "");
}

export function relativeRepairPath(root, value) {
  if (typeof root !== "string" || typeof value !== "string") return null;
  if (!root.trim() || !value.trim()) return null;
  const base = normalizedRoot(root);
  const path = normalizedRoot(value);
  const windows = /^[A-Za-z]:|^\/\//.test(base);
  if (!(windows ? path.toLowerCase() : path).startsWith(
    (windows ? base.toLowerCase() : base) + "/")) return null;
  const relative = path.slice(base.length + 1);
  return validRepairPath(relative) ? relative : null;
}

export function validRepairPath(value) {
  return typeof value === "string" && !/[\\:\0]/.test(value) &&
    value.split("/").every((part) => part && part !== "." && part !== "..");
}

export function repairRecommendation(items) {
  const text = items.map((item) => `${item.code ?? ""} ${item.message ?? ""}`).join(" ").toLowerCase();
  const metadata = /duplicate.comment|empty.comment|multiple.comment|picture|seektable|leading.id3|trailing.tags|duplicate.id3|empty.frame|text.encoding/.test(text);
  const integrity = /decode|crc|md5|frame|stream|truncat|corrupt|audio|conversion failed/.test(text);
  return {
    metadata: metadata ? "fix" : "detect",
    integrity: integrity ? "detect" : "off",
    container: "detect",
    decode: integrity ? "detect" : "off",
    explanation: metadata
      ? "The error suggests a supported metadata issue. Preview safe metadata fixes and inspect the container first."
      : integrity
        ? "The error may involve audio integrity. Start with structural and full-decode inspection; an error alone is not proof that a safe fix exists."
        : "The error does not identify a proven repair. Inspect metadata and the container first; missing files, access errors and output conflicts may need a non-repair solution.",
  };
}

export function quickRepairPlan(sourcePath, items, album = false) {
  if (!items.length) throw new Error("No failed files were selected for repair.");
  const selected = items.map((item) => {
    const path = item.relativePath ?? relativeRepairPath(sourcePath, item.path);
    if (!validRepairPath(path) || !/\.(flac|mp3)$/i.test(path))
      throw new Error("Quick repair requires a FLAC or MP3 source file inside the selected library.");
    const folder = path.includes("/") ? path.slice(0, path.lastIndexOf("/")) : "";
    return { ...item, relativePath: path, album: folder };
  });
  if (album && selected.some((item) => !item.album))
    throw new Error("For tracks directly in the library root, select the individual tracks instead.");
  const paths = [...new Set(selected.map((item) => album ? item.album : item.relativePath))];
  return {
    sourcePath,
    items: selected,
    paths, availablePaths: [...paths],
    recommendation: repairRecommendation(selected),
  };
}

export function diagnosticRepairGroups(roots, diagnostics) {
  const groups = new Map();
  for (const diagnostic of diagnostics) {
    const root = [...roots].sort((a, b) => b.length - a.length)
      .find((source) => relativeRepairPath(source, diagnostic.path ?? ""));
    if (!root) continue;
    const path = relativeRepairPath(root, diagnostic.path);
    if (!/\.(flac|mp3)$/i.test(path)) continue;
    const items = groups.get(root) ?? [];
    if (!items.some((item) => item.relativePath === path))
      items.push({ ...diagnostic, relativePath: path });
    groups.set(root, items);
  }
  return [...groups].map(([sourcePath, items]) => ({ sourcePath, items }));
}

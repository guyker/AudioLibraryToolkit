function normalizeSourcePath(value) {
  if (typeof value !== "string" || !value.trim()) return null;

  let path = value.trim();
  const lower = path.toLowerCase();
  if (lower.startsWith("\\\\?\\unc\\")) path = `\\\\${path.slice(8)}`;
  else if (path.startsWith("\\\\?\\")) path = path.slice(4);

  const isWindows = /^[a-z]:/i.test(path) || path.startsWith("\\\\") || path.startsWith("//");
  if (isWindows) {
    path = path.replaceAll("/", "\\");
    const unc = path.startsWith("\\\\");
    let root;
    let remainder;
    if (unc) {
      const parts = path.slice(2).split("\\").filter(Boolean);
      if (parts.length < 2) return null;
      root = `\\\\${parts[0].toLowerCase()}\\${parts[1].toLowerCase()}\\`;
      remainder = parts.slice(2);
    } else if (/^[a-z]:\\/i.test(path)) {
      root = `${path.slice(0, 2).toLowerCase()}\\`;
      remainder = path.slice(3).split("\\");
    } else {
      const drive = path.slice(0, 2).toLowerCase();
      root = drive;
      remainder = path.slice(2).split("\\");
    }

    const absolute = unc || /^[a-z]:\\/i.test(path);
    const segments = normalizeSegments(remainder, !absolute).map((segment) => segment.toLowerCase());
    return { key: root + segments.join("\\"), separator: "\\", original: value.trim() };
  }

  const absolute = path.startsWith("/");
  const root = absolute ? "/" : "";
  const remainder = absolute ? path.slice(1).split("/") : path.split("/");
  return { key: root + normalizeSegments(remainder, !absolute).join("/"), separator: "/", original: value.trim() };
}

function normalizeSegments(segments, allowAboveRoot) {
  const result = [];
  for (const segment of segments) {
    if (!segment || segment === ".") continue;
    if (segment === "..") {
      if (result.length > 0 && result[result.length - 1] !== "..") result.pop();
      else if (allowAboveRoot) result.push("..");
    } else {
      result.push(segment);
    }
  }
  return result;
}

function sameOrChild(parent, child, separator) {
  if (parent.key === child.key) return true;
  const prefix = parent.key.endsWith(separator) ? parent.key : `${parent.key}${separator}`;
  return child.key.startsWith(prefix);
}

export function findSourcePathConflicts(entries) {
  const paths = entries.flatMap((entry) => {
    const normalized = normalizeSourcePath(entry.resolvedPath || entry.path);
    return normalized ? [{ ...entry, normalized }] : [];
  });
  const conflicts = [];

  for (let firstIndex = 0; firstIndex < paths.length; firstIndex++) {
    for (let secondIndex = firstIndex + 1; secondIndex < paths.length; secondIndex++) {
      const first = paths[firstIndex];
      const second = paths[secondIndex];
      if (first.normalized.separator !== second.normalized.separator) continue;

      if (first.normalized.key === second.normalized.key) {
        conflicts.push({ kind: "same-path", first, second });
      } else if (sameOrChild(first.normalized, second.normalized, first.normalized.separator)) {
        conflicts.push({ kind: "nested", parent: first, child: second });
      } else if (sameOrChild(second.normalized, first.normalized, second.normalized.separator)) {
        conflicts.push({ kind: "nested", parent: second, child: first });
      }
    }
  }

  return conflicts;
}

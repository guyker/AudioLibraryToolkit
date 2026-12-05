// Find is report-only. Moving removes albums from the source library, so it is a separate request built only
// from an explicit, confirmed selection. Building both from one function let a plain Find re-send the albums
// checked in the previous report as a selection request.
export function duplicateFindParameters({ catalogDirectory, catalogDirectories, reportPath, openFolders }) {
  const report = typeof reportPath === "string" ? reportPath.trim() : "";
  return {
    ...(Array.isArray(catalogDirectories) && catalogDirectories.length > 0
      ? { jsonDirectories: [...catalogDirectories] }
      : { jsonDirectory: catalogDirectory }),
    openFolders: openFolders === true,
    ...(report ? { reportPath: report } : {}),
  };
}

export function duplicateMoveParameters({
  catalogDirectory, catalogDirectories, outputDirectory, configuredOutputDirectory, albumPaths,
}) {
  const output = outputDirectory.trim();
  return {
    ...(Array.isArray(catalogDirectories) && catalogDirectories.length > 0
      ? { jsonDirectories: [...catalogDirectories] }
      : { jsonDirectory: catalogDirectory }),
    ...(output !== configuredOutputDirectory.trim() ? { outputDirectory: output } : {}),
    duplicateQuarantinePaths: [...albumPaths],
    duplicateSelectionAction: "move",
  };
}

// Display only: the backend decides the real location, which is <output root>/removed-duplicates.
export function removedDuplicatesFolder(outputDirectory) {
  const root = outputDirectory.trim();
  if (!root) return "";
  return `${root.replace(/[\\/]+$/, "")}${root.includes("\\") ? "\\" : "/"}removed-duplicates`;
}

// Accept arrays or Sets: the review list passes Sets so hundreds of groups do not rescan every selection.
const contains = (items, value) => typeof items.has === "function" ? items.has(value) : items.includes(value);

export function selectedAlbumsInGroup(group, selected, moved) {
  return group.albums.filter((album) => contains(selected, album) && !contains(moved, album));
}

// Albums already moved out of the library still count against the keep-at-least-one rule of their group.
function markedAlbumCount(group, selected, moved) {
  return group.albums.filter((album) => contains(selected, album) || contains(moved, album)).length;
}

export function canSelectAlbum(group, album, selected, moved) {
  if (contains(moved, album)) return false;
  return contains(selected, album) || markedAlbumCount(group, selected, moved) < group.albums.length - 1;
}

export function toggleAlbumSelection(current, group, album, checked, moved) {
  if (!checked) return current.filter((path) => path !== album);
  if (current.includes(album) || !canSelectAlbum(group, album, current, moved)) return current;
  return [...current, album];
}

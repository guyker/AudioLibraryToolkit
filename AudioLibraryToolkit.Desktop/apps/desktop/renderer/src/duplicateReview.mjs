// Find is report-only. Review copies are a separate request built only from an explicit, confirmed selection.
// Building both from one function could make a plain Find re-send the albums checked in the previous report.
export function duplicateFindParameters({ libraryIds, reportPath, openFolders }) {
  const report = typeof reportPath === "string" ? reportPath.trim() : "";
  return {
    libraryIds: [...libraryIds],
    openFolders: openFolders === true,
    ...(report ? { reportPath: report } : {}),
  };
}

export function duplicateCopyParameters({
  libraryIds, outputDirectory, configuredOutputDirectory, albumPaths,
}) {
  const output = outputDirectory.trim();
  return {
    libraryIds: [...libraryIds],
    ...(output !== configuredOutputDirectory.trim() ? { outputDirectory: output } : {}),
    duplicateQuarantinePaths: [...albumPaths],
  };
}

// Display only: review copies go under the output root's quarantine folder.
export function duplicateReviewFolder(outputDirectory) {
  const root = outputDirectory.trim();
  if (!root) return "";
  return `${root.replace(/[\\/]+$/, "")}${root.includes("\\") ? "\\" : "/"}quarantine`;
}

// Accept arrays or Sets: the review list passes Sets so hundreds of groups do not rescan every selection.
const contains = (items, value) => typeof items.has === "function" ? items.has(value) : items.includes(value);

export function selectedAlbumsInGroup(group, selected) {
  return group.albums.filter((album) => contains(selected, album));
}

export function canSelectAlbum(group, album, selected = []) {
  if (!group.albums.includes(album)) return false;
  const selectedInGroup = selectedAlbumsInGroup(group, selected);
  return selectedInGroup.length < group.albums.length - 1 || selectedInGroup.includes(album);
}

export function toggleAlbumSelection(current, group, album, checked) {
  if (!checked) return current.filter((path) => path !== album);
  if (current.includes(album) || !canSelectAlbum(group, album, current)) return current;
  return [...current, album];
}

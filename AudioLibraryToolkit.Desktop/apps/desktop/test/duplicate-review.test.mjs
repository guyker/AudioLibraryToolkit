import { strict as assert } from "node:assert";
import { test } from "node:test";
import {
  canSelectAlbum,
  duplicateFindParameters,
  duplicateMoveParameters,
  removedDuplicatesFolder,
  selectedAlbumsInGroup,
  toggleAlbumSelection,
} from "../renderer/src/duplicateReview.mjs";

const group = { albums: ["D:\\Music\\A", "D:\\Music\\B", "D:\\Music\\C"] };
const [albumA, albumB, albumC] = group.albums;

test("a group move sends only that group's selection, excluding already moved albums", () => {
  const otherAlbum = "D:\\Music\\Other";
  const selected = [albumA, otherAlbum, albumB];
  const albumPaths = selectedAlbumsInGroup(group, selected, [albumB]);
  const request = duplicateMoveParameters({
    catalogDirectory: "C:\\catalog",
    outputDirectory: "C:\\out",
    configuredOutputDirectory: "C:\\out",
    albumPaths,
  });
  assert.deepEqual(request.duplicateQuarantinePaths, [albumA]);
  assert.deepEqual(selected, [albumA, otherAlbum, albumB]);
  assert.deepEqual(selectedAlbumsInGroup(group, [otherAlbum], []), []);
});

test("Find is report-only and never carries an album selection", () => {
  const request = duplicateFindParameters({
    catalogDirectory: "C:\\catalog",
    reportPath: "  C:\\out\\duplicates.json  ",
    openFolders: true,
  });
  assert.deepEqual(request, {
    jsonDirectory: "C:\\catalog",
    openFolders: true,
    reportPath: "C:\\out\\duplicates.json",
  });
  assert.equal("duplicateQuarantinePaths" in request, false);
  assert.equal("duplicateSelectionAction" in request, false);
});

test("Find omits a blank report path and only treats true as open-folders", () => {
  assert.deepEqual(
    duplicateFindParameters({ catalogDirectory: "C:\\catalog", reportPath: "   ", openFolders: "yes" }),
    { jsonDirectory: "C:\\catalog", openFolders: false });
  assert.deepEqual(
    duplicateFindParameters({ catalogDirectory: "C:\\catalog" }),
    { jsonDirectory: "C:\\catalog", openFolders: false });
});

test("Find and Move can target multiple selected catalog directories", () => {
  const directories = ["C:\\catalog\\A", "C:\\catalog\\D"];
  assert.deepEqual(duplicateFindParameters({
    catalogDirectory: directories[0],
    catalogDirectories: directories,
  }), {
    jsonDirectories: directories,
    openFolders: false,
  });
  assert.deepEqual(duplicateMoveParameters({
    catalogDirectory: directories[0],
    catalogDirectories: directories,
    outputDirectory: "C:\\out",
    configuredOutputDirectory: "C:\\out",
    albumPaths: [albumA],
  }), {
    jsonDirectories: directories,
    duplicateQuarantinePaths: [albumA],
    duplicateSelectionAction: "move",
  });
});

test("Move sends only the selected albums with an explicit move action", () => {
  const selected = [albumA];
  const request = duplicateMoveParameters({
    catalogDirectory: "C:\\catalog",
    outputDirectory: "  C:\\out ",
    configuredOutputDirectory: "C:\\out",
    albumPaths: selected,
  });
  assert.deepEqual(request, {
    jsonDirectory: "C:\\catalog",
    duplicateQuarantinePaths: [albumA],
    duplicateSelectionAction: "move",
  });
  assert.notEqual(request.duplicateQuarantinePaths, selected);
});

test("Move overrides the output root only when it differs from the configured one", () => {
  const request = duplicateMoveParameters({
    catalogDirectory: "C:\\catalog",
    outputDirectory: "E:\\other",
    configuredOutputDirectory: "C:\\out",
    albumPaths: [albumB],
  });
  assert.equal(request.outputDirectory, "E:\\other");
});

test("the removed-duplicates folder is shown inside the output root using its own separator", () => {
  assert.equal(removedDuplicatesFolder("C:\\out"), "C:\\out\\removed-duplicates");
  assert.equal(removedDuplicatesFolder("C:\\out\\"), "C:\\out\\removed-duplicates");
  assert.equal(removedDuplicatesFolder("/music/out/"), "/music/out/removed-duplicates");
  assert.equal(removedDuplicatesFolder("   "), "");
});

test("at least one album in a group stays unmarked", () => {
  assert.equal(canSelectAlbum(group, albumA, [], []), true);
  assert.equal(canSelectAlbum(group, albumC, [albumA], []), true);
  assert.equal(canSelectAlbum(group, albumC, [albumA, albumB], []), false);
  assert.equal(canSelectAlbum(group, albumA, [albumA, albumB], []), true, "a selected album can be unchecked");
});

test("selection rules give the same answers for Set and array lookups", () => {
  assert.equal(canSelectAlbum(group, albumC, new Set([albumA, albumB]), new Set()), false);
  assert.equal(canSelectAlbum(group, albumC, new Set([albumA]), new Set()), true);
  assert.equal(canSelectAlbum(group, albumB, new Set(), new Set([albumA])), true);
  assert.deepEqual(selectedAlbumsInGroup(group, new Set([albumA, albumB, "D:\\Music\\Other"]), new Set([albumB])),
    [albumA]);
});

test("albums already moved out of the library count as marked and cannot be selected again", () => {
  assert.equal(canSelectAlbum(group, albumA, [], [albumA]), false);
  assert.equal(canSelectAlbum(group, albumB, [], [albumA]), true);
  assert.equal(canSelectAlbum(group, albumC, [albumB], [albumA]), false);
});

test("toggling checks, unchecks and refuses to mark the last remaining album", () => {
  assert.deepEqual(toggleAlbumSelection([], group, albumA, true, []), [albumA]);
  assert.deepEqual(toggleAlbumSelection([albumA], group, albumA, true, []), [albumA]);
  assert.deepEqual(toggleAlbumSelection([albumA, albumB], group, albumA, false, []), [albumB]);
  assert.deepEqual(toggleAlbumSelection([albumA, albumB], group, albumC, true, []), [albumA, albumB]);
  assert.deepEqual(toggleAlbumSelection([albumB], group, albumC, true, [albumA]), [albumB]);
});

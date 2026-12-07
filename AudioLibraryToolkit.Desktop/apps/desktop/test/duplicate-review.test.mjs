import { strict as assert } from "node:assert";
import { test } from "node:test";
import {
  canSelectAlbum,
  duplicateCopyParameters,
  duplicateFindParameters,
  duplicateReviewFolder,
  selectedAlbumsInGroup,
  toggleAlbumSelection,
} from "../renderer/src/duplicateReview.mjs";

const group = { albums: ["D:\\Music\\A", "D:\\Music\\B", "D:\\Music\\C"] };
const [albumA, albumB, albumC] = group.albums;

test("a group copy sends only that group's explicit selection", () => {
  const otherAlbum = "D:\\Music\\Other";
  const selected = [albumA, otherAlbum, albumB];
  const albumPaths = selectedAlbumsInGroup(group, selected);
  const request = duplicateCopyParameters({
    libraryIds: ["catalog-A"],
    outputDirectory: "C:\\out",
    configuredOutputDirectory: "C:\\out",
    albumPaths,
  });
  assert.deepEqual(request.duplicateQuarantinePaths, [albumA, albumB]);
  assert.deepEqual(selected, [albumA, otherAlbum, albumB]);
  assert.deepEqual(selectedAlbumsInGroup(group, [otherAlbum]), []);
});

test("Find is report-only and never carries an album selection", () => {
  const request = duplicateFindParameters({
    libraryIds: ["catalog-A"],
    reportPath: "  C:\\out\\duplicates.json  ",
    openFolders: true,
  });
  assert.deepEqual(request, {
    libraryIds: ["catalog-A"],
    openFolders: true,
    reportPath: "C:\\out\\duplicates.json",
  });
  assert.equal("duplicateQuarantinePaths" in request, false);
  assert.equal("duplicateSelectionAction" in request, false);
});

test("Find omits a blank report path and only treats true as open-folders", () => {
  assert.deepEqual(
    duplicateFindParameters({ libraryIds: ["catalog-A"], reportPath: "   ", openFolders: "yes" }),
    { libraryIds: ["catalog-A"], openFolders: false });
  assert.deepEqual(
    duplicateFindParameters({ libraryIds: ["catalog-A"] }),
    { libraryIds: ["catalog-A"], openFolders: false });
});

test("Find and copy target the selected SQLite library IDs", () => {
  const libraryIds = ["catalog-A", "catalog-D"];
  assert.deepEqual(duplicateFindParameters({
    libraryIds,
  }), {
    libraryIds,
    openFolders: false,
  });
  assert.deepEqual(duplicateCopyParameters({
    libraryIds,
    outputDirectory: "C:\\out",
    configuredOutputDirectory: "C:\\out",
    albumPaths: [albumA],
  }), {
    libraryIds,
    duplicateQuarantinePaths: [albumA],
  });
});

test("copy sends only selected albums without the obsolete action parameter", () => {
  const selected = [albumA];
  const request = duplicateCopyParameters({
    libraryIds: ["catalog-A"],
    outputDirectory: "  C:\\out ",
    configuredOutputDirectory: "C:\\out",
    albumPaths: selected,
  });
  assert.deepEqual(request, {
    libraryIds: ["catalog-A"],
    duplicateQuarantinePaths: [albumA],
  });
  assert.equal("duplicateSelectionAction" in request, false);
  assert.notEqual(request.duplicateQuarantinePaths, selected);
});

test("copy overrides the output root only when it differs from the configured one", () => {
  const request = duplicateCopyParameters({
    libraryIds: ["catalog-A"],
    outputDirectory: "E:\\other",
    configuredOutputDirectory: "C:\\out",
    albumPaths: [albumB],
  });
  assert.equal(request.outputDirectory, "E:\\other");
});

test("the review-copy folder is shown inside the output root using its own separator", () => {
  assert.equal(duplicateReviewFolder("C:\\out"), "C:\\out\\quarantine");
  assert.equal(duplicateReviewFolder("C:\\out\\"), "C:\\out\\quarantine");
  assert.equal(duplicateReviewFolder("/music/out/"), "/music/out/quarantine");
  assert.equal(duplicateReviewFolder("   "), "");
});

test("selection requires at least one source album to remain in each group", () => {
  assert.equal(canSelectAlbum(group, albumA), true);
  assert.equal(canSelectAlbum(group, albumB, [albumA]), true);
  assert.equal(canSelectAlbum(group, albumC, [albumA, albumB]), false);
  assert.equal(canSelectAlbum(group, "D:\\Music\\Other"), false);
});

test("group selection accepts arrays and Sets and ignores albums outside the report group", () => {
  assert.deepEqual(selectedAlbumsInGroup(group, new Set([albumA, albumB, "D:\\Music\\Other"])), [albumA, albumB]);
  assert.deepEqual(selectedAlbumsInGroup(group, [albumC]), [albumC]);
});

test("toggling prevents copying the final remaining album and refuses paths outside the report", () => {
  assert.deepEqual(toggleAlbumSelection([], group, albumA, true), [albumA]);
  assert.deepEqual(toggleAlbumSelection([albumA], group, albumA, true), [albumA]);
  assert.deepEqual(toggleAlbumSelection([albumA, albumB], group, albumA, false), [albumB]);
  assert.deepEqual(toggleAlbumSelection([albumA, albumB], group, albumC, true), [albumA, albumB]);
  assert.deepEqual(toggleAlbumSelection([albumA], group, "D:\\Music\\Other", true), [albumA]);
});

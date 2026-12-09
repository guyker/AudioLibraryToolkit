import assert from "node:assert/strict";
import test from "node:test";
import { findSourcePathConflicts } from "../renderer/src/sourceSelection.mjs";

test("finds same Windows source roots across extended-path, case and trailing-separator variants", () => {
  const conflicts = findSourcePathConflicts([
    { name: "Parent", path: "\\\\?\\R:\\tmp\\24\\" },
    { name: "Alias", path: "r:/TMP/24" },
  ]);
  assert.equal(conflicts.length, 1);
  assert.equal(conflicts[0].kind, "same-path");
});

test("finds parent-child roots while respecting path-component boundaries", () => {
  const conflicts = findSourcePathConflicts([
    { name: "Parent", path: "R:\\tmp\\24" },
    { name: "Nested", path: "\\\\?\\R:\\tmp\\24\\flac" },
    { name: "Sibling", path: "R:\\tmp\\240\\flac" },
  ]);
  assert.equal(conflicts.length, 1);
  assert.equal(conflicts[0].kind, "nested");
  assert.equal(conflicts[0].parent.name, "Parent");
  assert.equal(conflicts[0].child.name, "Nested");
});

test("normalizes extended UNC roots and keeps POSIX path comparison case-sensitive", () => {
  const conflicts = findSourcePathConflicts([
    { name: "UNC root", path: "\\\\?\\UNC\\server\\share\\music" },
    { name: "UNC child", path: "\\\\server\\share\\music\\flac" },
    { name: "POSIX A", path: "/media/Music" },
    { name: "POSIX B", path: "/media/music" },
  ]);
  assert.equal(conflicts.length, 1);
  assert.equal(conflicts[0].kind, "nested");
  assert.equal(conflicts[0].parent.name, "UNC root");
  assert.equal(conflicts[0].child.name, "UNC child");
});

test("compares resolved aliases while keeping the user's paths for explanations", () => {
  const conflicts = findSourcePathConflicts([
    { path: "M:\\music", resolvedPath: "\\\\server\\media\\music" },
    { path: "\\\\server\\media\\music\\flac" },
  ]);
  assert.equal(conflicts.length, 1);
  assert.equal(conflicts[0].parent.path, "M:\\music");
});

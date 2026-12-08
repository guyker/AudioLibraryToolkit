import { strict as assert } from "node:assert";
import { test } from "node:test";
import {
  catalogCsvParameters,
  catalogFindingParameters,
  trackDuplicateParameters,
} from "../renderer/src/catalogOperations.mjs";

test("track duplicate requests require selected collections and a report path", () => {
  assert.deepEqual(trackDuplicateParameters({
    libraryIds: ["library-a", "library-b"],
    reportPath: " C:\\reports\\tracks.json ",
  }), {
    libraryIds: ["library-a", "library-b"],
    reportPath: "C:\\reports\\tracks.json",
  });
  assert.throws(() => trackDuplicateParameters({ libraryIds: [], reportPath: "report.json" }),
    /Select at least one/);
  assert.throws(() => trackDuplicateParameters({ libraryIds: ["library-a"], reportPath: " " }),
    /Choose a report file/);
});

test("catalog export requests validate and preserve format, groups and filters", () => {
  assert.deepEqual(catalogCsvParameters({ libraryIds: ["library-a"], outputDirectory: "  " }),
    {
      libraryIds: ["library-a"], format: "csv",
      fields: ["technical", "normalizedTags", "rawTags"], audioFormat: "all", findingCodes: [],
    });
  assert.deepEqual(catalogCsvParameters({
    libraryIds: ["library-a"], outputDirectory: " E:\\exports ", format: "json",
    fields: ["technical", "findings"], audioFormat: " FLAC ",
    findingCodes: "MISSING_TITLE, , BAD_DATE, MISSING_TITLE",
  }), {
    libraryIds: ["library-a"], format: "json", fields: ["technical", "findings"],
    audioFormat: "FLAC", findingCodes: ["MISSING_TITLE", "BAD_DATE"], outputDirectory: "E:\\exports",
  });
  assert.throws(() => catalogCsvParameters({ libraryIds: ["library-a"], format: "xml" }),
    /Choose CSV or JSON/);
  assert.throws(() => catalogCsvParameters({ libraryIds: ["library-a"], fields: ["unknown"] }),
    /valid, non-duplicate/);
});

test("catalog-guided repair requires both a collection and exact finding codes", () => {
  assert.deepEqual(catalogFindingParameters({}), {});
  assert.deepEqual(catalogFindingParameters({
    libraryId: " library-a ",
    findingCodes: "MISSING_TITLE, , MISSING_TITLE, BAD_DATE ",
  }), {
    catalogLibraryId: "library-a",
    catalogFindingCodes: ["MISSING_TITLE", "BAD_DATE"],
  });
  assert.throws(() => catalogFindingParameters({ findingCodes: "MISSING_TITLE" }),
    /Choose a catalog/);
  assert.throws(() => catalogFindingParameters({ libraryId: "library-a", findingCodes: " , " }),
    /at least one exact/);
});

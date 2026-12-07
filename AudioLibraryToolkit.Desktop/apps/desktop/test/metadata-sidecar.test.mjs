import { strict as assert } from "node:assert";
import { test } from "node:test";
import { archiveChoices, configuredArchiveFormat, describeArchive, describeSidecar, sidecarChoices, sidecarParameter } from "../renderer/src/metadataSidecar.mjs";

const config = (sidecars) => ({ MetadataSidecars: sidecars });

test("an untouched form follows Settings and sends nothing", () => {
  const configuration = config({ ConvertToFlac: "optional", Format: "json" });
  const { value, options } = sidecarChoices(configuration, "flac", "");
  assert.equal(value, "");
  assert.deepEqual(options.map((option) => option.label),
    ["None", "Binary (original FLAC blocks)", "JSON (readable) (from Settings)", "Both (binary and JSON)"]);
  assert.deepEqual(sidecarParameter(configuration, "flac", ""), {});
  assert.equal(describeSidecar(configuration, "flac", ""), "Metadata sidecars: JSON (from Settings)");
});

test("a disabled policy can be overridden for one run", () => {
  const configuration = config({});
  assert.equal(sidecarChoices(configuration, "mp3", "").options[0].label, "None (from Settings)");
  assert.deepEqual(sidecarParameter(configuration, "mp3", "binary"), { metadataSidecar: "binary" });
  assert.equal(describeSidecar(configuration, "mp3", "binary"), "Metadata sidecars: binary (this run only)");
});

test("a required policy does not offer none and drops a stale none choice", () => {
  const configuration = config({ ConvertToFlac: "required" });
  const { value, options } = sidecarChoices(configuration, "flac", "none");
  assert.equal(value, "");
  assert.ok(!options.some((option) => option.label.startsWith("None")));
  assert.deepEqual(sidecarParameter(configuration, "flac", "none"), {});
});

test("both formats can come from Settings or be chosen for one run", () => {
  const fromSettings = config({ ConvertToMp3: "required", Format: "both" });
  assert.equal(sidecarChoices(fromSettings, "mp3", "").options.at(-1).label, "Both (binary and JSON) (from Settings)");
  assert.equal(describeSidecar(fromSettings, "mp3", ""), "Metadata sidecars: binary and JSON (from Settings)");
  const runOnly = config({ ConvertToFlac: "optional" });
  assert.deepEqual(sidecarParameter(runOnly, "flac", "both"), { metadataSidecar: "both" });
  assert.equal(describeSidecar(runOnly, "flac", "both"), "Metadata sidecars: binary and JSON (this run only)");
});

test("without a loaded configuration only the Settings choice is offered", () => {
  assert.deepEqual(sidecarChoices(null, "flac", "json").options, [{ value: "", label: "As configured in Settings" }]);
  assert.deepEqual(sidecarParameter(null, "flac", "json"), {});
});

const scan = (value) => ({ Scan: { ScanFlacMetadataArchives: value } });

test("the catalog archive defaults from Settings and legacy booleans map to none or binary", () => {
  assert.equal(configuredArchiveFormat(scan(true)), "binary");
  assert.equal(configuredArchiveFormat(scan(false)), "none");
  assert.equal(configuredArchiveFormat(scan("both")), "both");
  assert.equal(configuredArchiveFormat(null), "none");
  assert.deepEqual(archiveChoices(scan("json")).map((choice) => choice.label),
    ["None", "Binary (original FLAC blocks)", "JSON (readable) (from Settings)", "Both (binary and JSON)"]);
});

test("a catalog archive choice other than Settings applies to one run", () => {
  assert.equal(describeArchive(scan("none"), "none"), "Original FLAC metadata archive: none (from Settings)");
  assert.equal(describeArchive(scan("none"), "both"),
    "Original FLAC metadata archive: binary and JSON (this run only)");
});
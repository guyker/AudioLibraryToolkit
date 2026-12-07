import { strict as assert } from "node:assert";
import { test } from "node:test";
import {
  buildConfigurationPatch,
  checkConfigurationUpgrade,
  complexConfigurationKeys,
  configurationEditorState,
  restoreConfigurationGroup,
} from "../renderer/src/configurationEditor.mjs";
import { configuredLibraries, configuredLibraryPath } from "../renderer/src/libraries.mjs";

function backendDefaults() {
  return {
    OutDirectory: "",
    LogLevel: 2,
    MediaDirectoryList: [{ mediaPath: "D:\\Music", isActive: true }],
    CatalogExtensions: [".flac", ".mp3"],
    FLACSettings: { SampleRate: 44100 },
    MetadataSidecars: { Format: "json" },
  };
}

test("a fresh snapshot fills every JSON editor, so an untouched state sends nothing", () => {
  const configuration = backendDefaults();
  const { draft, text } = configurationEditorState(configuration);
  assert.deepEqual(Object.keys(text).sort(), [...complexConfigurationKeys].filter((key) => key in draft).sort());
  for (const key of Object.keys(text)) assert.deepEqual(JSON.parse(text[key]), configuration[key]);
  assert.deepEqual(buildConfigurationPatch(configuration, draft, text), {});
});

test("changing one scalar after Create sends only that key and never nulls the JSON editors", () => {
  const configuration = backendDefaults();
  const { draft, text } = configurationEditorState(configuration);
  assert.deepEqual(buildConfigurationPatch(configuration, { ...draft, LogLevel: 3 }, text), { LogLevel: 3 });
});

test("only an edited JSON editor is sent; reformatting alone is not an edit", () => {
  const configuration = backendDefaults();
  const { draft, text } = configurationEditorState(configuration);
  assert.deepEqual(
    buildConfigurationPatch(configuration, draft, { ...text, CatalogExtensions: "[\".flac\"]" }),
    { CatalogExtensions: [".flac"] },
  );
  assert.deepEqual(
    buildConfigurationPatch(configuration, draft, {
      ...text, MediaDirectoryList: JSON.stringify(configuration.MediaDirectoryList),
    }),
    {},
  );
});

test("each snapshot rebuilds the JSON text, so another file's values never carry over", () => {
  const previous = configurationEditorState({ ...backendDefaults(), CatalogExtensions: [".ogg"] });
  const created = backendDefaults();
  const next = configurationEditorState(created);
  assert.notEqual(next.text.CatalogExtensions, previous.text.CatalogExtensions);
  assert.deepEqual(buildConfigurationPatch(created, next.draft, next.text), {});
});

test("invalid JSON in an editor throws, so nothing is sent", () => {
  const configuration = backendDefaults();
  const { draft, text } = configurationEditorState(configuration);
  assert.throws(
    () => buildConfigurationPatch(configuration, draft, { ...text, CatalogExtensions: "[" }),
    SyntaxError,
  );
});

test("grouped snapshots produce nested patches and keep unknown library fields", () => {
  const configuration = {
    Version: "1.10.0",
    Library: { OutDirectory: "out", MediaDirectoryList: [
      { mediaPath: "A", mediaName: "First", isActive: true, custom: 7 },
      { mediaPath: "B", mediaName: "Second", isActive: false },
    ] },
    Tools: { FFmpeg: { Flac: { BitsPerSample: 16, ExtraEncoderOptions: { lpc_type: 2 } } } },
  };
  const { draft, text } = configurationEditorState(configuration);
  assert.deepEqual(buildConfigurationPatch(configuration, draft, text), {});
  const rows = draft.MediaDirectoryList.map((row) => ({ ...row, isActive: true }));
  const patch = buildConfigurationPatch(configuration, {
    ...draft, MediaDirectoryList: rows, "Tools.FFmpeg.Flac.BitsPerSample": 24,
  }, { ...text, "Tools.FFmpeg.Flac.ExtraEncoderOptions": "{}" });
  assert.deepEqual(patch, {
    Library: { MediaDirectoryList: rows },
    Tools: { FFmpeg: { Flac: { BitsPerSample: 24, ExtraEncoderOptions: {} } } },
  });
  assert.equal(patch.Library.MediaDirectoryList[0].custom, 7);
});

test("restoring one page resets its values and JSON drafts but preserves other unsaved pages", () => {
  const configuration = {
    Library: { OutDirectory: "out", MediaDirectoryList: [{ mediaPath: "A", isActive: true }] },
    Scan: { ScanTier: "analysis", CatalogExtensions: [".flac"] },
    Tools: { FFmpeg: { Flac: { BitsPerSample: 24, ExtraEncoderOptions: { lpc_type: 2 } } } },
  };
  const state = configurationEditorState(configuration);
  state.draft.OutDirectory = "unsaved-output";
  state.text.CatalogExtensions = "["; // An invalid draft on another page must not block this reset.
  const restored = restoreConfigurationGroup("FLAC output", state, {
    Tools: { FFmpeg: { Flac: { BitsPerSample: 16, ExtraEncoderOptions: {} } } },
  });
  assert.equal(restored.draft["Tools.FFmpeg.Flac.BitsPerSample"], 16);
  assert.deepEqual(JSON.parse(restored.text["Tools.FFmpeg.Flac.ExtraEncoderOptions"]), {});
  assert.equal(restored.draft.OutDirectory, "unsaved-output");
  assert.equal(restored.text.CatalogExtensions, "[");
  assert.equal(state.draft["Tools.FFmpeg.Flac.BitsPerSample"], 24);
  assert.throws(() => restoreConfigurationGroup("FLAC output", state, {}), /did not provide a default/);
  assert.throws(() => restoreConfigurationGroup("missing", state, {}), /Unknown settings page/);
});

test("restoring libraries clears only draft paths and produces an explicit empty-list patch", () => {
  const configuration = { Library: { OutDirectory: "out", MediaDirectoryList: [{ mediaPath: "A" }] } };
  const defaults = { Library: { OutDirectory: "", MediaDirectoryList: [] } };
  const restored = restoreConfigurationGroup("Library & paths", configurationEditorState(configuration), defaults);
  assert.deepEqual(buildConfigurationPatch(configuration, restored.draft, restored.text),
    { Library: { OutDirectory: "", MediaDirectoryList: [] } });
  restored.draft.MediaDirectoryList.push({ mediaPath: "B" });
  assert.deepEqual(defaults.Library.MediaDirectoryList, []);
  assert.equal(configuration.Library.MediaDirectoryList[0].mediaPath, "A");
});

test("configured source selection rejects inactive or ad-hoc paths and handles empty libraries", () => {
  const libraries = configuredLibraries([
    { mediaPath: "A", isActive: false }, { mediaPath: "B" }, { mediaPath: "C", isActive: true },
  ]);
  assert.equal(configuredLibraryPath(libraries, "C"), "C");
  assert.equal(configuredLibraryPath(libraries, "A"), "B");
  assert.equal(configuredLibraryPath(libraries, "unconfigured"), "B");
  assert.equal(configuredLibraryPath([{ mediaPath: "A", isActive: false }], "A"), "");
  assert.equal(configuredLibraryPath([{ mediaPath: "" }]), "");
  assert.equal(configuredLibraryPath([]), "");
});

test("upgrade writes only after a matching check and confirmation; refreshes from the saved snapshot", async () => {
  const loaded = { path: "user.json", revision: "old" };
  const snapshot = { ...loaded, revision: "new", configuration: { Version: "1.1.0" } };
  const status = { ...loaded, installedVersion: "1.0.0", targetVersion: "1.1.0", needsMigration: true };
  const revisions = [];
  const bridge = {
    checkConfigurationUpgrade: async () => status,
    migrateConfiguration: async (revision) => { revisions.push(revision); return snapshot; },
  };
  assert.match((await checkConfigurationUpgrade(bridge, loaded, () => false)).message, /No changes made/);
  await assert.rejects(checkConfigurationUpgrade(bridge, { ...loaded, revision: "stale" }, assert.fail), /Reload/);
  await assert.rejects(checkConfigurationUpgrade(bridge, { ...loaded, path: "other.json" }, assert.fail), /Reload/);
  status.needsMigration = false;
  assert.match((await checkConfigurationUpgrade(bridge, loaded, assert.fail)).message, /up to date/);
  assert.deepEqual(revisions, []);
  status.needsMigration = true;
  const saved = await checkConfigurationUpgrade(bridge, loaded, (prompt) => {
    assert.match(prompt, /user\.json\.bak/);
    return true;
  });
  assert.deepEqual(saved.snapshot, snapshot);
  assert.deepEqual(revisions, ["old"]);
});

test("upgrade can migrate a configuration whose invalid legacy snapshot cannot be loaded", async () => {
  const snapshot = { path: "legacy.json", revision: "new", configuration: { Version: "1.1.0" } };
  const status = { path: "legacy.json", revision: "raw-revision", installedVersion: "1.0.0",
    targetVersion: "1.1.0", needsMigration: true };
  const revisions = [];
  const bridge = {
    checkConfigurationUpgrade: async () => status,
    migrateConfiguration: async (revision) => { revisions.push(revision); return snapshot; },
  };
  const result = await checkConfigurationUpgrade(bridge, null, (prompt) => {
    assert.match(prompt, /legacy\.json\.bak/);
    return true;
  });
  assert.equal(result.snapshot, snapshot);
  assert.deepEqual(revisions, ["raw-revision"]);
});

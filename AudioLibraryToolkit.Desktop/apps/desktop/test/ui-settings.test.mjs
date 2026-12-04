import test from "node:test";
import assert from "node:assert/strict";
import { defaultDesktopSettings, normalizeDesktopSettings, updatePauseScope } from "../desktop/ui-settings.mjs";

test("existing settings without a pause policy retain their paths and default to album", () => {
  const legacy = { backendPath: "worker", configPath: "config", outputDirectory: "output", custom: true };
  assert.deepEqual(normalizeDesktopSettings(legacy),
    { ...legacy, libraryPath: "", pauseScope: "album" });
});

test("saved track policy survives the settings JSON round trip and invalid policies fail", () => {
  const settings = { ...defaultDesktopSettings, pauseScope: "item" };
  assert.deepEqual(normalizeDesktopSettings(JSON.parse(JSON.stringify(settings))), settings);
  assert.throws(() => normalizeDesktopSettings({ ...settings, pauseScope: "immediate" }), /Pause policy/);
});

test("updating the Library work policy changes only that saved Desktop preference", () => {
  const saved = { ...defaultDesktopSettings, backendPath: "worker", configPath: "config",
    outputDirectory: "output", libraryPath: "library" };
  assert.deepEqual(updatePauseScope(saved, "item"), { ...saved, pauseScope: "item" });
  assert.throws(() => updatePauseScope(saved, "immediate"), /Pause policy/);
});

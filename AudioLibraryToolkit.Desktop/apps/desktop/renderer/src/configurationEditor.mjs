import { configurationGroups } from "./configurationFields.mjs";

const fieldGroups = {
  "Library & paths": "Library", Scanning: "Scan", Conversion: "Conversion", "Lossy output": "Conversion",
  Repair: "Repair", Duplicates: "Duplicates", Performance: "Performance", Logging: "Logging",
};
export const configurationPaths = Object.fromEntries(Object.entries(configurationGroups).flatMap(
  ([group, keys]) => keys.map((key) => [key, key.startsWith("Tools.") ? key : `${fieldGroups[group]}.${key}`]),
));

function atPath(configuration, path) {
  return path.split(".").reduce((value, key) =>
    value !== null && typeof value === "object" ? value[key] : undefined, configuration);
}

export function configurationValue(configuration, key) {
  return atPath(configuration, configurationPaths[key] ?? key) ?? configuration[key];
}

// Keys whose values are edited as JSON text instead of a scalar control.
export const complexConfigurationKeys = new Set([
  "CatalogExtensions", "MetadataSidecars", "Tools.FFmpeg.Flac.ExtraEncoderOptions",
  "Tools.FFmpeg.Flac.Sources.ExtraFormats", "Tools.FFmpeg.Mp3.ExtraEncoderOptions", "Presets",
]);

// Every loaded, created or saved snapshot must go through this one function so the draft and the JSON
// text editors always describe the same file. Initialising them separately left the text empty after
// "Create with backend defaults" and turned a later save into a patch with null for the complex keys.
export function configurationEditorState(configuration) {
  const draft = {};
  const text = {};
  for (const key of Object.keys(configurationPaths)) {
    const value = configurationValue(configuration, key);
    if (value !== undefined) draft[key] = value;
  }
  // Older backends still return flat snapshots; keep their editable scalars compatible.
  for (const [key, value] of Object.entries(configuration)) {
    if (!["Library", "Scan", "Conversion", "Repair", "Duplicates", "Performance", "Logging", "Tools",
      "ExtraAudioQualityMetrics", "FLACSettings", "DatabaseFileName"].includes(key)) draft[key] = value;
  }
  for (const key of complexConfigurationKeys) {
    if (key in draft) text[key] = JSON.stringify(draft[key], null, 2);
  }
  return { draft, text };
}

export function restoreConfigurationGroup(group, state, defaults) {
  if (!Object.hasOwn(configurationGroups, group)) throw new Error(`Unknown settings page: ${group}`);
  const draft = { ...state.draft };
  const text = { ...state.text };
  for (const key of configurationGroups[group]) {
    if (!(key in draft)) continue;
    const value = configurationValue(defaults, key);
    if (value === undefined) throw new Error(`The selected backend did not provide a default for ${key}.`);
    draft[key] = structuredClone(value);
    if (complexConfigurationKeys.has(key)) text[key] = JSON.stringify(value, null, 2);
  }
  return { draft, text };
}

// Only keys that differ from the snapshot are sent, so the backend keeps everything else byte for byte.
// Invalid JSON in a text editor throws and nothing is sent.
export function buildConfigurationPatch(snapshotConfiguration, draft, text) {
  const patch = {};
  for (const key of Object.keys(draft)) {
    const value = complexConfigurationKeys.has(key) ? JSON.parse(text[key] ?? "null") : draft[key];
    if (JSON.stringify(value) !== JSON.stringify(configurationValue(snapshotConfiguration, key))) {
      const path = key in snapshotConfiguration ? key : (configurationPaths[key] ?? key);
      const parts = path.split(".");
      let parent = patch;
      for (const part of parts.slice(0, -1)) parent = parent[part] ??= {};
      parent[parts.at(-1)] = value;
    }
  }
  return patch;
}

export async function checkConfigurationUpgrade(bridge, loaded, confirm) {
  const check = await bridge.checkConfigurationUpgrade();
  if (loaded && (check.path !== loaded.path || check.revision !== loaded.revision))
    throw new Error("The configuration changed. Reload it before checking again.");
  if (!check.needsMigration)
    return { message: `Configuration is up to date (${check.targetVersion}).` };
  const description = `Configuration update: ${check.installedVersion} to ${check.targetVersion}.`;
  if (!confirm(`${description}\n\nMigrate ${check.path} now? Existing settings are kept. ` +
      `The previous file will be saved to ${check.path}.bak.`))
    return { message: `${description} No changes made.` };
  const snapshot = await bridge.migrateConfiguration(check.revision);
  return { snapshot, message: `Migrated to ${snapshot.configuration.Version}. Backup: ${snapshot.path}.bak` };
}

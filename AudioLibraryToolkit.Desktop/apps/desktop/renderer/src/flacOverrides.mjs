import { configurationValue } from "./configurationEditor.mjs";
import { configurationSections, fieldLabel } from "./configurationFields.mjs";

const prefix = "Tools.FFmpeg.Flac.";

// The FLAC settings a conversion run may override, grouped like the settings tabs. Sidecars are one per-run choice
// on the form itself (metadataSidecar.mjs), so they have no section here.
export const flacSessionSections = [
  ...configurationSections["FLAC output"].filter((section) => section.keys.length > 0),
  configurationSections.FFmpeg.find((section) => section.title === "FLAC resampler"),
].map((section) => ({ title: section.title, keys: section.keys }));

function canonical(value) {
  if (Array.isArray(value)) return `[${value.map(canonical).join(",")}]`;
  if (value !== null && typeof value === "object") {
    return `{${Object.keys(value).sort().map((key) => `${JSON.stringify(key)}:${canonical(value[key])}`).join(",")}}`;
  }
  return JSON.stringify(value);
}

function formatValue(value) {
  if (typeof value === "boolean") return value ? "on" : "off";
  return typeof value === "object" ? JSON.stringify(value) : String(value);
}

// `values` and `text` hold only what the user edited for this run, keyed like the settings page. Everything else
// follows the saved configuration, so a settings change made meanwhile is never hidden by stale copies.
// Returns the nested partial `Tools.FFmpeg.Flac` object to send (only values that differ from the saved
// configuration), the changes for display, and the problems that must be fixed before the run can start.
export function buildFlacOverrides(configuration, values, text) {
  const overrides = {};
  const changes = [];
  const errors = [];
  for (const key of new Set([...Object.keys(values), ...Object.keys(text)])) {
    if (!key.startsWith(prefix)) continue;
    let value = values[key];
    if (key in text) {
      try {
        value = JSON.parse(text[key]);
      } catch {
        errors.push(`${fieldLabel(key)} is not valid JSON.`);
        continue;
      }
    }
    if (typeof value === "string" && value.trim() !== "" && typeof configurationValue(configuration, key) === "number") {
      value = Number(value);
    }
    if (value === "" || (typeof value === "number" && !Number.isFinite(value))) {
      errors.push(`${fieldLabel(key)} needs a value.`);
      continue;
    }
    if (canonical(value) === canonical(configurationValue(configuration, key))) continue;
    const parts = key.slice(prefix.length).split(".");
    let parent = overrides;
    for (const part of parts.slice(0, -1)) parent = parent[part] ??= {};
    parent[parts.at(-1)] = value;
    changes.push({ key, value });
  }
  return { overrides, changes, errors };
}

export function describeFlacOverrides(changes) {
  return changes.map(({ key, value }) => `${fieldLabel(key)}: ${formatValue(value)}`);
}

// What a control shows: the edited value, otherwise the saved one.
export function flacSessionValue(configuration, values, key) {
  return key in values ? values[key] : configurationValue(configuration, key);
}

export function flacSessionText(configuration, text, key) {
  if (key in text) return text[key];
  const value = configurationValue(configuration, key);
  return value === undefined ? "" : JSON.stringify(value, null, 2);
}

// Conversion.Presets from the backend configuration, applied to the conversion form. The form always sends
// explicit values, so a preset replaces the form fields it covers and resets the others to configured defaults.

const targets = new Set(["flac", "mp3", "opus", "aac"]);
const lossy = new Set(["mp3", "opus", "aac"]);

/** Form option keys a preset controls; editing one by hand turns the selection back to "Custom". */
export const presetOptionKeys = new Set([
  "target", "mp3Quality", "opusBitrate", "aacBitrate", "maxArtworkSize", "replayGain", "lossySources", "downmixToStereo",
]);

/** Valid presets from a Conversion.Presets object, in configuration order. */
export function conversionPresets(value) {
  if (!value || typeof value !== "object" || Array.isArray(value)) return [];
  return Object.entries(value)
    .filter(([, preset]) => preset && typeof preset === "object" && targets.has(preset.Target))
    .map(([name, preset]) => ({ name, ...preset }));
}

/** Form options for a preset; values it does not set come from `defaults` (the configured defaults). */
export function presetFormOptions(preset, defaults) {
  const target = preset.Target;
  const options = {
    target,
    mp3Quality: defaults.mp3Quality,
    opusBitrate: defaults.opusBitrate,
    aacBitrate: defaults.aacBitrate,
    maxArtworkSize: defaults.maxArtworkSize,
    replayGain: defaults.replayGain,
    lossySources: defaults.lossySources,
    downmixToStereo: false,
  };
  if (target === "mp3" && Number.isInteger(preset.Mp3Quality)) options.mp3Quality = preset.Mp3Quality;
  if (target === "opus" && Number.isInteger(preset.BitrateKbps)) options.opusBitrate = preset.BitrateKbps;
  if (target === "aac" && Number.isInteger(preset.BitrateKbps)) options.aacBitrate = preset.BitrateKbps;
  if (target === "mp3" && Number.isInteger(preset.MaxArtworkSize)) options.maxArtworkSize = preset.MaxArtworkSize;
  if (lossy.has(target)) {
    if (["off", "track", "album"].includes(preset.ReplayGain)) options.replayGain = preset.ReplayGain;
    if (["skip", "copy", "transcode"].includes(preset.LossySources)) options.lossySources = preset.LossySources;
    options.downmixToStereo = preset.DownmixToStereo === true;
  }
  return options;
}

/** One-line summary of what a preset sets, for the selector's help text. */
export function describePreset(preset) {
  const parts = [{ flac: "FLAC", mp3: "MP3", opus: "Opus", aac: "AAC" }[preset.Target]];
  if (Number.isInteger(preset.Mp3Quality)) parts.push(`VBR quality ${preset.Mp3Quality}`);
  if (Number.isInteger(preset.BitrateKbps)) parts.push(`${preset.BitrateKbps} kbit/s`);
  if (Number.isInteger(preset.MaxArtworkSize) && preset.MaxArtworkSize > 0) parts.push(`artwork ${preset.MaxArtworkSize} px`);
  if (preset.DownmixToStereo === true) parts.push("stereo downmix");
  if (preset.ReplayGain && preset.ReplayGain !== "off") parts.push(`${preset.ReplayGain} ReplayGain`);
  if (preset.LossySources) parts.push(`lossy sources: ${preset.LossySources}`);
  return parts.join(", ");
}

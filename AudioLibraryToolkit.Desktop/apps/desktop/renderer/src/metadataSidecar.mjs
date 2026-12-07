import { configurationValue } from "./configurationEditor.mjs";

const targetKeys = { flac: "ConvertToFlac", mp3: "ConvertToMp3", opus: "ConvertToOpus", aac: "ConvertToAac" };
const formatLabels = { none: "None", binary: "Binary (original FLAC blocks)", json: "JSON (readable)" };

// The sidecar policy the saved configuration applies to `target`. Omitted policies are "disabled" and an omitted
// format is "binary", matching the backend defaults. Returns null when no configuration is loaded.
export function configuredSidecar(configuration, target) {
  if (!configuration) return null;
  const settings = configurationValue(configuration, "MetadataSidecars");
  const block = settings !== null && typeof settings === "object" ? settings : {};
  const policy = ["disabled", "optional", "required"].includes(block[targetKeys[target]])
    ? block[targetKeys[target]] : "disabled";
  const format = block.Format === "json" ? "json" : "binary";
  return { policy, format, effective: policy === "disabled" ? "none" : format };
}

// The per-run choices for the Convert form. `choice` is the user's run-only selection; "" follows Settings.
// The Settings-derived option is labelled so the user can see what an untouched form will do. A required policy
// cannot be turned off, so "none" is not offered then.
export function sidecarChoices(configuration, target, choice) {
  const configured = configuredSidecar(configuration, target);
  if (!configured) {
    return { value: "", configured: null, options: [{ value: "", label: "As configured in Settings" }] };
  }
  const options = ["none", "binary", "json"]
    .filter((format) => !(format === "none" && configured.policy === "required"))
    .map((format) => ({
      value: format === configured.effective ? "" : format,
      label: format === configured.effective ? `${formatLabels[format]} (from Settings)` : formatLabels[format],
    }));
  const valid = options.some((option) => option.value === choice);
  return { value: valid ? choice : "", configured, options };
}

// The worker parameter for the run: present only when the user chose something other than Settings.
export function sidecarParameter(configuration, target, choice) {
  const { value } = sidecarChoices(configuration, target, choice);
  return value ? { metadataSidecar: value } : {};
}

// One confirmation line describing the sidecar outcome of the run.
export function describeSidecar(configuration, target, choice) {
  const { value, configured } = sidecarChoices(configuration, target, choice);
  if (!configured) return "Metadata sidecars: as configured in Settings";
  const format = value || configured.effective;
  const name = format === "none" ? "none" : format === "json" ? "JSON" : "binary";
  return `Metadata sidecars: ${name}${value ? " (this run only)" : " (from Settings)"}`;
}

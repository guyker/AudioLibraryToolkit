import { configurationValue } from "./configurationEditor.mjs";

const targetKeys = { flac: "ConvertToFlac", mp3: "ConvertToMp3", opus: "ConvertToOpus", aac: "ConvertToAac" };
const formatLabels = {
  none: "None", binary: "Binary (original FLAC blocks)", json: "JSON (readable)", both: "Both (binary and JSON)",
};
const formatNames = { none: "none", binary: "binary", json: "JSON", both: "binary and JSON" };

// The sidecar policy the saved configuration applies to `target`. Omitted policies are "disabled" and an omitted
// format is "binary", matching the backend defaults. Returns null when no configuration is loaded.
export function configuredSidecar(configuration, target) {
  if (!configuration) return null;
  const settings = configurationValue(configuration, "MetadataSidecars");
  const block = settings !== null && typeof settings === "object" ? settings : {};
  const policy = ["disabled", "optional", "required"].includes(block[targetKeys[target]])
    ? block[targetKeys[target]] : "disabled";
  const format = ["json", "both"].includes(block.Format) ? block.Format : "binary";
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
  const options = ["none", "binary", "json", "both"]
    .filter((format) => !(format === "none" && configured.policy === "required"))
    .map((format) => ({
      value: format === configured.effective ? "" : format,
      label: format === configured.effective ? `${formatLabels[format]} (from Settings)` : formatLabels[format],
    }));
  const valid = options.some((option) => option.value === choice);
  return { value: valid ? choice : "", configured, options };
}

// The original FLAC metadata archive format the saved configuration gives catalog runs. Legacy boolean values
// mean none/binary. Returns "none" when no configuration is loaded.
export function configuredArchiveFormat(configuration) {
  const value = configuration ? configurationValue(configuration, "ScanFlacMetadataArchives") : null;
  if (value === true) return "binary";
  return ["binary", "json", "both"].includes(value) ? value : "none";
}

// The per-run choices for the catalog archive select, labelling the Settings default.
export function archiveChoices(configuration) {
  const configured = configuredArchiveFormat(configuration);
  return ["none", "binary", "json", "both"].map((format) => ({
    value: format,
    label: format === configured ? `${formatLabels[format]} (from Settings)` : formatLabels[format],
  }));
}

// One confirmation line describing the archive outcome of a catalog run.
export function describeArchive(configuration, choice) {
  const configured = configuredArchiveFormat(configuration);
  const format = ["none", "binary", "json", "both"].includes(choice) ? choice : configured;
  return `Original FLAC metadata archive: ${formatNames[format]}` +
    (format === configured ? " (from Settings)" : " (this run only)");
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
  const name = formatNames[format];
  return `Metadata sidecars: ${name}${value ? " (this run only)" : " (from Settings)"}`;
}

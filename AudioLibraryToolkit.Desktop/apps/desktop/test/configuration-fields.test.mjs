import { strict as assert } from "node:assert";
import { test } from "node:test";
import { buildConfigurationPatch, complexConfigurationKeys, configurationEditorState } from "../renderer/src/configurationEditor.mjs";
import { configurationFields, configurationGroups } from "../renderer/src/configurationFields.mjs";

// The backend's editable settings (config.default.json without Version). A new backend setting must be added
// here and to the Settings pages with help text, which is what this list guards.
const backendSettings = [
  "OutDirectory", "MediaDirectoryList", "Incremental", "ScanFlacMetadataArchives", "ScanTier",
  "CatalogExtensions", "MetadataSidecars", "TagIssueResolution", "ParallelJobs", "ContinueOnError", "Playlists", "LossySources", "ReplayGain", "SplitCueSheets", "Presets", "RepairCategories",
  "MinMatchingTracksForDuplicate", "SizeMatchPercentageThreshold", "DuplicateDurationToleranceSeconds",
  "DuplicateFuzzyNames", "DuplicateStripEditionText", "DuplicatePartialMatches", "DuplicatePartialMinCoverage",
  "UseAsyncMetadataReads", "MetadataScanMaxThreads", "DecodeWorkers",
  "AlbumsSplitThreshold", "JsonBatchTargetBytes", "RecursionDirectorySearchDepth", "LogLevel",
  "Tools.FFmpeg.Executable", "Tools.FFmpeg.Flac.SampleRateMode", "Tools.FFmpeg.Flac.SampleRateHz",
  "Tools.FFmpeg.Flac.BitDepthMode", "Tools.FFmpeg.Flac.BitsPerSample",
  "Tools.FFmpeg.Flac.Channels.Downmix", "Tools.FFmpeg.Flac.Channels.MatrixEncoding",
  "Tools.FFmpeg.Flac.Channels.CenterMixLevel", "Tools.FFmpeg.Flac.Channels.SurroundMixLevel",
  "Tools.FFmpeg.Flac.Channels.LfeMixLevel", "Tools.FFmpeg.Flac.Channels.AssumeLayout",
  "Tools.FFmpeg.Flac.CompressionLevel", "Tools.FFmpeg.Flac.Encoder.FrameSize",
  "Tools.FFmpeg.Flac.ExtraEncoderOptions", "Tools.FFmpeg.Flac.ExistingFlac",
  "Tools.FFmpeg.Flac.Sources.ExtraFormats", "Tools.FFmpeg.Flac.Sources.LossySources",
  "Tools.FFmpeg.Flac.Sources.Hdcd", "Tools.FFmpeg.Flac.Sources.RemovePreEmphasis",
  "Tools.FFmpeg.Flac.Sources.DsdSampleRateHz", "Tools.FFmpeg.Flac.Sources.DsdGainDb",
  "Tools.FFmpeg.Flac.Sources.DsdLowPassHz",
  "Tools.FFmpeg.Flac.Tags.NormalizeKeys", "Tools.FFmpeg.Flac.Tags.EncoderTag", "Tools.FFmpeg.Flac.Tags.ReplayGain",
  "Tools.FFmpeg.Flac.Cue", "Tools.FFmpeg.Flac.Artwork.MaxSize", "Tools.FFmpeg.Flac.Artwork.JpegQuality",
  "Tools.FFmpeg.Flac.Artwork.FrontCoverOnly", "Tools.FFmpeg.Flac.Artwork.EmbedFolderArt",
  "Tools.FFmpeg.Mp3.SampleRateHz", "Tools.FFmpeg.Mp3.FallbackSampleRateHz",
  "Tools.FFmpeg.Mp3.VbrQuality", "Tools.FFmpeg.Mp3.MaxArtworkSize", "Tools.FFmpeg.Mp3.ArtworkJpegQuality",
  "Tools.FFmpeg.Mp3.ExtraEncoderOptions",
  "Tools.FFmpeg.Opus.BitrateKbps", "Tools.FFmpeg.Opus.Vbr", "Tools.FFmpeg.Opus.CompressionLevel",
  "Tools.FFmpeg.Aac.BitrateKbps", "Tools.FFmpeg.Aac.SampleRateHz", "Tools.FFmpeg.Aac.FallbackSampleRateHz",
  "Tools.FFmpeg.Analysis.SilenceThresholdDbfs",
  "Tools.FFmpeg.Analysis.TruePeak", "Tools.FFmpeg.Probe.SizeBytes",
  "Tools.FFmpeg.Probe.AnalyzeDurationMicroseconds",
  ...["Flac", "Mp3", "Opus", "Aac"].flatMap((format) => [
    "Engine", "DitherMethod", "FilterSize", "PhaseShift", "LinearInterpolation", "ExactRational", "Cutoff", "Precision",
  ].map((field) => `Tools.FFmpeg.${format}.Resampler.${field}`)),
];

test("every backend setting appears on exactly one Settings tab", () => {
  const shown = Object.values(configurationGroups).flat();
  assert.deepEqual([...shown].sort(), [...backendSettings].sort());
  assert.equal(new Set(shown).size, shown.length);
  assert.ok(!shown.includes("Version"), "Version changes only through configuration migration");
});

test("every setting has a control and a help text that explains it", () => {
  assert.deepEqual(Object.keys(configurationFields).sort(), [...backendSettings].sort());
  for (const [key, field] of Object.entries(configurationFields)) {
    assert.ok(field.help.length >= 40, `${key} needs a real help text`);
  }
});

test("JSON editors are exactly the keys the editor state turns into text", () => {
  const jsonKeys = Object.entries(configurationFields)
    .filter(([, field]) => field.control === "json").map(([key]) => key);
  assert.deepEqual(jsonKeys.sort(), [...complexConfigurationKeys].sort());
});

test("enumerated settings offer only values the backend accepts", () => {
  const values = (key) => configurationFields[key].options.map((option) => option.value);
  assert.deepEqual(values("ScanTier"), ["catalog", "integrity", "analysis"]);
  assert.deepEqual(values("TagIssueResolution"), ["ask", "auto"]);
  const sidecars = Object.fromEntries(configurationFields.MetadataSidecars.members
    .map((member) => [member.key, member.options.map((option) => option.value)]));
  assert.deepEqual(sidecars.Format, ["binary", "json", "both"]);
  for (const key of ["ConvertToFlac", "ConvertToMp3", "ConvertToOpus", "ConvertToAac"])
    assert.deepEqual(sidecars[key], ["disabled", "optional", "required"]);
});

test("repair categories offer fix only where the backend can fix", () => {
  const { members } = configurationFields.RepairCategories;
  assert.deepEqual(members.map((member) => member.key), ["metadata", "integrity", "container", "decode"]);
  const options = Object.fromEntries(members.map((member) => [member.key, member.options.map((o) => o.value)]));
  assert.deepEqual(options.metadata, ["off", "detect", "fix"]);
  assert.deepEqual(options.integrity, ["off", "detect", "fix"]);
  assert.deepEqual(options.container, ["off", "detect"]);
  assert.deepEqual(options.decode, ["off", "detect"]);
  for (const member of members) assert.ok(member.help.length >= 40, `${member.key} needs help text`);
});

test("editing one repair category sends the whole object in its original key order", () => {
  const configuration = {
    LogLevel: 1,
    RepairCategories: { metadata: "fix", integrity: "off", container: "off", decode: "off" },
  };
  const { draft, text } = configurationEditorState(configuration);
  assert.deepEqual(buildConfigurationPatch(configuration, draft, text), {});
  const edited = { ...draft, RepairCategories: { ...draft.RepairCategories, container: "detect" } };
  const patch = buildConfigurationPatch(configuration, edited, text);
  assert.deepEqual(patch, {
    RepairCategories: { metadata: "fix", integrity: "off", container: "detect", decode: "off" },
  });
  assert.deepEqual(Object.keys(patch.RepairCategories), ["metadata", "integrity", "container", "decode"]);
});

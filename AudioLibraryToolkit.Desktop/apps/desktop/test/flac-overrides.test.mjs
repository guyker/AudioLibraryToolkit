import { strict as assert } from "node:assert";
import { test } from "node:test";
import { configurationSections, configurationFields, fieldLabel } from "../renderer/src/configurationFields.mjs";
import {
  buildFlacOverrides, describeFlacOverrides, flacSessionSections, flacSessionText, flacSessionValue,
} from "../renderer/src/flacOverrides.mjs";

const saved = {
  Tools: {
    FFmpeg: {
      Flac: {
        SampleRateHz: 44100,
        BitsPerSample: 16,
        Channels: { Downmix: "keep", CenterMixLevel: 0.707 },
        ExtraEncoderOptions: { lpc_type: 2, a: 1 },
        Sources: { ExtraFormats: [".aif", ".w64"], Hdcd: false },
        Resampler: { DitherMethod: "triangular" },
      },
    },
  },
};
const key = (name) => `Tools.FFmpeg.Flac.${name}`;

test("only values that differ from the saved configuration are sent, nested like the configuration", () => {
  const result = buildFlacOverrides(saved, {
    [key("SampleRateHz")]: 44100,
    [key("BitsPerSample")]: 24,
    [key("Channels.Downmix")]: "stereo",
    [key("Sources.Hdcd")]: false,
    [key("Resampler.DitherMethod")]: "none",
  }, {});
  assert.deepEqual(result.errors, []);
  assert.deepEqual(result.overrides, {
    BitsPerSample: 24,
    Channels: { Downmix: "stereo" },
    Resampler: { DitherMethod: "none" },
  });
  assert.deepEqual(result.changes.map((change) => change.key),
    [key("BitsPerSample"), key("Channels.Downmix"), key("Resampler.DitherMethod")]);
});

test("nothing is sent while the form matches the saved settings, even after editing back", () => {
  const result = buildFlacOverrides(saved, { [key("BitsPerSample")]: 16 }, {
    [key("ExtraEncoderOptions")]: '{ "a": 1, "lpc_type": 2 }',
    [key("Sources.ExtraFormats")]: '[".aif",".w64"]',
  });
  assert.deepEqual(result, { overrides: {}, changes: [], errors: [] });
});

test("JSON settings are parsed and compared by value", () => {
  const result = buildFlacOverrides(saved, {}, {
    [key("ExtraEncoderOptions")]: '{"lpc_type": 3}',
    [key("Sources.ExtraFormats")]: '[".aif"]',
  });
  assert.deepEqual(result.overrides, {
    ExtraEncoderOptions: { lpc_type: 3 },
    Sources: { ExtraFormats: [".aif"] },
  });
});

test("a number retyped after clearing the field is sent as a number", () => {
  const result = buildFlacOverrides(saved, { [key("SampleRateHz")]: "48000" }, {});
  assert.deepEqual(result.overrides, { SampleRateHz: 48000 });
});

test("invalid JSON or a missing value blocks the run instead of being sent", () => {
  const result = buildFlacOverrides(saved, { [key("SampleRateHz")]: Number.NaN, [key("Channels.AssumeLayout")]: "" }, {
    [key("ExtraEncoderOptions")]: "{",
  });
  assert.deepEqual(result.overrides, {});
  assert.deepEqual(result.errors, [
    "Sample rate (Hz) needs a value.",
    "Assume layout needs a value.",
    "Extra encoder options is not valid JSON.",
  ]);
});

test("controls show the edited value first and the saved value otherwise", () => {
  assert.equal(flacSessionValue(saved, {}, key("BitsPerSample")), 16);
  assert.equal(flacSessionValue(saved, { [key("BitsPerSample")]: 24 }, key("BitsPerSample")), 24);
  assert.equal(flacSessionValue(saved, {}, key("Encoder.FrameSize")), undefined);
  assert.equal(flacSessionText(saved, {}, key("Encoder.FrameSize")), "");
  assert.equal(flacSessionText(saved, {}, key("Sources.ExtraFormats")), JSON.stringify([".aif", ".w64"], null, 2));
  assert.equal(flacSessionText(saved, { [key("Sources.ExtraFormats")]: "[" }, key("Sources.ExtraFormats")), "[");
});

test("changes are described with readable names and values", () => {
  const { changes } = buildFlacOverrides(saved, {
    [key("Sources.Hdcd")]: true, [key("Channels.Downmix")]: "stereo",
  }, { [key("Sources.ExtraFormats")]: '[".tta"]' });
  assert.deepEqual(describeFlacOverrides(changes), [
    "Decode HDCD: on",
    "Downmix: stereo",
    'Additional lossless source formats: [".tta"]',
  ]);
});

test("the session form offers every FLAC output setting plus the FLAC resampler, each at most once", () => {
  const keys = flacSessionSections.flatMap((section) => section.keys);
  assert.equal(new Set(keys).size, keys.length);
  for (const required of [key("SampleRateMode"), key("CompressionLevel"), key("Cue"), key("Artwork.MaxSize"),
    key("Tags.ReplayGain"), key("Sources.LossySources"), key("Resampler.Engine"), key("Encoder.FrameSize")]) {
    assert.ok(keys.includes(required), `${required} is missing from the session form`);
  }
  assert.ok(keys.every((name) => name.startsWith("Tools.FFmpeg.Flac.")));
  assert.ok(keys.every((name) => name in configurationFields));
  const tabKeys = Object.values(configurationSections).flatMap((sections) => sections.flatMap((section) => section.keys));
  assert.ok(keys.every((name) => tabKeys.includes(name)), "session settings must also exist on a Settings tab");
});

test("setting names read as labels with their units", () => {
  assert.equal(fieldLabel(key("SampleRateHz")), "Sample rate (Hz)");
  assert.equal(fieldLabel(key("Sources.Hdcd")), "Decode HDCD");
  assert.equal(fieldLabel(key("Sources.DsdGainDb")), "DSD gain (dB)");
  assert.equal(fieldLabel("Tools.FFmpeg.Opus.BitrateKbps"), "Bitrate (kbit/s)");
  assert.equal(fieldLabel("OutDirectory"), "Output folder");
});

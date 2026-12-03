import test from "node:test";
import assert from "node:assert/strict";
import { conversionPresets, describePreset, presetFormOptions } from "../renderer/src/conversionPresets.mjs";

const defaults = { mp3Quality: 0, opusBitrate: 160, aacBitrate: 256, maxArtworkSize: 0, replayGain: "off", lossySources: "skip" };

test("presets keep configuration order and ignore entries without a known target", () => {
  const presets = conversionPresets({
    "b-opus": { Target: "opus", BitrateKbps: 96 },
    broken: { Target: "wav" },
    "a-mp3": { Target: "mp3" },
  });
  assert.deepEqual(presets.map((preset) => preset.name), ["b-opus", "a-mp3"]);
  assert.deepEqual(conversionPresets(undefined), []);
  assert.deepEqual(conversionPresets([]), []);
});

test("a preset sets its own values and resets the rest of the form to configured defaults", () => {
  const [mp3] = conversionPresets({
    portable: { Target: "mp3", Mp3Quality: 2, MaxArtworkSize: 600, DownmixToStereo: true, ReplayGain: "album" },
  });
  assert.deepEqual(presetFormOptions(mp3, { ...defaults, replayGain: "track" }), {
    target: "mp3", mp3Quality: 2, opusBitrate: 160, aacBitrate: 256, maxArtworkSize: 600,
    replayGain: "album", lossySources: "skip", downmixToStereo: true,
  });
  assert.equal(describePreset(mp3), "MP3, VBR quality 2, artwork 600 px, stereo downmix, album ReplayGain");

  const [aac] = conversionPresets({ apple: { Target: "aac", BitrateKbps: 192 } });
  const options = presetFormOptions(aac, { ...defaults, replayGain: "track" });
  assert.equal(options.aacBitrate, 192);
  assert.equal(options.replayGain, "track");
  assert.equal(options.downmixToStereo, false);
});

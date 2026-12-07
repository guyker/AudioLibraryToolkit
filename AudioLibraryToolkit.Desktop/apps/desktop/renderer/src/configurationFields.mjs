// Every editable backend setting: where it is shown, which control edits it and the help text users see.
// The backend validates all values again, so the allowed options here only prevent known rejections.
// `Version` is deliberately absent: only configuration migration may change it.

const off = { value: "off", label: "Off - skip this check" };
const detect = { value: "detect", label: "Detect only - report findings" };
const fix = { value: "fix", label: "Detect and fix" };

// A settings tab is a list of sections. A section may have a title, a short note and a link to another tab.
// Keys starting with `Tools.` are stored under that path; every other key lives under the tab's own prefix.
const flac = (key) => `Tools.FFmpeg.Flac.${key}`;
const resamplerKeys = (format) => ["Engine", "DitherMethod", "FilterSize", "PhaseShift", "LinearInterpolation",
  "ExactRational", "Cutoff", "Precision"].map((key) => `Tools.FFmpeg.${format}.Resampler.${key}`);

export const configurationSections = {
  "Library & paths": [{ keys: ["OutDirectory", "MediaDirectoryList"] }],
  Scanning: [
    { title: "Scan defaults", keys: ["Incremental", "ScanFlacMetadataArchives", "ScanTier", "CatalogExtensions"] },
    { title: "Large libraries", keys: ["AlbumsSplitThreshold", "JsonBatchTargetBytes", "RecursionDirectorySearchDepth"] },
    { title: "Audio analysis", note: "Used by the analysis scan depth.",
      keys: ["Tools.FFmpeg.Analysis.SilenceThresholdDbfs", "Tools.FFmpeg.Analysis.TruePeak"] },
  ],
  Conversion: [
    { title: "Run behaviour", note: "These apply to every output format. Format-specific settings are on the " +
      "FLAC output, Lossy output and FFmpeg tabs.", keys: ["ParallelJobs", "ContinueOnError", "Playlists"] },
    { title: "Metadata sidecars", keys: ["MetadataSidecars"] },
    { title: "Presets", keys: ["Presets"] },
  ],
  "FLAC output": [
    { title: "Sample rate", note: "Resampler quality and dither are set on the FFmpeg tab.",
      link: { tab: "FFmpeg", label: "Open FFmpeg settings" },
      keys: [flac("SampleRateMode"), flac("SampleRateHz")] },
    { title: "Bit depth", keys: [flac("BitDepthMode"), flac("BitsPerSample")] },
    { title: "Channels", keys: ["Downmix", "MatrixEncoding", "CenterMixLevel", "SurroundMixLevel", "LfeMixLevel",
      "AssumeLayout"].map((key) => flac(`Channels.${key}`)) },
    { title: "Encoder", keys: [flac("CompressionLevel"), flac("Encoder.FrameSize"), flac("ExtraEncoderOptions")] },
    { title: "Existing FLAC files", keys: [flac("ExistingFlac")] },
    { title: "Sources and decoding", keys: ["Sources.ExtraFormats", "Sources.LossySources", "Sources.Hdcd",
      "Sources.RemovePreEmphasis", "Sources.DsdSampleRateHz", "Sources.DsdGainDb", "Sources.DsdLowPassHz"].map(flac) },
    { title: "Tags", keys: ["Tags.NormalizeKeys", "Tags.EncoderTag", "Tags.ReplayGain"].map(flac) },
    { title: "Cue sheets", keys: [flac("Cue")] },
    { title: "Artwork", keys: ["Artwork.MaxSize", "Artwork.JpegQuality", "Artwork.FrontCoverOnly",
      "Artwork.EmbedFolderArt"].map(flac) },
    { title: "Sidecars", note: "Original FLAC metadata files written next to converted audio are configured once " +
      "for all formats.", link: { tab: "Conversion", label: "Open Conversion settings" }, keys: [] },
  ],
  "Lossy output": [
    { title: "Lossy conversions", note: "Shared by MP3, Opus and AAC.",
      keys: ["LossySources", "ReplayGain", "SplitCueSheets", "TagIssueResolution"] },
    { title: "MP3", keys: ["SampleRateHz", "FallbackSampleRateHz", "VbrQuality", "MaxArtworkSize",
      "ArtworkJpegQuality", "ExtraEncoderOptions"].map((key) => `Tools.FFmpeg.Mp3.${key}`) },
    { title: "Opus", keys: ["BitrateKbps", "Vbr", "CompressionLevel"].map((key) => `Tools.FFmpeg.Opus.${key}`) },
    { title: "AAC", keys: ["BitrateKbps", "SampleRateHz", "FallbackSampleRateHz"].map((key) => `Tools.FFmpeg.Aac.${key}`) },
  ],
  FFmpeg: [
    { title: "Program", keys: ["Tools.FFmpeg.Executable"] },
    { title: "Metadata probe", keys: ["Tools.FFmpeg.Probe.SizeBytes", "Tools.FFmpeg.Probe.AnalyzeDurationMicroseconds"] },
    { title: "FLAC resampler", keys: resamplerKeys("Flac") },
    { title: "MP3 resampler", keys: resamplerKeys("Mp3") },
    { title: "Opus resampler", keys: resamplerKeys("Opus") },
    { title: "AAC resampler", keys: resamplerKeys("Aac") },
  ],
  Repair: [{ keys: ["RepairCategories"] }],
  Duplicates: [{ keys: [
    "MinMatchingTracksForDuplicate", "SizeMatchPercentageThreshold",
    "DuplicateDurationToleranceSeconds", "DuplicateFuzzyNames",
    "DuplicateStripEditionText", "DuplicatePartialMatches", "DuplicatePartialMinCoverage",
  ] }],
  Performance: [{ keys: ["UseAsyncMetadataReads", "MetadataScanMaxThreads", "DecodeWorkers"] }],
  Logging: [{ keys: ["LogLevel"] }],
};

export const configurationGroups = Object.fromEntries(Object.entries(configurationSections)
  .map(([tab, sections]) => [tab, sections.flatMap((section) => section.keys)]));

export const configurationFields = {
  OutDirectory: {
    label: "Output folder",
    control: "text",
    help: "Folder where the toolkit writes everything it generates: converted audio, scan and duplicate reports, " +
      "repair output and catalog databases. Required before any operation that produces output. Source libraries " +
      "are never written to, so choose a folder outside every library.",
  },
  MediaDirectoryList: {
    label: "Source libraries",
    control: "libraries",
    help: "Edit every configured source library: name, folder and active state. The source selector lists all " +
      "entries; enabled entries start checked for a run. Disabled entries can still be selected temporarily " +
      "in Convert audio or Catalog library without saving. Blank names use the folder name. " +
      "Saving changes configuration only, never the source folders. List comments are lost on replacement.",
  },

  Incremental: {
    control: "boolean",
    help: "On: a scan reuses stored records for files whose path, size and modification time are unchanged and " +
      "whose saved data covers the requested extraction groups, so only new, changed or insufficiently covered files are read again. Off: " +
      "every file is read again, which is slower. Keep this on for routine updates. Use Re-read unchanged files " +
      "in Catalog library for a one-run refresh when you suspect stale data, without changing this default.",
  },
  ScanFlacMetadataArchives: {
    control: "select",
    options: [
      { value: "none", label: "none - no archive" },
      { value: "binary", label: "binary - byte-exact .flac-metadata, restorable" },
      { value: "json", label: "json - readable .flac-metadata.json" },
      { value: "both", label: "both - binary and json" },
    ],
    help: "Default for catalog runs: also save each FLAC file's original metadata to an archive in the output " +
      "folder. binary keeps a byte-exact copy that can restore the metadata exactly; json writes a readable " +
      "description containing the exact archive; both writes the two. These archives preserve metadata, not audio " +
      "samples, and are separate from catalog JSON exports. Adds output files and scan time. A single run can override it.",
  },
  ScanTier: {
    control: "select",
    options: [
      { value: "catalog", label: "catalog - tags and audio properties" },
      { value: "integrity", label: "integrity - also decode every file" },
      { value: "analysis", label: "analysis - integrity plus signal measurements" },
    ],
    help: "Default scan depth. catalog reads tags and audio properties (fastest). integrity also decodes every file " +
      "completely to find corruption (much slower). analysis adds signal measurements (slowest). A single scan " +
      "can override it. Stored results can be reused when they cover all requested extraction groups. " +
      "Choose Re-read unchanged files in Catalog library to force a fresh check of unchanged files.",
  },
  CatalogExtensions: {
    control: "json",
    help: "File extensions a scan accepts: a JSON array of unique extensions that start with a dot. Supported: " +
      ".flac .mp3 .m4a .mp4 .ogg .oga .opus .wv .ape .wav .aif .aiff. At least one is required. Default " +
      "[\".flac\", \".mp3\"]. Other formats are catalogued from their tags only; repair supports FLAC and MP3. " +
      "Saving replaces the whole list.",
  },

  MetadataSidecars: {
    control: "modes",
    help: "Keeps the original FLAC metadata next to converted files. Each output format has a policy: disabled, " +
      "optional or required. Optional and required write sidecars by default; a run may turn optional sidecars " +
      "off, never required ones. Without a sidecar, a conversion that would lose metadata the output cannot " +
      "carry stops instead. A conversion run can choose another format for that run only. Affects conversions only.",
    members: [
      {
        key: "Format",
        label: "Format",
        options: [
          { value: "binary", label: "Binary - exact .flac-metadata file" },
          { value: "json", label: "JSON - readable .flac-metadata.json" },
          { value: "both", label: "Both - binary and JSON files" },
        ],
        help: "Which sidecar files are written: the exact binary .flac-metadata archive, the readable " +
          ".flac-metadata.json (which also holds the exact archive), or both. Default: binary.",
      },
      ...[["ConvertToFlac", "FLAC output"], ["ConvertToMp3", "MP3 output"], ["ConvertToOpus", "Opus output"],
        ["ConvertToAac", "AAC output"]].map(([key, label]) => ({
        key,
        label,
        options: [
          { value: "disabled", label: "Disabled - no sidecars" },
          { value: "optional", label: "Optional - write; a run may turn off" },
          { value: "required", label: "Required - always write" },
        ],
        help: `Sidecar policy for ${label}. Disabled writes none unless a run chooses a format; optional writes ` +
          "them by default and a run may turn them off; required always writes them. Default: disabled.",
      })),
    ],
  },
  TagIssueResolution: {
    control: "select",
    options: [
      { value: "ask", label: "ask - stop unless you choose" },
      { value: "auto", label: "auto - apply the recommended fix" },
    ],
    help: "What happens when an MP3 conversion finds tags that can be handled in more than one way and no choice " +
      "was made for that issue. ask: the toolkit menu prompts, and a conversion without an explicit choice stops " +
      "before writing anything. auto: the recommended fix is applied and recorded in conversion-audit.json. " +
      "Choices made in the conversion form take precedence.",
  },
  ParallelJobs: {
    control: "number", min: 0, max: 16, step: 1,
    help: "How many audio files a conversion encodes at the same time. 0 (default) is automatic: the number of " +
      "hardware threads, at most 8. 1 converts one file at a time. Each file is still verified before it is " +
      "installed; a conversion can choose a different value for one run.",
  },
  ContinueOnError: {
    control: "boolean",
    help: "Off (default): a conversion stops at the first file that cannot be converted and keeps the incomplete " +
      "output for inspection. On: the failed file is recorded in conversion-audit.json and the remaining files are " +
      "still converted; the run still reports failure so the missing outputs are not overlooked. Missing or unreadable folders always stop.",
  },
  Playlists: {
    control: "boolean",
    help: "On: each output folder that receives converted audio also gets a playlist named after the folder " +
      "(<folder>.m3u8, UTF-8) listing its tracks in file-name order. Tracks that fail are left out. Off (default): " +
      "no playlists are written. A conversion can choose differently for one run.",
  },
  LossySources: {
    control: "select",
    options: [
      { value: "skip", label: "skip - leave lossy sources out" },
      { value: "copy", label: "copy - copy lossy sources unchanged" },
      { value: "transcode", label: "transcode - re-encode lossy sources" },
    ],
    help: "What an MP3, Opus or AAC conversion does with lossy source audio such as AAC, MP3, Ogg Vorbis or Opus. skip " +
      "(default): it is left out and listed in conversion-audit.json. copy: it is copied unchanged so the album " +
      "stays complete. transcode: it is re-encoded to the output format, which loses some further quality; files " +
      "already in that format are copied instead. Lossless sources are always converted. A conversion can choose " +
      "differently for one run.",
  },
  ReplayGain: {
    control: "select",
    options: [
      { value: "off", label: "off - copy source ReplayGain tags" },
      { value: "track", label: "track - measure each track" },
      { value: "album", label: "album - measure each track and its folder" },
    ],
    help: "Loudness tags written to converted MP3, Opus and AAC files, measured from the source audio (ReplayGain " +
      "2.0, -18 LUFS reference; Opus files get the equivalent R128 gain tags). off (default): source ReplayGain tags are copied as they are. track: each file gets " +
      "track gain and peak. album: each file also gets album gain and peak for its source folder. Measured tags " +
      "replace copied source gain tags in the output only; source files stay unchanged. Updating keeps " +
      "up-to-date files unchanged; replace all outputs to retag them. " +
      "A conversion can choose differently for one run.",
  },
  SplitCueSheets: {
    control: "boolean",
    help: "On: an MP3, Opus or AAC conversion cuts a single-file album (one audio file plus a .cue sheet that " +
      "names it) into one file per track, named '01 - Title', tagged from the cue sheet and listed in the folder " +
      "playlist; the .cue file is not copied. Sheets that cannot be read are reported and the album is converted " +
      "as one file. Off (default): the image is converted as one file and the .cue is copied. FLAC conversions " +
      "never split. A conversion can choose differently for one run.",
  },
  Presets: {
    control: "json",
    help: "Named conversion settings you can pick in the conversion form or with convert --preset (JSON object of " +
      "name -> settings). Each preset needs Target (\"flac\", \"mp3\", \"opus\" or \"aac\") and may set Mp3Quality " +
      "(0-9, MP3), BitrateKbps (Opus 6-510, AAC 32-512), MaxArtworkSize (0 or 64-8192, MP3), DownmixToStereo, " +
      "ReplayGain and LossySources (lossy targets). A preset fills only the settings a run does not choose itself. " +
      "Names use letters, digits, '-', '_' and '.'. An empty object removes all presets.",
  },
  RepairCategories: {
    control: "modes",
    help: "Which checks \"Validate and repair\" (menu option 7) runs by default. Each category is off, detect only " +
      "or detect and fix. A single repair run can override each one.",
    members: [
      {
        key: "metadata",
        label: "Metadata",
        options: [off, detect, fix],
        help: "Tag and metadata checks of FLAC and MP3 files. Fixes write a corrected copy to the output folder " +
          "and keep the audio bytes unchanged. Default: detect and fix.",
      },
      {
        key: "integrity",
        label: "Audio / stream integrity",
        options: [off, detect, fix],
        help: "Structure checks of the audio stream: junk before or after the audio, truncated final frames, " +
          "FLAC header disagreements, MP3 frame and header problems. Fixes change file bytes but never decoded " +
          "audio: a repaired copy is installed only after its exact edits are identified and a strict decode " +
          "matches the original audio. Otherwise the file is left unchanged and flagged for manual review. " +
          "Default: off.",
      },
      {
        key: "container",
        label: "Format / container",
        options: [off, detect],
        help: "Checks that the file extension matches the real content (for example an MP3 named .flac) and that " +
          "the file is not empty. Detect only: files are never renamed or re-wrapped automatically, so there is " +
          "no fix option. Default: off.",
      },
      {
        key: "decode",
        label: "Strict full decode",
        options: [off, detect],
        help: "Decodes every file completely with strict error checking to find errors that structure checks " +
          "cannot see, and compares FLAC audio with its stored MD5. Detect only: repairing a decode error would " +
          "change the audio, so there is no fix option. Slow and CPU-heavy. Default: off.",
      },
    ],
  },

  MinMatchingTracksForDuplicate: {
    control: "number", min: 1, step: 1,
    help: "Minimum number of matching tracks before two albums are reported as duplicates. 1 (default) accepts a " +
      "single shared track; raise it to avoid false matches between albums that merely share a title.",
  },
  SizeMatchPercentageThreshold: {
    control: "number", min: 0, step: 1,
    help: "Allowed difference in track length, as a percentage of the longer track, for two tracks to count as " +
      "the same (default 1). The tolerance actually used is the larger of this and " +
      "DuplicateDurationToleranceSeconds.",
  },
  DuplicateDurationToleranceSeconds: {
    control: "number", min: 0, step: "any",
    help: "Minimum allowed difference in track length, in seconds; decimals are allowed (default 2). It protects " +
      "short tracks from being compared too strictly. The larger of this and the percentage tolerance applies.",
  },
  DuplicateFuzzyNames: {
    control: "boolean",
    help: "Also match albums whose names are similar but not identical when the artists match. Finds spelling " +
      "variants, but can add false candidates. Default: off.",
  },
  DuplicateStripEditionText: {
    control: "boolean",
    help: "Ignore edition text such as (Remastered) or [Deluxe Edition] when comparing album names, so different " +
      "editions of one album can match. Default: off.",
  },
  DuplicatePartialMatches: {
    control: "boolean",
    help: "Also report albums whose track lists only partly overlap, such as a single-disc edition of a larger " +
      "set. The minimum coverage setting decides how much overlap is required. Default: off.",
  },
  DuplicatePartialMinCoverage: {
    control: "number", min: 1, max: 100, step: 1,
    help: "Used only when partial matches are on. Minimum matched percentage of the larger album, from 1 to 100 " +
      "(default 80). Lower values find looser overlaps and more false candidates.",
  },

  UseAsyncMetadataReads: {
    control: "boolean",
    help: "Read tags from several files of one album in parallel while scanning. Faster on multi-core computers " +
      "and fast disks. Turn it off to read sequentially if parallel reads overload a slow or network drive. " +
      "Default: on.",
  },
  MetadataScanMaxThreads: {
    control: "number", min: 0, step: 1,
    help: "Maximum parallel tag readers per album, and the cap for comparing duplicate candidates. 0 (default) is " +
      "automatic: the number of hardware threads, or 4 when unknown. Raise it for fast storage, lower it to reduce " +
      "load. Parallel scan reads also require the asynchronous reads setting.",
  },
  DecodeWorkers: {
    control: "number", min: 0, step: 1,
    help: "Maximum files fully decoded at the same time by the integrity and analysis scan depths. 0 (default) is " +
      "automatic: one worker on a single-core computer, otherwise up to 4 and at most half the hardware threads. " +
      "Decoding is CPU and disk heavy; raise it only on strong hardware.",
  },
  AlbumsSplitThreshold: {
    control: "number", min: 1, step: 1,
    help: "Maximum number of albums in one metadata JSON batch (greater than 0, default 2000). Large libraries are " +
      "written as several files; lower it for smaller files and less memory per batch.",
  },
  JsonBatchTargetBytes: {
    control: "number", min: 0, step: 1,
    help: "Optional hard size limit, in bytes, for each metadata JSON output. 0 (default) disables it. When " +
      "positive, an album that would exceed the limit is split into track fragments.",
  },
  RecursionDirectorySearchDepth: {
    control: "number", min: 0, step: 1,
    help: "How many folder levels below the library root a scan enters (folders directly in the root are level 1; " +
      "default 10). Deeper folders are skipped, logged and counted, and their files are not catalogued.",
  },

  LogLevel: {
    control: "number", min: 0, max: 6, step: 1,
    help: "Detail written to the session log file: 0 trace, 1 debug, 2 info, 3 warning, 4 error, 5 critical, " +
      "6 off (default 1). Lower numbers log more and make larger files. Console output stays concise, and a " +
      "command-line log level overrides this.",
  },
};

const select = (values, help) => ({
  control: "select", options: values.map((value) => ({ value, label: value })), help,
});
Object.assign(configurationFields, {
  "Tools.FFmpeg.Analysis.TruePeak": {
    control: "boolean",
    help: "Enable EBU R128 inter-sample true-peak analysis (default on). Turning it off avoids that expensive " +
      "measurement, without skipping integrity checks or per-channel sample peaks. Cached analysis is refreshed.",
  },
  "Tools.FFmpeg.Probe.SizeBytes": {
    control: "number", min: 32, max: 2147483647, step: 1,
    help: "Maximum bytes examined by FFmpeg-library metadata probes (default 10 MiB). Too small a value can " +
      "make technical properties unavailable and block conversion. Strict repair proof uses its own policy.",
  },
  "Tools.FFmpeg.Probe.AnalyzeDurationMicroseconds": {
    control: "number", min: 0, max: 2147483647, step: 1,
    help: "Metadata-probe analysis budget in microseconds (default 5000000, five seconds). 0 lets FFmpeg " +
      "choose its default. This does not disable full decoding or integrity verification.",
  },
  "Tools.FFmpeg.Executable": {
    label: "FFmpeg executable",
    control: "text",
    help: "Use bundled, or an absolute FFmpeg executable path. No PATH lookup. An external override is warned " +
      "and checked for encoder/progress capabilities before any conversion output is created.",
  },
  "Tools.FFmpeg.Flac.SampleRateMode": {
    control: "select",
    options: [
      { value: "fixed", label: "fixed - convert every file to the rate below" },
      { value: "keep", label: "keep - keep each file's own rate" },
      { value: "cap", label: "cap - keep the rate, but never above the rate below" },
      { value: "family", label: "family - stay in the 44.1 kHz or 48 kHz family" },
    ],
    help: "How the FLAC output sample rate is chosen. fixed (default): every file is resampled to the sample rate " +
      "setting. keep: the source rate is preserved. cap: the source rate is preserved unless it is higher than the " +
      "setting, which then becomes the limit. family: the file stays in its 44.1 kHz or 48 kHz family and gets the " +
      "highest rate of that family not above the setting; sources outside both families keep their rate.",
  },
  "Tools.FFmpeg.Flac.SampleRateHz": {
    label: "Sample rate (Hz)",
    control: "number", min: 8000, max: 655350, step: 1,
    help: "The rate in Hz that the sample-rate mode works from (default 44100). fixed: the exact output rate. " +
      "cap and family: the highest rate allowed. keep: not used. A different output rate resamples the audio; " +
      "verification checks the final rate before the file is installed. The channel count is preserved.",
  },
  "Tools.FFmpeg.Flac.BitDepthMode": {
    control: "select",
    options: [
      { value: "fixed", label: "fixed - convert every file to the depth below" },
      { value: "keep", label: "keep - keep 16/24-bit sources" },
      { value: "cap", label: "cap - keep the depth, but never above the depth below" },
    ],
    help: "How the FLAC output bit depth is chosen. fixed (default): every file is written at the bit depth " +
      "setting. keep: 16- and 24-bit sources keep their depth; 32-bit and floating-point sources become 24-bit. " +
      "cap: the source depth is kept unless it is above the setting. Reducing the depth applies the dither " +
      "method of the FLAC resampler.",
  },
  "Tools.FFmpeg.Flac.BitsPerSample": {
    label: "Bit depth",
    ...select(["16", "24"],
      "The depth that the bit-depth mode works from: 16 (default) or 24 bits. fixed: the exact output depth. " +
      "cap: the highest depth allowed. keep: not used. Increasing the depth cannot recover precision that the " +
      "source does not contain."),
  },
  "Tools.FFmpeg.Flac.Channels.Downmix": {
    control: "select",
    options: [
      { value: "keep", label: "keep - keep the source channel layout" },
      { value: "stereo", label: "stereo - fold multichannel audio down to stereo" },
    ],
    help: "keep (default): every file keeps its channels. stereo: files with more than two channels are mixed " +
      "down to stereo using the mix levels below; mono and stereo files are unchanged.",
  },
  "Tools.FFmpeg.Flac.Channels.MatrixEncoding": {
    control: "select",
    options: [
      { value: "none", label: "none - plain stereo downmix" },
      { value: "dolby", label: "dolby - Dolby Surround matrix" },
      { value: "dplii", label: "dplii - Dolby Pro Logic II matrix" },
    ],
    help: "Only used when the downmix is stereo. none (default): a plain mix. dolby or dplii: the surround " +
      "channels are matrix-encoded into the stereo pair so a surround decoder can recover them.",
  },
  "Tools.FFmpeg.Flac.Channels.CenterMixLevel": {
    control: "number", min: 0, max: 1, step: "any",
    help: "Gain of the centre channel in a stereo downmix, from 0 to 1 (default 0.707107, -3 dB). Only used when " +
      "the downmix is stereo.",
  },
  "Tools.FFmpeg.Flac.Channels.SurroundMixLevel": {
    control: "number", min: 0, max: 1, step: "any",
    help: "Gain of the surround channels in a stereo downmix, from 0 to 1 (default 0.707107, -3 dB). Only used " +
      "when the downmix is stereo.",
  },
  "Tools.FFmpeg.Flac.Channels.LfeMixLevel": {
    control: "number", min: 0, max: 1, step: "any",
    help: "Gain of the low-frequency effects channel in a stereo downmix, from 0 to 1 (default 0, the LFE channel " +
      "is left out). Only used when the downmix is stereo.",
  },
  "Tools.FFmpeg.Flac.Channels.AssumeLayout": select(["auto", "mono", "stereo", "2.1", "3.0", "3.1", "4.0", "quad",
    "4.1", "5.0", "5.1", "6.0", "6.1", "7.0", "7.1"],
  "auto (default) trusts the layout stored in each file. Pick the layout the channels really are to relabel " +
    "files whose layout is wrong or missing, for example a 6-channel rip stored without a layout. It applies " +
    "only to files with that many channels; other files are unchanged."),
  "Tools.FFmpeg.Flac.Encoder.FrameSize": {
    label: "Block size (samples)",
    control: "number", min: 0, max: 65535, step: 1,
    help: "Samples per FLAC block. 0 (default) keeps FFmpeg's choice; otherwise 16-65535, typically 4096 or 4608.",
  },
  "Tools.FFmpeg.Flac.ExistingFlac": {
    label: "Source files that are already FLAC",
    control: "select",
    options: [
      { value: "reencode", label: "reencode - convert like any other source" },
      { value: "copy-matching", label: "copy-matching - copy files that already match" },
      { value: "keep-format", label: "keep-format - only recompress, keep rate, depth and channels" },
    ],
    help: "What happens to source files that already are FLAC. reencode (default): they are converted with the " +
      "settings on this tab. copy-matching: a file whose rate, depth and channels already match, and that needs no " +
      "other change, is copied instead of re-encoded (tag and ReplayGain settings still apply); other files are " +
      "converted. keep-format: files are recompressed with the encoder settings but keep their own rate, depth " +
      "and channels.",
  },
  "Tools.FFmpeg.Flac.Sources.ExtraFormats": {
    label: "Additional lossless source formats",
    control: "json",
    help: "More lossless formats to accept as sources, beyond the ones a FLAC conversion already reads: a JSON " +
      "array of lowercase extensions with a leading dot. Supported: .aif .aiff .aifc .tta .shn .tak .w64 .caf " +
      ".rf64 .mlp .thd .mka. Every file is probed first; a file that cannot be read as lossless audio is " +
      "copied as it is. Default []. Saving replaces the whole list.",
  },
  "Tools.FFmpeg.Flac.Sources.LossySources": {
    label: "Lossy source files",
    control: "select",
    options: [
      { value: "copy", label: "copy - copy lossy files unchanged" },
      { value: "skip", label: "skip - leave lossy files out" },
    ],
    help: "What a FLAC conversion does with lossy audio such as MP3, AAC, Ogg Vorbis or Opus found in the source " +
      "tree. copy (default): it is copied unchanged. skip: it is left out and listed in conversion-audit.json. " +
      "Lossy audio is never transcoded to FLAC.",
  },
  "Tools.FFmpeg.Flac.Sources.Hdcd": {
    label: "Decode HDCD",
    control: "boolean",
    help: "Decode HDCD-encoded 16-bit, 44.1 kHz stereo sources to their 20-bit audio, written as 24-bit FLAC. " +
      "Only turn it on for discs known to be HDCD; other audio passes through unchanged. Default: off.",
  },
  "Tools.FFmpeg.Flac.Sources.RemovePreEmphasis": {
    label: "Remove CD pre-emphasis",
    control: "boolean",
    help: "Apply CD de-emphasis to 44.1 kHz sources. Only turn it on for discs whose pre-emphasis flag is known to " +
      "be set; applying it to other audio dulls the treble. Default: off.",
  },
  "Tools.FFmpeg.Flac.Sources.DsdSampleRateHz": {
    label: "DSD sample rate (Hz)",
    control: "number", min: 0, max: 705600, step: 1,
    help: "PCM sample rate for DSD sources. 0 (default) follows the sample-rate mode; otherwise 8000-705600 Hz.",
  },
  "Tools.FFmpeg.Flac.Sources.DsdGainDb": {
    label: "DSD gain (dB)",
    control: "number", min: -24, max: 24, step: "any",
    help: "Gain in dB applied to DSD sources, from -24 to 24 (default 0).",
  },
  "Tools.FFmpeg.Flac.Sources.DsdLowPassHz": {
    label: "DSD low-pass (Hz)",
    control: "number", min: 0, max: 96000, step: 1,
    help: "Low-pass filter in Hz that removes the ultrasonic noise of DSD before the rate conversion. 0 (default) " +
      "turns it off.",
  },
  "Tools.FFmpeg.Flac.Tags.NormalizeKeys": {
    label: "Normalise tag names",
    control: "boolean",
    help: "Rename alias tag names (TRACK, DISC, ALBUM ARTIST, YEAR and similar) to the standard Vorbis names such " +
      "as TRACKNUMBER, DISCNUMBER, ALBUMARTIST and DATE. Tag names are written in upper case. Default: off, " +
      "tag names are kept as they are.",
  },
  "Tools.FFmpeg.Flac.Tags.EncoderTag": {
    label: "Encoder tag",
    control: "select",
    options: [
      { value: "keep", label: "keep - keep the encoder tag FFmpeg writes" },
      { value: "remove", label: "remove - drop the encoder tag" },
    ],
    help: "keep (default): the ENCODER tag that FFmpeg generates stays. remove: it is dropped; a minimal FFmpeg " +
      "vendor string remains in the file because the FLAC format requires one.",
  },
  "Tools.FFmpeg.Flac.Tags.ReplayGain": {
    label: "ReplayGain tags",
    control: "select",
    options: [
      { value: "keep", label: "keep - copy the existing tags" },
      { value: "strip", label: "strip - remove the tags" },
      { value: "track", label: "track - measure each track" },
      { value: "album", label: "album - measure each track and its folder" },
    ],
    help: "keep (default): existing ReplayGain tags are copied as they are. strip: they are removed. track or " +
      "album: they are measured again from the converted audio (ReplayGain 2.0, -18 LUFS); album also writes " +
      "album gain and peak for the source folder. Use strip or a new measurement after a bit-depth or " +
      "channel change.",
  },
  "Tools.FFmpeg.Flac.Cue": {
    label: "Cue sheets",
    control: "select",
    options: [
      { value: "keep", label: "keep - leave the .cue file beside the output" },
      { value: "embed", label: "embed - also store the cue text in the file" },
      { value: "split", label: "split - cut the image into one FLAC file per track" },
    ],
    help: "How a single-image album (one audio file plus a .cue sheet) is handled. keep (default): the image is " +
      "converted as one file and the .cue is copied. embed: the cue text is also stored in the CUESHEET tag; " +
      "the .cue is still copied. split: the image is cut into one tagged file per track named '01 - Title' " +
      "and the .cue is not copied. Unreadable or multi-file sheets are reported and kept as normal files.",
  },
  "Tools.FFmpeg.Flac.Artwork.MaxSize": {
    label: "Maximum picture size (pixels)",
    control: "number", min: 0, max: 8192, step: 1,
    help: "Scale embedded pictures larger than this many pixels (either side) to fit, keeping the aspect ratio. " +
      "0 (default) keeps the original artwork bytes. Allowed: 0 or 64-8192.",
  },
  "Tools.FFmpeg.Flac.Artwork.JpegQuality": {
    label: "Resized JPEG quality",
    control: "number", min: 1, max: 31, step: 1,
    help: "JPEG quality for resized artwork (FFmpeg mjpeg -q:v): 1 is best, 31 is smallest; default 2. PNG " +
      "artwork stays PNG.",
  },
  "Tools.FFmpeg.Flac.Artwork.FrontCoverOnly": {
    label: "Keep only the front cover",
    control: "boolean",
    help: "When a file has several embedded pictures, keep only the front cover (or the first picture if none is " +
      "marked as the front cover). Default: off, all pictures are kept.",
  },
  "Tools.FFmpeg.Flac.Artwork.EmbedFolderArt": {
    label: "Embed folder artwork",
    control: "boolean",
    help: "Embed a cover, folder, front or albumart image file from the album folder into tracks that have no " +
      "embedded picture at all. Default: off.",
  },
  "Tools.FFmpeg.Flac.CompressionLevel": {
    control: "number", min: -1, max: 12, step: 1,
    help: "FLAC compression level: -1 leaves FFmpeg's default unchanged; 0-12 selects an explicit level. " +
      "Higher levels usually take longer to encode, without changing decoded audio.",
  },
  "Tools.FFmpeg.Flac.ExtraEncoderOptions": {
    control: "json",
    help: "Integer-valued FFmpeg FLAC tuning: lpc_coeff_precision (0-15), lpc_type (-1-3), lpc_passes (1-64), " +
      "min/max_partition_order (-1-8), prediction_order_method (-1-5), ch_mode (-1-3), " +
      "exact_rice_parameters/multi_dim_quant (0/1), min/max_prediction_order (-1-32). Unknown options fail.",
  },
  "Tools.FFmpeg.Mp3.SampleRateHz": {
    control: "number", min: 0, max: 48000, step: 1,
    help: "0 preserves 44100/48000 source rates and uses the fallback otherwise. Explicit supported MP3 rates: " +
      "8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000 Hz. Verification checks the selected rate.",
  },
  "Tools.FFmpeg.Mp3.FallbackSampleRateHz": {
    control: "number", min: 8000, max: 48000, step: 1,
    help: "When MP3 SampleRateHz is 0 and the source is not 44100/48000 Hz, use this supported MP3 rate " +
      "(default 48000). No intermediate FLAC bit-depth reduction is performed.",
  },
  "Tools.FFmpeg.Mp3.VbrQuality": {
    control: "number", min: 0, max: 9, step: 1,
    help: "Default LAME VBR quality: 0 (highest) through 9 (lowest). A CLI or Desktop per-run quality choice " +
      "overrides this value. VBR remains the rate-control mode.",
  },
  "Tools.FFmpeg.Mp3.MaxArtworkSize": {
    control: "number", min: 0, max: 8192, step: 1,
    help: "Scale embedded pictures larger than this many pixels (either side) to fit, keeping the aspect ratio; " +
      "0 keeps the original artwork bytes. Smaller pictures are copied unchanged. Allowed: 0 or 64-8192. " +
      "The Convert run option overrides it for one run.",
  },
  "Tools.FFmpeg.Mp3.ArtworkJpegQuality": {
    control: "number", min: 1, max: 31, step: 1,
    help: "JPEG quality for resized artwork (FFmpeg mjpeg -q:v): 1 is best, 31 smallest; default 2. " +
      "PNG artwork stays PNG.",
  },
  "Tools.FFmpeg.Mp3.ExtraEncoderOptions": {
    control: "json",
    help: "Integer-valued MP3 tuning: reservoir, joint_stereo, copyright, original (0/1), cutoff (0-24000 Hz). " +
      "No arbitrary flags, input/output paths or filter graphs. ID3v2.4 metadata preservation remains mandatory.",
  },
  "Tools.FFmpeg.Opus.BitrateKbps": {
    control: "number", min: 6, max: 510, step: 1,
    help: "Default Opus bitrate in kbit/s (6-510, default 160). A Convert run bitrate overrides it. " +
      "Opus output is always 48000 Hz; multichannel sources keep their channels unless downmixed.",
  },
  "Tools.FFmpeg.Opus.Vbr": {
    control: "select",
    options: [
      { value: "on", label: "on - variable bitrate" },
      { value: "constrained", label: "constrained - VBR near the target" },
      { value: "off", label: "off - constant bitrate" },
    ],
    help: "libopus rate control: on (variable bitrate, default), constrained (each packet stays near the " +
      "target) or off (constant bitrate).",
  },
  "Tools.FFmpeg.Opus.CompressionLevel": {
    control: "number", min: 0, max: 10, step: 1,
    help: "libopus encoder complexity 0-10 (default 10, best quality). Lower values encode faster.",
  },
  "Tools.FFmpeg.Aac.BitrateKbps": {
    control: "number", min: 32, max: 512, step: 1,
    help: "Default AAC-LC bitrate in kbit/s for .m4a output (32-512, default 256), using FFmpeg's native AAC " +
      "encoder. A Convert run bitrate overrides it.",
  },
  "Tools.FFmpeg.Aac.SampleRateHz": {
    control: "number", min: 0, max: 96000, step: 1,
    help: "0 preserves 44100/48000 source rates and uses the fallback otherwise; or an explicit AAC rate.",
  },
  "Tools.FFmpeg.Aac.FallbackSampleRateHz": {
    control: "number", min: 8000, max: 96000, step: 1,
    help: "When AAC SampleRateHz is 0 and the source is not 44100/48000 Hz, use this rate (default 48000).",
  },
  "Tools.FFmpeg.Analysis.SilenceThresholdDbfs": {
    control: "number", min: -120, max: 0, step: "any",
    help: "Decoded sample threshold used by analysis scans to measure leading/trailing silence (-60 dBFS default). " +
      "Changing it invalidates cached analysis measurements, so affected files are decoded again.",
  },
});
for (const format of ["Flac", "Mp3", "Opus", "Aac"]) {
  const prefix = `Tools.FFmpeg.${format}.Resampler.`;
  Object.assign(configurationFields, {
    [prefix + "Engine"]: select(["swr", "soxr"],
      "Resampling engine: swr (default) or soxr. The selected FFmpeg must support it; missing capabilities " +
      "fail explicitly. Lossy-target resampling is used only when the output rate differs from the source."),
    [prefix + "DitherMethod"]: select(["none", "rectangular", "triangular", "triangular_hp", "lipshitz",
      "shibata", "low_shibata", "high_shibata", "f_weighted", "modified_e_weighted", "improved_e_weighted"],
    "Dithering method for sample conversion. FLAC defaults to triangular; MP3, Opus and AAC to none. Noise-shaped methods " +
      "may require supported sample rates; unsupported combinations fail in FFmpeg."),
    [prefix + "FilterSize"]: { control: "number", min: 0, max: 1024, step: 1,
      help: "swr resampling filter size (default 32). Larger filters trade CPU work for filtering quality. " +
        "This option is not passed when the selected engine is soxr." },
    [prefix + "PhaseShift"]: { control: "number", min: 0, max: 24, step: 1,
      help: "swr phase-table size exponent (default 10). Larger values use more resources. " +
        "This option is not passed when the selected engine is soxr." },
    [prefix + "LinearInterpolation"]: { control: "boolean",
      help: "Enable swr linear interpolation between filter phases (default on). Only applies to swr; " +
        "soxr uses its own precision setting instead." },
    [prefix + "ExactRational"]: { control: "boolean",
      help: "Enable exact rational phase calculation for swr when possible (default on). Only applies to swr " +
        "and is bounded by the phase-table setting." },
    [prefix + "Cutoff"]: { control: "number", min: 0, max: 1, step: "any",
      help: "Resampling filter cutoff ratio (0-1). 0 uses the engine's default. swr and soxr interpret cutoff " +
        "according to their own filter definitions; changes can affect high-frequency audio." },
    [prefix + "Precision"]: { control: "number", min: 15, max: 33, step: "any",
      help: "soxr resampling precision in bits (15-33, default 20). Higher precision costs CPU time. " +
        "This option is not passed when the selected engine is swr." },
  });
}

const knownWords = { Flac: "FLAC", Mp3: "MP3", Aac: "AAC", Dsd: "DSD", Hdcd: "HDCD", Json: "JSON", Vbr: "VBR", Lfe: "LFE" };
const unitWords = { Hz: "Hz", Kbps: "kbit/s", Bytes: "bytes", Seconds: "seconds", Microseconds: "microseconds",
  Db: "dB", Dbfs: "dBFS" };

// The name shown for a setting: its descriptor label, otherwise its last key segment in words.
export function fieldLabel(key) {
  const configured = configurationFields[key]?.label;
  if (configured) return configured;
  const tokens = key.split(".").at(-1).match(/[A-Z]+(?![a-z])|[A-Z]?[a-z]+\d*|\d+/g) ?? [key];
  const unit = tokens.length > 1 && tokens.at(-1) in unitWords ? unitWords[tokens.pop()] : "";
  const text = tokens.map((token, index) => knownWords[token] ?? (index === 0 ? token : token.toLowerCase())).join(" ");
  return unit ? `${text} (${unit})` : text;
}

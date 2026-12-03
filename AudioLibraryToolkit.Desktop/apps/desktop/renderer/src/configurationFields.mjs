// Every editable backend setting: where it is shown, which control edits it and the help text users see.
// The backend validates all values again, so the allowed options here only prevent known rejections.
// `Version` is deliberately absent: only configuration migration may change it.

const off = { value: "off", label: "Off - skip this check" };
const detect = { value: "detect", label: "Detect only - report findings" };
const fix = { value: "fix", label: "Detect and fix" };

export const configurationGroups = {
  "Library & paths": ["OutDirectory", "MediaDirectoryList"],
  Scanning: ["Incremental", "ScanFlacMetadataArchives", "ScanTier", "CatalogExtensions",
    "AlbumsSplitThreshold", "JsonBatchTargetBytes", "RecursionDirectorySearchDepth"],
  Conversion: ["MetadataSidecars", "TagIssueResolution", "ParallelJobs", "ContinueOnError", "Playlists", "LossySources", "ReplayGain", "SplitCueSheets", "Presets"],
  Repair: ["RepairCategories"],
  Duplicates: [
    "MinMatchingTracksForDuplicate", "SizeMatchPercentageThreshold",
    "DuplicateDurationToleranceSeconds", "DuplicateFuzzyNames",
    "DuplicateStripEditionText", "DuplicatePartialMatches", "DuplicatePartialMinCoverage",
  ],
  Performance: [
    "UseAsyncMetadataReads", "MetadataScanMaxThreads", "DecodeWorkers",
  ],
  Logging: ["LogLevel"],
  "FFmpeg & formats": [
    "Tools.FFmpeg.Executable", "Tools.FFmpeg.Flac.SampleRateHz", "Tools.FFmpeg.Flac.BitsPerSample",
    "Tools.FFmpeg.Flac.CompressionLevel", "Tools.FFmpeg.Flac.ExtraEncoderOptions",
    "Tools.FFmpeg.Mp3.SampleRateHz", "Tools.FFmpeg.Mp3.FallbackSampleRateHz",
    "Tools.FFmpeg.Mp3.VbrQuality", "Tools.FFmpeg.Mp3.MaxArtworkSize", "Tools.FFmpeg.Mp3.ArtworkJpegQuality",
    "Tools.FFmpeg.Mp3.ExtraEncoderOptions",
    "Tools.FFmpeg.Opus.BitrateKbps", "Tools.FFmpeg.Opus.Vbr", "Tools.FFmpeg.Opus.CompressionLevel",
    "Tools.FFmpeg.Aac.BitrateKbps", "Tools.FFmpeg.Aac.SampleRateHz", "Tools.FFmpeg.Aac.FallbackSampleRateHz",
    ...["Flac", "Mp3", "Opus", "Aac"].flatMap((format) => [
      "Engine", "DitherMethod", "FilterSize", "PhaseShift", "LinearInterpolation",
      "ExactRational", "Cutoff", "Precision",
    ].map((key) => `Tools.FFmpeg.${format}.Resampler.${key}`)),
    "Tools.FFmpeg.Analysis.SilenceThresholdDbfs",
    "Tools.FFmpeg.Analysis.TruePeak", "Tools.FFmpeg.Probe.SizeBytes",
    "Tools.FFmpeg.Probe.AnalyzeDurationMicroseconds",
  ],
};

export const configurationFields = {
  OutDirectory: {
    control: "text",
    help: "Folder where the toolkit writes everything it generates: converted audio, scan and duplicate reports, " +
      "repair output and catalog databases. Required before any operation that produces output. Source libraries " +
      "are never written to, so choose a folder outside every library.",
  },
  MediaDirectoryList: {
    control: "libraries",
    help: "Edit every configured source library: name, folder and active state. The source selector lists all " +
      "entries; inactive entries are unavailable until enabled here. Blank names use the folder name. " +
      "Saving changes configuration only, never the source folders. List comments are lost on replacement.",
  },

  Incremental: {
    control: "boolean",
    help: "On: a scan reuses stored records for files whose path, size and modification time are unchanged and " +
      "that were scanned at the requested depth or deeper, so only new or changed files are read again. Off: " +
      "every file is read again, which is slower. A single scan can also force a full re-read.",
  },
  ScanFlacMetadataArchives: {
    control: "boolean",
    help: "Default for scans: also write a byte-exact copy of each FLAC file's native metadata to a separate archive " +
      "in the output folder, so the original metadata can be restored exactly. Adds output files and scan time. " +
      "A single scan can override it.",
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
      "can override it. A stored result is reused only if it was made at the chosen depth or deeper.",
  },
  CatalogExtensions: {
    control: "json",
    help: "File extensions a scan accepts: a JSON array of unique extensions that start with a dot. Supported: " +
      ".flac .mp3 .m4a .mp4 .ogg .oga .opus .wv .ape .wav .aif .aiff. At least one is required. Default " +
      "[\".flac\", \".mp3\"]. Other formats are catalogued from their tags only; repair supports FLAC and MP3. " +
      "Saving replaces the whole list.",
  },

  MetadataSidecars: {
    control: "json",
    help: "Keeps the original FLAC metadata next to converted files (JSON object). Format: \"binary\" (exact " +
      ".flac-metadata file) or \"json\" (readable .flac-metadata.json). ConvertToFlac, ConvertToMp3, ConvertToOpus and " +
      "ConvertToAac: " +
      "\"disabled\", \"optional\" or \"required\". Optional lets a run turn sidecars off; required refuses that. " +
      "Without a sidecar, a conversion that would lose metadata the output cannot carry stops instead. " +
      "Affects conversions only.",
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
      "still converted; the run then finishes as completed with errors. Missing or unreadable folders always stop.",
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
      "replace any in the source. Updating keeps up-to-date files unchanged; replace all outputs to retag them. " +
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
    control: "text",
    help: "Use bundled, or an absolute FFmpeg executable path. No PATH lookup. An external override is warned " +
      "and checked for encoder/progress capabilities before any conversion output is created.",
  },
  "Tools.FFmpeg.Flac.SampleRateHz": {
    control: "number", min: 8000, max: 655350, step: 1,
    help: "FLAC output sample rate in Hz (default 44100). Changing it resamples the signal; verification checks " +
      "this exact rate before installation. Channel count is preserved.",
  },
  "Tools.FFmpeg.Flac.BitsPerSample": select(["16", "24"],
    "FLAC output depth: 16 (default) or 24 bits. Bit-depth reduction uses the selected dithering. " +
    "Increasing depth cannot recover precision absent in the source."),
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

// Every editable backend setting: where it is shown, which control edits it and the help text users see.
// The backend validates all values again, so the allowed options here only prevent known rejections.
// `Version` is deliberately absent: only configuration migration may change it.

const off = { value: "off", label: "Off - skip this check" };
const detect = { value: "detect", label: "Detect only - report findings" };
const fix = { value: "fix", label: "Detect and fix" };

export const configurationGroups = {
  "Library & paths": ["OutDirectory", "DatabaseFileName", "MediaDirectoryList"],
  Scanning: ["Incremental", "ScanFlacMetadataArchives", "ScanTier", "CatalogExtensions"],
  Conversion: ["FLACSettings", "MetadataSidecars", "TagIssueResolution"],
  Repair: ["RepairCategories"],
  Duplicates: [
    "MinMatchingTracksForDuplicate", "SizeMatchPercentageThreshold",
    "DuplicateDurationToleranceSeconds", "DuplicateFuzzyNames",
    "DuplicateStripEditionText", "DuplicatePartialMatches", "DuplicatePartialMinCoverage",
  ],
  Performance: [
    "UseAsyncMetadataReads", "MetadataScanMaxThreads", "DecodeWorkers",
    "ExtraAudioQualityMetrics", "AlbumsSplitThreshold", "JsonBatchTargetBytes",
    "RecursionDirectorySearchDepth",
  ],
  Advanced: ["LogLevel"],
};

export const configurationFields = {
  OutDirectory: {
    control: "text",
    help: "Folder where the toolkit writes everything it generates: converted audio, scan and duplicate reports, " +
      "repair output and catalog databases. Required before any operation that produces output. Source libraries " +
      "are never written to, so choose a folder outside every library.",
  },
  DatabaseFileName: {
    control: "text",
    help: "Legacy value kept for compatibility. Catalog databases are named after the library they come from, " +
      "so changing this has no effect on any output.",
  },
  MediaDirectoryList: {
    control: "json",
    help: "Libraries offered by the toolkit's interactive menu, and the first active one is pre-filled as the " +
      "input folder here. A JSON array of objects: isActive (true or false), mediaPath (folder) and mediaName " +
      "(optional; defaults to the folder name). An active entry needs a non-empty mediaPath. Libraries are " +
      "read-only sources. Saving replaces the whole list, and comments inside it are lost.",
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

  FLACSettings: {
    control: "json",
    help: "Encoder settings (JSON object). Only ffmpeg_exe_name is used: \"bundled\" (default) uses the FFmpeg that " +
      "ships with the toolkit, while an absolute path to another ffmpeg executable switches to that program and " +
      "logs a warning. There is no PATH lookup. The two argument strings are compatibility values that are " +
      "ignored; conversion always uses fixed options.",
  },
  MetadataSidecars: {
    control: "json",
    help: "Keeps the original FLAC metadata next to converted files (JSON object). Format: \"binary\" (exact " +
      ".flac-metadata file) or \"json\" (readable .flac-metadata.json). ConvertToFlac and ConvertToMp3: " +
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
  ExtraAudioQualityMetrics: {
    control: "boolean",
    help: "Deprecated and ignored. Turning it on only logs a warning. Use the analysis scan depth instead.",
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

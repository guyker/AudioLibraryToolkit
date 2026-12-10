import { useEffect, useId, useMemo, useRef, useState } from "react";
import type { ComponentProps, ReactNode } from "react";
import type {
  TagIssueAction,
  TagIssueKind,
  CatalogCollection,
  DuplicateReport,
  DuplicateReviewGroup,
  PauseScope,
  UnfinishedWork,
  WorkerEvent,
  WorkerDiagnostic,
  WorkerOperation,
  WorkerOperationParameters,
  WorkerProgressSnapshot,
} from "@audio-library/worker-client";
import type {
  BackendConfigurationSnapshot, CatalogReplacement, DuplicateSelectionProfiles, SessionNotification,
  SessionNotificationOwner,
} from "./bridge";
import { LogViewer } from "./LogViewer";
import {
  CollectionDatabaseActions, DatabaseMaintenance, DatabaseOverview, databaseTabs, type DatabaseTab,
} from "./DatabasePanel";
import { RunProgress } from "./RunProgress";
import { CatalogFailuresPanel } from "./CatalogFailures";
import { ActionIcon } from "./ActionIcon";
import { formatProgressTime } from "./progressPresentation.mjs";
import { OperationFailure, type OperationFailureDetails } from "./OperationFailure";
import {
  buildConfigurationPatch,
  checkConfigurationUpgrade,
  complexConfigurationKeys,
  configurationEditorState,
  configurationValue,
  restoreConfigurationGroup,
} from "./configurationEditor.mjs";
import { LibraryEditor } from "./LibraryEditor";
import {
  configuredLibraries, configuredLibraryPath, configuredLibraryRows, libraryLabel, type ConfiguredLibrary,
} from "./libraries.mjs";
import {
  configurationFields,
  configurationGroups,
  configurationSections,
  fieldLabel,
  type ConfigurationFieldDescriptor,
  type ConfigurationOption,
} from "./configurationFields.mjs";
import {
  buildFlacOverrides, describeFlacOverrides, flacSessionSections, flacSessionText, flacSessionValue,
} from "./flacOverrides.mjs";
import { archiveChoices, configuredArchiveFormat, describeArchive, describeSidecar, sidecarChoices, sidecarParameter } from "./metadataSidecar.mjs";
import {
  duplicateFindParameters,
  duplicateCopyParameters,
  duplicateReviewFolder,
  toggleAlbumSelection,
} from "./duplicateReview.mjs";
import {
  autoSelectDuplicateAlbums, createDuplicateAutoSelector, type DuplicateAutoSelector, type DuplicateSelectionProfile,
} from "./duplicateAutoSelect.mjs";
import DuplicateGroups from "./DuplicateGroups";
import { DuplicateReportSummary } from "./DuplicateReportSummary";
import { DuplicateIcon } from "./DuplicateIcon";
import { HelpTip } from "./HelpTip";
import { subscribeToLogs } from "./logStream.mjs";
import { mapInSlices } from "./mapInSlices.mjs";
import { conversionPresets, describePreset, presetFormOptions, presetOptionKeys } from "./conversionPresets.mjs";
import { resumeNeedsAcceptChanges } from "./resumeChanges.mjs";
import {
  diagnosticRepairGroups, quickRepairPlan, type QuickRepairPlan, type RepairItem,
} from "./quickRepair.mjs";
import {
  resumeErrorPolicyChange, resumeErrorPolicyParameters, type ResumeErrorPolicy, type ResumeErrorPolicyChange,
} from "./resumeErrorPolicy.mjs";
import {
  massRemovalConfirmation, massRemovalResumeRequest, massRemovalRetryRequest,
  type MassRemovalRetry, type MassRemovalSubmittedRequest,
} from "./catalogMassRemoval.mjs";
import { describeCatalogRescanSummaries, type CatalogRescanSummary } from "./catalogRescanSummary.mjs";
import {
  catalogCsvParameters,
  catalogFindingParameters,
  trackDuplicateParameters,
} from "./catalogOperations.mjs";
import { findSourcePathConflicts } from "./sourceSelection.mjs";
import { FolderScopePicker } from "./FolderScopePicker";

type WorkflowOperation = Exclude<WorkerOperation, "scan" | "databaseImport">;
type Screen = WorkflowOperation | "settings" | "catalogManager" | "database" | "databaseMaintenance";
/** Database tabs map onto screens; Collections and Export reuse the manager and export screens. */
const databaseTabScreens: Record<DatabaseTab, Screen> = {
  overview: "database", collections: "catalogManager", export: "exportCatalogCsv", maintenance: "databaseMaintenance",
};
function databaseTabFor(screen: Screen): DatabaseTab | null {
  const entry = Object.entries(databaseTabScreens).find(([, value]) => value === screen);
  return entry ? entry[0] as DatabaseTab : null;
}
type RunState = "idle" | "running" | "succeeded" | "failed" | "cancelled" | "paused";
type ActiveOperation = WorkerOperation | "initializeConfig" | "resume" | "retryFailedItems";
type DuplicateCollectionSnapshot = Pick<CatalogCollection, "catalogPath" | "name" | "sourcePath" | "contentKey">;
const catalogSelectionKey = (collection: CatalogCollection) => collection.libraryId;
type DuplicateFindContext = {
  profile: DuplicateSelectionProfile | null;
  setKey: string;
  collections: DuplicateCollectionSnapshot[];
  configRevision: string;
  catalogContext: string;
};

const unfinishedStatusText: Record<string, string> = {
  paused: "Paused",
  interrupted: "Stopped unexpectedly",
  "failed-items": "Finished with failed files",
  failed: "Stopped after a failure",
  stale: "Output or recovery data unavailable",
  running: "Running in another window",
};

const pauseReasonText: Record<string, string> = {
  user: "paused by you",
  "low-disk-space": "paused automatically: the output drive is almost full",
  "output-unavailable": "paused automatically: the output folder became unavailable",
  "error-limit": "paused automatically: the failure limit was reached",
};

/** Run-level error policy: stop (strict), record failures and continue, or pause after a number of failures. */
type ErrorPolicy = "stop" | "continue" | "limit";

function errorPolicyOf(value: unknown): ErrorPolicy {
  return value === "continue" || value === "limit" ? value : "stop";
}

function errorLimitOf(value: unknown): number {
  const limit = Math.round(Number(value));
  return Number.isFinite(limit) ? Math.min(100000, Math.max(1, limit)) : 10;
}

function errorPolicyParameters(policy: unknown, limit: unknown): Pick<WorkerOperationParameters,
  "continueOnError" | "maxErrors"> {
  const resolved = errorPolicyOf(policy);
  return {
    continueOnError: resolved !== "stop",
    ...(resolved === "limit" ? { maxErrors: errorLimitOf(limit) } : {}),
  };
}

function describeErrorPolicy(kind: "convert" | "catalog", policy: unknown, limit: unknown): string {
  const resolved = errorPolicyOf(policy);
  if (resolved === "limit") {
    return `pause after ${errorLimitOf(limit)} ${kind === "convert" ? "failed files" : "unreadable tracks"}; ` +
      "resume continues from there";
  }
  if (resolved === "continue") {
    return kind === "convert" ? "record it and continue"
      : "publish the readable tracks and keep unreadable ones for review and retry";
  }
  return kind === "convert" ? "stop" : "keep the previous catalog unchanged";
}

function describeUnfinishedWork(work: UnfinishedWork): string {
  const progress = work.total > 0 ? `${work.completed}/${work.total} items` : `${work.completed} items`;
  const failed = work.failed > 0 ? `, ${work.failed} failed` : "";
  const reason = work.status === "paused" && work.pauseReason
    ? ` (${pauseReasonText[work.pauseReason] ?? work.pauseReason})` : "";
  return `${unfinishedStatusText[work.status] ?? work.status}${reason}: ${progress}${failed}.`;
}

function reportDate(value: string) {
  const date = new Date(value);
  return Number.isNaN(date.getTime()) ? value : date.toLocaleString();
}

function describeSessionNotification(item: SessionNotification, taskTitle: (owner: Screen) => string) {
  switch (item.kind) {
    case "operationFailure": return `${taskTitle(item.owner)} failed: ${item.message}`;
    case "taskError": return `${taskTitle(item.owner)} needs attention: ${item.message}`;
    case "dismissedJob": return item.message;
    case "resumeSettingsChanged": return `${taskTitle(item.owner)} needs review before resuming.`;
    case "closedDuringOperation": return item.message;
    case "restoreWarning": return "Some previous notifications could not be restored.";
  }
}

interface Settings {
  backendPath: string;
  configPath: string;
  outputDirectory: string;
  libraryPath: string;
  pauseScope: PauseScope;
}

const operationInfo: Record<WorkflowOperation, { title: string; description: string; verb: string }> = {
  convert: {
    title: "Convert audio",
    description: "Create a verified FLAC, MP3, Opus or AAC copy in a separate output tree.",
    verb: "Start conversion",
  },
  catalog: {
    title: "Catalog library",
    description: "Read a library into shared SQLite. Export JSON or original FLAC metadata only when selected.",
    verb: "Build catalog",
  },
  duplicates: {
    title: "Find duplicates",
    description: "Find matching albums in your catalog, then compare editions before choosing which to keep.",
    verb: "Find duplicates",
  },
  trackDuplicates: {
    title: "Find track duplicates",
    description: "Compare stored track hashes across selected catalogs and save a separate report.",
    verb: "Find track duplicates",
  },
  exportCatalogCsv: {
    title: "Export saved catalog",
    description: "Choose data from committed catalogs and export as CSV or JSON without re-reading audio.",
    verb: "Export selected data",
  },
  repair: {
    title: "Repair metadata",
    description: "Apply safe FLAC/MP3 metadata repairs without re-encoding audio.",
    verb: "Start repair",
  },
};

const tagIssueFields: {
  key: TagIssueKind;
  label: string;
  help: string;
  choices: { value: TagIssueAction; label: string }[];
}[] = [
  {
    key: "emptyValues",
    label: "Empty tag values",
    help: "Empty tags contain a name but no usable value. Dropping them keeps output tags cleaner without removing non-empty values.",
    choices: [{ value: "apply", label: "Drop empty values" }],
  },
  {
    key: "numericGenre",
    label: "Numeric genres",
    help: "Some sources store an ID3 genre number instead of a name. Convert it for players that display numbers literally, or keep it if your tagging workflow relies on the numeric form.",
    choices: [
      { value: "apply", label: "Convert ID3 genre numbers to names" },
      { value: "alternative", label: "Keep numbers as written" },
    ],
  },
  {
    key: "embeddedNul",
    label: "Values containing NUL characters",
    help: "A NUL is an invisible separator some tag formats use for multiple values. Split preserves separate values; replacing with '; ' produces one readable value for players with limited multi-value support.",
    choices: [
      { value: "apply", label: "Split into separate values" },
      { value: "alternative", label: "Replace NUL with \"; \"" },
    ],
  },
  {
    key: "flacOnlyBlocks",
    label: "FLAC-only metadata blocks",
    help: "Some FLAC metadata blocks have no equivalent in the chosen output format. Leaving them out affects the converted output only. Use metadata sidecars to retain the original FLAC metadata separately.",
    choices: [{ value: "apply", label: "Leave out of the output (source unchanged)" }],
  },
  {
    key: "replayGain",
    label: "ReplayGain/R128 tags",
    help: "Existing loudness tags may influence playback volume in compatible players. Keep them to retain that behavior, or remove them from output if you do not want those stored adjustments.",
    choices: [
      { value: "apply", label: "Keep the tags" },
      { value: "alternative", label: "Remove the tags from the output" },
    ],
  },
];

const emptySettings: Settings = {
  backendPath: "", configPath: "", outputDirectory: "", libraryPath: "", pauseScope: "album",
};

const buttonHelp = {
  discover: "Looks in a bounded set of likely locations for the toolkit executable and confirms each candidate " +
    "with a worker handshake before filling in the path. Nothing is changed.",
  load: "Reads the configuration file at the path above without changing it.",
  create: "Creates a new configuration file from the toolkit's shipped template. It never overwrites an existing file.",
  upgrade: "Compares this file's Version with the installed template. If the template is newer you can migrate: " +
    "only missing keys are added, your values are kept and a .bak backup is written. " +
    "Save the desktop settings first if you changed the paths.",
  saveDesktop: "Saves the executable and configuration file paths for this app and reloads the backend configuration.",
  saveBackend: "Sends only the settings you changed to the backend. The backend validates them before it writes " +
    "the configuration file.",
};

function mediaLibraryPath(configuration: Record<string, unknown>): string {
  return configuredLibraryPath(configuredLibraries(configurationValue(configuration, "MediaDirectoryList")));
}

type ConvertTarget = "flac" | "mp3" | "opus" | "aac";

const targetNames: Record<ConvertTarget, string> = { flac: "FLAC", mp3: "MP3", opus: "Opus", aac: "AAC" };

const catalogOptionalGroups = [
  { key: "rawTags", label: "Raw tags", detail: "Retain source-scoped tag values and frames.",
    help: "Keep format-specific tag entries for detailed inspection, in addition to the normalized tags always used by the catalog. These are decoded values, not a byte-exact archive. Turn off if you only need the standard catalog fields." },
  { key: "findings", label: "Findings", detail: "Run tag validation and album consistency checks.",
    help: "Record issues such as missing or inconsistent tags for later review. This inspects and reports only; it does not repair files. Turn off if you do not need these diagnostics." },
  { key: "integrity", label: "Integrity", detail: "Decode audio and record file/PCM integrity evidence.",
    help: "Decode audio to check for corruption and store integrity evidence. Useful after suspected damage, but much slower than reading tags. Turning it off also turns off signal analysis, which needs decoded audio." },
  { key: "signal", label: "Signal analysis", detail: "Measure signal characteristics; requires integrity.",
    help: "Measure audio characteristics beyond tags and technical properties. Use when you need signal measurements rather than just a catalog. Turning this on also enables integrity decoding and increases processing time." },
] as const;

function catalogGroupDefaults(tier: string): Record<(typeof catalogOptionalGroups)[number]["key"], boolean> {
  return {
    rawTags: true,
    findings: true,
    integrity: tier === "integrity" || tier === "analysis",
    signal: tier === "analysis",
  };
}

// Convert-form values taken from the configuration; a preset falls back to these for settings it omits.
function configuredConvertDefaults(configuration: Record<string, unknown>): Record<string, string | number> {
  const quality = configurationValue(configuration, "Tools.FFmpeg.Mp3.VbrQuality");
  const opusBitrate = configurationValue(configuration, "Tools.FFmpeg.Opus.BitrateKbps");
  const aacBitrate = configurationValue(configuration, "Tools.FFmpeg.Aac.BitrateKbps");
  const maxArtworkSize = configurationValue(configuration, "Tools.FFmpeg.Mp3.MaxArtworkSize");
  const replayGain = configurationValue(configuration, "ReplayGain");
  const lossySources = configurationValue(configuration, "LossySources");
  return {
    ...(typeof quality === "number" ? { mp3Quality: quality } : {}),
    ...(typeof opusBitrate === "number" ? { opusBitrate } : {}),
    ...(typeof aacBitrate === "number" ? { aacBitrate } : {}),
    ...(typeof maxArtworkSize === "number" ? { maxArtworkSize } : {}),
    ...(replayGain === "off" || replayGain === "track" || replayGain === "album" ? { replayGain } : {}),
    ...(lossySources === "skip" || lossySources === "copy" || lossySources === "transcode" ? { lossySources } : {}),
  };
}

function isLossyTarget(target: unknown): boolean {
  return target === "mp3" || target === "opus" || target === "aac";
}

function isMutating(screen: WorkflowOperation, parameters: WorkerOperationParameters): boolean {
  if (screen === "duplicates") return typeof parameters.reportPath === "string" && parameters.reportPath.length > 0;
  if (screen === "trackDuplicates") return typeof parameters.reportPath === "string" && parameters.reportPath.length > 0;
  return !(screen === "repair" && parameters.dryRun);
}

function operationParameters(
  screen: WorkflowOperation,
  inputPath: string,
  outputDirectory: string,
  options: Record<string, string | boolean | number>,
  tagIssueResolutions: Partial<Record<TagIssueKind, TagIssueAction>>,
  flacOverrides: Record<string, unknown> = {},
  libraryIds: string[] = [],
  catalogGroupOverrides: Partial<Record<"rawTags" | "findings" | "integrity" | "signal", boolean>> = {},
  metadataSidecar: { metadataSidecar?: "none" | "binary" | "json" | "both" } = {},
): WorkerOperationParameters {
  const output = outputDirectory ? { outputDirectory } : {};
  switch (screen) {
    case "convert":
      return {
        inputPath,
        ...output,
        target: options.target as ConvertTarget,
        ...(options.target === "flac" && Object.keys(flacOverrides).length > 0 ? { flac: flacOverrides } : {}),
        ...(options.target === "mp3" ? { mp3Quality: Number(options.mp3Quality) } : {}),
        ...(options.target === "opus" ? { bitrate: Number(options.opusBitrate) } : {}),
        ...(options.target === "aac" ? { bitrate: Number(options.aacBitrate) } : {}),
        ...(isLossyTarget(options.target) ? { lossySources: String(options.lossySources) as "skip" | "copy" | "transcode" } : {}),
        ...(options.target === "mp3" ? { maxArtworkSize: Number(options.maxArtworkSize) } : {}),
        ...(isLossyTarget(options.target) ? { replayGain: String(options.replayGain) as "off" | "track" | "album" } : {}),
        ...(isLossyTarget(options.target) && Object.keys(tagIssueResolutions).length > 0
          ? { tagIssueResolutions }
          : {}),
        ...(isLossyTarget(options.target) ? { downmixToStereo: options.downmixToStereo === true } : {}),
        ...(isLossyTarget(options.target) ? { splitCueSheets: options.splitCueSheets === true } : {}),
        overwrite: options.existingOutput === "replace",
        update: options.existingOutput === "update",
        jobs: Number(options.convertJobs),
        ...errorPolicyParameters(options.convertErrorPolicy, options.convertMaxErrors),
        playlists: options.playlists === true,
        ...metadataSidecar,
      };
    case "catalog":
      return {
        inputPath,
        ...output,
        profile: options.tier === "integrity" ? "verify" : options.tier === "analysis" ? "analyze" : "standard",
        ...(Object.keys(catalogGroupOverrides).length > 0 ? { groupOverrides: catalogGroupOverrides } : {}),
        fullRescan: options.fullRescan === true,
        archiveFlacMetadata: ["binary", "json", "both"].includes(String(options.archiveFlacMetadata))
          ? String(options.archiveFlacMetadata) as "binary" | "json" | "both" : "none",
        exportJson: options.exportJson === true,
        ...(errorPolicyOf(options.catalogErrorPolicy) !== "stop"
          ? errorPolicyParameters(options.catalogErrorPolicy, options.catalogMaxErrors) : {}),
      };
    case "duplicates":
      return duplicateFindParameters({
        libraryIds,
        reportPath: options.reportPath,
        openFolders: options.openFolders,
      });
    case "trackDuplicates":
      return trackDuplicateParameters({
        libraryIds,
        reportPath: String(options.trackDuplicateReportPath ?? ""),
      });
    case "exportCatalogCsv": {
      const fields = String(options.catalogExportFields ?? "technical,normalizedTags,rawTags")
        .split(",").map((field) => field.trim()).filter(Boolean) as NonNullable<WorkerOperationParameters["fields"]>;
      return catalogCsvParameters({
        libraryIds,
        outputDirectory,
        format: options.catalogExportFormat === "json" ? "json" : "csv",
        fields,
        audioFormat: String(options.catalogExportAudioFormat ?? "all"),
        findingCodes: String(options.catalogExportFindingCodes ?? ""),
      });
    }
    case "repair":
      return {
        inputPath,
        ...output,
        dryRun: options.dryRun === true,
        removeId3v1: options.removeId3v1 === true,
        overwrite: options.overwrite === true,
        jobs: Number(options.jobs),
        rules: typeof options.rules === "string"
          ? options.rules.split(",").map((rule) => rule.trim()).filter(Boolean)
          : [],
        ...(options.repairMetadataMode || options.repairIntegrityMode || options.repairContainerMode || options.repairDecodeMode
          ? { repairCategories: {
            ...(options.repairMetadataMode === "off" || options.repairMetadataMode === "detect" || options.repairMetadataMode === "fix"
              ? { metadata: options.repairMetadataMode } : {}),
            ...(options.repairIntegrityMode === "off" || options.repairIntegrityMode === "detect" || options.repairIntegrityMode === "fix"
              ? { integrity: options.repairIntegrityMode } : {}),
            ...(options.repairContainerMode === "off" || options.repairContainerMode === "detect"
              ? { container: options.repairContainerMode } : {}),
            ...(options.repairDecodeMode === "off" || options.repairDecodeMode === "detect"
              ? { decode: options.repairDecodeMode } : {}),
          } } : {}),
        ...catalogFindingParameters({
          libraryId: String(options.catalogLibraryId ?? ""),
          findingCodes: String(options.catalogFindingCodes ?? ""),
        }),
      };
  }
}

function pauseMessage(scope: PauseScope, phase?: string): string {
  if (phase === "scan.preparation") return "Pause queued until scan preparation finishes…";
  if (phase === "scan.discovery" || phase === "scan.collection") return "Pausing scan inventory…";
  return scope === "item"
    ? "Pausing after the current file…"
    : "Pausing after the current album…";
}

function eventText(event: WorkerEvent, progressPhase?: string): string {
  switch (event.type) {
    case "started":
      return "Backend accepted the operation.";
    case "progress":
      return event.message;
    case "output":
      return event.text;
    case "completed":
      return event.status === "paused"
        ? "Paused. Progress is saved; resume it from Unfinished work."
        : `Operation ${event.status} (exit code ${event.exitCode}).`;
    case "job":
      return event.resumed ? "Resuming saved work…" : "Progress is being saved; this run can be paused and resumed.";
    case "pauseRequested":
      return pauseMessage(event.scope, progressPhase);
    case "error":
      return event.message;
    case "ready":
      return `Backend ready; ${event.capabilities.length} operations available.`;
  }
}

function updateExportField(value: string, field: string, enabled: boolean): string {
  const fields = new Set(value.split(",").map((item) => item.trim()).filter(Boolean));
  if (enabled) fields.add(field);
  else fields.delete(field);
  return ["technical", "normalizedTags", "rawTags", "structure", "findings", "verification"]
    .filter((item) => fields.has(item)).join(",");
}

export function App() {
  const [screen, setScreen] = useState<Screen>("convert");
  const screenRef = useRef(screen);
  screenRef.current = screen;
  const [runOwnerScreen, setRunOwnerScreen] = useState<Screen | null>(null);
  const runOwnerScreenRef = useRef<Screen | null>(null);
  const [operationFailureScreen, setOperationFailureScreen] = useState<Screen | null>(null);
  const [errorScreen, setErrorScreen] = useState<Screen | null>(null);
  const [settings, setSettings] = useState<Settings>(emptySettings);
  const [settingsDraft, setSettingsDraft] = useState<Settings>(emptySettings);
  const [settingsMessage, setSettingsMessage] = useState("");
  const [audioInputPath, setAudioInputPath] = useState("");
  const [sourceOverrides, setSourceOverrides] = useState<Record<string, boolean>>({});
  const [repairSourceOverrides, setRepairSourceOverrides] = useState<Record<string, boolean>>({});
  const [repairManualInput, setRepairManualInput] = useState(false);
  const [quickRepair, setQuickRepair] = useState<QuickRepairPlan | null>(null);
  const [failureRepairGroups, setFailureRepairGroups] = useState<
    { sourcePath: string; items: RepairItem[] }[]>([]);
  const [failureRepairScreen, setFailureRepairScreen] = useState<Screen | null>(null);
  const repairFailureContextRef = useRef<{ roots: string[]; diagnostics: WorkerDiagnostic[] }>({
    roots: [], diagnostics: [],
  });
  const [sourceResolution, setSourceResolution] = useState<{
    context: string; entries: { path: string; resolvedPath?: string; error?: string }[];
  }>({ context: "", entries: [] });
  const [sourceSelectionMessage, setSourceSelectionMessage] = useState("");
  const sourceDefaultsRef = useRef("");
  const [sourceCheckVersion, setSourceCheckVersion] = useState(0);
  const [preparingOperation, setPreparingOperation] = useState(false);
  const preparingOperationRef = useRef(false);
  const [folderScopes, setFolderScopes] = useState<Record<string, string[]>>({});
  const [folderScopesReady, setFolderScopesReady] = useState(false);
  const [folderScopeSaving, setFolderScopeSaving] = useState(false);
  const [folderScopeError, setFolderScopeError] = useState("");
  const folderScopeDirtyRef = useRef(new Map<string, string[]>());
  const folderScopePendingRef = useRef(0);
  const [databaseActionBar, setDatabaseActionBar] = useState<HTMLElement | null>(null);
  const [albumEstimates, setAlbumEstimates] = useState<Record<string, { count?: number; error?: string }>>({});
  const [operationPaths, setOperationPaths] = useState({
    catalogDirectory: "", reportPath: "", trackDuplicateReportPath: "",
  });
  const [catalogInventory, setCatalogInventory] = useState<CatalogCollection[]>([]);
  const [inventorySupported, setCatalogInventorySupported] = useState<boolean | null>(null);
  const [catalogMaintenanceSupported, setCatalogMaintenanceSupported] = useState<boolean | null>(null);
  const [databaseSupported, setDatabaseSupported] = useState<boolean | null>(null);
  const [databaseRevision, setDatabaseRevision] = useState(0);
  const [inventoryLoading, setCatalogInventoryLoading] = useState(false);
  const [inventoryProgress, setInventoryProgress] = useState<WorkerProgressSnapshot | null>(null);
  const [inventoryContext, setInventoryContext] = useState("");
  const [catalogInventoryMessage, setCatalogInventoryMessage] = useState("");
  const [catalogManagerMessage, setCatalogManagerMessage] = useState("");
  const [catalogActionId, setCatalogActionId] = useState("");
  const [selectedCatalogPaths, setSelectedCatalogPaths] = useState<string[]>([]);
  const [catalogFilter, setCatalogFilter] = useState<"all" | "ready" | "unavailable">("ready");
  const catalogSelectionContext = useRef("");
  const refreshingCatalogInventory = useRef<{ context: string; promise: Promise<void> } | null>(null);
  const inventoryRequestVersion = useRef(0);
  const [reportRevision, setReportRevision] = useState(0);
  const [outputDirectory, setOutputDirectory] = useState("");
  const [configuredOutputDirectory, setConfiguredOutputDirectory] = useState("");
  const [configurationSnapshot, setConfigurationSnapshot] =
    useState<BackendConfigurationSnapshot | null>(null);
  const [configurationDraft, setConfigurationDraft] = useState<Record<string, unknown>>({});
  const [configurationText, setConfigurationText] = useState<Record<string, string>>({});
  const [configurationTab, setConfigurationTab] = useState("Library & paths");
  const [configurationMessage, setConfigurationMessage] = useState("");
  const [checkingUpgrade, setCheckingUpgrade] = useState(false);
  const [restoringDefaults, setRestoringDefaults] = useState(false);
  const [discoveringBackend, setDiscoveringBackend] = useState(false);
  const [options, setOptions] = useState<Record<string, string | boolean | number>>({
    target: "flac",
    mp3Quality: 0,
    opusBitrate: 160,
    aacBitrate: 256,
    tier: "catalog",
    jobs: 4,
    existingOutput: "stop",
    convertJobs: 0,
    convertErrorPolicy: "stop",
    convertMaxErrors: 10,
    catalogErrorPolicy: "stop",
    catalogMaxErrors: 10,
    playlists: false,
    splitCueSheets: false,
    lossySources: "skip",
    maxArtworkSize: 0,
    replayGain: "off",
    catalogExportFormat: "csv",
    catalogExportFields: "technical,normalizedTags,rawTags",
    catalogExportAudioFormat: "all",
    catalogExportFindingCodes: "",
  });
  const [catalogGroupOverrides, setCatalogGroupOverrides] =
    useState<Partial<Record<"rawTags" | "findings" | "integrity" | "signal", boolean>>>({});
  const [conversionPreset, setConversionPreset] = useState("");
  // FLAC settings edited for this session only; anything not listed follows the saved configuration.
  const [flacSession, setFlacSession] = useState<Record<string, unknown>>({});
  const [flacSessionJson, setFlacSessionJson] = useState<Record<string, string>>({});
  const [tagIssueResolutions, setTagIssueResolutions] =
    useState<Partial<Record<TagIssueKind, TagIssueAction>>>({});
  const [duplicateReport, setDuplicateReport] = useState<DuplicateReport | null>(null);
  const [loadedDuplicateReportPath, setLoadedDuplicateReportPath] = useState("");
  const [loadedDuplicateSetKey, setLoadedDuplicateSetKey] = useState("");
  const [loadedDuplicateAt, setLoadedDuplicateAt] = useState("");
  const [loadedDuplicateCollections, setLoadedDuplicateCollections] =
    useState<DuplicateCollectionSnapshot[]>([]);
  const [loadedDuplicateConfigRevision, setLoadedDuplicateConfigRevision] = useState("");
  const [loadedDuplicateCatalogContext, setLoadedDuplicateCatalogContext] = useState("");
  const [duplicateReportAvailable, setDuplicateReportAvailable] = useState(false);
  const duplicateReportAvailableRef = useRef(false);
  const duplicateResultsRef = useRef<HTMLElement>(null);
  // Remounts the review when the report's groups change; computed once per report, not on every log update.
  const duplicateReportKey = useMemo(
    () => duplicateReport?.groups.map((group) => group.albums.join("\n")).join("\n\n") ?? "",
    [duplicateReport],
  );
  // Reapplying a profile reuses the loaded report's profile-independent facts.
  const duplicateSelector = useRef<{ report: DuplicateReport; select: DuplicateAutoSelector } | null>(null);
  const duplicateSelectorFor = (report: DuplicateReport) => {
    if (duplicateSelector.current?.report !== report) {
      duplicateSelector.current = { report, select: createDuplicateAutoSelector(report) };
    }
    return duplicateSelector.current.select;
  };
  const duplicatePreparationRef = useRef<AbortController | null>(null);
  const duplicatePreparationContextRef = useRef("");
  const [duplicatePreparation, setDuplicatePreparation] = useState("");
  const [selectedDuplicatePaths, setSelectedDuplicatePaths] = useState<string[]>([]);
  const [copiedAlbums, setCopiedAlbums] = useState<string[]>([]);
  const [duplicateSelectionProfiles, setDuplicateSelectionProfiles] =
    useState<DuplicateSelectionProfiles | null>(null);
  const [savedDuplicateProfile, setSavedDuplicateProfile] = useState<DuplicateSelectionProfile | null>();
  const activeDuplicateProfileId = savedDuplicateProfile?.id ?? "";
  const [editingDuplicateProfileId, setEditingDuplicateProfileId] = useState("");
  const [duplicateProfileMessage, setDuplicateProfileMessage] = useState("");
  const [duplicateAutoSelection, setDuplicateAutoSelection] =
    useState<ReturnType<typeof autoSelectDuplicateAlbums> | null>(null);
  const [autoSelectedDuplicatePaths, setAutoSelectedDuplicatePaths] = useState<string[]>([]);
  const [manuallyChangedDuplicatePaths, setManuallyChangedDuplicatePaths] = useState<string[]>([]);
  const [runState, setRunState] = useState<RunState>("idle");
  const [runMessage, setRunMessage] = useState("Choose an operation to begin.");
  const [runOutput, setRunOutput] = useState("");
  const [runProgress, setRunProgress] = useState<WorkerProgressSnapshot | null>(null);
  const [catalogTimings, setCatalogTimings] = useState<Record<string, number>>({});
  const [catalogGuideOpen, setCatalogGuideOpen] = useState(false);
  const activeCatalogTimingRef = useRef<{ requestId: string; key: string } | null>(null);
  const runProgressRef = useRef<WorkerProgressSnapshot | null>(null);
  const [structuredAvailable, setStructuredAvailable] = useState<boolean | null>(null);
  const [runOperationLabel, setRunOperationLabel] = useState("Run status");
  const [elapsedMs, setElapsedMs] = useState(0);
  const runStartedAtRef = useRef(0);
  const [logsOpen, setLogsOpen] = useState(false);
  const logSheetRef = useRef<HTMLElement>(null);
  const viewLogsButtonRef = useRef<HTMLButtonElement>(null);
  const [activeRequest, setActiveRequest] = useState("");
  const activeRequestRef = useRef("");
  const activeModeRef = useRef<"preview" | "run">("run");
  const activeSourceRef = useRef(0);
  const previewVersionRef = useRef(0);
  const activePreviewVersionRef = useRef(0);
  const activeOperationRef = useRef<ActiveOperation | null>(null);
  const activeReportPathRef = useRef("");
  const activeOutputPathRef = useRef("");
  const activeFindContextRef = useRef<DuplicateFindContext | null>(null);
  const pendingFind = useRef<DuplicateFindContext | null>(null);
  const activeDuplicateCopyPathsRef = useRef<string[]>([]);
  const activeDuplicateCopyOutputRef = useRef("");
  const [previewReady, setPreviewReady] = useState(false);
  const [exportPreview, setExportPreview] = useState<{
    matchingTrackCount: number;
    scannedTrackCount: number;
    extractionCoverage: Record<string, { availableTracks: number; unavailableTracks: number }>;
    sampleTracks: Array<{ record?: { file?: { relativePath?: string; format?: string } } }>;
  } | null>(null);
  const [errorMessage, setErrorMessageState] = useState("");
  const [operationFailure, setOperationFailureState] = useState<OperationFailureDetails | null>(null);
  const [restoredNotifications, setRestoredNotifications] = useState<SessionNotification[]>([]);
  const [sessionStateReady, setSessionStateReady] = useState(false);
  const [sessionStateError, setSessionStateError] = useState("");
  const [expandedRestoredNotification, setExpandedRestoredNotification] = useState("");
  const currentNotificationItemsRef = useRef(new Map<string, SessionNotification>());
  function setErrorMessage(message: string, owner: Screen = screenRef.current) {
    setErrorMessageState(message);
    setErrorScreen(message ? owner : null);
  }
  function setOperationFailure(failure: OperationFailureDetails | null) {
    setOperationFailureState(failure);
    setOperationFailureScreen(failure ? runOwnerScreenRef.current ?? screenRef.current : null);
  }
  function setRunOwner(owner: Screen) {
    runOwnerScreenRef.current = owner;
    setRunOwnerScreen(owner);
  }
  const [pauseAvailable, setPauseAvailable] = useState(false);
  const [pauseRequested, setPauseRequested] = useState<PauseScope | null>(null);
  const pauseRequestedRef = useRef<PauseScope | null>(null);
  const activePauseScopeRef = useRef<PauseScope>("album");
  const [unfinishedWork, setUnfinishedWork] = useState<UnfinishedWork[]>([]);
  const [unfinishedWorkLoaded, setUnfinishedWorkLoaded] = useState(false);
  const [unfinishedMessage, setUnfinishedMessage] = useState("");
  const [dismissedWorkNotice, setDismissedWorkNotice] = useState("");
  const [refreshingUnfinishedWork, setRefreshingUnfinishedWork] = useState(true);
  const unfinishedRefreshSequence = useRef(0);
  const [dismissingWork, setDismissingWork] = useState(false);
  const [pendingResumeChanges, setPendingResumeChanges] = useState<{
    work: UnfinishedWork; skipSuspect: boolean; errorPolicy?: ResumeErrorPolicy;
  } | null>(null);
  const activeResumeRef = useRef<{
    work: UnfinishedWork; skipSuspect: boolean; errorPolicy?: ResumeErrorPolicy;
  } | null>(null);
  // Resume waiting for the user to choose between the page's error policy and the job's saved one.
  const [pendingResumePolicy, setPendingResumePolicy] = useState<{
    work: UnfinishedWork; skipSuspect: boolean;
  } | null>(null);
  const activeCatalogSubmissionRef = useRef<MassRemovalSubmittedRequest | null>(null);
  // The confirmed retry is valid only for the backend, configuration, output and database state that refused it.
  const [pendingMassRemoval, setPendingMassRemoval] =
    useState<(MassRemovalRetry & { context: string }) | null>(null);
  useEffect(() => { if (activeRequest) setPendingMassRemoval(null); }, [activeRequest]);

  async function refreshUnfinishedWork() {
    const sequence = ++unfinishedRefreshSequence.current;
    setRefreshingUnfinishedWork(true);
    try {
      const jobs = await window.audioLibrary.listUnfinishedWork();
      if (sequence !== unfinishedRefreshSequence.current) return;
      setUnfinishedWork(jobs);
      setUnfinishedWorkLoaded(true);
      setUnfinishedMessage("");
    } catch (error) {
      if (sequence !== unfinishedRefreshSequence.current) return;
      setUnfinishedMessage(`Could not read unfinished work: ${error instanceof Error ? error.message : String(error)}`);
    } finally {
      if (sequence === unfinishedRefreshSequence.current) setRefreshingUnfinishedWork(false);
    }
  }
  const refreshUnfinishedWorkRef = useRef(refreshUnfinishedWork);
  refreshUnfinishedWorkRef.current = refreshUnfinishedWork;
  const refreshCatalogInventoryRef = useRef<() => Promise<void>>(async () => {});
  const sourceLibrariesRef = useRef<ReturnType<typeof configuredLibraries>>([]);
  const catalogSummariesRef = useRef<{ requestId: string; summaries: CatalogRescanSummary[] }>({
    requestId: "", summaries: [],
  });
  const catalogContextKey = JSON.stringify([
    settings.backendPath, settings.configPath, outputDirectory, configurationSnapshot?.revision ?? "",
  ]);
  const catalogContextRef = useRef(catalogContextKey);
  catalogContextRef.current = catalogContextKey;
  useEffect(() => {
    setPendingMassRemoval((pending) => pending && pending.context !== catalogContextKey ? null : pending);
  }, [catalogContextKey]);
  const inventoryCurrent = inventoryContext === catalogContextKey;
  const catalogInventorySupported = inventoryCurrent ? inventorySupported : null;
  const catalogInventoryLoading = !inventoryCurrent || inventoryLoading;
  const catalogInventoryBlocked = catalogInventoryLoading || catalogInventorySupported !== true ||
    !!catalogInventoryMessage;

  async function refreshCatalogInventory() {
    const context = catalogContextKey;
    if (refreshingCatalogInventory.current?.context === context)
      return refreshingCatalogInventory.current.promise;
    const version = ++inventoryRequestVersion.current;
    let active = true;
    const current = () => active && version === inventoryRequestVersion.current && catalogContextRef.current === context;
    if (!inventoryCurrent) {
      setInventoryContext(context);
      setCatalogInventorySupported(null);
      setCatalogMaintenanceSupported(null);
      setDatabaseSupported(null);
      setCatalogInventory([]);
      setCatalogInventoryMessage("");
    }
    setCatalogInventoryLoading(true);
    setCatalogInventoryMessage("");
    setInventoryProgress(null);
    const promise = (async () => {
      try {
        const requestId = crypto.randomUUID();
        const result = await window.audioLibrary.listCatalogCollections(requestId, (progress) => {
          if (current() && progress.phase.startsWith("catalog.inventory")) setInventoryProgress(progress);
        });
        if (!current()) return;
        setInventoryContext(context);
        setCatalogInventorySupported(result.supported);
        setCatalogMaintenanceSupported(result.maintenanceSupported === true);
        setDatabaseSupported(result.databaseSupported === true);
        setCatalogInventory(result.collections);
        setCatalogInventoryMessage(result.supported ? "" : "The selected backend does not provide SQLite catalog inventory.");
        if (!result.supported) {
          catalogSelectionContext.current = "";
          setSelectedCatalogPaths([]);
        } else if (catalogSelectionContext.current !== context) {
          catalogSelectionContext.current = context;
          setSelectedCatalogPaths([]);
        } else {
          const readyPaths = new Set(result.collections
            .filter((collection) => collection.status === "ready")
            .map(catalogSelectionKey));
          setSelectedCatalogPaths((current) => current.filter((catalogPath) => readyPaths.has(catalogPath)));
        }
      } catch (error) {
        if (current()) {
          setInventoryContext(context);
          setCatalogInventoryMessage(error instanceof Error ? error.message : String(error));
        }
      } finally {
        if (version === inventoryRequestVersion.current) {
          refreshingCatalogInventory.current = null;
          if (current()) setCatalogInventoryLoading(false);
        }
        active = false;
      }
    })();
    refreshingCatalogInventory.current = { context, promise };
    return promise;
  }
  refreshCatalogInventoryRef.current = refreshCatalogInventory;

  const selectedOperation = screen === "settings" || screen === "catalogManager" || screen === "database" ||
    screen === "databaseMaintenance" ? null : screen;
  const databaseTab = databaseTabFor(screen);
  const usesCatalogInput = selectedOperation === "duplicates" ||
    selectedOperation === "trackDuplicates" || selectedOperation === "exportCatalogCsv";
  const usesConfiguredSources = selectedOperation === "convert" || selectedOperation === "catalog" ||
    selectedOperation === "repair" && !repairManualInput;
  const folderScopeKey = (operation: string, identity: string, root: string) =>
    JSON.stringify([settings.configPath.trim(), operation, identity, root]);
  async function loadFolderScopes() {
    setFolderScopesReady(false);
    setFolderScopeError("");
    try {
      const store = await window.audioLibrary.getFolderScopes();
      setFolderScopes(store.scopes);
      setFolderScopesReady(true);
    } catch (error) {
      setFolderScopeError(`Could not load saved folder selections: ${
        error instanceof Error ? error.message : String(error)}`);
    }
  }
  async function persistFolderScope(key: string, folders: string[]) {
    folderScopeDirtyRef.current.set(key, folders);
    folderScopePendingRef.current += 1;
    setFolderScopeSaving(true);
    try {
      await window.audioLibrary.saveFolderScope(key, folders);
      if (JSON.stringify(folderScopeDirtyRef.current.get(key)) === JSON.stringify(folders))
        folderScopeDirtyRef.current.delete(key);
      if (folderScopeDirtyRef.current.size === 0) setFolderScopeError("");
    } catch (error) {
      setFolderScopeError(`Could not save this folder selection: ${
        error instanceof Error ? error.message : String(error)}`);
    } finally {
      folderScopePendingRef.current -= 1;
      setFolderScopeSaving(folderScopePendingRef.current > 0);
    }
  }
  async function retryFolderScopePersistence() {
    if (!folderScopesReady) {
      await loadFolderScopes();
      return;
    }
    folderScopePendingRef.current += 1;
    setFolderScopeSaving(true);
    try {
      for (const [key, folders] of folderScopeDirtyRef.current) {
        await window.audioLibrary.saveFolderScope(key, folders);
        if (JSON.stringify(folderScopeDirtyRef.current.get(key)) === JSON.stringify(folders))
          folderScopeDirtyRef.current.delete(key);
      }
      if (folderScopeDirtyRef.current.size === 0) setFolderScopeError("");
    } catch (error) {
      setFolderScopeError(`Could not save this folder selection: ${
        error instanceof Error ? error.message : String(error)}`);
    } finally {
      folderScopePendingRef.current -= 1;
      setFolderScopeSaving(folderScopePendingRef.current > 0);
    }
  }
  const folderPicker = (identity: string, root: string, source: { inputPath: string } | { libraryId: string },
    disabled = false) => {
    if (!selectedOperation) return null;
    const key = folderScopeKey(selectedOperation, identity, root);
    return <FolderScopePicker key={key} source={source} disabled={disabled || isRunning || !folderScopesReady}
      excluded={folderScopes[key] ?? []}
      onChange={(folders) => {
        setFolderScopes((current) => ({ ...current, [key]: folders }));
        void persistFolderScope(key, folders);
      }} />;
  };
  const sourceLibraries = configuredLibraries(configurationValue(
    configurationSnapshot?.configuration ?? {}, "MediaDirectoryList"));
  const sourceRows = configuredLibraryRows(selectedOperation === "repair" && quickRepair && !sourceLibraries.some((library) =>
    library.mediaPath === quickRepair.sourcePath) ? [...sourceLibraries, {
      mediaPath: quickRepair.sourcePath, mediaName: "Failed job's library", isActive: false,
    }] : sourceLibraries);
  const activeSourceOverrides = selectedOperation === "repair" ? repairSourceOverrides : sourceOverrides;
  const sourceDefaultsKey = JSON.stringify([settings.configPath,
    sourceRows.map(({ key, library }) => [key, library.LibraryId, library.isActive !== false])]);
  const sourceResolutionKey = JSON.stringify([sourceDefaultsKey,
    sourceCheckVersion,
    [...new Set(sourceRows.flatMap(({ library }) => library.mediaPath?.trim() ? [library.mediaPath] : []))]]);
  const sourceSelectionReady = sourceResolution.context === sourceResolutionKey;
  const resolvedSources = new Map(sourceResolution.entries.map((entry) => [entry.path, entry]));
  const sourceSettingsIssues = sourceSelectionReady && (sourceResolution.entries.some((entry) => entry.error) ||
    sourceRows.some(({ library }) => !library.mediaPath?.trim()) ||
    findSourcePathConflicts(sourceRows.map(({ library }) => ({
      path: library.mediaPath ?? "", resolvedPath: resolvedSources.get(library.mediaPath ?? "")?.resolvedPath,
    }))).length > 0);
  sourceLibrariesRef.current = sourceLibraries;
  const presets = conversionPresets(configurationValue(configurationSnapshot?.configuration ?? {}, "Presets"));
  const flacOverrideResult = useMemo(
    () => buildFlacOverrides(configurationSnapshot?.configuration ?? {}, flacSession, flacSessionJson),
    [configurationSnapshot, flacSession, flacSessionJson]);
  const selectedRows = sourceRows.filter(({ key, library }) => library.mediaPath?.trim() &&
    sourceSelectionReady && !resolvedSources.get(library.mediaPath)?.error &&
    (activeSourceOverrides[key] ?? library.isActive !== false));
  const selectedSources = selectedRows.map(({ library }) => library.mediaPath!);
  const selectedSourceIds = selectedRows
    .map(({ library }) => library.LibraryId)
    .filter((id): id is string => typeof id === "string" && id.trim().length > 0);
  const inputFolderExclusions = selectedRows.map(({ key, library }) => {
    const identity = typeof library.LibraryId === "string" && library.LibraryId.trim()
      ? library.LibraryId : key;
    return folderScopes[folderScopeKey(selectedOperation ?? "", identity, library.mediaPath!)] ?? [];
  });
  const catalogTimingKey = (tier: string) => JSON.stringify([
    settings.backendPath, settings.configPath, configurationSnapshot?.revision ?? "",
    selectedRows.map(({ library }, index) => [library.LibraryId, library.mediaPath, inputFolderExclusions[index]]),
    tier, options.fullRescan === true, catalogGroupOverrides, options.exportJson === true, options.archiveFlacMetadata,
    outputDirectory,
  ]);
  const selectedSourcesKey = JSON.stringify([selectedRows.map(({ key }) => key), inputFolderExclusions]);
  const sourcePathConflicts = findSourcePathConflicts(selectedRows.map(({ key, library }) => ({
    key,
    name: library.mediaName || library.mediaPath || "Unnamed library",
    path: library.mediaPath ?? "",
    resolvedPath: resolvedSources.get(library.mediaPath ?? "")?.resolvedPath,
  })));
  const savedSourceConflicts = selectedOperation === "catalog" && inventoryCurrent
    ? catalogInventory.filter((saved) => saved.lifecycleState && selectedRows.some(({ library }) =>
      library.LibraryId !== saved.libraryId && (
        saved.conflicts?.some((conflict) => conflict.libraryId === library.LibraryId) ||
        findSourcePathConflicts([{ path: library.mediaPath ?? "",
          resolvedPath: resolvedSources.get(library.mediaPath ?? "")?.resolvedPath },
        { path: saved.sourcePath }]).length > 0)))
    : [];
  const estimatePathsKey = JSON.stringify([...new Set([
    ...sourceLibraries,
    ...configuredLibraries(configurationDraft.MediaDirectoryList),
  ].flatMap((library) => library.mediaPath?.trim() ? [library.mediaPath] : []))]);
  const operationSourcePath = usesConfiguredSources ? selectedSources[0] ?? "" : audioInputPath;
  const catalogSourcePath = selectedSources[0] ?? audioInputPath;
  const selectedCatalogs = (inventoryCurrent ? catalogInventory : []).filter((collection) =>
    collection.status === "ready" && selectedCatalogPaths.includes(collection.libraryId));
  const selectedCatalogPathConflicts = findSourcePathConflicts(selectedCatalogs.flatMap((collection) =>
    typeof collection.sourcePath === "string" && collection.sourcePath.trim()
      ? [{ name: collection.name || collection.sourcePath, path: collection.sourcePath }]
      : []));
  const selectedCatalogPathWarning = selectedCatalogPathConflicts.map((conflict) =>
    conflict.kind === "same-path"
      ? `Selected catalog collections "${conflict.first.name}" and "${conflict.second.name}" use the same source path.`
      : `Selected catalog collections overlap: "${conflict.parent.path}" contains "${conflict.child.path}". ` +
        "They may include the same files.")
    .join("\n");
  const selectedCatalogIds = selectedCatalogs.map(catalogSelectionKey);
  const catalogFolderExclusions = Object.fromEntries(selectedCatalogs.flatMap((collection) => {
    const id = catalogSelectionKey(collection);
    const folders = folderScopes[folderScopeKey(selectedOperation ?? "", id, collection.sourcePath)];
    return folders?.length ? [[id, folders] as const] : [];
  }));
  const hasCatalogFolderExclusions = Object.keys(catalogFolderExclusions).length > 0;
  const repairFolderExclusions = selectedOperation === "repair" ? repairManualInput
    ? folderScopes[folderScopeKey("repair", "repair", audioInputPath)] ?? []
    : inputFolderExclusions[0] ?? [] : [];
  const folderPreviewKey = JSON.stringify([catalogFolderExclusions, repairFolderExclusions]);
  const inputPath = usesCatalogInput ? selectedCatalogIds[0] ?? "" : operationSourcePath;
  const readyCatalogCount = catalogInventory.filter((collection) => collection.status === "ready").length;
  const catalogFilterOptions = [
    { value: "ready", label: "Ready only", count: readyCatalogCount },
    { value: "unavailable", label: "Not ready", count: catalogInventory.length - readyCatalogCount },
    { value: "all", label: "All collections", count: catalogInventory.length },
  ] as const;
  const visibleCatalogs = catalogInventory.filter((collection) => catalogFilter === "all" ||
    (catalogFilter === "ready") === (collection.status === "ready"));
  const catalogSetKey = selectedCatalogs.length > 0
    ? JSON.stringify({
      configRevision: configurationSnapshot?.revision ?? "",
      collections: selectedCatalogs.map((collection) =>
        ({ catalogPath: catalogSelectionKey(collection), contentKey: collection.contentKey,
          excludedFolders: catalogFolderExclusions[catalogSelectionKey(collection)] ?? [] }))
        .sort((left, right) => left.catalogPath.localeCompare(right.catalogPath)),
    })
    : "";
  const usesCatalogPicker = usesCatalogInput && catalogInventorySupported === true;
  const repairCatalogCandidates = inventoryCurrent
    ? catalogInventory.filter((collection) => collection.status === "ready" &&
      collection.sourcePath.replace(/[\\/]+$/, "") === inputPath.trim().replace(/[\\/]+$/, ""))
    : [];
  const repairCatalogFilterSelected = String(options.catalogLibraryId ?? "").trim().length > 0;
  const duplicateReportFreshness = duplicateReport && usesCatalogPicker
      ? (() => {
        if (!inventoryCurrent || catalogInventoryLoading || inventorySupported !== true)
          return {
            state: catalogInventoryMessage ? "unverified" as const : "checking" as const,
            reasons: catalogInventoryMessage
              ? ["The current collection list could not be verified."]
              : ["Checking the current collection list."],
          };

        const reasons: string[] = [];
        const submittedPaths = loadedDuplicateCollections.map(({ catalogPath }) => catalogPath).sort();
        const currentPaths = [...selectedCatalogPaths].sort();
        if (JSON.stringify(submittedPaths) !== JSON.stringify(currentPaths)) {
          const submittedSet = new Set(submittedPaths);
          const currentSet = new Set(currentPaths);
          const added = selectedCatalogs.filter((collection) => !submittedSet.has(catalogSelectionKey(collection)))
            .map(({ name }) => name);
          const removed = loadedDuplicateCollections.filter(({ catalogPath }) => !currentSet.has(catalogPath))
            .map(({ name }) => name);
          const changes = [
            added.length ? `added ${added.join(", ")}` : "",
            removed.length ? `removed ${removed.join(", ")}` : "",
          ].filter(Boolean).join("; ");
          reasons.push(`The selected collections changed${changes ? ` (${changes})` : ""}.`);
        }

        if ((configurationSnapshot?.revision ?? "") !== loadedDuplicateConfigRevision)
          reasons.push("Matching settings changed since this search.");
        if (catalogContextKey !== loadedDuplicateCatalogContext)
          reasons.push("The backend or output folder changed since this search.");

        const currentByPath = new Map(catalogInventory.map((collection) => [catalogSelectionKey(collection), collection]));
        const changedCollections = loadedDuplicateCollections.filter((previous) => {
          const current = currentByPath.get(previous.catalogPath);
          return !current || current.status !== "ready" || current.contentKey !== previous.contentKey;
        });
        if (changedCollections.length > 0) {
          reasons.push(`Catalog contents changed or are no longer ready for ${changedCollections
            .map(({ name }) => name).join(", ")}.`);
        }

        if (loadedDuplicateSetKey !== catalogSetKey && reasons.length === 0)
          reasons.push("The selected collections, folder exclusions or configuration changed.");

        return { state: reasons.length === 0 ? "current" as const : "outdated" as const, reasons };
      })()
      : duplicateReport
        ? { state: "current" as const, reasons: [] as string[] }
        : null;
  const duplicateReportOutdated = duplicateReportFreshness?.state === "outdated" ||
    duplicateReportFreshness?.state === "unverified";
  const duplicateReportMatchesSelection = !usesCatalogPicker ||
    (!!catalogSetKey && loadedDuplicateSetKey === catalogSetKey &&
      duplicateReportFreshness?.state === "current");
  const resultCatalogPaths = new Set(loadedDuplicateCollections.map(({ catalogPath }) => catalogPath));
  const duplicateInputsPending = catalogInventoryBlocked;
  const inventoryDetail = inventoryCurrent && inventoryProgress
    ? `${inventoryProgress.label || "Checking catalogs"}${inventoryProgress.detail ? ` — ${inventoryProgress.detail}` : ""}` +
      ": " +
      `${inventoryProgress.completed.toLocaleString()}${inventoryProgress.total === null ? "" :
        ` / ${inventoryProgress.total.toLocaleString()}`} ${inventoryProgress.unit}`
    : "";
  const duplicateLoadingMessage = catalogInventoryLoading
    ? `Checking catalog readiness… ${inventoryDetail || "Large catalogs may take a while; no audio is rescanned."}`
    : duplicatePreparation;
  const reportPath = typeof options.reportPath === "string" ? options.reportPath : operationPaths.reportPath;
  const trackDuplicateReportPath = typeof options.trackDuplicateReportPath === "string"
    ? options.trackDuplicateReportPath : operationPaths.trackDuplicateReportPath;
  const metadata = selectedOperation ? operationInfo[selectedOperation] : null;
  const pageTitle = databaseTab ? "Database" : metadata?.title ?? "Settings";
  const pageRunState: RunState = runOwnerScreen === screen ? runState : "idle";
  const taskTitle = (owner: SessionNotificationOwner) => owner in operationInfo
    ? operationInfo[owner as WorkflowOperation].title
    : owner === "catalogManager" ? "Saved collections"
      : owner === "database" || owner === "databaseMaintenance" ? "Database" : "Settings";
  const workScreen = (work: UnfinishedWork): SessionNotificationOwner => work.operation === "scan" ? "catalog"
    : work.operation in operationInfo ? work.operation as SessionNotificationOwner : "catalog";
  const restoredResumeJobs = new Map(unfinishedWork.map((work) => [work.jobId, work]));
  const visibleRestoredNotifications = restoredNotifications.filter((item) =>
    item.kind !== "resumeSettingsChanged" ||
    (unfinishedWorkLoaded && restoredResumeJobs.has(item.jobId)));
  const pageUnfinishedWork = unfinishedWork.filter((work) => workScreen(work) === screen);
  const otherUnfinishedWork = [...unfinishedWork.reduce((owners, work) => {
    const owner = workScreen(work);
    if (owner !== screen) owners.set(owner, (owners.get(owner) ?? 0) + 1);
    return owners;
  }, new Map<SessionNotificationOwner, number>())];
  const pageResumeChanges = pendingResumeChanges && workScreen(pendingResumeChanges.work) === screen
    ? pendingResumeChanges : null;
  const pageResumePolicy = pendingResumePolicy && workScreen(pendingResumePolicy.work) === screen &&
    pageUnfinishedWork.some((work) => work.jobId === pendingResumePolicy.work.jobId) ? pendingResumePolicy : null;
  const notificationsRef = useRef<HTMLDetailsElement>(null);
  const notificationsDrawerId = useId();
  const [notificationsOpen, setNotificationsOpen] = useState(false);
  const notificationCount = Number(Boolean(operationFailure)) + Number(Boolean(errorMessage)) +
    Number(Boolean(folderScopeError) || !folderScopesReady || folderScopeSaving) +
    Number(Boolean(sessionStateError)) + visibleRestoredNotifications.length +
    (!activeRequest ? unfinishedWork.length + Number(Boolean(unfinishedMessage)) +
      Number(Boolean(dismissedWorkNotice)) + Number(refreshingUnfinishedWork || dismissingWork) +
      Number(Boolean(pendingResumeChanges)) : 0);
  const priorityJobs = !activeRequest ? unfinishedWork.filter((work) =>
    work.status === "interrupted" || work.status === "failed" || work.status === "failed-items" ||
    work.status === "stale" ||
    (work.status === "paused" && Boolean(work.pauseReason) && work.pauseReason !== "user")) : [];
  const priorityNotices = [
    ...(operationFailure
      ? [`${taskTitle(operationFailureScreen ?? screen)}: ${operationFailure.message}`] : []),
    ...(errorMessage ? [`${taskTitle(errorScreen ?? screen)}: ${errorMessage}`] : []),
    ...(folderScopeError ? [`Folder selections: ${folderScopeError}`] : []),
    ...(!activeRequest && unfinishedMessage ? [unfinishedMessage] : []),
    ...(!activeRequest && pendingResumeChanges
      ? [`${taskTitle(workScreen(pendingResumeChanges.work))}: Output-shaping settings changed. Review before resuming.`] : []),
    ...priorityJobs.map((work) => `${taskTitle(workScreen(work))}: ${describeUnfinishedWork(work)}`),
    ...visibleRestoredNotifications
      .filter((item) => item.kind !== "dismissedJob")
      .map((item) => describeSessionNotification(item, taskTitle)),
    ...(sessionStateError ? [`Saved session state: ${sessionStateError}`] : []),
  ];
  const priorityIsError = Boolean(operationFailure || errorMessage || folderScopeError ||
    (!activeRequest && unfinishedMessage) || sessionStateError ||
    priorityJobs.some((work) => work.status === "failed" || work.status === "failed-items") ||
    visibleRestoredNotifications.some((item) =>
      item.kind === "operationFailure" || item.kind === "taskError" || item.kind === "restoreWarning"));
  const notificationPersistenceVersion = useRef(0);
  useEffect(() => {
    let active = true;
    void window.audioLibrary.getSessionState().then(({ state }) => {
      if (!active) return;
      setRestoredNotifications(state.notifications);
      setSessionStateReady(true);
    }).catch((error: unknown) => {
      if (!active) return;
      setSessionStateError(`Could not restore saved notifications: ${
        error instanceof Error ? error.message : String(error)}`);
      setSessionStateReady(true);
    });
    const unsubscribe = window.audioLibrary.onSessionStateError(({ message }) => {
      if (active) setSessionStateError(message);
    });
    return () => {
      active = false;
      unsubscribe();
    };
  }, []);
  useEffect(() => {
    if (!sessionStateReady || !unfinishedWorkLoaded) return;
    setRestoredNotifications((current) => {
      const next = current.filter((item) => item.kind !== "resumeSettingsChanged" ||
        restoredResumeJobs.has(item.jobId));
      return next.length === current.length ? current : next;
    });
  }, [sessionStateReady, unfinishedWorkLoaded, unfinishedWork]);
  useEffect(() => {
    if (!sessionStateReady) return;
    const priorItems = currentNotificationItemsRef.current;
    const currentItems = new Map<string, SessionNotification>();
    const now = new Date().toISOString();
    const connection = { backendPath: settings.backendPath, configPath: settings.configPath };
    const createItem = <T extends SessionNotification>(
      key: string, value: (base: Pick<SessionNotification, "id" | "createdAt" | "connection">) => T,
    ): T => {
      const previous = priorItems.get(key);
      const item = value({
        id: previous?.id ?? crypto.randomUUID(),
        createdAt: previous?.createdAt ?? now,
        connection: previous?.connection ?? connection,
      });
      currentItems.set(key, item);
      return item;
    };
    if (operationFailure) {
      createItem("operationFailure", (base) => ({
        ...base,
        kind: "operationFailure",
        owner: operationFailureScreen ?? screen,
        message: operationFailure.message,
        diagnostics: operationFailure.diagnostics.map(({ message, path, actions }) => ({
          message, ...(path ? { path } : {}), actions,
        })),
        rawDiagnostics: operationFailure.rawDiagnostics,
      }));
    }
    if (errorMessage) {
      createItem("taskError", (base) => ({
        ...base, kind: "taskError", owner: errorScreen ?? screen, message: errorMessage,
      }));
    }
    if (dismissedWorkNotice) {
      createItem("dismissedJob", (base) => ({ ...base, kind: "dismissedJob", message: dismissedWorkNotice }));
    }
    if (pendingResumeChanges) {
      createItem("resumeSettingsChanged", (base) => ({
        ...base,
        kind: "resumeSettingsChanged",
        owner: workScreen(pendingResumeChanges.work),
        jobId: pendingResumeChanges.work.jobId,
        skipSuspect: pendingResumeChanges.skipSuspect,
      }));
    }
    currentNotificationItemsRef.current = currentItems;
    const version = ++notificationPersistenceVersion.current;
    void window.audioLibrary.saveSessionNotifications([
      ...restoredNotifications,
      ...currentItems.values(),
    ]).then(() => {
      if (version === notificationPersistenceVersion.current) setSessionStateError("");
    }).catch((error: unknown) => {
      if (version === notificationPersistenceVersion.current) {
        setSessionStateError(`Could not save notifications: ${
          error instanceof Error ? error.message : String(error)}`);
      }
    });
  }, [sessionStateReady, restoredNotifications, operationFailure, operationFailureScreen,
    errorMessage, errorScreen, dismissedWorkNotice, pendingResumeChanges, screen, settings.backendPath,
    settings.configPath, activeRequest]);
  useEffect(() => {
    const center = notificationsRef.current;
    if (notificationCount !== 0 || !center?.open) return;
    const restoreFocus = center.contains(document.activeElement);
    center.open = false;
    if (restoreFocus) center.querySelector("summary")?.focus();
  }, [notificationCount]);
  useEffect(() => {
    if (notificationsRef.current &&
        (operationFailure || errorMessage || folderScopeError || unfinishedMessage || pendingResumeChanges)) {
      notificationsRef.current.open = true;
    }
  }, [operationFailure, errorMessage, folderScopeError, unfinishedMessage, pendingResumeChanges]);
  const pageDescription = databaseTab
    ? "Inspect, export and maintain the shared SQLite catalog, including collections no longer in Settings."
    : metadata?.description ?? "Choose the backend executable and local paths used by this desktop client.";
  const savedCollectionCount = catalogInventory.filter((collection) => collection.lifecycleState !== "").length;

  async function openDatabaseTab(tab: DatabaseTab) {
    setCatalogManagerMessage("");
    setScreen(databaseTabScreens[tab]);
    if (tab === "overview" || tab === "collections") await refreshCatalogInventory();
  }

  function databaseChanged() {
    setPendingMassRemoval(null);
    setDatabaseRevision((revision) => revision + 1);
    void refreshCatalogInventory();
  }

  /** Points the matching Settings source at the relocated root so the inventory stays valid. */
  async function updateRelocatedSource(libraryId: string, sourcePath: string) {
    const snapshot = await window.audioLibrary.readBackendConfiguration();
    const editor = configurationEditorState(snapshot.configuration);
    const libraries = configuredLibraries(editor.draft.MediaDirectoryList);
    if (!libraries.some((library) => library.LibraryId === libraryId))
      return "It is not in Settings; use Add back to Settings to scan it again.";
    const patch = buildConfigurationPatch(snapshot.configuration, {
      ...editor.draft,
      MediaDirectoryList: libraries.map((library) =>
        library.LibraryId === libraryId ? { ...library, mediaPath: sourcePath } : library),
    }, editor.text);
    await window.audioLibrary.validateBackendConfiguration(snapshot.revision, patch);
    const saved = await window.audioLibrary.saveBackendConfiguration(snapshot.revision, patch);
    showConfigurationSnapshot(saved);
    return "The Settings source was updated.";
  }

  function rescanCollection(libraryId: string, deep: boolean) {
    setSourceOverrides(Object.fromEntries(sourceRows.map(({ key, library }) =>
      [key, library.LibraryId === libraryId])));
    setOption("fullRescan", deep);
    setScreen("catalog");
  }

  /** Prepares a quick rescan of the collections with unreadable tracks; the user starts it as usual. */
  function retryUnreadableTracks(libraryIds: string[]) {
    const ids = new Set(libraryIds);
    setSourceOverrides(Object.fromEntries(sourceRows.map(({ key, library }) =>
      [key, ids.has(String(library.LibraryId))])));
    setOption("fullRescan", false);
    if (errorPolicyOf(options.catalogErrorPolicy) === "stop") setOption("catalogErrorPolicy", "continue");
    setScreen("catalog");
  }

  async function forgetSavedCollection(collection: CatalogCollection) {
    if (!window.confirm(
      `Exclude "${collection.name}" from duplicate matching?\n\n` +
      `Its ${collection.albumCount} albums and ${collection.trackCount} tracks remain saved. ` +
      `Its source root will still block overlapping collections. This does not remove source files or exports.`))
      return;
    setCatalogActionId(collection.libraryId);
    setCatalogManagerMessage("");
    try {
      const message = await window.audioLibrary.forgetCatalogCollection(
        collection.libraryId, String(collection.generation));
      setCatalogManagerMessage(message || "Collection excluded from matching. Its records and root reservation remain.");
      await refreshCatalogInventory();
    } catch (error) {
      setCatalogManagerMessage(error instanceof Error ? error.message : String(error));
    } finally {
      setCatalogActionId("");
    }
  }

  async function deleteSavedCollection(collection: CatalogCollection) {
    if (!window.confirm(
      `Permanently remove saved catalog data for "${collection.name}"?\n\n` +
      `Source: ${collection.sourcePath}\nAlbums: ${collection.albumCount} · Tracks: ${collection.trackCount}\n\n` +
      `A verified SQLite backup is required first. This removes database records only; it does not delete source ` +
      `audio, JSON exports, or metadata archives. The source entry in Settings will remain.`))
      return;
    setCatalogActionId(collection.libraryId);
    setCatalogManagerMessage("");
    try {
      const message = await window.audioLibrary.deleteCatalogCollection(
        collection.libraryId, String(collection.generation), collection.name);
      if (message === null) return;
      setCatalogManagerMessage(message || "Saved catalog data removed after backup.");
      await refreshCatalogInventory();
    } catch (error) {
      setCatalogManagerMessage(error instanceof Error ? error.message : String(error));
    } finally {
      setCatalogActionId("");
    }
  }

  async function reconnectSavedCollection(collection: CatalogCollection) {
    setCatalogActionId(collection.libraryId);
    setCatalogManagerMessage("");
    try {
      const snapshot = await window.audioLibrary.readBackendConfiguration();
      const editor = configurationEditorState(snapshot.configuration);
      const libraries = configuredLibraries(editor.draft.MediaDirectoryList);
      const existing = libraries.find((library) => library.LibraryId === collection.libraryId);
      if (existing) {
        setCatalogManagerMessage("This collection ID is already present in Settings. Refresh the settings list.");
        return;
      }
      const patch = buildConfigurationPatch(snapshot.configuration, {
        ...editor.draft,
        MediaDirectoryList: [...libraries, {
          isActive: true, mediaPath: collection.sourcePath, mediaName: collection.name,
          LibraryId: collection.libraryId,
        }],
      }, editor.text);
      await window.audioLibrary.validateBackendConfiguration(snapshot.revision, patch);
      const saved = await window.audioLibrary.saveBackendConfiguration(snapshot.revision, patch);
      showConfigurationSnapshot(saved);
      setCatalogManagerMessage(`"${collection.name}" was added to Settings using its existing collection ID.`);
      await refreshCatalogInventory();
    } catch (error) {
      setCatalogManagerMessage(error instanceof Error ? error.message : String(error));
    } finally {
      setCatalogActionId("");
    }
  }

  async function confirmSourceRemoval(library: ConfiguredLibrary) {
    const saved = catalogInventory.find((collection) => collection.libraryId === library.LibraryId &&
      collection.lifecycleState !== "");
    const savedNote = saved
      ? `Its saved catalog has ${saved.albumCount} albums and ${saved.trackCount} tracks.`
      : "If this source has already been cataloged, its saved database records will remain.";
    return window.confirm(
      `Remove "${library.mediaName || library.mediaPath}" from Settings only?\n\n${savedNote} ` +
      `Saved catalog data can block a later overlapping source.       To remove database records, use Database > ` +
            `Collections; a backup is required. The source folder is never deleted.`
    );
  }

  function clearDuplicateResults() {
    cancelDuplicatePreparation();
    duplicateReportAvailableRef.current = false;
    setDuplicateReportAvailable(false);
    pendingFind.current = null;
    duplicateSelector.current = null;
    setDuplicateReport(null);
    setLoadedDuplicateReportPath("");
    setLoadedDuplicateSetKey("");
    setLoadedDuplicateAt("");
    setLoadedDuplicateCollections([]);
    setLoadedDuplicateConfigRevision("");
    setLoadedDuplicateCatalogContext("");
    setSelectedDuplicatePaths([]);
    setCopiedAlbums([]);
    setDuplicateAutoSelection(null);
    setAutoSelectedDuplicatePaths([]);
    setManuallyChangedDuplicatePaths([]);
  }

  function closeDuplicateResults() {
    clearDuplicateResults();
    setErrorMessage("");
    void window.audioLibrary.closeDuplicateReport().catch((error: unknown) => {
      setErrorMessage(`Could not unload the results: ${error instanceof Error ? error.message : String(error)}`,
        "duplicates");
    });
  }

  function setCatalogSelected(catalogPath: string, checked: boolean) {
    if (checked) {
      const candidates = catalogInventory.filter((collection) =>
        collection.libraryId === catalogPath || selectedCatalogPaths.includes(collection.libraryId));
      if (findSourcePathConflicts(candidates.map((collection) => ({
        path: collection.sourcePath, name: collection.name,
      }))).length) {
        setErrorMessage("Cannot select this collection because its source folder overlaps another selected collection. Deselect the other collection first.");
        return;
      }
    }
    const paths = checked
      ? [...selectedCatalogPaths.filter((path) => path !== catalogPath), catalogPath]
      : selectedCatalogPaths.filter((path) => path !== catalogPath);
    setSelectedCatalogPaths(paths);
    if (selectedOperation === "exportCatalogCsv") {
      setPreviewReady(false);
      setExportPreview(null);
    }
  }

  useEffect(() => {
    if (usesConfiguredSources && operationSourcePath) setAudioInputPath(operationSourcePath);
  }, [usesConfiguredSources, operationSourcePath]);

  useEffect(() => {
    let active = true;
    const [, , paths]: [string, number, string[]] = JSON.parse(sourceResolutionKey);
    setSourceSelectionMessage("");
    void window.audioLibrary.resolveSourcePaths(paths).then((entries) => {
      if (!active) return;
      const resolved = new Map(entries.map((entry) => [entry.path, entry]));
      const defaultsChanged = sourceDefaultsRef.current !== sourceDefaultsKey;
      const overrides = sourceOverrides;
      const candidates = sourceRows.filter(({ key, library }) =>
        overrides[key] ?? library.isActive !== false);
      const conflicts = findSourcePathConflicts(candidates.map(({ key, library }) => ({
        key, name: library.mediaName || library.mediaPath || "Unnamed library", path: library.mediaPath ?? "",
        enabled: library.isActive !== false,
        resolvedPath: resolved.get(library.mediaPath ?? "")?.resolvedPath,
      })));
      const unchecked = conflicts.flatMap((conflict) => conflict.kind === "same-path"
        ? [conflict.first, conflict.second] : [conflict.parent, conflict.child]);
      sourceDefaultsRef.current = sourceDefaultsKey;
      setSourceOverrides({ ...overrides, ...Object.fromEntries(unchecked.map((entry) => [entry.key, false])) });
      if (defaultsChanged) {
        const initialConflicts = findSourcePathConflicts(sourceRows.filter(({ library }) => library.isActive !== false)
          .map(({ key, library }) => ({ key, path: library.mediaPath ?? "",
            resolvedPath: resolved.get(library.mediaPath ?? "")?.resolvedPath })));
        const initialUnchecked = initialConflicts.flatMap((conflict) => conflict.kind === "same-path"
          ? [conflict.first, conflict.second] : [conflict.parent, conflict.child]);
        setRepairSourceOverrides((current) => ({
          ...current, ...Object.fromEntries(initialUnchecked.map((entry) => [entry.key, false])),
        }));
      }
      setSourceResolution({ context: sourceResolutionKey, entries });
      setSourceSelectionMessage([
        ...(unchecked.length ? [`${defaultsChanged && unchecked.every((entry) => entry.enabled)
          ? "Some collections enabled in Settings overlap" :
          "Some selected source folders now overlap"} and were left unchecked for this session: ${[...new Set(unchecked.map((entry) =>
          entry.name))].join(", ")}. Select one collection from each overlapping group for this run, or correct their enabled selections in Settings. Settings were not changed.`] : []),
        ...candidates.flatMap(({ library }) => !library.mediaPath?.trim() ||
          resolved.get(library.mediaPath)?.error
          ? [`"${library.mediaName || library.mediaPath || "Unnamed library"}" is unavailable and cannot be selected for this run. Review its source folder in Settings or use Recheck source folders.`] : []),
      ].join("\n"));
    }).catch((error: unknown) => {
      if (active) setSourceSelectionMessage(`Could not check source folders: ${error instanceof Error ? error.message : String(error)}. Use Recheck source folders to retry.`);
    });
    return () => { active = false; };
  }, [sourceResolutionKey]);

  function setSourceSelected(key: string, checked: boolean) {
    if (checked) {
      const rows = sourceRows.filter((row) => row.key === key || selectedRows.some((selected) => selected.key === row.key));
      const conflicts = findSourcePathConflicts(rows.map(({ library }) => ({
        name: library.mediaName || library.mediaPath || "Unnamed library", path: library.mediaPath ?? "",
        resolvedPath: resolvedSources.get(library.mediaPath ?? "")?.resolvedPath,
      })));
      if (conflicts.length) {
        const conflict = conflicts[0];
        const first = conflict.kind === "same-path" ? conflict.first : conflict.parent;
        const second = conflict.kind === "same-path" ? conflict.second : conflict.child;
        setSourceSelectionMessage(`Cannot select "${first.name}" and "${second.name}" together because both include "${conflict.kind === "same-path" ? first.path : second.path}". Deselect the other collection first. Settings were not changed.`);
        return;
      }
      if (selectedOperation === "repair" && quickRepair && checked &&
          sourceRows.find((row) => row.key === key)?.library.mediaPath !== quickRepair.sourcePath) {
        if (!window.confirm("Clear the targeted repair selection and inspect the selected libraries instead?")) return;
        setQuickRepair(null);
      }
    }
    setSourceSelectionMessage("");
    if (selectedOperation === "repair")
      setRepairSourceOverrides((current) => ({ ...current, [key]: checked }));
    else setSourceOverrides((current) => ({ ...current, [key]: checked }));
  }

  useEffect(() => {
    let active = true;
    setAlbumEstimates({});
    const timer = window.setTimeout(() => {
      const paths: string[] = JSON.parse(estimatePathsKey);
      void window.audioLibrary.estimateSourceAlbums(paths).then((estimates) => {
        if (active) setAlbumEstimates(Object.fromEntries(estimates.map((value) => [value.path, value])));
      }).catch((error: unknown) => {
        if (active) setAlbumEstimates(Object.fromEntries(paths.map((path) =>
          [path, { error: error instanceof Error ? error.message : String(error) }])));
      });
    }, 300);
    return () => { active = false; window.clearTimeout(timer); };
  }, [estimatePathsKey]);

  useEffect(() => {
    void loadFolderScopes();
  }, []);

  useEffect(() => {
    void window.audioLibrary.getSettings().then((value) => {
      setSettings(value);
      setSettingsDraft(value);
      setOutputDirectory(value.outputDirectory);
      setAudioInputPath(value.libraryPath);
      if (value.backendPath) {
        void loadBackendConfiguration(value.backendPath, value.configPath, false);
        void refreshUnfinishedWorkRef.current();
      } else {
        setRefreshingUnfinishedWork(false);
        setScreen("settings");
        setConfigurationMessage("Choose or discover the backend, then use an existing configuration or create one from defaults.");
      }
    }).catch((error: unknown) => {
      setRefreshingUnfinishedWork(false);
      setErrorMessage(error instanceof Error ? error.message : String(error), "settings");
    });
  }, []);

  useEffect(() => {
    if (selectedOperation !== "duplicates" && selectedOperation !== "trackDuplicates" &&
        selectedOperation !== "exportCatalogCsv" && selectedOperation !== "repair" &&
        selectedOperation !== "catalog") return;
    void refreshCatalogInventoryRef.current();
  }, [selectedOperation, catalogContextKey]);

  function showSavedDuplicateProfiles(value: DuplicateSelectionProfiles) {
    const profile = value.profiles.find((item) => item.id === value.activeProfileId);
    if (!profile) throw new Error("The active duplicate-selection profile does not exist.");
    setSavedDuplicateProfile(profile);
    setDuplicateSelectionProfiles(value);
  }

  useEffect(() => {
    void window.audioLibrary.getDuplicateSelectionProfiles().then((value) => {
      showSavedDuplicateProfiles(value);
      setEditingDuplicateProfileId(value.activeProfileId);
    }).catch((error: unknown) => {
      setSavedDuplicateProfile(null);
      setErrorMessage(error instanceof Error ? error.message : String(error), "duplicates");
    });
  }, []);

  useEffect(() => {
    return subscribeToLogs(window.audioLibrary, setRunOutput, (error: unknown) => {
      setErrorMessage(`Could not load logs: ${error instanceof Error ? error.message : String(error)}`,
        screenRef.current);
    });
  }, []);

  useEffect(() => {
    let active = true;
    void window.audioLibrary.getOperationPaths(catalogSourcePath, outputDirectory)
      .then((paths) => {
        if (active) setOperationPaths(paths);
      })
      .catch((error: unknown) => {
        if (active) {
          setOperationPaths({ catalogDirectory: "", reportPath: "", trackDuplicateReportPath: "" });
          setErrorMessage(error instanceof Error ? error.message : String(error), "catalog");
        }
      });
    return () => { active = false; };
  }, [catalogSourcePath, outputDirectory, reportRevision]);

  useEffect(() => {
    if (duplicatePreparationRef.current && pendingFind.current &&
        duplicatePreparationContextRef.current !== catalogContextKey) {
      cancelDuplicatePreparation();
      pendingFind.current = null;
    }
  }, [catalogContextKey]);

  useEffect(() => {
    const unsubscribeEvent = window.audioLibrary.onOperationEvent(({ requestId, event, source }) => {
      if (requestId !== activeRequestRef.current) return;
      if (source && source.index !== activeSourceRef.current) {
        activeSourceRef.current = source.index;
        runProgressRef.current = null;
        setRunProgress(null);
        setStructuredAvailable(null);
        const operation = activeOperationRef.current;
        const label = activeModeRef.current === "preview" ? "Preview" :
          operation && operation in operationInfo ? operationInfo[operation as WorkflowOperation].title : "Operation";
        setRunOperationLabel(`${label} (${source.index}/${source.total})`);
        setRunMessage(`Source ${source.index}/${source.total}: ${source.inputPath}`);
      }
      if (event.type === "ready") {
        setStructuredAvailable(event.features?.includes("progress.structured.v1") ?? false);
        setPauseAvailable(activeModeRef.current === "run" &&
          ["convert", "catalog", "repair", "resume", "retryFailedItems"].includes(activeOperationRef.current ?? "") &&
          (event.features?.includes("operation.pause.v1") ?? false));
      }
      if (event.type === "completed" && event.catalogSummaries?.length) {
        if (catalogSummariesRef.current.requestId !== requestId) {
          catalogSummariesRef.current = { requestId, summaries: [] };
        }
        catalogSummariesRef.current.summaries.push(...event.catalogSummaries);
      }
      if (event.type === "completed" && event.diagnostics?.length) {
        repairFailureContextRef.current.diagnostics.push(...event.diagnostics);
      }
      if (event.type === "pauseRequested") {
        pauseRequestedRef.current = event.scope;
        setPauseRequested(event.scope);
      }
      if (event.type === "progress" && event.progress) {
        const progress = source ? { ...event.progress,
          overallFraction: (source.index - 1 + event.progress.overallFraction) / source.total,
        } : event.progress;
        const current = runProgressRef.current;
        if (!current || progress.sequence > current.sequence) {
          runProgressRef.current = progress;
          setRunProgress(progress);
        }
      }
      if (event.type !== "output" && event.type !== "ready" &&
          !(event.type === "started" && activeOperationRef.current === "resume") &&
          !(pauseRequestedRef.current && ["started", "progress", "job"].includes(event.type))) {
        setRunMessage(eventText(event, runProgressRef.current?.phase));
      }
    });
    const unsubscribeResult = window.audioLibrary.onOperationResult((result) => {
      if (result.requestId !== activeRequestRef.current) return;
      if (["convert", "catalog", "resume", "retryFailedItems"].includes(activeOperationRef.current ?? "")) {
        const context = repairFailureContextRef.current;
        setFailureRepairScreen(runOwnerScreenRef.current);
        setFailureRepairGroups(diagnosticRepairGroups(context.roots, [
          ...context.diagnostics, ...result.diagnostics ?? [],
        ]));
      }
      const timing = activeCatalogTimingRef.current;
      if (timing?.requestId === result.requestId) {
        activeCatalogTimingRef.current = null;
        if (result.status === "succeeded" && !pauseRequestedRef.current) {
          const elapsed = Math.max(0, performance.now() - runStartedAtRef.current);
          setCatalogTimings((current) => ({ ...current, [timing.key]: elapsed }));
        }
      }
      if (activeModeRef.current === "preview" && result.status === "succeeded" &&
          activePreviewVersionRef.current === previewVersionRef.current) {
        setPreviewReady(true);
        if (activeOperationRef.current === "exportCatalogCsv") {
          try {
            const preview = JSON.parse(result.stdout) as {
              matchingTrackCount: number;
              scannedTrackCount: number;
              extractionCoverage: Record<string, { availableTracks: number; unavailableTracks: number }>;
              sampleTracks: Array<{ record?: { file?: { relativePath?: string; format?: string } } }>;
            };
            if (!Number.isInteger(preview.matchingTrackCount) ||
                !Number.isInteger(preview.scannedTrackCount) || !preview.extractionCoverage ||
                !Array.isArray(preview.sampleTracks)) {
              throw new Error("The backend returned an incomplete catalog export preview.");
            }
            setExportPreview(preview);
          } catch (error) {
            setPreviewReady(false);
            setErrorMessage(error instanceof Error
              ? `Could not read the catalog export preview: ${error.message}`
              : "Could not read the catalog export preview.", "catalog");
          }
        }
      }
      const copied = activeDuplicateCopyPathsRef.current;
      if (activeOperationRef.current === "duplicates" && result.status === "succeeded") {
        if (copied.length > 0) {
          setCopiedAlbums((current) => [
            ...current,
            ...copied.filter((album) => !current.includes(album)),
          ]);
          setSelectedDuplicatePaths((current) => current.filter((album) => !copied.includes(album)));
          setAutoSelectedDuplicatePaths((current) => current.filter((album) => !copied.includes(album)));
          setManuallyChangedDuplicatePaths((current) => current.filter((album) => !copied.includes(album)));
        } else if (activeReportPathRef.current && activeFindContextRef.current &&
            pendingFind.current === activeFindContextRef.current) {
          const find = activeFindContextRef.current;
          void prepareDuplicateReport(activeReportPathRef.current, find);
        }
      }
      if (activeOperationRef.current === "duplicates") {
        setReportRevision((current) => current + 1);
      }
      const duplicateNote = activeOperationRef.current !== "duplicates" ? ""
        : copied.length > 0 && result.status === "succeeded"
          ? `Copied ${copied.length} album(s) for review to ${duplicateReviewFolder(activeDuplicateCopyOutputRef.current)}. ` +
            "The source albums and catalog data are unchanged."
          : activeReportPathRef.current ? ""
            : "Completed. No report path was set, so the matches are only in the logs.";
      const catalogSummaries = catalogSummariesRef.current.requestId === result.requestId
        ? catalogSummariesRef.current.summaries : [];
      catalogSummariesRef.current = { requestId: "", summaries: [] };
      const catalogActionNote = result.status !== "succeeded" ? ""
        : catalogSummaries.length > 0
          ? describeCatalogRescanSummaries(catalogSummaries, (libraryId) => {
            const library = sourceLibrariesRef.current.find((entry) => entry.libraryId === libraryId);
            return library?.mediaName || library?.mediaPath;
          })
        : activeOperationRef.current === "trackDuplicates"
          ? `Track-duplicate report saved to ${activeReportPathRef.current}. Open the JSON report to review its evidence groups.`
          : activeOperationRef.current === "exportCatalogCsv"
            ? `Catalog export saved in the catalog-export subfolder of ${activeOutputPathRef.current}.`
            : "";
      if (activeOperationRef.current === "catalog" || activeOperationRef.current === "resume") void refreshCatalogInventoryRef.current();
      if (result.status === "failed") {
        if (activeOperationRef.current === "resume" && resumeNeedsAcceptChanges(result) &&
            activeResumeRef.current) {
          setPendingResumeChanges(activeResumeRef.current);
        }
        const massRemoval = activeOperationRef.current === "catalog"
          ? massRemovalRetryRequest(activeCatalogSubmissionRef.current, result)
          : activeOperationRef.current === "resume"
            ? massRemovalResumeRequest(activeResumeRef.current, result) : null;
        setPendingMassRemoval(massRemoval ? { ...massRemoval, context: catalogContextRef.current } : null);
        setPreviewReady(false);
        setOperationFailure({
          message: activeOperationRef.current === "duplicates" && copied.length > 0
            ? "Copying duplicates for review stopped. Some copies may be present in the output folder; source albums are unchanged."
            : `${result.sourceBatch ? `${result.sourceBatch.completed}/${result.sourceBatch.total} sources completed. ` +
                (result.sourceBatch.failed
                  ? `${result.sourceBatch.failed} finished with failed files; the other sources still ran. `
                  : "The batch stopped at the first failure; remaining sources were not started. ") : ""}` +
              `The backend returned exit code ${result.exitCode}. Completed outputs may remain; no rollback is implied.`,
          diagnostics: result.diagnostics ?? [],
          rawDiagnostics: result.diagnostics?.length ? "" : [result.stderr, result.stdout].filter(Boolean).join("\n"),
          canChooseOutput: activeOperationRef.current === "convert" &&
            (result.diagnostics ?? []).some((diagnostic) => diagnostic.recovery === "chooseOutput"),
        });
      }
      setRunState(result.status);
      setRunMessage(result.status === "paused"
        ? result.sourceBatch?.pausedBeforeNextSource
          ? `Paused between sources. ${result.sourceBatch.completed}/${result.sourceBatch.total} sources completed; ` +
            "the remaining sources were not started. Start a new run to process them."
          : `Paused; nothing is lost. ${result.sourceBatch
            ? `${result.sourceBatch.completed}/${result.sourceBatch.total} sources completed; later sources were not started. ` : ""}` +
            "Resume it from Unfinished work to continue where it stopped."
        : result.status === "cancelled"
        ? activeOperationRef.current === "duplicates" && copied.length > 0
          ? "Copying duplicates for review stopped. Some copies may remain in the output folder; source albums are unchanged."
          : `Stopped. ${result.sourceBatch ? `${result.sourceBatch.completed}/${result.sourceBatch.total} sources completed. ` : ""}` +
            "Completed outputs are retained; inspect the destination for partial work."
        : result.status === "failed" ? result.diagnostics?.[0]?.message || "Operation failed. See the failure details below."
          : activeModeRef.current === "preview"
            ? activePreviewVersionRef.current === previewVersionRef.current
              ? `Preview complete${result.sourceBatch ? " for all selected sources" : ""}. ` +
                "Review the planned changes in the logs, then run the operation."
              : "Preview finished, but the settings changed. Run a fresh preview before starting."
            : duplicateNote || catalogActionNote || (result.sourceBatch
              ? `Completed ${result.sourceBatch.completed}/${result.sourceBatch.total} sources.`
              : "Operation completed."));
      activeRequestRef.current = "";
      activeModeRef.current = "run";
      activeOperationRef.current = null;
      activeResumeRef.current = null;
      activeReportPathRef.current = "";
      activeOutputPathRef.current = "";
      activeFindContextRef.current = null;
      activeDuplicateCopyPathsRef.current = [];
      activeDuplicateCopyOutputRef.current = "";
      setActiveRequest("");
      setPauseAvailable(false);
      setPauseRequested(null);
      pauseRequestedRef.current = null;
      void refreshUnfinishedWorkRef.current();
    });
    const unsubscribeError = window.audioLibrary.onOperationError((failure) => {
      if (failure.requestId !== activeRequestRef.current) return;
      activeCatalogTimingRef.current = null;
      if (activeOperationRef.current === "duplicates") {
        setReportRevision((current) => current + 1);
      }
      if (activeOperationRef.current === "catalog" || activeOperationRef.current === "resume") void refreshCatalogInventoryRef.current();
      setRunState("failed");
      setPreviewReady(false);
      const message = activeOperationRef.current === "duplicates" && activeDuplicateCopyPathsRef.current.length > 0
        ? `Copying duplicates for review failed: ${failure.message} Source albums are unchanged.`
        : failure.message;
      setRunMessage(message);
      setOperationFailure({
        message, diagnostics: [], rawDiagnostics: failure.diagnostics, canChooseOutput: false,
      });
      activeRequestRef.current = "";
      activeModeRef.current = "run";
      activeOperationRef.current = null;
      activeResumeRef.current = null;
      activeReportPathRef.current = "";
      activeOutputPathRef.current = "";
      activeFindContextRef.current = null;
      activeDuplicateCopyPathsRef.current = [];
      activeDuplicateCopyOutputRef.current = "";
      setActiveRequest("");
      setPauseAvailable(false);
      setPauseRequested(null);
      pauseRequestedRef.current = null;
      void refreshUnfinishedWorkRef.current();
    });
    return () => {
      unsubscribeEvent();
      unsubscribeResult();
      unsubscribeError();
      duplicatePreparationRef.current?.abort();
    };
  }, []);

  useEffect(() => {
    previewVersionRef.current++;
    setPreviewReady(false);
  }, [screen, inputPath, selectedSourcesKey, folderPreviewKey, outputDirectory, options, tagIssueResolutions, configurationSnapshot,
    flacOverrideResult, quickRepair]);

  useEffect(() => {
    clearDuplicateResults();
  }, [settings.backendPath, settings.configPath]);

  const isRunning = preparingOperation || runState === "running" && activeRequest.length > 0;
  const duplicateSearchBusy = isRunning || !!duplicatePreparation;
  const duplicateSearchState = duplicateReportFreshness?.state ?? (duplicateSearchBusy ? "searching" : "none");
  const duplicateSearchDisabled = duplicateSearchBusy || duplicateInputsPending || refreshingUnfinishedWork || dismissingWork ||
    !folderScopesReady || folderScopeSaving || !!folderScopeError ||
    (usesCatalogPicker && !catalogSetKey) || (!!reportPath.trim() && savedDuplicateProfile === undefined);
  const duplicateSearchScope = usesCatalogPicker && selectedCatalogs.length > 0
    ? ` (${selectedCatalogs.length} ${selectedCatalogs.length === 1 ? "collection" : "collections"})` : "";
  const duplicateSearchAction = duplicateSearchState === "none" ? `Find duplicates${duplicateSearchScope}`
    : duplicateSearchState === "outdated" || duplicateSearchState === "unverified" ? `Update results${duplicateSearchScope}`
      : duplicateSearchState === "current" ? "Search again"
        : "";

  useEffect(() => {
    if (!isRunning) return;
    const timer = window.setInterval(() => setElapsedMs(performance.now() - runStartedAtRef.current), 1000);
    return () => window.clearInterval(timer);
  }, [isRunning]);

  useEffect(() => {
    if (!logsOpen) return;
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") {
        setLogsOpen(false);
      } else if (event.key === "Tab") {
        const elements = logSheetRef.current?.querySelectorAll<HTMLElement>("button:not(:disabled), pre[tabindex]");
        if (!elements?.length) return;
        const first = elements[0];
        const last = elements[elements.length - 1];
        if (event.shiftKey && document.activeElement === first) {
          event.preventDefault();
          last.focus();
        } else if (!event.shiftKey && document.activeElement === last) {
          event.preventDefault();
          first.focus();
        }
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => {
      window.removeEventListener("keydown", onKeyDown);
      viewLogsButtonRef.current?.focus();
    };
  }, [logsOpen]);

  async function openLogWindow() {
    const owner = screenRef.current;
    setLogsOpen(false);
    try {
      await window.audioLibrary.openLogWindow();
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error), owner);
    }
  }

  function setOption(name: string, value: string | boolean | number) {
    if (presetOptionKeys.has(name)) setConversionPreset("");
    setOptions((current) => ({ ...current, [name]: value }));
    if (name.startsWith("catalogExport")) {
      setPreviewReady(false);
      setExportPreview(null);
    }
  }
  function prepareQuickRepair(sourcePath: string, items: RepairItem[], album = false) {
    if (activeRequestRef.current || preparingOperationRef.current) {
      setErrorMessage("Wait for the active operation to finish or pause before preparing a repair.");
      return;
    }
    try {
      const plan = quickRepairPlan(sourcePath, items, album);
      const libraries = sourceLibraries.some((library) => library.mediaPath === sourcePath)
        ? sourceLibraries : [...sourceLibraries, {
          mediaPath: sourcePath, mediaName: "Failed job's library", isActive: false,
        }];
      setRepairSourceOverrides(Object.fromEntries(configuredLibraryRows(libraries)
        .map(({ key, library }) => [key, library.mediaPath === sourcePath])));
      setQuickRepair(plan);
      setRepairManualInput(false);
      setOptions((current) => ({
        ...current, rules: "", catalogLibraryId: "", catalogFindingCodes: "", dryRun: false, overwrite: false,
        removeId3v1: false, repairMetadataMode: plan.recommendation.metadata,
        repairIntegrityMode: plan.recommendation.integrity, repairContainerMode: plan.recommendation.container,
        repairDecodeMode: plan.recommendation.decode,
      }));
      setPreviewReady(false);
      setScreen("repair");
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error));
    }
  }
  function setCatalogGroup(group: "rawTags" | "findings" | "integrity" | "signal", enabled: boolean) {
    setCatalogGroupOverrides((current) => ({
      ...current,
      [group]: enabled,
      ...(group === "signal" && enabled ? { integrity: true } : {}),
      ...(group === "integrity" && !enabled ? { signal: false } : {}),
    }));
  }

  function chooseConversionPreset(name: string) {
    setConversionPreset(name);
    const preset = presets.find((candidate) => candidate.name === name);
    if (!preset) return;
    const configured = configuredConvertDefaults(configurationSnapshot?.configuration ?? {});
    setOptions((current) => ({ ...current, ...presetFormOptions(preset, { ...current, ...configured }) }));
  }

  async function pickDirectory(setValue: (value: string) => void) {
    const value = await window.audioLibrary.pickDirectory();
    if (value) setValue(value);
  }

  async function chooseRecoveryOutput() {
    const owner = runOwnerScreenRef.current ?? screenRef.current;
    try {
      const value = await window.audioLibrary.pickDirectory();
      if (!value) return;
      setOutputDirectory(value);
      setScreen("convert");
      setPreviewReady(false);
      setOperationFailure(null);
      setRunMessage("Output folder changed. Run a fresh preview before converting; previous outputs are unchanged.");
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error), owner);
    }
  }

  async function pickFile(kind: "backend" | "config", setValue: (value: string) => void) {
    const value = await window.audioLibrary.pickFile(kind);
    if (value) setValue(value);
  }

  async function discoverBackend() {
    setConfigurationMessage("");
    setDiscoveringBackend(true);
    try {
      const discovered = await window.audioLibrary.discoverBackend();
      if (!discovered) {
        setConfigurationMessage("No compatible AudioLibraryToolkit executable was found. Choose it manually.");
        return;
      }
      const next = { ...settingsDraft, backendPath: discovered };
      const saved = await window.audioLibrary.saveSettings(next);
      setSettings(saved);
      setSettingsDraft(saved);
      if (saved.backendPath !== settings.backendPath || saved.configPath !== settings.configPath) {
        await refreshUnfinishedWork();
      }
      await loadBackendConfiguration(discovered, saved.configPath, false);
    } catch (error) {
      setConfigurationMessage(error instanceof Error ? error.message : String(error));
    } finally {
      setDiscoveringBackend(false);
    }
  }

  function showConfigurationSnapshot(snapshot: BackendConfigurationSnapshot) {
    const editor = configurationEditorState(snapshot.configuration);
    setConfigurationSnapshot(snapshot);
    const configuration = snapshot.configuration;
    const output = configurationValue(configuration, "OutDirectory");
    setConfiguredOutputDirectory(typeof output === "string" ? output : "");
    setOutputDirectory(typeof output === "string" ? output : "");
    const source = mediaLibraryPath(configuration);
    if (source) setAudioInputPath(source);
    const tier = configurationValue(configuration, "ScanTier");
    const convertJobs = configurationValue(configuration, "ParallelJobs");
    const continueOnError = configurationValue(configuration, "ContinueOnError");
    const playlists = configurationValue(configuration, "Playlists");
    const splitCueSheets = configurationValue(configuration, "SplitCueSheets");
    setConversionPreset("");
    setFlacSession({});
    setFlacSessionJson({});
    setOptions((current) => ({ ...current,
      ...configuredConvertDefaults(configuration),
      metadataSidecar: "",
      ...(typeof convertJobs === "number" ? { convertJobs } : {}),
      ...(typeof continueOnError === "boolean" ? { convertErrorPolicy: continueOnError ? "continue" : "stop" } : {}),
      ...(typeof playlists === "boolean" ? { playlists } : {}),
      ...(typeof splitCueSheets === "boolean" ? { splitCueSheets } : {}),
      ...(typeof tier === "string" ? { tier } : {}),
      archiveFlacMetadata: configuredArchiveFormat(configuration),
    }));
    setConfigurationDraft(editor.draft);
    setConfigurationText(editor.text);
  }

  async function loadBackendConfiguration(
    backendPath = settingsDraft.backendPath,
    configPath = settingsDraft.configPath,
    saveDesktopSettings = true,
  ) {
    setConfigurationMessage("");
    try {
      if (!backendPath.trim()) throw new Error("Choose or discover the backend executable first.");
      if (saveDesktopSettings) {
        const saved = await window.audioLibrary.saveSettings({
          ...settingsDraft, backendPath, configPath,
        });
        setSettings(saved);
        setSettingsDraft(saved);
        if (saved.backendPath !== settings.backendPath || saved.configPath !== settings.configPath) {
          await refreshUnfinishedWork();
        }
      }
      const snapshot = await window.audioLibrary.readBackendConfiguration();
      showConfigurationSnapshot(snapshot);
      const configuredOutputValue = configurationValue(snapshot.configuration, "OutDirectory");
      const configuredOutput = typeof configuredOutputValue === "string" ? configuredOutputValue : "";
      setConfiguredOutputDirectory(configuredOutput);
      setOutputDirectory(configuredOutput);
      const configuredLibrary = mediaLibraryPath(snapshot.configuration);
      const savedLibrary = settingsDraft.libraryPath;
      if (configuredLibrary || savedLibrary) {
        const libraryPath = configuredLibrary || savedLibrary;
        setSettingsDraft((current) => ({ ...current, libraryPath }));
        setAudioInputPath(libraryPath);
      }
      setConfigurationMessage(snapshot.exists
        ? `Loaded backend configuration from ${snapshot.path}.`
        : `No backend file exists at ${snapshot.path}. Defaults are available but have not been saved.`);
      if (!snapshot.exists) setScreen("settings");
    } catch (error) {
      setConfigurationSnapshot(null);
      setConfigurationMessage(error instanceof Error ? error.message : String(error));
    }
  }

  async function checkBackendUpgrade() {
    setCheckingUpgrade(true);
    try {
      if (configurationSnapshot?.exists &&
          Object.keys(buildConfigurationPatch(configurationSnapshot.configuration,
          configurationDraft, configurationText)).length) {
        throw new Error("Save or reload your unsaved backend settings before migration.");
      }
      const { message, snapshot } = await checkConfigurationUpgrade(window.audioLibrary,
        configurationSnapshot, (prompt) => window.confirm(prompt));
      if (snapshot) showConfigurationSnapshot(snapshot);
      setConfigurationMessage(message);
    } catch (error) {
      setConfigurationMessage(error instanceof Error ? error.message : String(error));
    } finally {
      setCheckingUpgrade(false);
    }
  }

  async function createDefaultBackendConfiguration() {
    if (!settingsDraft.backendPath.trim()) {
      setConfigurationMessage("Choose or discover the backend executable first.");
      return;
    }
    setConfigurationMessage("");
    try {
      const saved = await window.audioLibrary.saveSettings(settingsDraft);
      setSettings(saved);
      setSettingsDraft(saved);
      if (saved.backendPath !== settings.backendPath || saved.configPath !== settings.configPath) {
        await refreshUnfinishedWork();
      }
      const created = await window.audioLibrary.createDefaultBackendConfiguration();
      showConfigurationSnapshot(created);
      const outputValue = configurationValue(created.configuration, "OutDirectory");
      const output = typeof outputValue === "string" ? outputValue : "";
      setConfiguredOutputDirectory(output);
      setOutputDirectory(output);
      setConfigurationMessage(`Created backend configuration at ${created.path}.`);
    } catch (error) {
      setConfigurationMessage(error instanceof Error ? error.message : String(error));
    }
  }

  async function saveBackendConfiguration() {
    if (!configurationSnapshot) return;
    setConfigurationMessage("");
    try {
      const patch = buildConfigurationPatch(
        configurationSnapshot.configuration, configurationDraft, configurationText,
      );
      if (Object.keys(patch).length === 0) {
        setConfigurationMessage("No backend settings have changed.");
        return;
      }
      await window.audioLibrary.validateBackendConfiguration(configurationSnapshot.revision, patch);
      const saved = await window.audioLibrary.saveBackendConfiguration(configurationSnapshot.revision, patch);
      showConfigurationSnapshot(saved);
      setConfigurationMessage(`Saved backend configuration to ${saved.path}.`);
      const outputValue = configurationValue(saved.configuration, "OutDirectory");
      const output = typeof outputValue === "string" ? outputValue : "";
      setConfiguredOutputDirectory(output);
      setOutputDirectory(output);
      const library = mediaLibraryPath(saved.configuration);
      if (library) {
        setAudioInputPath(library);
        setSettingsDraft((current) => ({ ...current, libraryPath: library }));
      }
    } catch (error) {
      setConfigurationMessage(error instanceof Error ? error.message : String(error));
    }
  }

  async function restorePageDefaults() {
    const page = configurationTab;
    const detail = page === "Library & paths"
      ? "This clears the output root and removes every source entry from the draft. No folders or files are deleted."
      : page === "Backend connection"
        ? "This clears the selected executable and optional configuration file from the draft."
        : page === "Duplicate selection"
          ? "This resets all duplicate-selection profiles, including custom tuning and protected-root lists. " +
            "Existing report selections are not changed."
          : "Only this page's draft values are reset. Changes on other pages are kept.";
    if (!window.confirm(`Restore defaults for ${page}?\n\n${detail}\n\nReview the changes, then Save to apply them.`)) return;
    setConfigurationMessage("");
    setSettingsMessage("");
    setDuplicateProfileMessage("");
    if (page === "Backend connection") {
      setSettingsDraft((current) => ({ ...current,
        backendPath: emptySettings.backendPath, configPath: emptySettings.configPath }));
      setSettingsMessage("Connection defaults restored in the draft. Save desktop settings to apply.");
      return;
    }
    if (page === "Library work") {
      setSettingsDraft((current) => ({ ...current, pauseScope: "album" }));
      setSettingsMessage("Pause policy restored in the draft. Save library work settings to apply.");
      return;
    }
    setRestoringDefaults(true);
    try {
      if (page === "Duplicate selection") {
        const defaults = await window.audioLibrary.getDefaultDuplicateSelectionProfiles();
        setDuplicateSelectionProfiles(defaults);
        setEditingDuplicateProfileId(defaults.profiles[0].id);
        setDuplicateProfileMessage("Profile defaults restored in the draft. Save profiles to apply.");
      } else {
        const defaults = await window.audioLibrary.readBackendConfigurationDefaults();
        const restored = restoreConfigurationGroup(page,
          { draft: configurationDraft, text: configurationText }, defaults);
        setConfigurationDraft(restored.draft);
        setConfigurationText(restored.text);
        setConfigurationMessage(`${page} defaults restored in the draft. Validate and save to apply.`);
      }
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      if (page === "Duplicate selection") setDuplicateProfileMessage(message);
      else setConfigurationMessage(message);
    } finally {
      setRestoringDefaults(false);
    }
  }

  function setConfigurationValue(key: string, value: unknown) {
    setConfigurationDraft((current) => ({ ...current, [key]: value }));
  }

  async function saveSettings() {
    setSettingsMessage("");
    try {
      const saved = await window.audioLibrary.saveSettings(settingsDraft);
      setSettings(saved);
      if (!configurationSnapshot) setOutputDirectory(saved.outputDirectory);
      setSettingsMessage("Settings saved.");
      const connectionChanged = saved.backendPath !== settings.backendPath ||
        saved.configPath !== settings.configPath;
      if (connectionChanged) {
        await refreshUnfinishedWork();
      }
      if (saved.backendPath && connectionChanged) {
        await loadBackendConfiguration(saved.backendPath, saved.configPath, false);
      }
    } catch (error) {
      setSettingsMessage(error instanceof Error ? error.message : String(error));
    }
  }

  async function saveLibraryWorkSettings() {
    setSettingsMessage("");
    try {
      const saved = await window.audioLibrary.savePauseScope(settingsDraft.pauseScope);
      setSettings(saved);
      setSettingsDraft((current) => ({ ...current, pauseScope: saved.pauseScope }));
      setSettingsMessage("Library work settings saved.");
    } catch (error) {
      setSettingsMessage(error instanceof Error ? error.message : String(error));
    }
  }

  async function createBackendConfiguration() {
    if (!window.confirm(
      "Create the backend configuration using its built-in defaults?\n\n" +
      "An existing configuration will never be overwritten.")) return;
    await createDefaultBackendConfiguration();
  }

  async function startOperation() {
    const owner = selectedOperation ?? screenRef.current;
    if (refreshingUnfinishedWork || dismissingWork) {
      setErrorMessage("Wait for the unfinished-work check or dismissal to finish before starting new work.", owner);
      return;
    }
    if (preparingOperationRef.current || activeRequestRef.current) return;
    preparingOperationRef.current = true;
    setPreparingOperation(true);
    try {
      await prepareAndStartOperation();
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error), owner);
    } finally {
      preparingOperationRef.current = false;
      setPreparingOperation(false);
    }
  }

  async function prepareAndStartOperation() {
    const owner = selectedOperation ?? screenRef.current;
    const selectionVersion = previewVersionRef.current;
    if (usesConfiguredSources && (!sourceSelectionReady || sourcePathConflicts.length)) {
      setErrorMessage("Wait for source checks, then select collections with non-overlapping source folders.", owner);
      return;
    }
    if (usesCatalogInput && selectedCatalogPathConflicts.length) {
      setErrorMessage("Select collections with non-overlapping source folders.", owner);
      return;
    }
    if (!folderScopesReady || folderScopeSaving || folderScopeError) {
      setErrorMessage(folderScopeError || (folderScopeSaving
        ? "Wait for folder selections to finish saving before starting an operation."
        : "Wait for saved folder selections to load before starting an operation."), owner);
      return;
    }
    const setKey = usesCatalogPicker ? catalogSetKey : "";
    if (usesCatalogInput && duplicateInputsPending) return;
    const operationInput = inputPath.trim();
    if (!selectedOperation || (!usesCatalogInput && !operationInput)) {
      setErrorMessage(usesConfiguredSources
        ? "Select at least one source for this run, or add a source in Settings > Library & paths."
        : "Choose an input directory before starting.", owner);
      return;
    }
    if (usesCatalogInput && selectedCatalogIds.length === 0) {
      setErrorMessage("Select at least one ready catalog collection.", owner);
      return;
    }
    if (selectedOperation === "catalog" && selectedSourceIds.length !== selectedRows.length) {
      setErrorMessage("One or more selected source libraries have no stable ID. Upgrade and reload the backend configuration.", owner);
      return;
    }
    const findingLibraryId = String(options.catalogLibraryId ?? "").trim();
    const findingCodesText = String(options.catalogFindingCodes ?? "").trim();
    if (selectedOperation === "repair" && (findingLibraryId || findingCodesText)) {
      if (usesConfiguredSources && selectedRows.length !== 1) {
        setErrorMessage("Catalog-guided repair requires exactly one selected library.", owner);
        return;
      }
      if (catalogInventoryBlocked) {
        setErrorMessage("Wait for the catalog collection list to finish loading before using catalog findings.", owner);
        return;
      }
      if (!repairCatalogCandidates.some((collection) => collection.libraryId === findingLibraryId)) {
        setErrorMessage("Choose a ready catalog for the same library folder being repaired.", owner);
        return;
      }
    }
    if (selectedOperation === "convert" && options.target === "flac" && flacOverrideResult.errors.length > 0) {
      setErrorMessage(`Fix the FLAC settings for this run first: ${flacOverrideResult.errors.join(" ")}`, owner);
      return;
    }
    const outputOverride = outputDirectory.trim() === configuredOutputDirectory.trim()
      ? "" : outputDirectory.trim();
    let duplicateReportPath = reportPath;
    let selectedTrackReportPath = trackDuplicateReportPath;
    if (selectedOperation === "duplicates") {
      try {
        const paths = await window.audioLibrary.getOperationPaths(
          selectedCatalogs[0]?.sourcePath || "", outputDirectory);
        duplicateReportPath = typeof options.reportPath === "string" && options.reportPath.trim()
          ? options.reportPath.trim() : paths.reportPath;
      } catch (error) {
        setErrorMessage(`Could not prepare a report path: ${error instanceof Error ? error.message : String(error)}`,
          "duplicates");
        return;
      }
    }
    if (selectedOperation === "trackDuplicates") {
      try {
        const paths = await window.audioLibrary.getOperationPaths(
          selectedCatalogs[0]?.sourcePath || "", outputDirectory);
        selectedTrackReportPath = String(options.trackDuplicateReportPath ?? "").trim() ||
          paths.trackDuplicateReportPath;
      } catch (error) {
        setErrorMessage(`Could not prepare a track-duplicate report path: ${error instanceof Error ? error.message : String(error)}`,
          "trackDuplicates");
        return;
      }
    }
    let parameters: WorkerOperationParameters;
    try {
      parameters = operationParameters(
        selectedOperation, operationInput, outputOverride,
        { ...options, reportPath: duplicateReportPath, trackDuplicateReportPath: selectedTrackReportPath },
        tagIssueResolutions, flacOverrideResult.overrides, selectedCatalogIds, catalogGroupOverrides,
        sidecarParameter(configurationSnapshot?.configuration ?? null, String(options.target), String(options.metadataSidecar ?? "")));
      if (usesCatalogInput && hasCatalogFolderExclusions) {
        parameters.catalogExcludedFolders = catalogFolderExclusions;
      }
      if (selectedOperation === "repair" && !usesConfiguredSources && repairFolderExclusions.length > 0) {
        parameters.excludedFolders = repairFolderExclusions;
      }
      if (selectedOperation === "repair" && quickRepair) {
        if (selectedSources.length !== 1 || selectedSources[0] !== quickRepair.sourcePath || !quickRepair.paths.length)
          throw new Error("Select at least one targeted item in its original library before previewing repair.");
        parameters.repairPaths = quickRepair.paths;
      }
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error), owner);
      return;
    }
    const previewable = selectedOperation === "convert" || selectedOperation === "repair" ||
      selectedOperation === "exportCatalogCsv";
    const mode: "preview" | "run" = previewable && !previewReady ? "preview" : "run";
    let catalogReplacements: (CatalogReplacement | null)[] | undefined;
    let replacementMessage = "";
    if (selectedOperation === "catalog") {
      const plan = await window.audioLibrary.planCatalogReplacement(selectedSourceIds);
      if (plan.sources.some((source, index) => source.libraryId !== selectedSourceIds[index]) ||
          plan.sources.length !== selectedSourceIds.length)
        throw new Error("The catalog selection changed. Reload Settings and try again.");
      const replacing = plan.sources.filter((source) => source.collections.length > 0);
      if (replacing.length && !plan.supported)
        throw new Error("This backend cannot replace saved collections. Update the toolkit backend.");
      const ids = replacing.flatMap((source) => source.collections.map((saved) => saved.libraryId));
      if (new Set(ids).size !== ids.length)
        throw new Error("Multiple selected collections would replace the same saved collection. Build one new collection at a time.");
      if (replacing.length) {
        if (!plan.scopedSupported && replacing.some((source) =>
          inputFolderExclusions[selectedSourceIds.indexOf(source.libraryId)]?.length))
          throw new Error("This backend cannot replace saved collections using selected folders. Update the toolkit backend.");
        catalogReplacements = plan.sources.map((source) => source.collections.length ? {
          replaceCatalogs: source.collections.map(({ libraryId, generation }) => ({ libraryId, generation })),
          backupPath: "",
        } : null);
        replacementMessage = "\nREPLACE SAVED COLLECTIONS\n" + replacing.map((source) =>
          `Building "${source.name}" (${source.sourcePath}) will replace:\n` +
          source.collections.map((saved) => `  "${saved.name}" (${saved.sourcePath}): ${saved.albumCount} albums, ${saved.trackCount} tracks`).join("\n"))
          .join("\n\n") +
          "\n\nAll saved data and history for those collections will be removed, including data outside the new collection's folder. " +
          "Included folders and files directly in the collection root will be scanned; unchecked folders from the replaced collections will not be retained. " +
          "Every included file will be read, even with Quick selected. A verified database backup is required. " +
          "If scanning or publication fails before commit, the previous saved catalogs remain unchanged. " +
          "Audio files, Settings and existing exports are never changed. Optional export failures after commit do not undo replacement.\n";
      }
    }
    if (selectionVersion !== previewVersionRef.current)
      throw new Error("The selection or options changed while preparing. Review them and start again.");
    if (mode === "run" && isMutating(selectedOperation, parameters)) {
      const target = outputDirectory.trim() || "the configured output directory";
      const selectedCatalogNames = selectedCatalogs.map(({ name }) => name).join("\n");
      const confirmationMessage = selectedOperation === "duplicates"
        ? `${metadata?.title}\n\nCatalog selection:\n${selectedCatalogs.map(({ name }) => name).join("\n")}\n` +
          `New report: ${parameters.reportPath}\n\n` +
          "This compares the catalog data and writes only the new report file. " +
          "No album is copied, moved or deleted." +
          (parameters.openFolders ? "\nEvery matching album folder will also be opened during the search." : "") +
          "\n\nContinue?"
        : selectedOperation === "trackDuplicates"
        ? `${metadata?.title}\n\nCatalog selection:\n${selectedCatalogNames}\n` +
          `New report: ${parameters.reportPath}\n\n` +
          "This compares stored file and verified audio hashes only. It does not reopen or decode source audio, " +
          "and it does not copy, move or delete tracks.\n\nContinue?"
        : selectedOperation === "exportCatalogCsv"
        ? `${metadata?.title}\n\nCatalog selection:\n${selectedCatalogNames}\n` +
          `Export folder: catalog-export under ${target}\n\n` +
          "This exports committed catalog data without re-reading source audio. Existing export files are not overwritten.\n\nContinue?"
        : `${metadata?.title}\n\n${usesConfiguredSources
          ? `Selected sources (${selectedSources.length}), processed one at a time:\n${selectedSources.join("\n")}`
          : `Input: ${operationInput}`}\nOutput folder: ${target}\n\n` +
          (selectedOperation === "convert"
            ? `Existing output files: ${options.existingOutput === "update" ? "update (keep current, convert new and changed)" : options.existingOutput === "replace" ? "replace all" : "stop before writing"}\n` +
              `On a failed file: ${describeErrorPolicy("convert", options.convertErrorPolicy, options.convertMaxErrors)}\n` +
              `Folder playlists: ${options.playlists === true ? "write .m3u8" : "none"}\n` +
              `${describeSidecar(configurationSnapshot?.configuration ?? null, String(options.target), String(options.metadataSidecar ?? ""))}\n` +
              (isLossyTarget(options.target) ? `Lossy sources: ${options.lossySources === "copy" ? "copy unchanged" : options.lossySources === "transcode" ? `transcode (${targetNames[options.target as ConvertTarget]} sources copied)` : "skip"}\n` : "") +
              (options.target === "opus" || options.target === "aac" ? `Bitrate: ${options.target === "opus" ? options.opusBitrate : options.aacBitrate} kbit/s\n` : "") +
              (isLossyTarget(options.target) ? `ReplayGain: ${options.replayGain === "album" ? "track and album tags" : options.replayGain === "track" ? "track tags" : "off (source tags copied)"}\n` : "") +
              (isLossyTarget(options.target) ? `Cue sheets: ${options.splitCueSheets === true ? "split single-file albums into tracks" : "copy unchanged"}\n` : "") +
              (options.target === "mp3" ? `Artwork size: ${Number(options.maxArtworkSize) > 0 ? `fit within ${options.maxArtworkSize} px` : "keep original"}\n` : "") +
              (options.target === "flac" && flacOverrideResult.changes.length > 0
                ? `FLAC settings changed for this run only:\n${describeFlacOverrides(flacOverrideResult.changes).map((line) => `  ${line}`).join("\n")}\n` : "") +
              "\n"
            : selectedOperation === "catalog"
            ? `Rescan: ${options.fullRescan === true ? "deep (re-read every file)" : "quick (reuse unchanged files)"}\n` +
              `On an unreadable track: ${describeErrorPolicy("catalog", options.catalogErrorPolicy, options.catalogMaxErrors)}\n` +
              "Catalog database: updated (always saved)\n" +
              `Catalog JSON files: ${options.exportJson === true ? "written" : "not written"}\n` +
              `${describeArchive(configurationSnapshot?.configuration ?? null, String(options.archiveFlacMetadata ?? ""))}\n${replacementMessage}\n`
            : selectedOperation === "repair" && quickRepair
            ? `Selected repair paths:\n${quickRepair.paths.join("\n")}\n` +
              "Only selected audio is inspected. Unchanged companions in repaired folders may be copied.\n\n"
            : "") +
          "Sources are not intentionally modified. Existing destinations may be rejected unless overwrite is enabled. Continue?";
      if (!window.confirm(confirmationMessage)) return;
    }
    if (catalogReplacements) {
      for (const [index, replacement] of catalogReplacements.entries()) {
        if (!replacement) continue;
        const backupPath = await window.audioLibrary.pickCatalogReplacementBackup(
          selectedRows[index].library.mediaName || selectedSources[index]);
        if (!backupPath) return;
        replacement.backupPath = backupPath;
      }
    }
    if (selectionVersion !== previewVersionRef.current)
      throw new Error("The selection or options changed while preparing. Review them and start again.");
    setErrorMessage("");
    if (mode === "preview") {
      setPreviewReady(false);
      if (selectedOperation === "exportCatalogCsv") setExportPreview(null);
    }
    setOperationFailure(null);
    if (selectedOperation === "convert" || selectedOperation === "catalog") {
      setFailureRepairGroups([]);
      repairFailureContextRef.current = { roots: [...selectedSources], diagnostics: [] };
    }
    setRunState("running");
    runProgressRef.current = null;
    setRunProgress(null);
    setStructuredAvailable(null);
    setPauseAvailable(false);
    setPauseRequested(null);
    setElapsedMs(0);
    runStartedAtRef.current = performance.now();
    setRunOperationLabel(mode === "preview" ? "Preview" : operationInfo[selectedOperation].title);
    setRunOwner(selectedOperation);
    setRunMessage(mode === "preview" ? "Preparing a backend preview…" : "Starting the backend worker…");
    pauseRequestedRef.current = null;
    activePauseScopeRef.current = settings.pauseScope ?? "album";
    const requestId = crypto.randomUUID();
    cancelDuplicatePreparation();
    activeRequestRef.current = requestId;
    activeCatalogTimingRef.current = selectedOperation === "catalog" && !catalogReplacements
      ? { requestId, key: catalogTimingKey(String(options.tier)) } : null;
    activeSourceRef.current = 0;
    activePreviewVersionRef.current = previewVersionRef.current;
    activeModeRef.current = mode;
    activeOperationRef.current = selectedOperation;
    activeResumeRef.current = null;
    const submittedFindContext: DuplicateFindContext | null = selectedOperation === "duplicates"
      ? {
        profile: savedDuplicateProfile ?? null,
        setKey,
        collections: selectedCatalogs.map((collection) => ({
          catalogPath: catalogSelectionKey(collection), name: collection.name,
          sourcePath: collection.sourcePath, contentKey: collection.contentKey,
        })),
        configRevision: configurationSnapshot?.revision ?? "",
        catalogContext: catalogContextKey,
      } : null;
    activeFindContextRef.current = submittedFindContext;
    pendingFind.current = submittedFindContext;
    activeReportPathRef.current =
      (selectedOperation === "duplicates" || selectedOperation === "trackDuplicates") &&
        typeof parameters.reportPath === "string" ? parameters.reportPath : "";
    activeOutputPathRef.current = selectedOperation === "exportCatalogCsv"
      ? outputDirectory.trim() || configuredOutputDirectory.trim() || "the configured output folder"
      : "";
    activeDuplicateCopyPathsRef.current = [];
    activeDuplicateCopyOutputRef.current = "";
    setActiveRequest(requestId);
    const submission = {
      operation: selectedOperation,
      mode,
      parameters,
      ...(catalogReplacements ? { inputCatalogReplacements: catalogReplacements } : {}),
      ...(usesConfiguredSources && inputFolderExclusions.some((folders) => folders.length > 0)
        ? { inputFolderExclusions } : {}),
      ...(usesConfiguredSources
        ? selectedOperation === "catalog"
          ? { inputLibraryIds: selectedSourceIds }
          : { inputPaths: selectedSources }
        : {}),
    };
    activeCatalogSubmissionRef.current = selectedOperation === "catalog" ? submission : null;
    try {
      await window.audioLibrary.startOperation({ requestId, owner: selectedOperation ?? "catalog", ...submission });
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      activeCatalogTimingRef.current = null;
      activeRequestRef.current = "";
      activeModeRef.current = "run";
      activeOperationRef.current = null;
      activeResumeRef.current = null;
      activeFindContextRef.current = null;
      setActiveRequest("");
      setRunState("failed");
      setRunMessage(message);
      setPreviewReady(false);
      setOperationFailure({ message, diagnostics: [], rawDiagnostics: "", canChooseOutput: false });
    }
  }

  async function confirmCatalogMassRemoval() {
    const retry = pendingMassRemoval;
    if (!retry || activeRequestRef.current) return;
    if (retry.context !== catalogContextRef.current) {
      setPendingMassRemoval(null);
      return;
    }
    const library = retry.libraryId
      ? sourceLibraries.find(({ LibraryId }) => LibraryId === retry.libraryId) : undefined;
    const sourceName = library?.mediaName || library?.mediaPath || retry.sourceLabel || retry.libraryId || "this source";
    if (!window.confirm(massRemovalConfirmation(retry, sourceName))) return;
    const resuming = retry.request.operation === "resume";
    setPendingMassRemoval(null);
    setErrorMessage("");
    setOperationFailure(null);
    setRunState("running");
    runProgressRef.current = null;
    setRunProgress(null);
    setStructuredAvailable(null);
    setPauseAvailable(false);
    setPauseRequested(null);
    setElapsedMs(0);
    runStartedAtRef.current = performance.now();
    setRunOperationLabel(resuming ? `Resume: ${operationInfo.catalog.title}` : operationInfo.catalog.title);
    setRunOwner("catalog");
    setRunMessage(`Updating the catalog for ${sourceName} with your confirmation…`);
    pauseRequestedRef.current = null;
    activePauseScopeRef.current = settings.pauseScope ?? "album";
    const requestId = crypto.randomUUID();
    activeRequestRef.current = requestId;
    activeSourceRef.current = 0;
    activeModeRef.current = "run";
    // A confirmed resume is not re-offered if refused again; the user must start a new confirmation.
    activeOperationRef.current = resuming ? "resume" : "catalog";
    activeResumeRef.current = null;
    activeFindContextRef.current = null;
    activeReportPathRef.current = "";
    activeOutputPathRef.current = "";
    activeDuplicateCopyPathsRef.current = [];
    activeDuplicateCopyOutputRef.current = "";
    // The authorization covers this retry only, so a later refusal asks again.
    activeCatalogSubmissionRef.current = null;
    setActiveRequest(requestId);
    try {
      await window.audioLibrary.startOperation({ requestId, owner: "catalog", ...retry.request });
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      activeRequestRef.current = "";
      activeOperationRef.current = null;
      setActiveRequest("");
      setRunState("failed");
      setRunMessage(message);
      setOperationFailure({ message, diagnostics: [], rawDiagnostics: "", canChooseOutput: false });
    }
  }

  async function chooseDuplicateReportPath() {
    try {
      const reportPath = await window.audioLibrary.saveDuplicateReportPath();
      if (reportPath) setOption("reportPath", reportPath);
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error), "duplicates");
    }
  }

  async function chooseTrackDuplicateReportPath() {
    try {
      const selectedPath = await window.audioLibrary.saveTrackDuplicateReportPath(trackDuplicateReportPath);
      if (selectedPath) setOption("trackDuplicateReportPath", selectedPath);
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error), "duplicates");
    }
  }

  function cancelDuplicatePreparation() {
    duplicatePreparationRef.current?.abort();
    duplicatePreparationRef.current = null;
    setDuplicatePreparation("");
  }

  async function prepareDuplicateReport(
    reportPath: string,
    find: DuplicateFindContext,
  ) {
    cancelDuplicatePreparation();
    duplicateReportAvailableRef.current = false;
    setDuplicateReportAvailable(false);
    pendingFind.current = find;
    duplicatePreparationContextRef.current = catalogContextKey;
    const controller = new AbortController();
    const requestId = crypto.randomUUID();
    const cancelReader = () => {
      void window.audioLibrary.cancelDuplicateReport(requestId).catch((error: unknown) => {
        setErrorMessage(`Could not stop duplicate report loading: ${error instanceof Error ? error.message : String(error)}`,
          "duplicates");
      });
    };
    controller.signal.addEventListener("abort", cancelReader, { once: true });
    duplicatePreparationRef.current = controller;
    setErrorMessage("");
    setDuplicatePreparation("Loading duplicate groups...");
    try {
      const transfer = await window.audioLibrary.loadDuplicateReport(reportPath, requestId);
      controller.signal.removeEventListener("abort", cancelReader);
      controller.signal.throwIfAborted();
      if (transfer.status !== "completed") throw new Error("This duplicate report did not complete. Run the search again from the status panel above.");
      const groups: DuplicateReviewGroup[] = [];
      while (groups.length < transfer.groupCount) {
        controller.signal.throwIfAborted();
        const batch = await window.audioLibrary.readDuplicateReportGroups(transfer.id, groups.length);
        if (!batch.length) throw new Error("The duplicate report ended before all groups were loaded.");
        groups.push(...await mapInSlices(batch, (json) => JSON.parse(json) as DuplicateReviewGroup, controller.signal));
      }
      const report: DuplicateReport = {
        status: transfer.status,
        statistics: transfer.statistics,
        groups,
        ...(transfer.context ? { context: transfer.context } : {}),
      };
      controller.signal.throwIfAborted();
      if (pendingFind.current !== find) return;
      duplicateReportAvailableRef.current = true;
      setDuplicateReportAvailable(true);
      setDuplicateReport(report);
      setLoadedDuplicateReportPath(reportPath);
      setLoadedDuplicateSetKey(find.setKey);
      setLoadedDuplicateAt(new Date().toISOString());
      setLoadedDuplicateCollections(find.collections);
      setLoadedDuplicateConfigRevision(find.configRevision);
      setLoadedDuplicateCatalogContext(find.catalogContext);
      setDuplicateAutoSelection(null);
      setAutoSelectedDuplicatePaths([]);
      setSelectedDuplicatePaths([]);
      setManuallyChangedDuplicatePaths([]);
      setCopiedAlbums([]);
      setDuplicatePreparation("Preparing album suggestions...");
      const select = createDuplicateAutoSelector(report);
      const selection = find.profile ? await select(find.profile, controller.signal) : null;
      if (controller.signal.aborted || pendingFind.current !== find) return;
      duplicateSelector.current = { report, select };
      setDuplicateAutoSelection(selection);
      setAutoSelectedDuplicatePaths(selection?.selectedAlbums ?? []);
      setSelectedDuplicatePaths(selection?.selectedAlbums ?? []);
      setManuallyChangedDuplicatePaths([]);
    } catch (error) {
      if (!controller.signal.aborted) {
        setErrorMessage(`Could not prepare duplicate results from ${reportPath}: ` +
          `${error instanceof Error ? error.message : String(error)}. ` +
          "The report is kept on disk; run the search again from the status panel above.", "duplicates");
      }
    } finally {
      controller.signal.removeEventListener("abort", cancelReader);
      if (duplicatePreparationRef.current === controller) cancelDuplicatePreparation();
    }
  }

  function setAlbumSelected(group: DuplicateReport["groups"][number], albumPath: string, checked: boolean) {
    setSelectedDuplicatePaths((current) =>
      toggleAlbumSelection(current, group, albumPath, checked));
    setAutoSelectedDuplicatePaths((current) => current.filter((path) => path !== albumPath));
    setManuallyChangedDuplicatePaths((current) =>
      current.includes(albumPath) ? current : [...current, albumPath]);
  }

  async function applyDuplicateAutoSelection() {
    if (!duplicateReport || !duplicateSelectionProfiles) return;
    const profile = savedDuplicateProfile;
    if (!profile) {
      setErrorMessage("Choose a valid duplicate-selection profile first.");
      return;
    }
    if (manuallyChangedDuplicatePaths.length > 0 && !window.confirm(
      "Replace the current duplicate selections with this profile's suggestions?\n\n" +
      "Manual checkbox changes will be cleared. Suggestions are copied for review only after separate confirmation.")) return;
    cancelDuplicatePreparation();
    const controller = new AbortController();
    duplicatePreparationRef.current = controller;
    setDuplicatePreparation("Preparing album suggestions...");
    try {
      const selection = await duplicateSelectorFor(duplicateReport)(profile, controller.signal);
      if (controller.signal.aborted) return;
      setDuplicateAutoSelection(selection);
      setAutoSelectedDuplicatePaths(selection.selectedAlbums);
      setSelectedDuplicatePaths(selection.selectedAlbums);
      setManuallyChangedDuplicatePaths([]);
    } catch (error) {
      if (!controller.signal.aborted) {
        setErrorMessage(error instanceof Error ? error.message : String(error), "duplicates");
      }
    } finally {
      if (duplicatePreparationRef.current === controller) cancelDuplicatePreparation();
    }
  }

  function clearDuplicateAutoSelection() {
    setSelectedDuplicatePaths((current) =>
      current.filter((album) => !autoSelectedDuplicatePaths.includes(album)));
    setAutoSelectedDuplicatePaths([]);
  }

  function resetDuplicateGroup(groupIndex: number) {
    const group = duplicateReport?.groups[groupIndex];
    const decisionGroup = duplicateAutoSelection?.groups[groupIndex];
    if (!group || !decisionGroup) return;
    const selectedForGroup = Object.entries(decisionGroup.decisions)
      .filter(([, decision]) => decision.action === "copy").map(([album]) => album);
    setSelectedDuplicatePaths((current) => [
      ...current.filter((album) => !group.albums.includes(album)), ...selectedForGroup,
    ]);
    setAutoSelectedDuplicatePaths((current) => [
      ...current.filter((album) => !group.albums.includes(album)), ...selectedForGroup,
    ]);
    setManuallyChangedDuplicatePaths((current) => current.filter((album) => !group.albums.includes(album)));
  }

  async function selectDuplicateProfile(profileId: string) {
    if (!duplicateSelectionProfiles ||
        !duplicateSelectionProfiles.profiles.some((profile) => profile.id === profileId)) return;
    const next = { ...duplicateSelectionProfiles, activeProfileId: profileId };
    try {
      const saved = await window.audioLibrary.saveDuplicateSelectionProfiles(next);
      showSavedDuplicateProfiles(saved);
      setDuplicateProfileMessage("Profile selected. Apply it to update the current suggestions.");
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error), "duplicates");
    }
  }

  function updateDuplicateProfile<K extends keyof DuplicateSelectionProfile>(
    key: K,
    value: DuplicateSelectionProfile[K],
  ) {
    setDuplicateSelectionProfiles((current) => current ? ({
      ...current,
      profiles: current.profiles.map((profile) =>
        profile.id === editingDuplicateProfileId ? { ...profile, [key]: value } : profile),
    }) : current);
  }

  async function saveDuplicateSelectionProfiles() {
    if (!duplicateSelectionProfiles) return;
    setDuplicateProfileMessage("");
    try {
      const saved = await window.audioLibrary.saveDuplicateSelectionProfiles(duplicateSelectionProfiles);
      showSavedDuplicateProfiles(saved);
      setDuplicateProfileMessage("Duplicate-selection profiles saved.");
    } catch (error) {
      setDuplicateProfileMessage(error instanceof Error ? error.message : String(error));
    }
  }

  async function openAlbumFolders(albums: string[]) {
    if (!duplicateReportAvailableRef.current) {
      setErrorMessage("The displayed report is no longer available. Reopen it before opening album folders.");
      return;
    }
    const failures: string[] = [];
    for (const album of albums) {
      if (!duplicateReportAvailableRef.current) break;
      try {
        await window.audioLibrary.openAlbumFolder(album);
      } catch (error) {
        failures.push((error instanceof Error ? error.message : String(error))
          .replace(/^Error invoking remote method 'duplicates:open-album-folder': (?:Error: )?/, ""));
      }
    }
    if (failures.length > 0) setErrorMessage(failures.join(" "));
  }

  async function copySelectedAlbumsForReview(albumPaths = selectedDuplicatePaths, groupNumber?: number) {
    if (hasCatalogFolderExclusions) {
      setErrorMessage("Whole-album copy is not available with folder exclusions. Include all folders and search again.");
      return;
    }
    if (!duplicateReportAvailableRef.current) {
      setErrorMessage("The displayed report is no longer available. Reopen it before copying albums for review.");
      return;
    }
    if (duplicateInputsPending || !duplicateReportMatchesSelection) {
      setErrorMessage("Wait for the duplicate results for the selected collections before copying albums for review.");
      return;
    }
    if (!albumPaths.length || !selectedCatalogIds.length) {
      setErrorMessage("Select the duplicate albums to copy for review first.");
      return;
    }
    if (!outputDirectory.trim()) {
      setErrorMessage("Set the output directory (OutDirectory) in Settings > Library & paths to store review copies.");
      return;
    }
    if (!window.confirm(
      `Copy ${albumPaths.length} selected album folder(s)` +
      `${groupNumber === undefined ? "" : ` from Group ${groupNumber} only`} for review?\n\n` +
      `Selection: ${albumPaths.filter((album) => autoSelectedDuplicatePaths.includes(album) &&
        !manuallyChangedDuplicatePaths.includes(album)).length} auto-suggested, ` +
      `${albumPaths.filter((album) => !autoSelectedDuplicatePaths.includes(album) ||
        manuallyChangedDuplicatePaths.includes(album)).length} manually selected.\n\n` +
      `Review copies go to ${duplicateReviewFolder(outputDirectory)}. Source albums are never moved or deleted. ` +
      "Catalog JSON and databases are unchanged.")) {
      return;
    }
    setErrorMessage("");
    setOperationFailure(null);
    setRunState("running");
    setRunMessage("Starting duplicate review…");
    runProgressRef.current = null;
    setRunProgress(null);
    setStructuredAvailable(null);
    setElapsedMs(0);
    runStartedAtRef.current = performance.now();
    setRunOperationLabel("Copy duplicates for review");
    setRunOwner("duplicates");
    const requestId = crypto.randomUUID();
    activeRequestRef.current = requestId;
    activeModeRef.current = "run";
    activeOperationRef.current = "duplicates";
    activeReportPathRef.current = "";
    activeFindContextRef.current = null;
    pendingFind.current = null;
    activeDuplicateCopyPathsRef.current = [...albumPaths];
    activeDuplicateCopyOutputRef.current = outputDirectory;
    setActiveRequest(requestId);
    try {
      const parameters = duplicateCopyParameters({
        libraryIds: selectedCatalogIds,
        outputDirectory,
        configuredOutputDirectory,
        albumPaths,
      });
      await window.audioLibrary.startOperation({
        requestId,
        owner: "duplicates",
        operation: "duplicates",
        parameters,
      });
    } catch (error) {
      const message = `Copying duplicates for review failed: ${error instanceof Error ? error.message : String(error)} ` +
        "Source albums are unchanged.";
      activeRequestRef.current = "";
      activeModeRef.current = "run";
      activeOperationRef.current = null;
      activeFindContextRef.current = null;
      activeReportPathRef.current = "";
      activeDuplicateCopyPathsRef.current = [];
      activeDuplicateCopyOutputRef.current = "";
      setActiveRequest("");
      setRunState("failed");
      setRunMessage(message);
      setOperationFailure({ message, diagnostics: [], rawDiagnostics: "", canChooseOutput: false });
    }
  }

  async function cancelOperation() {
    if (!activeRequest || !window.confirm(
      "Stop this worker now? Verified outputs already installed remain; temporary files may need inspection.")) {
      return;
    }
    setRunMessage("Stopping the backend worker…");
    try {
      await window.audioLibrary.cancelOperation(activeRequest);
    } catch (error) {
      setErrorMessage(`Could not stop the worker: ${error instanceof Error ? error.message : String(error)}`,
        runOwnerScreenRef.current ?? screenRef.current);
    }
  }

  async function pauseOperation() {
    if (!activeRequest) return;
    const requestId = activeRequest;
    const scope = activePauseScopeRef.current;
    setPauseRequested(scope);
    pauseRequestedRef.current = scope;
    setRunMessage(pauseMessage(scope, runProgressRef.current?.phase));
    try {
      const accepted = await window.audioLibrary.pauseOperation(requestId);
      if (activeRequestRef.current !== requestId) return;
      if (!accepted) {
        throw new Error("The operation has finished or cannot be paused. Refresh unfinished work.");
      }
    } catch (error) {
      if (activeRequestRef.current !== requestId) return;
      setPauseRequested(null);
      pauseRequestedRef.current = null;
      setRunMessage("Pause was not accepted; the operation may still be running.");
      setErrorMessage(`Could not pause: ${error instanceof Error ? error.message : String(error)}`,
        runOwnerScreenRef.current ?? screenRef.current);
    }
  }

  // Resume replays the job's saved request; only its error policy may follow this page, and only after review.
  function errorPolicyChangeFor(work: UnfinishedWork) {
    return work.operation === "convert"
      ? resumeErrorPolicyChange(work, options.convertErrorPolicy, options.convertMaxErrors)
      : work.operation === "catalog"
        ? resumeErrorPolicyChange(work, options.catalogErrorPolicy, options.catalogMaxErrors) : null;
  }

  function requestResume(work: UnfinishedWork, skipSuspect = false) {
    const change = errorPolicyChangeFor(work);
    if (change) {
      setPendingResumePolicy({ work, skipSuspect });
      return;
    }
    void continueUnfinishedWork(work, "resume", skipSuspect);
  }

  function resumeWithSavedErrorPolicy(pending: { work: UnfinishedWork; skipSuspect: boolean;
    change: ResumeErrorPolicyChange }) {
    const saved = pending.change.saved;
    if (saved) {
      const convert = pending.work.operation === "convert";
      setOption(convert ? "convertErrorPolicy" : "catalogErrorPolicy", saved.policy);
      if (saved.policy === "limit") setOption(convert ? "convertMaxErrors" : "catalogMaxErrors", saved.limit);
    }
    setPendingResumePolicy(null);
    void continueUnfinishedWork(pending.work, "resume", pending.skipSuspect);
  }

  async function continueUnfinishedWork(work: UnfinishedWork, operation: "resume" | "retryFailedItems",
    skipSuspect = false, acceptChanges = false, errorPolicy?: ResumeErrorPolicy) {
    if (refreshingUnfinishedWork || dismissingWork) return;
    if (activeRequest) {
      setErrorMessage("Wait for the current operation to finish, or pause it, before resuming other work.");
      return;
    }
    setPendingResumePolicy(null);
    repairFailureContextRef.current = { roots: [work.input], diagnostics: [] };
    const requestId = crypto.randomUUID();
    setErrorMessage("");
    setOperationFailure(null);
    setPreviewReady(false);
    setRunState("running");
    runProgressRef.current = null;
    setRunProgress(null);
    setStructuredAvailable(null);
    setPauseAvailable(false);
    setPauseRequested(null);
    setElapsedMs(0);
    runStartedAtRef.current = performance.now();
    const title = operationInfo[work.operation as WorkflowOperation]?.title ?? work.operation;
    setRunOperationLabel(`${operation === "resume" ? "Resume" : "Retry failed files"}: ${title}`);
    setRunOwner(workScreen(work));
    setRunMessage(operation === "resume"
      ? "Loading saved progress. Large jobs can take a while before scanning or processing continues…"
      : "Retrying the files that failed…");
    pauseRequestedRef.current = null;
    activePauseScopeRef.current = settings.pauseScope ?? "album";
    cancelDuplicatePreparation();
    activeRequestRef.current = requestId;
    activeSourceRef.current = 0;
    activeModeRef.current = "run";
    activeOperationRef.current = operation;
    activeResumeRef.current = operation === "resume"
      ? { work, skipSuspect, ...(errorPolicy ? { errorPolicy } : {}) } : null;
    setPendingResumeChanges(null);
    pendingFind.current = null;
    activeReportPathRef.current = "";
    activeFindContextRef.current = null;
    activeDuplicateCopyPathsRef.current = [];
    setActiveRequest(requestId);
    try {
      await window.audioLibrary.startOperation({
        requestId, owner: workScreen(work), operation, mode: "run",
        parameters: {
          jobId: work.jobId,
          ...(skipSuspect ? { skipSuspect: true } : {}),
          ...(acceptChanges ? { acceptChanges: true } : {}),
          ...(operation === "resume" && errorPolicy ? resumeErrorPolicyParameters(errorPolicy) : {}),
        },
      });
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      activeRequestRef.current = "";
      activeOperationRef.current = null;
      activeResumeRef.current = null;
      setActiveRequest("");
      setRunState("failed");
      setRunMessage(message);
      setOperationFailure({ message, diagnostics: [], rawDiagnostics: "", canChooseOutput: false });
    }
  }

  async function dismissUnfinishedWork(work: UnfinishedWork) {
    if (activeRequestRef.current || refreshingUnfinishedWork || dismissingWork) return;
    const mayLeaveMarker = (work.operation === "convert" || work.operation === "repair") &&
      work.status !== "failed-items";
    if (!window.confirm(
      `Forget this unfinished ${work.operation}?\n\n${work.input}\n\n` +
      (work.output ? `Output: ${work.output}\n\n` : "") +
      "Completed outputs stay where they are, but this run can no longer be resumed." +
      (mayLeaveMarker ? "\n\nIf an in-progress marker remains, it will block a new run into the same folder. " +
        "Choose another output folder or resolve the marker before retrying there." : ""))) {
      return;
    }
    setDismissedWorkNotice("");
    setDismissingWork(true);
    try {
      const notice = await window.audioLibrary.dismissUnfinishedWork(work.jobId);
      if (!notice) throw new Error("The backend did not confirm dismissal.");
      setDismissedWorkNotice(notice);
      await refreshUnfinishedWork();
    } catch (error) {
      setUnfinishedMessage(`Could not dismiss: ${error instanceof Error ? error.message : String(error)}`);
    } finally {
      setDismissingWork(false);
    }
  }

  const settingsSave = configurationTab === "Backend connection" ? {
    label: "Save desktop settings", run: saveSettings, title: buttonHelp.saveDesktop,
  } : configurationTab === "Library work" ? {
    label: "Save library work settings", run: saveLibraryWorkSettings,
  } : configurationTab === "Duplicate selection" ? duplicateSelectionProfiles && {
    label: "Save duplicate-selection profiles", run: saveDuplicateSelectionProfiles,
  } : configurationSnapshot && {
    label: "Validate and save backend settings", run: saveBackendConfiguration, title: buttonHelp.saveBackend,
  };
  const selectionCount = usesConfiguredSources ? selectedSources.length
    : usesCatalogInput && usesCatalogPicker ? selectedCatalogs.length : null;
  const hasFolderExclusions = usesConfiguredSources ? inputFolderExclusions.some((folders) => folders.length > 0)
    : usesCatalogInput ? hasCatalogFolderExclusions : repairFolderExclusions.length > 0;
  const selectionLabel = usesConfiguredSources ? "library" : "collection";

  return (
    <div className="shell">
      <aside className="rail">
        <div className="brand">
          <div className="brand-mark" aria-hidden="true"><span /><span /><span /></div>
          <div><strong>AudioLibrary</strong><small>Toolkit</small></div>
        </div>
        <div className="rail-caption">Library work</div>
        <nav aria-label="Operations">
          {(Object.keys(operationInfo).filter((operation) => operation !== "exportCatalogCsv") as WorkflowOperation[]).map((operation) => (
            <button
              className={`nav-item ${screen === operation ? "selected" : ""}`}
              key={operation}
              onClick={() => setScreen(operation)}
              type="button"
            >
              <span className={`nav-glyph glyph-${operation}`} aria-hidden="true" />
              <span>{operationInfo[operation].title}</span>
            </button>
          ))}
        </nav>
        <div className="rail-caption">Data</div>
        <nav aria-label="Data">
          <button
            className={`nav-item ${databaseTab ? "selected" : ""}`}
            onClick={() => void openDatabaseTab("overview")}
            type="button"
          >
            <span className="nav-glyph glyph-database" aria-hidden="true" />
            <span>Database</span>
          </button>
        </nav>
        <div className="rail-bottom">
          <div className="backend-state">
            <span className={`state-dot ${settings.backendPath ? "online" : ""}`} />
            <span>{settings.backendPath ? "Backend selected" : "Backend not set"}</span>
          </div>
          <button
            className={`nav-item settings-link ${screen === "settings" ? "selected" : ""}`}
            onClick={() => setScreen("settings")}
            type="button"
          >
            <span className="settings-glyph" aria-hidden="true">⚙</span>
            <span>Settings</span>
          </button>
          <p className="version-label">Worker protocol 1</p>
        </div>
      </aside>

      <div className="workbench-layout">
      <div className="application-status">
        <section className="run-status" aria-label="Operation status">
          <span className={`status-mark mark-${runState}`} aria-hidden="true">
            {runState === "succeeded" ? "✓" : runState === "failed" ? "!" : runState === "cancelled" ? "–" :
              runState === "paused" ? "‖" : runState === "running" ? "…" : "·"}
          </span>
          <RunProgress progress={runProgress} state={runState} message={runMessage}
            operation={runOperationLabel} elapsedMs={elapsedMs} structuredAvailable={structuredAvailable} />
          {isRunning && pauseAvailable && (
            <button className="quiet-button" onClick={() => void pauseOperation()} type="button"
              disabled={pauseRequested !== null} aria-busy={pauseRequested !== null}
              title={`Save progress after the current ${activePauseScopeRef.current === "item" ? "track" : "album"}. Change future runs in Settings > Library work.`}>
              {pauseRequested ? "Pausing…" : "Pause"}
            </button>
          )}
          {isRunning && (
            <button className="quiet-button danger-text" onClick={() => void cancelOperation()} type="button"
              title="Request cancellation of the active worker. Completed outputs remain; later sources are not started. Use Pause instead when you want to resume saved progress.">
              Stop
            </button>
          )}
          {activeRequest && runOwnerScreen && runOwnerScreen !== screen && (
            <button className="quiet-button" type="button" onClick={() => setScreen(runOwnerScreen)}
              title={`Return to the active ${taskTitle(runOwnerScreen)} page.`}>
              View {taskTitle(runOwnerScreen)}
            </button>
          )}
          <button
            ref={viewLogsButtonRef}
            className={`quiet-button ${runState === "failed" ? "attention-button" : ""}`}
            aria-haspopup="dialog"
            onClick={() => setLogsOpen(true)}
            type="button"
          >
            <ActionIcon name="logs" />View logs
          </button>
        </section>
        <details ref={notificationsRef} className="notification-center"
          onToggle={(event) => setNotificationsOpen(event.currentTarget.open)} onKeyDown={(event) => {
          if (event.key === "Escape") {
            event.preventDefault();
            event.currentTarget.open = false;
            event.currentTarget.querySelector("summary")?.focus();
          }
        }}>
          <summary className="notification-trigger" aria-disabled={notificationCount === 0}
            onClick={(event) => {
              if (notificationCount === 0) event.preventDefault();
            }}>
            Notifications <span className="notification-count" role="status">{notificationCount}</span>
            {refreshingUnfinishedWork && <span className="notification-checking">Checking saved jobs…</span>}
          </summary>
          <section id={notificationsDrawerId} className="notification-drawer" aria-label="Notifications">
            <header className="notification-heading">
              <div><h2>Notifications</h2><p>App notices and activity for {pageTitle}.</p></div>
              <button type="button" className="quiet-button compact-button"
                onClick={() => {
                  if (notificationsRef.current) {
                    notificationsRef.current.open = false;
                    notificationsRef.current.querySelector("summary")?.focus();
                  }
                }}>Close</button>
            </header>
            {notificationCount === 0 && <p className="field-note">No notifications to review.</p>}
            {visibleRestoredNotifications.map((item) => {
              const from = [
                item.connection.backendPath && `Backend: ${item.connection.backendPath}`,
                item.connection.configPath && `Config: ${item.connection.configPath}`,
              ].filter(Boolean).join(" · ") || "No backend connection recorded";
              const sameConnection = !settings.backendPath ||
                (item.connection.backendPath.toLowerCase() === settings.backendPath.toLowerCase() &&
                  item.connection.configPath.toLowerCase() === settings.configPath.toLowerCase());
              const title = item.kind === "operationFailure" ? `${taskTitle(item.owner)} failed`
                : item.kind === "taskError" ? `${taskTitle(item.owner)} needs attention`
                  : item.kind === "dismissedJob" ? "Unfinished work dismissed"
                    : item.kind === "resumeSettingsChanged" ? `${taskTitle(item.owner)} needs review`
                      : item.kind === "closedDuringOperation" ? "App closed during an operation"
                        : "Previous notifications could not be restored";
              const message = item.kind === "operationFailure" || item.kind === "taskError" ||
                item.kind === "dismissedJob" || item.kind === "closedDuringOperation" ||
                item.kind === "restoreWarning"
                ? item.message
                : `Output settings changed for saved job ${item.jobId}. Review before resuming.`;
              return (
                <article className={`restored-notification restored-${item.kind}`} key={item.id} role="status">
                  <header>
                    <strong>{title}</strong>
                    <time dateTime={item.createdAt}>From previous session · {reportDate(item.createdAt)}</time>
                  </header>
                  <p>{message}</p>
                  <p className="restored-notification-connection" title={from}>
                    {sameConnection ? "Connection" : "Different connection"}: {from}
                  </p>
                  <div className="restored-notification-actions">
                    {(item.kind === "operationFailure" || item.kind === "taskError") && (
                      <button type="button" className="quiet-button compact-button"
                        aria-expanded={expandedRestoredNotification === item.id}
                        onClick={() => setExpandedRestoredNotification((current) =>
                          current === item.id ? "" : item.id)}>
                        {expandedRestoredNotification === item.id ? "Hide details" : "View details"}
                      </button>
                    )}
                    {item.kind === "operationFailure" && (
                      <button type="button" className="quiet-button compact-button"
                        onClick={() => void openLogWindow()}>View logs</button>
                    )}
                    {item.kind === "resumeSettingsChanged" && restoredResumeJobs.has(item.jobId) && (
                      <button type="button" className="quiet-button compact-button"
                        onClick={() => {
                          const work = restoredResumeJobs.get(item.jobId);
                          if (!work) return;
                          setPendingResumeChanges({ work, skipSuspect: item.skipSuspect });
                          setRestoredNotifications((current) => current.filter(({ id }) => id !== item.id));
                          setScreen(item.owner);
                        }}>View job</button>
                    )}
                    <button type="button" className="quiet-button compact-button"
                      aria-label={`Dismiss ${title}`}
                      onClick={() => setRestoredNotifications((current) =>
                        current.filter(({ id }) => id !== item.id))}>Dismiss</button>
                  </div>
                  {expandedRestoredNotification === item.id && (
                    <div className="restored-notification-details">
                      {item.kind === "operationFailure" && item.diagnostics.map((diagnostic, index) => (
                        <section className="failure-detail" key={index}>
                          <p>{diagnostic.message}</p>
                          {diagnostic.path && <p className="failure-path"><strong>Affected path:</strong> {diagnostic.path}</p>}
                          {diagnostic.actions.length > 0 && <>
                            <strong>How to resolve it</strong>
                            <ul>{diagnostic.actions.map((action, actionIndex) =>
                              <li key={actionIndex}>{action}</li>)}</ul>
                          </>}
                        </section>
                      ))}
                      {item.kind === "operationFailure" && item.rawDiagnostics && (
                        <details><summary>Backend diagnostics</summary><pre>{item.rawDiagnostics}</pre></details>
                      )}
                    </div>
                  )}
                </article>
              );
            })}
        {operationFailure && operationFailureScreen !== screen && operationFailureScreen && (
          <div className="task-global-notice" role="status">
            <strong>{taskTitle(operationFailureScreen)} needs attention.</strong>
            <span>{operationFailure.message}</span>
            <button type="button" className="quiet-button compact-button"
              onClick={() => setScreen(operationFailureScreen)}>
              View details
            </button>
            <button type="button" className="quiet-button compact-button"
              aria-label={`Dismiss ${taskTitle(operationFailureScreen)} failure notice`}
              onClick={() => { setOperationFailure(null); setPendingMassRemoval(null); }}>
              Dismiss
            </button>
          </div>
        )}
        {errorMessage && errorScreen !== screen && (
          <div className="task-global-notice" role="status">
            <strong>{taskTitle(errorScreen ?? screen)} needs attention.</strong>
            <span>{errorMessage}</span>
            <button type="button" className="quiet-button compact-button"
              onClick={() => setScreen(errorScreen ?? screen)}>
              View details
            </button>
            <button type="button" className="quiet-button compact-button"
              aria-label={`Dismiss ${taskTitle(errorScreen ?? screen)} notice`}
              onClick={() => setErrorMessage("")}>
              Dismiss
            </button>
          </div>
        )}

        {(!folderScopesReady || folderScopeSaving || folderScopeError) && (
          <div className="alert" role={folderScopeError ? "alert" : "status"}>
            <strong>Folder selections</strong>
            <span>{folderScopeError || (folderScopeSaving
              ? "Saving folder selections…"
              : "Loading saved folder selections…")}</span>
            {folderScopeError && <button type="button" className="quiet-button compact-button"
              onClick={() => void retryFolderScopePersistence()}>
              {folderScopesReady ? "Retry save" : "Retry"}
            </button>}
          </div>
        )}

        {!activeRequest && otherUnfinishedWork.map(([owner, count]) => (
          <div key={owner} className="task-global-notice unfinished-global" role="status">
            <strong>{taskTitle(owner)} has {count === 1 ? "an unfinished job" : `${count} unfinished jobs`}.</strong>
            <span>Resume or dismiss it from its page.</span>
            <button type="button" className="quiet-button compact-button"
              aria-label={`View unfinished ${taskTitle(owner)} work`} onClick={() => setScreen(owner)}>
              View
            </button>
          </div>
        ))}

        {!activeRequest && (refreshingUnfinishedWork || dismissingWork || pageUnfinishedWork.length > 0 ||
            unfinishedMessage || pageResumeChanges || dismissedWorkNotice) && (
          <section className="unfinished-work" aria-label="Unfinished work"
            aria-busy={refreshingUnfinishedWork || dismissingWork}>
            <div className="unfinished-head">
              <strong>Unfinished work</strong>
              {pageUnfinishedWork.length > 0 &&
                <span>Resume continues a saved job. Refresh only checks whether its status or output availability changed.</span>}
              {!refreshingUnfinishedWork && (pageUnfinishedWork.length > 0 || unfinishedMessage) && (
                <button className="quiet-button compact-button" type="button"
                  title="Reload saved job status. This does not start or resume any work."
                  disabled={dismissingWork} onClick={() => void refreshUnfinishedWork()}>
                  Refresh unfinished work
                </button>
              )}
            </div>
            {(refreshingUnfinishedWork || dismissingWork) && (
              <p className="busy-status" role="status">{dismissingWork
                ? "Dismissing saved job. Completed outputs will not be changed…"
                : "Checking for saved jobs before starting new work…"}</p>
            )}
            {unfinishedMessage && <p className="unfinished-error">{unfinishedMessage}</p>}
            {dismissedWorkNotice && (
              <div className="unfinished-notice">
                <p role="status">{dismissedWorkNotice}</p>
                <button className="quiet-button compact-button" type="button"
                  onClick={() => setDismissedWorkNotice("")}>Clear notice</button>
              </div>
            )}
            <ul>
              {pageUnfinishedWork.map((work) => (
                <li key={work.jobId} className={`unfinished-${work.status}`}>
                  <div className="unfinished-text">
                    <strong>{operationInfo[work.operation as WorkflowOperation]?.title ?? work.operation}</strong>
                    <span title={work.input}>{work.input}</span>
                    {work.output && <span title={work.output}>Output: {work.output}</span>}
                    <span>{describeUnfinishedWork(work)}{work.updated ? ` Last saved ${work.updated}.` : ""}</span>
                    {work.status === "stale" && (
                      <span>Reconnect the output drive or restore the original output folder, then refresh. Resume is unavailable without the original recovery marker.</span>
                    )}
                    {(work.operation === "scan" || work.operation === "catalog") && (
                      <span>Resume reloads saved results and checks the folder and track inventory again, then fetches only unfinished or changed records.</span>
                    )}
                    {work.lastItem && work.status !== "failed-items" && work.status !== "stale" && (
                      <span title={work.lastItem}>Will restart at: {work.lastItem}</span>
                    )}
                    {work.suspects.length > 0 && (
                      <span className="unfinished-warning" title={work.suspects.join("\n")}>
                        Stopped repeatedly on: {work.suspects[0]}
                        {work.suspects.length > 1 ? ` (+${work.suspects.length - 1} more)` : ""}
                      </span>
                    )}
                    {(work.failedItems?.length ?? 0) > 0 && (
                      <details className="unfinished-failed-items">
                        <summary>Review {work.failedItems!.length.toLocaleString()} failed {work.failedItems!.length === 1 ? "file" : "files"}</summary>
                        <ul>
                          {work.failedItems!.slice(0, 200).map((item) => <li key={item}><code>{item}</code></li>)}
                        </ul>
                        {work.failedItems!.length > 200 && <p className="field-note">Only the first 200 files are shown.</p>}
                      </details>
                    )}
                  </div>
                  <div className="unfinished-actions">
                    {work.status === "failed-items" ? (
                      <button className="quiet-button compact-button" type="button" disabled={refreshingUnfinishedWork || dismissingWork}
                        title="Retry only the files recorded as failed in this job."
                        onClick={() => void continueUnfinishedWork(work, "retryFailedItems")}>
                        Retry failed files
                      </button>
                    ) : work.status !== "stale" && work.status !== "running" && (
                      <>
                        <button className="quiet-button compact-button" type="button" disabled={refreshingUnfinishedWork || dismissingWork}
                          title="Continue this saved job using its original sources and settings. If this page's error policy differs from the job's, you are asked which one to use."
                          onClick={() => requestResume(work)}>
                          Resume
                        </button>
                        {work.suspects.length > 0 && (
                          <button className="quiet-button compact-button" type="button" disabled={refreshingUnfinishedWork || dismissingWork}
                            title="Resume, recording the files the run kept stopping on as failed instead of trying them again."
                            onClick={() => requestResume(work, true)}>
                            Resume, skip problem files
                          </button>
                        )}
                      </>
                    )}
                    {work.status !== "running" && (
                      <button className="quiet-button compact-button danger-text" type="button"
                        title="Remove this saved job from Unfinished work. This does not undo completed outputs or delete source audio."
                        disabled={refreshingUnfinishedWork || dismissingWork} onClick={() => void dismissUnfinishedWork(work)}>
                        Dismiss
                      </button>
                    )}
                  </div>
                </li>
              ))}
            </ul>
            {pageResumePolicy && errorPolicyChangeFor(pageResumePolicy.work) && (() => {
              const { work } = pageResumePolicy;
              const change = errorPolicyChangeFor(work)!;
              const kind = work.operation === "convert" ? "convert" : "catalog";
              const describe = (policy: ResumeErrorPolicy) =>
                describeErrorPolicy(kind, policy.policy, policy.policy === "limit" ? policy.limit : undefined);
              return (
                <div className="unfinished-warning" role="alert" aria-label="Error policy changed since the job started">
                  <strong>Error policy changed since this job started</strong>
                  <p>
                    Resuming replays the job's saved settings. Only the error policy can follow this page, and
                    only for this session; the job keeps its saved policy for later resumes.
                  </p>
                  <p>
                    Job's saved policy: {change.saved ? describe(change.saved)
                      : "the configured ContinueOnError default when the job started"}.
                    <br />This page: {describe(change.page)}.
                  </p>
                  <div className="unfinished-actions">
                    <button className="quiet-button compact-button" type="button"
                      disabled={refreshingUnfinishedWork || dismissingWork}
                      title="Resume using this page's error policy for this session."
                      onClick={() => void continueUnfinishedWork(work, "resume", pageResumePolicy.skipSuspect,
                        false, change.page)}>
                      Resume with this page's policy
                    </button>
                    <button className="quiet-button compact-button" type="button"
                      disabled={refreshingUnfinishedWork || dismissingWork}
                      title={change.saved
                        ? "Set this page's error policy back to the job's saved policy, then resume."
                        : "Resume with the job's saved request; this page is not changed."}
                      onClick={() => resumeWithSavedErrorPolicy({ ...pageResumePolicy, change })}>
                      {change.saved ? "Revert to job's policy and resume" : "Resume with job's policy"}
                    </button>
                    <button className="quiet-button compact-button" type="button"
                      onClick={() => setPendingResumePolicy(null)}>
                      Cancel
                    </button>
                  </div>
                </div>
              );
            })()}
            {pageResumeChanges && (
              <div className="unfinished-warning" role="alert">
                <strong>Output-shaping settings changed</strong>
                <p>
                  This saved job was started with different output settings. Continuing could mix outputs made
                  with different settings. Restore the original settings or explicitly confirm using the current
                  settings before resuming.
                </p>
                <div className="unfinished-actions">
                  <button className="quiet-button compact-button" type="button"
                    disabled={refreshingUnfinishedWork || dismissingWork} onClick={() => {
                    const pending = pageResumeChanges;
                    if (!window.confirm(
                      "Resume with the current output-shaping settings?\n\n" +
                      "This can mix outputs made with different settings. The worker will record the current " +
                      "settings for this job. Continue only if that is acceptable.")) return;
                    void continueUnfinishedWork(pending.work, "resume", pending.skipSuspect, true, pending.errorPolicy);
                  }}>
                    Resume with current settings…
                  </button>
                  <button className="quiet-button compact-button" type="button"
                    onClick={() => setPendingResumeChanges(null)}>
                    Not now
                  </button>
                </div>
              </div>
            )}
          </section>
        )}

        {errorMessage && errorScreen === screen && (
          <div className="alert" role="alert">
            <strong>{pageTitle} needs attention</strong>
            <span>{errorMessage}</span>
            <button type="button" onClick={() => setErrorMessage("")} aria-label="Dismiss error">×</button>
          </div>
        )}

        {operationFailure && operationFailureScreen === screen && <OperationFailure
          operation={taskTitle(operationFailureScreen ?? screen)} failure={operationFailure}
          onChooseOutput={() => void chooseRecoveryOutput()} onViewLogs={() => setLogsOpen(true)}
          onConfirmCatalogUpdate={pendingMassRemoval && !isRunning
            ? () => void confirmCatalogMassRemoval() : undefined}
          repairActions={!isRunning && (operationFailureScreen === "convert" || operationFailureScreen === "catalog")
            ? failureRepairGroups.map((group) => ({
              label: `Quick repair ${group.items.length} failed track(s)…`,
              title: group.sourcePath,
              run: () => prepareQuickRepair(group.sourcePath, group.items),
            })) : []}
          onQuickRepair={!isRunning ? (diagnostic, album) => {
            const group = failureRepairGroups.find((entry) =>
              entry.items.some((item) => item.path === diagnostic.path));
            if (group) prepareQuickRepair(group.sourcePath, [diagnostic], album);
          } : undefined}
          canQuickRepair={(diagnostic) => failureRepairGroups.some((group) =>
            group.items.some((item) => item.path === diagnostic.path))}
          canRepairAlbum={(diagnostic) => failureRepairGroups.some((group) =>
            group.items.some((item) => item.path === diagnostic.path && item.relativePath?.includes("/")))}
          onDismiss={() => { setOperationFailure(null); setPendingMassRemoval(null); }} />}
          </section>
        </details>
        {!isRunning && failureRepairScreen === screen && failureRepairGroups.length > 0 &&
          (!operationFailure || operationFailureScreen !== screen) && (
          <OperationFailure operation={pageTitle} completedWithErrors
            failure={{ message: "Review the reported unreadable tracks. Repair suggestions are not guaranteed fixes; " +
              "the worker reports a bounded sample. Catalog library also keeps its published failure list.",
              diagnostics: failureRepairGroups.flatMap((group) => group.items.map((item) => ({
                code: item.code ?? "track-failed", message: item.message ?? "Track could not be read",
                path: item.path ?? `${group.sourcePath}\\${item.relativePath}`, actions: [],
              }))), rawDiagnostics: "", canChooseOutput: false }}
            repairActions={failureRepairGroups.map((group) => ({
              label: `Quick repair ${group.items.length} failed track(s)…`, title: group.sourcePath,
              run: () => prepareQuickRepair(group.sourcePath, group.items),
            }))}
            onChooseOutput={() => void chooseRecoveryOutput()} onViewLogs={() => setLogsOpen(true)}
            onQuickRepair={(diagnostic, album) => {
              const group = failureRepairGroups.find((entry) =>
                entry.items.some((item) => item.path === diagnostic.path));
              if (group) prepareQuickRepair(group.sourcePath, [diagnostic], album);
            }}
            canQuickRepair={() => true}
            canRepairAlbum={(diagnostic) => failureRepairGroups.some((group) =>
              group.items.some((item) => item.path === diagnostic.path && item.relativePath?.includes("/")))}
            onDismiss={() => setFailureRepairGroups([])} />
        )}
        {priorityNotices.length > 0 && (
          <div className="priority-notification" role="status" aria-live="polite">
            <button type="button" className={`priority-notification-button ${priorityIsError ? "is-error" : "is-warning"}`}
              aria-controls={notificationsDrawerId} aria-expanded={notificationsOpen}
              aria-label={`Open notifications: ${priorityNotices.length} ${priorityNotices.length === 1 ? "issue needs" : "issues need"} attention. ${priorityNotices[0]}`}
              title={priorityNotices[0]}
              onClick={() => {
                const center = notificationsRef.current;
                if (!center) return;
                center.open = true;
                center.querySelector<HTMLButtonElement>(".notification-heading button")?.focus();
              }}>
              <ActionIcon name={priorityIsError ? "error" : "warning"} />
              <strong>Needs attention{priorityNotices.length > 1 ? ` (${priorityNotices.length})` : ""}</strong>
              <span className="priority-notification-message">{priorityNotices[0]}</span>
              <span className="priority-notification-action">View</span>
            </button>
          </div>
        )}
      </div>
      <main className="workbench">
        <header className="page-head">
          <div>
            <h1>{pageTitle}</h1>
            <p>{pageDescription}</p>
          </div>
          {selectedOperation === "catalog" && (
            <button className="quiet-button" type="button" onClick={() => void openDatabaseTab("collections")}
              title="Saved collections, export and database maintenance">
              <ActionIcon name="database" />
              {savedCollectionCount > 0
                ? `Database · ${savedCollectionCount} saved collection${savedCollectionCount === 1 ? "" : "s"}`
                : "Open Database"}
            </button>
          )}
          <div className={`run-chip run-${pageRunState}`}>
            <span className="state-dot" />
            {pageRunState === "running" ? "Working" :
              selectedOperation === "duplicates" && duplicateLoadingMessage ? "Checking" :
              selectedOperation === "duplicates" && catalogInventoryBlocked ? "Needs attention" :
              pageRunState === "succeeded" ? "Complete" :
              pageRunState === "failed" ? "Needs attention" : pageRunState === "cancelled" ? "Stopped" :
              pageRunState === "paused" ? "Paused" : "Ready"}
          </div>
        </header>
        {databaseTab && (
          <div className="settings-tabs database-tabs" role="tablist" aria-label="Database sections">
            {databaseTabs.map(({ tab, label }) => (
              <button
                aria-selected={databaseTab === tab}
                className={databaseTab === tab ? "active" : ""}
                key={tab}
                role="tab"
                type="button"
                onClick={() => void openDatabaseTab(tab)}
              >
                {label}
              </button>
            ))}
          </div>
        )}

        {screen === "database" ? (
          <DatabaseOverview key={databaseRevision} supported={databaseSupported} busy={isRunning}
            collections={catalogInventory} actionBar={databaseActionBar}
            onOpenCollections={() => void openDatabaseTab("collections")} />
        ) : screen === "databaseMaintenance" ? (
          <DatabaseMaintenance supported={databaseSupported} busy={isRunning} actionBar={databaseActionBar}
            onChanged={databaseChanged} />
        ) : screen === "catalogManager" ? (
          <section className="catalog-manager-panel" aria-label="Saved collection manager">
            <div className="section-heading">
              <h2>Collections in this database</h2>
              <p>
                Saved database records are separate from source entries in Settings. Removing a source entry keeps
                these records. Overlapping roots remain reserved until saved data is permanently removed.
              </p>
            </div>
            {catalogInventorySupported && catalogMaintenanceSupported === false &&
              <p className="field-note">Update the backend to manage saved collections.</p>}
            {catalogInventoryMessage && <p className="inline-message" role="alert">{catalogInventoryMessage}</p>}
            {catalogManagerMessage && <p className="inline-message" role="status">{catalogManagerMessage}</p>}
            {!catalogInventoryLoading && !catalogInventoryMessage && catalogInventory.length === 0 &&
              <p className="field-note">No configured or saved collections were found in this database.</p>}
            <div className="catalog-manager-list">
              {catalogInventory.map((collection) => {
                const isSaved = collection.lifecycleState !== "";
                const configuredLabel = collection.configuredState === "enabled" ? "Enabled in Settings"
                  : collection.configuredState === "disabled" ? "Disabled in Settings" : "Not in Settings";
                const stateLabel = collection.status === "forgotten" ? "Excluded from matching"
                  : collection.status === "ready" ? "Catalog available"
                    : collection.status === "not-scanned" ? "Not cataloged" : collection.reason || collection.status;
                const conflictText = collection.conflicts.map((conflict) =>
                  `${conflict.name} (${conflict.sourcePath})${conflict.enabled ? " · enabled" : ""}`).join("; ");
                return (
                  <article className="catalog-manager-card" key={collection.libraryId}>
                    <div className="catalog-manager-card-head">
                      <div>
                        <h3>{collection.name || "Unnamed collection"}</h3>
                        <code>{collection.sourcePath}</code>
                      </div>
                      <span className={`catalog-manager-state${collection.status === "forgotten" ? " muted" : ""}`}>
                        {stateLabel}
                      </span>
                    </div>
                    <dl className="catalog-manager-facts">
                      <div><dt>Settings</dt><dd>{configuredLabel}</dd></div>
                      {isSaved && <>
                        <div><dt>Saved data</dt><dd>{collection.albumCount} albums · {collection.trackCount} tracks</dd></div>
                        <div><dt>Last full scan</dt><dd>{collection.lastFullRunUtc || "No full scan committed"}</dd></div>
                      </>}
                    </dl>
                    {conflictText && <p className="catalog-manager-conflicts">
                      <strong>Overlaps:</strong> {conflictText}
                    </p>}
                    {isSaved && collection.status === "forgotten" &&
                      <p className="field-note">Excluded from matching, but this root still blocks overlapping collections.</p>}
                    <div className="catalog-manager-actions">
                      {isSaved && collection.configuredState === "not-configured" && (
                        <button className="quiet-button compact-button" type="button"
                          disabled={catalogActionId !== "" || catalogMaintenanceSupported === false}
                          onClick={() => void reconnectSavedCollection(collection)}>
                          Add back to Settings
                        </button>
                      )}
                      {isSaved && collection.lifecycleState === "active" && (
                        <button className="quiet-button compact-button" type="button"
                          disabled={catalogActionId !== "" || catalogMaintenanceSupported !== true}
                          onClick={() => void forgetSavedCollection(collection)}>
                          Exclude from matching
                        </button>
                      )}
                      {isSaved && (
                        <button className="quiet-button compact-button danger-text" type="button"
                          disabled={catalogActionId !== "" || catalogMaintenanceSupported !== true}
                          aria-busy={catalogActionId === collection.libraryId}
                          onClick={() => void deleteSavedCollection(collection)}>
                          {catalogActionId === collection.libraryId ? "Removing…" : "Remove saved data…"}
                        </button>
                      )}
                    </div>
                    {isSaved && collection.status !== "forgotten" && (
                      <CollectionDatabaseActions collection={collection} supported={databaseSupported}
                        busy={isRunning || catalogActionId !== ""} onChanged={databaseChanged}
                        onRelocated={updateRelocatedSource}
                        onRescan={collection.configuredState === "not-configured" ? undefined
                          : (deep) => rescanCollection(collection.libraryId, deep)} />
                    )}
                  </article>
                );
              })}
            </div>
            <p className="safety-note">
              Removing saved data first creates and verifies a database backup at the location you choose.
              It never deletes audio files, JSON exports, or metadata archives.
            </p>
          </section>
        ) : screen === "settings" ? (
          <section className="settings-page" inert={checkingUpgrade || restoringDefaults}>
            <div className="section-heading settings-page-heading">
              <div>
                <h2>Application settings</h2>
                <p>The desktop keeps its connection preferences separately. Backend settings are read and edited in place.</p>
              </div>
              <button type="button" className="quiet-button compact-button"
                onClick={() => void restorePageDefaults()}
                title={`Restore defaults for ${configurationTab}, without saving`}
                disabled={restoringDefaults || (configurationTab === "Duplicate selection"
                  ? !duplicateSelectionProfiles
                  : !["Backend connection", "Library work"].includes(configurationTab) && !configurationSnapshot)}>
                {restoringDefaults ? "Reading defaults..." : "Restore defaults"}
              </button>
            </div>
            <div className="settings-tabs" role="tablist" aria-label="Settings groups">
              {["Backend connection", "Library work", "Duplicate selection", ...Object.keys(configurationGroups)].map((tab) => (
                <button
                  aria-selected={configurationTab === tab}
                  className={configurationTab === tab ? "active" : ""}
                  key={tab}
                  onClick={() => setConfigurationTab(tab)}
                  role="tab"
                  type="button"
                >
                  {tab}
                </button>
              ))}
            </div>
            {configurationTab === "Backend connection" ? (
              <div className="configuration-panel">
                <p className="configuration-note">
                  The desktop launches the headless C++ worker as a separate process. FFmpeg remains a backend prerequisite.
                </p>
                <div className="path-field">
                  <PathField
                    label="AudioLibraryToolkit executable"
                    help="The headless AudioLibraryToolkit program (AudioLibraryToolkit.exe on Windows). Every scan, conversion, repair and duplicate check runs through it as a separate process. Use Discover to find it automatically."
                    value={settingsDraft.backendPath}
                    placeholder="Select AudioLibraryToolkit.exe or the Linux executable"
                    onChange={(value) => setSettingsDraft((current) => ({ ...current, backendPath: value }))}
                    onBrowse={() => pickFile("backend", (value) => {
                      setSettingsDraft((current) => ({ ...current, backendPath: value }));
                    })}
                    browseLabel="Choose file"
                  />
                  <button
                    className="quiet-button"
                    disabled={discoveringBackend}
                    aria-busy={discoveringBackend}
                    onClick={() => void discoverBackend()}
                    title={buttonHelp.discover}
                    type="button"
                  >
                    {discoveringBackend ? "Searching…" : "Discover executable"}
                  </button>
                </div>
                <PathField
                  label="Optional configuration file"
                  help="The backend config.json that holds the settings on the other tabs. Leave blank to use the backend's per-user config.json. Set a path to use a different file, for example a copy for testing."
                  value={settingsDraft.configPath}
                  placeholder="Blank uses the backend's per-user config.json"
                  onChange={(value) => setSettingsDraft((current) => ({ ...current, configPath: value }))}
                  onBrowse={() => pickFile("config", (value) => {
                    setSettingsDraft((current) => ({ ...current, configPath: value }));
                  })}
                  browseLabel="Choose file"
                />
                <div className="configuration-actions">
                  <button
                    className="quiet-button"
                    onClick={() => void loadBackendConfiguration()}
                    title={buttonHelp.load}
                    type="button"
                  >
                    Use existing configuration
                  </button>
                  <button
                    className="quiet-button"
                    onClick={() => void createBackendConfiguration()}
                    title={buttonHelp.create}
                    type="button"
                  >
                    Create with backend defaults
                  </button>
                  <button className="quiet-button" type="button" onClick={() => void checkBackendUpgrade()}
                    title={buttonHelp.upgrade}
                    disabled={!settingsDraft.backendPath.trim() || discoveringBackend ||
                      settingsDraft.backendPath !== settings.backendPath || settingsDraft.configPath !== settings.configPath}>
                    {checkingUpgrade ? "Checking configuration..." : "Check for configuration update"}
                  </button>
                </div>
                {configurationSnapshot && (
                  <p className="configuration-location">
                    {configurationSnapshot.exists ? "Using" : "No file exists yet at"}{" "}
                    <code>{configurationSnapshot.path}</code>
                  </p>
                )}
              </div>
            ) : configurationTab === "Library work" ? (
              <div className="configuration-panel" role="tabpanel">
                <SelectField label="Pause policy"
                  help="Choose the boundary used by the Pause button: finish the current album for fewer interruptions, or the current track to pause sooner. With parallel workers, already-running tracks finish first. Saved by the desktop for new and resumed conversion, catalog and repair runs; it never terminates an active encoder."
                  aria-label="Pause policy" value={settingsDraft.pauseScope ?? "album"}
                    onChange={(event) => setSettingsDraft((current) => ({
                      ...current, pauseScope: event.target.value === "item" ? "item" : "album",
                    }))}>
                    <option value="album">After the current album</option>
                    <option value="item">After the current track</option>
                </SelectField>
                <p className="configuration-note">
                  One Pause button uses this policy. Already running tracks finish safely; completed work is kept.
                  The policy is saved by the desktop and applies to newly started or resumed operations.
                </p>
              </div>
            ) : configurationTab === "Duplicate selection" ? (
              <div className="configuration-panel" role="tabpanel">
                <div className="section-heading">
                  <h3>Duplicate selection profiles</h3>
                  <p>
                    Profiles only suggest which candidates to copy for review from the current report. They never
                    copy, move or delete albums; every copy needs your confirmation and source albums remain unchanged.
                    Weak matches, edition differences and unique
                    companion files remain for review.
                  </p>
                </div>
                {duplicateSelectionProfiles ? (
                  <>
                    <SelectField label="Profile to edit" fieldClassName="duplicate-profile-editor"
                      help="Choose the suggestion profile whose rules you want to edit. Save to keep your changes, then use Apply profile in duplicate results to update suggestions; editing never copies albums."
                      value={editingDuplicateProfileId}
                        onChange={(event) => setEditingDuplicateProfileId(event.target.value)}>
                        {duplicateSelectionProfiles.profiles.map((profile) =>
                          <option value={profile.id} key={profile.id}>{profile.name}</option>)}
                    </SelectField>
                    {duplicateSelectionProfiles.profiles.find((profile) =>
                      profile.id === editingDuplicateProfileId) && (() => {
                      const profile = duplicateSelectionProfiles.profiles.find((item) =>
                        item.id === editingDuplicateProfileId)!;
                      return (
                        <div className="field-grid">
                          <SelectField label="Format preference"
                            help="Influences which matching edition is favored for keeping, not which audio formats are searched. Lossless favors archival quality; MP3 favors portable copies. Suggestions still require sufficient matching evidence."
                            value={profile.formatPreference}
                              onChange={(event) => updateDuplicateProfile("formatPreference",
                                event.target.value as DuplicateSelectionProfile["formatPreference"])}>
                              <option value="lossless">Prefer lossless</option>
                              <option value="mp3">Prefer MP3 (portable)</option>
                              <option value="neutral">No format preference</option>
                          </SelectField>
                          <SelectField label="Minimum match confidence"
                            help="Only matches at this confidence or higher can receive automatic selections. Exact only is more conservative and leaves more groups for manual review; it does not remove groups from the report."
                            value={profile.confidenceFloor}
                              onChange={(event) => updateDuplicateProfile("confidenceFloor",
                                event.target.value as DuplicateSelectionProfile["confidenceFloor"])}>
                              <option value="strong">Strong or exact</option>
                              <option value="exact">Exact only</option>
                          </SelectField>
                          <div className="field">
                            <FieldHeading id="profile-margin" htmlFor="profile-margin" label="Minimum score difference (1–30)"
                              help="How far apart the album scores must be before suggesting a review copy. Increase this to leave close decisions for manual review. Scores express this profile's preferences, not match confidence." />
                            <input id="profile-margin" aria-describedby="profile-margin-help" type="number" min={1} max={30} step={1} value={profile.scoreMargin}
                              onChange={(event) => updateDuplicateProfile("scoreMargin",
                                Math.max(1, Math.min(30, Number(event.target.value) || 1)))} />
                          </div>
                          <CheckField label="Prefer albums with an external cover file"
                            help="Give additional preference to an album with a separate artwork file, such as cover.jpg. This affects suggestions only; unique or unverified companion files can still require manual review."
                            checked={profile.preferExternalArtwork}
                            onChange={(value) => updateDuplicateProfile("preferExternalArtwork", value)} />
                          <div className="field field-wide">
                            <FieldHeading id="profile-protected" htmlFor="profile-protected" label="Protected library roots (one path per line)"
                              help="Albums under these folders are not automatically selected for review copies. Use this to protect a preferred collection from suggestions. You can still select them manually; no source files are deleted in either case." />
                            <textarea id="profile-protected" aria-describedby="profile-protected-help" rows={4} value={profile.protectedRoots.join("\n")}
                              onChange={(event) => updateDuplicateProfile("protectedRoots",
                                event.target.value.split(/\r?\n/).map((root) => root.trim()).filter(Boolean))} />
                          </div>
                        </div>
                      );
                    })()}
                    <div className="configuration-actions">
                      <span className="safety-note">
                        The quality-first, portable and best-tagged profiles are stored separately from backend
                        configuration. Changes apply to suggestions when you select Apply profile.
                      </span>
                    </div>
                  </>
                ) : (
                  <p className="configuration-note">Duplicate-selection profiles are still loading.</p>
                )}
              </div>
            ) : (
              <div className="configuration-panel" role="tabpanel">
                <div className="section-heading">
                  <h3>{configurationTab}</h3>
                  <p>
                    These values are validated by the backend before any file is changed. Point at or select the ?
                    beside a setting to see what it does and what changes when you edit it.
                  </p>
                </div>
                {configurationSnapshot ? (
                  <>
                    {configurationSections[configurationTab].map((section, index) => {
                      const keys = section.keys.filter((key) => key in configurationDraft);
                      if (section.keys.length > 0 && keys.length === 0) return null;
                      const headingId = `configuration-section-${index}`;
                      return (
                        <section className="configuration-section" key={section.title ?? index}
                          aria-labelledby={section.title ? headingId : undefined}>
                          {section.title && <h4 id={headingId}>{section.title}</h4>}
                          {(section.note || section.link) && (
                            <p className="configuration-section-note">
                              {section.note}
                              {section.link && (
                                <>
                                  {section.note ? " " : ""}
                                  <button type="button" className="link-button"
                                    onClick={() => setConfigurationTab(section.link!.tab)}>
                                    {section.link.label}
                                  </button>
                                </>
                              )}
                            </p>
                          )}
                          {keys.map((key) => (
                            <ConfigurationField
                              key={key}
                              name={key}
                              value={configurationDraft[key]}
                              textValue={configurationText[key] ?? ""}
                              onValueChange={(value) => setConfigurationValue(key, value)}
                              onTextChange={(value) => setConfigurationText((current) => ({ ...current, [key]: value }))}
                              onBeforeRemove={key === "MediaDirectoryList" ? confirmSourceRemoval : undefined}
                            />
                          ))}
                        </section>
                      );
                    })}
                    <div className="configuration-actions">
                      <span className="safety-note">
                        Comments and unknown keys are preserved. An edited list, such as the media directories,
                        is replaced as a whole, so comments inside that list are lost.
                      </span>
                    </div>
                  </>
                ) : (
                  <p className="configuration-note">Choose a backend and use its existing configuration, or create one from defaults.</p>
                )}
              </div>
            )}
          </section>
        ) : (
          <div className={`workspace-grid${selectedOperation === "duplicates" ? " duplicate-workspace" : ""}`}>
            <section className={`operation-form${selectedOperation === "duplicates" ? " duplicate-search" : ""}`}
              aria-labelledby={selectedOperation === "duplicates" ? "operation-form-title" : undefined}
              aria-label={selectedOperation === "duplicates" ? undefined : `${metadata?.title ?? "Operation"} settings`}>
              {selectedOperation === "duplicates" && <div className="section-heading">
                <h2 id="operation-form-title">Search the catalog</h2>
              </div>}
              {selectedOperation === "duplicates" && (
                <div className="duplicate-session">
                  <section className={`duplicate-results-status duplicate-results-status--${duplicateSearchState}`}
                    aria-label="Displayed results status" role="status">
                    <div>
                      <strong>
                        {duplicateSearchState === "current" ? "Up to date"
                          : duplicateSearchState === "outdated" ? "Out of date"
                            : duplicateSearchState === "unverified" ? "Unable to verify"
                              : duplicateSearchState === "checking" ? "Checking results"
                                : duplicateSearchState === "searching" ? "Searching"
                                  : "Not searched yet"}
                      </strong>
                      {duplicateSearchState === "current" && duplicateReport &&
                        ` · Search results for ${loadedDuplicateCollections.length} collection(s). ` +
                        `Searched ${reportDate(duplicateReport.context?.createdUtc ?? loadedDuplicateAt)}.`}
                      {(duplicateSearchState === "outdated" || duplicateSearchState === "unverified") &&
                        ` · ${duplicateReportFreshness?.reasons.join(" ")}`}
                      {duplicateSearchState === "checking" &&
                        " · Checking whether the displayed search still matches the current catalogs and selection."}
                      {duplicateSearchState === "searching" &&
                        " · Results appear here when the search finishes. Progress is shown at the top."}
                      {duplicateSearchState === "none" && (usesCatalogPicker
                        ? selectedCatalogs.length > 0
                          ? " · Ready to search the selected collections."
                          : " · Select one or more collections below, then find duplicates."
                        : " · Choose the catalog folder below, then find duplicates.")}
                    </div>
                  </section>
                  {duplicateLoadingMessage && !duplicatePreparation &&
                    <p role="status">{duplicateLoadingMessage}</p>}
                  {inventoryCurrent && catalogInventoryMessage &&
                    <p className="inline-message" role="alert">{catalogInventoryMessage}</p>}
                  {!usesCatalogPicker && !catalogInventoryLoading &&
                    <button type="button" className="quiet-button compact-button"
                      title="Re-reads the shared catalog. It does not rescan music or replace the displayed results."
                      onClick={() => void refreshCatalogInventory()}>
                      Refresh collections
                    </button>}
                </div>
              )}
              {!usesCatalogInput && <FormSection title={usesConfiguredSources ? "Libraries" : "Library"}
                description={usesConfiguredSources
                  ? "Selected libraries run one at a time. Choices here last for this session only."
                  : "The folder to inspect. It is only read; repaired copies go to the output folder."}>
              {selectedOperation === "repair" && !quickRepair && (
                <button type="button" className="quiet-button compact-button" disabled={isRunning}
                  onClick={() => setRepairManualInput((value) => !value)}>
                  {repairManualInput ? "Use configured libraries" : "Use another folder…"}
                </button>
              )}
              {(usesConfiguredSources || (!usesCatalogInput && sourceLibraries.length > 0)) && (
                <div className="configured-source-field">
                  {usesConfiguredSources ? (
                    <>
                    <div className="source-actions">
                      {(sourceSelectionMessage || sourceSettingsIssues) && <button type="button" className="quiet-button compact-button"
                        title="Check configured source folders again without changing your selection"
                        disabled={isRunning} onClick={() => setSourceCheckVersion((version) => version + 1)}>
                        <ActionIcon name="refresh" />Recheck source folders
                      </button>}
                      <button type="button" className="quiet-button compact-button"
                        title="Open Library & paths in Settings"
                        onClick={() => { setScreen("settings"); setConfigurationTab("Library & paths"); }}>
                        <ActionIcon name="settings" />Manage libraries
                      </button>
                    </div>
                    <fieldset className="run-source-list" aria-describedby="run-source-help" disabled={isRunning}>
                      <legend>Libraries to process <HelpTip id="sources-help" label="libraries to process"
                        text="Initial checks follow enabled collections in Settings. If enabled defaults overlap, only their conflicting groups start unchecked. Disabled entries never block other selections. Changes here are session-only; overlapping sources cannot be checked together. Multiple libraries run in order; a failure normally stops the remaining batch, with completed outputs kept. Cataloging may replace overlapping saved catalogs only after confirmation and backup." /></legend>
                      <p id="run-source-help" className="visually-hidden">Selected libraries run one at a time. Checkboxes apply only to this session and never change Settings.</p>
                      {sourceRows.map(({ library, key }) => {
                        const sourceError = resolvedSources.get(library.mediaPath ?? "")?.error;
                        const unavailable = !library.mediaPath?.trim() || !!sourceError || !sourceSelectionReady;
                        const checked = !unavailable && (activeSourceOverrides[key] ?? library.isActive !== false);
                        const estimate = albumEstimates[library.mediaPath ?? ""];
                        const name = library.mediaName || library.mediaPath?.split(/[\\/]/).filter(Boolean).at(-1) || "Unnamed library";
                        return (
                          <div className="configured-picker-row" key={key}>
                          <label className="run-source-option">
                            <input type="checkbox" name="operation-source" value={library.mediaPath ?? ""}
                              checked={checked}
                              disabled={unavailable}
                              onChange={(event) => {
                                const { checked } = event.target;
                                setSourceSelected(key, checked);
                              }} />
                            <span className="run-source-details">
                              <strong title={name}>{name}</strong>
                              <span title={library.mediaPath}>{library.mediaPath || "No source folder configured"}</span>
                            </span>
                            {checked && <span className="run-source-estimate"
                              title={estimate?.error || "Approximate audio-containing folder count, not a catalog scan. Multi-disc albums may count separately."}>
                              {estimate?.error ? "Estimate unavailable" : estimate?.count !== undefined
                                ? `~${estimate.count.toLocaleString()} albums` : "Estimating..."}
                            </span>}
                            {unavailable && <span className="run-source-unavailable" title={sourceError}>
                              {!sourceSelectionReady ? "Checking folder..." : sourceError ? "Folder unavailable" : "Folder required"}
                            </span>}
                          </label>
                          {checked && folderPicker(
                            typeof library.LibraryId === "string" && library.LibraryId.trim()
                              ? library.LibraryId : key,
                            library.mediaPath!, { inputPath: library.mediaPath! })}
                          </div>
                        );
                      })}
                      {sourceSelectionMessage && <p className="source-repeat-warning" role="alert">
                        <strong>Current run selection: </strong>{sourceSelectionMessage}
                      </p>}
                      {sourceSettingsIssues && <p className="source-settings-notice" role="status">
                        <strong>Settings notice: </strong>Some configured collection folders overlap or are unavailable.
                        {" "}Review Settings &gt; Library &amp; paths. Unselected entries do not block this run.
                      </p>}
                      {savedSourceConflicts.length > 0 && <p className="source-repeat-warning" role="status">
                        <strong>Saved database: </strong>Building this selection requires replacing saved catalog data for {savedSourceConflicts.map((saved) =>
                          `"${saved.name}" (${saved.trackCount} tracks)`).join(", ")}.
                        {" "}Confirmation and a database backup are required. Replacement scans only selected folders;
                        {" "}all data for the replaced collections is removed. Deselecting a library does not remove its saved data.
                      </p>}
                    </fieldset>
                    </>
                  ) : (
                  <SelectField label="Saved library"
                    help="Fill the library folder from a saved library, or choose a folder below for this repair run. Choosing one here does not edit the saved library list."
                      value={sourceLibraries.some((library) => library.mediaPath === inputPath) ? inputPath : ""}
                      onChange={(event) => setAudioInputPath(event.target.value)}>
                      <option value="">Choose a saved library, or browse below</option>
                      {sourceLibraries.map((library, index) => (
                        <option key={index} value={library.mediaPath ?? ""} disabled={library.isActive === false}>
                          {libraryLabel(library)}
                        </option>
                      ))}
                  </SelectField>
                  )}
                  {usesConfiguredSources && (
                    <>
                      {selectedSources.length === 0 && <p>Select at least one library above, or add one in Settings &gt; Library &amp; paths.</p>}
                    </>
                  )}
                </div>
              )}
              {!usesConfiguredSources && !usesCatalogInput && <PathField
                label="Library folder"
                help="Folder containing the audio to inspect or repair. The library stays read-only: repaired files go to the output folder, never back into this folder."
                value={inputPath}
                placeholder="Path to the audio library"
                onChange={setAudioInputPath}
                onBrowse={() => pickDirectory(setAudioInputPath)}
                browseLabel="Browse"
              />}
              {selectedOperation === "repair" && !usesConfiguredSources && inputPath.trim() &&
                folderPicker("repair", inputPath, { inputPath: inputPath.trim() })}
              </FormSection>}
              {selectedOperation === "repair" && quickRepair && (
                <FormSection title="Quick repair selection"
                  description="Review the failed files or albums and suggested checks. Nothing starts automatically.">
                  <p role="status">{quickRepair.recommendation.explanation}</p>
                  <fieldset className="run-source-list" disabled={isRunning}>
                    <legend>Files or albums to inspect</legend>
                    {quickRepair.availablePaths.map((path) => (
                      <label className="run-source-option" key={path}>
                        <input type="checkbox" checked={quickRepair.paths.includes(path)}
                          onChange={(event) => setQuickRepair((current) => current ? {
                            ...current, paths: event.target.checked ? [...current.paths, path]
                              : current.paths.filter((selected) => selected !== path),
                          } : null)} />
                        <span className="run-source-details"><strong>{path}</strong></span>
                      </label>
                    ))}
                  </fieldset>
                  <ul>{quickRepair.items.map((item, index) => <li key={index}>
                    <code>{item.relativePath}</code>: {item.message || item.code || "Reported failure"}
                  </li>)}</ul>
                  <p className="field-note">Only selected audio is inspected. Unchanged companion files in repaired
                    folders may be copied. Preview checks the current files; suggestions are not proof of a safe fix.
                    Repaired copies go to the output folder, never back to the library.</p>
                  <button type="button" className="quiet-button compact-button" disabled={isRunning}
                    onClick={() => {
                      if (window.confirm("Clear targeted items and inspect the selected library instead?"))
                        setQuickRepair(null);
                    }}>Clear targeted selection</button>
                </FormSection>
              )}
              {selectedOperation !== "duplicates" && (
                <FormSection title={selectedOperation === "trackDuplicates" ? "Report" : "Output"}
                  description={selectedOperation === "trackDuplicates"
                  ? "Save a new JSON report; existing files are never overwritten."
                  : selectedOperation === "exportCatalogCsv"
                    ? "Export committed database records; preview and choose data before writing."
                    : selectedOperation === "convert"
                  ? "Where converted copies go, and what happens when they already exist."
                  : selectedOperation === "catalog" ? "Base folder for optional exports and archives."
                    : "Where repaired copies and reports go."}>
                {selectedOperation === "trackDuplicates" ? (
                  <PathField
                    label="Track-duplicate report"
                    help="Save a new JSON report of matching tracks. This reads stored hashes from the selected catalog collections; it does not re-open or decode audio, and never copies, moves or deletes tracks."
                    value={trackDuplicateReportPath}
                    placeholder="Choose an output folder in Settings or select a report file"
                    onChange={(value) => setOption("trackDuplicateReportPath", value)}
                    onBrowse={() => void chooseTrackDuplicateReportPath()}
                    browseLabel="Choose file"
                  />
                ) : (
                  <PathField
                    label="Output folder"
                    help={selectedOperation === "exportCatalogCsv"
                      ? "Base folder for this export. CSV creates selected data tables and a manifest; JSON creates catalog.json. Files are staged and existing export files are never overwritten. Preview does not create this folder or write files."
                      : "Base folder for this run's generated files, including converted or repaired audio and catalog exports. Choose a location outside every library. Changing it here does not change Settings or move previous outputs."}
                    value={outputDirectory}
                    placeholder="Uses the output folder from Settings"
                    onChange={setOutputDirectory}
                    onBrowse={() => pickDirectory(setOutputDirectory)}
                    browseLabel="Browse"
                  />
                )}
                {selectedOperation === "exportCatalogCsv" && (
                  <>
                    <div className="field-grid">
                      <SelectField label="Export format"
                        help="CSV creates tables that open in spreadsheets. JSON keeps nested structures such as chapters, pictures and findings together in one catalog.json file."
                        value={String(options.catalogExportFormat)}
                        onChange={(event) => setOption("catalogExportFormat", event.target.value)}>
                        <option value="csv">CSV tables</option>
                        <option value="json">JSON catalog</option>
                      </SelectField>
                      <div className="field">
                        <FieldHeading id="export-audio-format" htmlFor="export-audio-format-input"
                          label="Audio format filter"
                          help="Optional exact format filter, for example FLAC or MP3. Leave All to include every cataloged format. This uses saved catalog data and does not probe files." />
                        <input id="export-audio-format-input" value={String(options.catalogExportAudioFormat)}
                          onChange={(event) => setOption("catalogExportAudioFormat", event.target.value)}
                          placeholder="All" />
                      </div>
                      <div className="field">
                        <FieldHeading id="export-finding-codes" htmlFor="export-finding-codes-input"
                          label="Finding codes"
                          help="Optional comma-separated exact finding codes. A track is included if it has any selected code. This filter works even when the Findings data group is not exported." />
                        <input id="export-finding-codes-input" value={String(options.catalogExportFindingCodes)}
                          onChange={(event) => setOption("catalogExportFindingCodes", event.target.value)}
                          placeholder="e.g. MISSING_TITLE, BAD_DATE" />
                      </div>
                    </div>
                    <fieldset className="check-list export-field-groups">
                      <legend>Data groups to include</legend>
                      <CheckField label="Technical properties"
                        help="Duration, bitrate, sample rate, channels and sample counts."
                        checked={String(options.catalogExportFields).split(",").includes("technical")}
                        onChange={(enabled) => setOption("catalogExportFields", updateExportField(
                          String(options.catalogExportFields), "technical", enabled))} />
                      <CheckField label="Normalized tags"
                        help="Standardized title, artist, album and other interpreted tag values."
                        checked={String(options.catalogExportFields).split(",").includes("normalizedTags")}
                        onChange={(enabled) => setOption("catalogExportFields", updateExportField(
                          String(options.catalogExportFields), "normalizedTags", enabled))} />
                      <CheckField label="Original/raw tags"
                        help="Tag keys and values as read from the source metadata, including format-specific details."
                        checked={String(options.catalogExportFields).split(",").includes("rawTags")}
                        onChange={(enabled) => setOption("catalogExportFields", updateExportField(
                          String(options.catalogExportFields), "rawTags", enabled))} />
                      <CheckField label="Structure"
                        help="Embedded picture descriptors and chapter records. Image bytes themselves are not exported."
                        checked={String(options.catalogExportFields).split(",").includes("structure")}
                        onChange={(enabled) => setOption("catalogExportFields", updateExportField(
                          String(options.catalogExportFields), "structure", enabled))} />
                      <CheckField label="Findings"
                        help="Catalog findings such as missing or inconsistent metadata."
                        checked={String(options.catalogExportFields).split(",").includes("findings")}
                        onChange={(enabled) => setOption("catalogExportFields", updateExportField(
                          String(options.catalogExportFields), "findings", enabled))} />
                      <CheckField label="Verification and analysis"
                        help="Saved integrity results, audio-analysis measurements and support status. Unavailable extraction groups are shown in the preview."
                        checked={String(options.catalogExportFields).split(",").includes("verification")}
                        onChange={(enabled) => setOption("catalogExportFields", updateExportField(
                          String(options.catalogExportFields), "verification", enabled))} />
                    </fieldset>
                  </>
                )}
                {selectedOperation === "convert" && <div className="field-grid">
                  <SelectField label="Existing output files"
                    help="Stop refuses conflicting destinations before writing. Update keeps up-to-date outputs and converts new or changed files. Replace overwrites planned outputs; use it to regenerate files with different settings. None of these modes changes source audio."
                    value={String(options.existingOutput)} onChange={(event) => setOption("existingOutput", event.target.value)}>
                      <option value="stop">Stop if any already exist</option>
                      <option value="update">Convert only new and changed files</option>
                      <option value="replace">Replace existing files</option>
                  </SelectField>
                  {(() => {
                    const sidecar = sidecarChoices(configurationSnapshot?.configuration ?? null, String(options.target), String(options.metadataSidecar ?? ""));
                    return (
                      <div className="field">
                        <FieldHeading id="convert-sidecar" htmlFor="convert-sidecar-select" label="Metadata sidecars"
                          help={"For FLAC sources, save the original FLAC metadata next to the converted output. Binary is an exact archive; JSON is readable and also contains the exact archive; Both writes the two. " +
                            "Use sidecars to preserve metadata the output format cannot carry. None writes no sidecars and can cause conversion to stop if metadata would otherwise be lost. This run only; Settings are not changed." +
                            (sidecar.configured?.policy === "required" ? " Settings require sidecars for this format, so they cannot be turned off here." : "")} />
                        <select id="convert-sidecar-select" aria-describedby="convert-sidecar-help" value={sidecar.value} disabled={!sidecar.configured}
                          onChange={(event) => setOption("metadataSidecar", event.target.value)}>
                          {sidecar.options.map((option) => <option value={option.value} key={option.value}>{option.label}</option>)}
                        </select>
                      </div>
                    );
                  })()}
                </div>}
                {selectedOperation === "convert" && <div className="check-list">
                  <CheckField label="Write an album playlist (.m3u8)" help={configurationFields.Playlists.help} checked={options.playlists === true} onChange={(value) => setOption("playlists", value)} />
                </div>}
                {selectedOperation === "repair" && <div className="check-list">
                  <CheckField label="Replace earlier repair output"
                    help="Permit replacement of files in the repair output tree. Leave off to protect a previous repair run; choose a different output folder to keep both. This never permits overwriting library files."
                    checked={options.overwrite === true} onChange={(value) => setOption("overwrite", value)} />
                </div>}
                </FormSection>
              )}
              {usesCatalogPicker && (
                <div className="configured-source-field">
                  <fieldset className="run-source-list catalog-picker" aria-describedby="catalog-picker-help"
                    disabled={catalogInventoryBlocked}>
                    <legend>{selectedOperation === "trackDuplicates" ? "Collections to compare"
                      : selectedOperation === "exportCatalogCsv" ? "Collections to export"
                        : "Cataloged collections"} <HelpTip id="collections-help" label="cataloged collections"
                      text={selectedOperation === "exportCatalogCsv"
                        ? "Choose ready collections whose committed records should be exported. This reads the catalog database only; source audio is not reopened."
                        : selectedOperation === "trackDuplicates"
                          ? "Choose ready collections to compare. Track duplicates uses stored whole-file hashes and verified decoded-audio hashes; it does not reopen or decode source audio."
                          : "These are libraries already published by Catalog library. Check a collection, then use All folders beside it to exclude subfolders from this search. Ready means the saved catalog can be searched, not that the app has just reread the source audio. If files changed since cataloging, update Catalog library first. Folder choices do not change the catalog or start a search."} /></legend>
                    <p id="catalog-picker-help">
                      {selectedOperation === "exportCatalogCsv"
                        ? "Choose one or more ready collections. The export contains committed catalog data only."
                        : selectedOperation === "trackDuplicates"
                          ? "Choose one or more ready collections. The report distinguishes byte-identical files from identical decoded audio."
                          : "Check the collections to search. Use All folders beside each checked collection to uncheck subfolders you want to skip, then Find duplicates. Selecting folders does not start a search."}
                    </p>
                    {catalogInventory.length === 0 && !catalogInventoryLoading &&
                      <p>No catalog collections are available yet. Catalog a library first.</p>}
                    {catalogInventory.length > 0 && (
                      <>
                        <div className="catalog-picker-filter" role="group" aria-label="Collection availability">
                          {catalogFilterOptions.map((filter) => (
                            <button type="button" className="catalog-filter-button" key={filter.value}
                              aria-pressed={catalogFilter === filter.value}
                              onClick={() => setCatalogFilter(filter.value)}>
                              {filter.label} <span>({filter.count.toLocaleString()})</span>
                            </button>
                          ))}
                          <HelpTip id="collection-filter-help" label="collection availability"
                            text="Ready only shows searchable catalogs. Not ready reveals collections that need attention and their reasons. All collections shows both. Filtering changes visibility immediately, keeps checked collections selected, and never starts a search." />
                        </div>
                        <p className="catalog-filter-summary" role="status">
                          Showing {visibleCatalogs.length.toLocaleString()} of {catalogInventory.length.toLocaleString()} collections.
                        </p>
                      </>
                    )}
                    {visibleCatalogs.length === 0 && catalogInventory.length > 0 &&
                      <p>{catalogFilter === "ready"
                        ? "No collections are ready yet. Choose Not ready to see what needs attention."
                        : "All collections are ready."}</p>}
                    {visibleCatalogs.map((collection, index) => {
                      const ready = collection.status === "ready";
                      const name = collection.name || collection.sourcePath || "Unnamed collection";
                      const location = collection.sourcePath || collection.catalogPath;
                      return (
                        <div className="catalog-picker-row" key={`${catalogSelectionKey(collection)}-${index}`}>
                          <div className="catalog-folder-row">
                            <label className="run-source-option">
                              <input type="checkbox" name={`${selectedOperation}-catalog`}
                                value={catalogSelectionKey(collection)}
                                checked={ready && selectedCatalogPaths.includes(catalogSelectionKey(collection))}
                                disabled={!ready}
                                onChange={(event) => setCatalogSelected(catalogSelectionKey(collection), event.target.checked)} />
                              <span className="run-source-details">
                                <strong title={name}>{name}</strong>
                                <span title={location}>{location}</span>
                              </span>
                              <span className={ready ? "run-source-estimate" : "run-source-unavailable"}
                                title={ready ? `${collection.albumCount} albums, ${collection.trackCount} tracks`
                                  : collection.reason || collection.status}>
                                {ready ? `${collection.albumCount.toLocaleString()} albums` :
                                  collection.reason || collection.status}
                              </span>
                              {selectedOperation === "duplicates" && resultCatalogPaths.has(catalogSelectionKey(collection)) &&
                                <span className="duplicate-result-collection-badge">In results</span>}
                            </label>
                            {ready && (selectedOperation === "duplicates" ||
                                selectedCatalogPaths.includes(catalogSelectionKey(collection))) &&
                              folderPicker(catalogSelectionKey(collection), collection.sourcePath,
                                { libraryId: catalogSelectionKey(collection) },
                                !selectedCatalogPaths.includes(catalogSelectionKey(collection)))}
                          </div>
                        </div>
                      );
                    })}
                    {selectedCatalogPathWarning && <p className="source-repeat-warning" role="status" aria-live="polite">
                      {selectedCatalogPathWarning}
                    </p>}
                  </fieldset>
                  <div className="catalog-reload">
                    <button type="button" className="quiet-button compact-button"
                      disabled={catalogInventoryLoading}
                      onClick={() => void refreshCatalogInventory()}>
                      Refresh collections
                    </button>
                    <p className="catalog-reload-note">
                      Re-reads the shared catalog. It does not rescan music or replace the displayed results.
                    </p>
                  </div>
                </div>
              )}
              {usesCatalogInput && !usesCatalogPicker && (
                <p className="field-note" role={catalogInventoryMessage ? "alert" : "status"}>
                  {catalogInventoryLoading
                    ? "Checking catalog collections…"
                    : catalogInventoryMessage || "Catalog inventory is unavailable. Select a compatible backend in Settings."}
                </p>
              )}
              {selectedOperation === "convert" && (
                <FormSection title="Format" description="The output codec and its quality. Source files are never changed.">
                <div className="field-grid">
                  {presets.length > 0 && (
                    <SelectField label="Preset"
                      help="Fill the output format and conversion options from a saved preset. Unspecified options return to saved settings. You can adjust them afterwards; the preset itself is not changed."
                      value={conversionPreset} onChange={(event) => chooseConversionPreset(event.target.value)}>
                        <option value="">Custom</option>
                        {presets.map((preset) => <option value={preset.name} key={preset.name}>{preset.name} ({describePreset(preset)})</option>)}
                    </SelectField>
                  )}
                  <SelectField label="Output format"
                    help="FLAC is lossless; MP3, Opus and AAC trade some audio information for smaller files. Converting a lossy source to FLAC cannot restore lost detail. The source files are kept unchanged."
                    value={String(options.target)} onChange={(event) => setOption("target", event.target.value)}>
                      <option value="flac">FLAC</option><option value="mp3">MP3</option>
                      <option value="opus">Opus</option><option value="aac">AAC (.m4a)</option>
                  </SelectField>
                  {options.target === "mp3" && (
                    <SelectField label="MP3 quality (VBR)"
                      help="LAME variable-bitrate quality: 0 is highest quality and usually largest; 9 is smallest and lowest quality. This is not a bitrate in kbit/s and does not improve the source recording."
                      value={String(options.mp3Quality)} onChange={(event) => setOption("mp3Quality", Number(event.target.value))}>
                        {Array.from({ length: 10 }, (_, quality) => <option value={quality} key={quality}>{quality}{quality === 0 ? " (highest)" : quality === 9 ? " (smallest)" : ""}</option>)}
                    </SelectField>
                  )}
                  {(options.target === "opus" || options.target === "aac") && (
                    <SelectField label="Bitrate (kbit/s)"
                      help="Target amount of audio data per second for Opus or AAC. Higher values usually preserve more detail but produce larger files. This choice applies only to this run."
                        value={String(options.target === "opus" ? options.opusBitrate : options.aacBitrate)}
                        onChange={(event) => setOption(options.target === "opus" ? "opusBitrate" : "aacBitrate", Number(event.target.value))}>
                        {Array.from(new Set([...(options.target === "opus" ? [64, 96, 128, 160, 192, 256] : [128, 160, 192, 256, 320]),
                          Number(options.target === "opus" ? options.opusBitrate : options.aacBitrate)])).sort((a, b) => a - b)
                          .map((rate) => <option value={rate} key={rate}>{rate}</option>)}
                    </SelectField>
                  )}
                  {isLossyTarget(options.target) && (
                    <SelectField label="Already-lossy sources" help={configurationFields.LossySources.help}
                      value={String(options.lossySources)} onChange={(event) => setOption("lossySources", event.target.value)}>
                        <option value="skip">Skip</option>
                        <option value="copy">Copy unchanged</option>
                        <option value="transcode">Transcode ({targetNames[options.target as ConvertTarget]} files are copied)</option>
                    </SelectField>
                  )}
                  {isLossyTarget(options.target) && (
                    <SelectField label="ReplayGain" help={configurationFields.ReplayGain.help}
                      value={String(options.replayGain)} onChange={(event) => setOption("replayGain", event.target.value)}>
                        <option value="off">Off (copy source tags)</option>
                        <option value="track">Track gain</option>
                        <option value="album">Track and album gain</option>
                    </SelectField>
                  )}
                  {options.target === "mp3" && (
                    <SelectField label="Artwork size"
                      help="Limit the dimensions of artwork embedded in output MP3 files to reduce file size and improve player compatibility. Keep original size avoids resizing. Source artwork is not changed."
                      value={String(options.maxArtworkSize)} onChange={(event) => setOption("maxArtworkSize", Number(event.target.value))}>
                        {Array.from(new Set([0, 500, 800, 1000, 1200, 1500, Number(options.maxArtworkSize)])).sort((a, b) => a - b)
                          .map((size) => <option value={size} key={size}>{size === 0 ? "Keep original size" : `Fit within ${size} px`}</option>)}
                    </SelectField>
                  )}
                </div>
                {isLossyTarget(options.target) && <div className="check-list">
                  <CheckField label="Split single-file albums using their cue sheet" help={configurationFields.SplitCueSheets.help} checked={options.splitCueSheets === true} onChange={(value) => setOption("splitCueSheets", value)} />
                  <CheckField label="Downmix multichannel audio to stereo"
                    help="Allow surround or other multichannel sources to be mixed into two-channel output. Use for stereo-only players; the output loses channel separation. Without permission, unsupported multichannel conversion stops rather than silently downmixing."
                    checked={options.downmixToStereo === true} onChange={(value) => setOption("downmixToStereo", value)} />
                </div>}
                </FormSection>
              )}
              {selectedOperation === "convert" && (
                <FormSection title="Processing" description="How much runs in parallel, and what happens when a file fails.">
                <div className="field-grid">
                  <SelectField label="Parallel jobs" help={configurationFields.ParallelJobs.help}
                    value={String(options.convertJobs)} onChange={(event) => setOption("convertJobs", Number(event.target.value))}>
                      <option value={0}>Automatic</option>
                      {[...new Set([1, 2, 4, 8, 16, Number(options.convertJobs)])].filter((jobs) => jobs > 0)
                        .sort((a, b) => a - b).map((jobs) => <option value={jobs} key={jobs}>{jobs}</option>)}
                  </SelectField>
                </div>
                <ErrorPolicyFields kind="convert" policy={errorPolicyOf(options.convertErrorPolicy)}
                  limit={options.convertMaxErrors} disabled={isRunning}
                  onPolicyChange={(value) => setOption("convertErrorPolicy", value)}
                  onLimitChange={(value) => setOption("convertMaxErrors", value)} />
                </FormSection>
              )}
              {selectedOperation === "repair" && (
                <FormSection title="Limit the scan" description="Optionally use saved catalog findings to narrow which files are inspected.">
                <div className="field-grid">
                  <SelectField label="Catalog finding filter"
                    help="Optional. Choose a ready catalog for the same library folder, then enter exact finding codes. Only matching files become repair candidates; the toolkit freshly inspects each one, and a catalog finding never authorizes a repair by itself. Leave this empty to inspect the whole library."
                    value={repairCatalogCandidates.some((collection) =>
                      collection.libraryId === String(options.catalogLibraryId ?? ""))
                      ? String(options.catalogLibraryId) : ""}
                    disabled={isRunning || catalogInventoryBlocked ||
                      (usesConfiguredSources && selectedSources.length !== 1) || !!quickRepair}
                    onChange={(event) => {
                      setOption("catalogLibraryId", event.target.value);
                      if (!event.target.value) setOption("catalogFindingCodes", "");
                    }}>
                      <option value="">Inspect the whole library</option>
                      {repairCatalogCandidates.map((collection) => (
                        <option value={collection.libraryId} key={collection.libraryId}>
                          {collection.name || collection.sourcePath}
                        </option>
                      ))}
                  </SelectField>
                  {repairCatalogFilterSelected && (
                    <div className="field">
                      <FieldHeading id="repair-catalog-codes" htmlFor="repair-catalog-codes"
                        label="Exact finding codes"
                        help="Enter one or more exact codes from the catalog findings, separated by commas, for example MISSING_TITLE. The filter narrows the candidate list; Repair still analyzes each selected file again." />
                      <input id="repair-catalog-codes" aria-describedby="repair-catalog-codes-help"
                        value={String(options.catalogFindingCodes ?? "")}
                        placeholder="e.g. MISSING_TITLE"
                        onChange={(event) => setOption("catalogFindingCodes", event.target.value)} />
                    </div>
                  )}
                </div>
                {catalogInventoryLoading && <p className="field-note" role="status">Checking ready catalogs…</p>}
                {!catalogInventoryLoading && !catalogInventoryMessage && repairCatalogCandidates.length === 0 &&
                  <p className="field-note">No ready catalog matches this library folder. Build its catalog first, or inspect the whole library.</p>}
                {catalogInventoryMessage && <p className="field-note" role="alert">{catalogInventoryMessage}</p>}
                </FormSection>
              )}
              {selectedOperation === "convert" && options.target === "flac" && configurationSnapshot && (
                <FormSection id="flac-session-title" title="FLAC encoding"
                  description="Starts from your saved FLAC settings. Changes here apply to this run only and are never saved.">
                <FlacSessionSettings
                  configuration={configurationSnapshot.configuration}
                  values={flacSession}
                  text={flacSessionJson}
                  changeCount={flacOverrideResult.changes.length}
                  errors={flacOverrideResult.errors}
                  onValueChange={(key, value) => setFlacSession((current) => ({ ...current, [key]: value }))}
                  onTextChange={(key, value) => setFlacSessionJson((current) => ({ ...current, [key]: value }))}
                  onReset={() => { setFlacSession({}); setFlacSessionJson({}); }}
                />
                </FormSection>
              )}
              {selectedOperation === "convert" && isLossyTarget(options.target) && (
                <FormSection className="tag-resolution" title="Tag fixes"
                  description={`Used only when a ${targetNames[options.target as ConvertTarget]} tag issue is detected. Unresolved issues follow the saved automatic policy, or stop conversion before writing.`}>
                  <div className="field-grid">
                    {tagIssueFields.map((field) => (
                      <SelectField key={field.key} label={field.label}
                        help={`${field.help} Changes apply to output only. Skip excludes affected files; Stop cancels conversion. Leave unresolved uses the saved automatic policy, or stops for a decision if that policy requires one.`}
                          value={tagIssueResolutions[field.key] ?? ""}
                          onChange={(event) => {
                            const value = event.target.value as TagIssueAction | "";
                            setTagIssueResolutions((current) => {
                              const next = { ...current };
                              if (value) next[field.key] = value;
                              else delete next[field.key];
                              return next;
                            });
                          }}
                        >
                          <option value="">Leave unresolved</option>
                          {field.choices.map((choice) => (
                            <option value={choice.value} key={choice.value}>{choice.label}</option>
                          ))}
                          <option value="skipFiles">Skip affected files</option>
                          <option value="stop">Stop without converting</option>
                      </SelectField>
                    ))}
                  </div>
                </FormSection>
              )}
              {selectedOperation === "catalog" && (
                <>
                <FormSection title="What to read" description="How deeply each file is inspected. Deeper scans take longer.">
                <div className="field-grid">
                  <SelectField label="Scan depth"
                    help="Standard reads tags and audio properties for cataloging and duplicate matching. Verify also decodes audio to look for corruption. Analyze adds signal measurements. Both take longer than Standard. A quick rescan may reuse previous results for unchanged files; choose a deep rescan to recheck them now, for example after suspected damage."
                    accessory={<button type="button" className="quiet-button compact-button catalog-guide-trigger"
                      aria-expanded={catalogGuideOpen} aria-controls="catalog-depth-guide"
                      title="Show or hide scan depth details and the timing reference"
                      onClick={() => setCatalogGuideOpen((open) => !open)}>
                      <ActionIcon name="guide" />{catalogGuideOpen ? "Hide guide" : "Scan guide"}
                    </button>}
                    value={String(options.tier)} onChange={(event) => setOption("tier", event.target.value)}>
                      <option value="catalog">Standard</option>
                      <option value="integrity">Verify</option>
                      <option value="analysis">Analyze</option>
                  </SelectField>
                  <SelectField label="Rescan"
                    help="Quick reuses saved data for files whose size and modification time are unchanged and whose saved data covers the requested scan depth and extraction groups; it reads only new and changed files. Deep reads every file again, which is slower. Use Deep if you suspect stale data, files changed without a size or modification-time change, or you want a fresh check after a toolkit update. Both mark files missing from the source as removed and neither modifies source files or the saved incremental setting."
                    value={options.fullRescan === true ? "deep" : "quick"}
                    onChange={(event) => setOption("fullRescan", event.target.value === "deep")}>
                      <option value="quick">Quick: reuse unchanged files</option>
                      <option value="deep">Deep: re-read every file</option>
                  </SelectField>
                </div>
                <div id="catalog-depth-guide" className="catalog-depth-guide" aria-label="Scan depth guide" hidden={!catalogGuideOpen}>
                  <p><strong>Standard:</strong> Reads file identity, audio properties, tags, artwork and chapter
                    details; by default also keeps raw tags and reports metadata issues. Use it for your catalog and
                    album duplicate matching. It does not decode the full audio and is usually the fastest.</p>
                  <p><strong>Verify:</strong> Includes Standard, then decodes audio to find decoding errors and
                    records integrity evidence such as file and audio hashes when available. Use it to check files
                    and support exact track matching. Full decoding usually takes longer than Standard.</p>
                  <p><strong>Analyze:</strong> Includes Verify, then measures signal characteristics such as peaks,
                    clipping, silence and used bit depth. Use it when investigating audio quality; the extra
                    measurements can take longer than Verify.</p>
                  <p className="field-note">These are defaults. “Choose what to extract” can change raw tags,
                    findings, integrity and signal analysis for any depth. Findings report issues; they do not
                    repair files. Records go to the database; optional exports are separate.</p>
                  <p><strong>Selected for this run:</strong> {catalogOptionalGroups
                    .filter(({ key }) => catalogGroupOverrides[key] ?? catalogGroupDefaults(String(options.tier))[key])
                    .map(({ label }) => label).join(", ") || "no optional groups"}.</p>
                  <p><strong>Rescan:</strong> Quick can reuse unchanged, sufficiently covered data; Deep reads every
                    included file again. Replacing another saved collection always rereads included files.</p>
                  <p><strong>Time estimate:</strong> {selectedRows.length === 0
                    ? "Select at least one collection."
                    : catalogTimings[catalogTimingKey(String(options.tier))] !== undefined
                      ? `The last successful matching run in this session took about ${formatProgressTime(Math.max(1000,
                        catalogTimings[catalogTimingKey(String(options.tier))]))}.`
                      : "No matching run measured in this session yet."}
                    {" "}The reference uses the same collections, included folders, depth, rescan and output choices.
                    Changes to files, cache reuse, drive speed and system load can make the next run much faster or slower.
                    Replacement runs are not used as estimates.</p>
                </div>
                <details className="advanced-extraction">
                  <summary>Choose what to extract</summary>
                  <p>Identity, technical properties, normalized tags, and structure are always extracted for duplicate matching.</p>
                  <p className="field-note">Extracted records are saved to the catalog database. Catalog JSON files are also written if selected under Save to; original FLAC metadata archives are separate.</p>
                  <fieldset className="field-grid" disabled={isRunning}>
                    {catalogOptionalGroups.map(({ key, label, detail, help }) => (
                      <CheckField key={key} label={`${label}: ${detail.charAt(0).toLowerCase()}${detail.slice(1).replace(/\.$/, "")}`}
                        help={`${help} This override applies to this run only. Reset to defaults clears the overrides without changing Settings.`}
                        checked={catalogGroupOverrides[key] ?? catalogGroupDefaults(String(options.tier))[key]}
                        onChange={(value) => setCatalogGroup(key, value)} />
                    ))}
                    <button className="quiet-button compact-button" type="button"
                      onClick={() => setCatalogGroupOverrides({})}>
                      Reset to defaults
                    </button>
                  </fieldset>
                </details>
                </FormSection>
                <FormSection title="Save to" description="The catalog database is always updated. Exports are optional and apply to this run only.">
                <fieldset className="catalog-outputs" disabled={isRunning}>
                  <legend className="visually-hidden">Save extracted data to</legend>
                  <CheckField label="Catalog database (always saved)"
                    help="Every catalog run publishes extracted album and track data to the shared SQLite catalog. Find duplicates reads this database, not the optional JSON or archive files. This required output cannot be turned off here."
                    checked disabled onChange={() => undefined} />
                  <CheckField label="Catalog JSON files"
                    help="Also export the extracted catalog records as JSON for inspection or other tools. This is in addition to the database, not a replacement, and is not required by Find duplicates. These records are different from original FLAC metadata archives."
                    checked={options.exportJson === true} onChange={(value) => setOption("exportJson", value)} />
                  <SelectField label="Original FLAC metadata archive"
                    help="Also save original metadata from FLAC sources in the output tree. Binary preserves a byte-exact archive; JSON provides a readable representation including the archive; Both saves both formats. Use for metadata preservation, not duplicate matching. This does not back up audio samples or change sources, and is independent of Catalog JSON files."
                    value={["binary", "json", "both"].includes(String(options.archiveFlacMetadata)) ? String(options.archiveFlacMetadata) : "none"}
                      onChange={(event) => setOption("archiveFlacMetadata", event.target.value)}>
                      {archiveChoices(configurationSnapshot?.configuration ?? null).map((choice) => (
                        <option value={choice.value} key={choice.value}>{choice.label}</option>
                      ))}
                  </SelectField>
                  <p className="field-note">Choices here apply to this run only. Change the default in Settings.</p>
                </fieldset>
                </FormSection>
                <FormSection title="Errors" description="What happens when a track cannot be read.">
                  <ErrorPolicyFields kind="catalog" policy={errorPolicyOf(options.catalogErrorPolicy)}
                    limit={options.catalogMaxErrors} disabled={isRunning}
                    onPolicyChange={(value) => setOption("catalogErrorPolicy", value)}
                    onLimitChange={(value) => setOption("catalogMaxErrors", value)} />
                  <CatalogFailuresPanel libraryIds={selectedSourceIds} supported={databaseSupported === true}
                    busy={isRunning} refreshKey={String(databaseRevision)} onRetry={retryUnreadableTracks}
                    onRepair={(record, failures, album) => prepareQuickRepair(record.sourcePath,
                      failures.map((failure) => ({ relativePath: failure.path, code: failure.code,
                        message: failure.message })), album)} />
                </FormSection>
                </>
              )}
              {selectedOperation === "duplicates" && (
                <>
                  <PathField label="Report file" value={reportPath}
                    help="Save this search's results to a new JSON file so the app can display the groups. The search reads existing catalog data without rescanning audio. Existing report files are never overwritten. Closing results does not delete this file."
                    placeholder="Choose where to save the report"
                    onChange={(value) => setOption("reportPath", value)}
                    onBrowse={() => void chooseDuplicateReportPath()} browseLabel="Choose file" />
                  <CheckField label="Open album folders as matches are found"
                    help="Open matching albums in your file manager as they are found. This may open many windows; usually leave it off for large searches and open individual folders from the results instead. Opening folders never copies or changes albums."
                    checked={options.openFolders === true} onChange={(value) => setOption("openFolders", value)} />
                </>
              )}
              {selectedOperation === "repair" && (
                <>
                <FormSection title="Repair rules" description="Which problems to fix. Repaired copies are written to the output folder.">
                  <div className="field-grid">
                    {[
                      { key: "repairMetadataMode", label: "Metadata", fix: true },
                      { key: "repairIntegrityMode", label: "Audio integrity", fix: true },
                      { key: "repairContainerMode", label: "Container", fix: false },
                      { key: "repairDecodeMode", label: "Full decode", fix: false },
                    ].map(({ key, label, fix }) => (
                      <SelectField key={key} label={label} value={String(options[key] ?? "")} disabled={isRunning}
                        help={fix ? "Inspect only reports findings. Safe fixes must pass the toolkit's proof and verification; sources remain unchanged."
                          : "Inspect only checks the current source without changing it."}
                        onChange={(event) => setOption(key, event.target.value)}>
                        <option value="">From Settings</option>
                        <option value="off">Off</option>
                        <option value="detect">Inspect only</option>
                        {fix && <option value="fix">Apply safe fixes to output copies</option>}
                      </SelectField>
                    ))}
                  </div>
                  <div className="field">
                    <FieldHeading id="repair-rules" htmlFor="repair-rules" label="Only run these rules"
                      help="Run only the named repair rules, comma-separated, for example flac.duplicate-comments. Use this to target a known issue instead of the default rule set. Leave blank for the normal defaults; an unknown rule is an error." />
                    <input id="repair-rules" aria-describedby="repair-rules-help" value={String(options.rules ?? "")} onChange={(event) => setOption("rules", event.target.value)} placeholder="All default rules, or e.g. flac.duplicate-comments" />
                  </div>
                  <div className="check-list">
                    <CheckField label="Remove redundant MP3 ID3v1 tags"
                      help="Allow removal of the older ID3v1 tag from repaired MP3 output when it is redundant. Use for players showing conflicting legacy tags. This is not a blanket deletion of all MP3 tags and never edits the source file."
                      checked={options.removeId3v1 === true} onChange={(value) => setOption("removeId3v1", value)} />
                  </div>
                </FormSection>
                <FormSection title="Processing" description="Preview findings first, or write repaired copies.">
                  <div className="field-grid">
                    <SelectField label="Parallel jobs"
                      help="How many repair tasks may run at once. More jobs can help on fast storage but use more CPU and disk bandwidth. Choose a lower value if the system becomes unresponsive; it does not change which repair rules run."
                      value={String(options.jobs)} onChange={(event) => setOption("jobs", Number(event.target.value))}>
                        {[1, 2, 4, 8, 16].map((jobs) => <option value={jobs} key={jobs}>{jobs}</option>)}
                    </SelectField>
                  </div>
                  <div className="check-list">
                    <CheckField label="Preview only (don't write repaired files)"
                      help="Inspect files and report what the selected repair rules would do, without writing repaired audio. Use this to review findings before generating repaired copies. Reports or logs may still be written; source files are never changed."
                      checked={options.dryRun === true} onChange={(value) => setOption("dryRun", value)} />
                  </div>
                </FormSection>
                </>
              )}
              {selectedOperation === "exportCatalogCsv" && exportPreview && (
                <section className="export-preview" aria-label="Catalog export preview" role="status">
                  <h3>Preview</h3>
                  <p>{exportPreview.matchingTrackCount.toLocaleString()} matching tracks from{" "}
                    {exportPreview.scannedTrackCount.toLocaleString()} cataloged tracks.</p>
                  <p>Optional data availability across matching tracks:</p>
                  <ul>
                    {Object.entries(exportPreview.extractionCoverage).map(([field, counts]) => (
                      <li key={field}>{field}: {counts.availableTracks.toLocaleString()} available,{" "}
                        {counts.unavailableTracks.toLocaleString()} unavailable</li>
                    ))}
                  </ul>
                  {exportPreview.sampleTracks.length > 0 && (
                    <>
                      <p>Sample records:</p>
                      <ul>
                        {exportPreview.sampleTracks.map((track, index) => (
                          <li key={`${track.record?.file?.relativePath ?? "track"}-${index}`}>
                            {track.record?.file?.relativePath ?? "Unknown track"}{" "}
                            ({track.record?.file?.format ?? "unknown format"})
                          </li>
                        ))}
                      </ul>
                    </>
                  )}
                  {exportPreview.matchingTrackCount === 0 && <p>No tracks match these filters.</p>}
                </section>
              )}
              <div className="form-actions">
                <span className="safety-note">
                  {selectedOperation === "duplicates"
                    ? reportPath.trim() ? "Find writes a report only. It never copies, moves or deletes albums."
                      : "Without a report file, groups won't appear here. Your library stays unchanged."
                    : selectedOperation === "trackDuplicates"
                      ? "Reads stored catalog hashes only; source tracks are never opened, copied, moved or deleted."
                    : selectedOperation === "exportCatalogCsv"
                      ? "Exports committed database records only; source audio is not read or changed."
                    : previewReady ? "Preview ready. The plan is checked again before writing." :
                    "Library folders are never modified."}
                </span>
                {selectedOperation === "duplicates" && duplicateReport && !isRunning && !duplicatePreparation && (
                  <div className="duplicate-results-notice">
                    <span role="status">
                      {duplicateReportAvailable ? "Results available below" : "Previous results below"}
                      {duplicateReportFreshness?.state === "outdated" ? " (out of date)"
                        : duplicateReportFreshness?.state === "unverified" ? " (not verified)" : ""}
                      {" · "}{duplicateReport.groups.length.toLocaleString()} duplicate{" "}
                      {duplicateReport.groups.length === 1 ? "group" : "groups"}.
                    </span>
                    <button className="quiet-button compact-button" type="button" aria-controls="duplicate-results"
                      onClick={() => {
                        duplicateResultsRef.current?.scrollIntoView({ block: "start" });
                        duplicateResultsRef.current?.focus({ preventScroll: true });
                      }}>
                      View results
                    </button>
                  </div>
                )}
              </div>
            </section>
            {selectedOperation === "duplicates" && (
              <section ref={duplicateResultsRef} id="duplicate-results" aria-labelledby="duplicate-output-title"
                tabIndex={-1} className={`duplicate-output${duplicateReport ? "" : " duplicate-output--empty"}`}>
                <header className="duplicate-output-head">
                  <div className="duplicate-output-title">
                    <h2 id="duplicate-output-title">Results</h2>
                    {duplicateReport && <p>
                      {[
                        `${duplicateReport.groups.length.toLocaleString()} duplicate ` +
                          `${duplicateReport.groups.length === 1 ? "group" : "groups"}`,
                        ...(() => {
                          const count = duplicateReport.context?.collections.length ?? loadedDuplicateCollections.length;
                          return count > 0 ? [`${count.toLocaleString()} ${count === 1 ? "collection" : "collections"}`] : [];
                        })(),
                        `searched ${reportDate(duplicateReport.context?.createdUtc ?? loadedDuplicateAt)}`,
                      ].join(" · ")}
                    </p>}
                  </div>
                  {duplicateReport && (
                    <div className="duplicate-output-actions">
                      <span className={`duplicate-output-chip duplicate-output-chip--${duplicateReportFreshness?.state ?? "current"}`}>
                        {!duplicateReportAvailable ? "Unavailable"
                          : duplicateReportFreshness?.state === "outdated" ? "Out of date"
                            : duplicateReportFreshness?.state === "unverified" ? "Not verified"
                              : duplicateReportFreshness?.state === "checking" ? "Checking"
                                : "Up to date"}
                      </span>
                      <button type="button" className="quiet-button compact-button" disabled={isRunning}
                        title="Unload these results from the window. The results file stays on disk."
                        onClick={closeDuplicateResults}>
                        Close results
                      </button>
                    </div>
                  )}
                </header>
                <div className="duplicate-output-body">
                  {duplicatePreparation && (
                    <div className="inline-message duplicate-preparation" role="status">
                      {duplicatePreparation}{" "}
                      <button type="button" className="quiet-button compact-button" onClick={() => {
                        pendingFind.current = null;
                        cancelDuplicatePreparation();
                        setErrorMessage("");
                      }}>Stop loading</button>
                    </div>
                  )}
                  {!duplicateReport && !duplicatePreparation && (
                    <div className="duplicate-output-empty">
                      <DuplicateIcon name={duplicateSearchState === "searching" ? "search" : "compare"} />
                      <div>
                        <strong>
                          {duplicateSearchState === "searching" ? "Searching…" : "No results yet"}
                        </strong>
                        <p>
                          {duplicateSearchState === "searching"
                            ? "Duplicate groups will appear here when the search finishes. Progress is shown at the top."
                            : "Set up the search above, then start it from the status panel. Duplicate groups " +
                              "appear here. Searching only writes a report; no albums are copied, moved or deleted."}
                        </p>
                      </div>
                    </div>
                  )}
                  {duplicateReport && (
              <div className={`duplicate-results${duplicateReportOutdated ? " duplicate-results-outdated" : ""}`}>
                <DuplicateReportSummary report={duplicateReport} reportPath={loadedDuplicateReportPath} />
                {!duplicateReportAvailable && <p role="status">
                  This displayed report is unavailable. Run the search again from the status panel above to restore folder and copy actions.
                </p>}
                <DuplicateGroups
                  key={`${duplicateReportKey}:${duplicateReportFreshness?.state ?? "unknown"}`}
                  report={duplicateReport}
                  initiallyExpanded={!duplicateReportOutdated}
                  selected={selectedDuplicatePaths}
                  copied={copiedAlbums}
                  autoSelected={autoSelectedDuplicatePaths}
                  manuallyChanged={manuallyChangedDuplicatePaths}
                  selection={duplicateAutoSelection}
                  profiles={duplicateSelectionProfiles?.profiles ?? []}
                  activeProfileId={activeDuplicateProfileId}
                  isRunning={isRunning || duplicateInputsPending || !!duplicatePreparation || !duplicateReportAvailable ||
                    !duplicateReportMatchesSelection}
                  copyUnavailableReason={hasCatalogFolderExclusions
                    ? "You can select albums for review, but whole-album copying is unavailable for a search with " +
                      "folder exclusions. Include all folders and search again to enable copying."
                    : undefined}
                  reportAvailable={duplicateReportAvailable}
                  outputDirectory={outputDirectory}
                  onSelect={setAlbumSelected}
                  onOpen={openAlbumFolders}
                  onCopy={copySelectedAlbumsForReview}
                  onProfileChange={(profileId) => void selectDuplicateProfile(profileId)}
                  onApplyAutoSelection={() => void applyDuplicateAutoSelection()}
                  onClearAutoSelection={clearDuplicateAutoSelection}
                  onResetGroup={resetDuplicateGroup}
                />
              </div>
                  )}
                </div>
              </section>
            )}
          </div>
        )}
      </main>
      {selectedOperation ? (
        <footer className="page-action-bar" aria-label="Operation actions">
          <span className="page-action-summary">
            {selectionCount !== null
              ? `${selectionCount.toLocaleString()} ${selectionCount === 1 ? selectionLabel
                : usesConfiguredSources ? "libraries" : "collections"} selected`
              : selectedOperation === "repair" ? inputPath ? "Library folder selected" : "No library folder selected"
                : "Catalog search"}
            {hasFolderExclusions && " · Folder exclusions apply"}
          </span>
          {selectedOperation === "duplicates" ? duplicateSearchAction && (
            <button className={duplicateSearchState === "current" && duplicateReportAvailable
              ? "quiet-button" : "primary-button"} type="button"
              title={duplicateSearchState === "current"
                ? "Runs the same search again and writes a new report. The displayed results already match the selection."
                : undefined}
              disabled={duplicateSearchDisabled} onClick={() => void startOperation()}>
              {duplicateSearchState === "none" && <DuplicateIcon name="search" />}
              {duplicateSearchAction}
            </button>
          ) : (
            <button className="primary-button" type="button"
              disabled={!folderScopesReady || folderScopeSaving || !!folderScopeError || isRunning ||
              refreshingUnfinishedWork || dismissingWork ||
              (usesConfiguredSources && selectedSources.length === 0) ||
              (selectedOperation === "repair" && quickRepair !== null && quickRepair.paths.length === 0) ||
              (usesCatalogInput && (duplicateInputsPending || selectedCatalogs.length === 0))}
              onClick={() => void startOperation()}>
              {(selectedOperation === "convert" || selectedOperation === "repair" ||
                selectedOperation === "exportCatalogCsv") && !previewReady
                ? selectedOperation === "exportCatalogCsv" ? "Preview export" : "Preview plan"
                : metadata?.verb ?? "Start operation"}
            </button>
          )}
        </footer>
      ) : screen === "settings" && (settingsSave || configurationMessage || settingsMessage || duplicateProfileMessage) ? (
        <footer className="page-action-bar" aria-label="Settings actions" inert={checkingUpgrade || restoringDefaults}>
          <span className="page-action-summary" role="status">
            {configurationMessage || settingsMessage || duplicateProfileMessage || configurationTab}
          </span>
          {settingsSave && <button className="primary-button" type="button" title={settingsSave.title}
            onClick={() => void settingsSave.run()}>{settingsSave.label}</button>}
        </footer>
      ) : screen === "catalogManager" ? (
        <footer className="page-action-bar" aria-label="Collection actions">
          <span className="page-action-summary" role="status">
            {catalogInventoryLoading ? "Loading saved collections…" : "Saved collections"}
          </span>
          <button className="quiet-button" type="button" disabled={catalogInventoryLoading}
            onClick={() => void refreshCatalogInventory()}>
            Refresh collections
          </button>
        </footer>
      ) : screen === "database" || screen === "databaseMaintenance" ? (
        <footer ref={setDatabaseActionBar} className="page-action-bar"
          aria-label={screen === "database" ? "Database actions" : "Maintenance actions"} />
      ) : null}
      </div>
      {logsOpen && (
        <div
          className="log-overlay"
          onMouseDown={(event) => { if (event.target === event.currentTarget) setLogsOpen(false); }}
        >
          <section ref={logSheetRef} className="log-sheet" role="dialog" aria-modal="true" aria-labelledby="log-title">
            <LogViewer
              text={runOutput}
              onClose={() => setLogsOpen(false)}
              onOpenWindow={() => void openLogWindow()}
            />
          </section>
        </div>
      )}
    </div>
  );
}

interface PathFieldProps {
  label: string;
  value: string;
  placeholder: string;
  onChange: (value: string) => void;
  onBrowse: () => void;
  browseLabel: string;
  help?: string;
  disabled?: boolean;
}

function PathField({ label, value, placeholder, onChange, onBrowse, browseLabel, help, disabled }: PathFieldProps) {
  const id = useId();
  return (
    <div className="field path-field">
      <FieldHeading id={id} htmlFor={id} label={label} help={help} />
      <div className="path-control">
        <input
          id={id}
          disabled={disabled}
          aria-describedby={help ? `${id}-help` : undefined}
          value={value}
          onChange={(event) => onChange(event.target.value)}
          placeholder={placeholder}
        />
        <button className="browse-button" disabled={disabled} onClick={onBrowse} type="button"
          title={`Choose ${label.toLowerCase()}`}><ActionIcon name="folder" />{browseLabel}</button>
      </div>
    </div>
  );
}

function FieldHeading({ id, htmlFor, label, keyName, help }: {
  id: string;
  htmlFor?: string;
  label: string;
  keyName?: string;
  help?: string;
}) {
  return (
    <div className="field-heading">
      {htmlFor ? <label htmlFor={htmlFor}>{label}</label> : <span id={`${id}-title`}>{label}</span>}
      {keyName && <small className="field-key">{keyName}</small>}
      {help && <HelpTip id={`${id}-help`} label={label} text={help} />}
    </div>
  );
}

function withCurrentOption(options: readonly ConfigurationOption[], current: string): readonly ConfigurationOption[] {
  return current === "" || options.some((option) => option.value === current)
    ? options : [{ value: current, label: `${current} (current value)` }, ...options];
}

function SelectField({ label, help, fieldClassName = "", accessory, children, ...props }: ComponentProps<"select"> & {
  label: string;
  help: string;
  fieldClassName?: string;
  accessory?: ReactNode;
}) {
  const id = useId();
  return (
    <div className={`field ${fieldClassName}`}>
      <FieldHeading id={id} htmlFor={id} label={label} help={help} />
      {accessory ? <div className="select-with-accessory">
        <select {...props} id={id} aria-describedby={`${id}-help`}>{children}</select>
        {accessory}
      </div> : <select {...props} id={id} aria-describedby={`${id}-help`}>{children}</select>}
    </div>
  );
}

function OptionList({ options, current }: { options: readonly ConfigurationOption[]; current: string }) {
  return withCurrentOption(options, current).map((option) => (
    <option key={option.value} value={option.value}>{option.label}</option>
  ));
}

function ConfigurationField({
  name, value, textValue, onValueChange, onTextChange, onBeforeRemove,
  idPrefix = "config", showKey = true,
}: {
  name: string;
  value: unknown;
  textValue: string;
  onValueChange: (value: unknown) => void;
  onTextChange: (value: string) => void;
  onBeforeRemove?: (library: ConfiguredLibrary) => Promise<boolean>;
  idPrefix?: string;
  showKey?: boolean;
}) {
  const descriptor = (configurationFields as Record<string, ConfigurationFieldDescriptor | undefined>)[name];
  const help = descriptor?.help;
  const label = fieldLabel(name);
  const keyName = showKey ? name : undefined;
  const id = `${idPrefix}-${name}`;
  const describedBy = help ? `${id}-help` : undefined;
  if (descriptor?.control === "modes") {
    return <ModeGroup id={id} name={name} descriptor={descriptor} value={value} onValueChange={onValueChange} />;
  }
  if (descriptor?.control === "libraries") {
    return (
      <div className="configuration-field">
        <FieldHeading id={id} label={label} keyName={keyName} help={help} />
        <LibraryEditor value={value} onChange={onValueChange} onBeforeRemove={onBeforeRemove} />
      </div>
    );
  }
  if (descriptor?.control === "json" || complexConfigurationKeys.has(name)) {
    return (
      <div className="field configuration-field">
        <FieldHeading id={id} htmlFor={id} label={label} keyName={keyName} help={help} />
        <textarea
          id={id}
          aria-describedby={describedBy}
          spellCheck={false}
          value={textValue}
          onChange={(event) => onTextChange(event.target.value)}
        />
      </div>
    );
  }
  if (typeof value === "boolean") {
    return (
      <div className="check-row configuration-field">
        <CheckField label={label} checked={value} describedBy={describedBy} onChange={(checked) => onValueChange(checked)} />
        {keyName && <small className="field-key">{keyName}</small>}
        {help && <HelpTip id={`${id}-help`} label={label} text={help} />}
      </div>
    );
  }
  if (descriptor?.control === "select" && descriptor.options) {
    const current = typeof value === "string" || typeof value === "number" ? String(value) : "";
    return (
      <div className="field configuration-field">
        <FieldHeading id={id} htmlFor={id} label={label} keyName={keyName} help={help} />
        <select id={id} aria-describedby={describedBy} value={current}
          onChange={(event) => onValueChange(typeof value === "number" ? Number(event.target.value) : event.target.value)}>
          <OptionList options={descriptor.options} current={current} />
        </select>
      </div>
    );
  }
  if (typeof value === "number") {
    return (
      <div className="field configuration-field">
        <FieldHeading id={id} htmlFor={id} label={label} keyName={keyName} help={help} />
        <input
          id={id}
          aria-describedby={describedBy}
          type="number"
          min={descriptor?.min}
          max={descriptor?.max}
          step={descriptor?.step}
          value={Number.isFinite(value) ? value : ""}
          onChange={(event) => onValueChange(event.target.value === "" ? "" : event.target.valueAsNumber)}
        />
      </div>
    );
  }
  return (
    <div className="field configuration-field">
      <FieldHeading id={id} htmlFor={id} label={label} keyName={keyName} help={help} />
      <input
        id={id}
        aria-describedby={describedBy}
        value={typeof value === "string" ? value : ""}
        onChange={(event) => onValueChange(event.target.value)}
      />
    </div>
  );
}

function ErrorPolicyFields({ kind, policy, limit, disabled, onPolicyChange, onLimitChange }: {
  kind: "convert" | "catalog";
  policy: ErrorPolicy;
  limit: unknown;
  disabled?: boolean;
  onPolicyChange: (policy: ErrorPolicy) => void;
  onLimitChange: (limit: number) => void;
}) {
  const limitId = useId();
  const convert = kind === "convert";
  return (
    <div className="field-grid">
      <SelectField label={convert ? "When a file fails" : "When a track cannot be read"} disabled={disabled}
        help={convert
          ? "Stop ends the run at the first failed file and keeps completed outputs. Continue records each failed file in the audit and converts the rest; the run then finishes with failed files that you can retry from Unfinished work. Pause after a limit continues the same way but pauses once that many files failed, so you can fix the cause and resume."
          : "Keep the previous catalog unchanged publishes nothing when any track cannot be read. Continue publishes every readable track, keeps the previous record of each unreadable one and lists them under Tracks that could not be read for review and retry. Pause after a limit continues the same way but pauses once that many tracks failed; resume re-reads them."}
        value={policy} onChange={(event) => onPolicyChange(errorPolicyOf(event.target.value))}>
        <option value="stop">{convert ? "Stop at the first failed file" : "Keep the previous catalog unchanged"}</option>
        <option value="continue">{convert ? "Record failed files and continue" : "Publish readable tracks and record failures"}</option>
        <option value="limit">{convert ? "Continue, but pause after a number of failures" : "Publish readable tracks, but pause after a number of failures"}</option>
      </SelectField>
      {policy === "limit" && (
        <div className="field">
          <FieldHeading id={limitId} htmlFor={limitId} label={convert ? "Failed files before pausing" : "Unreadable tracks before pausing"}
            help="The run pauses when this many items have failed in the current session. Resume retries them and continues with the rest; the count starts again." />
          <input id={limitId} aria-describedby={`${limitId}-help`} type="number" min={1} max={100000} step={1}
            disabled={disabled} value={errorLimitOf(limit)}
            onChange={(event) => onLimitChange(errorLimitOf(event.target.valueAsNumber))} />
        </div>
      )}
    </div>
  );
}

function FormSection({ id, title, description, className, children }: {
  id?: string;
  title: string;
  description?: string;
  className?: string;
  children: ReactNode;
}) {
  const headingId = id ?? `section-${title.toLowerCase().replace(/[^a-z0-9]+/g, "-")}`;
  return (
    <section className={`form-section${className ? ` ${className}` : ""}`} aria-labelledby={headingId}>
      <header className="form-section-head">
        <h3 id={headingId}>{title}</h3>
        {description && <p>{description}</p>}
      </header>
      <div className="form-section-body">{children}</div>
    </section>
  );
}

function FlacSessionSettings({ configuration, values, text, changeCount, errors, onValueChange, onTextChange, onReset }: {
  configuration: Record<string, unknown>;
  values: Record<string, unknown>;
  text: Record<string, string>;
  changeCount: number;
  errors: readonly string[];
  onValueChange: (key: string, value: unknown) => void;
  onTextChange: (key: string, value: string) => void;
  onReset: () => void;
}) {
  const editedKeys = new Set([...Object.keys(values), ...Object.keys(text)]);
  return (
    <div className="session-settings">
      <div className="session-settings-heading">
        <p className="session-settings-status" role="status">
          {changeCount === 0 ? "Using the saved FLAC settings." :
            `${changeCount} ${changeCount === 1 ? "setting differs" : "settings differ"} from the saved configuration.`}
        </p>
        <button type="button" className="quiet-button compact-button" disabled={editedKeys.size === 0} onClick={onReset}>
          Use saved values
        </button>
      </div>
      <p className="session-settings-hint">Expand a section to review or change its settings for this run.</p>
      {errors.length > 0 && <p className="session-settings-error" role="alert">{errors.join(" ")}</p>}
      {flacSessionSections.map((section) => {
        const keys = section.keys.filter((key) => flacSessionValue(configuration, values, key) !== undefined);
        if (keys.length === 0) return null;
        const edited = keys.filter((key) => editedKeys.has(key)).length;
        return (
          <details className="session-group" key={section.title}>
            <summary>
              <span>{section.title}</span>
              {edited > 0 && <small>{edited} edited</small>}
              <span className="session-disclosure-hint" aria-hidden="true">
                <span className="when-collapsed">Expand</span>
                <span className="when-expanded">Collapse</span>
              </span>
            </summary>
            <div className="session-group-fields">
              {keys.map((key) => (
                <ConfigurationField
                  key={key}
                  name={key}
                  idPrefix="session"
                  showKey={false}
                  value={flacSessionValue(configuration, values, key)}
                  textValue={flacSessionText(configuration, text, key)}
                  onValueChange={(value) => onValueChange(key, value)}
                  onTextChange={(value) => onTextChange(key, value)}
                />
              ))}
            </div>
          </details>
        );
      })}
    </div>
  );
}

function ModeGroup({ id, name, descriptor, value, onValueChange }: {
  id: string;
  name: string;
  descriptor: ConfigurationFieldDescriptor;
  value: unknown;
  onValueChange: (value: unknown) => void;
}) {
  const current: Record<string, unknown> = value !== null && typeof value === "object" && !Array.isArray(value)
    ? value as Record<string, unknown> : {};
  return (
    <div className="configuration-field mode-group" role="group" aria-labelledby={`${id}-title`}>
      <FieldHeading id={id} label={fieldLabel(name)} keyName={name} help={descriptor.help} />
      {descriptor.members?.map((member) => {
        const memberId = `${id}-${member.key}`;
        const selected = typeof current[member.key] === "string" ? current[member.key] as string : "";
        return (
          <div className="field mode-field" key={member.key}>
            <FieldHeading id={memberId} htmlFor={memberId} label={member.label} keyName={member.key} help={member.help} />
            <select
              id={memberId}
              aria-describedby={`${memberId}-help`}
              value={selected}
              onChange={(event) => onValueChange({ ...current, [member.key]: event.target.value })}
            >
              <OptionList options={member.options} current={selected} />
            </select>
          </div>
        );
      })}
    </div>
  );
}

function CheckField({ label, checked, onChange, describedBy, disabled, help }: {
  label: string;
  checked: boolean;
  onChange: (value: boolean) => void;
  describedBy?: string;
  disabled?: boolean;
  help?: string;
}) {
  const id = useId();
  const checkbox = (
    <label className="check-field">
      <input type="checkbox" checked={checked} disabled={disabled}
        aria-describedby={[describedBy, help ? id : undefined].filter(Boolean).join(" ") || undefined}
        onChange={(event) => onChange(event.target.checked)} />
      <span className="check-indicator" aria-hidden="true" />
      <span>{label}</span>
    </label>
  );
  return help ? <div className="check-row">{checkbox}<HelpTip id={id} label={label} text={help} /></div> : checkbox;
}

import { useEffect, useId, useRef, useState } from "react";
import type {
  TagIssueAction,
  TagIssueKind,
  DuplicateReport,
  WorkerEvent,
  WorkerOperation,
  WorkerOperationParameters,
  WorkerProgressSnapshot,
} from "@audio-library/worker-client";
import type { BackendConfigurationSnapshot } from "./bridge";
import { LogViewer } from "./LogViewer";
import { RunProgress } from "./RunProgress";
import { OperationFailure, type OperationFailureDetails } from "./OperationFailure";
import {
  buildConfigurationPatch,
  checkConfigurationUpgrade,
  complexConfigurationKeys,
  configurationEditorState,
} from "./configurationEditor.mjs";
import {
  configurationFields,
  configurationGroups,
  type ConfigurationFieldDescriptor,
  type ConfigurationOption,
} from "./configurationFields.mjs";
import {
  canSelectAlbum,
  duplicateFindParameters,
  duplicateMoveParameters,
  removedDuplicatesFolder,
  selectedAlbumsInGroup,
  toggleAlbumSelection,
} from "./duplicateReview.mjs";
import { subscribeToLogs } from "./logStream.mjs";

type Screen = WorkerOperation | "settings";
type RunState = "idle" | "running" | "succeeded" | "failed" | "cancelled";

interface Settings {
  backendPath: string;
  configPath: string;
  outputDirectory: string;
  libraryPath: string;
}

const operationInfo: Record<WorkerOperation, { title: string; description: string; verb: string }> = {
  convert: {
    title: "Convert audio",
    description: "Create a verified FLAC or MP3 copy in a separate output tree.",
    verb: "Start conversion",
  },
  scan: {
    title: "Build a catalog",
    description: "Read a library and write searchable JSON metadata.",
    verb: "Start scan",
  },
  duplicates: {
    title: "Find duplicates",
    description: "Compare generated catalog data and inspect matching albums.",
    verb: "Find duplicate albums",
  },
  databaseImport: {
    title: "Import to SQLite",
    description: "Load catalog JSON into a library-specific SQLite database.",
    verb: "Import catalog",
  },
  repair: {
    title: "Repair metadata",
    description: "Apply safe FLAC/MP3 metadata repairs without re-encoding audio.",
    verb: "Review and repair",
  },
};

const tagIssueFields: {
  key: TagIssueKind;
  label: string;
  choices: { value: TagIssueAction; label: string }[];
}[] = [
  {
    key: "emptyValues",
    label: "Empty tag values",
    choices: [{ value: "apply", label: "Drop empty values" }],
  },
  {
    key: "numericGenre",
    label: "Numeric genres",
    choices: [
      { value: "apply", label: "Convert ID3 genre numbers to names" },
      { value: "alternative", label: "Keep numbers as written" },
    ],
  },
  {
    key: "embeddedNul",
    label: "Values containing NUL characters",
    choices: [
      { value: "apply", label: "Split into separate values" },
      { value: "alternative", label: "Replace NUL with \"; \"" },
    ],
  },
  {
    key: "flacOnlyBlocks",
    label: "FLAC-only metadata blocks",
    choices: [{ value: "apply", label: "Leave out of MP3 (source unchanged)" }],
  },
  {
    key: "replayGain",
    label: "ReplayGain/R128 tags",
    choices: [
      { value: "apply", label: "Keep the tags" },
      { value: "alternative", label: "Remove the tags from MP3" },
    ],
  },
];

const emptySettings: Settings = { backendPath: "", configPath: "", outputDirectory: "", libraryPath: "" };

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
  const entries = configuration.MediaDirectoryList;
  if (!Array.isArray(entries)) return "";
  const firstActive = entries.find((entry) =>
    typeof entry === "object" && entry !== null && "isActive" in entry &&
    entry.isActive === true && "mediaPath" in entry && typeof entry.mediaPath === "string");
  return firstActive && typeof firstActive === "object" && "mediaPath" in firstActive
    ? String(firstActive.mediaPath) : "";
}

function isMutating(screen: WorkerOperation, parameters: WorkerOperationParameters): boolean {
  if (screen === "duplicates") return typeof parameters.reportPath === "string" && parameters.reportPath.length > 0;
  return !(screen === "repair" && parameters.dryRun);
}

function operationParameters(
  screen: WorkerOperation,
  inputPath: string,
  outputDirectory: string,
  options: Record<string, string | boolean | number>,
  tagIssueResolutions: Partial<Record<TagIssueKind, TagIssueAction>>,
): WorkerOperationParameters {
  const output = outputDirectory ? { outputDirectory } : {};
  switch (screen) {
    case "convert":
      return {
        inputPath,
        ...output,
        target: options.target as "flac" | "mp3",
        ...(options.target === "mp3" ? { mp3Quality: Number(options.mp3Quality) } : {}),
        ...(options.target === "mp3" && Object.keys(tagIssueResolutions).length > 0
          ? { tagIssueResolutions }
          : {}),
        downmixToStereo: options.downmixToStereo === true,
        overwrite: options.overwrite === true,
        noMetadataSidecar: options.noMetadataSidecar === true,
      };
    case "scan":
      return {
        inputPath,
        ...output,
        tier: options.tier as "catalog" | "integrity" | "analysis",
        fullRescan: options.fullRescan === true,
        archiveFlacMetadata: options.archiveFlacMetadata === true,
      };
    case "duplicates":
      return duplicateFindParameters({
        catalogDirectory: inputPath,
        reportPath: options.reportPath,
        openFolders: options.openFolders,
      });
    case "databaseImport":
      return { jsonDirectory: inputPath, ...output };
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
      };
  }
}

function eventText(event: WorkerEvent): string {
  switch (event.type) {
    case "started":
      return "Backend accepted the operation.";
    case "progress":
      return event.message;
    case "output":
      return event.text;
    case "completed":
      return `Operation ${event.status} (exit code ${event.exitCode}).`;
    case "error":
      return event.message;
    case "ready":
      return `Backend ready; ${event.capabilities.length} operations available.`;
  }
}

export function App() {
  const [screen, setScreen] = useState<Screen>("convert");
  const [settings, setSettings] = useState<Settings>(emptySettings);
  const [settingsDraft, setSettingsDraft] = useState<Settings>(emptySettings);
  const [settingsMessage, setSettingsMessage] = useState("");
  const [audioInputPath, setAudioInputPath] = useState("");
  const [catalogInputPath, setCatalogInputPath] = useState<string | null>(null);
  const [operationPaths, setOperationPaths] = useState({ catalogDirectory: "", reportPath: "" });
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
  const [discoveringBackend, setDiscoveringBackend] = useState(false);
  const [options, setOptions] = useState<Record<string, string | boolean | number>>({
    target: "flac",
    mp3Quality: 0,
    tier: "catalog",
    jobs: 4,
  });
  const [tagIssueResolutions, setTagIssueResolutions] =
    useState<Partial<Record<TagIssueKind, TagIssueAction>>>({});
  const [duplicateReport, setDuplicateReport] = useState<DuplicateReport | null>(null);
  const [selectedDuplicatePaths, setSelectedDuplicatePaths] = useState<string[]>([]);
  const [movedAlbums, setMovedAlbums] = useState<string[]>([]);
  const [runState, setRunState] = useState<RunState>("idle");
  const [runMessage, setRunMessage] = useState("Choose an operation to begin.");
  const [runOutput, setRunOutput] = useState("");
  const [runProgress, setRunProgress] = useState<WorkerProgressSnapshot | null>(null);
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
  const activeOperationRef = useRef<WorkerOperation | "initializeConfig" | null>(null);
  const activeReportPathRef = useRef("");
  const activeMovePathsRef = useRef<string[]>([]);
  const activeFeaturesRef = useRef<string[]>([]);
  const activeMoveOutputRef = useRef("");
  const [previewReady, setPreviewReady] = useState(false);
  const [errorMessage, setErrorMessage] = useState("");
  const [operationFailure, setOperationFailure] = useState<OperationFailureDetails | null>(null);

  const selectedOperation = screen === "settings" ? null : screen;
  const usesCatalogInput = selectedOperation === "duplicates" || selectedOperation === "databaseImport";
  const inputPath = usesCatalogInput ? catalogInputPath ?? operationPaths.catalogDirectory : audioInputPath;
  const reportPath = typeof options.reportPath === "string" ? options.reportPath : operationPaths.reportPath;
  const metadata = selectedOperation ? operationInfo[selectedOperation] : null;
  const inputLabel = usesCatalogInput
    ? "Catalog JSON directory" : "Source library";

  function setInputPath(value: string) {
    if (usesCatalogInput) setCatalogInputPath(value);
    else setAudioInputPath(value);
  }

  useEffect(() => {
    void window.audioLibrary.getSettings().then((value) => {
      setSettings(value);
      setSettingsDraft(value);
      setOutputDirectory(value.outputDirectory);
      setAudioInputPath(value.libraryPath);
      if (value.backendPath) {
        void loadBackendConfiguration(value.backendPath, value.configPath, false);
      } else {
        setScreen("settings");
        setConfigurationMessage("Choose or discover the backend, then use an existing configuration or create one from defaults.");
      }
    }).catch((error: unknown) => {
      setErrorMessage(error instanceof Error ? error.message : String(error));
    });
  }, []);

  useEffect(() => {
    return subscribeToLogs(window.audioLibrary, setRunOutput, (error: unknown) => {
      setErrorMessage(`Could not load logs: ${error instanceof Error ? error.message : String(error)}`);
    });
  }, []);

  useEffect(() => {
    let active = true;
    void window.audioLibrary.getOperationPaths(audioInputPath, outputDirectory)
      .then((paths) => {
        if (active) setOperationPaths(paths);
      })
      .catch((error: unknown) => {
        if (active) {
          setOperationPaths({ catalogDirectory: "", reportPath: "" });
          setErrorMessage(error instanceof Error ? error.message : String(error));
        }
      });
    return () => { active = false; };
  }, [audioInputPath, outputDirectory, reportRevision]);

  useEffect(() => {
    const unsubscribeEvent = window.audioLibrary.onOperationEvent(({ requestId, event }) => {
      if (requestId !== activeRequestRef.current) return;
      if (event.type === "ready") {
        activeFeaturesRef.current = event.features ?? [];
        setStructuredAvailable(event.features?.includes("progress.structured.v1") ?? false);
      }
      if (event.type === "progress" && event.progress) {
        const progress = event.progress;
        setRunProgress((current) => !current || progress.sequence > current.sequence ? progress : current);
      }
      if (event.type !== "output" && event.type !== "ready") {
        setRunMessage(eventText(event));
      }
    });
    const unsubscribeResult = window.audioLibrary.onOperationResult((result) => {
      if (result.requestId !== activeRequestRef.current) return;
      if (activeModeRef.current === "preview" && result.status === "succeeded") {
        setPreviewReady(true);
      }
      const moved = activeMovePathsRef.current;
      // A backend without the move feature ignores the move request and only copies to quarantine.
      const moveSupported = activeFeaturesRef.current.includes("duplicates.move.v1");
      if (activeOperationRef.current === "duplicates" && result.status === "succeeded") {
        if (moved.length > 0) {
          // The report stays on screen; moved albums stay marked so each group keeps at least one album.
          if (moveSupported) {
            setMovedAlbums((current) => [
              ...current,
              ...moved.filter((album) => !current.includes(album)),
            ]);
          }
          setSelectedDuplicatePaths((current) => current.filter((album) => !moved.includes(album)));
        } else if (activeReportPathRef.current) {
          void window.audioLibrary.readDuplicateReport(activeReportPathRef.current)
            .then((report) => {
              setDuplicateReport(report);
              setSelectedDuplicatePaths([]);
              setMovedAlbums([]);
            })
            .catch((error: unknown) => {
              setErrorMessage(error instanceof Error ? error.message : String(error));
            });
        }
      }
      if (activeOperationRef.current === "duplicates") {
        setReportRevision((current) => current + 1);
      }
      const duplicateNote = activeOperationRef.current !== "duplicates" ? ""
        : moved.length > 0 && result.status === "succeeded"
          ? moveSupported
            ? `Moved ${moved.length} album(s) to ${removedDuplicatesFolder(activeMoveOutputRef.current)}. ` +
              "Scan the library again to update the catalog."
            : "This toolkit version cannot move albums; it only copied them to quarantine. Update the toolkit."
          : activeReportPathRef.current ? ""
            : "Completed. No report path was set, so the matches are only in the logs.";
      if (result.status === "failed") {
        setPreviewReady(false);
        setOperationFailure({
          message: activeOperationRef.current === "duplicates" && moved.length > 0
            ? "Moving duplicates stopped. Albums moved before the failure stay in the removed-duplicates folder; " +
              "the others are unchanged in the library. Scan the library and run Find duplicates again."
            : `The backend returned exit code ${result.exitCode}. Completed outputs may remain; no rollback is implied.`,
          diagnostics: result.diagnostics ?? [],
          rawDiagnostics: result.diagnostics?.length ? "" : [result.stderr, result.stdout].filter(Boolean).join("\n"),
          canChooseOutput: activeOperationRef.current === "convert" &&
            (result.diagnostics ?? []).some((diagnostic) => diagnostic.recovery === "chooseOutput"),
        });
      }
      setRunState(result.status);
      setRunMessage(result.status === "cancelled"
        ? "Stopped. Completed outputs are retained; inspect the destination for partial work."
        : result.status === "failed" ? result.diagnostics?.[0]?.message || "Operation failed. See the failure details below."
          : activeModeRef.current === "preview"
            ? "Preview complete. Review the planned changes in the logs, then run the operation."
            : duplicateNote || "Operation completed.");
      activeRequestRef.current = "";
      activeModeRef.current = "run";
      activeOperationRef.current = null;
      activeReportPathRef.current = "";
      activeMovePathsRef.current = [];
      setActiveRequest("");
    });
    const unsubscribeError = window.audioLibrary.onOperationError((failure) => {
      if (failure.requestId !== activeRequestRef.current) return;
      if (activeOperationRef.current === "duplicates") {
        setReportRevision((current) => current + 1);
      }
      setRunState("failed");
      setPreviewReady(false);
      setRunMessage(failure.message);
      setOperationFailure({
        message: failure.message, diagnostics: [], rawDiagnostics: failure.diagnostics, canChooseOutput: false,
      });
      activeRequestRef.current = "";
      activeModeRef.current = "run";
      activeOperationRef.current = null;
      activeReportPathRef.current = "";
      activeMovePathsRef.current = [];
      setActiveRequest("");
    });
    return () => {
      unsubscribeEvent();
      unsubscribeResult();
      unsubscribeError();
    };
  }, []);

  useEffect(() => {
    setPreviewReady(false);
  }, [screen, inputPath, outputDirectory, options, tagIssueResolutions]);

  useEffect(() => {
    setDuplicateReport(null);
    setSelectedDuplicatePaths([]);
    setMovedAlbums([]);
  }, [inputPath, options.reportPath]);

  const isRunning = runState === "running" && activeRequest.length > 0;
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
    setLogsOpen(false);
    try {
      await window.audioLibrary.openLogWindow();
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error));
    }
  }

  function setOption(name: string, value: string | boolean | number) {
    setOptions((current) => ({ ...current, [name]: value }));
  }

  async function pickDirectory(setValue: (value: string) => void) {
    const value = await window.audioLibrary.pickDirectory();
    if (value) setValue(value);
  }

  async function chooseRecoveryOutput() {
    try {
      const value = await window.audioLibrary.pickDirectory();
      if (!value) return;
      setOutputDirectory(value);
      setScreen("convert");
      setPreviewReady(false);
      setOperationFailure(null);
      setRunMessage("Output folder changed. Run a fresh preview before converting; previous outputs are unchanged.");
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error));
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
      }
      const snapshot = await window.audioLibrary.readBackendConfiguration();
      showConfigurationSnapshot(snapshot);
      const configuredOutput = typeof snapshot.configuration.OutDirectory === "string"
        ? snapshot.configuration.OutDirectory : "";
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
    if (!configurationSnapshot?.exists) return;
    setCheckingUpgrade(true);
    try {
      if (Object.keys(buildConfigurationPatch(configurationSnapshot.configuration,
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
      const created = await window.audioLibrary.createDefaultBackendConfiguration();
      showConfigurationSnapshot(created);
      const output = typeof created.configuration.OutDirectory === "string"
        ? created.configuration.OutDirectory : "";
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
      const output = typeof saved.configuration.OutDirectory === "string"
        ? saved.configuration.OutDirectory : "";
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
      if (saved.backendPath) {
        await loadBackendConfiguration(saved.backendPath, saved.configPath, false);
      }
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
    if (!selectedOperation || !inputPath.trim()) {
      setErrorMessage("Choose an input directory before starting.");
      return;
    }
    const outputOverride = outputDirectory.trim() === configuredOutputDirectory.trim()
      ? "" : outputDirectory.trim();
    const parameters = operationParameters(
      selectedOperation, inputPath.trim(), outputOverride, { ...options, reportPath }, tagIssueResolutions);
    const previewable = selectedOperation === "convert" || selectedOperation === "repair";
    const mode = previewable && !previewReady ? "preview" : "run";
    if (mode === "run" && isMutating(selectedOperation, parameters)) {
      const target = outputDirectory.trim() || "the configured output directory";
      const accepted = window.confirm(selectedOperation === "duplicates"
        ? `${metadata?.title}\n\nCatalog JSON: ${inputPath.trim()}\nNew report: ${parameters.reportPath}\n\n` +
          "This compares the catalog data and writes only the new report file. " +
          "No album is copied, moved or deleted." +
          (parameters.openFolders ? "\nEvery matching album folder will also be opened during the search." : "") +
          "\n\nContinue?"
        : `${metadata?.title}\n\nInput: ${inputPath.trim()}\nOutput root: ${target}\n\n` +
          "Sources are not intentionally modified. Existing destinations may be rejected unless overwrite is enabled. Continue?");
      if (!accepted) return;
    }
    setErrorMessage("");
    setOperationFailure(null);
    setRunState("running");
    setRunProgress(null);
    setStructuredAvailable(null);
    setElapsedMs(0);
    runStartedAtRef.current = performance.now();
    setRunOperationLabel(mode === "preview" ? "Preview" : operationInfo[selectedOperation].title);
    setRunMessage(mode === "preview" ? "Preparing a backend preview…" : "Starting the backend worker…");
    const requestId = crypto.randomUUID();
    activeRequestRef.current = requestId;
    activeModeRef.current = mode;
    activeOperationRef.current = selectedOperation;
    activeReportPathRef.current = selectedOperation === "duplicates" &&
      typeof parameters.reportPath === "string" ? parameters.reportPath : "";
    activeMovePathsRef.current = [];
    setActiveRequest(requestId);
    try {
      await window.audioLibrary.startOperation({
        requestId,
        operation: selectedOperation,
        mode,
        parameters,
      });
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      activeRequestRef.current = "";
      activeModeRef.current = "run";
      activeOperationRef.current = null;
      setActiveRequest("");
      setRunState("failed");
      setRunMessage(message);
      setPreviewReady(false);
      setOperationFailure({ message, diagnostics: [], rawDiagnostics: "", canChooseOutput: false });
    }
  }

  async function chooseDuplicateReportPath() {
    try {
      const reportPath = await window.audioLibrary.saveDuplicateReportPath();
      if (reportPath) setOption("reportPath", reportPath);
    } catch (error) {
      setErrorMessage(error instanceof Error ? error.message : String(error));
    }
  }

  function setAlbumSelected(group: DuplicateReport["groups"][number], albumPath: string, checked: boolean) {
    setSelectedDuplicatePaths((current) =>
      toggleAlbumSelection(current, group, albumPath, checked, movedAlbums));
  }

  async function openAlbumFolders(albums: string[]) {
    const failures: string[] = [];
    for (const album of albums) {
      try {
        await window.audioLibrary.openAlbumFolder(album);
      } catch (error) {
        failures.push(error instanceof Error ? error.message : String(error));
      }
    }
    if (failures.length > 0) setErrorMessage(failures.join(" "));
  }

  async function moveSelectedAlbums(albumPaths = selectedDuplicatePaths, groupNumber?: number) {
    if (!albumPaths.length || !inputPath.trim()) {
      setErrorMessage("Select the duplicate albums to move first.");
      return;
    }
    if (!outputDirectory.trim()) {
      setErrorMessage("Set the output directory (OutDirectory) in Settings > Library & paths; moved albums are stored in its removed-duplicates folder.");
      return;
    }
    if (!window.confirm(
      `Move ${albumPaths.length} selected album folder(s)` +
      `${groupNumber === undefined ? "" : ` from Group ${groupNumber} only`} out of your library?\n\n` +
      `Each album is copied to ${removedDuplicatesFolder(outputDirectory)} and the copy is verified ` +
      "before the original folder is removed from the library. At least one album is always kept in " +
      "each group. Catalog JSON and databases are not updated; scan again afterwards.")) {
      return;
    }
    setErrorMessage("");
    setOperationFailure(null);
    setRunState("running");
    setRunMessage("Starting duplicate review…");
    setRunProgress(null);
    setStructuredAvailable(null);
    setElapsedMs(0);
    runStartedAtRef.current = performance.now();
    setRunOperationLabel("Move duplicates");
    const requestId = crypto.randomUUID();
    activeRequestRef.current = requestId;
    activeModeRef.current = "run";
    activeOperationRef.current = "duplicates";
    activeReportPathRef.current = "";
    activeMovePathsRef.current = [...albumPaths];
    activeMoveOutputRef.current = outputDirectory;
    activeFeaturesRef.current = [];
    setActiveRequest(requestId);
    try {
      await window.audioLibrary.startOperation({
        requestId,
        operation: "duplicates",
        parameters: duplicateMoveParameters({
          catalogDirectory: inputPath.trim(),
          outputDirectory,
          configuredOutputDirectory,
          albumPaths,
        }),
      });
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      activeRequestRef.current = "";
      activeModeRef.current = "run";
      activeOperationRef.current = null;
      activeReportPathRef.current = "";
      activeMovePathsRef.current = [];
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
      setErrorMessage(`Could not stop the worker: ${error instanceof Error ? error.message : String(error)}`);
    }
  }

  return (
    <div className="shell">
      <aside className="rail">
        <div className="brand">
          <div className="brand-mark" aria-hidden="true"><span /><span /><span /></div>
          <div><strong>AudioLibrary</strong><small>Toolkit</small></div>
        </div>
        <div className="rail-caption">Library work</div>
        <nav aria-label="Operations">
          {(Object.keys(operationInfo) as WorkerOperation[]).map((operation) => (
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

      <main className="workbench">
        <section className="run-status" aria-label="Operation status">
          <span className={`status-mark mark-${runState}`} aria-hidden="true">
            {runState === "succeeded" ? "✓" : runState === "failed" ? "!" : runState === "cancelled" ? "–" : runState === "running" ? "…" : "·"}
          </span>
          <RunProgress progress={runProgress} state={runState} message={runMessage}
            operation={runOperationLabel} elapsedMs={elapsedMs} structuredAvailable={structuredAvailable} />
          {isRunning && (
            <button className="quiet-button danger-text" onClick={() => void cancelOperation()} type="button">
              Stop worker
            </button>
          )}
          <button
            ref={viewLogsButtonRef}
            className={`quiet-button ${runState === "failed" ? "attention-button" : ""}`}
            aria-haspopup="dialog"
            onClick={() => setLogsOpen(true)}
            type="button"
          >
            View logs
          </button>
        </section>
        <header className="page-head">
          <div>
            <div className="breadcrumb">AUDIO LIBRARY / {screen === "settings" ? "SETTINGS" : "WORKSPACE"}</div>
            <h1>{metadata?.title ?? "Settings"}</h1>
            <p>{metadata?.description ?? "Choose the backend executable and local paths used by this desktop client."}</p>
          </div>
          <div className={`run-chip run-${runState}`}>
            <span className="state-dot" />
            {runState === "running" ? "Working" : runState === "succeeded" ? "Complete" :
              runState === "failed" ? "Needs attention" : runState === "cancelled" ? "Stopped" : "Ready"}
          </div>
        </header>

        {errorMessage && (
          <div className="alert" role="alert">
            <strong>Could not continue</strong>
            <span>{errorMessage}</span>
            <button type="button" onClick={() => setErrorMessage("")} aria-label="Dismiss error">×</button>
          </div>
        )}

        {operationFailure && <OperationFailure failure={operationFailure}
          onChooseOutput={() => void chooseRecoveryOutput()} onViewLogs={() => setLogsOpen(true)}
          onDismiss={() => setOperationFailure(null)} />}

        {screen === "settings" ? (
          <section className="settings-page" inert={checkingUpgrade}>
            <div className="section-heading">
              <h2>Application settings</h2>
              <p>The desktop keeps its connection preferences separately. Backend settings are read and edited in place.</p>
            </div>
            <div className="settings-tabs" role="tablist" aria-label="Settings groups">
              {["Backend connection", ...Object.keys(configurationGroups)].map((tab) => (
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
                    disabled={!configurationSnapshot?.exists || discoveringBackend ||
                      settingsDraft.backendPath !== settings.backendPath || settingsDraft.configPath !== settings.configPath}>
                    {checkingUpgrade ? "Checking configuration..." : "Check for configuration update"}
                  </button>
                  <button className="primary-button" onClick={() => void saveSettings()} title={buttonHelp.saveDesktop} type="button">
                    Save desktop settings
                  </button>
                </div>
                {configurationSnapshot && (
                  <p className="configuration-location">
                    {configurationSnapshot.exists ? "Using" : "No file exists yet at"}{" "}
                    <code>{configurationSnapshot.path}</code>
                  </p>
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
                    {configurationGroups[configurationTab].map((key) => (
                      <ConfigurationField
                        key={key}
                        name={key}
                        value={configurationDraft[key]}
                        textValue={configurationText[key] ?? ""}
                        onValueChange={(value) => setConfigurationValue(key, value)}
                        onTextChange={(value) => setConfigurationText((current) => ({ ...current, [key]: value }))}
                      />
                    ))}
                    <div className="configuration-actions">
                      <button className="primary-button" onClick={() => void saveBackendConfiguration()} title={buttonHelp.saveBackend} type="button">
                        Validate and save backend settings
                      </button>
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
            {(configurationMessage || settingsMessage) && (
              <p className="inline-message" role="status">{configurationMessage || settingsMessage}</p>
            )}
          </section>
        ) : (
          <div className="workspace-grid">
            <section className="operation-form" aria-labelledby="operation-form-title">
              <div className="section-heading">
                <h2 id="operation-form-title">Operation details</h2>
                <p>Choose the paths and settings for this run. The backend checks them again before writing.</p>
              </div>
              <PathField
                label={inputLabel}
                value={inputPath}
                placeholder={selectedOperation === "duplicates" || selectedOperation === "databaseImport"
                  ? "Path to generated catalog JSON" : "Path to the audio library"}
                onChange={setInputPath}
                onBrowse={() => pickDirectory(setInputPath)}
                browseLabel="Browse"
              />
              {selectedOperation !== "duplicates" && (
                <PathField
                  label="Output root"
                  value={outputDirectory}
                  placeholder="Defaults to the output root in backend config"
                  onChange={setOutputDirectory}
                  onBrowse={() => pickDirectory(setOutputDirectory)}
                  browseLabel="Browse"
                />
              )}
              {selectedOperation === "convert" && (
                <div className="field-grid">
                  <label className="field">
                    <span>Output format</span>
                    <select value={String(options.target)} onChange={(event) => setOption("target", event.target.value)}>
                      <option value="flac">FLAC</option><option value="mp3">MP3</option>
                    </select>
                  </label>
                  {options.target === "mp3" && (
                    <label className="field">
                      <span>LAME VBR quality</span>
                      <select value={String(options.mp3Quality)} onChange={(event) => setOption("mp3Quality", Number(event.target.value))}>
                        {Array.from({ length: 10 }, (_, quality) => <option value={quality} key={quality}>{quality}{quality === 0 ? " · highest" : ""}</option>)}
                      </select>
                    </label>
                  )}
                  {options.target === "mp3" && <CheckField label="Allow multichannel downmix to stereo" checked={options.downmixToStereo === true} onChange={(value) => setOption("downmixToStereo", value)} />}
                  <CheckField label="Replace existing output files" checked={options.overwrite === true} onChange={(value) => setOption("overwrite", value)} />
                  <CheckField label="Disable optional metadata sidecars" checked={options.noMetadataSidecar === true} onChange={(value) => setOption("noMetadataSidecar", value)} />
                </div>
              )}
              {selectedOperation === "convert" && options.target === "mp3" && (
                <section className="tag-resolution">
                  <div className="section-heading">
                    <h3>MP3 tag decisions</h3>
                    <p>These choices apply only when the matching issue is detected. Blank choices remain unresolved; the configured automatic policy may apply recommended fixes, otherwise conversion stops before writing.</p>
                  </div>
                  <div className="field-grid">
                    {tagIssueFields.map((field) => (
                      <label className="field" key={field.key}>
                        <span>{field.label}</span>
                        <select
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
                        </select>
                      </label>
                    ))}
                  </div>
                </section>
              )}
              {selectedOperation === "scan" && (
                <div className="field-grid">
                  <label className="field">
                    <span>Scan depth</span>
                    <select value={String(options.tier)} onChange={(event) => setOption("tier", event.target.value)}>
                      <option value="catalog">Catalog only</option>
                      <option value="integrity">Integrity checks</option>
                      <option value="analysis">Audio analysis</option>
                    </select>
                  </label>
                  <CheckField label="Read every file again" checked={options.fullRescan === true} onChange={(value) => setOption("fullRescan", value)} />
                  <CheckField label="Archive original FLAC metadata" checked={options.archiveFlacMetadata === true} onChange={(value) => setOption("archiveFlacMetadata", value)} />
                </div>
              )}
              {selectedOperation === "duplicates" && (
                <div className="field-grid">
                  <CheckField label="Also open every matching album folder during the search (can open many windows)" checked={options.openFolders === true} onChange={(value) => setOption("openFolders", value)} />
                  <label className="field field-wide">
                    <span>New JSON report path (required to review groups)</span>
                    <div className="path-control">
                      <input value={reportPath} onChange={(event) => setOption("reportPath", event.target.value)} placeholder="Choose a new report file; existing files are not overwritten" />
                      <button className="browse-button" onClick={() => void chooseDuplicateReportPath()} type="button">Choose file</button>
                    </div>
                  </label>
                </div>
              )}
              {selectedOperation === "duplicates" && duplicateReport && (
                <section className="tag-resolution duplicate-review">
                  <div className="section-heading">
                    <h3>Duplicate groups</h3>
                    <p>
                      {duplicateReport.statistics.pairsReported ?? 0} matching pair(s) in {duplicateReport.groups.length} group(s).
                      Open the folders to compare the editions, then select the albums to remove. Selected albums are moved
                      to the removed-duplicates folder in your output directory after a verified copy. At least one album in
                      each group is always kept.
                    </p>
                  </div>
                  {duplicateReport.groups.length === 0 ? (
                    <p className="inline-message">No duplicate groups were found.</p>
                  ) : (
                    <>
                      <div className="duplicate-groups">
                        {duplicateReport.groups.map((group, groupIndex) => {
                          const groupSelection = selectedAlbumsInGroup(group, selectedDuplicatePaths, movedAlbums);
                          return (
                          <article className="duplicate-group" key={groupIndex}>
                            <div className="duplicate-group-head">
                              <h4>Group {groupIndex + 1}</h4>
                              <div className="duplicate-group-actions">
                                <button
                                  className="quiet-button compact-button"
                                  onClick={() => void openAlbumFolders(group.albums)}
                                  type="button"
                                >
                                  Open all folders
                                </button>
                                <button
                                  className="quiet-button compact-button"
                                  aria-label={`Move ${groupSelection.length} selected from Group ${groupIndex + 1} only`}
                                  disabled={isRunning || groupSelection.length === 0 || !outputDirectory.trim()}
                                  onClick={() => void moveSelectedAlbums(groupSelection, groupIndex + 1)}
                                  type="button"
                                >
                                  Move {groupSelection.length} selected in this group
                                </button>
                              </div>
                            </div>
                            <div className="duplicate-albums">
                              {group.albums.map((album) => (
                                <div className="duplicate-album" key={album}>
                                  <label className="duplicate-album-choice">
                                    <input
                                      type="checkbox"
                                      checked={selectedDuplicatePaths.includes(album)}
                                      disabled={isRunning ||
                                        !canSelectAlbum(group, album, selectedDuplicatePaths, movedAlbums)}
                                      onChange={(event) => setAlbumSelected(group, album, event.target.checked)}
                                    />
                                    <span>{album}</span>
                                  </label>
                                  <div className="duplicate-album-actions">
                                    {movedAlbums.includes(album) && (
                                      <small className="copied-label">Moved out of library</small>
                                    )}
                                    <button
                                      className="quiet-button compact-button"
                                      aria-label={`Open folder ${album}`}
                                      onClick={() => void openAlbumFolders([album])}
                                      type="button"
                                    >
                                      Open folder
                                    </button>
                                  </div>
                                </div>
                              ))}
                            </div>
                            <div className="duplicate-pairs">
                              {group.pairs.map((pair, pairIndex) => (
                                <div className="duplicate-pair" key={`${pair.album1}-${pair.album2}-${pairIndex}`}>
                                  <strong>{pair.confidence}</strong>
                                  <span>{pair.album1} matches {pair.album2}</span>
                                  {pair.evidence.length > 0 && <small>{pair.evidence.join("; ")}</small>}
                                </div>
                              ))}
                            </div>
                          </article>
                          );
                        })}
                      </div>
                      <div className="form-actions">
                        <button
                          className="primary-button"
                          disabled={isRunning || selectedDuplicatePaths.length === 0 || !outputDirectory.trim()}
                          onClick={() => void moveSelectedAlbums()}
                          type="button"
                        >
                          Move {selectedDuplicatePaths.length} selected
                        </button>
                        <span className="safety-note">
                          {outputDirectory.trim()
                            ? `Moves the selected albums from the library to ${removedDuplicatesFolder(outputDirectory)}. Each copy is verified before the original is removed.`
                            : "Set the output directory (OutDirectory) in Settings > Library & paths to store moved albums."}
                        </span>
                      </div>
                    </>
                  )}
                </section>
              )}
              {selectedOperation === "repair" && (
                <div className="field-grid">
                  <label className="field">
                    <span>Parallel workers</span>
                    <select value={String(options.jobs)} onChange={(event) => setOption("jobs", Number(event.target.value))}>
                      {[1, 2, 4, 8, 16].map((jobs) => <option value={jobs} key={jobs}>{jobs}</option>)}
                    </select>
                  </label>
                  <CheckField label="Dry run only (write no repair output)" checked={options.dryRun === true} onChange={(value) => setOption("dryRun", value)} />
                  <CheckField label="Remove redundant MP3 ID3v1 tags" checked={options.removeId3v1 === true} onChange={(value) => setOption("removeId3v1", value)} />
                  <CheckField label="Replace existing repair output" checked={options.overwrite === true} onChange={(value) => setOption("overwrite", value)} />
                  <label className="field field-wide">
                    <span>Limit to rule IDs (comma-separated, blank means all default rules)</span>
                    <input value={String(options.rules ?? "")} onChange={(event) => setOption("rules", event.target.value)} placeholder="e.g. flac.duplicate-comments" />
                  </label>
                </div>
              )}
              {selectedOperation === "databaseImport" && (
                <div className="notice-line"><span className="notice-mark">i</span> Imports update the library database transactionally; existing legacy databases are left untouched.</div>
              )}
              <div className="form-actions">
                <button className="primary-button" disabled={isRunning} onClick={() => void startOperation()} type="button">
                  {selectedOperation && (selectedOperation === "convert" || selectedOperation === "repair") && !previewReady
                    ? "Preview operation"
                    : metadata?.verb ?? "Start operation"}
                </button>
                <span className="safety-note">
                  {previewReady ? "Preview complete. The backend checks the plan again before writing." :
                    "The backend owns validation and file-safety checks."}
                </span>
              </div>
            </section>
          </div>
        )}
      </main>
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
}

function PathField({ label, value, placeholder, onChange, onBrowse, browseLabel, help }: PathFieldProps) {
  const id = useId();
  return (
    <div className="field path-field">
      <FieldHeading id={id} htmlFor={id} label={label} help={help} />
      <div className="path-control">
        <input
          id={id}
          aria-describedby={help ? `${id}-help` : undefined}
          value={value}
          onChange={(event) => onChange(event.target.value)}
          placeholder={placeholder}
        />
        <button className="browse-button" onClick={onBrowse} type="button">{browseLabel}</button>
      </div>
    </div>
  );
}

function HelpTip({ id, label, text }: { id: string; label: string; text: string }) {
  return (
    <span className="help-tip">
      <button
        type="button"
        className="help-button"
        aria-label={`About ${label}`}
        aria-describedby={id}
        onKeyDown={(event) => { if (event.key === "Escape") event.currentTarget.blur(); }}
      >
        ?
      </button>
      <span className="help-bubble" role="tooltip" id={id}>{text}</span>
    </span>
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

function OptionList({ options, current }: { options: readonly ConfigurationOption[]; current: string }) {
  return withCurrentOption(options, current).map((option) => (
    <option key={option.value} value={option.value}>{option.label}</option>
  ));
}

function ConfigurationField({
  name, value, textValue, onValueChange, onTextChange,
}: {
  name: string;
  value: unknown;
  textValue: string;
  onValueChange: (value: unknown) => void;
  onTextChange: (value: string) => void;
}) {
  const descriptor = (configurationFields as Record<string, ConfigurationFieldDescriptor | undefined>)[name];
  const help = descriptor?.help;
  const id = `config-${name}`;
  const describedBy = help ? `${id}-help` : undefined;
  if (descriptor?.control === "modes") {
    return <ModeGroup id={id} name={name} descriptor={descriptor} value={value} onValueChange={onValueChange} />;
  }
  if (descriptor?.control === "json" || complexConfigurationKeys.has(name)) {
    return (
      <div className="field configuration-field">
        <FieldHeading id={id} htmlFor={id} label={name} help={help} />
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
        <CheckField label={name} checked={value} describedBy={describedBy} onChange={(checked) => onValueChange(checked)} />
        {help && <HelpTip id={`${id}-help`} label={name} text={help} />}
      </div>
    );
  }
  if (descriptor?.control === "select" && descriptor.options) {
    const current = typeof value === "string" ? value : "";
    return (
      <div className="field configuration-field">
        <FieldHeading id={id} htmlFor={id} label={name} help={help} />
        <select id={id} aria-describedby={describedBy} value={current} onChange={(event) => onValueChange(event.target.value)}>
          <OptionList options={descriptor.options} current={current} />
        </select>
      </div>
    );
  }
  if (typeof value === "number") {
    return (
      <div className="field configuration-field">
        <FieldHeading id={id} htmlFor={id} label={name} help={help} />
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
      <FieldHeading id={id} htmlFor={id} label={name} help={help} />
      <input
        id={id}
        aria-describedby={describedBy}
        value={typeof value === "string" ? value : ""}
        onChange={(event) => onValueChange(event.target.value)}
      />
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
      <FieldHeading id={id} label={name} help={descriptor.help} />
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

function CheckField({ label, checked, onChange, describedBy }: {
  label: string;
  checked: boolean;
  onChange: (value: boolean) => void;
  describedBy?: string;
}) {
  return (
    <label className="check-field">
      <input type="checkbox" checked={checked} aria-describedby={describedBy} onChange={(event) => onChange(event.target.checked)} />
      <span className="check-indicator" aria-hidden="true" />
      <span>{label}</span>
    </label>
  );
}

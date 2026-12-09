import { useEffect, useState } from "react";
import { configuredLibraries, type ConfiguredLibrary } from "./libraries.mjs";
import { findSourcePathConflicts } from "./sourceSelection.mjs";
import { ActionIcon } from "./ActionIcon";

export function LibraryEditor({ value, onChange, onBeforeRemove }: {
  value: unknown;
  onChange: (value: ConfiguredLibrary[]) => void;
  onBeforeRemove?: (library: ConfiguredLibrary) => Promise<boolean>;
}) {
  const libraries = configuredLibraries(value);
  const [error, setError] = useState("");
  const [checkVersion, setCheckVersion] = useState(0);
  const [resolution, setResolution] = useState<{
    context: string; entries: { path: string; resolvedPath?: string; error?: string }[]; error?: string;
  }>({ context: "", entries: [] });
  const pathsKey = JSON.stringify([...new Set(libraries.flatMap((library) =>
    library.mediaPath?.trim() ? [library.mediaPath] : []))]);
  const checkKey = JSON.stringify([pathsKey, checkVersion]);
  useEffect(() => {
    let active = true;
    const timer = window.setTimeout(() => {
      void window.audioLibrary.resolveSourcePaths(JSON.parse(pathsKey)).then((entries) => {
        if (active) setResolution({ context: checkKey, entries });
      }).catch((failure: unknown) => {
        if (active) setResolution({ context: checkKey, entries: [],
          error: failure instanceof Error ? failure.message : String(failure) });
      });
    }, 250);
    return () => { active = false; window.clearTimeout(timer); };
  }, [checkKey]);
  const resolved = new Map((resolution.context === checkKey ? resolution.entries : [])
    .map((entry) => [entry.path, entry]));
  const sourceEntries = libraries.map((library, index) => ({
    index, name: library.mediaName || `Library ${index + 1}`, path: library.mediaPath ?? "",
    enabled: library.isActive !== false, resolvedPath: resolved.get(library.mediaPath ?? "")?.resolvedPath,
  }));
  const conflicts = findSourcePathConflicts(sourceEntries);
  const update = (index: number, patch: Partial<ConfiguredLibrary>) =>
    onChange(libraries.map((library, i) => i === index ? { ...library, ...patch } : library));
  async function remove(index: number) {
    const library = libraries[index];
    if (onBeforeRemove && !await onBeforeRemove(library)) return;
    onChange(libraries.filter((_, i) => i !== index));
  }
  async function browse(index: number) {
    setError("");
    try {
      const folder = await window.audioLibrary.pickDirectory();
      if (folder !== null) update(index, { mediaPath: folder });
    } catch (failure) {
      setError(failure instanceof Error ? failure.message : String(failure));
    }
  }
  return (
    <div className="library-editor">
      <p>Settings collection checks are separate from the current run. Disabled or unselected entries do not block
        other collections. Overlapping enabled defaults start unchecked for the session; Settings are not changed automatically.</p>
      {resolution.context !== checkKey && <p role="status">Checking configured source folders...</p>}
      {resolution.context === checkKey && resolution.error && <p role="alert">
        Could not check Settings source folders: {resolution.error}
      </p>}
      <button type="button" className="quiet-button compact-button"
        title="Check configured source folders again without saving changes"
        onClick={() => setCheckVersion((version) => version + 1)}><ActionIcon name="refresh" />Recheck Settings folders</button>
      {libraries.map((library, index) => (
        <fieldset key={index} className="library-row">
          <legend className="visually-hidden">Library {index + 1}</legend>
          <label className="field library-name">
            <span>Media name</span>
            <input value={library.mediaName ?? ""} placeholder="Defaults to folder name"
              onChange={(event) => update(index, { mediaName: event.target.value || null })} />
          </label>
          <label className="field library-path">
            <span>Source folder</span>
            <div className="path-control">
              <input value={library.mediaPath ?? ""}
                onChange={(event) => update(index, { mediaPath: event.target.value })} />
              <button type="button" className="browse-button" title="Choose a source folder"
                onClick={() => void browse(index)}><ActionIcon name="folder" />Browse</button>
            </div>
          </label>
          <label className="library-switch" title="Controls whether this library starts checked in Convert audio and Catalog library. A disabled library can still be selected for one run. Save backend settings to keep this default.">
            <input type="checkbox" role="switch" aria-label={`Enable library ${index + 1}`}
              checked={library.isActive !== false}
              onChange={(event) => update(index, { isActive: event.target.checked })} />
            <span className="library-switch-track" aria-hidden="true" />
            <span>{library.isActive !== false ? "Enabled" : "Disabled"}</span>
          </label>
          <button type="button" className="library-remove-button"
            aria-label={`Remove library ${index + 1}`}
            title="Remove this source entry from Settings; its folder and saved catalog are not deleted"
            onClick={() => void remove(index)}>
            <svg viewBox="0 0 24 24" width="18" height="18" fill="none"
              stroke="currentColor" strokeWidth="1.7" strokeLinecap="round" strokeLinejoin="round"
              aria-hidden="true" focusable="false">
              <path d="M3 6h18M9 6V4h6v2M5 6l1 14h12l1-14M10 10v6m4-6v6" />
            </svg>
          </button>
          {conflicts.flatMap((conflict) => {
            const first = conflict.kind === "same-path" ? conflict.first : conflict.parent;
            const second = conflict.kind === "same-path" ? conflict.second : conflict.child;
            const other = first.index === index ? second : second.index === index ? first : null;
            return other ? [<p key={other.index} className="library-source-notice" role="status">
              <strong>Settings {library.isActive !== false && other.enabled ? "warning" : "notice"}: </strong>
              Overlaps "{other.name}" ({other.path}).
              {library.isActive !== false && other.enabled
                ? " Both are enabled. Select only one as a default, or choose one for the current run."
                : " These entries can be kept, but cannot be selected together for a run."}
            </p>] : [];
          })}
          {(!library.mediaPath?.trim() || resolved.get(library.mediaPath ?? "")?.error) &&
            <div className="library-source-notice" role="status">
              <strong>Settings {library.isActive !== false ? "warning" : "notice"}: </strong>
              {library.mediaPath?.trim() ? "Source folder unavailable." : "Source folder required."}
              {library.isActive === false
                ? " This disabled entry does not block other collections."
                : " This collection cannot be selected until its folder is available."}
              {resolved.get(library.mediaPath ?? "")?.error && <details>
                <summary>Technical details</summary>{resolved.get(library.mediaPath ?? "")?.error}
              </details>}
            </div>}
        </fieldset>
      ))}
      <button type="button" className="quiet-button"
        onClick={() => onChange([...libraries, {
          LibraryId: crypto.randomUUID(), mediaPath: "", mediaName: null, isActive: true,
        }])}>
        Add source library
      </button>
      <p>Changes are saved with backend settings. Removing an entry does not delete its folder or saved catalog records.</p>
      {error && <p role="alert">{error}</p>}
    </div>
  );
}

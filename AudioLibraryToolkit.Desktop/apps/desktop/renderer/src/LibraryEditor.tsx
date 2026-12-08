import { useState } from "react";
import { configuredLibraries, type ConfiguredLibrary } from "./libraries.mjs";

export function LibraryEditor({ value, onChange, onBeforeRemove }: {
  value: unknown;
  onChange: (value: ConfiguredLibrary[]) => void;
  onBeforeRemove?: (library: ConfiguredLibrary) => Promise<boolean>;
}) {
  const libraries = configuredLibraries(value);
  const [error, setError] = useState("");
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
              <button type="button" className="browse-button" onClick={() => void browse(index)}>Browse</button>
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

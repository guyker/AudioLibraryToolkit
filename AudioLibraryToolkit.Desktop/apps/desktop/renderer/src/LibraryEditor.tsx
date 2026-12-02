import { useState } from "react";
import { configuredLibraries, type ConfiguredLibrary } from "./libraries.mjs";

export function LibraryEditor({ value, onChange }: {
  value: unknown;
  onChange: (value: ConfiguredLibrary[]) => void;
}) {
  const libraries = configuredLibraries(value);
  const [error, setError] = useState("");
  const update = (index: number, patch: Partial<ConfiguredLibrary>) =>
    onChange(libraries.map((library, i) => i === index ? { ...library, ...patch } : library));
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
        <fieldset key={index} className="configuration-field">
          <legend>Library {index + 1}</legend>
          <label className="check-field">
            <input type="checkbox" checked={library.isActive !== false}
              onChange={(event) => update(index, { isActive: event.target.checked })} />
            <span>Active</span>
          </label>
          <label className="field">
            <span>Media name</span>
            <input value={library.mediaName ?? ""} placeholder="Defaults to folder name"
              onChange={(event) => update(index, { mediaName: event.target.value || null })} />
          </label>
          <label className="field">
            <span>Source folder</span>
            <div className="path-control">
              <input value={library.mediaPath ?? ""}
                onChange={(event) => update(index, { mediaPath: event.target.value })} />
              <button type="button" className="browse-button" onClick={() => void browse(index)}>Browse</button>
            </div>
          </label>
          <button type="button" className="quiet-button"
            onClick={() => onChange(libraries.filter((_, i) => i !== index))}>Remove entry</button>
        </fieldset>
      ))}
      <button type="button" className="quiet-button"
        onClick={() => onChange([...libraries, { mediaPath: "", mediaName: null, isActive: true }])}>
        Add source library
      </button>
      <p>Changes are saved with backend settings. Removing an entry does not delete its folder.</p>
      {error && <p role="alert">{error}</p>}
    </div>
  );
}

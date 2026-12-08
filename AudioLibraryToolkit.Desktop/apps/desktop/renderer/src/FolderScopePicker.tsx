import { useState } from "react";

type Source = { inputPath: string } | { libraryId: string };

export function FolderScopePicker({ source, excluded, onChange, disabled }: {
  source: Source;
  excluded: string[];
  onChange: (folders: string[]) => void;
  disabled: boolean;
}) {
  const [open, setOpen] = useState(false);
  const [expanded, setExpanded] = useState<string[]>([]);
  const [listings, setListings] = useState<Record<string, { children?: string[]; error?: string }>>({});

  async function load(parent: string) {
    setListings((current) => ({ ...current, [parent]: {} }));
    try {
      const children = await window.audioLibrary.listSourceFolders(source, parent);
      setListings((current) => ({ ...current, [parent]: { children } }));
    } catch (error) {
      setListings((current) => ({ ...current, [parent]: {
        error: error instanceof Error ? error.message : String(error),
      } }));
    }
  }

  function tree(parent: string) {
    const listing = listings[parent];
    if (listing?.error) return <div role="alert">{listing.error}{" "}
      <button type="button" onClick={() => void load(parent)} disabled={disabled}>Retry</button>
    </div>;
    if (!listing?.children) return <p role="status">Loading folders…</p>;
    if (!listing.children.length) return <p>No subfolders.</p>;
    return <ul className="folder-scope-list">{listing.children.map((name) => {
      const folder = parent ? `${parent}/${name}` : name;
      const below = (item: string) => item.startsWith(`${folder}/`);
      const inherited = excluded.some((item) => folder.startsWith(`${item}/`));
      const omitted = excluded.includes(folder);
      const mixed = !omitted && !inherited && excluded.some(below);
      const branchOpen = expanded.includes(folder);
      return <li key={folder}>
        <button type="button" className="quiet-button compact-button" aria-expanded={branchOpen}
          aria-label={`${branchOpen ? "Collapse" : "Expand"} ${folder}`} disabled={disabled}
          onClick={() => {
            setExpanded((current) => branchOpen ? current.filter((item) => item !== folder) : [...current, folder]);
            if (!branchOpen && !Object.hasOwn(listings, folder)) void load(folder);
          }}>{branchOpen ? "−" : "+"}</button>{" "}
        <label>
          <input type="checkbox" checked={!omitted && !inherited} disabled={disabled || inherited}
            ref={(node) => { if (node) node.indeterminate = mixed; }}
            onChange={() => onChange((omitted
              ? excluded.filter((item) => item !== folder)
              : [...excluded.filter((item) => !below(item)), folder]).sort())} />{" "}{name}
        </label>
        {branchOpen && tree(folder)}
      </li>;
    })}</ul>;
  }

  return <div className="folder-scope-picker">
    <button type="button" className="quiet-button compact-button" aria-expanded={open} disabled={disabled}
      onClick={() => {
        setOpen(!open);
        if (!open) void load("");
      }}>Choose folders{excluded.length > 0 ? ` (${excluded.length} excluded)` : ""}</button>
    {excluded.length > 0 && <button type="button" className="quiet-button compact-button"
      disabled={disabled} onClick={() => onChange([])}>Include all folders</button>}
    {open && tree("")}
  </div>;
}

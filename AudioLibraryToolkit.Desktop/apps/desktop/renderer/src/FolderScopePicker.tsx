import { useEffect, useId, useLayoutEffect, useRef, useState } from "react";
import { ActionIcon } from "./ActionIcon";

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
  const pickerRef = useRef<HTMLDivElement>(null);
  const popoverId = useId();
  const [placement, setPlacement] = useState<{ left: number; top?: number; bottom?: number; maxHeight: number }>();

  useLayoutEffect(() => {
    if (!open) return;
    const position = () => {
      const rect = pickerRef.current?.getBoundingClientRect();
      if (!rect) return;
      const margin = 16;
      const gap = 6;
      if (rect.bottom <= margin || rect.top >= window.innerHeight - margin) {
        setOpen(false);
        return;
      }
      const width = Math.min(560, window.innerWidth - margin * 2);
      const below = window.innerHeight - rect.bottom - margin - gap;
      const above = rect.top - margin - gap;
      const openAbove = below < 240 && above > below;
      setPlacement({
        left: Math.max(margin, Math.min(rect.right - width, window.innerWidth - margin - width)),
        ...(openAbove ? { bottom: window.innerHeight - rect.top + gap } : { top: rect.bottom + gap }),
        maxHeight: Math.max(0, Math.min(460, openAbove ? above : below)),
      });
    };
    position();
    window.addEventListener("resize", position);
    window.addEventListener("scroll", position, true);
    return () => {
      window.removeEventListener("resize", position);
      window.removeEventListener("scroll", position, true);
    };
  }, [open]);

  useEffect(() => {
    if (!open) return;
    const closeOutside = (event: PointerEvent) => {
      if (event.target instanceof Node && !pickerRef.current?.contains(event.target)) setOpen(false);
    };
    const closeOnEscape = (event: KeyboardEvent) => {
      if (event.key === "Escape") {
        setOpen(false);
        pickerRef.current?.querySelector<HTMLButtonElement>(".folder-scope-trigger")?.focus();
      }
    };
    document.addEventListener("pointerdown", closeOutside);
    document.addEventListener("keydown", closeOnEscape);
    return () => {
      document.removeEventListener("pointerdown", closeOutside);
      document.removeEventListener("keydown", closeOnEscape);
    };
  }, [open]);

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
        <div className="folder-scope-row">
        <button type="button" className="folder-scope-expand" aria-expanded={branchOpen}
          aria-label={`${branchOpen ? "Collapse" : "Expand"} ${folder}`} disabled={disabled}
          onClick={() => {
            setExpanded((current) => branchOpen ? current.filter((item) => item !== folder) : [...current, folder]);
            if (!branchOpen && !Object.hasOwn(listings, folder)) void load(folder);
          }}><span aria-hidden="true">{branchOpen ? "▾" : "▸"}</span></button>
        <label title={folder}>
          <input type="checkbox" checked={!omitted && !inherited} disabled={disabled || inherited}
            ref={(node) => { if (node) node.indeterminate = mixed; }}
            onChange={() => onChange((omitted
              ? excluded.filter((item) => item !== folder)
              : [...excluded.filter((item) => !below(item)), folder]).sort())} />
          <ActionIcon name="folder" /><span>{name}</span>
        </label>
        </div>
        {branchOpen && tree(folder)}
      </li>;
    })}</ul>;
  }

  return <div className="folder-scope-picker" ref={pickerRef}>
    <button type="button" className="folder-scope-trigger" aria-expanded={open} aria-controls={popoverId}
      disabled={disabled}
      title="Choose which subfolders to include in this run"
      onClick={() => {
        setOpen(!open);
        if (!open) void load("");
      }}>
      <ActionIcon name="folder" />{excluded.length > 0 ? `${excluded.length} excluded` : "All folders"}
      <span aria-hidden="true">▾</span>
    </button>
    <div className="folder-scope-popover" id={popoverId} role="region" aria-label="Included folders"
      hidden={!open} style={placement}>
      <div className="folder-scope-heading">
        <div>
          <strong>Included folders</strong>
          <p>All folders are included unless unchecked.</p>
        </div>
        <div className="folder-scope-actions">
          {excluded.length > 0 && <button type="button" className="folder-scope-reset"
            disabled={disabled} onClick={() => onChange([])}>Include all</button>}
          <button type="button" className="folder-scope-close" aria-label="Close folder selection"
            title="Close folder selection" onClick={() => {
              setOpen(false);
              pickerRef.current?.querySelector<HTMLButtonElement>(".folder-scope-trigger")?.focus();
            }}><ActionIcon name="close" /></button>
        </div>
      </div>
      <div className="folder-scope-tree">{tree("")}</div>
    </div>
  </div>;
}

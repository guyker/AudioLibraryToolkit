export function HelpTip({ id, label, text }: { id: string; label: string; text: string }) {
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

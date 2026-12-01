import { useEffect, useLayoutEffect, useRef, useState } from "react";

export function HelpTip({ id, label, text }: { id: string; label: string; text: string }) {
  const [open, setOpen] = useState(false);
  const bubble = useRef<HTMLSpanElement>(null);
  useLayoutEffect(() => {
    const tip = bubble.current;
    const anchor = tip?.parentElement;
    if (!open || !tip || !anchor) return;
    const place = () => {
      const trigger = anchor.getBoundingClientRect();
      const rightEdge = document.documentElement.clientWidth - 16;
      tip.style.left = `${Math.max(8 - trigger.left, Math.min(-6, rightEdge - trigger.left - tip.offsetWidth))}px`;
      tip.classList.toggle("above", trigger.bottom + tip.offsetHeight + 8 > window.innerHeight && trigger.top > tip.offsetHeight + 8);
    };
    place();
    window.addEventListener("resize", place);
    window.addEventListener("scroll", place, true);
    return () => {
      window.removeEventListener("resize", place);
      window.removeEventListener("scroll", place, true);
    };
  }, [open]);
  useEffect(() => {
    if (!open) return;
    const dismiss = (event: KeyboardEvent) => { if (event.key === "Escape") setOpen(false); };
    window.addEventListener("keydown", dismiss);
    return () => window.removeEventListener("keydown", dismiss);
  }, [open]);
  return (
    <span className="help-tip" onPointerEnter={() => setOpen(true)}
      onPointerLeave={(event) => { if (!event.currentTarget.contains(document.activeElement)) setOpen(false); }}
      onFocus={() => setOpen(true)} onBlur={(event) => { if (!event.currentTarget.matches(":hover")) setOpen(false); }}>
      <button
        type="button"
        className="help-button"
        aria-label={`About ${label}`}
        aria-describedby={id}
        onClick={() => setOpen(true)}
      >
        ?
      </button>
      <span ref={bubble} className="help-bubble" role="tooltip" id={id} hidden={!open}>{text}</span>
    </span>
  );
}

const paths = {
  search: "M15.5 9.5a6 6 0 1 1-12 0 6 6 0 0 1 12 0ZM14 14l6 6",
  folder: "M3 8V5h6l2 2h10v3M3 10h19l-3 9H4L2 10Z",
  compare: "M3 5h18v14H3zM12 5v14M6 9h3m-3 4h3m6-4h3m-3 4h3",
  evidence: "M3 6l1.5 1.5L7 4.5M10 6h11M3 12l1.5 1.5L7 10.5M10 12h11M4 18h2m4 0h11",
  move: "M3 10V5h6l2 2h9v3M3 13v6h10m0-5h8m-3-3 3 3-3 3",
};

export function DuplicateIcon({ name }: { name: keyof typeof paths }) {
  return <svg className="duplicate-icon" viewBox="0 0 24 24" width="17" height="17" fill="none"
    stroke="currentColor" strokeWidth="1.7" strokeLinecap="round" strokeLinejoin="round"
    aria-hidden="true" focusable="false"><path d={paths[name]} /></svg>;
}

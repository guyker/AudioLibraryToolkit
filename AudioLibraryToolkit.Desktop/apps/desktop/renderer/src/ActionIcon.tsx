const paths = {
  folder: "M3 6h6l2 2h10v11H3z",
  refresh: "M20 7v5h-5M4 17v-5h5M5 10a7 7 0 0 1 12-3l3 5M19 14a7 7 0 0 1-12 3l-3-5",
  settings: "M12 8a4 4 0 1 0 0 8 4 4 0 0 0 0-8ZM12 2v3m0 14v3M2 12h3m14 0h3M5 5l2 2m10 10 2 2M19 5l-2 2M7 17l-2 2",
  guide: "M5 4h11a3 3 0 0 1 3 3v13H7a2 2 0 0 1-2-2V4Zm0 14a2 2 0 0 1 2-2h12M9 8h6m-6 3h6",
  database: "M4 5c0-2 16-2 16 0s-16 2-16 0Zm0 0v7c0 2 16 2 16 0V5M4 12v7c0 2 16 2 16 0v-7",
  copy: "M8 8V4h12v12h-4M4 8h12v12H4z",
  logs: "M5 3h14v18H5zM8 8h8M8 12h8M8 16h6",
  close: "M6 6l12 12M18 6 6 18",
  error: "M12 8v5m0 3h.01M22 12a10 10 0 1 1-20 0 10 10 0 0 1 20 0Z",
  warning: "M12 8v5m0 3h.01M10.3 3.9 2.2 18a2 2 0 0 0 1.7 3h16.2a2 2 0 0 0 1.7-3L13.7 3.9a2 2 0 0 0-3.4 0Z",
} as const;

export function ActionIcon({ name }: { name: keyof typeof paths }) {
  return <svg className="action-icon" viewBox="0 0 24 24" fill="none" stroke="currentColor"
    strokeWidth="1.7" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true" focusable="false">
    <path d={paths[name]} />
  </svg>;
}

export type SourcePathSelection = {
  name: string;
  path: string;
  resolvedPath?: string;
};

export type SourcePathConflict<T> =
  | { kind: "same-path"; first: T; second: T }
  | { kind: "nested"; parent: T; child: T };

export function findSourcePathConflicts<T extends { path: string; resolvedPath?: string }>(
  entries: T[],
): SourcePathConflict<T>[];

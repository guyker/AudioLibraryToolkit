export type SourcePathSelection = {
  name: string;
  path: string;
};

export type SourcePathConflict =
  | { kind: "same-path"; first: SourcePathSelection; second: SourcePathSelection }
  | { kind: "nested"; parent: SourcePathSelection; child: SourcePathSelection };

export function findSourcePathConflicts(entries: SourcePathSelection[]): SourcePathConflict[];

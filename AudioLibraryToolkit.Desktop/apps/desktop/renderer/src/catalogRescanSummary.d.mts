export interface CatalogRescanSummary {
  libraryId: string;
  mode: "quick" | "deep";
  reusedTracks: number;
  readTracks: number;
  removedFiles: number;
}

export function describeCatalogRescanSummaries(
  summaries: readonly CatalogRescanSummary[] | undefined,
  nameForLibrary?: (libraryId: string) => string | undefined,
): string;

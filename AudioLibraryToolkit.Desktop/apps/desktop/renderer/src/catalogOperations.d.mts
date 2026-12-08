export function trackDuplicateParameters(input: {
  libraryIds: string[];
  reportPath: string;
}): { libraryIds: string[]; reportPath: string };

export function catalogCsvParameters(input: {
  libraryIds: string[];
  outputDirectory?: string;
  format?: "csv" | "json";
  fields?: ("technical" | "normalizedTags" | "rawTags" | "structure" | "findings" | "verification")[];
  audioFormat?: string;
  findingCodes?: string;
}): {
  libraryIds: string[];
  format: "csv" | "json";
  fields: ("technical" | "normalizedTags" | "rawTags" | "structure" | "findings" | "verification")[];
  audioFormat: string;
  findingCodes: string[];
  outputDirectory?: string;
};

export function catalogFindingParameters(input: {
  libraryId?: string;
  findingCodes?: string;
}): { catalogLibraryId?: string; catalogFindingCodes?: string[] };

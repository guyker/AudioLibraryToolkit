import type { WorkerOperationRequest } from "@audio-library/worker-client";

export const requests: WorkerOperationRequest[] = [
  { operation: "trackDuplicates", parameters: { libraryIds: ["library"], reportPath: "matches.json" } },
  { operation: "exportCatalogCsv", parameters: { libraryIds: ["library"] } },
  { operation: "catalog", parameters: { inputPath: "library", allowMassRemoval: true } },
  { operation: "convert", parameters: { inputPath: "music", update: true, unverifiedOutputPolicy: "keep" } },
  {
    operation: "repair",
    parameters: {
      inputPath: "music",
      repairCategories: { metadata: "fix", integrity: "detect", container: "detect", decode: "off" },
      catalogLibraryId: "library",
      catalogFindingCodes: ["MISSING_TITLE"],
    },
  },
];

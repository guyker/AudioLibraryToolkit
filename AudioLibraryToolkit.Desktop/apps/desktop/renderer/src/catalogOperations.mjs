function requireLibraryIds(libraryIds) {
  if (!Array.isArray(libraryIds) || libraryIds.length === 0 ||
      libraryIds.some((libraryId) => typeof libraryId !== "string" || !libraryId.trim())) {
    throw new TypeError("Select at least one ready catalog collection.");
  }
  if (new Set(libraryIds).size !== libraryIds.length) {
    throw new TypeError("A catalog collection can only be selected once.");
  }
  return [...libraryIds];
}

export function trackDuplicateParameters({ libraryIds, reportPath }) {
  if (typeof reportPath !== "string" || !reportPath.trim()) {
    throw new TypeError("Choose a report file before finding track duplicates.");
  }
  return { libraryIds: requireLibraryIds(libraryIds), reportPath: reportPath.trim() };
}

const exportFields = new Set([
  "technical", "normalizedTags", "rawTags", "structure", "findings", "verification",
]);

export function catalogCsvParameters({
  libraryIds, outputDirectory, format = "csv", fields = ["technical", "normalizedTags", "rawTags"],
  audioFormat = "all", findingCodes = "",
}) {
  if (format !== "csv" && format !== "json") {
    throw new TypeError("Choose CSV or JSON for the export format.");
  }
  if (!Array.isArray(fields) || fields.some((field) => !exportFields.has(field)) ||
      new Set(fields).size !== fields.length) {
    throw new TypeError("Choose valid, non-duplicate catalog data groups.");
  }
  if (typeof audioFormat !== "string" || !audioFormat.trim()) {
    throw new TypeError("Audio format must be All or a format value.");
  }
  const codesText = typeof findingCodes === "string" ? findingCodes.trim() : "";
  const codes = [...new Set(codesText.split(",").map((code) => code.trim()).filter(Boolean))];
  return {
    libraryIds: requireLibraryIds(libraryIds),
    format,
    fields: [...fields],
    audioFormat: audioFormat.trim(),
    findingCodes: codes,
    ...(typeof outputDirectory === "string" && outputDirectory.trim()
      ? { outputDirectory: outputDirectory.trim() } : {}),
  };
}

export function catalogFindingParameters({ libraryId, findingCodes }) {
  const selectedLibraryId = typeof libraryId === "string" ? libraryId.trim() : "";
  const codesText = typeof findingCodes === "string" ? findingCodes.trim() : "";
  if (!selectedLibraryId && !codesText) return {};
  if (!selectedLibraryId) throw new TypeError("Choose a catalog collection for the finding filter.");
  if (!codesText) throw new TypeError("Enter at least one exact catalog finding code.");

  const codes = [...new Set(codesText.split(",").map((code) => code.trim()).filter(Boolean))];
  if (codes.length === 0) throw new TypeError("Enter at least one exact catalog finding code.");
  return { catalogLibraryId: selectedLibraryId, catalogFindingCodes: codes };
}

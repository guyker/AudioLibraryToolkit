function plural(count, singular, pluralText = `${singular}s`) {
  return `${count} ${count === 1 ? singular : pluralText}`;
}

export function describeCatalogRescanSummaries(summaries, nameForLibrary = (id) => id) {
  if (!Array.isArray(summaries) || summaries.length === 0) return "";
  return summaries.map((summary) => {
    const mode = summary.mode === "deep" ? "Deep rescan" : "Quick rescan";
    const name = nameForLibrary(summary.libraryId) || summary.libraryId;
    return `${mode} of ${name}: ${plural(summary.reusedTracks, "unchanged file")} reused, ` +
      `${plural(summary.readTracks, "file")} read, ${plural(summary.removedFiles, "missing file")} marked removed.`;
  }).join("\n");
}

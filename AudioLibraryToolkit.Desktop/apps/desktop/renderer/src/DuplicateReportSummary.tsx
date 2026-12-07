import type { DuplicateReport } from "@audio-library/worker-client";

function folderName(path: string) {
  const parts = path.split(/[\\/]+/).filter(Boolean);
  return parts[parts.length - 1] ?? path;
}

function createdText(value: string | null) {
  if (!value) return null;
  const date = new Date(value);
  return Number.isNaN(date.getTime()) ? value : date.toLocaleString();
}

/** Describes where the displayed results came from. Display only; it never authorizes moving albums. */
export function DuplicateReportSummary({ report, reportPath }: {
  report: DuplicateReport;
  reportPath: string;
}) {
  const context = report.context;
  const created = createdText(context?.createdUtc ?? null);
  return (
    <section className="duplicate-report-summary" aria-label="Displayed results">
      <div className="duplicate-report-summary-heading">
        <h3>Search results: {folderName(reportPath)}</h3>
        <p className="duplicate-result-path duplicate-results-file" data-report-path={reportPath}>
          {reportPath}{created ? ` · created ${created}` : ""}
        </p>
      </div>
      {context ? (
        <table className="duplicate-report-collections">
          <caption>Collections compared</caption>
          <thead>
            <tr>
              <th scope="col">Collection</th>
              <th scope="col">Source folder</th>
              <th scope="col">Albums</th>
              <th scope="col">Tracks</th>
              <th scope="col">Albums in groups</th>
            </tr>
          </thead>
          <tbody>
            {context.collections.map((collection) => (
              <tr key={collection.libraryId ?? collection.catalogPath}>
                <td title={collection.catalogPath}>
                  {folderName(collection.libraryId && collection.sourcePath ? collection.sourcePath : collection.catalogPath)}
                </td>
                <td>{collection.sourcePath ?? "Not recorded"}</td>
                <td>{collection.albums}</td>
                <td>{collection.tracks}</td>
                <td>{collection.albumsInGroups}</td>
              </tr>
            ))}
          </tbody>
        </table>
      ) : (
        <p className="duplicate-result-path">
          This results file was created before collection details were recorded.
        </p>
      )}
    </section>
  );
}

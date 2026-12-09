import type { WorkerDiagnostic } from "@audio-library/worker-client";

export interface OperationFailureDetails {
  message: string;
  diagnostics: WorkerDiagnostic[];
  rawDiagnostics: string;
  canChooseOutput: boolean;
}

export function OperationFailure({ operation, failure, onChooseOutput, onConfirmCatalogUpdate, onViewLogs, onDismiss }: {
  operation: string;
  failure: OperationFailureDetails;
  onChooseOutput: () => void;
  onConfirmCatalogUpdate?: () => void;
  onViewLogs: () => void;
  onDismiss: () => void;
}) {
  return (
    <section className="operation-failure" role="alert" aria-label="Operation failure details">
      <div className="section-heading">
        <h2>{operation} could not complete</h2>
        <p>{failure.message}</p>
      </div>
      {failure.diagnostics.map((diagnostic, index) => (
        <div className="failure-detail" key={index}>
          <p>{diagnostic.message}</p>
          {diagnostic.path && <p className="failure-path"><strong>Affected path:</strong> {diagnostic.path}</p>}
          {diagnostic.actions.length > 0 && <>
            <strong>How to resolve it</strong>
            <ul>{diagnostic.actions.map((action, i) => <li key={i}>{action}</li>)}</ul>
          </>}
        </div>
      ))}
      {failure.rawDiagnostics && <details>
        <summary>Backend diagnostics</summary>
        <pre>{failure.rawDiagnostics}</pre>
      </details>}
      <div className="failure-actions">
        {failure.canChooseOutput && <button className="primary-button" type="button" onClick={onChooseOutput}>
          Choose another output folder
        </button>}
        {onConfirmCatalogUpdate && <button className="primary-button" type="button" onClick={onConfirmCatalogUpdate}>
          Confirm catalog update
        </button>}
        <button className="quiet-button" type="button" onClick={onViewLogs}>View logs</button>
        <button className="quiet-button" type="button" onClick={onDismiss}>Dismiss</button>
      </div>
      {failure.canChooseOutput && <p>Previous outputs are kept. Selecting a folder does not start conversion;
        review a fresh preview before running again.</p>}
      {onConfirmCatalogUpdate && <p>The catalog was not changed. Confirming marks the missing files as absent in the
        catalog only; no audio file is deleted.</p>}
    </section>
  );
}

import type { WorkerDiagnostic } from "@audio-library/worker-client";

export interface OperationFailureDetails {
  message: string;
  diagnostics: WorkerDiagnostic[];
  rawDiagnostics: string;
  canChooseOutput: boolean;
}

export function OperationFailure({ operation, failure, onChooseOutput, onConfirmCatalogUpdate, onViewLogs, onDismiss,
  repairActions = [], onQuickRepair, canQuickRepair, canRepairAlbum, completedWithErrors = false }: {
  operation: string;
  failure: OperationFailureDetails;
  onChooseOutput: () => void;
  onConfirmCatalogUpdate?: () => void;
  onViewLogs: () => void;
  onDismiss: () => void;
  repairActions?: { label: string; title: string; run: () => void }[];
  onQuickRepair?: (diagnostic: WorkerDiagnostic, album: boolean) => void;
  canQuickRepair?: (diagnostic: WorkerDiagnostic) => boolean;
  canRepairAlbum?: (diagnostic: WorkerDiagnostic) => boolean;
  completedWithErrors?: boolean;
}) {
  return (
    <section className="operation-failure" role="alert" aria-label="Operation failure details">
      <div className="section-heading">
        <h2>{completedWithErrors ? "Tracks that need attention" : `${operation} could not complete`}</h2>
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
          {onQuickRepair && canQuickRepair?.(diagnostic) && (
            <div className="unfinished-actions">
              <button type="button" className="quiet-button compact-button"
                onClick={() => onQuickRepair(diagnostic, false)}>Quick repair this track…</button>
              {canRepairAlbum?.(diagnostic) && <button type="button" className="quiet-button compact-button"
                onClick={() => onQuickRepair(diagnostic, true)}>Inspect this album for repair…</button>}
            </div>
          )}
        </div>
      ))}
      {failure.rawDiagnostics && <details>
        <summary>Backend diagnostics</summary>
        <pre>{failure.rawDiagnostics}</pre>
      </details>}
      <div className="failure-actions">
        {repairActions.map((action) => <button key={action.title} type="button" className="quiet-button"
          title={`Prepare a reviewed repair selection for ${action.title}; no repair starts automatically.`}
          onClick={action.run}>{action.label}</button>)}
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

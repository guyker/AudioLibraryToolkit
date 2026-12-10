import type { CatalogReplacement } from "./bridge";
import type { ResumeErrorPolicy } from "./resumeErrorPolicy.mjs";

export declare const massRemovalDiagnosticCode: "catalog-mass-removal-required";

export interface MassRemovalRefusal {
  filesToRemove: number | null;
  presentFiles: number | null;
}

export interface MassRemovalSubmittedRequest {
  operation: string;
  mode?: string;
  parameters: object;
  inputLibraryIds?: string[];
  inputFolderExclusions?: string[][];
  inputCatalogReplacements?: (CatalogReplacement | null)[];
}

export interface MassRemovalRetry extends MassRemovalRefusal {
  /** Saved collection to update; null when the retry resumes an unfinished catalog job. */
  libraryId: string | null;
  /** Display fallback when no saved collection name applies. */
  sourceLabel?: string;
  remainingSources: number;
  request: {
    operation: "catalog" | "resume";
    mode: "run";
    parameters: Record<string, unknown>;
    inputLibraryIds?: string[];
    inputFolderExclusions?: string[][];
    inputCatalogReplacements?: (CatalogReplacement | null)[];
  };
}

export interface MassRemovalResumeContext {
  work: { jobId: string; operation: string; input?: string };
  skipSuspect: boolean;
  /** Session-only error policy chosen for the refused resume; the retry keeps it. */
  errorPolicy?: ResumeErrorPolicy;
}

export declare function catalogMassRemovalRefusal(result: unknown): MassRemovalRefusal | null;
export declare function massRemovalRetryRequest(
  submitted: MassRemovalSubmittedRequest | null, result: unknown): MassRemovalRetry | null;
export declare function massRemovalResumeRequest(
  resume: MassRemovalResumeContext | null, result: unknown): MassRemovalRetry | null;
export declare function massRemovalConfirmation(retry: MassRemovalRetry, sourceName: string): string;

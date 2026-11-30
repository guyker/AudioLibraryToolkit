import type { WorkerProgressSnapshot } from "@audio-library/worker-client";
export function formatProgressTime(milliseconds: number): string;
export function progressPresentation(
  progress: WorkerProgressSnapshot | null, state: string, message: string,
  operation: string, elapsedMs: number, structuredAvailable: boolean | null,
): {
  operation: string;
  percent: number | null;
  summary: string;
  detail: string;
  filename: string;
  fullDetail: string;
  elapsed: string;
  eta: string | null;
};

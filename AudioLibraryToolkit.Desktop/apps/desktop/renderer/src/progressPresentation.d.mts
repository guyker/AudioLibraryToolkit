import type { WorkerProgressSnapshot } from "@audio-library/worker-client";
export interface ProgressItemClock { key: string; since: number }
export const LONG_ITEM_MS: number;
export function formatProgressTime(milliseconds: number): string;
export function trackProgressItem(
  previous: ProgressItemClock | null, progress: WorkerProgressSnapshot | null,
): ProgressItemClock | null;
export function progressPresentation(
  progress: WorkerProgressSnapshot | null, state: string, message: string,
  operation: string, elapsedMs: number, structuredAvailable: boolean | null,
  itemClock?: ProgressItemClock | null,
): {
  operation: string;
  percent: number | null;
  summary: string;
  detail: string;
  filename: string;
  itemPercent: number | null;
  fullDetail: string;
  elapsed: string;
  eta: string | null;
};

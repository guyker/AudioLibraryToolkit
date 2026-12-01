import type { DuplicateReport } from "@audio-library/worker-client";

export interface DuplicateSelectionProfile {
  id: string;
  name: string;
  formatPreference: "lossless" | "mp3" | "neutral";
  confidenceFloor: "exact" | "strong";
  scoreMargin: number;
  preferExternalArtwork: boolean;
  protectedRoots: string[];
}

export interface DuplicateAlbumDecision {
  action: "keep" | "remove" | "review";
  score: number | null;
  qualityScore: number | null;
  tier: string;
  metadataScore: number;
  reasons: string[];
}

export interface DuplicateAutoSelection {
  profileId: string;
  selectedAlbums: string[];
  autoDecidedGroups: number;
  reviewGroups: number;
  groups: {
    groupIndex: number;
    status: "auto-decided" | "partially decided" | "needs review";
    reasons: string[];
    decisions: Record<string, DuplicateAlbumDecision>;
  }[];
}

export function autoSelectDuplicateAlbums(
  report: DuplicateReport,
  profile: DuplicateSelectionProfile,
): DuplicateAutoSelection;

export type DuplicateAutoSelector = (
  profile: DuplicateSelectionProfile, signal?: AbortSignal,
) => Promise<DuplicateAutoSelection>;

/** Reuses profile-independent facts across profiles; the report must not be edited while the selector is used. */
export function createDuplicateAutoSelector(report: DuplicateReport): DuplicateAutoSelector;

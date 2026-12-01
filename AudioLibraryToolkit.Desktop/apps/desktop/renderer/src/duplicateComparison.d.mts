import type {
  DuplicateAlbumDetails, DuplicateReviewPair, DuplicateTrackDetails,
} from "@audio-library/worker-client";

export function leafName(path: string): string;
export function formatBytes(value: number | null | undefined): string;
export function formatDuration(value: number | null | undefined): string;
export function visibleText(value: string): string;
export function tagValue(track: DuplicateTrackDetails | null, keys: string[]): string;
export function missingCommonTags(track: DuplicateTrackDetails | null): string[];
export function summarizeAlbum(details: DuplicateAlbumDetails): {
  title: string; artist: string; date: string; formats: string;
  sizeBytes: number; durationSeconds: number | null;
  readable: number; missing: number; changed: number; added: number; missingTags: number;
  artwork: string; integrity: string; findings: number;
};
export function pairedTrackRows(
  left: DuplicateAlbumDetails | undefined, right: DuplicateAlbumDetails | undefined, pair: DuplicateReviewPair,
): { left: DuplicateTrackDetails | null; right: DuplicateTrackDetails | null; method: string }[];
export function companionRows(
  left: DuplicateAlbumDetails | undefined, right: DuplicateAlbumDetails | undefined,
): { name: string; left: DuplicateAlbumDetails["entries"][number] | null;
  right: DuplicateAlbumDetails["entries"][number] | null;
  status: "missing" | "unknown" | "equal" | "different" }[];
export function nestedTrackRows(
  left: DuplicateAlbumDetails | undefined, right: DuplicateAlbumDetails | undefined,
): { left: DuplicateTrackDetails | null; right: DuplicateTrackDetails | null; method: string }[];
interface PairFactDifference {
  track: string; label: string; left: string | null; right: string | null;
}
interface PairCompanionDifference {
  name: string; status: "missing" | "unknown" | "different"; left: string | null; right: string | null;
}
export function pairDifferenceDetails(
  left: DuplicateAlbumDetails | undefined, right: DuplicateAlbumDetails | undefined, pair: DuplicateReviewPair,
): {
  available: boolean;
  trackDifferences: PairFactDifference[];
  unknownTrackFacts: PairFactDifference[];
  unmatchedTracks: { album: "Album 1" | "Album 2"; name: string }[];
  companionDifferences: PairCompanionDifference[];
  unknownCompanions: PairCompanionDifference[];
  nestedDifferences: PairFactDifference[];
  unknownNestedFacts: PairFactDifference[];
  unmatchedNestedTracks: { album: "Album 1" | "Album 2"; name: string }[];
};
export function trackComparisonRows(left: DuplicateTrackDetails | null, right: DuplicateTrackDetails | null): {
  key: string; section: string; label: string; left: string | null; right: string | null;
  status: "missing" | "unknown" | "equal" | "different";
}[];

export interface ConfiguredLibrary {
  LibraryId?: string;
  mediaPath?: string;
  mediaName?: string | null;
  isActive?: boolean;
  [key: string]: unknown;
}
export function configuredLibraries(value: unknown): ConfiguredLibrary[];
export function configuredLibraryPath(libraries: ConfiguredLibrary[], preferredPath?: string): string;
export function configuredLibraryRows(libraries: ConfiguredLibrary[]): { key: string; library: ConfiguredLibrary }[];
export function libraryLabel(library: ConfiguredLibrary): string;

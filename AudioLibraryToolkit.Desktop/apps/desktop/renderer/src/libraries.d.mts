export interface ConfiguredLibrary {
  mediaPath?: string;
  mediaName?: string | null;
  isActive?: boolean;
  [key: string]: unknown;
}
export function configuredLibraries(value: unknown): ConfiguredLibrary[];
export function libraryLabel(library: ConfiguredLibrary): string;

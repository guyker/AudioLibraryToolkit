interface AlbumGroup {
  readonly albums: readonly string[];
}

export function duplicateFindParameters(input: {
  catalogDirectory: string;
  reportPath?: unknown;
  openFolders?: unknown;
}): { jsonDirectory: string; openFolders: boolean; reportPath?: string };

export function duplicateMoveParameters(input: {
  catalogDirectory: string;
  outputDirectory: string;
  configuredOutputDirectory: string;
  albumPaths: readonly string[];
}): {
  jsonDirectory: string;
  outputDirectory?: string;
  duplicateQuarantinePaths: string[];
  duplicateSelectionAction: "move";
};

export function removedDuplicatesFolder(outputDirectory: string): string;

export function selectedAlbumsInGroup(
  group: AlbumGroup,
  selected: readonly string[],
  moved: readonly string[],
): string[];

export function canSelectAlbum(
  group: AlbumGroup,
  album: string,
  selected: readonly string[],
  moved: readonly string[],
): boolean;

export function toggleAlbumSelection(
  current: readonly string[],
  group: AlbumGroup,
  album: string,
  checked: boolean,
  moved: readonly string[],
): string[];

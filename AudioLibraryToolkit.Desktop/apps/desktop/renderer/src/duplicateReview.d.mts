interface AlbumGroup {
  readonly albums: readonly string[];
}

export function duplicateFindParameters(input: {
  catalogDirectory: string;
  catalogDirectories?: readonly string[];
  reportPath?: unknown;
  openFolders?: unknown;
}): { jsonDirectory?: string; jsonDirectories?: string[]; openFolders: boolean; reportPath?: string };

export function duplicateMoveParameters(input: {
  catalogDirectory: string;
  catalogDirectories?: readonly string[];
  outputDirectory: string;
  configuredOutputDirectory: string;
  albumPaths: readonly string[];
}): {
  jsonDirectory?: string;
  jsonDirectories?: string[];
  outputDirectory?: string;
  duplicateQuarantinePaths: string[];
  duplicateSelectionAction: "move";
};

export function removedDuplicatesFolder(outputDirectory: string): string;

type AlbumPaths = readonly string[] | ReadonlySet<string>;

export function selectedAlbumsInGroup(
  group: AlbumGroup,
  selected: AlbumPaths,
  moved: AlbumPaths,
): string[];

export function canSelectAlbum(
  group: AlbumGroup,
  album: string,
  selected: AlbumPaths,
  moved: AlbumPaths,
): boolean;

export function toggleAlbumSelection(
  current: readonly string[],
  group: AlbumGroup,
  album: string,
  checked: boolean,
  moved: AlbumPaths,
): string[];

interface AlbumGroup {
  readonly albums: readonly string[];
}

export function duplicateFindParameters(input: {
  libraryIds: readonly string[];
  reportPath?: unknown;
  openFolders?: unknown;
}): { libraryIds: string[]; openFolders: boolean; reportPath?: string };

export function duplicateCopyParameters(input: {
  libraryIds: readonly string[];
  outputDirectory: string;
  configuredOutputDirectory: string;
  albumPaths: readonly string[];
}): {
  libraryIds: string[];
  outputDirectory?: string;
  duplicateQuarantinePaths: string[];
  duplicateSelectionAction: "copy";
};

export function duplicateReviewFolder(outputDirectory: string): string;

type AlbumPaths = readonly string[] | ReadonlySet<string>;

export function selectedAlbumsInGroup(
  group: AlbumGroup,
  selected: AlbumPaths,
): string[];

export function canSelectAlbum(
  group: AlbumGroup,
  album: string,
): boolean;

export function toggleAlbumSelection(
  current: readonly string[],
  group: AlbumGroup,
  album: string,
  checked: boolean,
): string[];

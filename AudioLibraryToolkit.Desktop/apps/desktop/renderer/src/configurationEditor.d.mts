export const complexConfigurationKeys: ReadonlySet<string>;
export const configurationPaths: Readonly<Record<string, string>>;
export function configurationValue(configuration: Record<string, unknown>, key: string): unknown;
import type { BackendConfigurationSnapshot } from "./bridge";
export function checkConfigurationUpgrade(
  bridge: Pick<Window["audioLibrary"], "checkConfigurationUpgrade" | "migrateConfiguration">,
  loaded: BackendConfigurationSnapshot | null,
  confirm: (message: string) => boolean,
): Promise<{ message: string; snapshot?: BackendConfigurationSnapshot }>;

export function configurationEditorState(configuration: Record<string, unknown>): {
  draft: Record<string, unknown>;
  text: Record<string, string>;
};

export function restoreConfigurationGroup(
  group: string,
  state: { draft: Record<string, unknown>; text: Record<string, string> },
  defaults: Record<string, unknown>,
): { draft: Record<string, unknown>; text: Record<string, string> };

export function buildConfigurationPatch(
  snapshotConfiguration: Record<string, unknown>,
  draft: Record<string, unknown>,
  text: Record<string, string>,
): Record<string, unknown>;

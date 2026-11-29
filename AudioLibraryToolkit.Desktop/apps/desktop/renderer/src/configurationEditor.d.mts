export const complexConfigurationKeys: ReadonlySet<string>;
import type { BackendConfigurationSnapshot } from "./bridge";
export function checkConfigurationUpgrade(
  bridge: Pick<Window["audioLibrary"], "checkConfigurationUpgrade" | "migrateConfiguration">,
  loaded: BackendConfigurationSnapshot,
  confirm: (message: string) => boolean,
): Promise<{ message: string; snapshot?: BackendConfigurationSnapshot }>;

export function configurationEditorState(configuration: Record<string, unknown>): {
  draft: Record<string, unknown>;
  text: Record<string, string>;
};

export function buildConfigurationPatch(
  snapshotConfiguration: Record<string, unknown>,
  draft: Record<string, unknown>,
  text: Record<string, string>,
): Record<string, unknown>;

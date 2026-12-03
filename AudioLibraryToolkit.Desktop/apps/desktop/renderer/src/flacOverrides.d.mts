export interface FlacSessionSection {
  title: string;
  keys: readonly string[];
}

export interface FlacOverrideChange {
  key: string;
  value: unknown;
}

export const flacSessionSections: readonly FlacSessionSection[];
export function buildFlacOverrides(
  configuration: Record<string, unknown>,
  values: Record<string, unknown>,
  text: Record<string, string>,
): { overrides: Record<string, unknown>; changes: FlacOverrideChange[]; errors: string[] };
export function describeFlacOverrides(changes: readonly FlacOverrideChange[]): string[];
export function flacSessionValue(configuration: Record<string, unknown>, values: Record<string, unknown>, key: string): unknown;
export function flacSessionText(configuration: Record<string, unknown>, text: Record<string, string>, key: string): string;

export interface ConfigurationOption {
  value: string;
  label: string;
}

export interface ConfigurationMember {
  key: string;
  label: string;
  help: string;
  options: readonly ConfigurationOption[];
}

export interface ConfigurationFieldDescriptor {
  control: "text" | "number" | "boolean" | "select" | "json" | "modes" | "libraries";
  help: string;
  label?: string;
  options?: readonly ConfigurationOption[];
  members?: readonly ConfigurationMember[];
  min?: number;
  max?: number;
  step?: number | "any";
}

export interface ConfigurationSection {
  title?: string;
  note?: string;
  link?: { tab: string; label: string };
  keys: readonly string[];
}

export const configurationSections: Readonly<Record<string, readonly ConfigurationSection[]>>;
export const configurationGroups: Readonly<Record<string, readonly string[]>>;
export const configurationFields: Readonly<Record<string, ConfigurationFieldDescriptor>>;
export function fieldLabel(key: string): string;

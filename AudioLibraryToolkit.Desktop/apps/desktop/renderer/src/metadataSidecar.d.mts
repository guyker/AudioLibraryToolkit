export type SidecarFormat = "none" | "binary" | "json" | "both";
export type SidecarPolicy = "disabled" | "optional" | "required";

export interface ConfiguredSidecar {
  policy: SidecarPolicy;
  format: "binary" | "json" | "both";
  effective: SidecarFormat;
}

export function configuredSidecar(configuration: Record<string, unknown> | null | undefined, target: string): ConfiguredSidecar | null;
export function sidecarChoices(
  configuration: Record<string, unknown> | null | undefined,
  target: string,
  choice: string,
): { value: "" | SidecarFormat; configured: ConfiguredSidecar | null; options: { value: "" | SidecarFormat; label: string }[] };
export function sidecarParameter(
  configuration: Record<string, unknown> | null | undefined,
  target: string,
  choice: string,
): { metadataSidecar?: SidecarFormat };
export function describeSidecar(configuration: Record<string, unknown> | null | undefined, target: string, choice: string): string;
export function configuredArchiveFormat(configuration: Record<string, unknown> | null | undefined): SidecarFormat;
export function archiveChoices(configuration: Record<string, unknown> | null | undefined): { value: SidecarFormat; label: string }[];
export function describeArchive(configuration: Record<string, unknown> | null | undefined, choice: string): string;

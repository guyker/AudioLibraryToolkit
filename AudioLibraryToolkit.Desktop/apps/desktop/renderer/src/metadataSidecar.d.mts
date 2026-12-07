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

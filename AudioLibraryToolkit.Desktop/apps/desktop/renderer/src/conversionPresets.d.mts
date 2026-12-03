export type ConversionPreset = {
  name: string;
  Target: "flac" | "mp3" | "opus" | "aac";
  Mp3Quality?: number;
  BitrateKbps?: number;
  MaxArtworkSize?: number;
  DownmixToStereo?: boolean;
  ReplayGain?: string;
  LossySources?: string;
};
export const presetOptionKeys: ReadonlySet<string>;
export function conversionPresets(value: unknown): ConversionPreset[];
export function presetFormOptions(
  preset: ConversionPreset,
  defaults: Record<string, string | number | boolean>,
): Record<string, string | number | boolean>;
export function describePreset(preset: ConversionPreset): string;

export interface RepairItem {
  path?: string;
  relativePath?: string;
  code?: string;
  message?: string;
}
export interface RepairRecommendation {
  metadata: "detect" | "fix";
  integrity: "off" | "detect";
  container: "detect";
  decode: "off" | "detect";
  explanation: string;
}
export interface QuickRepairPlan {
  sourcePath: string;
  items: (RepairItem & { relativePath: string; album: string })[];
  paths: string[];
  availablePaths: string[];
  recommendation: RepairRecommendation;
}
export function relativeRepairPath(root: string, value: string): string | null;
export function validRepairPath(value: unknown): boolean;
export function repairRecommendation(items: RepairItem[]): RepairRecommendation;
export function quickRepairPlan(sourcePath: string, items: RepairItem[], album?: boolean): QuickRepairPlan;
export function diagnosticRepairGroups(roots: string[], diagnostics: RepairItem[]):
  { sourcePath: string; items: RepairItem[] }[];

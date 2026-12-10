export type ResumeErrorPolicy = { policy: "stop" | "continue" } | { policy: "limit"; limit: number };

export interface ResumeErrorPolicyJob {
  operation: string;
  invocation?: Record<string, unknown>;
}

export interface ResumeErrorPolicyChange {
  /** The policy the job was started with; null when it followed the configured default. */
  saved: ResumeErrorPolicy | null;
  page: ResumeErrorPolicy;
}

export function savedErrorPolicy(work: ResumeErrorPolicyJob): ResumeErrorPolicy | null;
export function resumeErrorPolicyChange(work: ResumeErrorPolicyJob, pagePolicy: unknown,
  pageLimit: unknown): ResumeErrorPolicyChange | null;
export function resumeErrorPolicyParameters(policy: ResumeErrorPolicy): { continueOnError: boolean; maxErrors?: number };

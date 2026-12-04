export interface ResumeFailure {
  status?: string;
  stdout?: string;
  stderr?: string;
  diagnostics?: { message?: string }[];
}

export function resumeNeedsAcceptChanges(result: ResumeFailure): boolean;

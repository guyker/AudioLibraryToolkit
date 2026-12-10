function normalizedPolicy(policy, limit) {
  if (policy === "limit") {
    const value = Math.round(Number(limit));
    return { policy: "limit", limit: Number.isFinite(value) ? Math.min(100000, Math.max(1, value)) : 10 };
  }
  return { policy: policy === "continue" ? "continue" : "stop" };
}

/**
 * Error policy recorded in a saved convert or catalog job's replayed request. Returns null for other operations,
 * and for a convert job whose request followed the configured ContinueOnError default (not recorded).
 */
export function savedErrorPolicy(work) {
  if (work?.operation !== "convert" && work?.operation !== "catalog") return null;
  const parameters = work.invocation?.parameters;
  const recorded = parameters && typeof parameters === "object" ? parameters.continueOnError : undefined;
  if (typeof recorded !== "boolean") {
    // Catalog runs are strict unless asked otherwise; convert followed the configured ContinueOnError default.
    return work.operation === "catalog" ? { policy: "stop" } : null;
  }
  if (!recorded) return { policy: "stop" };
  const limit = Number(parameters.maxErrors);
  return Number.isInteger(limit) && limit > 0 ? { policy: "limit", limit } : { policy: "continue" };
}

/**
 * Compares the page's error policy with the saved job's. Returns null when resuming would not change the
 * policy (or the job has none); otherwise the saved policy (null if unknown) and the page policy.
 */
export function resumeErrorPolicyChange(work, pagePolicy, pageLimit) {
  if (work?.operation !== "convert" && work?.operation !== "catalog") return null;
  const saved = savedErrorPolicy(work);
  const page = normalizedPolicy(pagePolicy, pageLimit);
  if (saved && saved.policy === page.policy && (page.policy !== "limit" || saved.limit === page.limit)) return null;
  return { saved, page };
}

/** Session-only `resume` parameters that apply an error policy (feature `jobs.resume-error-policy.v1`). */
export function resumeErrorPolicyParameters(policy) {
  return {
    continueOnError: policy.policy !== "stop",
    ...(policy.policy === "limit" ? { maxErrors: policy.limit } : {}),
  };
}

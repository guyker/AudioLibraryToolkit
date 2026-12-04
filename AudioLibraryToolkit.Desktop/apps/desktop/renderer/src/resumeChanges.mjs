export function resumeNeedsAcceptChanges(result) {
  if (result?.status !== "failed") return false;
  const diagnostics = Array.isArray(result.diagnostics)
    ? result.diagnostics.map((item) => typeof item?.message === "string" ? item.message : "").join("\n")
    : "";
  const text = `${result.stderr ?? ""}\n${result.stdout ?? ""}\n${diagnostics}`;
  return /different configuration \(output-shaping settings changed\)|resume with --accept-changes/i.test(text);
}

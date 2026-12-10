import { resumeErrorPolicyParameters } from "./resumeErrorPolicy.mjs";

export const massRemovalDiagnosticCode = "catalog-mass-removal-required";

const countsPattern = /would remove (\d+) of (\d+) currently present files/i;

// Only the structured diagnostic code authorizes the offer; the message supplies display counts when present.
export function catalogMassRemovalRefusal(result) {
  if (result?.status !== "failed" || !Array.isArray(result.diagnostics)) return null;
  const structured = result.diagnostics.find((item) => item?.code === massRemovalDiagnosticCode);
  if (!structured) return null;
  const match = typeof structured.message === "string" ? countsPattern.exec(structured.message) : null;
  return {
    filesToRemove: match ? Number(match[1]) : null,
    presentFiles: match ? Number(match[2]) : null,
  };
}

// A catalog batch stops at its first failure, so the refused source is the first one not completed.
export function massRemovalRetryRequest(submitted, result) {
  if (!submitted || submitted.operation !== "catalog" || submitted.mode !== "run") return null;
  const refusal = catalogMassRemovalRefusal(result);
  const ids = submitted.inputLibraryIds;
  if (!refusal || !Array.isArray(ids)) return null;
  const index = result.sourceBatch?.completed ?? 0;
  if (!Number.isInteger(index) || index < 0 || index >= ids.length) return null;
  const libraryId = ids[index];
  if (typeof libraryId !== "string" || !libraryId) return null;
  const exclusions = submitted.inputFolderExclusions?.[index] ?? [];
  return {
    ...refusal,
    libraryId,
    remainingSources: ids.length - index - 1,
    request: {
      operation: "catalog",
      mode: "run",
      parameters: { ...submitted.parameters, allowMassRemoval: true },
      inputLibraryIds: [libraryId],
      ...(submitted.inputCatalogReplacements?.[index]
        ? { inputCatalogReplacements: [submitted.inputCatalogReplacements[index]] } : {}),
      ...(exclusions.length > 0 ? { inputFolderExclusions: [exclusions] } : {}),
    },
  };
}

// A resumed catalog job replays its saved request, so the confirmed retry resumes the same job with a
// one-off authorization instead of starting a different run.
export function massRemovalResumeRequest(resume, result) {
  if (!resume || resume.work?.operation !== "catalog" || typeof resume.work.jobId !== "string" ||
      !resume.work.jobId) return null;
  const refusal = catalogMassRemovalRefusal(result);
  if (!refusal) return null;
  return {
    ...refusal,
    libraryId: null,
    sourceLabel: typeof resume.work.input === "string" && resume.work.input ? resume.work.input : resume.work.jobId,
    remainingSources: 0,
    request: {
      operation: "resume",
      mode: "run",
      parameters: {
        jobId: resume.work.jobId,
        ...(resume.skipSuspect ? { skipSuspect: true } : {}),
        ...(resume.errorPolicy ? resumeErrorPolicyParameters(resume.errorPolicy) : {}),
        allowMassRemoval: true,
      },
    },
  };
}

export function massRemovalConfirmation(retry, sourceName) {
  const counts = retry.filesToRemove !== null && retry.presentFiles !== null
    ? `${retry.filesToRemove} of ${retry.presentFiles} currently cataloged files`
    : "more than the automatic safety limit of currently cataloged files";
  return `Confirm catalog update for ${sourceName}?\n\n` +
    `The new scan no longer finds ${counts}, for example because a folder was renamed, moved or deleted. ` +
    "Confirming marks those catalog records as absent and adds the files found at their new locations.\n\n" +
    "No audio file is deleted or changed. Only this source is updated; the authorization is not saved." +
    (retry.remainingSources > 0
      ? `\n\n${retry.remainingSources} later selected source(s) were not started; run them again afterwards.` : "");
}

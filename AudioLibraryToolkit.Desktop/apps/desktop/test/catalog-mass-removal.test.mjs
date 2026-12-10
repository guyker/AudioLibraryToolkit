import assert from "node:assert/strict";
import test from "node:test";
import {
  catalogMassRemovalRefusal, massRemovalConfirmation, massRemovalResumeRequest, massRemovalRetryRequest,
} from "../renderer/src/catalogMassRemoval.mjs";

const refusalText = "Shared catalog import failed for 'catalog.sqlite': The complete scan would remove 13 of 25 " +
  "currently present files; explicit allowMassRemoval authorization is required.";
const submitted = {
  operation: "catalog",
  mode: "run",
  parameters: { profile: "standard", exportJson: false },
  inputLibraryIds: ["first", "refused", "later"],
  inputFolderExclusions: [[], ["Old"], []],
};

test("retries only the refused catalog source with one-off authorization", () => {
  const retry = massRemovalRetryRequest(submitted, {
    status: "failed",
    sourceBatch: { completed: 1, failed: 0, total: 3 },
    diagnostics: [{ code: "catalog-mass-removal-required", message: refusalText, actions: [] }],
  });
  assert.deepEqual(retry, {
    filesToRemove: 13, presentFiles: 25, libraryId: "refused", remainingSources: 1,
    request: {
      operation: "catalog", mode: "run",
      parameters: { profile: "standard", exportJson: false, allowMassRemoval: true },
      inputLibraryIds: ["refused"], inputFolderExclusions: [["Old"]],
    },
  });
  assert.equal(submitted.parameters.allowMassRemoval, undefined);
  const prompt = massRemovalConfirmation(retry, "Hi-res");
  assert.match(prompt, /13 of 25/);
  assert.match(prompt, /No audio file is deleted/);
  assert.match(prompt, /1 later selected source/);
});

test("log wording without the structured code never offers authorization", () => {
  assert.equal(catalogMassRemovalRefusal({ status: "failed", stdout: refusalText, stderr: refusalText,
    diagnostics: [{ code: "operation-error", message: refusalText, actions: [] }] }), null);
  assert.deepEqual(catalogMassRemovalRefusal({ status: "failed",
    diagnostics: [{ code: "catalog-mass-removal-required", message: "Refused.", actions: [] }] }),
  { filesToRemove: null, presentFiles: null });
});

test("a confirmed retry retains only the refused source's replacement approval", () => {
  const replacement = { replaceCatalogs: [{ libraryId: "old", generation: 4 }], backupPath: "backup.sqlite" };
  const retry = massRemovalRetryRequest({
    ...submitted, inputFolderExclusions: [[], [], []],
    inputCatalogReplacements: [null, replacement, null],
  }, {
    status: "failed", sourceBatch: { completed: 1 },
    diagnostics: [{ code: "catalog-mass-removal-required", message: refusalText }],
  });
  assert.deepEqual(retry.request.inputCatalogReplacements, [replacement]);
});

test("resumes the refused catalog job with one-off authorization", () => {
  const refused = { status: "failed",
    diagnostics: [{ code: "catalog-mass-removal-required", message: refusalText, actions: [] }] };
  const retry = massRemovalResumeRequest(
    { work: { jobId: "catalog-1", operation: "catalog", input: "R:\\Music" }, skipSuspect: true }, refused);
  assert.deepEqual(retry, {
    filesToRemove: 13, presentFiles: 25, libraryId: null, sourceLabel: "R:\\Music", remainingSources: 0,
    request: { operation: "resume", mode: "run",
      parameters: { jobId: "catalog-1", skipSuspect: true, allowMassRemoval: true } },
  });
  assert.deepEqual(massRemovalResumeRequest({ work: { jobId: "catalog-1", operation: "catalog" }, skipSuspect: false,
    errorPolicy: { policy: "limit", limit: 4 } }, refused).request.parameters,
  { jobId: "catalog-1", continueOnError: true, maxErrors: 4, allowMassRemoval: true },
  "the retry keeps the session's chosen error policy");
  assert.equal(massRemovalResumeRequest(
    { work: { jobId: "convert-1", operation: "convert" }, skipSuspect: false }, refused), null);
  assert.equal(massRemovalResumeRequest(null, refused), null);
  assert.equal(massRemovalResumeRequest({ work: { jobId: "catalog-1", operation: "catalog" }, skipSuspect: false },
    { status: "failed", diagnostics: [{ code: "operation-error", message: refusalText, actions: [] }] }), null);
});

test("does not offer authorization for other failures or operations", () => {
  const failure = { status: "failed", sourceBatch: { completed: 0, failed: 0, total: 3 },
    diagnostics: [{ code: "operation-error", message: "Disk full", actions: [] }] };
  assert.equal(massRemovalRetryRequest(submitted, failure), null);
  assert.equal(massRemovalRetryRequest(submitted, { status: "succeeded", stdout: refusalText }), null);
  assert.equal(massRemovalRetryRequest({ ...submitted, operation: "convert" },
    { status: "failed", stdout: refusalText }), null);
  assert.equal(massRemovalRetryRequest(null, { status: "failed", stdout: refusalText }), null);
});

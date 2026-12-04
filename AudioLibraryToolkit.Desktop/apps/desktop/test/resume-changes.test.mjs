import assert from "node:assert/strict";
import test from "node:test";
import { resumeNeedsAcceptChanges } from "../renderer/src/resumeChanges.mjs";

test("changed output-shaping configuration failures expose the explicit accept-changes path", () => {
  assert.equal(resumeNeedsAcceptChanges({
    status: "failed",
    stderr: "Job abc was started with a different configuration (output-shaping settings changed). " +
      "Restore the configuration, or resume with --accept-changes to continue with the current settings.",
  }), true);
  assert.equal(resumeNeedsAcceptChanges({ status: "failed", stdout: "Other resume failure" }), false);
  assert.equal(resumeNeedsAcceptChanges({ status: "succeeded", stderr: "resume with --accept-changes" }), false);
});

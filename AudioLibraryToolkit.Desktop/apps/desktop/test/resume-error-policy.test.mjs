import assert from "node:assert/strict";
import test from "node:test";
import {
  resumeErrorPolicyChange, resumeErrorPolicyParameters, savedErrorPolicy,
} from "../renderer/src/resumeErrorPolicy.mjs";

const job = (operation, parameters) => ({ operation, invocation: { operation, parameters } });

test("saved error policy is read from the replayed request", () => {
  assert.deepEqual(savedErrorPolicy(job("convert", { continueOnError: false })), { policy: "stop" });
  assert.deepEqual(savedErrorPolicy(job("convert", { continueOnError: true, maxErrors: 3 })),
    { policy: "limit", limit: 3 });
  assert.deepEqual(savedErrorPolicy(job("catalog", { continueOnError: true, maxErrors: 0 })), { policy: "continue" });
  assert.deepEqual(savedErrorPolicy(job("catalog", {})), { policy: "stop" });
  assert.deepEqual(savedErrorPolicy({ operation: "catalog", invocation: {} }), { policy: "stop" });
  assert.equal(savedErrorPolicy(job("convert", {})), null, "convert followed the configured default");
  assert.equal(savedErrorPolicy(job("repair", { continueOnError: true })), null);
});

test("a page policy that differs from the saved job is reported with both values", () => {
  const stopped = job("catalog", {});
  assert.equal(resumeErrorPolicyChange(stopped, "stop", 10), null);
  assert.deepEqual(resumeErrorPolicyChange(stopped, "continue", 10),
    { saved: { policy: "stop" }, page: { policy: "continue" } });
  const limited = job("convert", { continueOnError: true, maxErrors: 5 });
  assert.equal(resumeErrorPolicyChange(limited, "limit", 5), null);
  assert.deepEqual(resumeErrorPolicyChange(limited, "limit", 7).page, { policy: "limit", limit: 7 });
  assert.deepEqual(resumeErrorPolicyChange(job("convert", {}), "stop", 10),
    { saved: null, page: { policy: "stop" } });
  assert.equal(resumeErrorPolicyChange(job("repair", {}), "continue", 10), null);
});

test("resume parameters replace the whole policy for the session", () => {
  assert.deepEqual(resumeErrorPolicyParameters({ policy: "stop" }), { continueOnError: false });
  assert.deepEqual(resumeErrorPolicyParameters({ policy: "continue" }), { continueOnError: true });
  assert.deepEqual(resumeErrorPolicyParameters({ policy: "limit", limit: 4 }), { continueOnError: true, maxErrors: 4 });
});

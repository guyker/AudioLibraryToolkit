import test from "node:test";
import assert from "node:assert/strict";
import { mapInSlices } from "../renderer/src/mapInSlices.mjs";

test("sliced mapping preserves order and releases the event loop between batches", async (t) => {
  let time = 0;
  t.mock.method(performance, "now", () => time += 9);
  let timerRan = false;
  const timer = setTimeout(() => { timerRan = true; }, 0);
  try {
    const result = await mapInSlices([3, 5, 7], (value, index) => {
      if (index > 0) assert.equal(timerRan, true, "not merely a microtask yield");
      return value * 2;
    });
    assert.deepEqual(result, [6, 10, 14]);
  } finally { clearTimeout(timer); }
});

test("cancelling sliced work rejects without processing or returning a stale partial result", async (t) => {
  let time = 0;
  t.mock.method(performance, "now", () => time += 9);
  const controller = new AbortController();
  const seen = [];
  const timer = setTimeout(() => controller.abort(), 0);
  try {
    await assert.rejects(mapInSlices([1, 2, 3], (item) => { seen.push(item); return item; }, controller.signal),
      { name: "AbortError" });
    assert.deepEqual(seen, [1]);
  } finally { clearTimeout(timer); }
});

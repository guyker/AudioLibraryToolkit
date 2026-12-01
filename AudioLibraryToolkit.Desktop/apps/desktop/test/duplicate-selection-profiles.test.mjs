import { strict as assert } from "node:assert";
import { test } from "node:test";
import {
  defaultDuplicateSelectionProfiles,
  validateDuplicateSelectionProfiles,
} from "../desktop/duplicate-selection-profiles.mjs";

test("default selection profiles are valid and retain a selected profile", () => {
  const profiles = defaultDuplicateSelectionProfiles();
  assert.deepEqual(validateDuplicateSelectionProfiles(profiles), profiles);
  assert.equal(profiles.activeProfileId, "quality-first");
  assert.equal(profiles.profiles.length, 3);
});

test("invalid profiles, duplicate IDs, unsafe thresholds and missing roots are rejected", () => {
  const base = defaultDuplicateSelectionProfiles();
  assert.throws(() => validateDuplicateSelectionProfiles({ ...base, version: 2 }), /version 1/);
  assert.throws(() => validateDuplicateSelectionProfiles({
    ...base, profiles: [base.profiles[0], { ...base.profiles[0] }],
  }), /invalid settings/);
  assert.throws(() => validateDuplicateSelectionProfiles({
    ...base, profiles: [{ ...base.profiles[0], scoreMargin: 31 }],
  }), /invalid settings/);
  assert.throws(() => validateDuplicateSelectionProfiles({
    ...base, activeProfileId: "missing",
  }), /does not exist/);
});

test("profile roots are normalized and duplicated roots are removed", () => {
  const profiles = defaultDuplicateSelectionProfiles();
  profiles.profiles[0].protectedRoots = [" C:\\Music\\Reference\\ ", "C:\\Music\\Reference"];
  const validated = validateDuplicateSelectionProfiles(profiles);
  assert.deepEqual(validated.profiles[0].protectedRoots, ["C:\\Music\\Reference"]);
});

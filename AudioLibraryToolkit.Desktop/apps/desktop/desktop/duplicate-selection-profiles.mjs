const formatPreferences = new Set(["lossless", "mp3", "neutral"]);
const confidenceFloors = new Set(["exact", "strong"]);
const profileIdPattern = /^[a-z0-9][a-z0-9-]{0,39}$/;

function normalizeRoot(root) {
  const normalized = root.trim().replace(/\//g, "\\");
  if (/^[a-z]:\\+$/i.test(normalized)) return `${normalized.slice(0, 2)}\\`;
  return normalized.replace(/\\+$/, "");
}

export function defaultDuplicateSelectionProfiles() {
  return {
    version: 1,
    activeProfileId: "quality-first",
    profiles: [
      {
        id: "quality-first",
        name: "Quality first",
        formatPreference: "lossless",
        confidenceFloor: "strong",
        scoreMargin: 8,
        preferExternalArtwork: false,
        protectedRoots: [],
      },
      {
        id: "space-saver",
        name: "Space saver / portable",
        formatPreference: "mp3",
        confidenceFloor: "strong",
        scoreMargin: 8,
        preferExternalArtwork: false,
        protectedRoots: [],
      },
      {
        id: "best-tagged",
        name: "Best-tagged / archival",
        formatPreference: "neutral",
        confidenceFloor: "strong",
        scoreMargin: 8,
        preferExternalArtwork: true,
        protectedRoots: [],
      },
    ],
  };
}

export function validateDuplicateSelectionProfiles(value) {
  if (typeof value !== "object" || value === null || Array.isArray(value) ||
      value.version !== 1 || !Array.isArray(value.profiles) ||
      value.profiles.length < 1 || value.profiles.length > 10 ||
      typeof value.activeProfileId !== "string") {
    throw new TypeError("Duplicate-selection profiles must use version 1 and contain 1–10 profiles.");
  }
  const ids = new Set();
  const profiles = value.profiles.map((profile) => {
    if (typeof profile !== "object" || profile === null || Array.isArray(profile) ||
        typeof profile.id !== "string" || !profileIdPattern.test(profile.id) || ids.has(profile.id) ||
        typeof profile.name !== "string" || !profile.name.trim() || profile.name.length > 60 ||
        !formatPreferences.has(profile.formatPreference) ||
        !confidenceFloors.has(profile.confidenceFloor) ||
        !Number.isSafeInteger(profile.scoreMargin) || profile.scoreMargin < 1 || profile.scoreMargin > 30 ||
        typeof profile.preferExternalArtwork !== "boolean" ||
        !Array.isArray(profile.protectedRoots) || profile.protectedRoots.length > 100 ||
        !profile.protectedRoots.every((root) => typeof root === "string" &&
          root.trim().length > 0 && root.length <= 2048)) {
      throw new TypeError("A duplicate-selection profile contains invalid settings.");
    }
    ids.add(profile.id);
    return {
      id: profile.id,
      name: profile.name.trim(),
      formatPreference: profile.formatPreference,
      confidenceFloor: profile.confidenceFloor,
      scoreMargin: profile.scoreMargin,
      preferExternalArtwork: profile.preferExternalArtwork,
      protectedRoots: [...new Set(profile.protectedRoots.map(normalizeRoot))],
    };
  });
  if (!ids.has(value.activeProfileId)) {
    throw new TypeError("The active duplicate-selection profile does not exist.");
  }
  return { version: 1, activeProfileId: value.activeProfileId, profiles };
}

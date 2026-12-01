const aliases = {
  albumartist: ["albumartist", "band", "albumartistsort"],
  track: ["track", "tracknumber", "trackno"],
  disc: ["disc", "discnumber", "discno", "partnumber"],
  date: ["date", "year"],
  releaseId: ["musicbrainzalbumid", "musicbrainzreleaseid"],
  edition: ["edition", "version", "albumversion", "subtitle"],
};
const editionMarkerPattern = /\b(deluxe|bonus|expanded|remaster(?:ed)?|mono|stereo|live|remix|anniversary|explicit|clean|japan)\b/gi;
const audioExtensions = /\.(?:flac|mp3|wav|m4a|ape|wv|aiff?|ogg|opus|dsf|dff|tta)$/i;
const userDataTagPattern = /^(?:popm|pcnt|rating|playcount|playcounttotal)$/i;
const fieldLabels = [
  ["Title", ["title"]],
  ["Artist", ["artist"]],
  ["Album", ["album"]],
  ["Album artist", aliases.albumartist],
  ["Track number", aliases.track],
  ["Date", aliases.date],
  ["Disc number", aliases.disc],
];

function normalizedKey(value) {
  return value.toLowerCase().replace(/[^a-z0-9]/g, "");
}

function normalizedText(value) {
  return value.normalize("NFKD").replace(/\p{Diacritic}/gu, "")
    .toLowerCase().replace(/[^a-z0-9]+/g, " ").trim();
}

function values(track, keys) {
  const wanted = new Set(keys.map(normalizedKey));
  const result = [];
  for (const tag of track?.current?.tags ?? []) {
    if (wanted.has(normalizedKey(tag.key)) && tag.value.trim()) result.push(tag.value.trim());
  }
  return [...new Set(result)];
}

function albumValues(details, keys) {
  return [...new Set((details?.tracks ?? []).flatMap((track) => values(track, keys))
    .map(normalizedText).filter(Boolean))];
}

function allTracks(details) {
  return Array.isArray(details?.tracks) && details.tracks.length > 0
    ? details.tracks : [];
}

function protectedByRoot(albumPath, roots) {
  const normalize = (value) => value.trim().replace(/^\\\\\?\\UNC\\/i, "\\\\")
    .replace(/^\\\\\?\\/, "").replace(/[\\/]+/g, "\\").replace(/\\+$/, "");
  const album = normalize(albumPath);
  return roots.some((rootValue) => {
    const root = normalize(rootValue);
    const caseInsensitive = /^[a-z]:\\/i.test(root) || root.startsWith("\\\\");
    const candidate = caseInsensitive ? album.toLowerCase() : album;
    const protectedRoot = caseInsensitive ? root.toLowerCase() : root;
    return candidate === protectedRoot || candidate.startsWith(`${protectedRoot}\\`);
  });
}

function scoreTrackQuality(track, formatPreference) {
  const codec = (track.current?.audio?.codec ?? "").toLowerCase().trim();
  if (!codec || codec === "unknown") return null;
  const findings = track.scan?.findings ?? [];
  if (findings.some((finding) => finding.code === "SAMPLE_COUNT_MISMATCH")) {
    return { score: 0, tier: "T6", reason: "Sample-count integrity finding" };
  }
  const clipped = findings.some((finding) => finding.code === "CLIPPED_SAMPLES");
  const lossless = /^(?:flac|alac|wavpack|wv|ape|tta|wav|pcm_[a-z0-9_]+|aiff?)$/.test(codec);
  if (lossless) {
    const integrity = track.scan?.integrity;
    const damaged = integrity && (
      integrity.decodeErrors > 0 ||
      integrity.flacMd5Matches === false ||
      /^(?:failed|error|corrupt|mismatch)$/i.test(integrity.status)
    );
    if (damaged) return { score: 0, tier: "T6", reason: `${codec.toUpperCase()} integrity reports an error` };
    const verified = integrity && /^(?:passed|verified|ok|clean)$/i.test(integrity.status) &&
      integrity.flacMd5Matches !== false;
    const score = Math.max(0,
      (formatPreference === "mp3" ? 70 : formatPreference === "neutral" ? 80 : verified ? 100 : 90) -
      (clipped ? 3 : 0));
    return {
      score,
      tier: verified ? "T1" : "T2",
      reason: `${codec.toUpperCase()}${verified ? " integrity verified" : " integrity not verified"}` +
        (clipped ? "; clipping finding (-3)" : ""),
    };
  }
  if (codec === "mp3") {
    const raw = track.current?.audio?.["bitrate (reported)"] ?? "";
    const number = Number.parseFloat(raw.replace(",", "."));
    if (!Number.isFinite(number)) return null;
    const kbps = number > 10000 ? number / 1000 : number;
    if (formatPreference === "mp3") {
      const score = kbps >= 190 ? 100 : kbps >= 160 ? 90 : kbps >= 128 ? 80 : 60;
      return {
        score: Math.max(0, score - (clipped ? 3 : 0)),
        tier: kbps >= 190 ? "T3" : kbps >= 160 ? "T4" : "T5",
        reason: `MP3 ${Math.round(kbps)} kbps (portable preference)` + (clipped ? "; clipping finding (-3)" : ""),
      };
    }
    const score = kbps >= 190 ? (formatPreference === "neutral" ? 80 : 70)
      : kbps >= 160 ? 55 : kbps >= 128 ? 40 : 25;
    const tier = kbps >= 190 ? "T3" : kbps >= 160 ? "T4" : "T5";
    return {
      score: Math.max(0, score - (clipped ? 3 : 0)), tier,
      reason: `MP3 ${Math.round(kbps)} kbps` + (clipped ? "; clipping finding (-3)" : ""),
    };
  }
  return null;
}

function metadataScore(details, profile) {
  const tracks = allTracks(details);
  if (!tracks.length) return { score: 0, reasons: ["Album details are unavailable"] };
  const reasons = [];
  let score = 0;
  let populated = 0;
  let expected = 0;
  for (const track of tracks) {
    for (const [, keys] of fieldLabels) {
      expected++;
      if (values(track, keys).length) populated++;
    }
  }
  const fieldScore = Math.round(populated / expected * 35);
  score += fieldScore;
  reasons.push(`Common tags: ${populated}/${expected} fields present (+${fieldScore}/35)`);

  const albumArtistValues = albumValues(details, aliases.albumartist);
  const albumTagValues = albumValues(details, ["album"]);
  const consistencyKnown = albumArtistValues.length > 0 && albumTagValues.length > 0;
  const consistent = albumArtistValues.length <= 1 && albumTagValues.length <= 1;
  const consistencyScore = consistencyKnown && consistent ? 15 : 0;
  score += consistencyScore;
  reasons.push(consistent && consistencyKnown
    ? `Album and artist tags are consistent (+${consistencyScore}/15)`
    : "Album/artist consistency is incomplete or varies");

  let knownPictures = 0;
  let tracksWithPictures = 0;
  for (const track of tracks) {
    if (!track.scan || track.scan.support.tags !== "supported") continue;
    knownPictures++;
    if (track.scan.pictures.length > 0) tracksWithPictures++;
  }
  const artworkScore = knownPictures ? Math.round(tracksWithPictures / knownPictures * 20) : 0;
  score += artworkScore;
  reasons.push(knownPictures
    ? `Embedded artwork: ${tracksWithPictures}/${knownPictures} inventoried tracks (+${artworkScore}/20)`
    : "Embedded artwork was not inventoried");

  const entries = details.entries ?? [];
  const externalCover = entries.some((entry) => entry.kind === "file" &&
    /(?:^|[\\/])(?:cover|folder|front)(?:[-_.][^\\/]*)?\.(?:jpe?g|png|webp)$/i.test(entry.name));
  if (externalCover && profile.preferExternalArtwork) {
    score += 10;
    reasons.push("External cover file preferred by this profile (+10)");
  } else if (externalCover) {
    reasons.push("External cover file present");
  }

  const supportedScans = tracks.filter((track) => track.scan?.support.tags === "supported");
  const invalidFindings = supportedScans.some((track) =>
    track.scan.findings.some((finding) => /^(?:MISSING_|INVALID_|NON_ISO_DATE)/.test(finding.code)));
  const hygieneScore = supportedScans.length === tracks.length && !invalidFindings ? 10 : 0;
  score += hygieneScore;
  reasons.push(hygieneScore ? "Scanned tags have no supported hygiene findings (+10/10)" :
    "Tag hygiene is unknown or has scan findings");

  const trackNumbers = tracks.map((track) => Number.parseInt(values(track, aliases.track)[0] ?? "", 10));
  const validNumbers = trackNumbers.every((number) => Number.isSafeInteger(number) && number > 0);
  const uniqueNumbers = new Set(trackNumbers).size === tracks.length;
  const organizationScore = validNumbers && uniqueNumbers ? 10 : 0;
  score += organizationScore;
  reasons.push(organizationScore ? "Track numbering is complete (+10/10)" : "Track numbering is incomplete or unknown");

  return { score: Math.min(100, score), reasons };
}

function hasUserData(details) {
  return allTracks(details).some((track) =>
    (track.scan?.rawTags ?? []).some((tag) => userDataTagPattern.test(normalizedKey(tag.key))));
}

function editionMarkers(details) {
  const text = [
    ...albumValues(details, ["album"]),
    ...albumValues(details, aliases.edition),
    ...albumValues(details, ["comment", "subtitle"]),
  ].join(" ");
  return [...new Set((text.match(editionMarkerPattern) ?? []).map((value) => value.toLowerCase()))].sort();
}

function nonAudioEntries(details) {
  const trackNames = new Set([...allTracks(details), ...(details.nestedTracks ?? [])]
    .map((track) => track.name.toLowerCase()));
  return (details.entries ?? []).filter((entry) => entry.kind === "file" &&
    !audioExtensions.test(entry.name) && !trackNames.has(entry.name.toLowerCase()));
}

function uniqueCompanionReason(candidate, keeper) {
  const keeperEntries = new Map(nonAudioEntries(keeper).map((entry) => [entry.name.toLowerCase(), entry]));
  for (const entry of nonAudioEntries(candidate)) {
    const other = keeperEntries.get(entry.name.toLowerCase());
    if (!other || !entry.sha256 || !other.sha256 || entry.sha256 !== other.sha256) {
      return `Candidate has a unique or unverified companion file: ${entry.name}`;
    }
  }
  const candidateNested = (candidate.nestedTracks ?? []).map((track) => track.name.toLowerCase()).sort();
  const keeperNested = (keeper.nestedTracks ?? []).map((track) => track.name.toLowerCase()).sort();
  if (candidateNested.some((name) => !keeperNested.includes(name))) {
    return "Candidate has nested CD/bonus tracks not present in the proposed kept album";
  }
  return null;
}

function groupGuardReasons(group, detailsByPath, profile) {
  const reasons = [];
  const albumPaths = group.albums;
  const expectedPairs = albumPaths.length * (albumPaths.length - 1) / 2;
  if (group.pairs.length !== expectedPairs) reasons.push("Not every album has a direct match to every other album");
  const floor = profile.confidenceFloor === "exact" ? 4 : 3;
  const confidenceRank = { exact: 4, strong: 3, probable: 2, partial: 1 };
  for (const pair of group.pairs) {
    if ((confidenceRank[String(pair.confidence).toLowerCase()] ?? 0) < floor) {
      reasons.push(`Match confidence is below the ${profile.confidenceFloor} threshold`);
      break;
    }
    const left = detailsByPath.get(pair.album1);
    const right = detailsByPath.get(pair.album2);
    const leftTracks = allTracks(left);
    const rightTracks = allTracks(right);
    if (!left || !right || !Array.isArray(pair.trackPairs) ||
        pair.trackPairs.length !== leftTracks.length || pair.trackPairs.length !== rightTracks.length ||
        (pair.unmatchedTracks?.length ?? 0) > 0) {
      reasons.push("Matched track coverage is incomplete or unavailable");
      break;
    }
    if (left.currentTrackCount !== leftTracks.length || right.currentTrackCount !== rightTracks.length ||
        [...leftTracks, ...rightTracks].some((track) => track.status !== "readable" || !track.current)) {
      reasons.push("A track is missing, changed, unreadable, or not fully inventoried");
      break;
    }
    if ([left, right].some((details) => (details.entries ?? []).some((entry) => entry.kind === "link"))) {
      reasons.push("A folder contains links that could refer to shared files");
      break;
    }
    const leftByPath = new Map(leftTracks.map((track) => [track.path, track]));
    const rightByPath = new Map(rightTracks.map((track) => [track.path, track]));
    let differingAudioProfile = false;
    let editedTrack = false;
    for (const matched of pair.trackPairs) {
      const a = leftByPath.get(matched.track1)?.current;
      const b = rightByPath.get(matched.track2)?.current;
      if (!a || !b) continue;
      for (const property of ["channels", "channel layout", "sample rate", "bit depth"]) {
        const aValue = a.audio[property]?.trim().toLowerCase();
        const bValue = b.audio[property]?.trim().toLowerCase();
        if (aValue && bValue && aValue !== "unknown" && bValue !== "unknown" && aValue !== bValue) {
          differingAudioProfile = true;
          break;
        }
      }
      if (Number.isFinite(a.durationSeconds) && Number.isFinite(b.durationSeconds) &&
          Math.abs(a.durationSeconds - b.durationSeconds) > 25) editedTrack = true;
      if (differingAudioProfile) break;
    }
    if (differingAudioProfile) {
      reasons.push("Channel layout, sample rate or bit depth differs; this may be a different master");
      break;
    }
    if (editedTrack) {
      reasons.push("At least one matched track differs in duration by more than 25 seconds");
      break;
    }
    const albumNames = [albumValues(left, ["album"])[0], albumValues(right, ["album"])[0]];
    const artists = [albumValues(left, aliases.albumartist)[0] || albumValues(left, ["artist"])[0],
      albumValues(right, aliases.albumartist)[0] || albumValues(right, ["artist"])[0]];
    if (albumNames.some((value) => !value) || artists.some((value) => !value) ||
        albumNames[0] !== albumNames[1] || artists[0] !== artists[1]) {
      reasons.push("Album or artist identity is missing or differs");
      break;
    }
    const releases = [albumValues(left, aliases.releaseId), albumValues(right, aliases.releaseId)];
    if (releases.every((items) => items.length > 0) &&
        JSON.stringify(releases[0]) !== JSON.stringify(releases[1])) {
      reasons.push("MusicBrainz release IDs differ");
      break;
    }
    const dates = [albumValues(left, aliases.date), albumValues(right, aliases.date)];
    if (dates.every((items) => items.length > 0) && JSON.stringify(dates[0]) !== JSON.stringify(dates[1])) {
      reasons.push("Release dates differ");
      break;
    }
    if (JSON.stringify(editionMarkers(left)) !== JSON.stringify(editionMarkers(right))) {
      reasons.push("Edition markers differ or one album has an edition marker");
      break;
    }
    if (hasUserData(left) || hasUserData(right)) {
      reasons.push("Ratings or play-count tags may be unique to one album");
      break;
    }
  }
  return [...new Set(reasons)];
}

function scoreAlbum(details, profile) {
  const quality = allTracks(details).map((track) => scoreTrackQuality(track, profile.formatPreference));
  if (!quality.length || quality.some((item) => !item)) {
    return { score: null, qualityScore: null, tier: "Unknown", metadataScore: 0, reasons: ["Audio quality data is incomplete"] };
  }
  const weakest = quality.reduce((left, right) => left.score <= right.score ? left : right);
  const metadata = metadataScore(details, profile);
  return {
    score: weakest.score * 101 + metadata.score,
    qualityScore: weakest.score,
    tier: weakest.tier,
    metadataScore: metadata.score,
    reasons: [...new Set([weakest.reason, ...metadata.reasons])],
  };
}

export function autoSelectDuplicateAlbums(report, profile) {
  const results = report.groups.map((group, groupIndex) => {
    const detailsByPath = new Map((group.albumDetails ?? []).map((details) => [details.albumPath, details]));
    const guardReasons = groupGuardReasons(group, detailsByPath, profile);
    const decisions = {};
    for (const albumPath of group.albums) {
      const details = detailsByPath.get(albumPath);
      if (!details) {
        decisions[albumPath] = {
          action: "review", score: null, qualityScore: null, tier: "Unknown", metadataScore: 0,
          reasons: ["Album details are unavailable in this report"],
        };
        continue;
      }
      if (guardReasons.length) {
        decisions[albumPath] = {
          action: "review", score: null, qualityScore: null, tier: "Unknown", metadataScore: 0,
          reasons: guardReasons,
        };
        continue;
      }
      const protectedPath = protectedByRoot(albumPath, profile.protectedRoots);
      const score = scoreAlbum(details, profile);
      decisions[albumPath] = {
        action: protectedPath ? "keep" : "review",
        ...score,
        reasons: protectedPath ? ["Protected by this profile", ...score.reasons] : score.reasons,
      };
    }

    if (!guardReasons.length && group.albums.every((album) => decisions[album]?.score !== null)) {
      const protectedAlbums = group.albums.filter((album) =>
        protectedByRoot(album, profile.protectedRoots));
      const ranked = [...group.albums].sort((left, right) =>
        decisions[right].score - decisions[left].score || left.localeCompare(right));
      const keeper = protectedAlbums.length === 1 ? protectedAlbums[0]
        : protectedAlbums.length > 1 ? null : ranked[0];
      if (!keeper) {
        for (const album of group.albums) {
          decisions[album] = { ...decisions[album], action: "review", reasons: ["Multiple protected albums; review manually"] };
        }
      } else {
        decisions[keeper] = {
          ...decisions[keeper], action: "keep",
          reasons: protectedAlbums.length ? ["Protected root keeps this album", ...decisions[keeper].reasons]
            : ["Highest eligible score in this group", ...decisions[keeper].reasons],
        };
        for (const album of group.albums) {
          if (album === keeper) continue;
          const gap = decisions[keeper].score - decisions[album].score;
          const companionReason = uniqueCompanionReason(detailsByPath.get(album), detailsByPath.get(keeper));
          if (gap >= profile.scoreMargin && !companionReason) {
            decisions[album] = {
              ...decisions[album], action: "remove",
              reasons: [`Kept album has a ${gap}-point lead (minimum ${profile.scoreMargin})`, ...decisions[album].reasons],
            };
          } else {
            decisions[album] = {
              ...decisions[album], action: "review",
              reasons: [companionReason ?? `Score gap ${gap} is below the ${profile.scoreMargin}-point margin`, ...decisions[album].reasons],
            };
          }
        }
      }
    }
    const actions = Object.values(decisions).map((decision) => decision.action);
    return {
      groupIndex,
      status: actions.includes("remove") ? actions.includes("review") ? "partially decided" : "auto-decided" : "needs review",
      reasons: guardReasons,
      decisions,
    };
  });
  const selectedAlbums = results.flatMap((result) =>
    Object.entries(result.decisions).filter(([, decision]) => decision.action === "remove").map(([album]) => album));
  return {
    profileId: profile.id,
    selectedAlbums,
    groups: results,
    autoDecidedGroups: results.filter((result) => result.status === "auto-decided").length,
    reviewGroups: results.filter((result) => result.status !== "auto-decided").length,
  };
}

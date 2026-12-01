import { Fragment, useId, useMemo, useState } from "react";
import type {
  DuplicateAlbumDetails, DuplicateReport, DuplicateReviewGroup, DuplicateTrackDetails,
} from "@audio-library/worker-client";
import type { DuplicateAlbumDecision, DuplicateAutoSelection, DuplicateSelectionProfile } from "./duplicateAutoSelect.mjs";
import { canSelectAlbum, removedDuplicatesFolder, selectedAlbumsInGroup } from "./duplicateReview.mjs";
import { HelpTip } from "./HelpTip";
import {
  companionRows, formatBytes, formatDuration, leafName, missingCommonTags, pairedTrackRows,
  nestedTrackRows, pairDifferenceDetails, summarizeAlbum, tagValue, trackComparisonRows, visibleText,
} from "./duplicateComparison.mjs";

interface Props {
  report: DuplicateReport;
  selected: string[];
  moved: string[];
  autoSelected: string[];
  manuallyChanged: string[];
  selection: DuplicateAutoSelection | null;
  profiles: DuplicateSelectionProfile[];
  activeProfileId: string;
  isRunning: boolean;
  outputDirectory: string;
  onSelect(group: DuplicateReviewGroup, album: string, checked: boolean): void;
  onOpen(albums: string[]): Promise<void>;
  onMove(albums: string[], groupNumber?: number): Promise<void>;
  onProfileChange(profileId: string): void;
  onApplyAutoSelection(): void;
  onClearAutoSelection(): void;
  onResetGroup(groupIndex: number): void;
}

const directMatchHelp = "A direct match is one pair of albums the toolkit matched to each other. " +
  "Other albums can belong to the same group through a shared match. This counts pairs, not albums selected to move.";

function TrackCell({ track, modifiedUtc }: { track: DuplicateTrackDetails | null; modifiedUtc: string | null }) {
  if (!track) return <span className="comparison-unavailable">No paired track</span>;
  const missing = missingCommonTags(track);
  return (
    <div className="comparison-file" title={track.path}>
      <strong>{track.name}</strong>
      <span>{tagValue(track, ["title"]) || "Title not available"}</span>
      <small>
        {track.current
          ? `${formatDuration(track.current.durationSeconds)} / ${formatBytes(track.current.sizeBytes)} / ` +
            `${track.current.audio.codec ?? "Codec unknown"}`
          : "Missing from folder"}
      </small>
      <small>Modified: {modifiedUtc ?? "Unknown"}</small>
      {track.status === "changed" && <small className="comparison-warning">Changed since scan; rescan needed</small>}
      {missing.length > 0 && <small className="comparison-warning">Missing: {missing.join(", ")}</small>}
    </div>
  );
}

function TrackComparison({ left, right }: {
  left: DuplicateTrackDetails | null; right: DuplicateTrackDetails | null;
}) {
  const [expanded, setExpanded] = useState(false);
  const [differencesOnly, setDifferencesOnly] = useState(true);
  const rows = useMemo(() => trackComparisonRows(left, right), [left, right]);
  const differences = rows.filter((row) => row.status === "different" || row.status === "missing").length;
  const unknowns = rows.filter((row) => row.status === "unknown").length;
  const visible = rows.filter((row) => !differencesOnly || row.status !== "equal");
  const sections = [...new Set(visible.map((row) => row.section))];
  return (
    <details className="track-comparison" open={expanded} onToggle={(event) => setExpanded(event.currentTarget.open)}>
      <summary>
        Compare track details{" "}
        <span className="comparison-count">{differences} different/missing fields{unknowns > 0 ? `; ${unknowns} unknown` : ""}</span>
      </summary>
      {expanded && (
        <div className="track-comparison-body">
          <label className="comparison-filter">
            <input type="checkbox" checked={differencesOnly}
              onChange={(event) => setDifferencesOnly(event.target.checked)} />
            Differences and unknowns only
          </label>
          <p className="comparison-note">
            Current tags and audio properties were read during Find. Native tag frames/encodings, artwork descriptors,
            hashes and findings are from the scan, not reverified. Equal artwork descriptors do not prove equal images.
          </p>
          {(!left?.current || !right?.current) && (
            <p className="comparison-warning">Current metadata is unavailable on one side; absence is not proof of missing tags.</p>
          )}
          {(!left?.scan || !right?.scan) && (
            <p className="comparison-note">Scan inventory is unavailable on one side (for example a legacy catalog).</p>
          )}
          {sections.length === 0 ? <p className="comparison-note">No differences among the reported fields. This is not a byte-for-byte verification.</p> : (
            <div className="comparison-scroll">
              <table className="comparison-facts">
                <thead><tr><th scope="col">Property / tag</th><th scope="col">Left album</th><th scope="col">Right album</th></tr></thead>
                {sections.map((section) => (
                  <tbody key={section}>
                    <tr className="comparison-section"><th colSpan={3} scope="colgroup">{section}</th></tr>
                    {visible.filter((row) => row.section === section).map((row) => (
                      <tr className={`comparison-${row.status}`} key={row.key}>
                        <th scope="row">{row.label}<small>{row.status === "missing" ? "Not reported on one side" : row.status}</small></th>
                        <td>{row.left === null ? <span className="comparison-unavailable">Not reported</span> : visibleText(row.left)}</td>
                        <td>{row.right === null ? <span className="comparison-unavailable">Not reported</span> : visibleText(row.right)}</td>
                      </tr>
                    ))}
                  </tbody>
                ))}
              </table>
            </div>
          )}
        </div>
      )}
    </details>
  );
}

function FolderComparison({ group }: { group: DuplicateReviewGroup }) {
  const [pairIndex, setPairIndex] = useState(0);
  const selectedPairIndex = Math.min(pairIndex, Math.max(0, group.pairs.length - 1));
  const pair = group.pairs[selectedPairIndex];
  const left = group.albumDetails?.find((album) => album.albumPath === pair?.album1);
  const right = group.albumDetails?.find((album) => album.albumPath === pair?.album2);
  const rows = useMemo(() => pair ? pairedTrackRows(left, right, pair) : [], [left, right, pair]);
  const nested = useMemo(() => nestedTrackRows(left, right), [left, right]);
  const companions = useMemo(() => companionRows(left, right), [left, right]);
  const leftModified = useMemo(() => new Map(left?.entries.map((entry) => [entry.name, entry.modifiedUtc])), [left]);
  const rightModified = useMemo(() => new Map(right?.entries.map((entry) => [entry.name, entry.modifiedUtc])), [right]);
  if (!pair) return <p className="comparison-note">No direct match was reported for this group.</p>;
  return (
    <div className="folder-comparison">
      <div className="comparison-toolbar">
        <label className="field">
          <span>Compare a direct match</span>
          <select value={selectedPairIndex} onChange={(event) => setPairIndex(Number(event.target.value))}>
            {group.pairs.map((item, index) => (
              <option value={index} key={`${item.album1}-${item.album2}`}>
                Album {group.albums.indexOf(item.album1) + 1} vs Album {group.albums.indexOf(item.album2) + 1} ({item.confidence})
              </option>
            ))}
          </select>
        </label>
        <p className="comparison-note">
          {pair.evidence.join("; ")}. Tracks are aligned by the matcher, not filename order.
          Albums in a group are not necessarily all direct matches.
        </p>
      </div>
      {!left || !right ? (
        <p className="inline-message">
          Detailed comparison is unavailable for this pair in this report. Choose another pair or update the toolkit
          and run Find duplicates again. Older reports still support album selection and folder opening.
        </p>
      ) : (
      <>
      <p className="comparison-note">
        Snapshot at Find time, not a live folder browser. Higher resolution or bitrate is not proof of better source quality.
        {left.recursive && right.recursive
          ? " All nested folders are included; links are listed but never followed. Companion files are compared by SHA-256."
          : " This older report has only immediate folder contents. Run Find duplicates again to include nested folders."}
        {" "}Nested CD/bonus tracks are shown by relative path, separately from matcher evidence; they do not change duplicate confidence.
      </p>
      <div className="comparison-scroll" tabIndex={0} role="region" aria-label="Side-by-side album files">
        <table className="comparison-files">
          <thead>
            <tr>{[left, right].map((album) => (
              <th scope="col" key={album.albumPath}>
                Album {group.albums.indexOf(album.albumPath) + 1}
                <strong>{leafName(album.albumPath)}</strong>
                <small>{album.albumPath}</small>
              </th>
            ))}</tr>
          </thead>
          <tbody>
            {[...rows, ...nested].map((row) => (
              <Fragment key={`${row.left?.path ?? ""}|${row.right?.path ?? ""}`}>
                <tr className={row.method === "Unpaired" ? "comparison-unpaired" : ""}>
                  <td><TrackCell track={row.left}
                    modifiedUtc={leftModified.get(row.left?.name ?? "") ?? null} /></td>
                  <td><TrackCell track={row.right}
                    modifiedUtc={rightModified.get(row.right?.name ?? "") ?? null} /></td>
                </tr>
                <tr className="comparison-track-detail">
                  <td colSpan={2}>
                    <div className="comparison-method">Pairing: {row.method}</div>
                    <TrackComparison left={row.left} right={row.right} />
                  </td>
                </tr>
              </Fragment>
            ))}
          </tbody>
        </table>
      </div>
      <details className="comparison-companions">
        <summary>Artwork & other folder entries <span className="comparison-count">{companions.length} relative paths</span></summary>
        <div className="comparison-scroll">
          <table className="comparison-files">
            <thead><tr><th scope="col">Left folder</th><th scope="col">Right folder</th></tr></thead>
            <tbody>{companions.map((row) => (
              <tr className={`comparison-${row.status}`} key={row.name}>{[row.left, row.right].map((entry, index) => (
                <td key={index}>{entry ? (
                  <div className="comparison-file">
                    <strong>{entry.name}</strong>
                    <span>{entry.kind === "directory" ? "Folder" : entry.kind}; {row.status === "equal"
                      ? "Same file content (SHA-256)" : row.status === "different" ? "Different content or entry type"
                      : row.status === "missing" ? "Path only in this album" : "Content not verified"}</span>
                    <small>{formatBytes(entry.sizeBytes)}{entry.modifiedUtc ? ` / ${entry.modifiedUtc}` : ""}</small>
                    {entry.sha256 && <small>SHA-256: {entry.sha256}</small>}
                    {entry.kind === "file" && /\.(flac|mp3|wav|m4a|ape|wv|aiff?|ogg|opus|dsf|dff)$/i.test(entry.name) &&
                      <small className="comparison-warning">Not in the compared track list; rescan to include new audio</small>}
                  </div>
                ) : <span className="comparison-unavailable">Not present</span>}</td>
              ))}</tr>
            ))}</tbody>
          </table>
        </div>
      </details>
      </>
      )}
    </div>
  );
}

function AlbumOverview({ details }: { details: DuplicateAlbumDetails }) {
  const overview = useMemo(() => summarizeAlbum(details), [details]);
  return (
    <div className="duplicate-album-overview">
      <strong>{overview.title}</strong>
      <span>{overview.artist} / {overview.date}</span>
      <span>{overview.formats}</span>
      <small>{overview.readable}/{details.tracks.length} scanned tracks readable; {formatDuration(overview.durationSeconds)}; {formatBytes(overview.sizeBytes)} over readable tracks</small>
      <small>Artwork (scan): {overview.artwork}</small>
      <small>Integrity (scan): {overview.integrity.replaceAll("_", " ")}; {overview.findings} finding(s)</small>
      {details.recursive && <small>{details.nestedTracks?.length ?? 0} nested CD/bonus tracks; {details.entries.length} entries across all folders</small>}
      {(overview.missing > 0 || overview.changed > 0 || overview.added > 0) && (
        <small className="comparison-warning">{overview.missing} missing / {overview.changed} changed / {overview.added} added, not compared. Rescan before deciding.</small>
      )}
      {overview.missingTags > 0 && <small className="comparison-warning">{overview.missingTags} track(s) missing common tags</small>}
    </div>
  );
}

function AutoDecision({ decision, manuallyChanged, selected }: {
  decision: DuplicateAlbumDecision | undefined; manuallyChanged: boolean; selected: boolean;
}) {
  if (!decision && !manuallyChanged) return null;
  const action = manuallyChanged ? selected ? "Manual selection" : "Manually kept"
    : decision?.action === "remove" ? selected ? "Auto-selected to move" : "Auto-suggested candidate"
      : decision?.action === "keep" ? "Suggested to keep" : "Needs review";
  return (
    <details className={`auto-decision ${manuallyChanged ? "decision-manual" : `decision-${decision?.action ?? "review"}`}`}>
      <summary>{action}</summary>
      {decision && (
        <div className="auto-decision-detail">
          <strong>{decision.tier}{decision.score === null ? "" : ` · metadata ${decision.metadataScore}/100`}</strong>
          <ul>{decision.reasons.map((reason, index) => <li key={`${index}-${reason}`}>{reason}</li>)}</ul>
        </div>
      )}
    </details>
  );
}

function PairDifferences({ group, pair }: { group: DuplicateReviewGroup; pair: DuplicateReviewGroup["pairs"][number] }) {
  const left = group.albumDetails?.find((album) => album.albumPath === pair.album1);
  const right = group.albumDetails?.find((album) => album.albumPath === pair.album2);
  const differences = pairDifferenceDetails(left, right, pair);
  if (!differences.available) {
    return <p className="comparison-note">This report has no detailed album snapshot to compare.</p>;
  }
  const hasDifferences = differences.trackDifferences.length || differences.unmatchedTracks.length ||
    differences.companionDifferences.length || differences.nestedDifferences.length ||
    differences.unmatchedNestedTracks.length;
  const hasUnknown = differences.unknownTrackFacts.length || differences.unknownCompanions.length ||
    differences.unknownNestedFacts.length;
  const factList = (items: typeof differences.trackDifferences) => (
    <ul className="pair-difference-list">
      {items.map((item, index) => (
        <li key={`${item.track}-${item.label}-${index}`}>
          <strong>{item.track}</strong> — {item.label}:{" "}
          <span>Album {group.albums.indexOf(pair.album1) + 1}: {item.left ?? "Not reported"}</span>
          {" / "}
          <span>Album {group.albums.indexOf(pair.album2) + 1}: {item.right ?? "Not reported"}</span>
        </li>
      ))}
    </ul>
  );
  const companionList = (items: typeof differences.companionDifferences) => (
    <ul className="pair-difference-list">
      {items.map((item) => (
        <li key={item.name}>
          <strong>{item.name}</strong>: {item.status === "missing" ? "Present in one album only"
            : item.status === "unknown" ? "Content not verified" : "Different entry type or file content"}
          {" — Album "}{group.albums.indexOf(pair.album1) + 1}: {item.left ?? "Not present"}
          {" / Album "}{group.albums.indexOf(pair.album2) + 1}: {item.right ?? "Not present"}
        </li>
      ))}
    </ul>
  );
  return (
    <div className="pair-difference-review">
      <p className="comparison-note">
        Matcher evidence explains why these albums were paired. The comparisons below come from the report snapshot;
        differences do not by themselves change the match result or prove which copy is better.
      </p>
      {hasDifferences ? (
        <section>
          <strong>Differences found</strong>
          {differences.trackDifferences.length > 0 && (
            <div><small>Matched-track tags and audio</small>{factList(differences.trackDifferences)}</div>
          )}
          {differences.unmatchedTracks.length > 0 && (
            <div><small>Unpaired tracks</small><ul className="pair-difference-list">
              {differences.unmatchedTracks.map((item) => <li key={`${item.album}-${item.name}`}>
                Album {group.albums.indexOf(item.album === "Album 1" ? pair.album1 : pair.album2) + 1}: {item.name}
              </li>)}
            </ul></div>
          )}
          {differences.companionDifferences.length > 0 && (
            <div><small>Artwork and other files</small>{companionList(differences.companionDifferences)}</div>
          )}
          {differences.nestedDifferences.length > 0 && (
            <div><small>Nested tracks at the same relative path (not matcher evidence)</small>{factList(differences.nestedDifferences)}</div>
          )}
          {differences.unmatchedNestedTracks.length > 0 && (
            <div><small>Nested tracks present in one album only (not matcher evidence)</small>
              <ul className="pair-difference-list">{differences.unmatchedNestedTracks.map((item) => (
                <li key={`${item.album}-${item.name}`}>Album {group.albums.indexOf(item.album === "Album 1" ? pair.album1 : pair.album2) + 1}: {item.name}</li>
              ))}</ul>
            </div>
          )}
        </section>
      ) : <p className="comparison-note">No differences found in the fields available in this report.</p>}
      {hasUnknown && (
        <details className="pair-unknown-details">
          <summary>Unknown or unverified fields</summary>
          {differences.unknownTrackFacts.length > 0 && (
            <div><small>Matched-track data</small>{factList(differences.unknownTrackFacts)}</div>
          )}
          {differences.unknownCompanions.length > 0 && (
            <div><small>Other files</small>{companionList(differences.unknownCompanions)}</div>
          )}
          {differences.unknownNestedFacts.length > 0 && (
            <div><small>Nested-track data</small>{factList(differences.unknownNestedFacts)}</div>
          )}
        </details>
      )}
    </div>
  );
}

function DuplicateGroup({ group, number, ...props }: Omit<Props, "report"> & {
  group: DuplicateReviewGroup; number: number;
}) {
  const [expanded, setExpanded] = useState(false);
  const [compareExpanded, setCompareExpanded] = useState(false);
  const selected = selectedAlbumsInGroup(group, props.selected, props.moved);
  const movedCount = group.albums.filter((album) => props.moved.includes(album)).length;
  const firstDetails = group.albumDetails?.[0];
  const title = firstDetails ? summarizeAlbum(firstDetails).title : leafName(group.albums[0] ?? "");
  const decisionGroup = props.selection?.groups[number - 1];
  const helpId = useId();
  const autoCount = selected.filter((album) => props.autoSelected.includes(album)).length;
  const manualCount = selected.length - autoCount;
  const reviewItems = Object.values(decisionGroup?.decisions ?? {}).filter((item) => item.action === "review");
  const reviewReason = decisionGroup?.reasons[0] ??
    (reviewItems.find((item) => item.score === null) ?? reviewItems[0])?.reasons[0];
  return (
    <details className="duplicate-group" open={expanded} onToggle={(event) => setExpanded(event.currentTarget.open)}>
      <summary className="duplicate-group-summary">
        <span className="duplicate-group-heading">
          <span>
            <strong>Group {number}: {title}</strong>
            <small className="duplicate-match-count">{group.albums.length} albums /{" "}
              <span title={directMatchHelp}>{group.pairs.length} direct {group.pairs.length === 1 ? "match" : "matches"}</span>
              <HelpTip id={helpId} label="direct matches" text={directMatchHelp} />
              <span> / Confidence: {[...new Set(group.pairs.map((pair) => pair.confidence))].join(", ")}</span>
            </small>
          </span>
          <span className="duplicate-group-summary-status">
            <strong className={autoCount ? "has-auto-selection" : ""}>{autoCount} auto-selected to move</strong>
            {manualCount > 0 && <small>{manualCount} manually selected</small>}
            {movedCount > 0 ? <small>{movedCount} moved</small>
              : !decisionGroup ? <small>Auto-selection unavailable</small>
              : decisionGroup.status !== "auto-decided" && <small>Needs review</small>}
          </span>
        </span>
      </summary>
      {expanded && (
        <div className="duplicate-group-body">
          {!movedCount && reviewReason && <p className="comparison-warning">Needs review: {reviewReason}</p>}
          <div className="duplicate-group-actions">
            {decisionGroup && (
              <button className="quiet-button compact-button" type="button" disabled={props.isRunning || movedCount > 0}
                onClick={() => props.onResetGroup(number - 1)}>
                Reset this group to suggestions
              </button>
            )}
            <button className="quiet-button compact-button" type="button"
              onClick={() => void props.onOpen(group.albums.filter((album) => !props.moved.includes(album)))}>
              Open remaining folders
            </button>
            <button className="quiet-button compact-button" type="button"
              disabled={props.isRunning || selected.length === 0 || !props.outputDirectory.trim()}
              onClick={() => void props.onMove(selected, number)}>
              Move {selected.length} selected in this group
            </button>
          </div>
          <div className="duplicate-album-grid">
            {group.albums.map((album, index) => {
              const details = group.albumDetails?.find((item) => item.albumPath === album);
              const moved = props.moved.includes(album);
              const isSelected = props.selected.includes(album);
              const decision = decisionGroup?.decisions[album];
              const manuallyChanged = props.manuallyChanged.includes(album);
              return (
                <div className={`duplicate-edition${isSelected ? " is-selected" : ""}`} key={album}>
                  <label className="duplicate-album-choice">
                    <input type="checkbox" checked={isSelected}
                      disabled={props.isRunning || !canSelectAlbum(group, album, props.selected, props.moved)}
                      onChange={(event) => props.onSelect(group, album, event.target.checked)} />
                    <span>Album {index + 1}{moved ? " (moved out of library)" :
                      isSelected ? props.autoSelected.includes(album) ? " / Auto-selected to move" : " / Manually selected to move"
                      : " / Not selected to move"}</span>
                  </label>
                  <p className="duplicate-edition-path">{album}</p>
                  {!moved && <AutoDecision decision={decision} manuallyChanged={manuallyChanged} selected={isSelected} />}
                  {details ? <AlbumOverview details={details} /> :
                    <p className="comparison-note">No detailed snapshot in this report.</p>}
                  <button className="quiet-button compact-button" type="button" disabled={moved}
                    onClick={() => void props.onOpen([album])}>Open folder</button>
                </div>
              );
            })}
          </div>
          {movedCount > 0 && <p className="comparison-warning">Some albums were moved. These details show the earlier report snapshot; scan again to refresh the catalog.</p>}
          <details className="duplicate-compare-disclosure" open={compareExpanded}
            onToggle={(event) => setCompareExpanded(event.currentTarget.open)}>
            <summary>Compare files, tags & artwork <span className="comparison-count">Side by side</span></summary>
            {compareExpanded && <FolderComparison group={group} />}
          </details>
          <details className="duplicate-evidence">
            <summary>Match evidence & differences <span className="comparison-count">Why they matched and what differs</span></summary>
            <div className="duplicate-pairs">
              {group.pairs.map((pair) => (
                <div className="duplicate-pair" key={`${pair.album1}-${pair.album2}`}>
                  <strong>Album {group.albums.indexOf(pair.album1) + 1} / Album {group.albums.indexOf(pair.album2) + 1}: {pair.confidence}</strong>
                  <small>Matcher evidence</small>
                  <ul className="pair-matcher-evidence">{pair.evidence.map((item, index) => <li key={`${index}-${item}`}>{item}</li>)}</ul>
                  <PairDifferences group={group} pair={pair} />
                </div>
              ))}
            </div>
          </details>
        </div>
      )}
    </details>
  );
}

export default function DuplicateGroups(props: Props) {
  const [expanded, setExpanded] = useState(true);
  const [filter, setFilter] = useState("all");
  const visibleGroups = props.report.groups
    .map((group, index) => ({ group, index }))
    .filter(({ group, index }) => {
      const decision = props.selection?.groups[index];
      if (filter === "needs-review") return !!decision && decision.status !== "auto-decided";
      if (filter === "auto-decided") return decision?.status === "auto-decided";
      if (filter === "changed-by-me") return group.albums.some((album) => props.manuallyChanged.includes(album));
      return true;
    });
  const profile = props.profiles.find((item) => item.id === props.activeProfileId);
  const appliedProfile = props.profiles.find((item) => item.id === props.selection?.profileId);
  return (
    <section className="tag-resolution duplicate-review">
      <details open={expanded} onToggle={(event) => setExpanded(event.currentTarget.open)}>
        <summary className="duplicate-review-summary">
          <h3>Duplicate groups</h3>{" "}
          <span>{props.report.groups.length} groups / {props.report.statistics.pairsReported ?? 0} matching pairs</span>
          {props.selection && <span>{props.autoSelected.length} auto-selected to move</span>}
          {props.selected.length > props.autoSelected.length &&
            <span>{props.selected.length - props.autoSelected.length} manually selected</span>}
        </summary>
        {expanded && (
          <>
            <p className="comparison-note">
              Review the suggestions, compare editions and change any checkboxes before moving. Suggestions only
              pre-check albums; each move still needs your confirmation, and at least one album stays in every group.
            </p>
            {props.selection ? (
              <section className="auto-selection-banner" aria-label="Automatic duplicate selection">
                <div>
                  <strong>Auto-selection{appliedProfile ? `: ${appliedProfile.name}` : ""}</strong>
                  <p aria-live="polite">
                    {props.autoSelected.length} {props.autoSelected.length === 1 ? "album" : "albums"} currently
                    {" "}auto-selected to move. Expand a group to review its checkboxes and reasons.
                  </p>
                </div>
                <label className="field auto-profile-picker">
                  <span>Selection profile</span>
                  <select value={props.activeProfileId} onChange={(event) => props.onProfileChange(event.target.value)}>
                    {props.profiles.map((item) => <option value={item.id} key={item.id}>{item.name}</option>)}
                  </select>
                </label>
                <div className="auto-selection-actions">
                  <button className="quiet-button compact-button" type="button"
                    disabled={props.isRunning || !profile} onClick={props.onApplyAutoSelection}>
                    Apply profile
                  </button>
                  <button className="quiet-button compact-button" type="button"
                    disabled={props.isRunning || props.autoSelected.length === 0} onClick={props.onClearAutoSelection}>
                    Clear auto-selected
                  </button>
                </div>
                <small>
                  A score must clear the {profile?.scoreMargin ?? 8}-point margin. Weak matches, edition differences,
                  unique companions and incomplete scan data stay for manual review.
                </small>
              </section>
            ) : <p className="inline-message" role="status">Auto-selection unavailable: the selection profile could not
              be loaded. No albums were auto-selected. You can still select candidates manually.</p>}
            {props.report.groups.length === 0 ? <p className="inline-message">No duplicate groups were found.</p> : (
              <>
                <div className="duplicate-review-filter">
                  <label className="field">
                    <span>Show groups</span>
                    <select value={filter} onChange={(event) => setFilter(event.target.value)}>
                      <option value="all">All groups</option>
                      <option value="needs-review">Needs review</option>
                      <option value="auto-decided">Auto-decided</option>
                      <option value="changed-by-me">Changed by me</option>
                    </select>
                  </label>
                </div>
                <div className="duplicate-groups">
                  {visibleGroups.map(({ group, index }) => (
                    <DuplicateGroup key={group.albums.join("\n")} {...props} group={group} number={index + 1} />
                  ))}
                  {visibleGroups.length === 0 && <p className="inline-message">No groups match this filter.</p>}
                </div>
                <div className="form-actions">
                  <button className="primary-button" type="button"
                    disabled={props.isRunning || props.selected.length === 0 || !props.outputDirectory.trim()}
                    onClick={() => void props.onMove(props.selected)}>
                    Move {props.selected.length} selected across groups
                  </button>
                  <span className="safety-note">
                    {props.outputDirectory.trim()
                      ? `Verified copies go to ${removedDuplicatesFolder(props.outputDirectory)} before originals are removed.`
                      : "Set the output directory in Settings > Library & paths to store moved albums."}
                  </span>
                </div>
              </>
            )}
          </>
        )}
      </details>
    </section>
  );
}

import { Fragment, useId, useMemo, useState } from "react";
import type {
  DuplicateAlbumDetails, DuplicateReport, DuplicateReviewGroup, DuplicateTrackDetails,
} from "@audio-library/worker-client";
import type { DuplicateAlbumDecision, DuplicateAutoSelection, DuplicateSelectionProfile } from "./duplicateAutoSelect.mjs";
import { canSelectAlbum, duplicateReviewFolder, selectedAlbumsInGroup } from "./duplicateReview.mjs";
import { DuplicateIcon } from "./DuplicateIcon";
import { HelpTip } from "./HelpTip";
import {
  companionRows, formatBytes, formatDuration, leafName, missingCommonTags, pairedTrackRows,
  nestedTrackRows, pairDifferenceDetails, summarizeAlbum, tagValue, trackComparisonRows, visibleText,
} from "./duplicateComparison.mjs";

interface Props {
  report: DuplicateReport;
  initiallyExpanded?: boolean;
  selected: string[];
  copied: string[];
  autoSelected: string[];
  manuallyChanged: string[];
  selection: DuplicateAutoSelection | null;
  profiles: DuplicateSelectionProfile[];
  activeProfileId: string;
  isRunning: boolean;
  copyUnavailableReason?: string;
  outputDirectory: string;
  onSelect(group: DuplicateReviewGroup, album: string, checked: boolean): void;
  onOpen(albums: string[]): Promise<void>;
  reportAvailable: boolean;
  onCopy(albums: string[], groupNumber?: number): Promise<void>;
  onProfileChange(profileId: string): void;
  onApplyAutoSelection(): void;
  onClearAutoSelection(): void;
  onResetGroup(groupIndex: number): void;
}

interface AlbumSets {
  selected: ReadonlySet<string>;
  copied: ReadonlySet<string>;
  autoSelected: ReadonlySet<string>;
  manuallyChanged: ReadonlySet<string>;
}

const directMatchHelp = "A direct match is one pair of albums the toolkit matched to each other. " +
  "Other albums can belong to the group through a shared match. This counts pairs, not albums selected for review. " +
  "Confidence describes the match, not the audio quality or which album to keep.";

function countLabel(count: number, singular: string, plural = `${singular}s`) {
  return `${count} ${count === 1 ? singular : plural}`;
}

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
            <div className="comparison-scroll" tabIndex={0} role="region" aria-label="Track properties and tags">
              <table className="comparison-facts">
                <thead><tr><th scope="col">Property / tag</th><th scope="col">Left album</th><th scope="col">Right album</th></tr></thead>
                {sections.map((section) => (
                  <tbody key={section}>
                    <tr className="comparison-section"><th colSpan={3} scope="rowgroup">{section}</th></tr>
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
  const pairId = useId();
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
        <div className="field">
          <div className="field-heading">
            <label htmlFor={pairId}>Album pair</label>
            <HelpTip id={`${pairId}-help`} label="track pairing" text="Only directly matched albums appear here. Tracks follow the matcher's pairings, not filename order. Nested tracks line up by relative path only and do not affect match confidence." />
          </div>
          <select id={pairId} value={selectedPairIndex} onChange={(event) => setPairIndex(Number(event.target.value))}>
            {group.pairs.map((item, index) => (
              <option value={index} key={`${item.album1}-${item.album2}`}>
                Album {group.albums.indexOf(item.album1) + 1} vs Album {group.albums.indexOf(item.album2) + 1} ({item.confidence})
              </option>
            ))}
          </select>
        </div>
        <p className="comparison-note">Folder contents at Find time, not a live view. A higher resolution or bitrate
          does not prove a better source.</p>
      </div>
      {!left || !right ? (
        <p className="inline-message">
          Detailed comparison is unavailable for this pair in this report. Choose another pair or update the toolkit
          and run Find duplicates again. Older reports still support album selection and folder opening.
        </p>
      ) : (
      <>
      <p className="comparison-note">
        {left.recursive && right.recursive
          ? "Includes nested folders. Links are not followed; companion files are compared by SHA-256."
          : "This older report has only immediate folder contents. Run Find duplicates again to include nested folders."}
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
        <div className="comparison-scroll" tabIndex={0} role="region" aria-label="Artwork and other folder entries">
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
      <dl className="edition-facts">
        <dt>Release</dt><dd>{overview.title}<br />{overview.artist} / {overview.date}</dd>
        <dt>Audio</dt><dd>{overview.formats}</dd>
        <dt>Readable tracks</dt><dd>{overview.readable} of {details.tracks.length} ({formatDuration(overview.durationSeconds)}, {formatBytes(overview.sizeBytes)})</dd>
        <dt>Artwork at scan</dt><dd>{overview.artwork}</dd>
        <dt>Integrity at scan</dt><dd>{overview.integrity.replaceAll("_", " ")}; {countLabel(overview.findings, "finding")}</dd>
        {details.recursive && <><dt>Folder contents</dt><dd>{countLabel(details.nestedTracks?.length ?? 0, "nested track")}; {countLabel(details.entries.length, "entry", "entries")} in total</dd></>}
      </dl>
      {(overview.missing > 0 || overview.changed > 0 || overview.added > 0) && (
        <small className="comparison-warning">{overview.missing} missing / {overview.changed} changed / {overview.added} added, not compared. Rescan before deciding.</small>
      )}
      {overview.missingTags > 0 && <small className="comparison-warning">{overview.missingTags} track(s) missing common tags</small>}
    </div>
  );
}

function AutoDecision({ decision }: { decision: DuplicateAlbumDecision }) {
  return (
    <details className="auto-decision">
      <summary>{decision.action === "review" ? "Why this needs review" :
        decision.action === "keep" ? "Why the profile suggests keeping this copy" : "Why the profile suggests copying this for review"}</summary>
      <div className="auto-decision-detail">
        <strong>{decision.tier}{decision.score === null ? "" : ` · metadata ${decision.metadataScore}/100`}</strong>
        <ul>{decision.reasons.map((reason, index) => <li key={`${index}-${reason}`}>{reason}</li>)}</ul>
      </div>
    </details>
  );
}

function PairDifferences({ group, pair }: { group: DuplicateReviewGroup; pair: DuplicateReviewGroup["pairs"][number] }) {
  const left = group.albumDetails?.find((album) => album.albumPath === pair.album1);
  const right = group.albumDetails?.find((album) => album.albumPath === pair.album2);
  const [unknownExpanded, setUnknownExpanded] = useState(false);
  const differences = useMemo(() => pairDifferenceDetails(left, right, pair), [left, right, pair]);
  if (!differences.available) {
    return <p className="comparison-note">This report has no detailed album snapshot to compare.</p>;
  }
  const hasDifferences = differences.trackDifferences.length || differences.unmatchedTracks.length ||
    differences.companionDifferences.length || differences.nestedDifferences.length ||
    differences.unmatchedNestedTracks.length;
  const hasUnknown = differences.unknownTrackFacts.length + differences.unknownCompanions.length +
    differences.unknownNestedFacts.length > 0;
  const album1 = `Album ${group.albums.indexOf(pair.album1) + 1}`;
  const album2 = `Album ${group.albums.indexOf(pair.album2) + 1}`;
  const factTable = (caption: string, items: typeof differences.trackDifferences) => {
    if (!items.length) return null;
    const tracks = new Map<string, typeof items>();
    for (const item of items) {
      const rows = tracks.get(item.track);
      if (rows) rows.push(item);
      else tracks.set(item.track, [item]);
    }
    return (
      <div className="comparison-scroll" tabIndex={0} role="region" aria-label={caption}>
        <table className="comparison-facts pair-facts">
          <caption>{caption}</caption>
          <thead><tr><th scope="col">Property</th><th scope="col">{album1}</th><th scope="col">{album2}</th></tr></thead>
          {[...tracks].map(([track, rows]) => <tbody key={track}>
            <tr className="comparison-section"><th colSpan={3} scope="rowgroup">{track}</th></tr>
            {rows.map((row) => <tr key={row.label}>
              <th scope="row">{row.label}</th>
              {[row.left, row.right].map((value, i) => <td key={i}>
                {value === null ? <span className="comparison-unavailable">Not reported</span> : visibleText(value) || "(empty)"}
              </td>)}
            </tr>)}
          </tbody>)}
        </table>
      </div>
    );
  };
  const companionList = (items: typeof differences.companionDifferences) => (
    <ul className="pair-difference-list">
      {items.map((item) => (
        <li key={item.name}>
          <strong>{item.name}</strong>: {item.status === "missing" ? "Present in one album only"
            : item.status === "unknown" ? "Content not verified" : "Different entry type or file content"}
          {" — "}{album1}: {item.left ?? "Not present"} / {album2}: {item.right ?? "Not present"}
        </li>
      ))}
    </ul>
  );
  return (
    <div className="pair-difference-review">
      {hasDifferences ? (
        <section>
          <strong>Differences found</strong>
          {factTable("Matched-track tags and audio", differences.trackDifferences)}
          {differences.unmatchedTracks.length > 0 && (
            <div><small>Unpaired tracks</small><ul className="pair-difference-list">
              {differences.unmatchedTracks.map((item) => <li key={`${item.album}-${item.name}`}>
                {item.album === "Album 1" ? album1 : album2}: {item.name}
              </li>)}
            </ul></div>
          )}
          {differences.companionDifferences.length > 0 && (
            <div><small>Artwork and other files</small>{companionList(differences.companionDifferences)}</div>
          )}
          {factTable("Nested tracks at the same relative path (not matcher evidence)", differences.nestedDifferences)}
          {differences.unmatchedNestedTracks.length > 0 && (
            <div><small>Nested tracks present in one album only (not matcher evidence)</small>
              <ul className="pair-difference-list">{differences.unmatchedNestedTracks.map((item) => (
                <li key={`${item.album}-${item.name}`}>{item.album === "Album 1" ? album1 : album2}: {item.name}</li>
              ))}</ul>
            </div>
          )}
        </section>
      ) : <p className="comparison-note">No differences found in the fields available in this report.</p>}
      {hasUnknown && (
        <details className="pair-unknown-details" open={unknownExpanded}
          onToggle={(event) => setUnknownExpanded(event.currentTarget.open)}>
          <summary>Unknown or unverified fields</summary>
          {unknownExpanded && <>
            <p className="comparison-note">The report lacks comparable data on one or both sides. These fields are neither confirmed matches nor confirmed differences.</p>
            {factTable("Unverified matched-track data", differences.unknownTrackFacts)}
            {differences.unknownCompanions.length > 0 && (
              <div><small>Other files</small>{companionList(differences.unknownCompanions)}</div>
            )}
            {factTable("Unverified nested-track data", differences.unknownNestedFacts)}
          </>}
        </details>
      )}
    </div>
  );
}

function DuplicateGroup({ group, number, matchHelpId, sets, hidden, ...props }: Omit<Props, "report"> & {
  group: DuplicateReviewGroup; number: number; matchHelpId: string; sets: AlbumSets; hidden: boolean;
}) {
  const [expanded, setExpanded] = useState(false);
  const [compareExpanded, setCompareExpanded] = useState(false);
  const [evidenceExpanded, setEvidenceExpanded] = useState(false);
  const selected = selectedAlbumsInGroup(group, sets.selected);
  const copiedCount = group.albums.filter((album) => sets.copied.has(album)).length;
  const firstDetails = group.albumDetails?.[0];
  // A collapsed heading needs only the title, not a full inventory/quality summary for every track.
  const title = useMemo(() => firstDetails
    ? [...new Set(firstDetails.tracks.map((track) => tagValue(track, ["album"])).filter(Boolean))].join(" / ") ||
      leafName(firstDetails.albumPath)
    : leafName(group.albums[0] ?? ""),
    [firstDetails, group]);
  const decisionGroup = props.selection?.groups[number - 1];
  const groupId = useId();
  const autoCount = selected.filter((album) => sets.autoSelected.has(album)).length;
  const manualCount = selected.length - autoCount;
  const reviewItems = Object.values(decisionGroup?.decisions ?? {}).filter((item) => item.action === "review");
  const reviewReason = decisionGroup?.reasons[0] ??
    (reviewItems.find((item) => item.score === null) ?? reviewItems[0])?.reasons[0];
  return (
    <details className="duplicate-group" hidden={hidden} open={expanded}
      onToggle={(event) => setExpanded(event.currentTarget.open)}>
      <summary className="duplicate-group-summary" aria-describedby={matchHelpId}>
        <span className="duplicate-group-heading">
          <span>
            <strong><span className="group-number">Group {number}</span> {title}</strong>
            <small className="duplicate-match-count">
              <span>{countLabel(group.albums.length, "album")}</span>
              <span title={directMatchHelp}>{countLabel(group.pairs.length, "direct match", "direct matches")}</span>
              {group.pairs.length > 0 && <span>Confidence: {[...new Set(group.pairs.map((pair) => pair.confidence))].join(", ")}</span>}
            </small>
          </span>
          <span className="duplicate-group-summary-status">
            {copiedCount > 0 ? <strong>{copiedCount} copied for review</strong>
              : !decisionGroup ? <strong>Auto-selection unavailable</strong>
              : decisionGroup.status !== "auto-decided" && <strong>Needs review</strong>}
            {autoCount > 0 && <strong className="has-selection">{autoCount} auto-selected for review</strong>}
            {manualCount > 0 && <strong className="has-selection">{manualCount} manually selected</strong>}
            {autoCount === 0 && <small>0 auto-selected for review</small>}
          </span>
        </span>
      </summary>
      {expanded && (
        <div className="duplicate-group-body">
          {!copiedCount && reviewReason && <p className="comparison-warning">Needs review: {reviewReason}</p>}
          {copiedCount > 0 && <p className="comparison-note">{copiedCount} album(s) were copied for review. Source albums remain unchanged.</p>}
          <div className="duplicate-group-tools">
            <h4>Album editions</h4>
            <button className="quiet-button compact-button" type="button"
              disabled={!props.reportAvailable}
              onClick={() => void props.onOpen(group.albums)}>
              <DuplicateIcon name="folder" />Open all folders
            </button>
          </div>
          <div className="duplicate-album-grid">
            {group.albums.map((album, index) => {
              const details = group.albumDetails?.find((item) => item.albumPath === album);
              const copied = sets.copied.has(album);
              const isSelected = sets.selected.has(album);
              const decision = decisionGroup?.decisions[album];
              const manuallyChanged = sets.manuallyChanged.has(album);
              const selectable = canSelectAlbum(group, album, sets.selected);
              const editionId = `${groupId}-${index}`;
              return (
                <article className={`duplicate-edition${isSelected ? " is-selected" : ""}`} key={album}
                  aria-labelledby={`${editionId}-number ${editionId}-title`}>
                  <div className="duplicate-edition-head">
                    <span id={`${editionId}-number`}>Album {index + 1}</span>
                    <button className="quiet-button compact-button" type="button" disabled={!props.reportAvailable}
                      aria-describedby={`${editionId}-path`}
                      onClick={() => void props.onOpen([album])}><DuplicateIcon name="folder" />Open folder</button>
                  </div>
                  <h5 id={`${editionId}-title`}>{leafName(album)}</h5>
                  <p className="duplicate-edition-path" id={`${editionId}-path`}>{album}</p>
                  <label className="duplicate-album-choice">
                    <input type="checkbox" checked={isSelected} disabled={props.isRunning || !selectable}
                      aria-labelledby={`${editionId}-number ${editionId}-title ${editionId}-choice`}
                      onChange={(event) => props.onSelect(group, album, event.target.checked)} />
                    <span id={`${editionId}-choice`}>{copied ? "Copied for review" :
                      isSelected ? sets.autoSelected.has(album) ? "Auto-selected for review" : "Manually selected for review"
                      : manuallyChanged ? "Manually left for review" : selectable ? "Select for review" : "Unavailable"}</span>
                  </label>
                  {details ? <AlbumOverview details={details} /> :
                    <p className="comparison-note">No detailed snapshot in this report.</p>}
                  {decision && <AutoDecision decision={decision} />}
                </article>
              );
            })}
          </div>
          <div className="duplicate-group-actions">
            <span className="group-retained">All {countLabel(group.albums.length, "source album")} remain in the library</span>
            {decisionGroup && (
              <button className="quiet-button compact-button" type="button" disabled={props.isRunning}
                onClick={() => props.onResetGroup(number - 1)}>Reset this group to suggestions</button>
            )}
            <button className="quiet-button compact-button copy-button" type="button"
              disabled={props.isRunning || !!props.copyUnavailableReason || selected.length === 0 ||
                !props.outputDirectory.trim()}
              title={props.copyUnavailableReason}
              onClick={() => void props.onCopy(selected, number)}>
              <DuplicateIcon name="copy" />Copy {selected.length} selected for review in this group
            </button>
          </div>
          <details className="duplicate-evidence" open={evidenceExpanded}
            onToggle={(event) => setEvidenceExpanded(event.currentTarget.open)}>
            <summary><DuplicateIcon name="evidence" />Match evidence & differences</summary>
            {evidenceExpanded && <div className="duplicate-pairs">
              <p className="comparison-note">Matcher evidence explains the pairing. Differences below come from the report
                snapshot; they do not determine which copy is better.</p>
              {group.pairs.map((pair) => (
                <div className="duplicate-pair" key={`${pair.album1}-${pair.album2}`}>
                  <h5>Album {group.albums.indexOf(pair.album1) + 1} vs Album {group.albums.indexOf(pair.album2) + 1}
                    <span className="comparison-count">Confidence: {pair.confidence}</span></h5>
                  <small>Matcher evidence</small>
                  <ul className="pair-matcher-evidence">{pair.evidence.map((item, index) => <li key={`${index}-${item}`}>{item}</li>)}</ul>
                  <PairDifferences group={group} pair={pair} />
                </div>
              ))}
            </div>}
          </details>
          <details className="duplicate-compare-disclosure" open={compareExpanded}
            onToggle={(event) => setCompareExpanded(event.currentTarget.open)}>
            <summary><DuplicateIcon name="compare" />Compare files, tags & artwork <span className="comparison-count">Side by side</span></summary>
            {compareExpanded && <FolderComparison group={group} />}
          </details>
        </div>
      )}
    </details>
  );
}

export default function DuplicateGroups(props: Props) {
  const [expanded, setExpanded] = useState(props.initiallyExpanded ?? true);
  const [filter, setFilter] = useState("all");
  const profileId = useId();
  const matchHelpId = useId();
  const sets = useMemo<AlbumSets>(() => ({
    selected: new Set(props.selected),
    copied: new Set(props.copied),
    autoSelected: new Set(props.autoSelected),
    manuallyChanged: new Set(props.manuallyChanged),
  }), [props.selected, props.copied, props.autoSelected, props.manuallyChanged]);
  // Filtered-out groups stay mounted but hidden: remounting hundreds of groups on every filter change is slow,
  // and keeping them preserves which groups the reviewer expanded.
  const visible = useMemo(() => props.report.groups.map((group, index) => {
    const decision = props.selection?.groups[index];
    if (filter === "needs-review") return !!decision && decision.status !== "auto-decided";
    if (filter === "auto-decided") return decision?.status === "auto-decided";
    if (filter === "changed-by-me") return group.albums.some((album) => sets.manuallyChanged.has(album));
    return true;
  }), [props.report, props.selection, sets.manuallyChanged, filter]);
  const visibleCount = visible.filter(Boolean).length;
  const profile = props.profiles.find((item) => item.id === props.activeProfileId);
  const appliedProfile = props.profiles.find((item) => item.id === props.selection?.profileId);
  const groupCount = props.report.groups.length;
  const pairCount = props.report.statistics.pairsReported ?? props.report.groups.reduce((n, group) => n + group.pairs.length, 0);
  const manualCount = props.selected.length - props.autoSelected.length;
  return (
    <section className="duplicate-review" aria-label="Duplicate review">
      <details open={expanded} onToggle={(event) => setExpanded(event.currentTarget.open)}>
        <summary className="duplicate-review-summary">
          <h2>Duplicate groups <span>{countLabel(groupCount, "group")} / {countLabel(pairCount, "matching pair")}</span>
            <span className="review-tally">{props.selected.length} selected for review</span></h2>
        </summary>
        {expanded && (
          <>
            {props.copyUnavailableReason && <p className="comparison-warning" role="status">
              {props.copyUnavailableReason}
            </p>}
            {props.selection ? (
              <section className="auto-selection-banner" aria-label="Automatic duplicate selection">
                <div className="field auto-profile-picker">
                  <div className="field-heading">
                    <label htmlFor={profileId}>Selection profile</label>
                    <HelpTip id={`${profileId}-help`} label="selection profiles"
                      text={`A profile only suggests candidates for review; it never copies, moves or deletes albums. Each copy needs separate confirmation, and originals remain unchanged. ${profile ? `This profile requires a ${profile.scoreMargin}-point score margin. ` : ""}Weak matches, unique files and incomplete evidence stay for review. Edit the rules in Settings > Duplicate selection.`} />
                  </div>
                  <select id={profileId} aria-describedby={`${profileId}-help`} value={props.activeProfileId} onChange={(event) => props.onProfileChange(event.target.value)}>
                    {props.profiles.map((item) => <option value={item.id} key={item.id}>{item.name}</option>)}
                  </select>
                </div>
                <div className="auto-selection-actions">
                  <button className="quiet-button compact-button" type="button"
                    title="Recalculate suggested review selections using the chosen profile. Replacing manual choices requires confirmation. No albums are copied until you separately confirm a copy."
                    disabled={props.isRunning || !profile} onClick={props.onApplyAutoSelection}>
                    Apply profile
                  </button>
                  <button className="quiet-button compact-button" type="button"
                    title="Uncheck automatic suggestions while preserving your manual choices. No files are changed."
                    disabled={props.isRunning || props.autoSelected.length === 0} onClick={props.onClearAutoSelection}>
                    Clear auto-selected
                  </button>
                </div>
                <p className="selection-origin" role="status">
                  <strong>{props.autoSelected.length} auto-selected for review</strong>
                  {appliedProfile && <> by {appliedProfile.name}</>}.
                  {manualCount > 0 && <> {manualCount} manually selected.</>}
                  {profile && profile.id !== props.selection.profileId && <> Apply {profile.name} to update these suggestions.</>}
                </p>
              </section>
            ) : <p className="inline-message" role="status">Auto-selection unavailable: the selection profile
              could not be loaded. No albums were auto-selected. You can still select candidates manually.</p>}
            {groupCount === 0 ? <p className="inline-message" role="status">No duplicate groups were found in this catalog.</p> : (
              <>
                <div className="duplicate-review-filter">
                  <div className="field-heading">
                    <h3>Album matches</h3>
                    <HelpTip id={matchHelpId} label="direct matches and confidence" text={directMatchHelp} />
                  </div>
                  <div className="field">
                    <div className="field-heading">
                      <label htmlFor={`${profileId}-filter`}>Show groups</label>
                      <HelpTip id={`${profileId}-filter-help`} label="group filters"
                        text="Needs review shows groups the profile could not decide automatically. Auto-decided shows groups with suggestions; Changed by me shows manual selection edits. Filtering only hides groups: selections remain, and Copy across groups includes hidden selections." />
                    </div>
                    <select id={`${profileId}-filter`} aria-describedby={`${profileId}-filter-help`} value={filter} onChange={(event) => setFilter(event.target.value)}>
                      <option value="all">All groups</option>
                      <option value="needs-review">Needs review</option>
                      <option value="auto-decided">Auto-decided</option>
                      <option value="changed-by-me">Changed by me</option>
                    </select>
                  </div>
                </div>
                <div className="duplicate-groups">
                  {props.report.groups.map((group, index) => (
                    <DuplicateGroup key={group.albums.join("\n")} {...props} group={group} number={index + 1}
                      matchHelpId={matchHelpId} sets={sets} hidden={!visible[index]} />
                  ))}
                  {visibleCount === 0 && <p className="inline-message" role="status">No groups match this filter.</p>}
                </div>
                <div className="duplicate-copy-footer">
                  <div>
                    <h3>Copy selected albums for review</h3>
                    <p>Each copy needs confirmation. Source albums are never moved or deleted.</p>
                    {filter !== "all" && <p>Selections in groups hidden by the filter are included.</p>}
                    <p>{props.outputDirectory.trim()
                      ? <>Review copies are stored in <strong>{duplicateReviewFolder(props.outputDirectory)}</strong>.</>
                      : "Set the output directory in Settings > Library & paths to store review copies."}</p>
                  </div>
                  <button className="quiet-button copy-button" type="button"
                    disabled={props.isRunning || !!props.copyUnavailableReason ||
                      props.selected.length === 0 || !props.outputDirectory.trim()}
                    title={props.copyUnavailableReason}
                    onClick={() => void props.onCopy(props.selected)}>
                    <DuplicateIcon name="copy" />Copy {props.selected.length} selected for review across groups
                  </button>
                </div>
              </>
            )}
          </>
        )}
      </details>
    </section>
  );
}

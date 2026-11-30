import { useRef } from "react";
import type { WorkerProgressSnapshot } from "@audio-library/worker-client";
import { progressPresentation, trackProgressItem, type ProgressItemClock } from "./progressPresentation.mjs";

interface RunProgressProps {
  progress: WorkerProgressSnapshot | null;
  state: string;
  message: string;
  operation: string;
  elapsedMs: number;
  structuredAvailable: boolean | null;
}

export function RunProgress(props: RunProgressProps) {
  const itemClock = useRef<ProgressItemClock | null>(null);
  itemClock.current = trackProgressItem(itemClock.current, props.progress);
  const display = progressPresentation(
    props.progress, props.state, props.message, props.operation, props.elapsedMs, props.structuredAvailable,
    itemClock.current,
  );
  const running = props.state === "running";
  return (
    <>
      <div className="run-status-copy">
        <div className="run-progress-row" title={`${display.operation}: ${display.summary}`}>
          <strong className="progress-operation">{display.operation}</strong>
          {display.percent !== null && <span className="progress-estimate">
            {props.state === "succeeded" ? "Complete" : "Estimated"} {display.percent}%
          </span>}
          <span className="progress-summary" role="status">{display.summary}</span>
          <span className="progress-timing" title={display.eta ? `Current phase ETA ${display.eta}` : undefined}>
            {props.state !== "idle" && `Elapsed ${display.elapsed}`}
            {display.eta && <span className="phase-eta"> | Phase ETA {display.eta}</span>}
          </span>
        </div>
        <div className="run-progress-row run-progress-detail" title={display.fullDetail}
          tabIndex={0} aria-label={display.fullDetail}>
          {running && <span className="progress-activity" aria-label="Worker running" />}
          <span className={display.filename ? "progress-item-stage" : "progress-summary"}>{display.detail}</span>
          {display.itemPercent !== null && <span className="progress-item" role="progressbar"
            aria-label="Current file progress" aria-valuemin={0} aria-valuemax={100} aria-valuenow={display.itemPercent}>
            <span className="progress-item-track"><span style={{ transform: `scaleX(${display.itemPercent / 100})` }} /></span>
            <span className="progress-item-percent">{display.itemPercent}%</span>
          </span>}
          {display.filename && <span className="progress-filename">{display.filename}</span>}
        </div>
      </div>
      {running && <div className={`progress-track ${display.percent === null ? "indeterminate" : ""}`}
        role="progressbar" aria-label="Estimated overall progress" aria-valuemin={0} aria-valuemax={100}
        aria-valuenow={display.percent ?? undefined}>
        <span style={display.percent === null ? undefined : { transform: `scaleX(${display.percent / 100})` }} />
      </div>}
    </>
  );
}

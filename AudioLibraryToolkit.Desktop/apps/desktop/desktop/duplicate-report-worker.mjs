import { parentPort, workerData } from "node:worker_threads";
import { readDuplicateReport } from "./duplicate-report.mjs";

const report = await readDuplicateReport(workerData.reportPath);
// Keep the large object graph off both UI threads. Individual groups can be decoded in short renderer tasks.
parentPort.postMessage({
  status: report.status,
  statistics: report.statistics,
  ...(report.context ? { context: report.context } : {}),
  groups: report.groups.map((group) => ({ albums: group.albums, json: JSON.stringify(group) })),
});

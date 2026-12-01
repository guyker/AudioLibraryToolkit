import { readDuplicateReportTransfer } from "./duplicate-report.mjs";

// Keep one validated snapshot and send small batches across contextBridge, not one large synchronous copy.
export function createDuplicateReportReader(albumFolders) {
  let generation = 0;
  let snapshot = null;
  return {
    async load(reportPath) {
      const id = ++generation;
      const transfer = await readDuplicateReportTransfer(reportPath);
      if (id !== generation) throw new Error("The duplicate report was replaced by a newer request.");
      snapshot = { id, ...transfer };
      albumFolders.remember(transfer);
      return { id, status: transfer.status, statistics: transfer.statistics, groupCount: transfer.groups.length };
    },
    readGroups(id, offset) {
      if (!snapshot || id !== snapshot.id) {
        throw new Error("The duplicate report is no longer available. Run Find duplicates again.");
      }
      if (!Number.isSafeInteger(offset) || offset < 0 || offset >= snapshot.groups.length) {
        throw new Error("Invalid duplicate group offset.");
      }
      return snapshot.groups.slice(offset, offset + 8).map((group) => group.json);
    },
    clear() {
      generation++;
      snapshot = null;
      albumFolders.remember({ groups: [] });
    },
  };
}

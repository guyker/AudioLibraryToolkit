import { readDuplicateReportTransfer } from "./duplicate-report.mjs";

// Keep one validated snapshot and send small batches across contextBridge, not one large synchronous copy.
export function createDuplicateReportReader(albumFolders) {
  let generation = 0;
  let snapshot = null;
  let active = null;
  return {
    async load(reportPath, requestId) {
      active?.controller.abort();
      const id = ++generation;
      const controller = new AbortController();
      active = { requestId, controller };
      try {
        const transfer = await readDuplicateReportTransfer(reportPath, controller.signal);
        if (id !== generation) throw new Error("The duplicate report was replaced by a newer request.");
        snapshot = { id, ...transfer };
        albumFolders.remember(transfer);
        return {
          id, status: transfer.status, statistics: transfer.statistics, groupCount: transfer.groups.length,
          ...(transfer.context ? { context: transfer.context } : {}),
        };
      } finally {
        if (active?.controller === controller) active = null;
      }
    },
    cancel(requestId) {
      if (!active || active.requestId !== requestId) return false;
      active.controller.abort();
      active = null;
      generation++;
      return true;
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
      active?.controller.abort();
      active = null;
      generation++;
      snapshot = null;
      albumFolders.remember({ groups: [] });
    },
  };
}

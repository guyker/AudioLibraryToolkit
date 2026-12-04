export function createOperationShutdown({
  getActiveOperation,
  requestPause,
  stop,
  waitForCompletion,
  pauseTimeoutMs = 20_000,
  stopTimeoutMs = 5_000,
}) {
  let inFlight;
  return function settleActiveOperation() {
    if (inFlight) return inFlight;
    inFlight = (async () => {
      const operation = getActiveOperation();
      if (!operation) return true;
      if (operation.pausable && await requestPause(operation.requestId) &&
          await waitForCompletion(operation.requestId, pauseTimeoutMs)) return true;
      await stop(operation.requestId);
      return waitForCompletion(operation.requestId, stopTimeoutMs);
    })();
    return inFlight.finally(() => { inFlight = undefined; });
  };
}

export function guardWindowClose(window, { isBusy, settle, onCloseRequest = () => {}, onFailure }) {
  let closeAllowed = false;
  let settling = false;
  const onClose = (event) => {
    if (closeAllowed || !isBusy()) return;
    event.preventDefault();
    if (settling) return;
    settling = true;
    onCloseRequest();
    void settle().then((safe) => {
      settling = false;
      if (!safe) {
        onFailure();
        return;
      }
      closeAllowed = true;
      if (!window.isDestroyed()) window.close();
    }).catch((error) => {
      settling = false;
      onFailure(error);
    });
  };
  window.on("close", onClose);
  return () => window.removeListener("close", onClose);
}

export function installAppWindowLifecycle(app, platform, getWindowCount, createWindow) {
  const onActivate = () => {
    if (getWindowCount() === 0) createWindow();
  };
  const onWindowAllClosed = () => {
    if (platform !== "darwin") app.quit();
  };
  app.on("activate", onActivate);
  app.on("window-all-closed", onWindowAllClosed);
  return () => {
    app.removeListener("activate", onActivate);
    app.removeListener("window-all-closed", onWindowAllClosed);
  };
}

// Yield to input and paint between short batches; a promise microtask alone does not release the UI thread.
export async function mapInSlices(items, map, signal) {
  const results = [];
  let sliceStart = performance.now();
  for (let index = 0; index < items.length; index++) {
    signal?.throwIfAborted();
    results.push(map(items[index], index));
    if (performance.now() - sliceStart >= 8 && index + 1 < items.length) {
      await new Promise((resolve) => {
        if (typeof requestAnimationFrame === "function" && document.visibilityState === "visible") {
          requestAnimationFrame(() => setTimeout(resolve, 0));
        } else setTimeout(resolve, 0);
      });
      sliceStart = performance.now();
    }
  }
  signal?.throwIfAborted();
  return results;
}

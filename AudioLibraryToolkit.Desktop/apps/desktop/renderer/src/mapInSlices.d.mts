export function mapInSlices<T, U>(
  items: readonly T[],
  map: (item: T, index: number) => U,
  signal?: AbortSignal,
): Promise<U[]>;

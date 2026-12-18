/**
 * Dependency tracking primitives shared by the mutable and mapper layers.
 *
 * Kept in its own module so that `mutables` and `mappers` never import each
 * other (the read/write hooks are injected at module scope instead of through
 * a circular import).
 */

let currentRecorder: ((mutable: unknown) => void) | null = null;

const writeObservers = new Set<(mutable: unknown) => void>();

/** Records a read of `mutable` for the mapper that is currently executing. */
export function recordRead(mutable: unknown): void {
  if (currentRecorder !== null) {
    currentRecorder(mutable);
  }
}

/** Runs `worklet` while `recorder` collects every mutable it reads. */
export function withRecorder<T>(recorder: (mutable: unknown) => void, worklet: () => T): T {
  const previous = currentRecorder;
  currentRecorder = recorder;
  try {
    return worklet();
  } finally {
    currentRecorder = previous;
  }
}

/** Subscribes to writes of any mutable. Returns an unsubscribe function. */
export function observeWrites(observer: (mutable: unknown) => void): () => void {
  writeObservers.add(observer);
  return () => {
    writeObservers.delete(observer);
  };
}

/** Notifies every observer that `mutable` was written. */
export function emitWrite(mutable: unknown): void {
  for (const observer of writeObservers) {
    observer(mutable);
  }
}

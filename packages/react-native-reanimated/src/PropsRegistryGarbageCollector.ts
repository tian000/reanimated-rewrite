/**
 * PropsRegistryGarbageCollector compatibility handle.
 *
 * In the unified C++20 core, stale view overlays are dropped deterministically by
 * generation-checked ViewOverlayStore handles without a JS polling interval.
 */
export const PropsRegistryGarbageCollector = {
  intervalId: null as ReturnType<typeof setInterval> | null,
  start(): void {
    // No-op: handled natively by ViewOverlayStore generation checks.
  },
  stop(): void {
    if (this.intervalId !== null) {
      clearInterval(this.intervalId);
      this.intervalId = null;
    }
  },
};

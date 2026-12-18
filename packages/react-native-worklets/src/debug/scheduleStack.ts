/**
 * Schedule stacks of cross-runtime calls.
 *
 * A worklet that throws on another runtime reports a stack from that runtime,
 * which says nothing about where it was scheduled. The scheduling side captures
 * its own stack and hands it along, so the two can be stitched together.
 */
import { getStaticFeatureFlag } from '../featureFlags';
import { isDevEnabled } from '../globals';

/** Captures the stack of the scheduling call, or `undefined` when disabled. */
export function captureScheduleStack(): string | undefined {
  if (!isDevEnabled()) {
    return undefined;
  }
  if (!getStaticFeatureFlag('ENABLE_CROSS_RUNTIME_STACK_TRACES')) {
    return undefined;
  }
  return new Error().stack;
}

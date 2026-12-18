/**
 * Registration of worklet stack details and reporting of fatal remote errors.
 */
import type { WorkletStackDetails } from '@bench/worklets-api';

import { isDevEnabled, workletsGlobals } from '../globals';

/** How many worklet stack details may be remembered. */
const kMaxWorkletStackDetails = 4096;

/** Stack details of the worklets seen by this runtime, keyed by hash. */
const workletStackDetails = new Map<number, WorkletStackDetails>();

let overflowReported = false;

/**
 * Remembers the stack details of a worklet so that a crash inside it can point
 * at the JavaScript that produced it.
 */
export function registerWorkletStackDetails(
  hash: number,
  stackDetails: WorkletStackDetails
): void {
  if (
    workletStackDetails.size >= kMaxWorkletStackDetails &&
    !workletStackDetails.has(hash)
  ) {
    if (!overflowReported) {
      overflowReported = true;
      console.warn(
        `[Worklets] Cannot remember stack details of more than ${kMaxWorkletStackDetails} worklets.`
      );
    }
    return;
  }
  workletStackDetails.set(hash, stackDetails);
}

/** The stack details registered for a worklet hash, if any. */
export function getWorkletStackDetails(
  hash: number
): WorkletStackDetails | undefined {
  return workletStackDetails.get(hash);
}

/**
 * Bubbles an error thrown on a Worklet Runtime up to the React Native Runtime.
 *
 * A remote error cannot unwind the React Native Runtime on its own, so it is
 * rethrown in development - where React Native turns it into a readable crash -
 * or when the caller forces it, and only reported otherwise.
 */
export function reportFatalRemoteError(
  { message, stack, name }: Error,
  force: boolean
): void {
  const error = new Error(message);
  error.name = name;
  if (stack !== undefined) {
    error.stack = stack;
  }
  if (isDevEnabled() || force) {
    throw error;
  }
  console.error(error);
}

/**
 * Exposes `reportFatalRemoteError` on the global object so that the C++ core
 * can report an error without crossing the JavaScript boundary first.
 */
export function registerReportFatalRemoteError(): void {
  const globals = workletsGlobals() as {
    __workletsReportFatalRemoteError?: typeof reportFatalRemoteError;
  };
  globals.__workletsReportFatalRemoteError = reportFatalRemoteError;
}

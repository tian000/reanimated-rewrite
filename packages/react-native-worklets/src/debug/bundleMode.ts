/**
 * Bundle Mode detection.
 *
 * The Bundle Mode Metro configuration
 * (`react-native-worklets/bundleMode`) injects a polyfill that runs before any
 * bundle module and sets the flag, so a plain property read is enough.
 */
import { workletsGlobals } from '../globals';

export function isBundleModeEnabled(): boolean {
  return workletsGlobals().__WORKLETS_BUNDLE_MODE__ === true;
}

/**
 * `react-native`'s `findNodeHandle`, with a fallback for hosts that do not
 * expose it (the JS runtime reads the tag straight off the instance).
 */
import { findNodeHandle as resolveNodeHandle } from '../platformFunctions';

export const findNodeHandle: (component: unknown) => number | null = resolveNodeHandle;

export { findNodeHandle as default };

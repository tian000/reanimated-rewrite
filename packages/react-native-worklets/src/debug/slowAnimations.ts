/**
 * Slow animations on the UI runtime.
 *
 * The animation speed lives on the native UI runtime, so this is a plain
 * delegation: the native Android module multiplies every frame duration, and
 * other platforms report that the feature is unavailable.
 */
import { WorkletsModule } from '../WorkletsModule';

/** Toggles slow animations on the UI runtime; returns the new state. */
export function toggleSlowAnimationsOnUIRuntime(): boolean {
  return WorkletsModule.toggleSlowAnimationsOnUIRuntime();
}

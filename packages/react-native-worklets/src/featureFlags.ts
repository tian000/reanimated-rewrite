/**
 * Feature flags.
 *
 * Static flags are decided when the app is built and mirrored by the native
 * module, so reading one is a delegation. Dynamic flags are flipped at run time:
 * they are kept on the JavaScript side, where a worklet running on another
 * runtime can read them without a round trip, and pushed to native so the UI
 * runtime sees the same value.
 */
import type {
  DynamicFlagName,
  StaticFeatureFlagsSchema,
} from '@bench/worklets-api/types/featureFlags/types.d.ts';
import { isDevEnabled } from './globals';
import { WorkletsModule } from './WorkletsModule';

/** The value of every dynamic flag, as this runtime knows it. */
const dynamicFlags = new Map<DynamicFlagName, boolean>([
  ['EXAMPLE_DYNAMIC_FLAG', false],
]);

/** A static (build-time) feature flag. */
export function getStaticFeatureFlag(
  name: keyof StaticFeatureFlagsSchema
): boolean {
  return WorkletsModule.getStaticFeatureFlag(name);
}

/** Sets a dynamic (run-time) feature flag on every runtime. */
export function setDynamicFeatureFlag(
  name: DynamicFlagName,
  value: boolean
): void {
  assertDynamicFlagName(name, 'setDynamicFeatureFlag');
  dynamicFlags.set(name, value);
  WorkletsModule.setDynamicFeatureFlag(name, value);
}

/** The current value of a dynamic (run-time) feature flag. */
export function getDynamicFeatureFlag(name: DynamicFlagName): boolean {
  assertDynamicFlagName(name, 'getDynamicFeatureFlag');
  return dynamicFlags.get(name) ?? false;
}

function assertDynamicFlagName(name: string, apiName: string): void {
  if (dynamicFlags.has(name as DynamicFlagName)) {
    return;
  }
  if (isDevEnabled()) {
    console.warn(
      `[Worklets] ${apiName}: \`${name}\` is not a dynamic feature flag.`
    );
  }
}

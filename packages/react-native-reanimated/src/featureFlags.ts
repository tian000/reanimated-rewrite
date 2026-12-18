/**
 * Feature flags.
 *
 * Dynamic flags live in memory. Static flags are resolved once, from (in order):
 * `globalThis.__reanimatedFeatureFlags`, a `reanimated.staticFeatureFlags` block
 * in the app manifest when the host exposes one, then the published defaults.
 */
import { tryRequire } from './internal/runtime';

type DynamicFlagName = 'EXAMPLE_DYNAMIC_FLAG' | 'TRACK_SYNCHRONOUS_PROPS_IN_LAYOUT_ANIMATIONS';

type DynamicFlagsType = Record<DynamicFlagName, boolean> & {
  init(): void;
  setFlag(name: DynamicFlagName, value: boolean): void;
  getFlag(name: DynamicFlagName): boolean;
};

const DYNAMIC_FLAG_DEFAULTS: Record<DynamicFlagName, boolean> = {
  EXAMPLE_DYNAMIC_FLAG: false,
  TRACK_SYNCHRONOUS_PROPS_IN_LAYOUT_ANIMATIONS: true,
};

/** Mutable dynamic flags. */
export const DynamicFlags: DynamicFlagsType = {
  EXAMPLE_DYNAMIC_FLAG: DYNAMIC_FLAG_DEFAULTS.EXAMPLE_DYNAMIC_FLAG,
  TRACK_SYNCHRONOUS_PROPS_IN_LAYOUT_ANIMATIONS:
    DYNAMIC_FLAG_DEFAULTS.TRACK_SYNCHRONOUS_PROPS_IN_LAYOUT_ANIMATIONS,
  init(): void {
    const overrides = (globalThis as { __reanimatedDynamicFeatureFlags?: Partial<Record<DynamicFlagName, boolean>> })
      .__reanimatedDynamicFeatureFlags;
    if (overrides !== undefined) {
      for (const [name, value] of Object.entries(overrides)) {
        if (typeof value === 'boolean' && name in DYNAMIC_FLAG_DEFAULTS) {
          DynamicFlags[name as DynamicFlagName] = value;
        }
      }
    }
  },
  setFlag(name: DynamicFlagName, value: boolean): void {
    DynamicFlags[name] = value;
  },
  getFlag(name: DynamicFlagName): boolean {
    return DynamicFlags[name];
  },
};

/** Sets a dynamic feature flag. */
export function setDynamicFeatureFlag(name: DynamicFlagName, value: boolean): void {
  if (!(name in DYNAMIC_FLAG_DEFAULTS)) {
    throw new Error(`[react-native-reanimated] unknown dynamic feature flag "${name}"`);
  }
  DynamicFlags[name] = value;
}

/** Reads a dynamic feature flag. */
export function getDynamicFeatureFlag(name: DynamicFlagName): boolean {
  return DynamicFlags[name] ?? false;
}

/** Published defaults for the build-time flags. */
export const DefaultStaticFeatureFlags = {
  RUNTIME_TEST_FLAG: false,
  DISABLE_COMMIT_PAUSING_MECHANISM: false,
  ANDROID_SYNCHRONOUSLY_UPDATE_UI_PROPS: false,
  IOS_SYNCHRONOUSLY_UPDATE_UI_PROPS: false,
  EXPERIMENTAL_CSS_ANIMATIONS_FOR_SVG_COMPONENTS: true,
  IOS_CSS_CORE_ANIMATION: false,
  ANDROID_CSS_PLATFORM_TRANSITIONS: false,
  USE_COMMIT_HOOK_ONLY_FOR_REACT_COMMITS: true,
  ENABLE_SHARED_ELEMENT_TRANSITIONS: true,
  USE_LEGACY_LAYOUT_ANIMATIONS_PROXY: false,
  FORCE_REACT_RENDER_FOR_SETTLED_ANIMATIONS: true,
  USE_ANIMATION_BACKEND: false,
} as const;

export type StaticFeatureFlagsSchema = {
  -readonly [K in keyof typeof DefaultStaticFeatureFlags]: boolean;
};

let staticFlagsCache: StaticFeatureFlagsSchema | null = null;

interface ManifestFlags {
  reanimated?: { staticFeatureFlags?: Partial<StaticFeatureFlagsSchema> };
}

function resolveStaticFlags(): StaticFeatureFlagsSchema {
  const resolved: StaticFeatureFlagsSchema = { ...DefaultStaticFeatureFlags };
  const globalOverrides = (
    globalThis as { __reanimatedFeatureFlags?: Partial<StaticFeatureFlagsSchema> }
  ).__reanimatedFeatureFlags;
  const manifestOverrides = tryRequire<ManifestFlags>('react-native-reanimated/package.json')
    ?.reanimated?.staticFeatureFlags;
  for (const overrides of [manifestOverrides, globalOverrides]) {
    if (overrides === undefined) {
      continue;
    }
    for (const [name, value] of Object.entries(overrides)) {
      if (typeof value === 'boolean' && name in resolved) {
        resolved[name as keyof StaticFeatureFlagsSchema] = value;
      }
    }
  }
  return resolved;
}

/** Reads a build-time feature flag. */
export function getStaticFeatureFlag(name: keyof StaticFeatureFlagsSchema): boolean {
  if (staticFlagsCache === null) {
    staticFlagsCache = resolveStaticFlags();
  }
  return staticFlagsCache[name] ?? false;
}

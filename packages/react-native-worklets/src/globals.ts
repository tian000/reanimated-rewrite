/**
 * One typed view of the globals that the Worklets native module, the Babel
 * plugin, the Bundle Mode polyfill or a library installs.
 *
 * Every field is optional: the package also runs in a plain JavaScript host
 * (web, Jest, Node) where no JSI module exists, and the pure-JS fallback in
 * `WorkletsModule/hostModule.ts` takes over.
 *
 * The globals are read through this interface rather than through `declare
 * global` so that importing this package never re-declares a global that React
 * Native already declared - `__DEV__` in particular.
 */
import type {
  RegistrationData,
  WorkletsModuleProxy,
} from '@bench/worklets-api';

/** Registrations passed to `registerCustomSerializable`. */
export type CustomSerializationEntry = Omit<
  RegistrationData<object, unknown>,
  'name'
> & { name?: string };

/** The static (build-time) feature flags of this package. */
export type StaticFeatureFlagName =
  | 'RUNTIME_TEST_FLAG'
  | 'IOS_DYNAMIC_FRAMERATE_ENABLED'
  | 'ENABLE_CROSS_RUNTIME_STACK_TRACES';

/** The dynamic (run-time) feature flags of this package. */
export type DynamicFeatureFlagName = 'EXAMPLE_DYNAMIC_FLAG';

/** Defaults of the static flags, overridden by the build configuration. */
export const staticFeatureFlagDefaults: Record<StaticFeatureFlagName, boolean> =
  {
    RUNTIME_TEST_FLAG: false,
    IOS_DYNAMIC_FRAMERATE_ENABLED: true,
    ENABLE_CROSS_RUNTIME_STACK_TRACES: true,
  };

/** The globals this package reads, all of them optional. */
export interface WorkletsGlobals {
  /** React Native's build-time switch; always defined in a React Native app. */
  __DEV__?: boolean;
  /** The JSI-installed native module proxy. */
  __workletsModuleProxy?: WorkletsModuleProxy;
  /** Custom Serializable registrations, read by the serializer. */
  __customSerializationRegistry?: CustomSerializationEntry[];
  /** Static feature flags of the current build, keyed by flag name. */
  __workletsStaticFeatureFlags?: Record<string, boolean>;
  /** Set by the Bundle Mode polyfill. */
  __WORKLETS_BUNDLE_MODE__?: boolean;
  /** The kind of the current runtime. */
  __RUNTIME_KIND?: number;
  /** `true` on a Worklet Runtime; kept for backwards compatibility. */
  _WORKLET?: boolean;
  /** Runs a callback after the frame callbacks of the current frame. */
  requestAnimationFrameFinalizer?: (callback: () => void) => void;
  /** The TurboModule registry hook of a native runtime. */
  __turboModuleProxy?: (name: string) => unknown;
  /** The frame scheduler of the host, when it has one. */
  requestAnimationFrame?: (callback: () => void) => unknown;
  /** The engine's `WeakRef`, which older engines lack. */
  WeakRef?: typeof WeakRef;
}

/** The global object as this package sees it. */
export function workletsGlobals(): WorkletsGlobals {
  return globalThis as unknown as WorkletsGlobals;
}

/**
 * Whether development-only diagnostics (warnings, stack captures) are enabled.
 * React Native always defines `__DEV__`; standalone hosts default to enabled.
 */
export function isDevEnabled(): boolean {
  return workletsGlobals().__DEV__ !== false;
}

/** The `WeakRef` constructor of the current engine, if it has one. */
export function getWeakRefConstructor(): typeof WeakRef | undefined {
  return workletsGlobals().WeakRef;
}

/**
 * The Custom Serializable registry of the current runtime.
 *
 * The registry lives on the global object so that a library can register its
 * serializables before this package is imported and so that the native side can
 * read the very same list.
 */
export function getCustomSerializationRegistry(): CustomSerializationEntry[] {
  const globals = workletsGlobals();
  const existing = globals.__customSerializationRegistry;
  if (existing !== undefined) {
    return existing;
  }
  const created: CustomSerializationEntry[] = [];
  globals.__customSerializationRegistry = created;
  return created;
}

/** Static feature flags of the current build, without the defaults applied. */
export function getStaticFeatureFlagSources(): Record<string, boolean> {
  return workletsGlobals().__workletsStaticFeatureFlags ?? {};
}

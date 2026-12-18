export interface MetroResolverContext {
  originModulePath: string;
  preferNativePlatform?: boolean;
  resolveRequest?: MetroResolver;
  [key: string]: unknown;
}

export type MetroResolver = (
  context: MetroResolverContext,
  moduleName: string,
  platform: string | null
) => unknown;

export interface MetroConfig {
  resolver?: {
    resolveRequest?: MetroResolver;
    [key: string]: unknown;
  };
  [key: string]: unknown;
}

/**
 * Wraps a Metro config so internal Reanimated/Worklets imports resolve their JS
 * fallback on Windows.
 */
export declare function wrapWithReanimatedMetroConfig(config: MetroConfig): MetroConfig;

/** @deprecated Use {@link wrapWithReanimatedMetroConfig}. */
export declare const wrapWithAnimatedMetroConfig: typeof wrapWithReanimatedMetroConfig;

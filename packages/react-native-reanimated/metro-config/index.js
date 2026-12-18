'use strict';

/**
 * Metro configuration for react-native-reanimated.
 *
 * On Windows, React Native's `.native` platform resolution would pick the native
 * module specs of Reanimated and Worklets, which have no Windows implementation.
 * The wrapper forces the JS fallback for those internal imports only.
 */
const INTERNAL_PACKAGE_DIRS = ['react-native-reanimated', 'react-native-worklets'];
const INTERNAL_FALLBACK_PLATFORM = 'windows';

function isInternalImport(originModulePath) {
  if (typeof originModulePath !== 'string' || originModulePath.length === 0) {
    return false;
  }
  const normalized = originModulePath.split('\\').join('/');
  return INTERNAL_PACKAGE_DIRS.some((dir) => normalized.includes(`/${dir}/`));
}

function wrapWithReanimatedMetroConfig(config) {
  const baseConfig = config || {};
  const baseResolver = baseConfig.resolver || {};
  const previousResolveRequest = baseResolver.resolveRequest;

  return {
    ...baseConfig,
    resolver: {
      ...baseResolver,
      resolveRequest(context, moduleName, platform) {
        const shouldUseJsFallback =
          platform === INTERNAL_FALLBACK_PLATFORM &&
          moduleName.startsWith('.') &&
          isInternalImport(context && context.originModulePath);
        const resolve = previousResolveRequest || (context && context.resolveRequest);
        if (typeof resolve !== 'function') {
          throw new Error(
            '[react-native-reanimated] metro-config: no resolver available for this request'
          );
        }
        const nextContext = shouldUseJsFallback
          ? { ...context, preferNativePlatform: false }
          : context;
        return resolve(nextContext, moduleName, platform);
      },
    },
  };
}

module.exports = {
  wrapWithReanimatedMetroConfig,
  wrapWithAnimatedMetroConfig: wrapWithReanimatedMetroConfig,
};

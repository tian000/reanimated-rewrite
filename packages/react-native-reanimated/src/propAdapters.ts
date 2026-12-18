/**
 * Prop adapters: hooks for renaming props between the JS and the native side.
 */
import type { AnimatedPropsAdapterFunction } from './commonTypes';

const NATIVE_PROPS_KEY = '__nativeProps';

/**
 * Wraps `adapter` so that the host knows which native props it may write.
 */
export function createAnimatedPropAdapter(
  adapter: AnimatedPropsAdapterFunction,
  nativeProps?: string[]
): AnimatedPropsAdapterFunction {
  if (typeof adapter !== 'function') {
    throw new Error('[react-native-reanimated] createAnimatedPropAdapter expects a function');
  }
  const withNativeProps = adapter as AnimatedPropsAdapterFunction & {
    [NATIVE_PROPS_KEY]?: string[];
  };
  withNativeProps[NATIVE_PROPS_KEY] = nativeProps ?? [];
  return withNativeProps;
}

/** Native props declared by an adapter, if any. */
export function nativePropsOf(adapter: AnimatedPropsAdapterFunction): string[] {
  return (adapter as AnimatedPropsAdapterFunction & { [NATIVE_PROPS_KEY]?: string[] })[
    NATIVE_PROPS_KEY
  ] ?? [];
}

/** Warning text used when a shared value ends up inside a style. */
export function getUseOfValueInStyleWarning(): string {
  return (
    'It looks like you might be using shared value as a dependency of a style. ' +
    'Shared values should always be accessed through their `value` property, e.g. ' +
    '`style={{ opacity: opacity.value }}`. Pass the shared value to the style ' +
    'updater instead of reading it outside of it.'
  );
}

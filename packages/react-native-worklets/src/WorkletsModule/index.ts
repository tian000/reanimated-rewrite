/**
 * The single entry point internal modules use to reach the Worklets module.
 *
 * `NativeWorklets` picks the native JSI proxy or the pure-JS host fallback once,
 * at import time; everything else in the package reads it from here.
 */
export {
  WorkletsModule,
  isNativeWorkletsModuleAvailable,
} from './NativeWorklets';

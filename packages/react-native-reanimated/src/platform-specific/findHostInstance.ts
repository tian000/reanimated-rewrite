/**
 * Resolves the host instance of a React element or component.
 *
 * Used by gesture handlers and by reanimated's own platform functions to reach
 * the Fabric shadow node behind a composite component.
 */
import { viewTagOf, type HostInstanceLike } from '../internal/react';

interface InstanceLike {
  getNode?: () => unknown;
  getAnimatableRef?: () => unknown;
  getNativeScrollRef?: () => unknown;
  getScrollableNode?: () => unknown;
  _componentRef?: unknown;
  __internalInstanceHandle?: unknown;
  canonical?: { publicInstance?: unknown; stateNode?: unknown };
  stateNode?: unknown;
}

/** Returns the closest host instance reachable from `component`. */
export function findHostInstance(component: unknown): HostInstanceLike | null {
  if (component === null || component === undefined) {
    return null;
  }
  if (typeof component !== 'object') {
    return null;
  }
  const instance = component as InstanceLike;
  for (const resolver of [
    instance.getAnimatableRef,
    instance.getNode,
    instance.getNativeScrollRef,
    instance.getScrollableNode,
  ]) {
    if (typeof resolver === 'function') {
      try {
        const resolved = resolver.call(instance);
        if (resolved !== null && resolved !== undefined && resolved !== instance) {
          return resolved as HostInstanceLike;
        }
      } catch {
        // Try the next resolver.
      }
    }
  }
  if (instance._componentRef !== null && typeof instance._componentRef === 'object') {
    return instance._componentRef as HostInstanceLike;
  }
  if (viewTagOf(instance) !== null) {
    return instance as HostInstanceLike;
  }
  const candidate = instance.canonical?.publicInstance ?? instance.stateNode ?? null;
  if (candidate !== null && typeof candidate === 'object' && candidate !== component) {
    return findHostInstance(candidate);
  }
  return null;
}

/**
 * The registry of host views that are driven by a given animated style.
 *
 * An animated component adds its view tag when it mounts and removes it on
 * unmount; the native side (or the JS fallback) uses the list to decide what to
 * update when the style changes.
 */
import type { Descriptor, ViewDescriptorsSet } from './commonTypes';

interface DescriptorSet extends ViewDescriptorsSet {
  readonly value: Descriptor[];
  readonly version: number;
  subscribe(listener: () => void): () => void;
}

const MAX_DESCRIPTORS = 4096;

/** Creates a descriptor set with add/remove bookkeeping. */
export function makeViewDescriptorsSet(): DescriptorSet {
  const descriptors: Descriptor[] = [];
  const listeners = new Set<() => void>();
  let version = 0;
  const notify = (): void => {
    for (const listener of Array.from(listeners)) {
      listener();
    }
  };
  const set: DescriptorSet = {
    get value(): Descriptor[] {
      return descriptors;
    },
    get version(): number {
      return version;
    },
    subscribe(listener: () => void): () => void {
      listeners.add(listener);
      return () => {
        listeners.delete(listener);
      };
    },
    add(descriptor: Descriptor): void {
      if (descriptors.length >= MAX_DESCRIPTORS) {
        throw new Error(
          `[react-native-reanimated] a single animated style cannot drive more than ${MAX_DESCRIPTORS} views`
        );
      }
      descriptors.push(descriptor);
      version += 1;
      notify();
    },
    remove(descriptor: Descriptor): void {
      const index = descriptors.indexOf(descriptor);
      if (index >= 0) {
        descriptors.splice(index, 1);
        version += 1;
        notify();
      }
    },
  };
  return set;
}

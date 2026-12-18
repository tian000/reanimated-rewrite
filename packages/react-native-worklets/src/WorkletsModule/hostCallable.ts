/**
 * The key under which a worklet's serializable props carry the callable itself.
 *
 * A worklet is serialized from its props (its closure, init data and metadata),
 * which - unlike the worklet function - survive crossing a runtime boundary.
 * The pure-JS host fallback does not cross one, so it needs the callable to
 * invoke; a symbol is the right place for it because `jsi::Object` property
 * enumeration only reports string keys, so the native serializer never sees it.
 */
export const workletCallable = Symbol('worklets.hostCallable');

package com.swmansion.reanimated;

import com.facebook.react.uimanager.events.Event;

/** Compatibility shim for downstream native Android consumers (e.g. gesture-handler). */
public class NodesManager {
  public void onEventDispatch(Event<?> event) {
    // Fabric events are dispatched directly through ReanimatedModuleProxy.
  }
}

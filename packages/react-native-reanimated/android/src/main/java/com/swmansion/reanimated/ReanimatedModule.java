package com.swmansion.reanimated;

import androidx.annotation.NonNull;
import com.facebook.react.bridge.ReactApplicationContext;
import com.facebook.react.bridge.ReactContextBaseJavaModule;

/** Compatibility shim for downstream native Android consumers (e.g. gesture-handler). */
public class ReanimatedModule extends ReactContextBaseJavaModule {
  public static final String NAME = "ReanimatedModuleCompat";
  private final NodesManager nodesManager = new NodesManager();

  public ReanimatedModule(ReactApplicationContext reactContext) {
    super(reactContext);
  }

  @NonNull
  @Override
  public String getName() {
    return NAME;
  }

  public NodesManager getNodesManager() {
    return nodesManager;
  }
}

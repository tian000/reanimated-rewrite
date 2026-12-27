package com.swmansion.reanimated;

import androidx.annotation.NonNull;
import com.facebook.react.bridge.ReactApplicationContext;
import com.facebook.react.bridge.ReactContextBaseJavaModule;
import com.facebook.react.module.annotations.ReactModule;
import com.facebook.react.turbomodule.core.interfaces.TurboModule;

/** Compatibility shim for downstream native Android consumers (e.g. gesture-handler). */
@ReactModule(name = ReanimatedModule.NAME)
public class ReanimatedModule extends ReactContextBaseJavaModule implements TurboModule {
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

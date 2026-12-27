package com.reanimatedrewrite.reanimated;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import com.facebook.react.BaseReactPackage;
import com.facebook.react.bridge.NativeModule;
import com.facebook.react.bridge.ReactApplicationContext;
import com.facebook.react.module.model.ReactModuleInfo;
import com.facebook.react.module.model.ReactModuleInfoProvider;
import java.util.HashMap;
import java.util.Map;

public class ReanimatedPackage extends BaseReactPackage {
    @Nullable
    @Override
    public NativeModule getModule(@NonNull String name, @NonNull ReactApplicationContext reactContext) {
        if (ReanimatedModule.NAME.equals(name)) {
            return new ReanimatedModule(reactContext);
        }
        if (com.swmansion.reanimated.ReanimatedModule.NAME.equals(name)) {
            return new com.swmansion.reanimated.ReanimatedModule(reactContext);
        }
        return null;
    }

    @NonNull
    @Override
    public ReactModuleInfoProvider getReactModuleInfoProvider() {
        return () -> {
            Map<String, ReactModuleInfo> info = new HashMap<>();
            info.put(
                ReanimatedModule.NAME,
                new ReactModuleInfo(
                    ReanimatedModule.NAME,
                    ReanimatedModule.class.getName(),
                    false,
                    false,
                    false,
                    true
                )
            );
            info.put(
                com.swmansion.reanimated.ReanimatedModule.NAME,
                new ReactModuleInfo(
                    com.swmansion.reanimated.ReanimatedModule.NAME,
                    com.swmansion.reanimated.ReanimatedModule.class.getName(),
                    false,
                    false,
                    false,
                    true
                )
            );
            return info;
        };
    }
}

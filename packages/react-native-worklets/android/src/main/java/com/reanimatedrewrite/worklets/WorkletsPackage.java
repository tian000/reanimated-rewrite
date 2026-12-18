package com.reanimatedrewrite.worklets;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import com.facebook.react.BaseReactPackage;
import com.facebook.react.bridge.NativeModule;
import com.facebook.react.bridge.ReactApplicationContext;
import com.facebook.react.module.model.ReactModuleInfo;
import com.facebook.react.module.model.ReactModuleInfoProvider;
import java.util.HashMap;
import java.util.Map;

public class WorkletsPackage extends BaseReactPackage {
    @Nullable
    @Override
    public NativeModule getModule(@NonNull String name, @NonNull ReactApplicationContext reactContext) {
        if (WorkletsModule.NAME.equals(name)) {
            return new WorkletsModule(reactContext);
        }
        return null;
    }

    @NonNull
    @Override
    public ReactModuleInfoProvider getReactModuleInfoProvider() {
        return () -> {
            Map<String, ReactModuleInfo> info = new HashMap<>();
            info.put(
                WorkletsModule.NAME,
                new ReactModuleInfo(
                    WorkletsModule.NAME,
                    WorkletsModule.class.getName(),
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

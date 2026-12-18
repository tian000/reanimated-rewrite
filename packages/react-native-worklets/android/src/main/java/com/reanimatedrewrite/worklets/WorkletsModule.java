package com.reanimatedrewrite.worklets;

import android.os.Handler;
import android.os.Looper;
import androidx.annotation.NonNull;
import com.facebook.react.bridge.JavaScriptContextHolder;
import com.facebook.react.bridge.ReactApplicationContext;
import com.facebook.react.bridge.ReactContextBaseJavaModule;
import com.facebook.react.bridge.ReactMethod;
import com.facebook.react.module.annotations.ReactModule;

@ReactModule(name = WorkletsModule.NAME)
public class WorkletsModule extends ReactContextBaseJavaModule {
    public static final String NAME = "WorkletsModule";

    private static final Handler MAIN_HANDLER = new Handler(Looper.getMainLooper());
    private static volatile boolean sLibraryLoaded = false;

    public WorkletsModule(ReactApplicationContext reactContext) {
        super(reactContext);
    }

    private static void ensureLoaded() {
        if (!sLibraryLoaded) {
            synchronized (WorkletsModule.class) {
                if (!sLibraryLoaded) {
                    System.loadLibrary("rnworklets");
                    sLibraryLoaded = true;
                }
            }
        }
    }

    @NonNull
    @Override
    public String getName() {
        return NAME;
    }

    @ReactMethod(isBlockingSynchronousMethod = true)
    public boolean installTurboModule() {
        ensureLoaded();
        ReactApplicationContext ctx = getReactApplicationContext();
        JavaScriptContextHolder holder = ctx.getJavaScriptContextHolder();
        if (holder == null || holder.get() == 0L) {
            return false;
        }
        return nativeInstall(holder.get());
    }

    public static void postToMainThread(Runnable task) {
        MAIN_HANDLER.post(task);
    }

    private native boolean nativeInstall(long jsiRuntimePtr);
}

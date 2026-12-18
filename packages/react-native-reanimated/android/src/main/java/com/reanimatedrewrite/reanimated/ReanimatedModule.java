package com.reanimatedrewrite.reanimated;

import android.os.Handler;
import android.os.Looper;
import androidx.annotation.NonNull;
import com.facebook.react.bridge.JavaScriptContextHolder;
import com.facebook.react.bridge.ReactApplicationContext;
import com.facebook.react.bridge.ReactContextBaseJavaModule;
import com.facebook.react.bridge.ReactMethod;
import com.facebook.react.module.annotations.ReactModule;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * The Android side of the Reanimated module.
 *
 * <p>It owns the same three things the Worklets module owns, and nothing else:
 *
 * <ol>
 *   <li><b>Library loading.</b> {@code librnreanimated.so} is loaded once, lazily.
 *   <li><b>The install path.</b> {@code installTurboModule} creates the native engine (which holds
 *       the view overlay, mapper registry, layout-animation manager and CSS engine of the unified
 *       core) on the JS thread and installs {@code globalThis.__reanimatedModuleProxy} there.
 *   <li><b>The main-thread hop.</b> {@code postToMainQueue} hands one drain of the native Fabric
 *       queue to the main Looper. C++ calls it from any thread; it only posts.
 * </ol>
 *
 * <p>Every Fabric view operation lives in {@link ReanimatedUiOperations}, so this class stays a
 * module: no view code, no props, no commands.
 */
@ReactModule(name = ReanimatedModule.NAME)
public class ReanimatedModule extends NativeReanimatedModuleSpec {
  public static final String NAME = "ReanimatedModule";

  /** How long the JS thread waits for a main-thread teardown. */
  private static final long TEARDOWN_TIMEOUT_MS = 2000L;

  private static final Handler MAIN_HANDLER = new Handler(Looper.getMainLooper());

  private static volatile boolean sLibraryLoaded = false;

  private volatile boolean mInstalled = false;

  public ReanimatedModule(ReactApplicationContext reactContext) {
    super(reactContext);
  }

  private static void ensureLoaded() {
    if (sLibraryLoaded) {
      return;
    }
    synchronized (ReanimatedModule.class) {
      if (!sLibraryLoaded) {
        System.loadLibrary("rnreanimated");
        sLibraryLoaded = true;
      }
    }
  }

  @NonNull
  @Override
  public String getName() {
    return NAME;
  }

  /** Installs the proxy into the JS runtime of this context. Idempotent. */
  @ReactMethod(isBlockingSynchronousMethod = true)
  public synchronized boolean installTurboModule() {
    ensureLoaded();
    if (mInstalled) {
      return true;
    }
    ReactApplicationContext context = getReactApplicationContext();
    JavaScriptContextHolder holder = context.getJavaScriptContextHolder();
    if (holder.get() == 0L) {
      return false;
    }
    if (!nativeCreateEngine(holder.get())) {
      return false;
    }
    if (!nativeInstallProxy(holder.get())) {
      nativeTeardown();
      return false;
    }
    ReanimatedUiOperations.attach(context);
    mInstalled = true;
    return true;
  }

  @Override
  public void invalidate() {
    if (!mInstalled) {
      return;
    }
    mInstalled = false;
    ReanimatedUiOperations.detach();
    if (Looper.myLooper() == Looper.getMainLooper()) {
      nativeTeardown();
      return;
    }
    final CountDownLatch latch = new CountDownLatch(1);
    MAIN_HANDLER.post(
        () -> {
          try {
            nativeTeardown();
          } finally {
            latch.countDown();
          }
        });
    try {
      latch.await(TEARDOWN_TIMEOUT_MS, TimeUnit.MILLISECONDS);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
    }
  }

  // --- thread hop called from C++ ------------------------------------------

  /** Posts one drain of the native Fabric queue to the main Looper. */
  public static void postToMainQueue(long unusedHandle) {
    MAIN_HANDLER.post(ReanimatedModule::nativeDrainMainQueue);
  }

  // --- native --------------------------------------------------------------

  private native boolean nativeCreateEngine(long jsiRuntimePtr);

  private native boolean nativeInstallProxy(long jsiRuntimePtr);

  private native void nativeTeardown();

  private static native void nativeDrainMainQueue();
}

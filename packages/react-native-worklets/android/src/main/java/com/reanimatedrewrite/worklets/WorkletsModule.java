package com.reanimatedrewrite.worklets;

import android.os.Handler;
import android.os.Looper;
import androidx.annotation.NonNull;
import com.facebook.react.bridge.JavaScriptContextHolder;
import com.facebook.react.bridge.LifecycleEventListener;
import com.facebook.react.bridge.ReactApplicationContext;
import com.facebook.react.bridge.ReactContextBaseJavaModule;
import com.facebook.react.bridge.ReactMethod;
import com.facebook.react.jstasks.HeadlessJsTaskContext;
import com.facebook.react.jstasks.HeadlessJsTaskEventListener;
import com.facebook.react.module.annotations.ReactModule;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * The Android side of the Worklets module.
 *
 * <p>Three things live here and nothing else:
 *
 * <ol>
 *   <li><b>Library loading.</b> {@code librnworklets.so} is loaded once, lazily, so a host that
 *       never installs the module never maps it.
 *   <li><b>The install path.</b> {@code installTurboModule} runs the three native steps in the
 *       order they require: bind the JS runtime on the JS thread, create the UI runtime on the
 *       main thread, then install {@code globalThis.__workletsModuleProxy} on the JS thread.
 *   <li><b>The two thread hops.</b> {@code postToMainQueue} and {@code postToJsQueue} are called
 *       from C++ to hand one drain of a native queue to the Android main Looper and to the React
 *       Native JS queue. They are static because C++ only knows the class, not an instance.
 * </ol>
 *
 * <p>Nothing here holds a lock while native code runs: the install latch waits once, at install
 * time, and the hops only post.
 */
@ReactModule(name = WorkletsModule.NAME)
public class WorkletsModule extends NativeWorkletsModuleSpec
    implements LifecycleEventListener, HeadlessJsTaskEventListener {
  public static final String NAME = "WorkletsModule";

  /** How long the JS thread waits for the main thread to create the UI runtime. */
  private static final long UI_RUNTIME_START_TIMEOUT_MS = 5000L;

  private static final Handler MAIN_HANDLER = new Handler(Looper.getMainLooper());

  private static volatile boolean sLibraryLoaded = false;

  /** The context the JS-queue hop uses; set once the module is created. */
  private static volatile ReactApplicationContext sReactContext = null;

  /** The native engine handle of this JS context, or 0 when not installed. */
  private volatile long mEngineHandle = 0L;

  private volatile boolean mHostPaused = false;
  private final java.util.concurrent.atomic.AtomicInteger mActiveHeadlessTasks =
      new java.util.concurrent.atomic.AtomicInteger(0);

  private void updateUiPausedState() {
    boolean shouldPause = mHostPaused && mActiveHeadlessTasks.get() <= 0;
    if (sLibraryLoaded) {
      nativeSetUiPaused(shouldPause);
    }
  }

  @Override
  public void onHostResume() {
    mHostPaused = false;
    updateUiPausedState();
  }

  @Override
  public void onHostPause() {
    mHostPaused = true;
    updateUiPausedState();
  }

  @Override
  public void onHostDestroy() {
    mHostPaused = true;
    updateUiPausedState();
  }

  @Override
  public void onHeadlessJsTaskStart(int taskId) {
    mActiveHeadlessTasks.incrementAndGet();
    updateUiPausedState();
  }

  @Override
  public void onHeadlessJsTaskFinish(int taskId) {
    mActiveHeadlessTasks.updateAndGet(v -> Math.max(0, v - 1));
    updateUiPausedState();
  }

  private static native void nativeSetUiPaused(boolean paused);

  public WorkletsModule(ReactApplicationContext reactContext) {
    super(reactContext);
    sReactContext = reactContext;
    reactContext.addLifecycleEventListener(this);
    try {
      HeadlessJsTaskContext.getInstance(reactContext).addTaskEventListener(this);
    } catch (RuntimeException ignored) {
    }
    // A TurboModule is constructed on the JS thread when the runtime asks the
    // registry for it, which is the one moment the proxy can be installed before
    // the JS layer reads `globalThis.__workletsModuleProxy`. A constructor must not
    // throw, so a failed install is reported and the JS host fallback takes over.
    try {
      installTurboModule(false);
    } catch (RuntimeException error) {
      android.util.Log.w(NAME, "could not install the Worklets proxy", error);
    }
  }

  private static void ensureLoaded() {
    if (sLibraryLoaded) {
      return;
    }
    synchronized (WorkletsModule.class) {
      if (!sLibraryLoaded) {
        System.loadLibrary("rnworklets");
        sLibraryLoaded = true;
      }
    }
  }

  @NonNull
  @Override
  public String getName() {
    return NAME;
  }

  /**
   * Installs the module into the JS runtime of this context.
   *
   * <p>The published TurboModule spec declares this as a synchronous method taking the Bundle Mode
   * flag, so the signature keeps the flag. The JS layer of this rewrite reaches the proxy through
   * the module constructor instead, which runs on the JS thread when the proxy is first requested;
   * this method therefore exists for both call paths and is idempotent.
   */
  @ReactMethod(isBlockingSynchronousMethod = true)
  public synchronized boolean installTurboModule(boolean bundleModeEnabled) {
    ensureLoaded();
    if (mEngineHandle != 0L) {
      return true;
    }
    ReactApplicationContext context = getReactApplicationContext();
    JavaScriptContextHolder holder = context.getJavaScriptContextHolder();
    if (holder.get() == 0L) {
      return false;
    }
    final long handle = nativeCreateEngine(holder.get(), bundleModeEnabled);
    if (handle == 0L) {
      return false;
    }
    if (!startUiRuntimeOnMainThread(handle)) {
      nativeTeardown(handle);
      return false;
    }
    if (!nativeInstallProxy(handle)) {
      nativeTeardown(handle);
      return false;
    }
    mEngineHandle = handle;
    return true;
  }

  /** Creates the UI runtime on the main thread and waits (bounded) for it. */
  private static boolean startUiRuntimeOnMainThread(final long handle) {
    if (Looper.myLooper() == Looper.getMainLooper()) {
      return nativeStartUIRuntime(handle);
    }
    final boolean[] started = new boolean[] {false};
    final CountDownLatch latch = new CountDownLatch(1);
    MAIN_HANDLER.post(
        () -> {
          try {
            started[0] = nativeStartUIRuntime(handle);
          } finally {
            latch.countDown();
          }
        });
    try {
      if (!latch.await(UI_RUNTIME_START_TIMEOUT_MS, TimeUnit.MILLISECONDS)) {
        return false;
      }
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
      return false;
    }
    return started[0];
  }

  @Override
  public void invalidate() {
    final long handle = mEngineHandle;
    mEngineHandle = 0L;
    if (handle == 0L) {
      return;
    }
    // The React Native side owns per-runtime JSI caches, so it is released on the JS
    // thread first; the UI runtime (and the worker threads) are released on the main
    // thread afterwards.
    detachRnRuntimeOnJsThread(handle);
    // The UI runtime has to be released on the main thread, and the worker threads
    // are joined there too, so the teardown is posted and awaited.
    if (Looper.myLooper() == Looper.getMainLooper()) {
      nativeTeardown(handle);
      return;
    }
    final CountDownLatch latch = new CountDownLatch(1);
    MAIN_HANDLER.post(
        () -> {
          try {
            nativeTeardown(handle);
          } finally {
            latch.countDown();
          }
        });
    try {
      latch.await(UI_RUNTIME_START_TIMEOUT_MS, TimeUnit.MILLISECONDS);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
    }
  }

  /** The published Android-only debugging toggle. */
  @ReactMethod(isBlockingSynchronousMethod = true)
  public boolean toggleSlowAnimationsOnUIRuntime() {
    ensureLoaded();
    return nativeToggleSlowAnimations();
  }

  /** Releases the JS-side caches on the JS thread, bounded. */
  private static void detachRnRuntimeOnJsThread(final long handle) {
    ReactApplicationContext context = sReactContext;
    if (context == null) {
      return;
    }
    final CountDownLatch latch = new CountDownLatch(1);
    try {
      context.runOnJSQueueThread(
          () -> {
            try {
              nativeDetachRnRuntime(handle);
            } finally {
              latch.countDown();
            }
          });
      latch.await(UI_RUNTIME_START_TIMEOUT_MS, TimeUnit.MILLISECONDS);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
    } catch (RuntimeException error) {
      android.util.Log.w(NAME, "could not detach the JS side", error);
    }
  }

  // --- thread hops called from C++ -----------------------------------------

  /**
   * Posts one drain of the native main queue to the main Looper.
   *
   * <p>Called from native code on any thread; it only enqueues, so it never blocks a runtime.
   */
  public static void postToMainQueue(long unusedHandle) {
    MAIN_HANDLER.post(WorkletsModule::nativeDrainMainQueue);
  }

  /**
   * Posts one drain of the native React Native queue to the JS thread.
   *
   * <p>A context that is already torn down drops the drain: the engine is gone by then and the
   * queue with it.
   */
  public static void postToJsQueue(long unusedHandle) {
    ReactApplicationContext context = sReactContext;
    if (context == null) {
      return;
    }
    context.runOnJSQueueThread(WorkletsModule::nativeDrainJsQueue);
  }

  /** Reads `assets/index.android.bundle` for Bundle Mode Worklet Runtimes. */
  public static byte[] readBundleAsset() {
    ReactApplicationContext context = sReactContext;
    if (context == null) {
      return null;
    }
    try (java.io.InputStream in = context.getAssets().open("index.android.bundle");
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream()) {
      byte[] buf = new byte[65536];
      int n;
      while ((n = in.read(buf)) > 0) {
        out.write(buf, 0, n);
      }
      return out.toByteArray();
    } catch (Exception ignored) {
      return null;
    }
  }

  // --- native --------------------------------------------------------------

  private static native long nativeCreateEngine(long jsiRuntimePtr, boolean bundleModeEnabled);

  private static native boolean nativeStartUIRuntime(long handle);

  private static native boolean nativeInstallProxy(long handle);

  private static native void nativeDetachRnRuntime(long handle);

  private static native void nativeTeardown(long handle);

  private static native void nativeDrainMainQueue();

  private static native void nativeDrainJsQueue();

  private native boolean nativeToggleSlowAnimations();
}

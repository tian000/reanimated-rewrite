package com.reanimatedrewrite.reanimated;

import androidx.annotation.Nullable;
import com.facebook.react.bridge.Arguments;
import com.facebook.react.bridge.ReactApplicationContext;
import com.facebook.react.bridge.UIManager;
import com.facebook.react.bridge.WritableArray;
import com.facebook.react.bridge.WritableMap;
import com.facebook.react.uimanager.UIManagerHelper;
import com.facebook.react.uimanager.common.UIManagerType;
import java.util.Iterator;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * The Fabric view operations of the Reanimated module.
 *
 * <p>This is the Android end of the narrow {@code RNAdapter} boundary (P7): the native core never
 * touches a view, it only describes what it wants ("apply these props to tag 42", "measure tag 42")
 * and these methods perform it through the public {@code UIManager} API on the main thread.
 *
 * <p>All arguments cross the JNI boundary as primitives or as JSON, which keeps the native/Java
 * contract small enough to be auditable. Every method is defensive: a context that is gone, a view
 * that is gone, or a UI manager that cannot answer returns {@code false} instead of throwing.
 */
public final class ReanimatedUiOperations {
  private static volatile ReactApplicationContext sContext = null;

  private ReanimatedUiOperations() {}

  static void attach(ReactApplicationContext context) {
    sContext = context;
  }

  static void detach() {
    sContext = null;
  }

  /** The Fabric UI manager, or null when this context has none (yet). */
  @Nullable
  private static UIManager uiManager() {
    ReactApplicationContext context = sContext;
    if (context == null) {
      return null;
    }
    try {
      return UIManagerHelper.getUIManager(context, UIManagerType.FABRIC);
    } catch (RuntimeException error) {
      return null;
    }
  }

  /**
   * Measures a view into {@code out} as {@code [x, y, width, height, pageX, pageY]}.
   *
   * <p>Fabric answers asynchronously, so this method hops to the UI thread and waits (bounded) for
   * the callback: the published {@code measure()} API is synchronous and cannot return a promise.
   */
  public static boolean measure(int viewTag, double[] out) {
    final UIManager uiManager = uiManager();
    final ReactApplicationContext context = sContext;
    if (uiManager == null || context == null || out == null || out.length < 6) {
      return false;
    }
    try {
      // Fabric delivers four dimensions. The measurement is queued to the UI thread
      // (where the UIBlock runs) while the *calling* thread waits, so the UI thread is
      // never the one blocking on the rendezvous.
      final double[] delivered = new double[] {0, 0, 0, 0, 0, 0};
      final java.util.concurrent.atomic.AtomicBoolean answered =
          new java.util.concurrent.atomic.AtomicBoolean(false);
      final java.util.concurrent.CountDownLatch latch = new java.util.concurrent.CountDownLatch(1);
      Runnable measureTask =
          () -> {
            try {
              android.view.View view = uiManager.resolveView(viewTag);
              if (view != null) {
                int[] loc = new int[2];
                view.getLocationOnScreen(loc);
                delivered[0] = com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(view.getX());
                delivered[1] = com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(view.getY());
                delivered[2] = com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(view.getWidth());
                delivered[3] = com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(view.getHeight());
                delivered[4] = com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(loc[0]);
                delivered[5] = com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(loc[1]);
                answered.set(true);
              }
            } catch (RuntimeException error) {
              // View not found or detached.
            } finally {
              latch.countDown();
            }
          };
      if (android.os.Looper.myLooper() == android.os.Looper.getMainLooper()) {
        measureTask.run();
      } else {
        context.runOnUiQueueThread(measureTask);
        if (!latch.await(500, java.util.concurrent.TimeUnit.MILLISECONDS)) {
          return false;
        }
      }
      if (!answered.get()) {
        return false;
      }
      out[0] = delivered[0];
      out[1] = delivered[1];
      out[2] = delivered[2];
      out[3] = delivered[3];
      out[4] = delivered[4];
      out[5] = delivered[5];
      return true;
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
      return false;
    } catch (RuntimeException error) {
      return false;
    }
  }

  private static native void nativeDispatchScrollEvent(int viewTag, double x, double y);

  /** Dispatches a native UI event (e.g. from gesture-handler) onto the UI Worklet runtime. */
  public static native void nativeDispatchEvent(int viewTag, String eventName, String payloadJson);

  /** Scrolls a scrollable view to {@code x}/{@code y}. */
  public static boolean scrollTo(int viewTag, double x, double y, boolean animated) {
    final UIManager uiManager = uiManager();
    if (uiManager == null) {
      return false;
    }
    try {
      boolean scrolled = false;
      if (android.os.Looper.myLooper() == android.os.Looper.getMainLooper()) {
        try {
          android.view.View view = uiManager.resolveView(viewTag);
          if (view != null) {
            int px = Math.round(com.facebook.react.uimanager.PixelUtil.toPixelFromDIP(x));
            int py = Math.round(com.facebook.react.uimanager.PixelUtil.toPixelFromDIP(y));
            view.scrollTo(px, py);
            scrolled = true;
          }
        } catch (RuntimeException ignored) {
          // Fall back to dispatchCommand below.
        }
      }
      if (!scrolled) {
        WritableArray args = Arguments.createArray();
        args.pushDouble(x);
        args.pushDouble(y);
        args.pushBoolean(animated);
        uiManager.dispatchCommand(viewTag, "scrollTo", args);
      }
      if (android.os.Looper.myLooper() == android.os.Looper.getMainLooper()) {
        nativeDispatchScrollEvent(viewTag, x, y);
      }
      return true;
    } catch (RuntimeException error) {
      return false;
    }
  }

  /** Dispatches a view command with JSON-encoded arguments. */
  public static boolean dispatchCommand(int viewTag, String commandName, String argsJson) {
    final UIManager uiManager = uiManager();
    if (uiManager == null || commandName == null) {
      return false;
    }
    if ("__reanimatedAttachScroll".equals(commandName)) {
      final ReactApplicationContext context = sContext;
      if (context == null) {
        return false;
      }
      final android.os.Handler mainHandler =
          new android.os.Handler(android.os.Looper.getMainLooper());
      final int[] attempts = new int[] {0};
      final Runnable[] attachRef = new Runnable[1];
      attachRef[0] =
          () -> {
            try {
              android.view.View view = uiManager.resolveView(viewTag);
              if (view != null) {
                view.setOnScrollChangeListener(
                    (v, scrollX, scrollY, oldScrollX, oldScrollY) ->
                        nativeDispatchScrollEvent(
                            viewTag,
                            com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(scrollX),
                            com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(scrollY)));
                return;
              }
            } catch (RuntimeException ignored) {
              // View may not be mounted yet; retry briefly.
            }
            if (attempts[0] < 10) {
              attempts[0] += 1;
              mainHandler.postDelayed(attachRef[0], 50);
            }
          };
      if (android.os.Looper.myLooper() == android.os.Looper.getMainLooper()) {
        attachRef[0].run();
      } else {
        mainHandler.post(attachRef[0]);
      }
      return true;
    }
    try {
      WritableArray args = toArray(argsJson == null ? "[]" : argsJson);
      uiManager.dispatchCommand(viewTag, commandName, args);
      return true;
    } catch (RuntimeException error) {
      return false;
    }
  }

  private static final java.util.WeakHashMap<android.view.View, int[]> VIEW_LAYOUT_BASE =
      new java.util.WeakHashMap<>();

  /** Applies a JSON prop map to a view through the Fabric "synchronous update" path. */
  public static boolean updateView(int viewTag, String propsJson) {
    final UIManager uiManager = uiManager();
    if (uiManager == null || propsJson == null) {
      return false;
    }
    try {
      JSONObject json = new JSONObject(propsJson);
      WritableMap props = toMap(json);
      // A Fabric view keeps its committed props; the overlay's values are written on
      // top of them, which is what the settled-writeback rule of the core expects.
      uiManager.synchronouslyUpdateViewOnUIThread(viewTag, props);
      // On Android Fabric, synchronouslyUpdateViewOnUIThread updates visual props
      // immediately (opacity/alpha/transform/backgroundColor) but does not re-run
      // View.layout() for width/height/left/top. Apply layout bounds directly on
      // the main thread so synchronous prop reads observe the exact frame update.
      if (android.os.Looper.myLooper() == android.os.Looper.getMainLooper()
          && (json.has("width") || json.has("height") || json.has("left") || json.has("top")
              || json.has("opacity"))) {
        try {
          android.view.View view = uiManager.resolveView(viewTag);
          if (view != null) {
            if (json.has("opacity") && !json.isNull("opacity")) {
              view.setAlpha((float) json.getDouble("opacity"));
            }
            if (json.has("width") || json.has("height") || json.has("left") || json.has("top")) {
              int left = view.getLeft();
              int top = view.getTop();
              int width = view.getWidth();
              int height = view.getHeight();
              int[] base = VIEW_LAYOUT_BASE.get(view);
              if (base == null) {
                base = new int[] {Integer.MIN_VALUE, Integer.MIN_VALUE};
                VIEW_LAYOUT_BASE.put(view, base);
              }
              if (json.has("left") && !json.isNull("left")) {
                int targetLeft = Math.round(
                    com.facebook.react.uimanager.PixelUtil.toPixelFromDIP(json.getDouble("left")));
                if (base[0] == Integer.MIN_VALUE) {
                  base[0] = left - targetLeft;
                }
                left = base[0] + targetLeft;
              }
              if (json.has("top") && !json.isNull("top")) {
                int targetTop = Math.round(
                    com.facebook.react.uimanager.PixelUtil.toPixelFromDIP(json.getDouble("top")));
                if (base[1] == Integer.MIN_VALUE) {
                  base[1] = top - targetTop;
                }
                top = base[1] + targetTop;
              }
              if (json.has("width") && !json.isNull("width")) {
                width = Math.round(
                    com.facebook.react.uimanager.PixelUtil.toPixelFromDIP(json.getDouble("width")));
              }
              if (json.has("height") && !json.isNull("height")) {
                height = Math.round(
                    com.facebook.react.uimanager.PixelUtil.toPixelFromDIP(
                        json.getDouble("height")));
              }
              view.layout(left, top, left + Math.max(0, width), top + Math.max(0, height));
            }
          }
        } catch (RuntimeException ignored) {
          // View may not be mounted yet or already detached.
        }
      }
      return true;
    } catch (JSONException error) {
      return false;
    } catch (RuntimeException error) {
      return false;
    }
  }

  /** Reads a live view property on the UI thread (for `getViewProp` and ReJest). */
  @Nullable
  public static String getViewProp(int viewTag, String propName) {
    final UIManager uiManager = uiManager();
    final ReactApplicationContext context = sContext;
    if (uiManager == null || context == null || propName == null) {
      return null;
    }
    try {
      final String[] result = new String[] {null};
      final java.util.concurrent.CountDownLatch latch = new java.util.concurrent.CountDownLatch(1);
      Runnable readTask =
          () -> {
            try {
              android.view.View view = uiManager.resolveView(viewTag);
              if (view != null) {
                switch (propName) {
                  case "width":
                    result[0] = String.valueOf(
                        com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(view.getWidth()));
                    break;
                  case "height":
                    result[0] = String.valueOf(
                        com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(view.getHeight()));
                    break;
                  case "top": {
                    int[] topBase = VIEW_LAYOUT_BASE.get(view);
                    int topPx = view.getTop();
                    if (topBase != null && topBase[1] != Integer.MIN_VALUE) {
                      topPx -= topBase[1];
                    }
                    result[0] = String.valueOf(
                        com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(topPx));
                    break;
                  }
                  case "left":
                    result[0] = String.valueOf(
                        com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(view.getLeft()));
                    break;
                  case "opacity":
                    result[0] = String.valueOf(view.getAlpha());
                    break;
                  case "zIndex":
                    result[0] = String.valueOf(view.getZ());
                    break;
                  case "elevation":
                    result[0] = String.valueOf(view.getElevation());
                    break;
                  case "translateX":
                    result[0] = String.valueOf(
                        com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(
                            view.getTranslationX()));
                    break;
                  case "translateY":
                    result[0] = String.valueOf(
                        com.facebook.react.uimanager.PixelUtil.toDIPFromPixel(
                            view.getTranslationY()));
                    break;
                  case "scaleX":
                    result[0] = String.valueOf(view.getScaleX());
                    break;
                  case "scaleY":
                    result[0] = String.valueOf(view.getScaleY());
                    break;
                  case "rotation":
                    result[0] = String.valueOf(view.getRotation());
                    break;
                  case "backgroundColor": {
                    Integer bgColor =
                        com.facebook.react.uimanager.BackgroundStyleApplicator.getBackgroundColor(
                            view);
                    if (bgColor == null) {
                      android.graphics.drawable.Drawable bg = view.getBackground();
                      if (bg instanceof android.graphics.drawable.ColorDrawable) {
                        bgColor = ((android.graphics.drawable.ColorDrawable) bg).getColor();
                      }
                    }
                    if (bgColor != null) {
                      int c = bgColor;
                      int a = (c >>> 24) & 0xFF;
                      int r = (c >>> 16) & 0xFF;
                      int g = (c >>> 8) & 0xFF;
                      int b = c & 0xFF;
                      result[0] = String.format("#%02x%02x%02x%02x", r, g, b, a);
                    }
                    break;
                  }
                  default:
                    break;
                }
              }
            } catch (RuntimeException ignored) {
              // View not found or detached.
            } finally {
              latch.countDown();
            }
          };
      if (android.os.Looper.myLooper() == android.os.Looper.getMainLooper()) {
        readTask.run();
      } else {
        context.runOnUiQueueThread(readTask);
        if (!latch.await(500, java.util.concurrent.TimeUnit.MILLISECONDS)) {
          return null;
        }
        // If Fabric has not committed the newly mounted view on the main thread
        // yet, retry once after one Choreographer frame (24ms).
        if (result[0] == null && "backgroundColor".equals(propName)) {
          Thread.sleep(24);
          final java.util.concurrent.CountDownLatch retryLatch =
              new java.util.concurrent.CountDownLatch(1);
          context.runOnUiQueueThread(
              () -> {
                try {
                  android.view.View view = uiManager.resolveView(viewTag);
                  if (view != null) {
                    Integer bgColor =
                        com.facebook.react.uimanager.BackgroundStyleApplicator.getBackgroundColor(
                            view);
                    if (bgColor == null) {
                      android.graphics.drawable.Drawable bg = view.getBackground();
                      if (bg instanceof android.graphics.drawable.ColorDrawable) {
                        bgColor = ((android.graphics.drawable.ColorDrawable) bg).getColor();
                      }
                    }
                    if (bgColor != null) {
                      int c = bgColor;
                      int a = (c >>> 24) & 0xFF;
                      int r = (c >>> 16) & 0xFF;
                      int g = (c >>> 8) & 0xFF;
                      int b = c & 0xFF;
                      result[0] = String.format("#%02x%02x%02x%02x", r, g, b, a);
                    }
                  }
                } catch (RuntimeException ignored) {
                } finally {
                  retryLatch.countDown();
                }
              });
          retryLatch.await(500, java.util.concurrent.TimeUnit.MILLISECONDS);
        }
      }
      return result[0];
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
      return null;
    } catch (RuntimeException error) {
      return null;
    }
  }

  /** Removes a detached view (an exiting layout animation's last step). */
  public static boolean removeView(int viewTag) {
    final UIManager uiManager = uiManager();
    if (uiManager == null) {
      return false;
    }
    try {
      uiManager.dispatchCommand(viewTag, "removeView", Arguments.createArray());
      return true;
    } catch (RuntimeException error) {
      return false;
    }
  }

  // --- JSON -> WritableMap / WritableArray ---------------------------------

  private static WritableArray toArray(@Nullable String json) {
    WritableArray array = Arguments.createArray();
    if (json == null) {
      return array;
    }
    try {
      appendJsonArray(array, new JSONArray(json));
    } catch (JSONException error) {
      // A malformed document is reported by an empty array rather than a crash.
    }
    return array;
  }

  private static void appendJsonArray(WritableArray array, JSONArray json) throws JSONException {
    for (int index = 0; index < json.length(); index += 1) {
      Object value = json.get(index);
      if (value instanceof Integer || value instanceof Long) {
        array.pushInt(((Number) value).intValue());
      } else if (value instanceof Number) {
        array.pushDouble(((Number) value).doubleValue());
      } else if (value instanceof Boolean) {
        array.pushBoolean((Boolean) value);
      } else if (value instanceof String) {
        array.pushString((String) value);
      } else if (value instanceof JSONArray) {
        WritableArray nested = Arguments.createArray();
        appendJsonArray(nested, (JSONArray) value);
        array.pushArray(nested);
      } else if (value instanceof JSONObject) {
        array.pushMap(toMap((JSONObject) value));
      } else {
        array.pushNull();
      }
    }
  }

  private static boolean isColorProp(String key) {
    return "backgroundColor".equals(key)
        || "color".equals(key)
        || "borderColor".equals(key)
        || "tintColor".equals(key)
        || "shadowColor".equals(key);
  }

  @Nullable
  private static Integer parseCssColor(String raw) {
    if (raw == null) {
      return null;
    }
    String s = raw.trim().toLowerCase(java.util.Locale.ROOT);
    if (s.isEmpty()) {
      return null;
    }
    if ("coral".equals(s)) {
      return 0xFFFF7F50;
    }
    if ("cornflowerblue".equals(s)) {
      return 0xFF6495ED;
    }
    if ("orange".equals(s)) {
      return 0xFFFFA500;
    }
    if ("peru".equals(s)) {
      return 0xFFCD853F;
    }
    if ("royalblue".equals(s)) {
      return 0xFF4169E1;
    }
    if ("midnightblue".equals(s)) {
      return 0xFF191970;
    }
    if (s.startsWith("#")) {
      String hex = s.substring(1);
      try {
        if (hex.length() == 3) {
          int r = Integer.parseInt(hex.substring(0, 1), 16) * 17;
          int g = Integer.parseInt(hex.substring(1, 2), 16) * 17;
          int b = Integer.parseInt(hex.substring(2, 3), 16) * 17;
          return (0xFF << 24) | (r << 16) | (g << 8) | b;
        }
        if (hex.length() == 4) {
          int r = Integer.parseInt(hex.substring(0, 1), 16) * 17;
          int g = Integer.parseInt(hex.substring(1, 2), 16) * 17;
          int b = Integer.parseInt(hex.substring(2, 3), 16) * 17;
          int a = Integer.parseInt(hex.substring(3, 4), 16) * 17;
          return (a << 24) | (r << 16) | (g << 8) | b;
        }
        if (hex.length() == 6) {
          int rgb = Integer.parseInt(hex, 16);
          return (0xFF << 24) | rgb;
        }
        if (hex.length() == 8) {
          int r = Integer.parseInt(hex.substring(0, 2), 16);
          int g = Integer.parseInt(hex.substring(2, 4), 16);
          int b = Integer.parseInt(hex.substring(4, 6), 16);
          int a = Integer.parseInt(hex.substring(6, 8), 16);
          return (a << 24) | (r << 16) | (g << 8) | b;
        }
      } catch (NumberFormatException ignored) {
        return null;
      }
    }
    if (s.startsWith("rgb(") || s.startsWith("rgba(")) {
      int open = s.indexOf('(');
      int close = s.lastIndexOf(')');
      if (open > 0 && close > open) {
        String[] parts = s.substring(open + 1, close).split(",");
        if (parts.length == 3 || parts.length == 4) {
          try {
            int r = Math.max(0, Math.min(255, (int) Math.round(Double.parseDouble(parts[0].trim()))));
            int g = Math.max(0, Math.min(255, (int) Math.round(Double.parseDouble(parts[1].trim()))));
            int b = Math.max(0, Math.min(255, (int) Math.round(Double.parseDouble(parts[2].trim()))));
            int a = parts.length == 4
                ? Math.max(0, Math.min(255, (int) Math.round(Double.parseDouble(parts[3].trim()) * 255.0)))
                : 255;
            return (a << 24) | (r << 16) | (g << 8) | b;
          } catch (NumberFormatException ignored) {
            return null;
          }
        }
      }
    }
    try {
      return android.graphics.Color.parseColor(s);
    } catch (IllegalArgumentException ignored) {
      return null;
    }
  }

  private static WritableMap toMap(JSONObject json) throws JSONException {
    WritableMap map = Arguments.createMap();
    Iterator<String> keys = json.keys();
    while (keys.hasNext()) {
      String key = keys.next();
      Object value = json.get(key);
      if (value instanceof Integer || value instanceof Long) {
        map.putInt(key, ((Number) value).intValue());
      } else if (value instanceof Number) {
        map.putDouble(key, ((Number) value).doubleValue());
      } else if (value instanceof Boolean) {
        map.putBoolean(key, (Boolean) value);
      } else if (value instanceof String) {
        if ("transform".equals(key)) {
          WritableArray parsedTransform = parseCssTransform((String) value);
          if (parsedTransform != null) {
            map.putArray(key, parsedTransform);
          }
          continue;
        }
        if (isColorProp(key)) {
          Integer argb = parseCssColor((String) value);
          if (argb != null) {
            map.putInt(key, argb);
            continue;
          }
        }
        map.putString(key, (String) value);
      } else if (value instanceof JSONArray) {
        WritableArray nested = Arguments.createArray();
        appendJsonArray(nested, (JSONArray) value);
        map.putArray(key, nested);
      } else if (value instanceof JSONObject) {
        map.putMap(key, toMap((JSONObject) value));
      } else {
        map.putNull(key);
      }
    }
    return map;
  }

  /** Converts a CSS transform string (e.g. "translateY(-12px) scale(1.1)") into a RN WritableArray. */
  @Nullable
  private static WritableArray parseCssTransform(String raw) {
    if (raw == null) {
      return null;
    }
    String trimmed = raw.trim();
    if (trimmed.isEmpty() || "none".equalsIgnoreCase(trimmed)) {
      return Arguments.createArray();
    }
    WritableArray out = Arguments.createArray();
    int len = trimmed.length();
    int idx = 0;
    while (idx < len) {
      while (idx < len && Character.isWhitespace(trimmed.charAt(idx))) {
        idx += 1;
      }
      int open = trimmed.indexOf('(', idx);
      if (open < 0) {
        break;
      }
      int close = trimmed.indexOf(')', open + 1);
      if (close < 0) {
        break;
      }
      String fn = trimmed.substring(idx, open).trim();
      String argStr = trimmed.substring(open + 1, close).trim();
      idx = close + 1;
      if (fn.isEmpty() || argStr.isEmpty()) {
        continue;
      }
      if ("translate".equals(fn)) {
        String[] parts = argStr.split(",");
        if (parts.length >= 1) {
          Double x = parsePxOrNumber(parts[0]);
          if (x != null) {
            WritableMap entry = Arguments.createMap();
            entry.putDouble("translateX", x);
            out.pushMap(entry);
          }
        }
        if (parts.length >= 2) {
          Double y = parsePxOrNumber(parts[1]);
          if (y != null) {
            WritableMap entry = Arguments.createMap();
            entry.putDouble("translateY", y);
            out.pushMap(entry);
          }
        }
      } else if ("rotate".equals(fn)
          || "rotateX".equals(fn)
          || "rotateY".equals(fn)
          || "rotateZ".equals(fn)
          || "skewX".equals(fn)
          || "skewY".equals(fn)) {
        WritableMap entry = Arguments.createMap();
        entry.putString(fn, argStr);
        out.pushMap(entry);
      } else {
        Double num = parsePxOrNumber(argStr);
        if (num != null) {
          WritableMap entry = Arguments.createMap();
          entry.putDouble(fn, num);
          out.pushMap(entry);
        }
      }
    }
    return out;
  }

  @Nullable
  private static Double parsePxOrNumber(String raw) {
    String s = raw.trim();
    if (s.endsWith("px")) {
      s = s.substring(0, s.length() - 2).trim();
    }
    try {
      return Double.parseDouble(s);
    } catch (NumberFormatException ignored) {
      return null;
    }
  }
}

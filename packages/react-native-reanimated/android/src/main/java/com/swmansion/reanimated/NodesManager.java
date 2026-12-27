package com.swmansion.reanimated;

import android.view.Choreographer;
import androidx.annotation.Nullable;
import com.facebook.react.bridge.ReadableArray;
import com.facebook.react.bridge.ReadableMap;
import com.facebook.react.bridge.ReadableMapKeySetIterator;
import com.facebook.react.bridge.ReadableType;
import com.facebook.react.bridge.WritableArray;
import com.facebook.react.bridge.WritableMap;
import com.facebook.react.uimanager.events.Event;
import com.facebook.react.uimanager.events.RCTModernEventEmitter;
import com.facebook.react.uimanager.events.TouchEvent;
import com.reanimatedrewrite.reanimated.ReanimatedUiOperations;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Compatibility bridge for downstream native Android consumers (e.g. gesture-handler). */
public class NodesManager {
  private static final class PendingEvent {
    final int targetTag;
    final String eventName;
    final String payloadJson;

    PendingEvent(int targetTag, String eventName, String payloadJson) {
      this.targetTag = targetTag;
      this.eventName = eventName;
      this.payloadJson = payloadJson;
    }
  }

  private final Map<String, PendingEvent> coalescedEvents = new LinkedHashMap<>();
  private boolean frameCallbackScheduled = false;

  private final Choreographer.FrameCallback drainCallback =
      frameTimeNanos -> {
        frameCallbackScheduled = false;
        drainCoalescedEvents();
      };

  @SuppressWarnings("deprecation")
  public void onEventDispatch(Event<?> event) {
    if (event == null) {
      return;
    }
    final boolean canCoalesce = event.canCoalesce();
    final short coalescingKey = event.getCoalescingKey();
    try {
      event.dispatchModern(
          new RCTModernEventEmitter() {
            @Override
            public void receiveEvent(
                int surfaceId,
                int targetTag,
                String eventName,
                boolean canCoalesceEvent,
                int customCoalesceKey,
                @Nullable WritableMap eventData,
                int category) {
              handleEvent(
                  targetTag,
                  eventName,
                  eventData,
                  canCoalesce && canCoalesceEvent,
                  coalescingKey);
            }

            @Override
            public void receiveEvent(
                int surfaceId,
                int targetTag,
                String eventName,
                @Nullable WritableMap eventData) {
              handleEvent(targetTag, eventName, eventData, canCoalesce, coalescingKey);
            }

            public void receiveEvent(
                int targetTag, String eventName, @Nullable WritableMap eventData) {
              handleEvent(targetTag, eventName, eventData, canCoalesce, coalescingKey);
            }

            public void receiveTouches(TouchEvent touchEvent) {
              // Unused by gesture-handler Reanimated events.
            }

            public void receiveTouches(
                String eventName, WritableArray touches, WritableArray changedIndices) {
              // Unused by gesture-handler Reanimated events.
            }
          });
    } catch (RuntimeException ignored) {
      // Defensive: ignore if the UI runtime is torn down or event is already recycled.
    }
  }

  private void handleEvent(
      int targetTag,
      String eventName,
      @Nullable WritableMap eventData,
      boolean canCoalesce,
      short coalescingKey) {
    String payloadJson = "{}";
    if (eventData != null) {
      try {
        payloadJson = mapToJson(eventData).toString();
      } catch (JSONException ignored) {
        payloadJson = "{}";
      }
    }
    if (!canCoalesce) {
      // Preserve ordering: flush any queued continuous move events before a state change.
      drainCoalescedEvents();
      ReanimatedUiOperations.nativeDispatchEvent(targetTag, eventName, payloadJson);
      return;
    }
    String key = targetTag + ":" + eventName + ":" + coalescingKey;
    coalescedEvents.put(key, new PendingEvent(targetTag, eventName, payloadJson));
    if (!frameCallbackScheduled) {
      frameCallbackScheduled = true;
      Choreographer.getInstance().postFrameCallback(drainCallback);
    }
  }

  private void drainCoalescedEvents() {
    if (coalescedEvents.isEmpty()) {
      return;
    }
    List<PendingEvent> batch = new ArrayList<>(coalescedEvents.values());
    coalescedEvents.clear();
    for (int i = 0; i < batch.size(); i += 1) {
      PendingEvent item = batch.get(i);
      ReanimatedUiOperations.nativeDispatchEvent(
          item.targetTag, item.eventName, item.payloadJson);
    }
  }

  private static JSONObject mapToJson(ReadableMap map) throws JSONException {
    JSONObject obj = new JSONObject();
    ReadableMapKeySetIterator it = map.keySetIterator();
    while (it.hasNextKey()) {
      String key = it.nextKey();
      ReadableType type = map.getType(key);
      if (type == ReadableType.Null) {
        obj.put(key, JSONObject.NULL);
      } else if (type == ReadableType.Boolean) {
        obj.put(key, map.getBoolean(key));
      } else if (type == ReadableType.Number) {
        obj.put(key, map.getDouble(key));
      } else if (type == ReadableType.String) {
        obj.put(key, map.getString(key));
      } else if (type == ReadableType.Map) {
        ReadableMap nested = map.getMap(key);
        obj.put(key, nested != null ? mapToJson(nested) : JSONObject.NULL);
      } else if (type == ReadableType.Array) {
        ReadableArray arr = map.getArray(key);
        obj.put(key, arr != null ? arrayToJson(arr) : JSONObject.NULL);
      }
    }
    return obj;
  }

  private static JSONArray arrayToJson(ReadableArray array) throws JSONException {
    JSONArray out = new JSONArray();
    for (int i = 0; i < array.size(); i += 1) {
      ReadableType type = array.getType(i);
      if (type == ReadableType.Null) {
        out.put(JSONObject.NULL);
      } else if (type == ReadableType.Boolean) {
        out.put(array.getBoolean(i));
      } else if (type == ReadableType.Number) {
        out.put(array.getDouble(i));
      } else if (type == ReadableType.String) {
        out.put(array.getString(i));
      } else if (type == ReadableType.Map) {
        ReadableMap nested = array.getMap(i);
        out.put(nested != null ? mapToJson(nested) : JSONObject.NULL);
      } else if (type == ReadableType.Array) {
        ReadableArray nested = array.getArray(i);
        out.put(nested != null ? arrayToJson(nested) : JSONObject.NULL);
      }
    }
    return out;
  }
}

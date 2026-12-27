package com.swmansion.reanimated;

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
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Compatibility bridge for downstream native Android consumers (e.g. gesture-handler). */
public class NodesManager {
  @SuppressWarnings("deprecation")
  public void onEventDispatch(Event<?> event) {
    if (event == null) {
      return;
    }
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
              dispatchPayload(targetTag, eventName, eventData);
            }

            @Override
            public void receiveEvent(
                int surfaceId,
                int targetTag,
                String eventName,
                @Nullable WritableMap eventData) {
              dispatchPayload(targetTag, eventName, eventData);
            }

            public void receiveEvent(
                int targetTag, String eventName, @Nullable WritableMap eventData) {
              dispatchPayload(targetTag, eventName, eventData);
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

  private static void dispatchPayload(
      int targetTag, String eventName, @Nullable WritableMap eventData) {
    String payloadJson = "{}";
    if (eventData != null) {
      try {
        payloadJson = mapToJson(eventData).toString();
      } catch (JSONException ignored) {
        payloadJson = "{}";
      }
    }
    ReanimatedUiOperations.nativeDispatchEvent(targetTag, eventName, payloadJson);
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

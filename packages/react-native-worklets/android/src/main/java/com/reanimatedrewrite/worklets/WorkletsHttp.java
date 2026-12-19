package com.reanimatedrewrite.worklets;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.TimeUnit;
import okhttp3.OkHttpClient;
import okhttp3.Request;
import okhttp3.Response;
import okhttp3.WebSocket;
import okhttp3.WebSocketListener;
import okio.ByteString;
import org.json.JSONObject;

/**
 * Clean-room HTTP transport for Worklet Runtimes in Bundle Mode.
 *
 * <p>Executed on a background thread spawned by the native engine so network I/O never blocks the
 * React Native JS thread or the Android UI thread.
 */
public final class WorkletsHttp {
  private static final int CONNECT_TIMEOUT_MS = 15000;
  private static final int READ_TIMEOUT_MS = 30000;

  private static final OkHttpClient WS_CLIENT =
      new OkHttpClient.Builder()
          .connectTimeout(CONNECT_TIMEOUT_MS, TimeUnit.MILLISECONDS)
          .readTimeout(0, TimeUnit.MILLISECONDS)
          .build();
  private static final ConcurrentHashMap<Integer, WebSocket> WS_MAP = new ConcurrentHashMap<>();

  // Event kinds matching native WorkletsEngine WebSocket dispatch:
  // 0 = open, 1 = text message, 2 = binary message, 3 = error, 4 = close
  private static native void nativeOnWsEvent(
      int id, int kind, int code, String text, byte[] binary);

  public static void wsConnect(final int id, String url, String protocolsHeader) {
    try {
      Request.Builder req = new Request.Builder().url(url);
      if (protocolsHeader != null && !protocolsHeader.isEmpty()) {
        req.header("Sec-WebSocket-Protocol", protocolsHeader);
      }
      WebSocket ws =
          WS_CLIENT.newWebSocket(
              req.build(),
              new WebSocketListener() {
                @Override
                public void onOpen(WebSocket webSocket, Response response) {
                  String proto = response.header("Sec-WebSocket-Protocol", "");
                  nativeOnWsEvent(id, 0, 0, proto != null ? proto : "", null);
                }

                @Override
                public void onMessage(WebSocket webSocket, String text) {
                  byte[] utf8 =
                      text != null
                          ? text.getBytes(java.nio.charset.StandardCharsets.UTF_8)
                          : new byte[0];
                  nativeOnWsEvent(id, 1, 0, "", utf8);
                }

                @Override
                public void onMessage(WebSocket webSocket, ByteString bytes) {
                  nativeOnWsEvent(id, 2, 0, "", bytes != null ? bytes.toByteArray() : new byte[0]);
                }

                @Override
                public void onClosing(WebSocket webSocket, int code, String reason) {
                  webSocket.close(code, reason);
                }

                @Override
                public void onClosed(WebSocket webSocket, int code, String reason) {
                  WS_MAP.remove(id);
                  nativeOnWsEvent(id, 4, code, reason != null ? reason : "", null);
                }

                @Override
                public void onFailure(WebSocket webSocket, Throwable t, Response response) {
                  WS_MAP.remove(id);
                  String msg = t != null && t.getMessage() != null ? t.getMessage() : "WebSocket failure";
                  nativeOnWsEvent(id, 3, 1006, msg, null);
                  nativeOnWsEvent(id, 4, 1006, msg, null);
                }
              });
      WS_MAP.put(id, ws);
    } catch (Throwable error) {
      String msg = error.getMessage() != null ? error.getMessage() : error.toString();
      nativeOnWsEvent(id, 3, 1006, msg, null);
      nativeOnWsEvent(id, 4, 1006, msg, null);
    }
  }

  public static boolean wsSendText(int id, byte[] utf8) {
    WebSocket ws = WS_MAP.get(id);
    String text =
        utf8 != null ? new String(utf8, java.nio.charset.StandardCharsets.UTF_8) : "";
    return ws != null && ws.send(text);
  }

  public static boolean wsSendBinary(int id, byte[] data) {
    WebSocket ws = WS_MAP.get(id);
    return ws != null && ws.send(ByteString.of(data != null ? data : new byte[0]));
  }

  public static void wsClose(int id, int code, String reason) {
    WebSocket ws = WS_MAP.remove(id);
    if (ws != null) {
      ws.close(code > 0 ? code : 1000, reason != null ? reason : "");
    }
  }

  private WorkletsHttp() {}

  private static byte[] decodeResponseText(byte[] bytes, String contentType) {
    if (bytes == null || bytes.length == 0) {
      return new byte[0];
    }
    int offset = 0;
    java.nio.charset.Charset charset = null;
    // BOM sniffing takes precedence over declared charset (WHATWG Encoding Standard).
    if (bytes.length >= 3 && (bytes[0] & 0xFF) == 0xEF && (bytes[1] & 0xFF) == 0xBB && (bytes[2] & 0xFF) == 0xBF) {
      charset = java.nio.charset.StandardCharsets.UTF_8;
      offset = 3;
    } else if (bytes.length >= 2 && (bytes[0] & 0xFF) == 0xFF && (bytes[1] & 0xFF) == 0xFE) {
      charset = java.nio.charset.StandardCharsets.UTF_16LE;
      offset = 2;
    } else if (bytes.length >= 2 && (bytes[0] & 0xFF) == 0xFE && (bytes[1] & 0xFF) == 0xFF) {
      charset = java.nio.charset.StandardCharsets.UTF_16BE;
      offset = 2;
    }
    if (charset == null && contentType != null) {
      String lower = contentType.toLowerCase(java.util.Locale.US);
      int idx = lower.indexOf("charset=");
      if (idx >= 0) {
        String label = lower.substring(idx + 8).trim();
        int semi = label.indexOf(';');
        if (semi >= 0) {
          label = label.substring(0, semi).trim();
        }
        if (label.startsWith("\"") && label.endsWith("\"") && label.length() >= 2) {
          label = label.substring(1, label.length() - 1).trim();
        }
        if ("iso-8859-1".equals(label) || "latin1".equals(label) || "latin-1".equals(label) || "ascii".equals(label) || "us-ascii".equals(label)) {
          label = "windows-1252";
        }
        try {
          charset = java.nio.charset.Charset.forName(label);
        } catch (Exception ignored) {
          charset = java.nio.charset.StandardCharsets.UTF_8;
        }
      }
    }
    if (charset == null) {
      charset = java.nio.charset.StandardCharsets.UTF_8;
    }
    try {
      java.nio.charset.CharsetDecoder decoder =
          charset
              .newDecoder()
              .onMalformedInput(java.nio.charset.CodingErrorAction.REPLACE)
              .onUnmappableCharacter(java.nio.charset.CodingErrorAction.REPLACE);
      java.nio.CharBuffer decoded =
          decoder.decode(java.nio.ByteBuffer.wrap(bytes, offset, bytes.length - offset));
      return decoded.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8);
    } catch (Exception ignored) {
      return bytes;
    }
  }

  /**
   * Performs one HTTP request and returns {@code [status, statusText, headersJson, bodyBytes,
   * finalUrl, errorMessage, decodedUtf8Bytes]}.
   */
  public static Object[] httpRequest(
      String method, String urlString, String headersJson, byte[] body) {
    HttpURLConnection conn = null;
    try {
      URL url = new URL(urlString);
      conn = (HttpURLConnection) url.openConnection();
      conn.setConnectTimeout(CONNECT_TIMEOUT_MS);
      conn.setReadTimeout(READ_TIMEOUT_MS);
      conn.setInstanceFollowRedirects(true);
      conn.setRequestMethod(method != null && !method.isEmpty() ? method : "GET");
      conn.setDoInput(true);

      if (headersJson != null && !headersJson.isEmpty()) {
        JSONObject headers = new JSONObject(headersJson);
        Iterator<String> keys = headers.keys();
        while (keys.hasNext()) {
          String key = keys.next();
          String value = headers.optString(key, "");
          conn.setRequestProperty(key, value);
        }
      }

      if (body != null && body.length > 0) {
        conn.setDoOutput(true);
        conn.setFixedLengthStreamingMode(body.length);
        try (OutputStream out = conn.getOutputStream()) {
          out.write(body);
          out.flush();
        }
      } else if ("POST".equalsIgnoreCase(conn.getRequestMethod())
          || "PUT".equalsIgnoreCase(conn.getRequestMethod())) {
        conn.setDoOutput(true);
        conn.setFixedLengthStreamingMode(0);
      }

      int status = conn.getResponseCode();
      String statusText = conn.getResponseMessage();
      if (statusText == null) {
        statusText = "";
      }

      JSONObject respHeaders = new JSONObject();
      Map<String, List<String>> headerFields = conn.getHeaderFields();
      if (headerFields != null) {
        for (Map.Entry<String, List<String>> entry : headerFields.entrySet()) {
          String key = entry.getKey();
          if (key == null) {
            continue;
          }
          List<String> values = entry.getValue();
          if (values == null || values.isEmpty()) {
            continue;
          }
          StringBuilder joined = new StringBuilder();
          for (int i = 0; i < values.size(); i++) {
            if (i > 0) {
              joined.append(", ");
            }
            joined.append(values.get(i));
          }
          respHeaders.put(key.toLowerCase(java.util.Locale.US), joined.toString());
        }
      }

      InputStream stream = status >= 400 ? conn.getErrorStream() : conn.getInputStream();
      byte[] responseBytes = new byte[0];
      if (stream != null) {
        try (InputStream in = stream;
            ByteArrayOutputStream out = new ByteArrayOutputStream()) {
          byte[] buf = new byte[16384];
          int n;
          while ((n = in.read(buf)) > 0) {
            out.write(buf, 0, n);
          }
          responseBytes = out.toByteArray();
        }
      }

      String finalUrl = conn.getURL() != null ? conn.getURL().toString() : urlString;
      String ctHeader = respHeaders.optString("content-type", "");
      byte[] decodedUtf8 = decodeResponseText(responseBytes, ctHeader);
      return new Object[] {
        Integer.valueOf(status),
        statusText,
        respHeaders.toString(),
        responseBytes,
        finalUrl,
        "",
        decodedUtf8
      };
    } catch (Exception err) {
      String msg = err.getMessage() != null ? err.getMessage() : err.getClass().getSimpleName();
      return new Object[] {
        Integer.valueOf(0), "", "{}", new byte[0], urlString, msg, new byte[0]
      };
    } finally {
      if (conn != null) {
        conn.disconnect();
      }
    }
  }
}

package com.reanimatedrewrite.worklets;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.Iterator;
import java.util.List;
import java.util.Map;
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

  private WorkletsHttp() {}

  /**
   * Performs one HTTP request and returns {@code [status, statusText, headersJson, bodyBytes,
   * finalUrl, errorMessage]}.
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
      return new Object[] {
        Integer.valueOf(status), statusText, respHeaders.toString(), responseBytes, finalUrl, ""
      };
    } catch (Exception err) {
      String msg = err.getMessage() != null ? err.getMessage() : err.getClass().getSimpleName();
      return new Object[] {Integer.valueOf(0), "", "{}", new byte[0], urlString, msg};
    } finally {
      if (conn != null) {
        conn.disconnect();
      }
    }
  }
}

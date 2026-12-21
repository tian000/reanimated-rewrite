package com.reanimatedrewrite.worklets;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.URI;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.CharsetDecoder;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.Base64;
import java.util.Iterator;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.atomic.AtomicBoolean;
import javax.net.ssl.SSLSocketFactory;
import org.json.JSONObject;

/**
 * Clean-room HTTP & strict RFC 6455 WebSocket transport for Worklet Runtimes in Bundle Mode.
 *
 * <p>Executed on a background thread spawned by the native engine so network I/O never blocks the
 * React Native JS thread or the Android UI thread.
 */
public final class WorkletsHttp {
  private static final int CONNECT_TIMEOUT_MS = 15000;
  private static final int READ_TIMEOUT_MS = 30000;
  private static final String WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  private static final SecureRandom WS_RANDOM = new SecureRandom();
  private static final ConcurrentHashMap<Integer, Rfc6455Conn> WS_MAP = new ConcurrentHashMap<>();

  // Event kinds matching native WorkletsEngine WebSocket dispatch:
  // 0 = open, 1 = text message, 2 = binary message, 3 = error, 4 = close
  private static native void nativeOnWsEvent(
      int id, int kind, int code, String text, byte[] binary);

  private static final class Rfc6455Conn {
    private static final byte[] POISON = new byte[0];
    final int id;
    final String url;
    final String protocolsHeader;
    final LinkedBlockingQueue<byte[]> writeQueue = new LinkedBlockingQueue<>();
    final AtomicBoolean closed = new AtomicBoolean(false);
    final AtomicBoolean openEmitted = new AtomicBoolean(false);
    final AtomicBoolean closeSent = new AtomicBoolean(false);
    volatile Socket socket;
    volatile OutputStream out;

    Rfc6455Conn(int id, String url, String protocolsHeader) {
      this.id = id;
      this.url = url;
      this.protocolsHeader = protocolsHeader != null ? protocolsHeader : "";
    }

    void fail(String message) {
      WS_MAP.remove(id);
      if (closed.compareAndSet(false, true)) {
        writeQueue.offer(POISON);
        closeSocketQuietly();
        String msg = message != null && !message.isEmpty() ? message : "WebSocket failure";
        nativeOnWsEvent(id, 3, 1006, msg, null);
        nativeOnWsEvent(id, 4, 1006, msg, null);
      }
    }

    void finishClean(int code, String reason) {
      WS_MAP.remove(id);
      if (closed.compareAndSet(false, true)) {
        writeQueue.offer(POISON);
        closeSocketQuietly();
        nativeOnWsEvent(id, 4, code, reason != null ? reason : "", null);
      }
    }

    void closeSocketQuietly() {
      Socket s = socket;
      if (s != null) {
        try {
          s.close();
        } catch (IOException ignored) {
        }
      }
    }

    void startWriterThread(final OutputStream os) {
      Thread writer =
          new Thread(
              () -> {
                try {
                  while (true) {
                    byte[] frame = writeQueue.take();
                    if (frame == POISON) {
                      break;
                    }
                    os.write(frame);
                    os.flush();
                  }
                } catch (Exception err) {
                  if (!closed.get()) {
                    fail(err.getMessage() != null ? err.getMessage() : "WebSocket write failed");
                  }
                }
              },
              "rnw-ws-tx-" + id);
      writer.setDaemon(true);
      writer.start();
    }

    boolean sendFrame(int opcode, byte[] payload) {
      if (closed.get()) {
        return false;
      }
      byte[] data = payload != null ? payload : new byte[0];
      ByteArrayOutputStream frame = new ByteArrayOutputStream(14 + data.length);
      frame.write(0x80 | (opcode & 0x0F));
      int len = data.length;
      if (len <= 125) {
        frame.write(0x80 | len);
      } else if (len <= 65535) {
        frame.write(0x80 | 126);
        frame.write((len >> 8) & 0xFF);
        frame.write(len & 0xFF);
      } else {
        frame.write(0x80 | 127);
        long l = len;
        for (int shift = 56; shift >= 0; shift -= 8) {
          frame.write((int) ((l >>> shift) & 0xFF));
        }
      }
      byte[] mask = new byte[4];
      WS_RANDOM.nextBytes(mask);
      frame.write(mask, 0, 4);
      byte[] masked = new byte[len];
      for (int i = 0; i < len; i++) {
        masked[i] = (byte) (data[i] ^ mask[i & 3]);
      }
      frame.write(masked, 0, len);
      return writeQueue.offer(frame.toByteArray());
    }

    void closeFromClient(int code, String reason) {
      if (!openEmitted.get()) {
        fail("WebSocket closed before connection established");
        return;
      }
      if (!closeSent.compareAndSet(false, true)) {
        return;
      }
      byte[] payload;
      if (code <= 0) {
        payload = new byte[0];
      } else {
        byte[] reasonBytes =
            reason != null && !reason.isEmpty() ? reason.getBytes(StandardCharsets.UTF_8) : new byte[0];
        payload = new byte[2 + reasonBytes.length];
        payload[0] = (byte) ((code >> 8) & 0xFF);
        payload[1] = (byte) (code & 0xFF);
        System.arraycopy(reasonBytes, 0, payload, 2, reasonBytes.length);
      }
      sendFrame(0x8, payload);
    }

    private static int readByteOrThrow(InputStream in) throws IOException {
      int b = in.read();
      if (b < 0) {
        throw new IOException("unexpected EOF");
      }
      return b;
    }

    private static void readFully(InputStream in, byte[] dst) throws IOException {
      int off = 0;
      while (off < dst.length) {
        int n = in.read(dst, off, dst.length - off);
        if (n < 0) {
          throw new IOException("unexpected EOF");
        }
        off += n;
      }
    }

    private static boolean isValidUtf8(byte[] bytes) {
      CharsetDecoder decoder =
          StandardCharsets.UTF_8
              .newDecoder()
              .onMalformedInput(CodingErrorAction.REPORT)
              .onUnmappableCharacter(CodingErrorAction.REPORT);
      try {
        decoder.decode(ByteBuffer.wrap(bytes));
        return true;
      } catch (CharacterCodingException e) {
        return false;
      }
    }

    void runLoop() {
      try {
        URI uri = new URI(url);
        String scheme = uri.getScheme() != null ? uri.getScheme().toLowerCase(Locale.ROOT) : "ws";
        boolean tls = "wss".equals(scheme) || "https".equals(scheme);
        String host = uri.getHost();
        if (host == null || host.isEmpty()) {
          fail("invalid WebSocket host");
          return;
        }
        int port = uri.getPort() > 0 ? uri.getPort() : (tls ? 443 : 80);
        String path = uri.getRawPath();
        if (path == null || path.isEmpty()) {
          path = "/";
        }
        if (uri.getRawQuery() != null && !uri.getRawQuery().isEmpty()) {
          path = path + "?" + uri.getRawQuery();
        }

        Socket s = tls ? SSLSocketFactory.getDefault().createSocket() : new Socket();
        this.socket = s;
        if (closed.get()) {
          closeSocketQuietly();
          return;
        }
        s.connect(new InetSocketAddress(host, port), CONNECT_TIMEOUT_MS);
        s.setTcpNoDelay(true);
        if (closed.get()) {
          closeSocketQuietly();
          return;
        }
        OutputStream os = s.getOutputStream();
        BufferedInputStream in = new BufferedInputStream(s.getInputStream(), 16384);
        this.out = os;

        byte[] keyBytes = new byte[16];
        WS_RANDOM.nextBytes(keyBytes);
        String wsKey = Base64.getEncoder().encodeToString(keyBytes);
        String hostHeader =
            (port == 80 && !tls) || (port == 443 && tls) ? host : (host + ":" + port);

        StringBuilder req = new StringBuilder();
        req.append("GET ").append(path).append(" HTTP/1.1\r\n");
        req.append("Host: ").append(hostHeader).append("\r\n");
        req.append("Upgrade: websocket\r\n");
        req.append("Connection: Upgrade\r\n");
        req.append("Sec-WebSocket-Key: ").append(wsKey).append("\r\n");
        req.append("Sec-WebSocket-Version: 13\r\n");
        if (!protocolsHeader.isEmpty()) {
          req.append("Sec-WebSocket-Protocol: ").append(protocolsHeader).append("\r\n");
        }
        req.append("\r\n");
        os.write(req.toString().getBytes(StandardCharsets.US_ASCII));
        os.flush();

        ByteArrayOutputStream headerBuf = new ByteArrayOutputStream(512);
        int state = 0;
        while (state < 4) {
          int b = in.read();
          if (b < 0) {
            fail("connection closed during handshake");
            return;
          }
          headerBuf.write(b);
          if ((state == 0 || state == 2) && b == '\r') {
            state++;
          } else if ((state == 1 || state == 3) && b == '\n') {
            state++;
          } else {
            state = (b == '\r') ? 1 : 0;
          }
          if (headerBuf.size() > 65536) {
            fail("handshake headers too large");
            return;
          }
        }
        String headerText = new String(headerBuf.toByteArray(), StandardCharsets.ISO_8859_1);
        String[] lines = headerText.split("\r\n");
        if (lines.length == 0 || !lines[0].contains(" 101")) {
          fail("handshake rejected: " + (lines.length > 0 ? lines[0] : "empty"));
          return;
        }
        String negotiatedProto = "";
        String acceptHeader = "";
        for (int i = 1; i < lines.length; i++) {
          int colon = lines[i].indexOf(':');
          if (colon <= 0) {
            continue;
          }
          String k = lines[i].substring(0, colon).trim().toLowerCase(Locale.ROOT);
          String v = lines[i].substring(colon + 1).trim();
          if ("sec-websocket-protocol".equals(k)) {
            negotiatedProto = v;
          } else if ("sec-websocket-accept".equals(k)) {
            acceptHeader = v;
          }
        }
        MessageDigest sha1 = MessageDigest.getInstance("SHA-1");
        String expectedAccept =
            Base64.getEncoder()
                .encodeToString(sha1.digest((wsKey + WS_GUID).getBytes(StandardCharsets.US_ASCII)));
        if (!expectedAccept.equals(acceptHeader)) {
          fail("invalid Sec-WebSocket-Accept");
          return;
        }

        if (closed.get()) {
          closeSocketQuietly();
          return;
        }
        startWriterThread(os);
        openEmitted.set(true);
        nativeOnWsEvent(id, 0, 0, negotiatedProto, null);

        ByteArrayOutputStream fragBuf = null;
        int fragOpcode = -1;
        while (!closed.get()) {
          int b0 = in.read();
          if (b0 < 0) {
            if (closeSent.get()) {
              finishClean(1005, "");
            } else {
              fail("connection closed unexpectedly");
            }
            return;
          }
          int b1 = readByteOrThrow(in);
          boolean fin = (b0 & 0x80) != 0;
          int rsv = (b0 & 0x70);
          int opcode = (b0 & 0x0F);
          boolean masked = (b1 & 0x80) != 0;
          long payloadLen = (b1 & 0x7F);

          if (rsv != 0) {
            fail("protocol error: non-zero RSV bits");
            return;
          }
          if (masked) {
            fail("protocol error: server frame must not be masked");
            return;
          }
          if (payloadLen == 126) {
            int hi = readByteOrThrow(in);
            int lo = readByteOrThrow(in);
            payloadLen = ((hi & 0xFF) << 8) | (lo & 0xFF);
            if (payloadLen < 126) {
              fail("protocol error: non-minimal 16-bit payload length");
              return;
            }
          } else if (payloadLen == 127) {
            long len64 = 0;
            for (int i = 0; i < 8; i++) {
              len64 = (len64 << 8) | (readByteOrThrow(in) & 0xFFL);
            }
            if (len64 < 65536L) {
              fail("protocol error: non-minimal 64-bit payload length");
              return;
            }
            payloadLen = len64;
          }
          if (payloadLen > 32L * 1024L * 1024L) {
            fail("frame payload too large");
            return;
          }
          byte[] payload = new byte[(int) payloadLen];
          readFully(in, payload);

          if (opcode >= 0x8) {
            if (!fin || payloadLen > 125) {
              fail("protocol error: invalid control frame");
              return;
            }
            if (opcode == 0x8) {
              int closeCode = 1005;
              String closeReason = "";
              if (payload.length == 1) {
                fail("protocol error: 1-byte close payload");
                return;
              } else if (payload.length >= 2) {
                closeCode = ((payload[0] & 0xFF) << 8) | (payload[1] & 0xFF);
                if (payload.length > 2) {
                  byte[] rBytes = new byte[payload.length - 2];
                  System.arraycopy(payload, 2, rBytes, 0, rBytes.length);
                  if (!isValidUtf8(rBytes)) {
                    fail("protocol error: invalid UTF-8 in close reason");
                    return;
                  }
                  closeReason = new String(rBytes, StandardCharsets.UTF_8);
                }
              }
              if (closeSent.compareAndSet(false, true)) {
                sendFrame(0x8, payload);
              }
              finishClean(closeCode, closeReason);
              return;
            } else if (opcode == 0x9) {
              sendFrame(0xA, payload);
            } else if (opcode == 0xA) {
              // Pong: ignore.
            } else {
              fail("protocol error: unknown control opcode");
              return;
            }
            continue;
          }

          if (opcode == 0x0) {
            if (fragBuf == null) {
              fail("protocol error: unexpected continuation frame");
              return;
            }
            fragBuf.write(payload);
            if (fin) {
              byte[] full = fragBuf.toByteArray();
              int op = fragOpcode;
              fragBuf = null;
              fragOpcode = -1;
              if (op == 0x1) {
                if (!isValidUtf8(full)) {
                  fail("protocol error: invalid UTF-8 in text frame");
                  return;
                }
                nativeOnWsEvent(id, 1, 0, "", full);
              } else {
                nativeOnWsEvent(id, 2, 0, "", full);
              }
            }
          } else if (opcode == 0x1 || opcode == 0x2) {
            if (fragBuf != null) {
              fail("protocol error: interleaved data frame");
              return;
            }
            if (!fin) {
              fragOpcode = opcode;
              fragBuf = new ByteArrayOutputStream(payload.length);
              fragBuf.write(payload);
            } else if (opcode == 0x1) {
              if (!isValidUtf8(payload)) {
                fail("protocol error: invalid UTF-8 in text frame");
                return;
              }
              nativeOnWsEvent(id, 1, 0, "", payload);
            } else {
              nativeOnWsEvent(id, 2, 0, "", payload);
            }
          } else {
            fail("protocol error: unknown data opcode");
            return;
          }
        }
      } catch (Exception err) {
        if (!closed.get()) {
          fail(err.getMessage() != null ? err.getMessage() : err.getClass().getSimpleName());
        }
      }
    }
  }

  public static void wsConnect(final int id, String url, String protocolsHeader) {
    final Rfc6455Conn conn = new Rfc6455Conn(id, url, protocolsHeader);
    WS_MAP.put(id, conn);
    Thread t = new Thread(conn::runLoop, "rnw-ws-" + id);
    t.setDaemon(true);
    t.start();
  }

  public static boolean wsSendText(int id, byte[] utf8) {
    Rfc6455Conn conn = WS_MAP.get(id);
    return conn != null && conn.sendFrame(0x1, utf8);
  }

  public static boolean wsSendBinary(int id, byte[] data) {
    Rfc6455Conn conn = WS_MAP.get(id);
    return conn != null && conn.sendFrame(0x2, data);
  }

  public static void wsClose(int id, int code, String reason) {
    Rfc6455Conn conn = WS_MAP.get(id);
    if (conn != null) {
      conn.closeFromClient(code, reason);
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

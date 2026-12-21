#!/usr/bin/env node
/**
 * Minimal driver for the upstream ReJest runtime suites, written for this
 * repo. It speaks ReJest's WebSocket protocol (types in
 * ReJest/utils/remoteProtocol.ts): the app connects, sends `hello`, we
 * send `start`, the app streams `log` / `suiteFinished` and ends with
 * `done` (or `error`).
 *
 * Usage:
 *   node device/scripts/run-suites.mjs --platform ios|android [--library worklets|reanimated]
 *        [--only "suite a,suite b"] [--full] [--port 8082] [--timeout-min 30]
 *        [--impl baseline] [--no-launch] [--out results/compat-<platform>-<library>-<impl>.json]
 *
 * The app must already be installed (see device/README.md). By default the
 * driver launches it; with --no-launch, start it yourself.
 */
import { execFileSync } from 'node:child_process';
import { createWriteStream, mkdirSync, writeFileSync } from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { parseArgs } from 'node:util';
import { createRequire } from 'node:module';

const APP_DIR = path.resolve(import.meta.dirname, '../app');
const require = createRequire(path.join(APP_DIR, 'package.json'));
const { WebSocketServer } = require('ws');

const IOS_BUNDLE_ID = 'org.reactjs.native.example.BenchApp';
const ANDROID_PACKAGE = 'com.benchapp';

const { values } = parseArgs({
  options: {
    platform: { type: 'string' },
    library: { type: 'string', default: 'worklets' },
    only: { type: 'string' },
    full: { type: 'boolean', default: false },
    port: { type: 'string', default: '8082' },
    'timeout-min': { type: 'string', default: '30' },
    impl: { type: 'string', default: 'baseline' },
    launch: { type: 'boolean', default: true },
    'no-launch': { type: 'boolean', default: false },
    udid: { type: 'string', default: 'booted' },
    serial: { type: 'string' },
    out: { type: 'string' },
  },
});

const platform = values.platform;
if (platform !== 'ios' && platform !== 'android') {
  console.error('--platform ios|android is required');
  process.exit(2);
}
const port = Number(values.port);
const stamp = new Date().toISOString().replace(/[:.]/g, '-');
const out =
  values.out ?? path.resolve(import.meta.dirname, '../../results', `compat-${platform}-${values.library}-${values.impl}-${stamp}.json`);
mkdirSync(path.dirname(out), { recursive: true });
const logFile = out.replace(/\.json$/, '.log');
const log = createWriteStream(logFile);

function adb(...args) {
  const prefix = values.serial ? ['-s', values.serial] : [];
  return execFileSync('adb', [...prefix, ...args], { encoding: 'utf8' });
}

function launch() {
  if (values['no-launch'] || !values.launch) return;
  if (platform === 'ios') {
    try {
      execFileSync('xcrun', ['simctl', 'terminate', values.udid, IOS_BUNDLE_ID], { stdio: 'ignore' });
    } catch {}
    execFileSync('xcrun', ['simctl', 'launch', values.udid, IOS_BUNDLE_ID], { stdio: 'inherit' });
  } else {
    adb('reverse', `tcp:${port}`, `tcp:${port}`);
    adb('shell', 'am', 'force-stop', ANDROID_PACKAGE);
    adb('shell', 'am', 'start', '-n', `${ANDROID_PACKAGE}/.MainActivity`);
  }
}

const startedAt = Date.now();
const suitesDone = [];
let hello = null;

const ECHO_TEXT = 'Zażółć gęślą jaźń — 中文字 — 🦄';
const wsCloseRecords = new Map();

function handleEchoHttp(req, res) {
  const url = new URL(req.url ?? '/', `http://${req.headers.host ?? 'localhost'}`);
  const pathname = url.pathname;
  if (pathname === '/echo/json') {
    const body = JSON.stringify({ id: 1, title: ECHO_TEXT, completed: false });
    res.writeHead(200, { 'Content-Type': 'application/json; charset=utf-8', 'Content-Length': Buffer.byteLength(body) });
    res.end(body);
    return;
  }
  if (pathname === '/echo/text') {
    const body = Buffer.from(ECHO_TEXT, 'utf8');
    res.writeHead(200, { 'Content-Type': 'text/plain; charset=utf-8', 'Content-Length': body.length });
    res.end(body);
    return;
  }
  if (pathname === '/echo/binary') {
    const size = Math.max(0, Math.min(4 * 1024 * 1024, Number(url.searchParams.get('size') ?? 1024)));
    const buf = Buffer.alloc(size);
    for (let i = 0; i < size; i += 1) buf[i] = i & 0xff;
    res.writeHead(200, { 'Content-Type': 'application/octet-stream', 'Content-Length': buf.length });
    res.end(buf);
    return;
  }
  if (pathname === '/echo/status') {
    const code = Math.max(100, Math.min(599, Number(url.searchParams.get('code') ?? 200)));
    const body = Buffer.from(`status ${code}`, 'utf8');
    res.writeHead(code, { 'Content-Type': 'text/plain; charset=utf-8', 'Content-Length': body.length });
    res.end(body);
    return;
  }
  if (pathname === '/echo/body') {
    const chunks = [];
    req.on('data', (c) => chunks.push(c));
    req.on('end', () => {
      const buf = Buffer.concat(chunks);
      const payload = JSON.stringify({
        method: req.method ?? 'POST',
        contentType: req.headers['content-type'] ?? '',
        contentLength: req.headers['content-length'] ?? null,
        headers: req.headers,
        body: buf.toString('utf8'),
        byteLength: buf.length,
        bytes: buf.length <= 4096 ? Array.from(buf) : [],
        base64: buf.length <= 4096 ? buf.toString('base64') : '',
      });
      res.writeHead(200, {
        'Content-Type': 'application/json; charset=utf-8',
        'Content-Length': Buffer.byteLength(payload),
      });
      res.end(payload);
    });
    return;
  }
  if (pathname === '/echo/delay') {
    const ms = Math.max(0, Math.min(30_000, Number(url.searchParams.get('ms') ?? 100)));
    const timer = setTimeout(() => {
      if (!res.writableEnded) {
        const body = Buffer.from('delayed', 'utf8');
        res.writeHead(200, { 'Content-Type': 'text/plain', 'Content-Length': body.length });
        res.end(body);
      }
    }, ms);
    req.on('close', () => clearTimeout(timer));
    return;
  }
  if (pathname === '/echo/redirect') {
    const to = url.searchParams.get('to') ?? '/echo/text';
    res.writeHead(302, { Location: to });
    res.end();
    return;
  }
  if (pathname === '/echo/headers') {
    res.writeHead(200, {
      'Content-Type': 'text/plain; charset=utf-8',
      'X-Dup': ['one', 'two'],
      'X-Mixed': 'value',
    });
    res.end('ok');
    return;
  }
  if (pathname === '/echo/echo-headers') {
    const body = JSON.stringify(req.headers);
    res.writeHead(200, { 'Content-Type': 'application/json; charset=utf-8', 'Content-Length': Buffer.byteLength(body) });
    res.end(body);
    return;
  }
  if (pathname === '/echo/set-cookie') {
    res.writeHead(200, { 'Set-Cookie': 'worklets_test=1; Path=/', 'Content-Type': 'text/plain' });
    res.end('ok');
    return;
  }
  if (pathname === '/echo/chunked') {
    res.writeHead(200, { 'Content-Type': 'text/plain; charset=utf-8', 'Transfer-Encoding': 'chunked' });
    res.write('chunk-one');
    res.end('chunk-two');
    return;
  }
  if (pathname === '/echo/latin1') {
    const buf = Buffer.from([0x92]);
    res.writeHead(200, { 'Content-Type': 'text/plain; charset=iso-8859-1', 'Content-Length': buf.length });
    res.end(buf);
    return;
  }
  if (pathname === '/echo/invalid-utf8') {
    const buf = Buffer.from([0x61, 0xff, 0x62]);
    res.writeHead(200, { 'Content-Type': 'text/plain; charset=utf-8', 'Content-Length': buf.length });
    res.end(buf);
    return;
  }
  if (pathname === '/echo/shift-jis') {
    const malformed = url.searchParams.get('malformed') === '1';
    const buf = Buffer.from(malformed ? [0x93, 0xfa, 0x96, 0x7b, 0x93] : [0x93, 0xfa, 0x96, 0x7b]);
    res.writeHead(200, { 'Content-Type': 'text/plain; charset=shift_jis', 'Content-Length': buf.length });
    res.end(buf);
    return;
  }
  if (pathname === '/echo/utf8-cases') {
    const c = url.searchParams.get('case') ?? '';
    const charsetParam = url.searchParams.get('charset') ?? 'utf-8';
    const table = {
      replacement: [0x61, 0xff, 0x62],
      'valid-prefix': [0xc2, 0x41],
      truncated: [0xe2, 0x82],
      overlong: [0xc0, 0xaf],
      surrogate: [0xed, 0xa0, 0x80],
      'bom-utf8': [0xef, 0xbb, 0xbf, 0x63, 0x61, 0x66, 0xc3, 0xa9],
      'bom-utf16le': [0xff, 0xfe, 0x68, 0x00, 0x69, 0x00],
      'bom-utf16be': [0xfe, 0xff, 0x00, 0x68, 0x00, 0x69],
      'utf16le-surrogate-pair': [0xff, 0xfe, 0x3d, 0xd8, 0x84, 0xde],
      'utf16le-lone-surrogate': [0xff, 0xfe, 0x00, 0xd8, 0x69, 0x00],
      'utf16le-odd-length': [0xff, 0xfe, 0x68, 0x00, 0x69],
      'four-byte': [0xf0, 0x9f, 0xa6, 0x84],
    };
    const arr = table[c];
    if (!arr) {
      res.writeHead(404, { 'Content-Type': 'text/plain' });
      res.end('unknown case');
      return;
    }
    const buf = Buffer.from(arr);
    res.writeHead(200, {
      'Content-Type': `text/plain; charset=${charsetParam}`,
      'Content-Length': buf.length,
    });
    res.end(buf);
    return;
  }
  if (pathname === '/echo/ws-close') {
    const key = url.searchParams.get('key') ?? '';
    const rec = wsCloseRecords.get(key) ?? null;
    const body = JSON.stringify(rec);
    res.writeHead(rec ? 200 : 404, { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body) });
    res.end(body);
    return;
  }
  res.writeHead(404, { 'Content-Type': 'text/plain' });
  res.end('not found');
}

const server = http.createServer(handleEchoHttp);
const wss = new WebSocketServer({ noServer: true });
const echoWss = new WebSocketServer({ noServer: true });
echoWss.on('connection', (ws, req) => {
  const url = new URL(req.url ?? '/', `http://${req.headers.host ?? 'localhost'}`);
  const closeKey = url.searchParams.get('record') ?? url.searchParams.get('key') ?? url.searchParams.get('closeKey');
  const serverCloseCode = url.searchParams.get('close');
  const serverCloseReason = url.searchParams.get('reason') ?? '';
  const rawFrame = url.searchParams.get('rawFrame');
  const invalidUtf8 = url.searchParams.get('invalidUtf8') === '1';
  if (rawFrame === 'non-minimal-16') {
    setTimeout(() => {
      try { ws._socket?.write(Buffer.from([0x81, 126, 0x00, 0x02, 0x68, 0x69])); } catch {}
    }, 10);
  } else if (rawFrame === 'non-minimal-64') {
    setTimeout(() => {
      try { ws._socket?.write(Buffer.from([0x81, 127, 0, 0, 0, 0, 0, 0, 0, 2, 0x68, 0x69])); } catch {}
    }, 10);
  } else if (invalidUtf8) {
    setTimeout(() => {
      try { ws._socket?.write(Buffer.from([0x81, 0x02, 0xff, 0xfe])); } catch {}
    }, 10);
  } else if (serverCloseCode !== null) {
    setTimeout(() => {
      if (ws.readyState === ws.OPEN) ws.close(Number(serverCloseCode), serverCloseReason);
    }, 20);
  }
  ws.on('message', (data, isBinary) => {
    if (ws.readyState === ws.OPEN) ws.send(data, { binary: isBinary });
  });
  ws.on('close', (code, reason) => {
    if (closeKey) wsCloseRecords.set(closeKey, { code, reason: reason.toString('utf8') });
  });
});
server.on('upgrade', (req, socket, head) => {
  const url = new URL(req.url ?? '/', `http://${req.headers.host ?? 'localhost'}`);
  if (url.pathname === '/echo/ws') {
    const delayUpgrade = Number(url.searchParams.get('delayUpgrade') ?? 0);
    if (delayUpgrade > 0) {
      setTimeout(() => {
        if (!socket.destroyed) {
          echoWss.handleUpgrade(req, socket, head, (ws) => echoWss.emit('connection', ws, req));
        }
      }, delayUpgrade);
    } else {
      echoWss.handleUpgrade(req, socket, head, (ws) => echoWss.emit('connection', ws, req));
    }
  } else {
    wss.handleUpgrade(req, socket, head, (ws) => wss.emit('connection', ws, req));
  }
});
server.listen(port);
console.log(`[driver] listening on ws://0.0.0.0:${port} (${platform}, ${values.library}, impl=${values.impl})`);

const timeout = setTimeout(() => finish({ type: 'error', message: `timed out after ${values['timeout-min']} min` }), Number(values['timeout-min']) * 60_000);

function finish(result) {
  clearTimeout(timeout);
  const report = {
    platform,
    library: values.library,
    impl: values.impl,
    only: values.only?.split(',').map((s) => s.trim()) ?? null,
    full: values.full,
    device: hello ? { platform: hello.platform, platformVersion: hello.platformVersion } : null,
    declaredSuites: hello?.suites ?? [],
    suitesFinished: suitesDone,
    wallMs: Date.now() - startedAt,
    result,
  };
  writeFileSync(out, JSON.stringify(report, null, 2) + '\n');
  log.end();
  if (result.type === 'done') {
    console.log(`[driver] passed ${result.passed}, failed ${result.failed}, skipped ${result.skipped} in ${(result.durationMs / 1000).toFixed(1)} s`);
    for (const f of result.failures ?? []) console.log(`  ✖ ${f.suite} › ${f.name}: ${(f.errors[0] ?? '').split('\n')[0]}`);
  } else {
    console.log(`[driver] ${result.type}: ${result.message ?? ''}`);
  }
  console.log(`[driver] wrote ${path.relative(process.cwd(), out)} and ${path.relative(process.cwd(), logFile)}`);
  wss.close();
  echoWss.close();
  server.close();
  process.exit(result.type === 'done' ? 0 : 1);
}

// A reload drops the connection and reconnects within seconds; a crash never reconnects.
const RECONNECT_GRACE_MS = 30_000;
let disconnectTimer = null;

wss.on('connection', (socket) => {
  if (disconnectTimer) {
    clearTimeout(disconnectTimer);
    disconnectTimer = null;
  }
  socket.on('close', () => {
    disconnectTimer = setTimeout(
      () => finish({ type: 'error', message: `app disconnected and did not reconnect within ${RECONNECT_GRACE_MS / 1000} s (crashed?). Check ~/Library/Logs/DiagnosticReports (iOS) or adb logcat (Android).` }),
      RECONNECT_GRACE_MS
    );
  });
  socket.on('message', (raw) => {
    let msg;
    try {
      msg = JSON.parse(String(raw));
    } catch {
      return;
    }
    switch (msg.type) {
      case 'hello': {
        hello = msg;
        console.log(`[driver] ${msg.library} app on ${msg.platform} ${msg.platformVersion}; ${msg.suites.length} suites declared`);
        const start = { type: 'start', full: values.full };
        if (values.only) start.only = values.only.split(',').map((s) => s.trim());
        socket.send(JSON.stringify(start));
        break;
      }
      case 'log':
        log.write(`[${msg.level}] ${msg.args.join(' ')}\n`);
        break;
      case 'suiteFinished':
        suitesDone.push(msg.name);
        console.log(`[driver] suite finished: ${msg.name}`);
        break;
      case 'reload':
        // Dev-only reload suites: accept and keep waiting for the app to reconnect.
        socket.send(JSON.stringify({ type: 'reloadAccepted' }));
        break;
      case 'done':
      case 'error':
        finish(msg);
        break;
    }
  });
});

launch();

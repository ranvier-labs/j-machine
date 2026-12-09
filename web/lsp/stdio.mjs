// Content-Length framed JSON-RPC transport for editors outside the browser.
import { readFile } from 'node:fs/promises';
import { pathToFileURL } from 'node:url';
import { CompilerWasm, createReusableCompiler } from '../site/runtime.js';
import { LanguageServer } from '../site/language.js';

export const MAX_HEADER_BYTES = 16 * 1024;
export const MAX_CONTENT_BYTES = 8 * 1024 * 1024;

export function createStdioTransport({ compile, send, onExit = code => process.exit(code), onProtocolError }) {
  let compileQueue = Promise.resolve();
  const runCompile = fn => {
    const task = compileQueue.then(fn, fn);
    compileQueue = task.catch(() => {});
    return task;
  };

  const server = new LanguageServer({
    compile: (source, nodes, mesh) => runCompile(() => compile(source, nodes, mesh)),
    publish: send,
  });

  let buffer = Buffer.alloc(0);
  let fastQueue = Promise.resolve();
  let inFlight = new Set();

  const track = promise => {
    inFlight.add(promise);
    promise.finally(() => inFlight.delete(promise));
    return promise;
  };

  const dispatchPayload = payload => {
    let message;
    try {
      message = JSON.parse(payload);
    } catch {
      send({ jsonrpc: '2.0', id: null, error: { code: -32700, message: 'Parse error' } });
      return;
    }

    if (message?.method === 'jmc/compile') {
      const snapshot = fastQueue.catch(() => {});
      track(snapshot.then(async () => {
        const response = await server.receive(message);
        if (response) send(response);
      }).catch(error => {
        if (Object.hasOwn(message, 'id')) {
          send({ jsonrpc: '2.0', id: message.id, error: { code: -32603, message: String(error?.message ?? error) } });
        }
      }));
      return;
    }

    fastQueue = track(fastQueue.then(async () => {
      const response = await server.receive(message);
      if (response) send(response);
      if (message?.method === 'exit') onExit(server.shutdown ? 0 : 1);
    }).catch(error => {
      if (message && Object.hasOwn(message, 'id')) {
        send({ jsonrpc: '2.0', id: message.id, error: { code: -32603, message: String(error?.message ?? error) } });
      }
    }));
  };

  const fail = reason => {
    if (onProtocolError) { onProtocolError(new Error(reason)); return false; }
    console.error(reason);
    onExit(1);
    return false;
  };

  const feed = chunk => {
    buffer = Buffer.concat([buffer, Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk)]);
    while (true) {
      const boundary = buffer.indexOf('\r\n\r\n');
      if (boundary < 0) {
        if (buffer.length > MAX_HEADER_BYTES) return fail('LSP header exceeds 16 KiB limit');
        break;
      }
      if (boundary > MAX_HEADER_BYTES) return fail('LSP header exceeds 16 KiB limit');
      const lengthMatch = buffer.subarray(0, boundary).toString('ascii').match(/(?:^|\r\n)Content-Length:\s*(\d+)/i);
      const length = lengthMatch ? Number(lengthMatch[1]) : NaN;
      if (!Number.isSafeInteger(length) || length < 0 || length > MAX_CONTENT_BYTES) {
        return fail('Invalid LSP frame');
      }
      const end = boundary + 4 + length;
      if (buffer.length < end) break;
      const payload = buffer.subarray(boundary + 4, end).toString('utf8');
      buffer = buffer.subarray(end);
      dispatchPayload(payload);
    }
    return true;
  };

  const drain = async () => {
    await fastQueue.catch(() => {});
    await Promise.allSettled([...inFlight]);
    await compileQueue.catch(() => {});
  };

  return { feed, drain, server, dispose: () => server.dispose() };
}

if (process.argv[1] && pathToFileURL(process.argv[1]).href === import.meta.url) {
  console.debug = (...args) => console.error(...args);
  const compilerModule = await WebAssembly.compile(await readFile(new URL('../dist/compiler.wasm', import.meta.url)));
  const compiler = createReusableCompiler(() => CompilerWasm.fromBytes(compilerModule));
  function send(message) {
    const json = JSON.stringify(message);
    process.stdout.write(`Content-Length: ${Buffer.byteLength(json)}\r\n\r\n${json}`);
  }
  const transport = createStdioTransport({
    compile: (source, nodes, mesh) => compiler.compile(source, nodes, mesh),
    send,
  });
  process.stdin.on('data', chunk => { transport.feed(chunk); });
  process.stdin.on('end', () => transport.drain().finally(() => transport.dispose()));
}

import { CompilerWasm, createReusableCompiler } from './runtime.js';
import { LanguageServer } from './language.js';

const FAST_METHODS = new Set([
  'textDocument/didOpen',
  'textDocument/didChange',
  'textDocument/didClose',
  'textDocument/didSave',
  'textDocument/completion',
  'textDocument/hover',
  'textDocument/definition',
  'textDocument/references',
  'textDocument/documentSymbol',
  'workspace/didChangeConfiguration',
  'initialized',
  '$/cancelRequest',
  'shutdown',
  'exit',
]);

// Creates a message handler that decouples fast lexical queries from slow
// compiler validations, reuses a single CompilerWasm instance (recreating only
// on Wasm traps/runtime errors), and never lets a queue error wedge future messages.
export function createWorkerHandler({ getEngine, createCompiler, postMessage, debounce = 350 }) {
  const compiler = createReusableCompiler(async () => {
    const { module } = await getEngine();
    return createCompiler ? createCompiler(module) : CompilerWasm.fromBytes(module);
  });

  // Serialize Wasm compiler calls so the single reused instance is never
  // entered re-entrantly, while keeping errors from wedging the queue.
  let compileQueue = Promise.resolve();
  const runCompile = fn => {
    const task = compileQueue.then(fn, fn);
    compileQueue = task.catch(() => {});
    return task;
  };

  const server = new LanguageServer({
    debounce,
    compile: (source, nodes, mesh) => runCompile(() => compiler.compile(source, nodes, mesh)),
    publish: message => postMessage(message),
  });

  // Fast queue preserves arrival order for document edits and lexical queries
  // without blocking behind in-flight compilations.
  let fastQueue = Promise.resolve();
  const enqueueFast = fn => {
    fastQueue = fastQueue.then(fn).catch(() => {});
    return fastQueue;
  };

  const handleMessage = data => {
    if (!data || typeof data !== 'object') return Promise.resolve();
    const method = data.method;

    if (method === 'jmc/compilerIdentity') {
      return Promise.resolve().then(async () => {
        try {
          const { identity } = await getEngine();
          postMessage({ jsonrpc: '2.0', id: data.id, result: identity });
        } catch (error) {
          postMessage({ jsonrpc: '2.0', id: data.id, error: { code: -32603, message: String(error?.message ?? error) } });
        }
      }).catch(() => {});
    }

    if (method === 'jmc/compileSource') {
      return runCompile(async () => {
        try {
          const { source, nodes, mesh } = data.params ?? {};
          if (typeof source !== 'string' || ![2, 4, 16, 512].includes(nodes) || typeof mesh !== 'string') {
            throw new Error('Invalid build compiler request.');
          }
          const image = await compiler.compile(source, nodes, mesh);
          postMessage({ jsonrpc: '2.0', id: data.id, result: { image } });
        } catch (error) {
          postMessage({ jsonrpc: '2.0', id: data.id, error: { code: -32603, message: String(error?.message ?? error) } });
        }
      }).catch(() => {});
    }

    if (method === 'jmc/compile') {
      // Wait for prior document edits to land in server.documents, then compile
      // without holding fastQueue open for subsequent hover/completion requests.
      const snapshot = fastQueue.catch(() => {});
      return snapshot.then(async () => {
        const response = await server.receive(data);
        if (response) postMessage(response);
      }).catch(error => {
        if (Object.hasOwn(data, 'id')) {
          postMessage({ jsonrpc: '2.0', id: data.id, error: { code: -32603, message: String(error?.message ?? error) } });
        }
      });
    }

    if (method === 'initialize') {
      return enqueueFast(async () => {
        try {
          await getEngine();
        } catch (error) {
          postMessage({ jsonrpc: '2.0', id: data.id, error: { code: -32603, message: String(error?.message ?? error) } });
          return;
        }
        const response = await server.receive(data);
        if (response) postMessage(response);
      });
    }

    if (FAST_METHODS.has(method)) {
      return enqueueFast(async () => {
        try {
          const response = await server.receive(data);
          if (response) postMessage(response);
        } catch (error) {
          if (Object.hasOwn(data, 'id')) {
            postMessage({ jsonrpc: '2.0', id: data.id, error: { code: -32603, message: String(error?.message ?? error) } });
          }
        }
      });
    }

    return enqueueFast(async () => {
      try {
        const response = await server.receive(data);
        if (response) postMessage(response);
      } catch (error) {
        if (Object.hasOwn(data, 'id')) {
          postMessage({ jsonrpc: '2.0', id: data.id, error: { code: -32603, message: String(error?.message ?? error) } });
        }
      }
    });
  };

  return { handleMessage, server, compiler, dispose: () => server.dispose() };
}

if (typeof self !== 'undefined' && typeof self.postMessage === 'function' && typeof self.location !== 'undefined') {
  const engine = fetch(new URL(`./compiler.wasm?v=${globalThis.__JM_BUILD_ID__ ?? 'dev'}`, self.location.href)).then(async response => {
    if (!response.ok) throw new Error(`compiler.wasm: HTTP ${response.status}`);
    const bytes = await response.arrayBuffer();
    const [module, digest] = await Promise.all([WebAssembly.compile(bytes), crypto.subtle.digest('SHA-256', bytes)]);
    return { module, identity: [...new Uint8Array(digest)].map(byte => byte.toString(16).padStart(2, '0')).join('') };
  });
  engine.catch(() => {});

  const handler = createWorkerHandler({
    getEngine: () => engine,
    postMessage: message => self.postMessage(message),
  });
  self.onmessage = ({ data }) => { handler.handleMessage(data); };
}

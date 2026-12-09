import test from 'node:test';
import assert from 'node:assert/strict';
import { parseImageRecords, parseImage, parseImageDebugInfo, findImageAddressLine } from '../site/core/image-format.js';
import { createReusableCompiler } from '../site/runtime.js';
import { NetworkTrace } from '../site/network/trace.js';
import { indexDocument, LanguageServer, positionAt, offsetAt } from '../site/language.js';
import { createWorkerHandler } from '../site/language.worker.js';
import { createStdioTransport, MAX_HEADER_BYTES } from '../lsp/stdio.mjs';
import { VirtualFilesystem, FILESYSTEM_KEY } from '../site/core/filesystem.js';
import { IDE } from '../site/core/ide.js';
import { observe, flushObservers } from '../site/windows/common.js';
import { renderMarkdown, ideLink } from '../site/documentation/markdown.js';
import { documentationWindow } from '../site/windows/documentation.js';
import { tutorialWindow } from '../site/windows/tutorial.js';
import { STEPS } from '../site/tutorial/steps.js';
import { TOPICS, blocks, inline, linkTarget } from '../site/documentation/manual.js';
import { readFramebuffer } from '../site/graphics/framebuffer.js';

function createMiniDom() {
  class Node {
    constructor(tag) {
      this.tagName = tag.toUpperCase();
      this.children = [];
      this.parentNode = null;
      this.attributes = new Map();
      this.dataset = {};
      this.style = {};
      this.className = '';
      this.classList = {
        toggle: (name, force) => {
          const set = new Set(this.className.split(/\s+/).filter(Boolean));
          if (force === undefined ? set.has(name) : !force) set.delete(name);
          else set.add(name);
          this.className = [...set].join(' ');
        },
        contains: name => this.className.split(/\s+/).includes(name),
      };
      this.textContent = '';
      this.value = '';
      this.hidden = false;
      this.scrollTop = 0;
      this.tabIndex = -1;
      this._connected = true;
    }
    get isConnected() {
      let cur = this;
      while (cur) {
        if (cur._connected === false) return false;
        cur = cur.parentNode;
      }
      return true;
    }
    set isConnected(v) { this._connected = v; }
    append(...nodes) {
      for (const n of nodes) {
        const child = typeof n === 'string' ? { nodeType: 3, textContent: n, parentNode: this } : n;
        child.parentNode = this;
        this.children.push(child);
      }
    }
    replaceChildren(...nodes) {
      this.children = [];
      this.append(...nodes);
    }
    setAttribute(k, v) { this.attributes.set(k, String(v)); }
    getAttribute(k) { return this.attributes.get(k) ?? null; }
    closest(selector) {
      if (selector === '[hidden]') {
        let cur = this;
        while (cur) { if (cur.hidden) return cur; cur = cur.parentNode; }
      }
      return null;
    }
    querySelector(selector) {
      if (selector.startsWith('#')) {
        const id = selector.slice(1);
        const walk = node => {
          if (node.id === id) return node;
          for (const c of node.children ?? []) { const hit = walk(c); if (hit) return hit; }
          return null;
        };
        return walk(this);
      }
      return null;
    }
    querySelectorAll(tag) {
      const target = tag.toUpperCase(), out = [];
      const walk = node => {
        if (node.tagName === target) out.push(node);
        for (const c of node.children ?? []) walk(c);
      };
      walk(this);
      return out;
    }
    getBoundingClientRect() { return { top: 0, left: 0, width: 100, height: 100 }; }
    focus() {}
    select() {}
  }
  const doc = {
    activeElement: null,
    createElement: tag => new Node(tag),
    createTextNode: text => ({ nodeType: 3, textContent: String(text), parentNode: null }),
  };
  return { doc, Node };
}

function withMiniDom(fn) {
  const prevDoc = globalThis.document;
  const prevRaf = globalThis.requestAnimationFrame;
  const prevCaf = globalThis.cancelAnimationFrame;
  const { doc, Node } = createMiniDom();
  globalThis.document = doc;
  globalThis.requestAnimationFrame = cb => setTimeout(cb, 0);
  globalThis.cancelAnimationFrame = id => clearTimeout(id);
  try {
    return fn({ doc, Node });
  } finally {
    globalThis.document = prevDoc;
    globalThis.requestAnimationFrame = prevRaf;
    globalThis.cancelAnimationFrame = prevCaf;
  }
}

test('markdown.js and documentationWindow render external https:// links with rel=noopener noreferrer and no crash', () => {
  withMiniDom(({ doc }) => {
    const ide = {
      perform: fn => fn(),
      openFile: () => {},
      services: { openDocumentation: () => {}, command: () => {}, insertListener: () => {} },
    };
    const container = doc.createElement('div');
    const link = ideLink(ide);
    renderMarkdown(container, 'See [AIM-1069](https://example.org/aim1069) and [Build](doc:build).\n\n## Section One\n\n```listener\nls /home/user\n```', {
      link,
      headingId: b => `h-${b.id}`,
      onCode: (block, parent) => {
        if (block.language === 'listener') parent.append(doc.createElement('button'));
      },
    });
    const anchors = container.querySelectorAll('a');
    assert.equal(anchors.length, 2);
    assert.equal(anchors[0].href, 'https://example.org/aim1069');
    assert.equal(anchors[0].target, '_blank');
    assert.equal(anchors[0].rel, 'noopener noreferrer');
    assert.equal(container.querySelector('#h-section-one')?.textContent, 'Section One');
    assert.equal(container.querySelectorAll('button').length, 1);

    // Temporarily inject an external link into a topic body to verify documentationWindow does not crash.
    const welcome = TOPICS.find(t => t.id === 'welcome');
    const originalBody = welcome.body;
    welcome.body = `${originalBody}\n\nExternal reference: [Spec](https://example.org/mdp-v11).`;
    try {
      const win = documentationWindow(ide);
      const external = win.element.querySelectorAll('a').find(a => a.href === 'https://example.org/mdp-v11');
      assert.ok(external, 'documentationWindow must render external https:// links');
      assert.equal(external.rel, 'noopener noreferrer');
      assert.equal(external.target, '_blank');
    } finally {
      welcome.body = originalBody;
    }
  });
});

test('parseImageRecords strictly validates fields with line-numbered errors and parses debug annotations', () => {
  const valid = [
    '# header comment',
    '* 00100 10000002a # global counter[0]',
    '0 00200 c00000001 # NOP | @source 12:3',
    '1 00300 000000000',
  ].join('\n');
  const records = parseImageRecords(valid, 2);
  assert.equal(records.length, 3);
  assert.equal(records[0].node, null);
  assert.equal(parseImage(valid, 2).length, 4);

  const info = parseImageDebugInfo(valid);
  assert.equal(info.globals[0].name, 'counter[0]');
  assert.equal(info.globals[0].address, 0x100);
  assert.equal(info.locations.get(0x200)?.line, 12);
  assert.equal(info.locations.get(0x200)?.column, 3);
  assert.equal(findImageAddressLine(valid, 0x200), 3);

  assert.throws(() => parseImageRecords('0 12zz 1', 2), /image line 1: invalid address/);
  assert.throws(() => parseImageRecords('0foo 00001 1', 2), /image line 1: invalid node/);
  assert.throws(() => parseImageRecords('\n0 00001 0x1', 2), /image line 2: invalid word/);
  assert.throws(() => parseImageRecords('\n\n0 00001 garbage', 2), /image line 3: invalid word/);
  assert.throws(() => parseImageRecords('2 00001 1', 2), /image line 1: node out of range/);
  assert.throws(() => parseImageRecords('0 100000 1', 2), /image line 1: address out of range/);
  assert.throws(() => parseImageRecords('0 00001 1000000000', 2), /image line 1: word out of range/);
});

test('NetworkTrace uses unsigned 32-bit fields, validates imports strictly, and scrubs fast via checkpoints', () => {
  const trace = new NetworkTrace('2x1x1');
  trace.protocolHandlers.set(0x1000, '__mdc_spawn');
  const pkt = { id: 1, handler: 0x1000, words: [0, 0x80000005, 0, 0x80000002, 0, 0x400, 0] };
  trace.decodeMessage(pkt);
  assert.equal(pkt.functionId, 0x80000005);
  assert.equal(pkt.returnWords, 0x80000002);
  assert.ok(pkt.functionId > 0 && pkt.returnWords > 0);

  // Build > 4,500 events so checkpoints (every 2,000 events) are exercised.
  const batch = [];
  for (let cycle = 1; cycle <= 4500; cycle++) {
    batch.push({ cycle, kind: 2, node: 0, port: 2, priority: 0, aux: 0, value: cycle & 0x3ffff, flags: cycle % 5 === 0 ? 1 : 0, ip: 0, extra: 0 });
    if (cycle % 500 === 0) {
      batch.push({ cycle, kind: 11, node: 0, port: 0, priority: 0, aux: 1024, value: cycle / 500, flags: 0, ip: 0, extra: 0 });
    }
  }
  trace.consume(batch);
  const midState = trace.stateAt(2500);
  assert.ok(trace.checkpoints.length >= 2, 'checkpoints should be populated');
  assert.equal(midState.links[0].flits, 2500);
  assert.equal(midState.queues[0].occupancy, 5);
  const lateState = trace.stateAt(4200);
  assert.equal(lateState.links[0].flits, 4200);
  assert.equal(lateState.queues[0].occupancy, 8);

  // Per-packet send-word indexing via packetAt without full event scans.
  const pktTrace = new NetworkTrace('2x1x1');
  pktTrace.consume([
    { cycle: 10, kind: 6, node: 0, port: 0, priority: 0, aux: 0, value: 1, flags: 2, ip: 0x100, extra: 0 },
    { cycle: 11, kind: 6, node: 0, port: 0, priority: 0, aux: 0, value: 0x100000001, flags: 0, ip: 0x101, extra: 0 },
    { cycle: 15, kind: 6, node: 0, port: 0, priority: 0, aux: 0, value: 0x100000002, flags: 1, ip: 0x102, extra: 0 },
  ]);
  assert.deepEqual(pktTrace.packetAt(1, 11).words, [0x100000001]);
  assert.deepEqual(pktTrace.packetAt(1, 15).words, [0x100000001, 0x100000002]);

  // Strict .jmtrace import validation and clean copying.
  const exported = JSON.parse(pktTrace.export());
  exported.packets[0].extraInjectedProp = 'should-be-stripped';
  const imported = NetworkTrace.import(JSON.stringify(exported));
  assert.equal(imported.packets.get(1).extraInjectedProp, undefined);
  assert.deepEqual(imported.packetAt(1, 11).words, [0x100000001]);

  const badHandler = JSON.parse(pktTrace.export());
  badHandler.packets[0].handler = 0x100000;
  assert.throws(() => NetworkTrace.import(JSON.stringify(badHandler)), /invalid/i);

  const badReturnAddr = JSON.parse(pktTrace.export());
  badReturnAddr.packets[0].returnAddress = -1;
  assert.throws(() => NetworkTrace.import(JSON.stringify(badReturnAddr)), /invalid/i);

  const badResult = JSON.parse(pktTrace.export());
  badResult.packets[0].result = 'not-a-number';
  assert.throws(() => NetworkTrace.import(JSON.stringify(badResult)), /invalid/i);

  const badFutureWrite = JSON.parse(pktTrace.export());
  badFutureWrite.futureWrites = [{ node: 0, aux: 0x100000, value: 1, before: 0, cycle: 1 }];
  assert.throws(() => NetworkTrace.import(JSON.stringify(badFutureWrite)), /invalid/i);

  const badFutureBefore = JSON.parse(pktTrace.export());
  badFutureBefore.futureWrites = [{ node: 0, aux: 0x300, value: 1, before: 'oops', cycle: 1 }];
  assert.throws(() => NetworkTrace.import(JSON.stringify(badFutureBefore)), /invalid/i);

  const badFutureWait = JSON.parse(pktTrace.export());
  badFutureWait.futureWaits = [{ node: 0, aux: 1, value: 1, token: 'bad', ip: 0, cycle: 1 }];
  assert.throws(() => NetworkTrace.import(JSON.stringify(badFutureWait)), /invalid/i);
});

test('language.js indexes #define macros, enum enumerators, typedef struct aliases, for-loop scope, and incremental sync', async () => {
  const code = [
    '#define MAX_NODES 512',
    'enum Color { RED = 1, GREEN, BLUE };',
    'typedef struct Point { int x; int y; } Point;',
    'typedef struct { int a; } Box;',
    'int sum(int n) {',
    '  Point p;',
    '  Box b;',
    '  int total = MAX_NODES + GREEN;',
    '  for (int i = 0; i < n; i++) {',
    '    total += i;',
    '  }',
    '  return total + i;',
    '}',
  ].join('\n');

  const idx = indexDocument(code);
  // Precomputed line starts match positionAt / offsetAt.
  for (const off of [0, 10, code.indexOf('GREEN'), code.indexOf('Point p'), code.length]) {
    assert.deepEqual(idx.positionAt(off), positionAt(code, off));
    assert.equal(idx.offsetAt(idx.positionAt(off)), off);
    assert.equal(offsetAt(code, positionAt(code, off)), off);
  }

  // #define macro indexed
  const macroRef = code.indexOf('MAX_NODES +');
  const macroSym = idx.resolve('MAX_NODES', macroRef);
  assert.equal(macroSym?.kind, 14);
  assert.match(macroSym?.detail ?? '', /#define MAX_NODES 512/);

  // enum enumerator indexed in enclosing scope
  const greenRef = code.indexOf('GREEN;');
  const greenSym = idx.resolve('GREEN', greenRef);
  assert.equal(greenSym?.kind, 22);
  assert.match(greenSym?.detail ?? '', /enum Color GREEN/);

  // typedef struct Foo { ... } Bar; and anonymous typedef struct { ... } Box;
  const pointRef = code.indexOf('Point p;');
  assert.equal(idx.resolve('Point', pointRef)?.kind, 5);
  assert.equal(idx.resolve('p', code.indexOf('int total'))?.name, 'p');
  assert.equal(idx.resolve('Box', code.indexOf('Box b;'))?.kind, 5);
  assert.equal(idx.resolve('b', code.indexOf('int total'))?.name, 'b');

  // for-loop variable `i` scoped to header + body, NOT leaked to `return total + i;`
  const insideFor = code.indexOf('total += i;') + 'total += '.length;
  assert.equal(idx.resolve('i', insideFor)?.name, 'i');
  const afterFor = code.indexOf('return total + i;') + 'return total + '.length;
  assert.equal(idx.resolve('i', afterFor), undefined, 'for-loop variable must not leak into outer block');

  // Incremental document sync (change: 2)
  const server = new LanguageServer({ compile: async () => '', debounce: 100000 });
  const init = await server.receive({ jsonrpc: '2.0', id: 1, method: 'initialize', params: {} });
  assert.equal(init.result.capabilities.textDocumentSync.change, 2);
  const uri = 'file:///test.c';
  await server.receive({ jsonrpc: '2.0', method: 'textDocument/didOpen', params: { textDocument: { uri, version: 1, text: 'int a = 1;\nint b = 2;\n' } } });
  await server.receive({
    jsonrpc: '2.0',
    method: 'textDocument/didChange',
    params: {
      textDocument: { uri, version: 2 },
      contentChanges: [{ range: { start: { line: 1, character: 4 }, end: { line: 1, character: 5 } }, text: 'renamed' }],
    },
  });
  assert.equal(server.documents.get(uri).text, 'int a = 1;\nint renamed = 2;\n');
  server.dispose();
});

test('language.worker.js reuses one CompilerWasm instance, recovers from errors, and decouples fast queries', async () => {
  let instancesCreated = 0;
  let releaseCalls = 0;
  let failMode = 'none';
  let slowRelease = null;

  const messages = [];
  const handler = createWorkerHandler({
    debounce: 100000,
    getEngine: async () => ({ module: {}, identity: 'sha-test' }),
    createCompiler: async () => {
      instancesCreated++;
      return {
        compile(source) {
          if (failMode === 'diagnostic') {
            throw Object.assign(new Error('<browser>:1:1: undeclared'), { name: 'JmcCompileError' });
          }
          if (failMode === 'trap') {
            throw new WebAssembly.RuntimeError('unreachable');
          }
          return `* 00000 100000000 # ${source.length}`;
        },
        releaseOutput() { releaseCalls++; },
      };
    },
    postMessage: msg => messages.push(msg),
  });

  await handler.handleMessage({ jsonrpc: '2.0', id: 1, method: 'initialize', params: {} });
  await handler.handleMessage({ jsonrpc: '2.0', id: 2, method: 'jmc/compileSource', params: { source: 'int main(){}', nodes: 2, mesh: '2x1x1' } });
  await handler.handleMessage({ jsonrpc: '2.0', id: 3, method: 'jmc/compileSource', params: { source: 'int main(){return 1;}', nodes: 2, mesh: '2x1x1' } });
  assert.equal(instancesCreated, 1, 'should reuse a single compiler instance across valid compiles');
  assert.equal(releaseCalls, 2);

  // Compile diagnostic error should NOT discard the compiler instance.
  failMode = 'diagnostic';
  await handler.handleMessage({ jsonrpc: '2.0', id: 4, method: 'jmc/compileSource', params: { source: 'bad', nodes: 2, mesh: '2x1x1' } });
  assert.ok(messages.find(m => m.id === 4)?.error);
  failMode = 'none';
  await handler.handleMessage({ jsonrpc: '2.0', id: 5, method: 'jmc/compileSource', params: { source: 'ok', nodes: 2, mesh: '2x1x1' } });
  assert.equal(instancesCreated, 1, 'compile diagnostic must not recreate compiler instance');

  // WebAssembly trap MUST discard & recreate the compiler instance and NOT wedge the queue.
  failMode = 'trap';
  await handler.handleMessage({ jsonrpc: '2.0', id: 6, method: 'jmc/compileSource', params: { source: 'trap', nodes: 2, mesh: '2x1x1' } });
  assert.ok(messages.find(m => m.id === 6)?.error);
  failMode = 'none';
  await handler.handleMessage({ jsonrpc: '2.0', id: 7, method: 'jmc/compileSource', params: { source: 'recovered', nodes: 2, mesh: '2x1x1' } });
  assert.equal(instancesCreated, 2, 'Wasm trap must discard and recreate compiler instance');
  assert.ok(messages.find(m => m.id === 7)?.result?.image);

  // Verify fast lexical query resolves while a slow compile is blocked.
  const slowMessages = [];
  let markCompileStarted;
  const compileStarted = new Promise(resolve => { markCompileStarted = resolve; });
  const slowHandler = createWorkerHandler({
    debounce: 100000,
    getEngine: async () => ({ module: {}, identity: 'sha-slow' }),
    createCompiler: async () => ({
      compile() {
        return new Promise(resolve => {
          slowRelease = () => resolve('* 00000 100000000');
          markCompileStarted();
        });
      },
      releaseOutput() {},
    }),
    postMessage: msg => slowMessages.push(msg),
  });
  const uri = 'file:///slow.c';
  await slowHandler.handleMessage({ jsonrpc: '2.0', id: 1, method: 'initialize', params: {} });
  await slowHandler.handleMessage({ jsonrpc: '2.0', method: 'textDocument/didOpen', params: { textDocument: { uri, version: 1, text: 'int main(void) { return computer(); }' } } });
  const compiling = slowHandler.handleMessage({ jsonrpc: '2.0', id: 2, method: 'jmc/compile', params: { textDocument: { uri }, version: 1 } });
  await compileStarted;
  await slowHandler.handleMessage({ jsonrpc: '2.0', id: 3, method: 'textDocument/hover', params: { textDocument: { uri }, position: { line: 0, character: 26 } } });
  const hoverResp = slowMessages.find(m => m.id === 3);
  assert.ok(hoverResp?.result?.contents?.value.includes('physical node'), 'hover must resolve before slow compile finishes');
  assert.equal(slowMessages.find(m => m.id === 2), undefined, 'compile should still be pending');
  slowRelease();
  await compiling;
  assert.ok(slowMessages.find(m => m.id === 2)?.result?.image);
  handler.dispose();
  slowHandler.dispose();
});

test('stdio LSP enforces 16 KiB header cap and recovers queue after errors', async () => {
  let protocolErr = null;
  const sent = [];
  let shouldThrow = true;
  const transport = createStdioTransport({
    compile: async () => {
      if (shouldThrow) { shouldThrow = false; throw new Error('unexpected engine boom'); }
      return '* 00000 100000000';
    },
    send: msg => sent.push(msg),
    onExit: () => {},
    onProtocolError: err => { protocolErr = err; },
  });

  const frame = obj => {
    const body = JSON.stringify({ jsonrpc: '2.0', ...obj });
    return Buffer.from(`Content-Length: ${Buffer.byteLength(body)}\r\n\r\n${body}`);
  };
  const uri = 'file:///stdio.c';
  transport.feed(frame({ id: 1, method: 'initialize', params: {} }));
  transport.feed(frame({ method: 'textDocument/didOpen', params: { textDocument: { uri, version: 1, text: 'int main(void) { return 0; }' } } }));
  transport.feed(frame({ id: 2, method: 'jmc/compile', params: { textDocument: { uri }, version: 1 } }));
  transport.feed(frame({ id: 3, method: 'textDocument/documentSymbol', params: { textDocument: { uri } } }));
  await transport.drain();
  assert.ok(sent.find(m => m.id === 2)?.error, 'compile error should be reported');
  assert.equal(sent.find(m => m.id === 3)?.result?.[0]?.name, 'main', 'queue must not wedge after error');

  // Header > 16 KiB without terminator must fail immediately.
  const oversize = Buffer.alloc(MAX_HEADER_BYTES + 128, 'A');
  assert.equal(transport.feed(oversize), false);
  assert.match(protocolErr?.message ?? '', /16 KiB/);
  transport.dispose();
});

test('filesystem excludes /examples/ and /build/ artifacts from localStorage; storage errors do not block openFile/closeFile', () => {
  const store = new Map();
  const storage = { getItem: k => store.get(k), setItem: (k, v) => store.set(k, v) };
  const fs = new VirtualFilesystem(storage);
  fs.seed([{ file: 'factorial.c', source: 'int main(void) { return 720; }', nodes: 2 }]);
  fs.mountExamples([{ file: 'factorial.c', source: 'int main(void) { return 720; }', nodes: 2 }, { file: 'extra.c', source: 'int x;', nodes: 2 }]);
  fs.write('/build/out.image', '* 00000 100000000', { generated: true });
  fs.create('/home/user/second.c', 'int main(void) { return 2; }');

  assert.equal(fs.read('/examples/extra.c'), 'int x;');
  assert.equal(fs.read('/build/out.image'), '* 00000 100000000');

  const persisted = JSON.parse(store.get(FILESYSTEM_KEY));
  assert.equal(persisted.entries['/examples/factorial.c'], undefined, '/examples/* must not serialize to localStorage');
  assert.equal(persisted.entries['/examples/extra.c'], undefined);
  assert.equal(persisted.entries['/build/out.image'], undefined, '/build/* generated artifacts must not serialize to localStorage');
  assert.ok(persisted.entries['/home/user/main.c'], 'user files must serialize to localStorage');

  // Storage failure must NOT block openFile or closeFile.
  const models = new Map();
  const editor = {
    setSource(text, path) { models.set(path, text); this.model = { path }; },
    getText(path) { return models.get(path); },
    close(path) { models.delete(path); },
    setBreakpoints() {}, showExecution() {}, configure() {},
    breakpointDecorations: { getRange() {} },
  };
  const ide = new IDE(fs, [{ nodes: 2, mesh: '2x1x1' }]);
  ide.editor = editor;
  ide.openFile('/home/user/main.c', { focus: false });
  ide.edited('/home/user/main.c', 'int main(void) { return 999; }');
  clearTimeout(ide.draftTimer);

  storage.setItem = () => { throw new Error('QuotaExceededError'); };
  assert.doesNotThrow(() => ide.openFile('/home/user/second.c', { focus: false }));
  assert.equal(ide.activePath, '/home/user/second.c');
  assert.ok(ide.logs.some(l => l.kind === 'error' && /could not be saved/i.test(l.text)));
  assert.doesNotThrow(() => ide.closeFile('/home/user/second.c'));
  assert.equal(ide.activePath, '/home/user/main.c');
  assert.equal(editor.getText('/home/user/main.c'), 'int main(void) { return 999; }');
});

test('IDE preserves maxCycles across installImage, skips hidden-window renders, and framebuffer uses peekRange', async () => {
  const store = new Map();
  const storage = { getItem: k => store.get(k), setItem: (k, v) => store.set(k, v) };
  const fs = new VirtualFilesystem(storage);
  fs.seed([{ file: 'factorial.c', source: 'int main(void) { return 1; }', nodes: 2 }]);

  const mockSim = {
    nodes: 2,
    mesh: '2x1x1',
    loadImage: () => 2,
    snapshot: () => ({ cycle: 0n, nodes: [
      { index: 0, number: 0, catastrophe: false, fault: 0, retired: 0n, ip: 0n, r0: 0n, background: false, atFetch: true, registers: Array(8).fill(0n), priority: 0, interruptMask: false, faultMode: false, unchecked: false, queuePending: 0, queueFull: 0 },
      { index: 1, number: 1, catastrophe: false, fault: 0, retired: 0n, ip: 0n, r0: 0n, background: true, atFetch: true, registers: Array(8).fill(0n), priority: 0, interruptMask: false, faultMode: false, unchecked: false, queuePending: 0, queueFull: 0 },
    ] }),
    peek: () => 0n,
    destroy: () => {},
  };
  const ide = new IDE(fs, [{ nodes: 2, mesh: '2x1x1' }], { createSimulator: async () => mockSim });
  ide.setMaxCycles(250000);
  await ide.installImage('* 00000 100000001', '/home/user/main.c', 'int main(){}', 2);
  assert.equal(ide.debug.maxCycles, 250000);
  await ide.installImage('* 00000 100000002', '/home/user/main.c', 'int main(){}', 2);
  assert.equal(ide.debug.maxCycles, 250000, 'maxCycles must persist across reinstall/recompile');

  // Hidden window render skipping + catch-up flush.
  let renders = 0;
  const fakeRoot = { isConnected: true, hidden: true, closest: () => null };
  const render = observe(ide, ['machine'], () => { renders++; }, { root: fakeRoot });
  ide.emit('machine');
  await new Promise(resolve => setTimeout(resolve, 70));
  assert.equal(renders, 0, 'hidden window must skip observed renders');
  assert.equal(render.isDirty(), true);
  fakeRoot.hidden = false;
  flushObservers(fakeRoot);
  assert.equal(renders, 1, 'catch-up render must fire once window becomes visible');
  assert.equal(render.isDirty(), false);
  render.dispose();

  // Framebuffer uses peekRange and caches global symbol addresses.
  let peekCalls = 0, peekRangeCalls = 0;
  const fbInfo = {
    globals: [
      { name: 'display_width[0]', address: 0x10 },
      { name: 'display_height[0]', address: 0x11 },
      { name: 'display_frame[0]', address: 0x12 },
      { name: 'display_pixels[0]', address: 0x20 },
      { name: 'display_pixels[1]', address: 0x21 },
      { name: 'display_pixels[2]', address: 0x22 },
      { name: 'display_pixels[3]', address: 0x23 },
    ],
  };
  const fbSim = {
    peek(_node, addr) {
      peekCalls++;
      if (addr === 0x10 || addr === 0x11) return 0x100000002n;
      if (addr === 0x12) return 0x100000007n;
      return 0n;
    },
    peekRange(_node, _base, count) {
      peekRangeCalls++;
      return {
        low: new Uint32Array([0x112233, 0x445566, 0x778899, 0xaabbcc].slice(0, count)),
        high: new Uint32Array([1, 1, 1, 0].slice(0, count)),
      };
    },
  };
  const fb = readFramebuffer(fbInfo, fbSim, 0, 'rgb');
  assert.equal(peekRangeCalls, 1);
  assert.equal(peekCalls, 3);
  assert.equal(fb.frame, 7);
  assert.deepEqual([...fb.pixels.slice(0, 4)], [0x11, 0x22, 0x33, 255]);
  assert.deepEqual([...fb.pixels.slice(12, 16)], [190, 90, 180, 255]);
});

test('createReusableCompiler recovers from traps and keeps instance on JmcCompileError', async () => {
  let created = 0, released = 0;
  let behavior = 'ok';
  const runner = createReusableCompiler(async () => {
    created++;
    return {
      compile(src) {
        if (behavior === 'diag') throw Object.assign(new Error('syntax'), { name: 'JmcCompileError' });
        if (behavior === 'trap') throw new Error('RuntimeError: memory access out of bounds');
        return `img:${src}`;
      },
      releaseOutput() { released++; },
    };
  });
  assert.equal(await runner.compile('a'), 'img:a');
  behavior = 'diag';
  await assert.rejects(runner.compile('b'), { name: 'JmcCompileError' });
  assert.equal(created, 1);
  behavior = 'trap';
  await assert.rejects(runner.compile('c'), /out of bounds/);
  assert.equal(runner.active, null);
  behavior = 'ok';
  assert.equal(await runner.compile('d'), 'img:d');
  assert.equal(created, 2);
  assert.ok(released >= 3);
});

test('tutorial steps are structured into parts and every link resolves validly', () => {
  assert.equal(STEPS.length, 17);
  const ids = new Set();
  const parts = new Set();
  for (const step of STEPS) {
    assert.ok(step.id && !ids.has(step.id), `duplicate or empty step id: ${step.id}`);
    ids.add(step.id);
    assert.ok(step.part && step.part.length > 0, `step ${step.id} missing part`);
    parts.add(step.part);
    assert.ok(step.title && step.text && step.action?.label && typeof step.action.run === 'function');
    assert.equal(typeof step.layout, 'function');
    for (const block of blocks(step.text)) {
      const texts = block.type === 'list' ? block.items : block.type === 'paragraph' ? [block.text] : [];
      for (const text of texts) {
        for (const part of inline(text)) {
          if (part.type === 'link') {
            const target = linkTarget(part.href);
            assert.ok(target, `broken link in tutorial step ${step.id}: ${part.href}`);
          }
        }
      }
    }
  }
  assert.equal(parts.size, 5, 'tutorial should be organized into 5 parts');
});

test('tutorialWindow renders chapter badge, progress bar, and step-jump picker', () => withMiniDom(() => {
  const listeners = new Map();
  const layouts = [];
  const opened = [];
  const session = { tutorialStep: 0, tutorialDone: false };
  const ide = {
    fs: { data: { session }, setSession(patch) { Object.assign(session, patch); } },
    debug: null,
    on(event, fn) {
      if (!listeners.has(event)) listeners.set(event, new Set());
      listeners.get(event).add(fn);
      return () => listeners.get(event).delete(fn);
    },
    perform(fn) { return fn(); },
    services: {
      applyLayout(layout) { layouts.push(layout); },
      layout(name) { layouts.push(name); },
      openWindow(id) { opened.push(id); },
      openDocumentation() {},
      command() {},
    },
  };
  const win = tutorialWindow(ide);
  const find = (node, cls) => {
    if ((node.className || '').split(/\s+/).includes(cls)) return node;
    for (const child of node.children || []) { const hit = find(child, cls); if (hit) return hit; }
    return null;
  };
  const picker = find(win.element, 'tutorial-picker');
  const partLabel = find(win.element, 'tutorial-part');
  const progress = find(win.element, 'tutorial-progress');
  assert.ok(picker && partLabel && progress);
  assert.equal(picker.children.length, 5, 'picker should group steps into 5 optgroups');
  assert.equal(partLabel.textContent, STEPS[0].part);
  assert.equal(progress.attributes.get('aria-valuenow'), '1');

  // Jump directly to the futures step via the picker.
  const futuresIndex = STEPS.findIndex(s => s.id === 'futures');
  assert.ok(futuresIndex > 0);
  picker.value = String(futuresIndex);
  picker.onchange();
  assert.equal(win.step, futuresIndex);
  assert.equal(session.tutorialStep, futuresIndex);
  assert.equal(partLabel.textContent, STEPS[futuresIndex].part);
  assert.equal(progress.attributes.get('aria-valuenow'), String(futuresIndex + 1));
  assert.ok(layouts.length >= 1 && opened.includes('tutorial'));
}));

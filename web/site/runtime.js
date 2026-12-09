import { parseImageRecords, parseImage } from "./core/image-format.js";

export { parseImage, parseImageRecords };

const SNAPSHOT_MAGIC = 0x4a4d5331;
const SNAPSHOT_HEADER_WORDS = 4;
const SNAPSHOT_NODE_WORDS = 32;

function u64(low, high) {
  return (BigInt(high >>> 0) << 32n) | BigInt(low >>> 0);
}

function makeWasiImports(getMemory) {
  const dataView = () => new DataView(getMemory().buffer);
  const bytes = () => new Uint8Array(getMemory().buffer);
  const ok = () => 0;
  const badFile = () => 8;

  if (typeof WebAssembly.Tag !== "function") {
    throw new Error("This browser does not support WebAssembly exception tags.");
  }

  return {
    env: {
      __cpp_exception: new WebAssembly.Tag({ parameters: ["i32"] }),
    },
    wasi_snapshot_preview1: {
      environ_get: ok,
      environ_sizes_get(countPtr, sizePtr) {
        dataView().setUint32(countPtr, 0, true);
        dataView().setUint32(sizePtr, 0, true);
        return 0;
      },
      fd_close: ok,
      fd_fdstat_get: badFile,
      fd_prestat_get: badFile,
      fd_prestat_dir_name: badFile,
      fd_read: badFile,
      fd_seek: badFile,
      fd_write(fd, iovs, count, writtenPtr) {
        const view = dataView();
        let written = 0;
        for (let index = 0; index < count; index += 1) {
          const ptr = view.getUint32(iovs + index * 8, true);
          const length = view.getUint32(iovs + index * 8 + 4, true);
          if ((fd === 1 || fd === 2) && length > 0) {
            const message = new TextDecoder().decode(bytes().subarray(ptr, ptr + length));
            if (message.trim()) console.debug(message.trim());
          }
          written += length;
        }
        view.setUint32(writtenPtr, written, true);
        return 0;
      },
      proc_exit(code) {
        throw new Error(`WASI proc_exit(${code})`);
      },
      random_get(ptr, length) {
        crypto.getRandomValues(bytes().subarray(ptr, ptr + length));
        return 0;
      },
      clock_time_get(_clock, _precision, resultPtr) {
        dataView().setBigUint64(resultPtr, BigInt(Date.now()) * 1000000n, true);
        return 0;
      },
    },
  };
}

export class CompilerWasm {
  constructor(instance, memory) {
    this.instance = instance;
    this.exports = instance.exports;
    this.memory = memory;
  }

  static async fromBytes(moduleBytes) {
    let memory = null;
    const imports = makeWasiImports(() => memory);
    const result = await WebAssembly.instantiate(moduleBytes, imports);
    const instance = result instanceof WebAssembly.Instance ? result : result.instance;
    memory = instance.exports.memory;
    if (!(memory instanceof WebAssembly.Memory)) {
      throw new Error("compiler.wasm does not export linear memory");
    }
    instance.exports._initialize?.();
    for (const name of [
      "jmc_compile",
      "jmc_source_ptr",
      "jmc_source_capacity",
      "jmc_output_status",
      "jmc_output_ptr",
      "jmc_output_len",
    ]) {
      if (typeof instance.exports[name] !== "function") {
        throw new Error(`compiler.wasm is missing ${name}`);
      }
    }
    return new CompilerWasm(instance, memory);
  }

  static async fromUrl(url) {
    const response = await fetch(url);
    if (!response.ok) throw new Error(`failed to fetch compiler.wasm (${response.status})`);
    return CompilerWasm.fromBytes(await response.arrayBuffer());
  }

  compile(source, nodes = 2, mesh = "") {
    const encoded = new TextEncoder().encode(source);
    const capacity = this.exports.jmc_source_capacity() >>> 0;
    if (encoded.length > capacity) {
      throw new Error(`source is ${encoded.length} bytes; compiler limit is ${capacity}`);
    }
    const sourcePtr = this.exports.jmc_source_ptr() >>> 0;
    new Uint8Array(this.memory.buffer, sourcePtr, encoded.length).set(encoded);
    const meshLength = this.writeMesh(mesh);
    if (meshLength > 0) {
      this.exports.jmc_compile(encoded.length, nodes >>> 0, meshLength);
    } else {
      this.exports.jmc_compile(encoded.length, nodes >>> 0);
    }
    const status = this.exports.jmc_output_status() >>> 0;
    const outputPtr = this.exports.jmc_output_ptr() >>> 0;
    const outputLength = this.exports.jmc_output_len() >>> 0;
    if (outputPtr + outputLength > this.memory.buffer.byteLength) {
      throw new Error("compiler returned an out-of-bounds output slice");
    }
    const output = new TextDecoder().decode(
      new Uint8Array(this.memory.buffer, outputPtr, outputLength),
    );
    this.releaseOutput();
    if (status !== 0) throw Object.assign(new Error(output || "compiler failed"), { name: 'JmcCompileError' });
    return output;
  }

  releaseOutput() {
    if (typeof this.exports.jmc_release_output === "function") {
      this.exports.jmc_release_output();
    }
  }

  // Copies the UTF-8 "XxYxZ" topology into the compiler's fixed mesh buffer
  // and returns its byte length for jmc_compile's mesh_len parameter. Returns
  // 0 when no mesh was requested or when the loaded compiler.wasm predates
  // the mesh ABI (no jmc_mesh_ptr/jmc_mesh_capacity exports); compile then
  // uses the two-argument call, which both ABIs treat as default topology.
  writeMesh(mesh) {
    if (typeof mesh !== "string" || mesh.length === 0) return 0;
    const meshPtr = this.exports.jmc_mesh_ptr;
    const meshCapacity = this.exports.jmc_mesh_capacity;
    if (typeof meshPtr !== "function" || typeof meshCapacity !== "function") return 0;
    const encoded = new TextEncoder().encode(mesh);
    const capacity = meshCapacity() >>> 0;
    if (encoded.length > capacity) {
      throw new Error(`mesh is ${encoded.length} bytes; compiler limit is ${capacity}`);
    }
    new Uint8Array(this.memory.buffer, meshPtr() >>> 0, encoded.length).set(encoded);
    return encoded.length;
  }
}

// Reuses a single CompilerWasm instance across calls, discarding and recreating
// it only when a WebAssembly trap or non-diagnostic runtime error occurs.
export function createReusableCompiler(createInstance) {
  let instance = null;
  return {
    async compile(source, nodes = 2, mesh = "") {
      if (!instance) instance = await createInstance();
      try {
        return await instance.compile(source, nodes, mesh);
      } catch (error) {
        if (error?.name !== "JmcCompileError") instance = null;
        throw error;
      } finally {
        try { instance?.releaseOutput?.(); } catch { instance = null; }
      }
    },
    reset() {
      instance = null;
    },
    get active() {
      return instance;
    },
  };
}

// Downloads a simulator binary while reporting received bytes, so the desktop
// can distinguish a slow network from a slow compile. Falls back to a plain
// fetch when the response body cannot be streamed.
export async function fetchWithProgress(url, onProgress = () => {}) {
  const response = await fetch(url);
  // Static hosts with a per-file size limit serve large binaries as parts
  // listed in `<name>.parts.json` (see deploy_pages.mjs). Some hosts answer a
  // missing file with the index page, so an HTML body counts as missing too.
  const html = /text\/html/i.test(response.headers.get("content-type") ?? "");
  if (!response.ok || html) {
    const listing = new URL(url); listing.pathname += ".parts.json";
    const parts = await fetch(listing).catch(() => null);
    if (parts?.ok && !/text\/html/i.test(parts.headers.get("content-type") ?? "")) return fetchParts(listing, await parts.json(), onProgress);
    throw new Error(`failed to fetch ${url.pathname ?? url} (${html ? "not found" : response.status})`);
  }
  const total = Number(response.headers.get("Content-Length")) || null;
  return readWithProgress(response, total, onProgress);
}

async function readWithProgress(response, total, onProgress, offset = 0, grand = total) {
  onProgress({ stage: "fetch", loaded: offset, total: grand });
  if (!response.body?.getReader) { const bytes = new Uint8Array(await response.arrayBuffer()); onProgress({ stage: "fetch", loaded: offset + bytes.length, total: grand ?? offset + bytes.length }); return bytes; }
  const reader = response.body.getReader(), chunks = [];
  let loaded = 0, reported = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    chunks.push(value); loaded += value.byteLength;
    if (loaded - reported >= 1 << 20) { reported = loaded; onProgress({ stage: "fetch", loaded: offset + loaded, total: grand }); }
  }
  const bytes = new Uint8Array(loaded);
  let position = 0;
  for (const chunk of chunks) { bytes.set(chunk, position); position += chunk.byteLength; }
  onProgress({ stage: "fetch", loaded: offset + loaded, total: grand ?? offset + loaded });
  return bytes;
}

export async function fetchParts(listing, manifest, onProgress = () => {}) {
  if (!Array.isArray(manifest.parts) || !manifest.parts.every(name => typeof name === "string" && /^[\w.-]+$/.test(name))) throw new Error("invalid parts listing");
  const total = Number(manifest.size) || null, pieces = [];
  let offset = 0;
  for (const name of manifest.parts) {
    const part = new URL(name, listing); part.search = listing.search;
    const response = await fetch(part);
    if (!response.ok) throw new Error(`failed to fetch ${part.pathname} (${response.status})`);
    const bytes = await readWithProgress(response, total, onProgress, offset, total);
    pieces.push(bytes); offset += bytes.length;
  }
  const joined = new Uint8Array(offset);
  let position = 0;
  for (const piece of pieces) { joined.set(piece, position); position += piece.length; }
  if (total !== null && joined.length !== total) throw new Error(`parts total ${joined.length} bytes; listing says ${total}`);
  return joined;
}

export class SimulatorWasm {
  constructor(module, nodes = 2) {
    this.module = module;
    this.nodes = nodes;
    this.module._sim_init();
  }

  // `options` is forwarded to the Emscripten factory, except `nodes`, which
  // only describes how many per-node records the snapshot ABI carries.
  static async create(factory, options = {}) {
    const { nodes = 2, ...moduleOptions } = options;
    const module = await factory(moduleOptions);
    for (const name of [
      "_sim_init",
      "_sim_reset",
      "_sim_write_word",
      "_sim_finish_load",
      "_sim_step",
      "_sim_snapshot_ptr",
      "_sim_snapshot_words",
      "_sim_peek",
    ]) {
      if (typeof module[name] !== "function") {
        throw new Error(`simulator module is missing ${name}`);
      }
    }
    return new SimulatorWasm(module, nodes);
  }

  // Loads a per-node-count build listed in variants.json: dynamically imports
  // the variant glue (`simulator_N.js`) next to `baseUrl` and points the
  // glue's locateFile at the variant's wasm (`simulator_N.wasm`).
  static async fromVariant(variant, baseUrl, options = {}) {
    const { onProgress = () => {}, ...moduleOptions } = options;
    const moduleUrl = new URL(variant.js, baseUrl);
    const wasmUrl = variant.wasm ? new URL(variant.wasm, baseUrl) : null;
    const [{ default: factory }, wasmBinary] = await Promise.all([
      import(moduleUrl.href),
      wasmUrl ? fetchWithProgress(wasmUrl, onProgress) : undefined,
    ]);
    onProgress({ stage: "instantiate" });
    return SimulatorWasm.create(factory, {
      locateFile: (path) => new URL(
        path.endsWith(".wasm") && variant.wasm ? variant.wasm : path,
        baseUrl,
      ).href,
      ...(wasmBinary ? { wasmBinary } : {}),
      ...moduleOptions,
      nodes: variant.nodes,
    });
  }

  loadImage(imageText) {
    // Validate the complete image before reset. Keep broadcast records compact
    // instead of allocating a JavaScript object for every replicated word.
    const words = parseImageRecords(imageText, this.nodes);
    const hasCommonWrite = typeof this.module._sim_write_common_word === "function";
    this.module._sim_reset();
    let count = 0;
    for (const word of words) {
      const low = Number(word.value & 0xffffffffn) >>> 0;
      const high = Number((word.value >> 32n) & 0xfn) >>> 0;
      if (word.node === null && hasCommonWrite) {
        const status = this.module._sim_write_common_word(word.address, low, high);
        if (status !== 0) {
          throw new Error(`simulator rejected broadcast address ${word.address.toString(16)}`);
        }
        count += this.nodes;
        continue;
      }
      const first = word.node ?? 0, end = word.node === null ? this.nodes : word.node + 1;
      for (let node = first; node < end; node++) {
        const status = this.module._sim_write_word(node, word.address, low, high);
        if (status !== 0) {
          throw new Error(`simulator rejected node ${node} address ${word.address.toString(16)}`);
        }
        count++;
      }
    }
    this.module._sim_finish_load();
    return count;
  }

  step(cycles = 1) {
    this.module._sim_step(cycles >>> 0);
    return this.snapshot();
  }

  configureNetworkBreaks(breakpoints) {
    if (typeof this.module._sim_trace_break_mask !== "function") return false;
    const masks = { inject: 1, deliver: 2, link: 4, handler: 8, stall: 16 };
    this.module._sim_trace_break_mask([...breakpoints].filter(b => b.enabled).reduce((mask, b) => mask | (masks[b.type] ?? 0), 0));
    return true;
  }

  configureDebugStops({ breakpoints = [], watchpoints = [], breakOnFault = false } = {}) {
    const m = this.module;
    if (typeof m._sim_set_breakpoints !== "function"
      || typeof m._sim_set_watchpoints !== "function"
      || typeof m._sim_set_break_on_fault !== "function"
      || typeof m._sim_scratch_ptr !== "function"
      || typeof m._sim_scratch_bytes !== "function") {
      return false;
    }
    const scratchPtr = m._sim_scratch_ptr() >>> 0;
    const scratchBytes = m._sim_scratch_bytes() >>> 0;
    const maxBp = Math.floor(scratchBytes / 12);
    const maxWp = Math.floor(scratchBytes / 16);
    if (breakpoints.length > maxBp || watchpoints.length > maxWp) return false;
    if (breakpoints.length > 0) {
      const base = scratchPtr >>> 2;
      for (let i = 0; i < breakpoints.length; i++) {
        const bp = breakpoints[i];
        m.HEAPU32[base + i * 3] = bp.node == null ? 0xffffffff : (bp.node >>> 0);
        m.HEAPU32[base + i * 3 + 1] = bp.address >>> 0;
        m.HEAPU32[base + i * 3 + 2] = (bp.phase ?? 0) >>> 0;
      }
      m._sim_set_breakpoints(scratchPtr, breakpoints.length);
    } else {
      m._sim_set_breakpoints(0, 0);
    }
    if (watchpoints.length > 0) {
      const base = scratchPtr >>> 2;
      for (let i = 0; i < watchpoints.length; i++) {
        const wp = watchpoints[i];
        m.HEAPU32[base + i * 4] = wp.node >>> 0;
        m.HEAPU32[base + i * 4 + 1] = wp.address >>> 0;
        m.HEAPU32[base + i * 4 + 2] = Number(wp.value & 0xffffffffn) >>> 0;
        m.HEAPU32[base + i * 4 + 3] = Number((wp.value >> 32n) & 0xfn) >>> 0;
      }
      m._sim_set_watchpoints(scratchPtr, watchpoints.length);
    } else {
      m._sim_set_watchpoints(0, 0);
    }
    m._sim_set_break_on_fault(breakOnFault ? 1 : 0);
    return true;
  }

  runBatch(cycles = 64) {
    if (typeof this.module._sim_run !== "function") return this.step(1);
    this.module._sim_run(cycles);
    return this.snapshot();
  }

  traceEnabled(enabled) { this.module._sim_trace_enable?.(Number(enabled)); }
  drainTrace() {
    const m = this.module;
    if (!m._sim_trace_count) return { events: [], dropped: 0, supported: false };
    const count = m._sim_trace_count() >>> 0, dropped = m._sim_trace_dropped() >>> 0;
    const start = m._sim_trace_ptr() >>> 2, words = m.HEAPU32;
    const events = [];
    for (let i = 0; i < count; i++) {
      const p = start + i * 12;
      events.push({ cycle: words[p] + words[p + 1] * 0x100000000, kind: words[p + 2], node: words[p + 3],
        port: words[p + 4], priority: words[p + 5], aux: words[p + 6], value: words[p + 7] + words[p + 8] * 0x100000000,
        flags: words[p + 9], ip: words[p + 10], extra: words[p + 11] });
    }
    m._sim_trace_clear(); return { events, dropped, supported: true };
  }

  snapshot() {
    const ptr = this.module._sim_snapshot_ptr() >>> 2;
    const length = this.module._sim_snapshot_words() >>> 0;
    const words = this.module.HEAPU32.subarray(ptr, ptr + length);
    const expected = SNAPSHOT_HEADER_WORDS + this.nodes * SNAPSHOT_NODE_WORDS;
    if (words[0] !== SNAPSHOT_MAGIC || words[1] !== 2 || length < expected) {
      throw new Error("invalid simulator snapshot ABI");
    }
    const nodes = [];
    for (let node = 0; node < this.nodes; node += 1) {
      const offset = SNAPSHOT_HEADER_WORDS + node * SNAPSHOT_NODE_WORDS;
      nodes.push({
        index: node,
        number: words[offset],
        catastrophe: Boolean(words[offset + 1]),
        fault: words[offset + 2],
        retired: u64(words[offset + 3], words[offset + 4]),
        ip: u64(words[offset + 5], words[offset + 6]),
        r0: u64(words[offset + 7], words[offset + 8]),
        background: Boolean(words[offset + 9] & 1),
        atFetch: Boolean(words[offset + 9] & 2),
        registers: Array.from({ length: 8 }, (_, reg) =>
          u64(words[offset + 16 + reg * 2], words[offset + 17 + reg * 2])),
        priority: words[offset + 10],
        interruptMask: Boolean(words[offset + 11]),
        faultMode: Boolean(words[offset + 12]),
        unchecked: Boolean(words[offset + 13]),
        queuePending: words[offset + 14],
        queueFull: words[offset + 15],
      });
    }
    return { cycle: u64(words[2], words[3]), nodes };
  }

  peek(node, address) {
    const ptr = this.module._sim_peek(node >>> 0, address >>> 0) >>> 2;
    return u64(this.module.HEAPU32[ptr], this.module.HEAPU32[ptr + 1]);
  }

  peekRange(node, base, count) {
    const n = count >>> 0;
    const low = new Uint32Array(n);
    const high = new Uint32Array(n);
    const m = this.module;
    if (n === 0) return { low, high };
    if (typeof m._sim_peek_range === "function"
      && typeof m._sim_scratch_ptr === "function"
      && typeof m._sim_scratch_bytes === "function") {
      const scratchPtr = m._sim_scratch_ptr() >>> 0;
      const scratchBytes = m._sim_scratch_bytes() >>> 0;
      const chunkMax = Math.floor(scratchBytes / 8);
      if (chunkMax > 0) {
        const lowPtr = scratchPtr;
        const highPtr = scratchPtr + chunkMax * 4;
        for (let offset = 0; offset < n; offset += chunkMax) {
          const chunk = Math.min(chunkMax, n - offset);
          m._sim_peek_range(node >>> 0, (base + offset) >>> 0, chunk, lowPtr, highPtr);
          const lowWord = lowPtr >>> 2;
          const highWord = highPtr >>> 2;
          low.set(m.HEAPU32.subarray(lowWord, lowWord + chunk), offset);
          high.set(m.HEAPU32.subarray(highWord, highWord + chunk), offset);
        }
        return { low, high };
      }
    }
    for (let i = 0; i < n; i++) {
      const word = this.peek(node, base + i);
      low[i] = Number(word & 0xffffffffn) >>> 0;
      high[i] = Number((word >> 32n) & 0xfn) >>> 0;
    }
    return { low, high };
  }

  destroy() {
    this.module._sim_destroy();
  }
}

export function wordHex(value) {
  return `0x${value.toString(16).padStart(9, "0")}`;
}

export function describeWord(value) {
  const tags = ["SYM", "INT", "BOOL", "ADDR", "IP", "MSG", "CFUT", "FUT",
    "TAG8", "TAG9", "TAGA", "TAGB", "INST0", "INST1", "INST2", "INST3"];
  const tag = Number((value >> 32n) & 0xfn);
  const data = Number(value & 0xffffffffn) >>> 0;
  return `${tags[tag] ?? `TAG${tag}`}(${data})`;
}

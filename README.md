# J-Machine / MDP Version 11

Build, simulate, and synthesize a clean-room SystemVerilog implementation of the MIT J-Machine Message-Driven Processor (MDP Version 11) and its 3-D mesh network. Every instruction encoding, word tag, register mode, execution context, fault vector, translation table, priority queue, and routing operation follows MIT AI Memo 1069.

```text
j-machine/
  rtl/                     target-independent MDP core, queues, routers, mesh, and FPU
  golden/                  independent instruction-accurate C++20 oracle (mdp-golden)
  fastsim/                 high-throughput multithreaded C++20 simulator (mdp-fast)
  compiler/                Lean 4 Message-Driven C compiler (jmc) and runnable examples
  sim/                     Verilator memory adapters, mesh tops, and RTL test harnesses
  web/                     browser workbench, Monaco IDE, LSP server, and Wasm engines
  aws_f2/                  AWS F2 Small Shell target, OCL/PCIM adapters, and HDK bundle
  historical/              provenance for surviving original software evidence
  docs/CONFORMANCE.md      architectural conformance matrix and open validation items
  docs/FLOATING_POINT.md   per-core IEEE 754 floating-point service and MMIO ABI
  docs/implementation.html standalone implementation and portability note
  j_machine.f              ordered target-independent RTL source list
```

## Quick start

Install a host C++20 toolchain and Bazel 9. Bazel resolves the pinned Lean 4.33.1, `rules_verilator` 1.1.2, Verilator 5.046, HardFloat Release 1, SoftFloat 3e, and AWS F2 HDK inputs automatically.

```sh
# Run the fast verification suite (golden, fastsim, compiler, RTL, FPU, AWS F2, web)
bazel test //:tests

# Build all compiler example images
bazel build //compiler:images

# Lint the two-node Verilator RTL target
bazel build --config=rtl-lint //sim:j_machine_verilator_rtl

# Build the multithreaded fast simulator
bazel build //fastsim:mdp-fast

# Run the explicit 512-node workloads
bazel test //:long_tests
```

`//:tests` runs the golden oracle tests, `//fastsim:fastsim_test`, `//compiler:jmc_test`, `//compiler:c_differential_test`, `//compiler:generated_tests`, `//sim:rtl_conformance_test`, `//sim:j_mesh_router_test`, the HardFloat/MMIO/per-core FPU tests, the AWS F2 verification suite, and `//web:unit_tests`. Continuous integration in [`.github/workflows/ci.yml`](.github/workflows/ci.yml) runs `bazel test //:tests`, Verilator RTL lint, `//aws_f2:cl_bundle`, and the pure-JS web unit tests on every push and pull request.

## Implemented architecture

The reusable RTL in `rtl/` implements the published MDP Version 11 contract without target-specific primitives:

- **Words and tags**: 36-bit tagged words and all 16 published tag encodings.
- **Instructions**: two packed 17-bit instructions per instruction word, executing the high instruction first.
- **Operations and faults**: all published MDP Version 11 opcodes, normal and register-mode operands, checked and unchecked execution, and tagged fault selection across vectors `0x00`-`0x12`.
- **Contexts**: background, priority-0, and priority-1 register contexts with message preemption and `SUSPEND` restoration.
- **Memory and addressing**: 20-bit physical address space, priority-switched low 64 words, fault and `CALL` vectors, ROM write protection, base/limit addressing, and queue-relative `A3`.
- **Translation**: two-way associative translation-table rows used by `ENTER`, `XLATE`, `INVAL`, and `PROBE`.
- **Queues**: independent priority queues, four-word queue row buffers (QRB), circular allocation, `EARLY`/`QUEUE` conditions, and dispatch after the first committed row.
- **Messaging and mesh**: `SEND`, `SENDE`, `SEND2`, and `SEND2E`, an eight-word output FIFO, deterministic X-Y-Z routing headers, header stripping, wormhole message locks, priority-1 preemption, tail-delimited delivery, and a parameterized 3-D mesh with one MDP node per router.

`j_machine_mesh` separates architectural logic from memory and link bindings. Each node exposes one processor word port and one four-word queue-row write port, while network links expose both priority virtual networks as ready/valid 18-bit flits. Bind those ports to Verilator arrays, sparse DPI memory, or FPGA DRAM/PCIM controllers outside the core, queues, and routers.

## Simulators (`mdp-golden`, `mdp-fast`, and Verilator)

Three independent execution engines load the same text image format (`NODE|* HEX_ADDRESS HEX_36_BIT_WORD`):

### Instruction-accurate oracle (`mdp-golden`)

Build `//:mdp-golden` for a standalone C++20 reference simulator with zero third-party runtime dependencies, and run `bazel test //:golden_test` for its warning-clean unit suite. `golden::Machine` advances architectural events independently of the SystemVerilog decoder and serves as the reference oracle for both `mdp-fast` and Verilator.

### High-throughput simulator (`mdp-fast`)

Build `//fastsim:mdp-fast` to run multi-node and 512-node workloads at high speed. `FastMachine` pairs an active-node worklist (parking idle nodes until a message or interrupt arrives) with a copy-on-write (COW) pre-decoded instruction page cache, computed-goto dispatch, and quantum-batched multithreading.

```sh
bazel run //fastsim:mdp-fast -- \
  --image /tmp/remote_call.image --nodes 2 --events 50000 \
  --threads 4 --quantum 64 --stats \
  --expect 0:300:10000008e --expect 1:800:100000029
```

Use `--threads` and `--quantum` to tune parallel epoch execution, `--status`, `--peek`, and `--stats` to inspect node state and throughput, and `--stop-when` or `--expect` to gate runs on exact tagged words. `bazel test //fastsim:fastsim_test` checks sleep/wakeup, COW page isolation, self-modifying-code invalidation, ISA edge cases, differential equivalence against `golden::Machine`, and 512-node workloads.

### Cycle-accurate RTL (Verilator)

`bazel test //sim:rtl_conformance_test` steps a `2 x 1 x 1` Verilated mesh alongside `golden::Machine` and compares architectural checkpoints across:

- MDP Version 11 instruction and word encoding plus checked integer execution;
- a 6,656-case golden/RTL matrix covering all 26 pure ALU/tag opcodes over every pair of the 16 architectural tags, checking exact result words and fault selection;
- checked `TYPE` and `CFUT` fault dispatch plus catastrophe halting;
- both associative `ENTER` ways, `XLATE` and `PROBE` hit/miss behavior, and foreground-only `INVAL`;
- direct `LDIP`, register-mode `LDIPR`, `CALL`-vector dispatch and FIP return, and taken/fall-through outcomes for all seven conditional branches;
- external `INTERRUPT` vectoring after software unmasking, asynchronous `QUEUE` vectoring when an active four-word queue fills, and injected `DRAMERR` vectoring with saved MAR/FIP; and
- priority-1 routing from node 0 to node 1, queue-row commit, `A3` argument access, circular queue wraparound, `SUSPEND`, and node-number initialization.

`bazel test //sim:j_mesh_router_test` directly exercises the standalone `j_mesh_router` for virtual-channel independence, round-robin fairness, 1-flit/cycle throughput, X-Y-Z dimension routing, header stripping, and post-tail state reset.

## Per-core IEEE floating point

MDP Version 11 defines no native floating-point opcodes or tags. Rather than altering the published ISA, the J-Machine exposes a target-neutral ready/valid IEEE 754 binary32 and binary64 service backed by Berkeley HardFloat and differentially verified against Berkeley SoftFloat. The service implements add, subtract, multiply, fused multiply-add, divide, square root, quiet comparison, integer conversions, precision conversion, all six HardFloat rounding modes, and all five IEEE exception flags.

- **`rtl/fpu/j_fpu_hardfloat.sv`** (`bazel test //rtl/fpu:j_fpu_hardfloat_test`): three-stage pipeline that folds add, subtract, multiply, and FMA onto a single `mulAddRecFN` per precision, shares two `recFNToFN` unrecoders, executes iterative divide/square-root, and supports optional `ENABLE_F64` to build compact binary32-only instances.
- **`rtl/fpu/j_fpu_mmio.sv`** (`bazel test //rtl/fpu:j_fpu_mmio_hardfloat_test`): tagged-word MMIO adapter at a configurable base address (default `0xfff00`) with `RESPOND_ON_WRITE`, sticky write-one-to-clear `STATUS[11]` write-error reporting, and dedicated launch registers that isolate backpressured launches.
- **`rtl/fpu/j_node_fpu.sv`** (`bazel test //rtl/fpu:j_node_fpu_test`): pin-compatible per-core wrapper that attaches one private `j_fpu_mmio_hardfloat` directly to `j_node`'s local memory port while keeping `rtl/j_node.sv` independent of HardFloat.

See [`docs/FLOATING_POINT.md`](docs/FLOATING_POINT.md) for the service contract, MMIO register map, and multi-node topology options.

## Lean 4 compiler (`jmc`)

`compiler/` provides `jmc`, a clean-room Lean 4 compiler from a documented C11 subset with Message-Driven C (MDC) remote calls to MDP Version 11 tagged-word images. `mdp-golden`, `mdp-fast`, and Verilator execute the exact same output image.

### Example

```c
// compiler/examples/remote_call.c
int observed = 0;

void record(int value) { observed = value + computer(); }
int remote_add(int l, int r) { return l + r + computer() * 100; }

int main(void) {
  record(40)@1;                  // one-way message to node 1
  return remote_add(20, 22)@1;   // remote call returning a future
}
```

Compile and run the example:

```sh
bazel run //compiler:jmc -- compiler/examples/remote_call.c --nodes 2 \
  -o /tmp/remote_call.image
bazel run //:mdp-golden -- --image /tmp/remote_call.image --nodes 2 --events 50000 \
  --expect 0:300:10000008e --expect 1:800:100000029
```

Node 0 returns `INT(142)` (`0x10000008e`), and node 1 records `INT(41)` (`0x100000029`) in `observed`.

### Pipeline

| Stage | Responsibility |
| --- | --- |
| Parse | Lexes and parses one or more translation units with source-positioned diagnostics |
| Check | Validates types, declarations, storage classes, control flow, and linkage |
| Lower | Maps C to the MDP stack-frame ABI, native memory transactions, faults, messages, and `CALL` vectors |
| Link | Resolves branches, object addresses, function pointers, and external or internal symbols into one image |

Protected bootstrap and runtime code links at `0x1000`. Application code and `CALL`-vector targets begin at code-cache base `0x30000`. Unsupported constructs emit diagnostics rather than silently compiling.

### Language surface

| Area | Supported features |
| --- | --- |
| Types | Signed and unsigned word scalars, `_Bool`, enums, structs, unions, bounded pointers, multidimensional arrays, function pointers, scoped typedefs |
| Qualifiers | Recursive `const`, `volatile`, and `restrict` |
| Expressions | C integer promotions, pointer arithmetic and casts, `?:`, short-circuit logic, single-evaluation updates |
| Control flow | All loops, nested `switch` labels, `goto` |
| Initialization | Recursive and designated initializers, compound literals, tentative definitions, block statics |
| Linkage | Multiple translation units, external and internal linkage |
| Layout | Word-addressed aggregates, by-value aggregate parameters and results, LSB-first bit-fields, flexible array members, `_Alignas` through 64 words |
| C11 | `_Atomic`, `<stdatomic.h>`, `_Generic`, `_Thread_local`, `_Static_assert`, `inline`, `_Noreturn` |
| Literals | Integer suffixes, character constants, `u8`/`L`/`u`/`U` strings |
| MDC | Direct and indirect `f(...)@node` remote calls, futures, bulk and aggregate arguments |

Runtime behavior notes:

- **Atomics**: sequentially consistent read-modify-write and multiword aggregate operations mask message dispatch around their critical sequence.
- **Threads**: `_Thread_local` maps one C abstract thread to each physical node, so remote activations observe the destination node's thread-local state.
- **Reclamation**: node-local free lists recycle 512-word process blocks and 1,024-word bulk-payload blocks.

### Compiler verification targets

| Target | Mesh | Coverage |
| --- | --- | --- |
| `//compiler:jmc_test` | Host | Front-end diagnostics, encoding, split link map, and symbol generation |
| `//compiler:c_differential_test` | 1-2 nodes | Directed C/MDC feature battery plus 30 deterministic randomized single- and two-node programs checked against native C++ oracles |
| `//compiler:generated_tests` | 1-16 nodes | Every program in [`compiler/examples/`](compiler/examples), verified in `mdp-golden` and Verilator RTL |
| `//compiler:historical_dirichlet_rtl_test` | 4 x 1 x 1 | Maskit Figs. 5.3-5.5: neighbor exchange, five global-norm barriers, and termination |
| `//compiler:send_fault_rtl_test` | 1 node | Two re-entrant `SEND`-buffer faults, backpressure release, and recovery to `INT(77)` |
| `//compiler:mesh512_golden_test` | 8 x 8 x 8 | Array transfer from node 0 to node 511 and remote code fetch in the sparse golden model |
| `//compiler:mesh512_rtl_test` | 8 x 8 x 8 | Same image on all 512 Verilated MDP/router instances (completes in 66,496 cycles) |
| `//compiler:historical_hop512_golden_test` | 8 x 8 x 8 | Maskit Hop: four tours, 2,048 remote calls, and process-block reclamation |

The 512-node targets run under `//:long_tests`. Historical adaptations (factorial, Hop, one- and two-way producers, and Dirichlet) are attributed to Daniel Maskit; the factorial case takes five `FUT` faults, wakes frames in reverse order, and returns `720`.

<details>
<summary>512-node image and topology details</summary>

- Common bootstrap, runtime, and data rows use `*` broadcast records. Per-node state uses explicit node rows, and initial application rows target node 0 only. Simulators and FPGA loaders share this contract.
- Source ranks are dense `0..511`. Node-number registers (NNR) and routing words use `x | (y << 5) | (z << 10)`, mapping ranks 0, 256, and 511 to `0x0000`, `0x1000`, and `0x1ce7`.
- Topologies larger than 32 nodes require an explicit `--mesh XxYxZ` flag.
- Run `bazel build --config=rtl-lint //sim:j_machine_sparse512_rtl` to elaborate and lint the full `8 x 8 x 8` RTL.

</details>

See [`compiler/README.md`](compiler/README.md) for the complete grammar, ABI, image format, CLI flags, and unsupported constructs.

## Browser workbench (`web/`)

`web/` packages a standalone browser IDE combining a tiling window manager, a persistent virtual filesystem, Monaco, a Message-Driven C LSP server, WebAssembly builds of `jmc` and the 2/4/16/512-node sparse Verilator simulators, a causal network trace scrubber, and a graphical framebuffer display.

```sh
# Run the pure-JS unit tests (also included in //:tests)
bazel test //web:unit_tests

# Build and serve the static workbench locally
bazel run //web:build
bazel run //web:serve
```

See [`web/README.md`](web/README.md) for toolchain prerequisites, URL query parameters, and tutorial details.

## AWS F2 target

`aws_f2/` wraps the full `8 x 8 x 8` J-Machine mesh in `cl_j_machine` for the AWS F2 Small Shell, keeping AWS and Vivado integration outside `rtl/`. It pairs an AXI-Lite OCL control plane (`cl_j_machine_ocl.sv`) with a lossless 4 GiB PCIM memory adapter (`j_machine_f2_pcim_memory.sv`).

```sh
bazel build //aws_f2:hdk
bazel build //aws_f2:cl_bundle
bazel test //aws_f2:tests
```

`//aws_f2:tests` runs six verification targets:

- `//aws_f2:cl_j_machine_ocl_test` — OCL AXI-Lite ordering, `SLVERR` guards, soft-reset drain, per-bit W1C errors, and anti-tear latched reads.
- `//aws_f2:j_machine_f2_core_test` — end-to-end OCL, `j_machine_f2_core`, mesh, and PCIM integration.
- `//aws_f2:cl_j_machine_lint_test` — Verilator `-Wall --assert` lint of `cl_j_machine` against the pinned Small Shell interfaces.
- `//aws_f2:pcim_memory_test` — multi-outstanding PCIM transactions, tree arbitration, out-of-order responses, backpressure, and ROM protection.
- `//aws_f2:mdp_qrb_backpressure_test` — four-word queue-row commit backpressure.
- `//aws_f2:cl_bundle_layout_test` — HDK CL bundle layout and file-list verification.

See [`aws_f2/README.md`](aws_f2/README.md) for Small Shell interface details and DCP packaging notes.

## Source hierarchy

| File | Role |
| --- | --- |
| `rtl/j_machine_pkg.sv` | MDP Version 11 tags, opcode/fault maps, encoders, and link types |
| `rtl/j_mdp_core.sv` | Instruction engine, contexts, register file, faults, and translation table |
| `rtl/mdp_message_unit.sv` | QBM/QHL queues and four-word queue-row-buffer commits |
| `rtl/mdp_network_output.sv` | Message assembly, eight-word FIFO, headers, and flit emission |
| `rtl/mdp_network_input.sv` | Flit-pair reassembly and receive backpressure |
| `rtl/j_mesh_router.sv` | Dimension routing, header stripping, wormhole locks, and two priorities |
| `rtl/j_node.sv` | MDP core, message unit, and network endpoint integration |
| `rtl/j_machine_mesh.sv` | Parameterized 3-D system interconnect |
| `rtl/j_machine_mesh_512.sv` | Concrete 512-node, `8 x 8 x 8` FPGA-facing mesh wrapper |
| `rtl/fpu/j_fpu_hardfloat.sv` | Three-stage binary32/binary64 HardFloat pipeline |
| `rtl/fpu/j_fpu_mmio.sv` | Target-neutral tagged-word MMIO adapter |
| `rtl/fpu/j_node_fpu.sv` | Per-core `j_node` wrapper with private HardFloat MMIO FPU |
| `golden/mdp_golden.hpp`, `golden/mdp_golden.cpp` | Independent instruction-accurate C++20 oracle API and model |
| `golden/mdp_golden_cli.cpp`, `golden/golden_test.cpp` | `mdp-golden` CLI and standalone unit test suite |
| `fastsim/mdp_fast.hpp`, `fastsim/mdp_fast.cpp` | Active-node worklist, COW decoded-page cache, and multithreaded simulator |
| `fastsim/mdp_fast_cli.cpp`, `fastsim/fastsim_test.cpp` | `mdp-fast` CLI and differential verification suite |
| `compiler/JMachineC/Codegen.lean`, `compiler/Main.lean` | Lean 4 lowering, ABI, relocation, image emission, and `jmc` CLI |
| `compiler/Test.lean`, `compiler/differential_test.cpp` | Compiler unit suite and randomized C differential test harness |
| `sim/mdp_memory_sim.sv`, `sim/j_machine_verilator_top.sv` | Dense 1M-word Verilator memory and two-node top with interrupt/DRAM-error injection |
| `sim/mdp_sparse_memory_dpi.sv`, `sim/j_machine_verilator_sparse_top.sv` | Sparse DPI memory adapter and parameterized hierarchical Verilator mesh |
| `sim/main.cpp`, `sim/j_mesh_router_test.cpp` | Two-node architectural conformance suite and standalone router testbench |
| `sim/image_runner.cpp`, `sim/sparse_image_runner.cpp` | Generic dense and sparse Verilator image runners |
| `sim/j_node_backpressure_top.sv`, `sim/send_fault_runner.cpp` | Standalone backpressure target and re-entrant `SEND`-fault oracle |
| `aws_f2/design/cl_j_machine.sv`, `aws_f2/design/cl_j_machine_ocl.sv` | AWS F2 Small Shell top and AXI-Lite OCL control plane |
| `aws_f2/design/j_machine_f2_core.sv`, `aws_f2/design/j_machine_f2_pcim_memory.sv` | Platform core integration and lossless 512-node to 4 GiB PCIM memory binding |
| `web/` | Static browser workbench, LSP server, Wasm build scripts, and unit tests |
| `.github/workflows/ci.yml` | GitHub Actions CI workflow for Bazel tests, RTL lint, F2 bundle, and web tests |

## Normative references

- **Instruction-level contract**: [Message-Driven Processor Architecture Version 11, MIT AI Memo 1069](https://www.bitsavers.org/pdf/mit/ai/aim/AIM-1069.pdf).
- **Associative translation organization**: [Architecture of a Message-Driven Processor](https://people.eecs.berkeley.edu/~kubitron/courses/cs258-S02/handouts/papers/dally-architecture.pdf).
- **Routed-link mechanisms**: [The J-Machine Network](https://www.researchgate.net/publication/3514621_The_J-machine_network), DOI `10.1109/ICCD.1992.276305`.
- **System-level evaluation**: [The J-Machine Multicomputer: An Architectural Evaluation](https://people.eecs.berkeley.edu/~kubitron/courses/cs258-S08/handouts/papers/p224-noakes.pdf).

Read [`docs/CONFORMANCE.md`](docs/CONFORMANCE.md) for the complete conformance matrix and open validation items, or open [`docs/implementation.html`](docs/implementation.html) for a self-contained implementation and portability summary.

## License

Copyright 2026 Ranvier Labs.

Except for the historical examples listed below, this repository is licensed
under the [Apache License 2.0](LICENSE):

- `compiler/examples/historical_factorial.c`, adapted from Maskit Figure 2.1;
- `compiler/examples/historical_hop.c`, adapted from Maskit Figure 3.3;
- `compiler/examples/historical_producer_one_way.c`, adapted from Maskit Figure
  5.1;
- `compiler/examples/historical_producer_two_way.c`, adapted from Maskit Figure
  5.2; and
- `compiler/examples/historical_dirichlet.c`, based on Maskit Figures 5.3-5.5.

Each file identifies its source as Daniel Maskit, *A Message-Driven Programming
System for Fine-Grain Multicomputers*, Caltech master's thesis, 1994, DOI
[`10.7907/Z9J38QKJ`](https://doi.org/10.7907/Z9J38QKJ). The project license does
not apply to material attributed to that publication. Build dependencies are
fetched separately and remain under their upstream licenses.

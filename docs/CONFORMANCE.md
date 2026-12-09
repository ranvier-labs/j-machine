# MDP Version 11 conformance status

This document separates architectural implementation from current verification coverage. **Implemented** means the published MDP Version 11 mechanism exists in RTL. **Verified** means an automated test directly exercises it. Mechanisms without a directed test stay intact in RTL rather than falling back to a simplified substitute.

| Contract | Implemented | Verification coverage |
| --- | --- | --- |
| 36-bit word and all 16 tag encodings | Yes | Every tag in the 6,656-case checked pure-opcode differential matrix (`//sim:rtl_conformance_test`) |
| Packed 17-bit high/low instructions | Yes | High-instruction fetch and phase advance (`//sim:rtl_conformance_test`) |
| Published MDP Version 11 opcode numbers | Yes | All 26 pure ALU/tag opcodes plus directed stateful `READ`, `WRITE`, `READR`, `WRITER`, `LDIP`, `LDIPR`, `ENTER`, `XLATE`, `INVAL`, `PROBE`, `SEND`, `SEND2E`, all seven branches, `CALL`, and `SUSPEND` paths |
| Normal and register-mode operands | Yes | Register, immediate, memory, and special-register operands |
| Checked and unchecked execution | Yes | 6,656 checked opcode/tag-pair cases plus unchecked setup and fault handlers |
| Fault priority, save state, and vectors `0x00`-`0x12` | Yes | `TYPE`, `FUT`, `CFUT`, asynchronous `QUEUE`, and re-entrant `SEND` vectoring, plus catastrophe guard and post-catastrophe halt |
| Three contexts and priority preemption | Yes | Background, priority-0, and priority-1 preemption plus post-`SUSPEND` asynchronous fault handling |
| Full 20-bit address space and priority switch | Yes | ROM and external-memory paths |
| Base/limit, absolute `A0`, and queue-relative `A3` | Yes | Absolute fetch and `A3` message arguments |
| Two-way associative translation row `[data0,key0,data1,key1]` | Yes | Exact two-way row, `XLATE`/`PROBE` hits, `PROBE` miss, and foreground-only `INVAL` scope |
| Two priority queues and four-word QRB commit | Yes | Priority-1 receive, circular queue wraparound, 1,024-word queue cap, and active four-word queue raising `QUEUE` before the next fetch |
| Four send instructions and eight-word output FIFO | Yes | `SEND`/`SEND2E` including memory operands; forced-full FIFO takes and recovers from `SEND` fault 3 (`//compiler:send_fault_rtl_test`) |
| X-Y-Z routing, header stripping, message locks, and priority preemption | Yes | Standalone router verification for VC independence, round-robin fairness, 1-flit/cycle throughput, X-Y-Z routing, header stripping, and post-tail reset (`//sim:j_mesh_router_test`), plus multi-node mesh delivery |
| Parameterized 3-D mesh | Yes | `2 x 1 x 1` differential target, `4 x 1 x 1` Dirichlet target, and `8 x 8 x 8` 512-node executable target |
| DRAM-error input and architectural `DRAMERR` fault | Yes | External operand read at `0x03000`; vector `0x45` records fault-time `MAR` and `FIP` |
| External interrupt and `INTERRUPT` vector | Yes | Asserted after software unmasks interrupts; vector `0x41` records the interrupted `FIP` |
| `CFUT`/`FUT` and tag-specific checked faults | Yes | `CFUT` `READ`-fault differential fixture and recursive MDC factorial forcing `FUT` with exact `EQ` on both nodes |
| `CALL`-vector table | Yes | Linked external-code targets exercised by every compiled local and remote call |
| Arithmetic, logical, comparison, and branch edge cases | Yes | 6,656-case pure checked tag matrix, directed ALU payload edge cases, and taken/not-taken outcomes for every conditional branch |
| High-throughput multithreaded simulator (`mdp-fast`) | Yes | Active-node sleep/wakeup, copy-on-write broadcast page isolation, self-modifying-code invalidation, ISA edge cases, differential checks against `golden::Machine`, and 512-node workloads (`//fastsim:fastsim_test`) |
| IEEE binary32/binary64 target service | Yes | Three-stage pipelined `rtl/fpu/j_fpu_hardfloat.sv` (folded `mulAddRecFN`, two `recFNToFN` unrecoders, optional `ENABLE_F64`): all six rounding modes, tininess latching, corner matrix, integer conversions, and randomized SoftFloat differential tests (`//rtl/fpu:j_fpu_hardfloat_test`) |
| Tagged-word FPU MMIO adapter and per-core wrapper | Yes | `rtl/fpu/j_fpu_mmio.sv` (`RESPOND_ON_WRITE`, sticky write-one-to-clear `STATUS[11]`, dedicated launch registers with backpressured launch isolation, busy-start/concurrent-write checks in `//rtl/fpu:j_fpu_mmio_hardfloat_test`) and per-core `rtl/fpu/j_node_fpu.sv` integration (`//rtl/fpu:j_node_fpu_test`) |
| AWS F2 HDK source target | Yes | Pinned official F2 HDK, Small Shell CL bundle (`//aws_f2:cl_bundle_layout_test`), Small Shell Verilator lint (`//aws_f2:cl_j_machine_lint_test`), OCL contract (`//aws_f2:cl_j_machine_ocl_test`: soft-reset drain, `SLVERR` guards, per-bit W1C, anti-tear latched reads), multi-outstanding tree-arbitrated 4 GiB PCIM (`//aws_f2:pcim_memory_test`), end-to-end OCL+mesh+PCIM (`//aws_f2:j_machine_f2_core_test`), and QRB backpressure (`//aws_f2:mdp_qrb_backpressure_test`); routed Vivado DCP remains external |
| Lean 4 C/MDC compiler (`jmc`) | Yes | Unit suite (`//compiler:jmc_test`), 40+ dual-model example regressions (`//compiler:generated_tests`), and directed plus 30 deterministic randomized single- and two-node programs checked against native C++ oracles (`//compiler:c_differential_test`) |
| Browser workbench and WebAssembly runtime | Yes | Pure-JS unit tests (`//web:unit_tests`) for virtual filesystem, image validation, LSP lexical indexing/framing, keyboard/tiling shell, documentation links, and causal network trace scrubbing; Wasm integration tests cover 2/4/16/512-node simulators and bundled examples |

## Golden-model and fast-simulator differential verification

`mdp-golden` (`golden::Machine`) operates independently of Verilator and the SystemVerilog decoder. It loads encoded 36-bit images and steps architectural events while Verilator steps clock cycles. `//sim:rtl_conformance_test` compares both models at architectural checkpoints across:

- checked `ADD` and external-memory writes;
- all 26 pure ALU/tag opcodes across every pair of the 16 input tags (6,656 cases), checking exact result words and fault selection, plus directed ALU payload edge cases;
- both associative `ENTER` ways, `XLATE`/`PROBE` hits, `PROBE` miss, and foreground-only `INVAL`;
- direct and register-mode IP loads, `CALL`-vector/FIP return, and both outcomes of every conditional branch;
- two-node priority message delivery, `SEND` memory operands, priority-1 preemption, circular queue wraparound, the 1,024-word queue cap, queue consumption, `SUSPEND`, and post-`SUSPEND` asynchronous fault handling;
- node-number special-register initialization;
- checked `TYPE`-fault and `CFUT` `READ`-fault selection and vectoring plus post-catastrophe halt behavior;
- an asynchronous external interrupt after architectural unmasking, including the exact saved continuation;
- an active priority queue filling with `I=F=0`, including the `QUEUE` vector and exact pre-fetch `FIP`; and
- an injected external-memory read error, including `DRAMERR` selection and the exact fault-time `MAR` and `FIP` recorded by the handler.

`//:golden_test` compiles warning-clean and covers representative arithmetic, carry, multiply, shift, rotate, logical, tag, comparison, equality, encoding, and fault vectors. `//sim:j_mesh_router_test` isolates `j_mesh_router` to verify virtual-channel independence, round-robin fairness, 1-flit/cycle throughput, X-Y-Z dimension turns, header stripping, and post-tail state reset.

`//fastsim:fastsim_test` validates `mdp-fast` (`FastMachine`) against `golden::Machine` across unit vectors (sleep/wakeup, copy-on-write broadcast page isolation, self-modifying-code decoded-page invalidation, and ISA edge cases), single- and multi-threaded compiled image runs, and 512-node `mesh512` and parallel compute workloads.

Remaining cross-product coverage focuses on stateful memory, register, translation, message, and control opcodes, which require directed fixtures rather than arbitrary tag pairs.

## Compiler-generated image verification

`//compiler:generated_tests` compiles fresh MDP Version 11 images with `jmc` before each run. Both `mdp-golden` and Verilator RTL verify exact final tagged words:

| Source program | Verified property | Expected word |
| --- | --- | --- |
| `factorial.c` | Recursion, `factorial(6)` | `INT(720) = 0x1000002d0` |
| `control.c` | Global state, `for`, `if`, `continue` | `INT(40) = 0x100000028` |
| `conditional_updates.c` | Selected-arm and right-associative `?:`, `do`/`while` break/continue, single-evaluation prefix/postfix and compound updates, signed/unsigned and pointer compound operations | Result `INT(331)`; exact trace globals `3`, `1`, `1`, `192`, `13` |
| `declarations_goto.c` | Multiple declarators, comma expressions, declaration-form `for`, labels/`goto`, pointer scalar conditions and null conversions, plus placed-call coexistence | Node 0 `INT(145)`; static locals `3`, `6`; node 1 observes `INT(5)` |
| `block_declarations.c` | Block function prototypes and extern-object shadowing, mixed function/object declarators, `auto`/`register`, register parameters, and file/block `_Static_assert` | Result `INT(134)`; global updated to `INT(9)` |
| `nested_calls.c` | Nested multi-argument frame and spill safety | `INT(33) = 0x100000021` |
| `operators.c` | `while`, `break`, short circuit, updates, shifts, bitwise operations | `INT(59) = 0x10000003b` |
| `division.c` | Signed general division/remainder plus power-of-two remainder, including `INT_MIN` | Result `INT(42)`; exact `-4`, `4`, `0` fast-path observations |
| `integer_types.c` | `_Bool`, distinct word-sized integer ranks, promotions, suffix/character literals, modulo unsigned arithmetic, division, shift, and ordering | `INT(65535) = 0x10000ffff` |
| `string_literals.c` | Adjacent/escaped narrow word strings, inferred and explicit array bounds, `sizeof`, global/static string and object-address relocations | `INT(255) = 0x1000000ff` |
| `wide_literals.c` | C11 `L`/`u`/`U` character constants, `u8`/wide strings, universal character names, raw Unicode, prefix-promoted concatenation, multicharacter constants, typed pointers/arrays, and a placed call carrying wide integer types | Node 0 `INT(1222) = 0x1000004c6`; exact scalar-word and UTF-8-word storage checked |
| `switch.c` | Cases nested beneath `if`/`while`, non-compound switch body, nested switches, default, fallthrough, and nearest-break behavior | `INT(211) = 0x1000000d3` |
| `pointers.c` | `ADDR` bounds, arrays, decay, dereference, `sizeof` | `INT(37) = 0x100000025` |
| `pointer_arithmetic.c` | Typed `ADDR` movement/difference, casts, null and pointer comparison | `INT(116) = 0x100000074` |
| `aggregates.c` | Structs, unions, nested/indirect members, copy, self pointers | `INT(392) = 0x100000188` |
| `aggregate_by_value.c` | Full-width struct/union parameters and caller-owned results through direct, nested, and function-pointer calls | `INT(208) = 0x1000000d0` |
| `compound_literals.c` | Frame-backed C99 scalar/array/struct compound literals, lvalue mutation and identity, aggregate arguments, unevaluated `sizeof`, and typed null initialization of omitted pointer subobjects | `INT(167) = 0x1000000a7` |
| `designated_initializers.c` | Recursively nested initialization, brace elision, chained array/member designators, source-order continuation and override, inferred aggregate-array bounds, nested strings, aggregate-valued expressions, and union active-member zeroing | `INT(1033) = 0x100000409` |
| `typedefs.c` | Scoped aliases for scalar, pointer, array, and aggregate types | `INT(20) = 0x100000014` |
| `function_pointers.c` | Recursive function declarators, function typedefs, non-null index encoding, null comparison, local/global/static relocations, and native indirect `CALL Rn` | `INT(128) = 0x100000080` |
| `qualifiers.c` | Recursive `const`/`volatile`/`restrict` types and qualified access | `INT(31) = 0x10000001f` |
| `enums.c` | Distinct enum types, enumerator constant expressions, bounds, and switch labels | `INT(20) = 0x100000014` |
| `multi_main.c` + `multi_library.c` | Prototypes, two translation units, `extern` data linkage | `INT(29) = 0x10000001d` |
| `static_main.c` + `static_library.c` | Same-spelling internal-linkage functions/objects and persistent block statics across two translation units | `INT(162) = 0x1000000a2` |
| `function_specifiers_main.c` + `function_specifiers_external.c` | C11 declaration-specifier ordering, repeated/static/external `inline`, distinct inline definition plus one external definition, and `_Noreturn` propagation/fallthrough trapping | `INT(41) = 0x100000029` |
| `alignment.c` | C11 `_Alignas`/`_Alignof`, zero and repeated alignment specifiers, aligned globals/locals/compound literals, member-induced aggregate padding, pointer-visible placement, and aligned by-value aggregate parameters | `INT(1098) = 0x10000044a`; globals at aligned addresses `0x800` and `0x810` |
| `atomics.c` | C11 `_Atomic(type-name)` and qualifier forms for integer, pointer, struct, and union objects; scalar transactions, masked multiword aggregate snapshots/stores, stable assignment values, and sequentially consistent RMW operations preserving the MDP message-dispatch mask | `INT(725) = 0x1000002d5`; counter `INT(3)`, flags `INT(255)`, cursor capability at `0x805`; final aggregate words at `0x806..0x80e` |
| `stdatomic.c` | Compiler-owned C11 `<stdatomic.h>` typedefs/macros and generic operations: init, scalar/pointer/aggregate load/store/exchange/CAS, integer/pointer fetch ops, atomic flags, lock-free queries, dependency suppression, fences, explicit orders, and failure-order checks | `INT(160) = 0x1000000a0`; counter `INT(15)`, bits `INT(1)`, cursor `values + 1`, pair `{8, 9}`, flag set |
| `generic_selection.c` | C11 `_Generic` compatible-type/default selection, non-evaluation of control and unselected associations, scalar/pointer/aggregate matching, and lvalue preservation | `INT(35) = 0x100000023`; side-effect counter remains `INT(0)` |
| `bit_fields.c` | LSB-first 32-bit allocation units, signed/unsigned/`_Bool` fields, unnamed and zero-width padding, non-straddling rollover, union overlap, positional/designated static and automatic init, and masked updates | `INT(2858) = 0x100000b2a`; packed state words `0x1000090fe`, `0x10000000f`; crossing words `0x100000001`, `0x10000abca` |
| `flexible_arrays.c` | C99 flexible member prefix layout and `sizeof`, recursive containment constraints, fixed-prefix init/copy, and bounded trailing access through a larger array capability | `INT(48) = 0x100000030`; backing prefix/contents `5, 3, 5, 7, 11, 13` |
| `thread_local.c` | C11 `_Thread_local` at file and block scope, `static`/`extern` combinations, and destination-node thread state across a placed call | Node 0 `INT(30)` with state `5, 6, 2`; node 1 state `8, 6, 2` |
| `remote_call.c` | Two-node void spawn, `FUT`/`SET` value return, `NNR` | Node 0 `INT(142)`, node 1 global `INT(41)` |
| `remote_function_pointer.c` | Runtime-selected nonzero `CALL`-vector index transported by `function(args)@rank` | Node 0 `INT(43) = 0x10000002b` |
| `remote_integer_types.c` | Unsigned and `_Bool` scalar arguments and future returns through `function(args)@rank` | Node 0 `INT(3)`; node 1 observes `INT(0xffffffff)` and `_Bool(1)` |
| `remote_string_literals.c` | Narrow string transported through the historical length-delimited word-pointer envelope | Node 0 `INT(213)`; node 1 checksum `INT(212)` |
| `remote_aggregate.c` | Direct/indirect multiword parameter and result envelopes, caller-owned per-word `FUT`s, priority-process suspension/wake, and result-block reclamation | Node 0 `INT(127)`; both nodes score `INT(73)`; node 1 records one `FUT` fault |
| `remote_bit_fields.c` | Packed bit-field object transported as a two-word aggregate parameter/result with signed extraction and masked updates on the receiver | Node 0 `INT(20)`; node 1 packed observation words `0x10000078d`, `0x10000000e` |
| `remote_bulk.c` | Historical length-delimited `(length, pointer)` argument | Node 0 `INT(29)`, node 1 global `INT(28)` |
| `remote_bulk_limit.c` | Dynamic bulk envelope above `QHL`'s 1,020-word maximum fails before mailbox allocation or `SEND` | Node 0 result remains `SYM(0)`, error status `INT(1)`; node 1 callee-entry global remains `INT(0)` |
| `code_cache.c` | Cold distributed-code fetch, two install chunks, acknowledgement pacing, second-call cache hit | Node 0 `INT(1122)`, one request, two installs/acks |
| `futures.c` | Two deferred assignments followed by access-time forcing | Node 0 `INT(32)`, node 1 global `INT(2)` |
| `suspension.c` | `FUT` fault, process save/link, `SUSPEND`, `SET` wake, restore | Node 0 `INT(41)`, both node globals `INT(1)` |
| `reclamation.c` | Twenty bulk calls, process/payload free-list reuse, and fixed high-water mark | Node 0 `INT(770)`, node 1 global `INT(20)` |
| `send_fault.c` | Full output FIFO, two re-entrant architectural `SEND` faults, state restore | Standalone RTL resumes with `INT(77)`, counter at least `2`, last fault `3` |
| `mesh512.c` | 512 identities and node-0 to node-511 bulk invocation | Node 0 `INT(539)`, node 511 global `INT(28)` |
| `historical_factorial.c` | Maskit Figure 2.1 remote recursion, five `FUT` suspensions/wakes, reclamation | Node 0 `INT(720)`, `FUT` counts node 0 `2`, node 1 `3` |
| `historical_hop.c` | Maskit Figure 3.3 control and communication flow on two nodes | Four visits per node, terminal count `5` |
| `historical_hop.c` (512 nodes) | Four complete tours of the concrete `8 x 8 x 8` allocation | 2,048 remote calls; node 511 last observation `INT(2044)` |
| `historical_producer_one_way.c` | Maskit Figure 5.1 one-way bulk-message flow | 40 arrivals; payload checksum `INT(1120)` |
| `historical_producer_two_way.c` | Maskit Figure 5.2 deferred remote returns and second forcing loop | 16 arrivals, 14 architectural `FUT` faults, payload checksum `INT(448)` |
| `historical_dirichlet.c` | Maskit Figures 5.3-5.5 distributed init, face exchange, per-step norm barriers, and termination | Four nodes converge to `INT(5)` after five steps; final/step checksums `INT(20)` |

Additional compiler test coverage:

- **`//compiler:jmc_test`** checks the MDP Version 11 `ADD` encoding, split protected-ROM/external-application link map, direct `CALL`-vector targets, global initialization, symbol generation, and positioned diagnostics for rejected constructs.
- **`//compiler:c_differential_test`** compiles a directed C/MDC feature battery plus 25 deterministic randomized single-node UB-free programs and 5 deterministic randomized two-node remote programs with `jmc`, executes each image in `golden::Machine`, and verifies exact 32-bit checksums and invariants against native C++ reference oracles.
- **`//compiler:generated_tests`** also verifies `rule110`, `distributed_mandelbrot` (4-node), and `message_hotspot` (16-node) in `mdp-golden`, while `//compiler:images` additionally builds `life16`, `heat16`, and `mesh_rainbow` (512-node).

See [`compiler/README.md`](../compiler/README.md) for the accepted C subset and ABI; unsupported syntax produces diagnostics rather than silently compiling.

## Target boundary

`j_machine_mesh` exposes two storage transactions per node:

- a stable request/response 36-bit processor word port with 20-bit addresses; and
- a 144-bit, four-enable queue-row write port with 18-bit row addresses.

The two-node Verilator target binds those ports to full `2^20`-word arrays. The parameterized four-node Dirichlet and 512-node targets bind sparse per-node memories over the same processor/QRB protocol, preserving ROM write protection, one-cycle reads, loader/debug access, and the DRAM-error input without allocating 512 dense arrays.

The two-node Verilator adapter also exposes independent interrupt inputs and per-node DRAM-error enables with an injected external address. Normal image runs keep them low; `//sim:rtl_conformance_test` drives node 0 and compares the resulting vectors and saved state against `mdp-golden`.

The standalone backpressure target (`sim/j_node_backpressure_top.sv`) binds the same ports to dense memory, holds receive links idle, and gates the two egress virtual-network `ready` inputs. `//compiler:send_fault_rtl_test` holds both low until the runtime records two `SEND` faults, then releases backpressure and verifies the restored continuation, retry-frame release, fault number, and final result.

The text image loader accepts `NODE ADDRESS WORD` and `* ADDRESS WORD`, applying wildcard broadcast rows before explicit per-node rows:

- `mesh512.image` encodes 686,884 loader writes in 3,166 data rows (1,338 common rows plus 1,828 targeted state and node-0 application rows). Node 511 starts without application code until the priority-1 installer writes `0x30000` and publishes readiness.
- The replicated 512-node Hop image encodes 1,051,136 loader writes in 2,051 common rows plus 1,024 node-specific rows. Its 1.8-billion-event oracle completes all 2,048 remote invocations and checks terminal observations and pool reclamation.

Internally, each priority virtual network carries 18-bit flits (two historical 9-bit phits), modeling all published routing operations, three dimension headers, header consumption, priority preemption, and tail framing. Pin-level 9-bit serialization, synchronization, and pad turnaround belong in a board-specific FPGA target rather than the software simulation top.

## Continuous verification and workbench coverage

- Continuous integration ([`.github/workflows/ci.yml`](../.github/workflows/ci.yml)) runs `bazel test //:tests`, Verilator RTL lint (`bazel build --config=rtl-lint //sim:j_machine_verilator_rtl`), AWS F2 CL bundle packaging (`bazel build //aws_f2:cl_bundle`), and the pure-JS web workbench unit tests (`//web:unit_tests` / `node --test`).
- The browser workbench shares a strict, line-numbered image parser (`web/site/core/image-format.js`) across the runtime, debugger, and tests, validates `.jmtrace` archives on import, and executes the same Verilator sparse RTL and `jmc` images as the native Bazel targets.

## Work still requiring primary-source validation

- **Exhaustive stateful-opcode testing**: directed fixtures cover key stateful paths, and the pure ALU/tag matrix is exhaustive, but every addressing-mode and fault-precedence combination for stateful opcodes is not yet exhaustively tested.
- **Historical cycle traces**: no cycle-by-cycle comparison against surviving original MDP simulator traces has been performed.
- **External DRAM control registers**: exact external DRAM refresh and ECC register behavior beyond the visible memory and error interfaces is not modeled.
- **Physical 9-bit channels and hardware signoff**: 9-bit pin-level serialization, board timing, and routed Vivado DCP signoff on AWS F2 hardware remain platform work.
- **Remaining ISO C front-end features**: `long long`, floating-point literals and types, variadic and old-style calls, variable-length arrays, `long long`-dependent `<stdatomic.h>` aliases, and a full C preprocessor are not yet implemented in `jmc`.

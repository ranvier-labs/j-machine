# `jmc`: Lean 4 C compiler for the J-Machine

`jmc` is a clean-room Lean 4 compiler that compiles a defined subset of C into exact MDP Version 11 instruction words, resolving branches and CALL-vector entries into the text image format consumed by `mdp-golden` and Verilator. This is new work rather than recovered Message-Driven C source; see [`historical/PROVENANCE.md`](../historical/PROVENANCE.md) for the surviving GNU C port and original examples.

## Build and run

From `j_machine/`, build `jmc`, compile single- or multi-file programs, and run the resulting images in either simulator:

```sh
bazel build //compiler:jmc

bazel run //compiler:jmc -- compiler/examples/factorial.c \
  -o /tmp/factorial.image --listing /tmp/factorial.lst

bazel run //compiler:jmc -- compiler/examples/multi_main.c \
  compiler/examples/multi_library.c -o /tmp/multi_file.image

bazel run //:mdp-golden -- --image /tmp/factorial.image --events 10000 \
  --expect 0:300:1000002d0

bazel run //sim:image_runner -- --image /tmp/factorial.image --cycles 10000 \
  --expect 0:300:1000002d0
```

Run the compiler test and image-generation targets with Bazel:

```sh
bazel test //compiler:jmc_test
bazel test //compiler:generated_tests
bazel build //compiler:images
```

- `//compiler:jmc_test` runs the Lean compiler unit suite (`Test.lean`).
- `//compiler:generated_tests` builds `jmc` and both simulators, compiles the regression examples, and checks the generated images in `mdp-golden` and Verilator RTL (including `mdp-golden` checks for `rule110`, `distributed_mandelbrot`, and `message_hotspot`, plus both-simulator checks for two-node historical factorial, Hop, one-way producer, two-way producer/future, and four-node Dirichlet).
- `//compiler:images` builds every wired example image, including six multi-node and workbench images: `rule110`, `distributed_mandelbrot` (4-node), `message_hotspot` (16-node), `life16` (16-node), `heat16` (16-node), and `mesh_rainbow` (512-node `--distributed-code`).

## Command-line options

Pass one or more `.c` files to link them into a single MDP image. `jmc` merges compatible aggregate layouts, validates prototypes against definitions, resolves external functions, coalesces `extern` and tentative global declarations with one definition, and assigns translation-unit-local identities to internal-linkage functions and objects.

| Option | Behavior |
| --- | --- |
| `-o FILE` | Write the linked MDP image to `FILE`. |
| `--listing FILE` | Write an annotated instruction listing to `FILE`. |
| `--nodes N` | Emit a node-aware image with initialized priority queues and bootstrap execution of `main` only on logical rank `0`. |
| `--mesh XxYxZ` | Set mesh geometry for machines wider than a single 32-node X dimension. Validates each dimension against architectural NNR widths (5-bit X, 5-bit Y, 6-bit Z) and requires `X * Y * Z == N` (for example, `--nodes 512 --mesh 8x8x8`). |
| `--broadcast-image` | Emit target-neutral `* ADDRESS WORD` rows for code and shared initial data, followed by explicit per-node identity overrides. Both simulators expand this format directly (and an FPGA configuration controller can broadcast it directly), marking application code ready on every node with no software cache requests. Mutually exclusive with `--distributed-code`. |
| `--distributed-code` | Broadcast only the resident bootstrap/runtime image (`0x1000..0x1fff`) and shared data while placing the linked application section (`0x30000+`) on code-home node `0`. Remote nodes start with an unwritten application cache and clear ready flag, fetching exact linked words over the J-network before their first spawn invokes a function. Because code lands at the same linked addresses on every node, CALL vectors need no per-node relocation. Mutually exclusive with `--broadcast-image`. |
| `--source-map` | Append `\| @source LINE:COL` (or `FILE:LINE:COL` across multiple translation units) to word annotations in generated images and listings so debuggers and the browser workbench map MDP addresses back to C source locations. |

All application functions link into the writable external-code section starting at `0x30000`; bootstrap and resident MDC handlers occupy the protected `0x1000..0x1fff` region.

## Accepted C language

### Core syntax and types

- **Types and declarators**: `_Bool`; distinct plain, `signed`, and `unsigned` `char`; `signed` and `unsigned` `short`, `int`, and `long`; `void`; named `struct` and `union`; pointers; bounded multidimensional arrays; recursive C declarators; named and anonymous `enum` types with scoped enumerator constants; and scoped object, pointer, array, function, and aggregate `typedef` names following C ordinary-identifier shadowing rules.
- **Declarations and storage classes**: File- and block-scope function prototypes and function types; file- and block-scope `extern` object declarations; file-scope `static` functions and objects; tentative object definitions; default or explicit `auto` block-local objects; `register` locals and parameters (enforcing the address-taking constraint); persistent block-scope `static` objects (with zero, integer-constant, null-pointer, function-designator, object-address, or narrow-string initialization); multiple declarators; and C11 `_Thread_local` objects.
- **Qualifiers and specifiers**: Recursive `const`, `volatile`, and `restrict` qualification at declaration and pointer levels (`const` lvalues and qualifier-dropping pointer conversions are rejected, `volatile` accesses stay explicit, and `restrict` is restricted to pointer types); C11 `_Atomic(type-name)` and `_Atomic` qualifiers; `_Alignof(type-name)` and `_Alignas(type-name-or-constant)`; and repeated C11 `inline` and `_Noreturn` function specifiers in any declaration-specifier order.
- **Literals, constants, and preprocessing**: Decimal, octal, and hexadecimal 32-bit integer constants with `U`/`L`/`UL` suffixes; ordinary, `L`, `u`, and `U` character constants; ordinary, `u8`, `L`, `u`, and `U` string literals; universal character names; adjacent literal concatenation; escaped code units; comments; signed 32-bit integer constant expressions (for enumerator values, array bounds, global initializers, `switch` labels, and file- or block-scope `_Static_assert`); object-like integer `#define` directives; and `#include <stdatomic.h>`.
- **Aggregates and initializers**: `struct`/`union` layout and copy assignment, self-referential pointer members, C99 flexible array members, packed bit-fields, C99 block-scope scalar/array/struct/union compound literals, initializer-inferred 1D array bounds, and recursive C99 nested brace-list, designated, and aggregate-copy initializers.
- **Control flow and calls**: `if`/`else`, `while`, `do`/`while`, expression- or declaration-form `for`, arbitrary `switch` bodies with nested `case`/`default` labels and fallthrough, function-scoped labels and `goto`, `return`, `break`, and `continue`; direct and function-pointer calls, recursion, full-width `struct`/`union` parameters and return values by value, function designator decay, global/static function-pointer relocations, and native indirect MDP `CALL`.
- **Expressions and operators**: Variable and member assignment; prefix and postfix integer or pointer `++`/`--`; every integer compound assignment and pointer `+=`/`-=` (with exact single evaluation of each updating lvalue); exact scalar-to-`_Bool` normalization; explicit integer and pointer casts; unary `+`, `-`, `!`, `~`, `&`, and `*`; subscripting, array decay, `.` and `->`, and word-based `sizeof`; left-associative comma operator; signed and unsigned `*`, `/`, `%`, `+`, `-`, shifts, comparisons, equality, bitwise operators, integer promotions, and usual arithmetic conversions; typed/scaled pointer arithmetic, difference, comparison, and scalar pointer conditions; short-circuit `&&`/`||`; right-associative `?:` (evaluating only the selected arm with C integer/pointer/aggregate result compatibility); and C11 `_Generic`.

### Word-addressed types and arithmetic

`jmc` represents integers as MDP tagged 32-bit `INT` values. Following Maskit's word-addressed ABI, every integer scalar—including `_Bool` and `char`—occupies one addressable word, so `sizeof(_Bool)`, `sizeof(char)`, `sizeof(short)`, `sizeof(int)`, and `sizeof(long)` all equal `1` and `CHAR_BIT` is `32`. Plain `char`, `signed char`, and `unsigned char` remain distinct C types.

- **`_Bool` conversion**: Converting any integer, object pointer, or function pointer to `_Bool` stores exactly `0` or `1`.
- **Function pointers**: Stored as `CALL-vector index + 1` so entry `0` remains distinct from the null pointer, then decoded at local or remote indirect-call boundaries.
- **Signed vs. unsigned arithmetic**: Signed arithmetic stays checked so invalid tags and signed overflow trigger the architectural fault mechanism. Unsigned add, subtract, multiply, negation, and left shift bracket the operation with the MDP `U` flag for modulo-2^32 behavior; unsigned division and comparison use dedicated lowerings, and unsigned right shift uses `LSH`.
- **Division and remainder**: Signed division and non-power-of-two remainder run a fixed 32-step binary long-division runtime rather than input-dependent repeated subtraction. Positive compile-time power-of-two remainder divisors (including the pure `computers()` builtin) use a sign-correct mask lowering. Both paths handle `0x80000000` in unchecked mode and restore checked execution so `INT_MIN % 2^n` does not overflow its signed magnitude. Results truncate toward zero; division by zero and `INT_MIN / -1` retain C undefined behavior.

### Character and string literals

A narrow string literal has type array of plain `char` and emits one 32-bit word per decoded character followed by a zero word—matching MDP's word-addressed memory instead of inventing byte addressing. Adjacent literals concatenate before allocation. Direct `char`-array initialization copies the literal words and infers an omitted bound, while an exact explicit bound may omit the trailing zero as in ISO C; brace initializers likewise infer an omitted 1D array bound.

Global and static string pointers and explicit object-address constants relocate as bounded `ADDR` words. After an explicit cast to its word-pointer parameter type, a string crosses the MDC `(int length, int *data)` bulk-data convention with its characters unchanged.

- **Encoded-literal types**: `wchar_t` is `signed int`, `char16_t` is `unsigned short`, and `char32_t` is `unsigned int`—each occupies one 32-bit word.
- **Character encoding**: Ordinary, `L`, `u`, and `U` characters use one Unicode scalar per word. A `u8` literal holds its exact UTF-8 byte sequence, one byte per `char` word. Octal and hexadecimal escapes insert one direct code unit up to 32 bits; universal character names check Unicode scalar validity and C11 below-`U+00A0` restrictions before execution encoding.
- **Prefix concatenation**: Adjacent unprefixed tokens adopt the prefixed token's encoding before conversion, so `"\u03a9" u8""` contains `0xce, 0xa9, 0`. Mixing `u8` with a wide prefix is rejected per C11; differing wide prefixes (`L`, `u`, or `U`) emit a diagnostic rather than concatenating.
- **Multi-character constants**: Fold left by 8 bits, append the low byte of each character, retain the low 32 bits, and take the signedness of the prefixed character type.

### Initializers and compound literals

Initializer lists preserve their recursive C99 structure rather than flattening. You can chain array `[index]` and struct/union `.member` designators; later clauses override earlier ones in source order, and the next positional clause continues after the designated subobject. Brace elision, nested strings, aggregate-valued expressions, omitted-subobject zeroing, union active-member selection, and incomplete outer-array bound inference all use the selected subobject's exact type across automatic, static, global, and compound-literal storage.

Each block-scope compound literal owns a statically reserved region in the function frame and reinitializes whenever execution reaches it. Repeated evaluation of one syntactic occurrence preserves object identity while distinct occurrences stay distinct.

- Array literals decay to bounded `ADDR` values, aggregate literals participate in member access and by-value calls, and scalar or aggregate literals remain addressable lvalues.
- Recursive implicit initialization is type-directed: omitted object-pointer subobjects receive the MDP invalid-`ADDR` null representation rather than integer-tagged zero.
- `sizeof` retains an array compound literal's complete object type without allocating or evaluating its initializer.

### Alignment, bit-fields, and flexible array members

- **Alignment (`_Alignof`, `_Alignas`)**: Measured in addressed 32-bit MDP words. Scalars and pointers have fundamental alignment `1`; arrays inherit element alignment; structs and unions inherit the strictest member alignment with real internal and trailing padding. `jmc` supports power-of-two extended alignments through `64` words (matching the aligned MDC runtime frame boundary) plus the no-op `0`. Multiple specifiers pick the strictest requirement, type-name operands share `_Alignof`'s layout engine, redeclarations enforce C11 equivalence rules, and function frames round up to the program's strictest alignment so direct, indirect, and message-delivered aggregate parameters stay aligned.
- **Bit-fields**: Each allocation unit is one addressed 32-bit MDP word. Fields pack from least-significant to most-significant bit in declaration order, and a field that does not fit starts the next word rather than straddling it. An unnamed zero-width field forces the next word. Plain and `signed int` fields are signed; `unsigned` and `_Bool` keep their respective semantics. Reads mask and sign-extend as required, while assignment, `++`/`--`, and compound assignments perform masked read-modify-write that preserves adjacent fields. Positional/designated and static/automatic initialization merges co-located fields in source order. `jmc` enforces C type and width constraints and rejects `&`, `sizeof`, `_Alignas`, and `_Atomic` on bit-fields.
- **Flexible array members**: Inherit element alignment and occupy `0` words in the containing struct's `sizeof` (padding before the flexible member stays in the prefix). They must be the named last member of a struct with another named member. A struct containing one—and any union recursively containing such a struct—cannot be embedded in another struct or used as an array element, and the incomplete member cannot be initialized or passed to `sizeof`. Access through a cast from a larger backing array preserves that array's MDP capability bounds, so trailing subscripts stay bounds-checked.

### Function specifiers, generics, and threading

- **`inline` and `_Noreturn`**: Follow C11 linkage. A pure external `inline` definition stays translation-unit-local and does not supply the external definition; `extern inline` or any non-inline file-scope declaration in that unit produces the external definition. The linker allows multiple compatible inline definitions and at most one external definition, dispatching calls through that external definition to preserve single function addresses and the MDP CALL-vector ABI. `jmc` enforces the same-unit definition rule and restrictions on modifiable static objects and internal-linkage references. `_Noreturn` propagates across compatible declarations, rejects explicit `return`, and lowers reachable closing braces to a non-returning trap loop.
- **`_Generic` selection**: Performs zero runtime dispatch. `jmc` validates the controlling expression and every association, selects the single compatible type or default at compile time, and emits only the selected expression without evaluating controlling or unselected expressions. Because the AST and code generator retain the selected expression, assignment through `_Generic(...)` and `&_Generic(...)` preserve C11 lvalue rules.
- **`_Thread_local`**: Maps one C abstract thread to one physical MDP node. File-scope and block-scope `static`/`extern` `_Thread_local` objects (including internal/external linkage combinations and cross-declaration consistency checks) use initialized node-local data placement while preserving C storage-duration metadata and redeclaration rules. All message-driven activations on a node belong to that node's C thread and share its thread-local instances; `function(args)@rank` observes the destination node's instances. The runtime does not provide an API to create multiple C threads on one node.

### Atomics and `<stdatomic.h>`

`jmc` supports both C11 `_Atomic(type-name)` specifiers and `_Atomic` type qualifiers, including the grammar distinction at `_Atomic (`. Pointer conversions preserve atomic qualification; member access through an atomic struct or union is undefined per C11, so only whole-object atomic access is guaranteed.

- **Scalar and aggregate operations**: Integer and pointer atomic loads and stores are indivisible MDP memory transactions. Struct and union atomic lvalue conversions mask dispatch while copying every word into a stable frame snapshot; whole-object assignment snapshots the right operand first, then masks dispatch around the target store, returning the stable non-atomic snapshot.
- **Read-modify-write operations**: Atomic `++`/`--` and compound assignments are sequentially consistent RMWs. Code generation saves the architectural `I` message-dispatch mask, masks dispatch around the load-op-store sequence, and restores the exact prior mask afterward—working in both ordinary code and already-masked priority handlers.
- **`#include <stdatomic.h>`**: Selects a compiler-owned C11 header with an idempotent include guard. It defines `memory_order`, `atomic_flag`, all standard atomic aliases matching the `char`/`short`/`int`/`long` word ABI, `ATOMIC_*_LOCK_FREE`, `ATOMIC_VAR_INIT`, and `ATOMIC_FLAG_INIT`, plus generic operations for initialization, load, store, exchange, strong and weak compare-exchange, integer and pointer fetch operations, flag operations, lock-free queries, dependency suppression, and thread/signal fences (including every `_explicit` form).
- **Ordering and lock-freedom**: Weak compare-exchange takes the permitted no-spurious-failure path. Compile-time memory orders are validated against C11 constraints (including compare-exchange failure-order rules). The in-order MDP memory path acts as the ordering boundary, fences emit explicit `NOP` markers, RMW operations mask message dispatch across their critical region, and `atomic_is_lock_free` returns true for one-word objects and false for multiword aggregates. (`long long` atomic aliases wait on `long long` support.)

### Unsupported ISO C features

`jmc` diagnoses unsupported features rather than approximating them. Notable unimplemented ISO C features:

- Floating-point types and operations.
- `long long` (including `long long` aliases in `<stdatomic.h>`).
- Variadic and old-style (K&R) function calls.
- Variable-length arrays.
- Preprocessing beyond object-like integer `#define` directives and `#include <stdatomic.h>`.

## Message-Driven C extension

### Placement calls and rank addressing

Use the historical placement suffix `function(arguments)@computer` to invoke a function on another node. The callee can be a direct function name or a runtime function pointer; the latter decodes its non-null stored representation and sends the native CALL-vector index in the MDC function-identifier field.

Source code uses dense logical ranks: `computer()` returns `x + X * (y + Y * z)`, and `f(...)@rank` uses the same numbering. At the `SEND` boundary, `jmc` packs destinations as `x | (y << 5) | (z << 10)`. Return routes inside MDC messages remain physical NNR values for the hardware router. Unless you pass `--distributed-code`, code and initial data are replicated across nodes.

### Spawn envelope and argument marshalling

Remote calls use the published MDC spawn envelope:

```text
0  MSG(spawn-handler, total-length)
1  function identifier
2  receiver temporary
3  return length (-1 for void)
4  return computer
5  return address
6  logical argument count
7  first argument length
8  first argument data...
```

- **Scalars**: Length `1`.
- **Aggregates**: One logical argument of length `wordSize`, followed by tagged object words in order. Packed bit-field aggregates use this same path—transporting allocation-unit words unchanged and decoding fields on the receiver. Pointer-containing aggregates are rejected because an MDP `ADDR` names node-local storage.
- **Bulk `(int length, int *data)` pairs**: One logical argument. The sender emits the run-time length and reads that many bounds-checked words from the source object; the receiver reconstructs both C parameters and a bounds-tagged node-local copy. The 8-word example in Figures 4.2–4.3 is therefore a 16-word message including the header.
- **Length validation**: Before allocating a result mailbox or emitting any header or payload, the caller computes the full spawn-envelope length. A negative bulk length or a total above QHL's 1020-word limit enters the resident `__mdc_argument_error` fail-stop handler, which stores `INT(1)` at node-local `0x0070d` and loops without routing a partial message or invoking the callee. `remote_bulk_limit.c` checks this boundary in both simulators; message fragmentation remains a separate transport feature rather than truncating the 10-bit length.

### Futures, suspension, and aggregate results

A non-void scalar remote call allocates a tagged `FUT` mailbox in node-local memory. The remote priority-0 spawn handler invokes the callee through the architectural CALL vector, and a priority-1 SET handler resolves the mailbox. Void calls continue without waiting.

Assigning a remote call directly to an `int` object (including an array element) initializes that object as `FUT` and continues, forcing it only at its first read. Remote calls inside larger expressions materialize at the call boundary.

**Forcing and suspension.** Background `main` uses a priority-preemptible poll, while message-driven processes take the architectural FUT fault. Because MDP Version 11 `READ` allows `FUT` (only `CFUT` faults on `READ`), generated forcing moves the tagged `FUT` and runs exact `EQ`, which faults on either future tag.

The FUT fault handler (vector `0x4d`) captures `MAR` before its first memory access, saves `FIP`, data/address registers, stack offset, active message, and waiter link in the heap process header, records the event at `0x00708`, links the header into the future, and executes `SUSPEND`. (Maskit's recursive factorial produces a directed five-fault cascade rather than relying on a scheduling race.) The priority-1 SET handler resolves the mailbox and emits priority-0 wake messages; the wake handler restores the process and re-enters the faulting access.

**Aggregate results.** A remote call returning an aggregate reserves one `FUT` word per result word in the caller's destination or temporary buffer. The callee receives a bounded pointer to a reclaimable result block through hidden slot `1` (matching local aggregate calls) and replies with this multiword envelope:

```text
0  MSG(aggregate-SET-handler, 3 + result-length)
1  return address
2  result length
3  first result word...
```

The priority-1 aggregate SET handler resolves every destination word and walks each waiter list before any priority-0 process resumes, so a wake from one member access sees the entire aggregate resolved. The payload limit is 1017 words so header, destination, count, and payload fit the 1020-word queue maximum.

**Storage reclamation.** Completed processes return fixed 512-word stack blocks to a node-local intrusive free list. Each copied bulk argument owns a fixed 1024-word block returned through a separate free list after the process finishes; suspended processes keep both until wakeup and completion. `reclamation.c` executes 20 sequential bulk calls and verifies in both simulators that the heap high-water mark stays at the first call's `0x10600` endpoint.

### Distributed code transport

With `--distributed-code`, a remote node sends a priority-0 request to code-home node `0` and receives priority-1 install messages in reply. Each chunk carries up to 1016 code words—with the 4-word install envelope, the largest 4-word-aligned message representable in QHL's 10 occupancy bits.

Application words install at their exact linked addresses in the node-local cache (`0x30000+`). The installer waits for complete wormhole arrival before reading a chunk, acknowledges each chunk before code-home sends the next tail-delimited message, and publishes readiness only after the final chunk and before the waiting spawn continues.

### SEND fault retry

The output FIFO keeps the published SEND fault rather than silently stalling the processor when full. Physical vectors `0x00043` and `0x00063` enter the same unchecked, absolute-`A0` handler for priority mappings `0` and `1`.

On first entry, the handler saves `FIP`, `FIR`, `FOP0`/`FOP1`, `R0`–`R3`, and `A1`–`A3` into a context-private frame; repeated full-buffer faults preserve that original image. The handler decodes the faulting instruction, retries all four send opcodes at either output priority, restores the saved registers on success, and continues at the next instruction via `LDIPR FIP`. Because `SENDE` and `SEND2E` clear the interrupt mask before cleanup, the background, priority-0, and priority-1 retry frames are disjoint.

## MDP ABI and image layout

| Resource | Compiler convention |
| --- | --- |
| `R0` | Expression value and function result |
| `R1` | Preserved temporary while evaluating operations and calls |
| `R2` | Synthesized memory address or saved return `IP` |
| `R3` | Current software-frame offset |
| `A0` | Reserved runtime scratch; generated `IP`s use absolute-`A0` addressing |
| `A1` | Background stack at `0x04000`, or bounds-tagged heap process stack |
| `A2` | Result mailbox, based at `0x00300` |
| `A3` | Global arena, based at `0x00800` |
| `0x00700` | Node-local process, bulk-data, and result heap bump pointer |
| `0x00701` | Image-assigned packed X/Y/Z architectural NNR |
| `0x00702` | Node-local free-list head for 512-word process blocks |
| `0x00703` | Node-local free-list head for 1024-word bulk blocks |
| `0x00704` | Node-local application-code cache-ready flag |
| `0x00705` | Code-home request counter |
| `0x00706` | Node-local installed-code-chunk counter |
| `0x00707` | Code-home acknowledged-code-chunk counter |
| `0x00708` | Node-local architectural FUT-fault counter |
| `0x00709` | Node-local architectural SEND-fault entry/retry counter |
| `0x0070a..0x0070c` | Priority-1 multiword SET destination/count/index scratch |
| `0x0070d` | Node-local MDC argument-envelope runtime-error status |
| `0x00720..0x0072f` | Background SEND retry frame |
| `0x00740..0x0074f` | Priority-0 SEND retry frame |
| `0x00760..0x0076f` | Priority-1 SEND retry frame |
| `0x080 + function-id` | Architectural CALL-vector `IP` word |
| `0x01000..0x01fff` | Compiler-protected instruction-image region |
| `0x20000..0x203ff` | Priority-0 process-message queue |
| `0x21000..0x213ff` | Priority-1 SET/reply queue |
| `0x30000...` | Writable, node-local linked application-code section/cache |

**Software frames and bootstrap.** Frame slot `0` stores the architectural return `IP`. An aggregate-returning function receives an exact `ADDR` to caller-owned result storage in slot `1`. Parameters follow at their full `wordSize`, followed by lexical locals and compiler-proved scratch space. Calls evaluate all arguments into non-overlapping caller scratch objects before copying them into the callee frame, sharing one layout across direct and indirect calls so nested aggregate calls never alias prior argument or return buffers. Bootstrap initializes the address registers, calls `main(void)`, stores its tagged result at physical word `0x00300`, and enters a local halt loop.

**Process stacks and vectors.** Each incoming spawn allocates an independent 512-word, bounds-tagged process stack from the node heap or process free list. Process-header slots `32`–`41` store suspended machine state and waiter linkage; slots `42` onward hold the bulk/input/result-block vector used for terminal reclamation. Low-memory vector `0x4d` points to the priority-0 FUT fault handler; physical vectors `0x43` and `0x63` point to the SEND retry handler for priority mappings `0` and `1`.

**Instruction encoding.** Each generated instruction occupies the high 17-bit half of one tagged instruction word paired with a low-half `NOP`. This is valid MDP Version 11 encoding and keeps source-level relocation and diagnostics one-to-one; packing two scheduled instructions per word is a future optimization rather than a different ISA.

## Large-mesh and specialized tests

Run these dedicated Bazel targets to verify SEND retries and full 512-node meshes:

- `bazel test //compiler:send_fault_rtl_test`: Runs `send_fault.c` in cycle-accurate RTL, forcing two SEND retries before releasing the blocked egress link.
- `bazel test //compiler:mesh512_golden_test`: Compiles a 512-node `--distributed-code` image (matching the FPGA-facing `8 x 8 x 8` `rtl/j_machine_mesh_512.sv` mesh) and runs a bulk remote call from node `0` to node `511`. Leaves node `511`'s external code section unwritten and ready flag clear, then verifies that fetched code lands at `0x30000`, request/install/ack counters each advance once, and the remote call returns the expected result.
- `bazel test //compiler:mesh512_rtl_test`: Runs the same 512-node image and end-state oracle on the complete hierarchical 512-node RTL target (currently completing at cycle 66,496).
- `bazel test //compiler:historical_hop512_golden_test`: Compiles `historical_hop.c` as replicated broadcast code and runs four full tours of all 512 nodes (2,048 remote calls), verifying four visits per node, the fifth terminal increment on node `0`, and observations at nodes `0`, `256`, and `511`. The compact image has 2,051 common rows and 1,024 identity/state overrides, expanding to 1,051,136 writes. Kept separate from `//compiler:generated_tests` because of runtime.

## Lean modules

| Module | Responsibility |
| --- | --- |
| `JMachineC.lean` | Library root re-exporting the compiler front end and back end |
| `JMachineC/AST.lean` | Source positions, diagnostics, and typed syntax tree |
| `JMachineC/Lexer.lean` | Comments, literals, integer macros, and tokens |
| `JMachineC/Parser.lean` | Declarations, statements, and precedence parser |
| `JMachineC/MDP.lean` | Exact MDP Version 11 tags, opcodes, operands, and words |
| `JMachineC/ABI.lean` | Compiler options, target ABI constants, memory map, and codegen state |
| `JMachineC/Layout.lean` | Aggregate, bit-field, alignment, and software-frame layout |
| `JMachineC/Sema.lean` | Symbol/type lookup, normalization, and semantic validation |
| `JMachineC/Emitter.lean` | Instruction/word emission, label management, and `--source-map` annotations |
| `JMachineC/Lower.lean` | Expression, statement, initializer, atomic, and MDC call lowering |
| `JMachineC/Runtime.lean` | Resident MDC runtime, FUT/SEND fault handlers, division, and code cache |
| `JMachineC/Link.lean` | Short-branch relaxation, relocation, multi-TU linking, and image/listing formatting |
| `JMachineC/Codegen.lean` | Public facade re-exporting `ABI` through `Link` |
| `Main.lean` | `jmc` command-line driver |
| `Test.lean` | Compiler-level encoding, recursion, control-flow, and diagnostic checks (`//compiler:jmc_test`) |

# Golden MDP simulator

`mdp-golden` (`mdp_golden.cpp`) is an instruction-accurate C++ model of the MDP Version 11 architectural state. It shares only the array of encoded 36-bit memory words with the Verilator RTL—never calling Verilated code, reusing the SystemVerilog decoder, or advancing hardware cycles.

## Build and run

Build the simulator, run a sample image, or execute the test suites with Bazel:

```sh
bazel build //:mdp-golden

bazel run //:mdp-golden -- --nodes 1 --image golden/examples/add.image \
  --events 24 --trace

bazel test //:golden_test
bazel test //:tests
```

On large machines, repeat `--status NODE` to restrict the final status report to specific nodes. Peeks, expectations, and catastrophe checks still cover the full system.

## Architectural scope

`mdp-golden` models the complete MDP Version 11 programmer-visible state:

- All published tags, instruction fields, opcodes, and fault numbers.
- Three contexts, normal and register-mode operands, checked operation, fault save registers, fault and call vectors, and priority-switched low memory.
- Base/limit and absolute addressing, QBM/QHL circular queues, `A3` queue-relative access, priority dispatch, and `SUSPEND`.
- The two-way associative translation table.
- Multicomputer message construction, routing by node number, queue-row commit, and priority delivery.
- Full architectural state snapshots and an event trace.

**Sparse memory.** Architectural memory is sparse-paged. Unwritten words still read as `NIL`, so a 512-node machine avoids reserving 4 GiB for empty address spaces.

**Event-driven timing.** The golden clock advances by architectural events rather than hardware cycles: each constant fetch, instruction retirement, message dispatch, fault, or suspend consumes one event. Network delivery completes atomically when an ending send instruction finishes, keeping `mdp-golden` a stable functional oracle across changes to the RTL pipeline, memory latency, or FPGA link timing.

## Verification suite

- `bazel test //:golden_test` verifies encoding, arithmetic, shifts, logic, tags, comparisons, and fault-vector behavior.
- `bazel test //:tests` runs `//:golden_test` and then executes differential checks between `mdp-golden` and Verilator:
  - **Two-node program check**: compares architectural memory, node numbers, fault results, current `IP`/`R0`, execution-mode flags, context selection, priority, and queue status.
  - **Directed fault phases**: compares handler-recorded fault-time `FIP` and `MAR` state for external-interrupt and DRAM-error injection.
  - **Exhaustive ALU/tag matrix**: checks all 26 pure ALU and tag opcodes against every pair of the 16 architectural input tags (6,656 exact result-or-fault comparisons).
  - **Stateful fixtures**: compares both translation-table ways, `PROBE` miss behavior, `INVAL` context scope, `LDIP`/`LDIPR`, `CALL`/`FIP` return, and both outcomes of all six conditional branch opcodes.

## Image format

Images are plain text. Each non-comment row has three fields:

```text
NODE  HEX_WORD_ADDRESS  HEX_36_BIT_WORD
```

Addresses are 20-bit word addresses, and values are 36-bit tagged words. The image loader bypasses ROM write protection like a ROM loader, while processor `WRITE` instructions still enforce the architectural ROM region.

## C++ API

Include `mdp_golden.hpp` to drive the simulator directly from C++ for fuzzing or trace-by-trace differential testing. The public API exposes interrupt and DRAM-error injection, memory access, bounded stepping, complete node and context snapshots, and trace events.

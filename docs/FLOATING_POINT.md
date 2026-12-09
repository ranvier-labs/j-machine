# Floating-point architecture

MDP Version 11 defines no floating-point instructions or tags. Rather than consuming a spare opcode or reinterpreting one of the 16 historical tags, the J-Machine stores IEEE binary32 and binary64 values as raw bit strings in one or two `INT`-tagged payload words and evaluates them through a dedicated floating-point service.

## Service contract

The service exposes one ready/valid request channel and one backpressured response channel. Its contract stays independent of the target implementation:

- **`format`**: IEEE binary32 or binary64.
- **`operation`**: add, subtract, multiply, fused multiply-add, divide, square root, quiet compare, signed or unsigned 32-bit integer conversion, or binary32/binary64 precision conversion.
- **Rounding**: All five IEEE rounding directions supported by HardFloat, plus round-to-odd.
- **Tininess detection**: Selectable before or after rounding.
- **Exception flags**: Five sticky IEEE flags in `{invalid, divide-by-zero, overflow, underflow, inexact}` order.

Set the optional `ENABLE_F64` parameter to choose between compact binary32-only per-core instances and full binary32 + binary64 support. Changing `ENABLE_F64` leaves the binary32 ABI unchanged.

## HardFloat pipeline

`rtl/fpu/j_fpu_hardfloat.sv` implements this contract for FPGA targets using a three-stage pipeline around Berkeley HardFloat Release 1:

1. **Stage 0 -> Stage 1 (recode and register)**: Converts standard IEEE inputs into HardFloat's recoded format with `fNToRecFN` and registers operands, operation metadata, and iterative tininess control.
2. **Stage 1 -> Stage 2 (execute)**: Folds add, subtract, multiply, and fused multiply-add onto a single `mulAddRecFN` per precision alongside quiet comparison (`compareRecFN`), integer conversion (`iNToRecFN` and `recFNToIN`), and format conversion (`recFNToRecFN`). The Release 1 `divSqrtRecFN_small` unit executes iterative divide and square root and holds the service busy until completion.
3. **Stage 2 -> Stage 3 (unrecode and respond)**: Shares two `recFNToFN` unrecoders (one binary32, one binary64) across all recoded datapaths, registers the response, and holds it until the consumer asserts `response_ready`.

## Memory-mapped ABI

`rtl/fpu/j_fpu_mmio.sv` maps the service onto 10 words at a target-selected base address (default `0xfff00`). Because this adapter sits on the local memory bus outside the MDP core, each node can attach a dedicated per-core FPU without altering MDP opcodes, tags, or memory semantics.

### Register map

| Offset | Access | Meaning |
| --- | --- | --- |
| `0` | R/W | Control / start |
| `1`, `2` | R/W | Operand A low / high |
| `3`, `4` | R/W | Operand B low / high |
| `5`, `6` | R/W | Operand C low / high |
| `7`, `8` | R | Result low / high |
| `9` | R/W | Status / write-one-to-clear `done` (`[1]`) and `write_error` (`[11]`) |

### Control register (offset `0`)

| Bits | Field |
| --- | --- |
| `[4:0]` | Operation |
| `[5]` | Format |
| `[8:6]` | Rounding mode |
| `[9]` | Tininess after rounding |
| `[31]` | Start |

### Status register (offset `9`)

| Bits | Field |
| --- | --- |
| `[0]` | Busy |
| `[1]` | Done (write-one-to-clear) |
| `[6:2]` | Exception flags |
| `[10:7]` | Comparison `{unordered, greater, equal, less}` |
| `[11]` | Sticky write error (`STATUS[11]`, write-one-to-clear) |

### Transport, timing, and error rules

- **Tags and word order**: Tag every MMIO word with the architectural `INT` tag. Store binary64 values in little-word order, placing the low 32 bits at the lower word address. The ABI transports raw bits instead of adding an MDP floating-point tag; compiler type checking preserves the C distinction between integer, `float`, and `double`, sharing only the machine-level transport format.
- **Launch isolation**: Dedicated launch registers snapshot control and operands when start fires, isolating an in-flight request from subsequent staging writes while `!service_request_ready`. `memory_request_ready` is purely registered with no combinational valid/data-to-ready path.
- **Write responses**: `RESPOND_ON_WRITE` defaults to `1` for standalone bus tests. Set it to `0` when binding to an MDP node's write-without-response memory port.
- **Write errors**: The following conditions latch the sticky `STATUS[11]` write-error flag (clear it by writing `1` to `STATUS[11]`) and assert `memory_response_error` when `RESPOND_ON_WRITE = 1`:
  - Invalid addresses
  - Non-`INT` tags
  - Writes to read-only result words
  - Invalid operation or rounding encodings
  - Binary64 or float-precision conversion requests when `ENABLE_F64 = 0`
  - Start requests issued while busy

## Per-core node integration

Each MDP node owns a dedicated per-core FPU instead of sharing a mesh-wide or tiled arbiter. This topology preserves node independence and predictable local latency across the 3-D mesh.

`rtl/fpu/j_node_fpu.sv` wraps `j_node` with a per-core `j_fpu_mmio` (`RESPOND_ON_WRITE = 0`) and `j_fpu_hardfloat` instance on the node's local processor memory port. Accesses to `BASE_ADDRESS..BASE_ADDRESS + 9` route to the local FPU MMIO adapter, all other addresses pass directly to node memory, and the QRB port remains unchanged. For area-constrained 512-node FPGA targets, set `ENABLE_F64` to choose compact binary32-only or full binary32 + binary64 per-core units without changing software-visible binary32 semantics.

## Verification

Run the Bazel test targets to verify the standalone service, MMIO adapter, and per-core node wrapper:

- `//rtl/fpu:j_fpu_hardfloat_test`
- `//rtl/fpu:j_fpu_mmio_hardfloat_test`
- `//rtl/fpu:j_node_fpu_test`

Before making any FPGA area claim, select a concrete target device and `ENABLE_F64` configuration and run synthesis and resource measurements on that target.

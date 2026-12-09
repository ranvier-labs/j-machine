# AWS F2 target

This directory implements the AWS F2 Hardware Development Kit (HDK) target for the J-Machine, instantiating the complete `8 x 8 x 8` mesh under the `cl_j_machine` wrapper top. It follows the AWS F2 Small Shell customer-logic layout and keeps AWS and Vivado integration outside the target-independent `rtl/` tree without altering any J-Machine opcode, tag, address, node number, queue, or routing behavior.

## Build and test

Build the HDK targets, package the customer-logic bundle, or run the verification suite with Bazel:

```sh
bazel build //aws_f2:hdk
bazel build //aws_f2:platform_rtl
bazel build //aws_f2:cl_bundle
bazel test //aws_f2:tests
```

Bazel pins the official `aws/aws-fpga` `f2` branch at commit `b603a81f65666e0cf7a67ee5cf18b148eb6b08c3` (verified by SHA-256) and exposes it externally without copying the kit into this repository.

- `//aws_f2:hdk` resolves the pinned upstream development kit. It does not run `hdk_setup.sh` or download shell checkpoints during a Bazel build.
- `//aws_f2:cl_bundle` writes `bazel-bin/aws_f2/cl_bundle.tar`. Its `cl_j_machine/` root contains HDK-compatible `design/`, `build/scripts/`, and `build/constraints/` directories plus a private copy of the target-independent J-Machine RTL needed for the DCP build.

`//aws_f2:tests` runs six verification targets:

| Target | Coverage |
| --- | --- |
| `//aws_f2:cl_j_machine_ocl_test` | OCL AXI-Lite register contract, AW/W channel ordering, byte strobes, `SLVERR` guards, soft-reset drain, per-bit W1C errors, and anti-tear latched reads |
| `//aws_f2:pcim_memory_test` | Multi-outstanding PCIM transactions, two-level tree arbitration, out-of-order AXI responses, backpressure stalls, error and malformed-beat handling, and ROM write protection |
| `//aws_f2:j_machine_f2_core_test` | End-to-end OCL, `j_machine_f2_core`, mesh, and PCIM integration, including multi-node messaging and quiesced soft reset |
| `//aws_f2:mdp_qrb_backpressure_test` | Four-word queue-row commit backpressure contract |
| `//aws_f2:cl_j_machine_lint_test` | Verilator `-Wall --assert` lint of `cl_j_machine` against the pinned Small Shell interface definitions |
| `//aws_f2:cl_bundle_layout_test` | HDK CL bundle directory structure and file-list verification |

## Small Shell interfaces

`cl_j_machine` connects the `8 x 8 x 8` mesh to the AWS F2 Small Shell through these interfaces:

- `clk_main_a0` and `rst_main_n` for clocking and reset.
- The OCL AXI-Lite interface on AppPF BAR0 for control and architectural debug.
- The CL-to-host PCIM AXI4 interface for node memory.
- AWS standard unused-interface templates for DDR, SDA, interrupts, and inbound PCIS.

## Memory layout

Each 36-bit MDP word sits in the low bits of one 64-bit lane, packing eight consecutive words into one 512-bit PCIM beat:

```text
host_memory_base + (node_index << 23) + ((physical_word_address >> 3) << 6)
```

The word lane is `physical_word_address[2:0]`, and `host_memory_base` must be 64-byte aligned. Each node occupies 8 MiB, so all 512 complete 20-bit word spaces occupy exactly 4 GiB. A four-word queue-row commit updates either the lower or upper half of one PCIM beat using byte strobes, preserving the atomic acceptance contract of the simulation memories.

**PCIM memory adapter (`j_machine_f2_pcim_memory`).** The adapter supports up to `MAX_OUTSTANDING` (default `8`) concurrent PCIM writes and up to `MAX_OUTSTANDING` concurrent PCIM reads over independent AW, W, and AR issue queues, matching out-of-order B and R completions by AXI transaction ID. Key guarantees:

- **Per-node ordering**: At most one outstanding PCIM operation per node is permitted at a time, ensuring QRB commits complete before subsequent processor reads.
- **ROM protection**: Architectural ROM (`$01000`–`$01fff`) is write-protected against both processor and QRB writes.
- **Malformed-beat handling**: Unexpected `!pcim_rlast` beats are flagged and drained before releasing the read slot.

**Arbitration.** Queue-row commits take priority over processor accesses. For large meshes (`NODES > GROUP_SIZE`, default `GROUP_SIZE = 16`), a two-level pipelined hierarchical tree arbiter runs parallel `GROUP_SIZE`-way local round-robin arbiters in stage 1 and a registered `NUM_GROUPS`-way round-robin arbiter in stage 2, re-checking live eligibility so accepted or quiesced candidates are never double-issued. Small meshes (`NODES <= GROUP_SIZE`) collapse to a single round-robin stage. A future striping target can swap this adapter for 32 HBM channels without modifying the mesh or compiler image format.

## OCL register map

All OCL registers are 32-bit and naturally aligned. `j_machine_f2_core` registers the `NODES:1` debug mux stage before OCL reads to break the chip-wide combinational path.

| Offset | Access | Meaning |
| --- | --- | --- |
| `0x00` | R | ID, `0x4a4d4632` (`JMF2`) |
| `0x04` | R | Target ABI version, `0x00010000` |
| `0x08` | R/W | Control (`REG_CONTROL`): `run_enable` `[0]`, `soft_reset` request/drain status `[1]` |
| `0x0c` | R | Status (`REG_STATUS`): `run_enable` `[0]`, `memory_busy` `[1]`, `memory_write_error` `[2]`, `memory_read_error` `[3]`, `any_catastrophe` `[4]`, base misaligned `[5]`, `soft_reset` draining `[6]` |
| `0x10`, `0x14` | R/W | PCIM host-memory base low/high (writable only when `!run_enable && !memory_busy`) |
| `0x18`, `0x1c` | R | Aperture size low/high, exactly 4 GiB |
| `0x20` | R/W | Debug node index, `0..511` |
| `0x24` | R | Selected node state, fault, and queue flags |
| `0x28`, `0x2c` | R | Selected node retired-instruction count low/high (latched anti-tear pair) |
| `0x30`, `0x34` | R | Selected node `IP` payload/tag (latched anti-tear pair) |
| `0x38`, `0x3c` | R | Selected node `R0` payload/tag (latched anti-tear pair) |
| `0x40` | R/W1C | Sticky PCIM errors (`REG_MEMORY_ERRORS`): per-bit W1C write error `[0]`, read error `[1]` |

### Protocol and safety rules

- **Soft-reset drain**: Write `REG_CONTROL[1] = 1` to clear `run_enable` and assert `soft_reset` (resetting the mesh and quiescing new PCIM issuance). Both `REG_CONTROL[1]` and `REG_STATUS[6]` stay asserted until all in-flight PCIM transactions complete (`!memory_busy`).
- **Base and control `SLVERR` guards**: Writing `REG_CONTROL[0] = 1` returns AXI-Lite `SLVERR` if `host_memory_base` is zero or not 64-byte aligned (`host_memory_base[5:0] != 0`), if `soft_reset` is draining, or if a single write requests both `run_enable` (`[0]`) and `soft_reset` (`[1]`). Writing `REG_MEMORY_BASE_LOW` or `REG_MEMORY_BASE_HIGH` returns `SLVERR` while `run_enable` or `memory_busy` is asserted.
- **Per-bit W1C errors**: Write `1` to `REG_MEMORY_ERRORS[0]` or `REG_MEMORY_ERRORS[1]` to clear write and read errors independently through 2-bit `clear_memory_errors`, honoring AXI byte strobes.
- **Anti-tear latched reads**: Read `REG_RETIRED_LOW` (`0x28`), `REG_IP_DATA` (`0x30`), or `REG_R0_DATA` (`0x38`) first to latch the matching upper word (`debug_retired_instructions[63:32]`, `debug_ip[35:32]`, `debug_r0[35:32]`) for the subsequent read of `0x2c`, `0x34`, or `0x3c`.
- **Invalid accesses**: Writes honor AXI byte strobes. Invalid or read-only writes and invalid reads return AXI-Lite `SLVERR`, and invalid reads return `0xdeadbeef`.

## Build a DCP

Run the routed DCP build on an AWS-supported x86 host with a supported Vivado installation and HDK shell artifacts. Bazel prepares and verifies the customer-logic inputs locally rather than requiring the licensed Vivado toolchain.

```sh
bazel build //aws_f2:cl_bundle
mkdir -p /path/to/f2-work
tar -xf bazel-bin/aws_f2/cl_bundle.tar -C /path/to/f2-work

cd /path/to/aws-fpga
source hdk_setup.sh

export CL_DIR=/path/to/f2-work/cl_j_machine
cd "$CL_DIR/build/scripts"
./aws_build_dcp_from_cl.py --no-encrypt
```

The wrapper script invokes the HDK's `aws_build_dcp_from_cl.py` with `-c cl_j_machine --mode small_shell`. Omit `--no-encrypt` for an encrypted production build.

## Remaining platform work

- **Host runtime loader**: Not yet implemented. You still need a host allocator/loader to reserve the 4 GiB PCIM aperture, apply broadcast and per-node sparse image rows, and drive the OCL control registers.
- **HardFloat FPU integration**: `rtl/fpu/j_fpu_hardfloat.sv`, `rtl/fpu/j_fpu_mmio.sv`, and per-core `rtl/fpu/j_node_fpu.sv` are verified as a separate target-neutral RTL service but are not yet wired into the AWS F2 memory path. The planned integration is per-core with optional `ENABLE_F64` sizing for binary32-only versus binary32 + binary64 per core.
- **Vivado synthesis and timing**: No Vivado synthesis, place-and-route, timing closure, or AWS F2 resource metrics have been run on this non-x86 development host. The locally verified artifacts are the HDK bundle and the Verilated memory/control boundary.

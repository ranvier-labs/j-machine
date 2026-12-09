// Emscripten bridge for the parameterized sparse J-Machine simulation top
// (sim/j_machine_verilator_sparse_top.sv). The node count is fixed per build
// through -DJ_MACHINE_SIM_NODES and must match the -GX_SIZE/-GY_SIZE/-GZ_SIZE
// product the model was verilated with. Node state is read through the top's
// debug_node mux; memory lives in this file behind the DPI-C store used by
// mdp_sparse_memory_dpi, so image loading and peeking touch the same words
// the RTL reads and writes.
//
// Exported C API: sim_init, sim_destroy, sim_reset, sim_write_word,
// sim_write_common_word, sim_finish_load, sim_set_running, sim_step, sim_run,
// sim_snapshot_ptr, sim_snapshot_words, sim_peek, sim_peek_range,
// sim_scratch_ptr, sim_scratch_bytes, sim_set_breakpoints,
// sim_set_watchpoints, sim_set_break_on_fault.

#include "Vj_machine_verilator_sparse_top.h"
#include "verilated.h"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#else
#define EMSCRIPTEN_KEEPALIVE
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>
#include "network_trace.h"
#include "sim/sparse_memory.hpp"

namespace {

constexpr std::uint32_t kSnapshotMagic = 0x4a4d5331;
constexpr std::size_t kHeaderWords = 4;
constexpr std::size_t kNodeWords = 32;
#ifndef J_MACHINE_SIM_NODES
#define J_MACHINE_SIM_NODES 2
#endif
constexpr std::size_t kNodes = J_MACHINE_SIM_NODES;
static_assert(kNodes > 0, "the sparse simulator bridge requires at least one node");
constexpr std::size_t kSnapshotWords = kHeaderWords + kNodes * kNodeWords;
constexpr std::uint64_t kWordMask = jmachine::sim::SparseMemory::kWordMask;
constexpr std::uint32_t kAddressMask = jmachine::sim::SparseMemory::kAddressMask;
constexpr std::uint32_t kMailboxAddress = 0x00300u;
constexpr std::uint32_t kAnyNode = 0xffffffffu;
// 128 KiB scratch buffer (enough for 16,384 low+high uint32 framebuffer words).
constexpr std::size_t kScratchWords = 32768;

struct BreakpointEntry {
  std::uint32_t node;
  std::uint32_t address;
  std::uint32_t phase;
};

struct WatchpointEntry {
  std::uint32_t node;
  std::uint32_t address;
  std::uint64_t expected;
};

struct FaultSnapshot {
  std::uint32_t fault_mode;
  std::uint32_t last_fault;
};

std::unique_ptr<VerilatedContext> g_context;
std::unique_ptr<Vj_machine_verilator_sparse_top> g_top;
std::array<std::uint32_t, kSnapshotWords> g_snapshot{};
std::array<std::uint32_t, 2> g_peek{};
std::array<std::uint32_t, kScratchWords> g_scratch{};
std::uint64_t g_cycle = 0;
bool g_loaded = false;
bool g_snapshot_dirty = true;
std::uint64_t g_mailbox_0_300 = 0;

// Copy-on-write paged broadcast memory shared with the native Verilator runners.
std::unique_ptr<jmachine::sim::SparseMemory> g_memory;

std::vector<BreakpointEntry> g_breakpoints;
std::vector<std::uint32_t> g_bp_nodes;
bool g_bp_all_nodes = false;
std::vector<WatchpointEntry> g_watchpoints;
bool g_watchpoint_hit = false;
bool g_break_on_fault = false;

void ensureMemory() {
  if (!g_memory) {
    g_memory = std::make_unique<jmachine::sim::SparseMemory>(kNodes);
  }
}

std::uint64_t memoryRead(unsigned node, std::uint32_t address) {
  if (!g_memory || node >= kNodes) return 0;
  return g_memory->read(node, address);
}

void memoryWrite(unsigned node, std::uint32_t address, std::uint64_t value) {
  if (node >= kNodes) return;
  ensureMemory();
  address &= kAddressMask;
  value &= kWordMask;
  g_snapshot_dirty = true;
  const auto before = g_memory->read(node, address);
  if (before != value && ((before >> 32) == 6 || (before >> 32) == 7
      || (value >> 32) == 6 || (value >> 32) == 7)) {
    // Memory uses flat IDs; bit 31 distinguishes them from coordinate IDs.
    jmc_trace::emit(10, node | 0x80000000u, 0, 0, address, value,
        static_cast<unsigned>(before >> 32), 0, static_cast<unsigned>(before));
  }
  g_memory->write(node, address, value);
  if (node == 0 && address == kMailboxAddress) {
    g_mailbox_0_300 = value;
  }
  if (!g_watchpoints.empty()) {
    for (const auto& wp : g_watchpoints) {
      if (wp.node == node && wp.address == address && value != wp.expected) {
        g_watchpoint_hit = true;
        break;
      }
    }
  }
}

void ensureModel() {
  ensureMemory();
  if (g_top) return;
  g_context = std::make_unique<VerilatedContext>();
  g_context->threads(1);
  g_context->randReset(0);
  g_top = std::make_unique<Vj_machine_verilator_sparse_top>(g_context.get());
  g_snapshot_dirty = true;
  g_top->clk = 0;
  g_top->reset = 1;
  g_top->run_enable = 0;
  g_top->debug_node = 0;
  g_top->eval();
}

void clockCycle() {
  ensureModel();
  g_snapshot_dirty = true;
  g_top->clk = 0;
  g_top->eval();
  jmc_trace::cycle = g_cycle + 1;
  g_top->clk = 1;
  g_top->eval();
  g_top->clk = 0;
  g_top->eval();
}

void write64(std::size_t offset, std::uint64_t value) {
  g_snapshot[offset] = static_cast<std::uint32_t>(value);
  g_snapshot[offset + 1] = static_cast<std::uint32_t>(value >> 32);
}

void captureNode(std::size_t node, std::size_t offset) {
  g_top->debug_node = static_cast<std::uint32_t>(node);
  g_top->eval();
  g_snapshot[offset + 0] = g_top->debug_node_number;
  g_snapshot[offset + 1] = g_top->debug_catastrophe;
  g_snapshot[offset + 2] = g_top->debug_last_fault;
  write64(offset + 3, g_top->debug_retired);
  write64(offset + 5, g_top->debug_ip);
  write64(offset + 7, g_top->debug_r0);
  g_snapshot[offset + 9] = g_top->debug_background | (g_top->debug_fetch << 1);
  g_snapshot[offset + 10] = g_top->debug_priority;
  g_snapshot[offset + 11] = g_top->debug_interrupt_mask;
  g_snapshot[offset + 12] = g_top->debug_fault_mode;
  g_snapshot[offset + 13] = g_top->debug_unchecked_mode;
  g_snapshot[offset + 14] = g_top->debug_queue_pending;
  g_snapshot[offset + 15] = g_top->debug_queue_full;
  for (std::size_t reg = 0; reg < 8; ++reg) {
    const std::size_t bit = reg * 36;
    const std::size_t word = bit / 32;
    const unsigned shift = bit % 32;
    const std::uint64_t pair = static_cast<std::uint64_t>(g_top->debug_registers[word])
        | (static_cast<std::uint64_t>(g_top->debug_registers[word + 1]) << 32);
    write64(offset + 16 + reg * 2, (pair >> shift) & kWordMask);
  }
}

void captureSnapshot() {
  ensureModel();
  if (!g_snapshot_dirty) return;
  g_snapshot[0] = kSnapshotMagic;
  g_snapshot[1] = 2;
  write64(2, g_cycle);
  for (std::size_t node = 0; node < kNodes; ++node) {
    captureNode(node, kHeaderWords + node * kNodeWords);
  }
  g_top->debug_node = 0;
  g_top->eval();
  g_snapshot_dirty = false;
}

bool checkBreakpoints() {
  if (g_breakpoints.empty()) return false;
  auto checkNode = [](std::uint32_t node) -> bool {
    g_top->debug_node = node;
    g_top->eval();
    if (!g_top->debug_fetch) return false;
    const std::uint32_t addr = static_cast<std::uint32_t>((g_top->debug_ip >> 10) & kAddressMask);
    const std::uint32_t phase = static_cast<std::uint32_t>((g_top->debug_ip >> 9) & 1u);
    for (const auto& bp : g_breakpoints) {
      if ((bp.node == kAnyNode || bp.node == node) && bp.address == addr && bp.phase == phase) {
        return true;
      }
    }
    return false;
  };
  if (g_bp_all_nodes) {
    for (std::uint32_t node = 0; node < kNodes; ++node) {
      if (checkNode(node)) return true;
    }
    return false;
  }
  for (const auto node : g_bp_nodes) {
    if (checkNode(node)) return true;
  }
  return false;
}

void resetInternal() {
  g_top.reset();
  g_context.reset();
  if (g_memory) {
    g_memory->clear();
  } else {
    g_memory = std::make_unique<jmachine::sim::SparseMemory>(kNodes);
  }
  g_breakpoints.clear();
  g_bp_nodes.clear();
  g_bp_all_nodes = false;
  g_watchpoints.clear();
  g_watchpoint_hit = false;
  g_break_on_fault = false;
  g_mailbox_0_300 = 0;
  g_cycle = 0;
  g_loaded = false;
  jmc_trace::reset();
  ensureModel();
  clockCycle();
  captureSnapshot();
}

}  // namespace

// DPI-C store backing every mdp_sparse_memory_dpi instance in the model.
extern "C" unsigned long long mdp_sparse_memory_read(
    unsigned int node, unsigned int address) {
  return memoryRead(node, address);
}

extern "C" void mdp_sparse_memory_write(
    unsigned int node, unsigned int address, unsigned long long value) {
  memoryWrite(node, address, value);
}

extern "C" {

EMSCRIPTEN_KEEPALIVE void sim_init() {
  resetInternal();
}

EMSCRIPTEN_KEEPALIVE void sim_destroy() {
  g_top.reset();
  g_context.reset();
  g_memory.reset();
  std::vector<BreakpointEntry>().swap(g_breakpoints);
  std::vector<std::uint32_t>().swap(g_bp_nodes);
  std::vector<WatchpointEntry>().swap(g_watchpoints);
  g_bp_all_nodes = false;
  g_watchpoint_hit = false;
  g_break_on_fault = false;
  g_mailbox_0_300 = 0;
  g_snapshot.fill(0);
  g_peek.fill(0);
  g_scratch.fill(0);
  g_cycle = 0;
  g_loaded = false;
  jmc_trace::destroy();
}

EMSCRIPTEN_KEEPALIVE void sim_reset() {
  resetInternal();
}

EMSCRIPTEN_KEEPALIVE std::uint32_t sim_write_common_word(
    std::uint32_t address, std::uint32_t low, std::uint32_t high) {
  ensureModel();
  if (g_loaded || address > kAddressMask || high > 0xfu) {
    return 1;
  }
  const std::uint64_t value = (static_cast<std::uint64_t>(high) << 32) | low;
  g_snapshot_dirty = true;
  g_memory->writeCommon(address, value);
  if (address == kMailboxAddress) {
    g_mailbox_0_300 = value;
  }
  return 0;
}

EMSCRIPTEN_KEEPALIVE std::uint32_t sim_write_word(
    std::uint32_t node, std::uint32_t address,
    std::uint32_t low, std::uint32_t high) {
  ensureModel();
  if (g_loaded || node >= kNodes || address > kAddressMask || high > 0xfu) {
    return 1;
  }
  // Host image load: writes the DPI store directly, which is also what
  // populates the architectural ROM at $01000-$01fff.
  memoryWrite(node, address,
              (static_cast<std::uint64_t>(high) << 32) | low);
  return 0;
}

EMSCRIPTEN_KEEPALIVE void sim_finish_load() {
  ensureModel();
  g_snapshot_dirty = true;
  g_mailbox_0_300 = memoryRead(0, kMailboxAddress);
  g_top->reset = 0;
  g_top->run_enable = 1;
  g_top->eval();
  g_loaded = true;
  jmc_trace::loaded = true;
  g_cycle = 0;
  captureSnapshot();
}

EMSCRIPTEN_KEEPALIVE void sim_set_running(std::uint32_t running) {
  ensureModel();
  g_snapshot_dirty = true;
  g_top->run_enable = running ? 1 : 0;
  g_top->eval();
  captureSnapshot();
}

EMSCRIPTEN_KEEPALIVE void sim_set_breakpoints(
    const std::uint32_t* entries, std::uint32_t count) {
  g_breakpoints.clear();
  g_bp_nodes.clear();
  g_bp_all_nodes = false;
  if (!entries || count == 0) return;
  g_breakpoints.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint32_t node = entries[i * 3 + 0];
    const std::uint32_t address = entries[i * 3 + 1] & kAddressMask;
    const std::uint32_t phase = entries[i * 3 + 2] & 1u;
    g_breakpoints.push_back({node, address, phase});
    if (node == kAnyNode) {
      g_bp_all_nodes = true;
    } else if (node < kNodes) {
      g_bp_nodes.push_back(node);
    }
  }
  if (!g_bp_all_nodes) {
    std::sort(g_bp_nodes.begin(), g_bp_nodes.end());
    g_bp_nodes.erase(std::unique(g_bp_nodes.begin(), g_bp_nodes.end()), g_bp_nodes.end());
  }
}

EMSCRIPTEN_KEEPALIVE void sim_set_watchpoints(
    const std::uint32_t* entries, std::uint32_t count) {
  g_watchpoints.clear();
  g_watchpoint_hit = false;
  if (!entries || count == 0) return;
  g_watchpoints.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint32_t node = entries[i * 4 + 0];
    const std::uint32_t address = entries[i * 4 + 1] & kAddressMask;
    const std::uint64_t expected =
        (static_cast<std::uint64_t>(entries[i * 4 + 3] & 0xfu) << 32) | entries[i * 4 + 2];
    if (node < kNodes) g_watchpoints.push_back({node, address, expected});
  }
}

EMSCRIPTEN_KEEPALIVE void sim_set_break_on_fault(std::uint32_t enabled) {
  g_break_on_fault = enabled != 0;
}

EMSCRIPTEN_KEEPALIVE void sim_step(std::uint32_t cycles) {
  ensureModel();
  if (!g_loaded) sim_finish_load();
  for (std::uint32_t i = 0; i < cycles; ++i) {
    clockCycle();
    ++g_cycle;
  }
  captureSnapshot();
}

// Batch instruction execution, stopping on the exact result/fatal edge,
// configured breakpoints/watchpoints/faults, or a candidate network event.
EMSCRIPTEN_KEEPALIVE unsigned sim_run(unsigned cycles) {
  ensureModel(); if (!g_loaded) sim_finish_load();
  const auto result = g_mailbox_0_300;
  unsigned elapsed = 0;
  jmc_trace::candidate = false;
  g_watchpoint_hit = false;

  std::array<FaultSnapshot, kNodes> fault_prev{};
  if (g_break_on_fault) {
    for (std::size_t node = 0; node < kNodes; ++node) {
      g_top->debug_node = static_cast<std::uint32_t>(node);
      g_top->eval();
      fault_prev[node] = {g_top->debug_fault_mode, g_top->debug_last_fault};
    }
  }

  while (elapsed < cycles) {
    clockCycle(); ++g_cycle; ++elapsed;
    if (g_top->any_catastrophe || g_mailbox_0_300 != result
        || jmc_trace::candidate || g_watchpoint_hit) {
      break;
    }
    if (g_break_on_fault) {
      bool faulted = false;
      for (std::size_t node = 0; node < kNodes; ++node) {
        g_top->debug_node = static_cast<std::uint32_t>(node);
        g_top->eval();
        const std::uint32_t mode = g_top->debug_fault_mode;
        const std::uint32_t last = g_top->debug_last_fault;
        if ((mode && !fault_prev[node].fault_mode) || last != fault_prev[node].last_fault) {
          faulted = true;
          break;
        }
        fault_prev[node] = {mode, last};
      }
      if (faulted) break;
    }
    if (checkBreakpoints()) break;
  }
  captureSnapshot(); return elapsed;
}

EMSCRIPTEN_KEEPALIVE const std::uint32_t* sim_snapshot_ptr() {
  captureSnapshot();
  return g_snapshot.data();
}

EMSCRIPTEN_KEEPALIVE std::uint32_t sim_snapshot_words() {
  return static_cast<std::uint32_t>(g_snapshot.size());
}

EMSCRIPTEN_KEEPALIVE const std::uint32_t* sim_peek(
    std::uint32_t node, std::uint32_t address) {
  ensureModel();
  const std::uint64_t value = memoryRead(node, address);
  g_peek[0] = static_cast<std::uint32_t>(value);
  g_peek[1] = static_cast<std::uint32_t>(value >> 32);
  return g_peek.data();
}

EMSCRIPTEN_KEEPALIVE void sim_peek_range(
    std::uint32_t node, std::uint32_t base, std::uint32_t count,
    std::uint32_t* out_low, std::uint32_t* out_high) {
  ensureModel();
  if (!out_low || !out_high) return;
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint64_t value = memoryRead(node, base + i);
    out_low[i] = static_cast<std::uint32_t>(value);
    out_high[i] = static_cast<std::uint32_t>(value >> 32);
  }
}

EMSCRIPTEN_KEEPALIVE std::uint32_t* sim_scratch_ptr() {
  return g_scratch.data();
}

EMSCRIPTEN_KEEPALIVE std::uint32_t sim_scratch_bytes() {
  return static_cast<std::uint32_t>(g_scratch.size() * sizeof(std::uint32_t));
}

}  // extern "C"

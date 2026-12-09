#include "image_io.hpp"
#include "mdp_fast.hpp"
#include "mdp_golden.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fast = jmachine::fastsim;
namespace gold = jmachine::golden;
namespace fs = std::filesystem;

[[noreturn]] void fail(const std::string& name, std::uint64_t expected,
                       std::uint64_t actual) {
  std::cerr << "FASTSIM TEST FAIL: " << name << " expected=0x" << std::hex
            << expected << " actual=0x" << actual << std::dec << '\n';
  std::exit(1);
}

void expectWord(const std::string& name, std::uint64_t expected,
                std::uint64_t actual) {
  if (expected != actual) fail(name, expected, actual);
}

void expectTrue(const std::string& name, bool condition) {
  if (!condition) {
    std::cerr << "FASTSIM TEST FAIL: " << name << '\n';
    std::exit(1);
  }
}

void loadFastInsn(fast::FastMachine& m, std::size_t node, std::uint32_t addr,
                  fast::Instruction insn) {
  m.loaderWrite(node, addr,
                fast::instructionPair(insn, fast::instruction(fast::Opcode::Nop, 0, 0, 0)));
}

void loadFastInsn(fast::FastMachine& m, std::uint32_t addr,
                  fast::Instruction insn) {
  loadFastInsn(m, 0, addr, insn);
}

fs::path findCompilerImage(const std::string& name) {
  const std::string filename = name + ".image";
  std::vector<fs::path> candidates;
  const char* srcDir = std::getenv("TEST_SRCDIR");
  const char* workspace = std::getenv("TEST_WORKSPACE");
  const char* runfilesDir = std::getenv("RUNFILES_DIR");

  if (srcDir && *srcDir) {
    if (workspace && *workspace) {
      candidates.push_back(fs::path(srcDir) / workspace / "compiler" / filename);
    }
    candidates.push_back(fs::path(srcDir) / "_main" / "compiler" / filename);
  }
  if (runfilesDir && *runfilesDir) {
    if (workspace && *workspace) {
      candidates.push_back(fs::path(runfilesDir) / workspace / "compiler" / filename);
    }
    candidates.push_back(fs::path(runfilesDir) / "_main" / "compiler" / filename);
  }
  candidates.push_back(fs::path("compiler") / filename);

  for (const fs::path& path : candidates) {
    std::error_code ec;
    if (fs::exists(path, ec) && fs::is_regular_file(path, ec)) {
      return path;
    }
  }
  throw std::runtime_error("unable to locate compiler image: " + filename);
}

fast::Word runFastBinary(const std::string& name, fast::Opcode opcode,
                         fast::Word left, fast::Word right,
                         bool checked = true) {
  fast::FastMachine m(1);
  std::uint32_t pc = 0x1000;
  if (checked) {
    m.loaderWrite(0, pc++, fast::boolean(false));
    loadFastInsn(m, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x1c)));
  }
  m.loaderWrite(0, pc++, left);
  loadFastInsn(m, pc++, fast::instruction(fast::Opcode::Read, 1, 0, fast::operandR(0)));
  m.loaderWrite(0, pc++, right);
  loadFastInsn(m, pc++, fast::instruction(opcode, 2, 1, fast::operandR(0)));
  loadFastInsn(m, pc, fast::instruction(fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));
  m.run(64);
  const fast::NodeView v = m.view(0);
  expectTrue(name + " no catastrophe", !v.catastrophe);
  return v.registers[2];
}

fast::Fault runFastBinaryExpectFault(const std::string& name,
                                     fast::Opcode opcode, fast::Word left,
                                     fast::Word right) {
  fast::FastMachine m(1);
  for (std::uint8_t f = 1; f <= static_cast<std::uint8_t>(fast::Fault::Type); ++f) {
    m.loaderWrite(0, 0x40u + f,
                  fast::instructionPointer(true, true, 0x1200u, false, true));
  }
  loadFastInsn(m, 0x1200u,
               fast::instruction(fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));
  std::uint32_t pc = 0x1000;
  m.loaderWrite(0, pc++, fast::boolean(false));
  loadFastInsn(m, pc++, fast::instruction(
      fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x1c)));
  m.loaderWrite(0, pc++, left);
  loadFastInsn(m, pc++, fast::instruction(fast::Opcode::Read, 1, 0, fast::operandR(0)));
  m.loaderWrite(0, pc++, right);
  loadFastInsn(m, pc++, fast::instruction(opcode, 2, 1, fast::operandR(0)));
  loadFastInsn(m, pc, fast::instruction(fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));
  m.run(64);
  const fast::NodeView v = m.view(0);
  expectTrue(name + " no catastrophe", !v.catastrophe);
  expectTrue(name + " entered fault mode", v.faultMode);
  return static_cast<fast::Fault>(v.lastFault);
}

// ---------------------------------------------------------------------------
// 1. Unit tests: sleep/wakeup, decoded-page invalidation, COW, ISA edge cases
// ---------------------------------------------------------------------------

void testActiveNodeSleepAndWakeup() {
  // 1a) Message wakeup: 8 nodes; nodes 1..7 sleep immediately on BR -1,
  //     node 0 runs a loop then sends a message to node 5, waking node 5.
  constexpr std::uint32_t kHandler = 0x1400;
  constexpr std::uint32_t kOutAddr = 0x3500;
  fast::FastMachine m(8, /*threads=*/2, /*quantum=*/16);

  // Common handler on all nodes via COW broadcast.
  m.writeCommonWord(kHandler + 0, fast::instructionPair(
      fast::instruction(fast::Opcode::Read, 1, 0, fast::operandMemoryImmediate(1, 3)),
      fast::instruction(fast::Opcode::Write, 0, 1, fast::operandMemoryImmediate(0, 1))));
  m.writeCommonWord(kHandler + 1, fast::instructionPair(
      fast::instruction(fast::Opcode::Suspend, 0, 0, 0),
      fast::instruction(fast::Opcode::Nop, 0, 0, 0)));

  // Nodes 1..7 initialize NNR = n, queue 0, foreground a1 = kOutAddr, unmask I, spin.
  for (std::size_t n = 1; n < 8; ++n) {
    std::uint32_t pc = 0x1000;
    m.loaderWrite(n, pc++, fast::integer(static_cast<std::uint32_t>(n)));
    loadFastInsn(m, n, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x14)));
    m.loaderWrite(n, pc++, fast::address(false, false, 0x200, 0x1f));
    loadFastInsn(m, n, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x10)));
    m.loaderWrite(n, pc++, fast::address(false, false, 0x200, 0));
    loadFastInsn(m, n, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x11)));
    m.loaderWrite(n, pc++, fast::address(false, false, kOutAddr, 4));
    loadFastInsn(m, n, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(true, false, 0x05)));
    m.loaderWrite(n, pc++, fast::boolean(false));
    loadFastInsn(m, n, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x1a)));
    loadFastInsn(m, n, pc, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));
  }

  // Node 0 delays 40 NOPs (so nodes 1..7 finish and park on the sleep list),
  // then sends INT(0x4242) to node 5 and sleeps.
  std::uint32_t pc0 = 0x1000;
  for (int i = 0; i < 40; ++i) {
    loadFastInsn(m, 0, pc0++, fast::instruction(fast::Opcode::Nop, 0, 0, 0));
  }
  m.loaderWrite(0, pc0++, fast::integer(5));
  loadFastInsn(m, 0, pc0++, fast::instruction(fast::Opcode::Send, 0, 0, fast::operandR(0)));
  m.loaderWrite(0, pc0++, fast::message(true, false, kHandler, 2));
  loadFastInsn(m, 0, pc0++, fast::instruction(fast::Opcode::Read, 1, 0, fast::operandR(0)));
  m.loaderWrite(0, pc0++, fast::integer(0x4242));
  loadFastInsn(m, 0, pc0++, fast::instruction(fast::Opcode::Read, 2, 0, fast::operandR(0)));
  loadFastInsn(m, 0, pc0++, fast::instruction(fast::Opcode::Send2End, 0, 2, fast::operandR(1)));
  loadFastInsn(m, 0, pc0, fast::instruction(
      fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

  // Step 2 epochs: nodes 1..7 should be sleeping, only node 0 active!
  m.stepEpoch();
  m.stepEpoch();
  expectTrue("node 0 still active during NOP delay", !m.isSleeping(0));
  for (std::size_t n = 1; n < 8; ++n) {
    expectTrue("idle node parked sleeping", m.isSleeping(n));
  }
  expectWord("only 1 active node during delay", 1u, m.activeNodeCount());

  // Run to completion: node 0 wakes node 5 via message, node 5 writes 0x4242,
  // then all 8 nodes sleep cleanly!
  m.run(10000);
  expectWord("node 5 woke and wrote payload", fast::integer(0x4242),
             m.readMemory(5, kOutAddr));
  expectWord("COW isolation: node 3 untouched", fast::nil(),
             m.readMemory(3, kOutAddr));
  expectWord("all nodes parked after completion", 0u, m.activeNodeCount());
  expectTrue("sleeping node skips recorded", m.stats().sleepingNodeSkips > 0);

  // 1b) External interrupt wakeup on a sleeping node!
  constexpr std::uint32_t kIntHandler = 0x1500;
  constexpr std::uint32_t kIntOut = 0x3600;
  fast::FastMachine mInt(1);
  mInt.loaderWrite(0, 0x40u + static_cast<std::uint8_t>(fast::Fault::Interrupt),
                   fast::instructionPointer(true, true, kIntHandler, false, true));
  std::uint32_t ipc = 0x1000;
  mInt.loaderWrite(0, ipc++, fast::boolean(false));
  loadFastInsn(mInt, 0, ipc++, fast::instruction(
      fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x1a)));
  loadFastInsn(mInt, 0, ipc, fast::instruction(
      fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

  std::uint32_t hpc = kIntHandler;
  mInt.loaderWrite(0, hpc++, fast::address(false, false, kIntOut, 1));
  loadFastInsn(mInt, 0, hpc++, fast::instruction(
      fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x05)));
  mInt.loaderWrite(0, hpc++, fast::integer(0xbeefu));
  loadFastInsn(mInt, 0, hpc++, fast::instruction(
      fast::Opcode::Write, 0, 0, fast::operandMemoryImmediate(0, 1)));
  loadFastInsn(mInt, 0, hpc, fast::instruction(
      fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

  mInt.run(64);
  expectTrue("interrupt test node parked sleeping", mInt.isSleeping(0));
  expectWord("interrupt test active count == 0", 0u, mInt.activeNodeCount());
  expectWord("interrupt marker still nil before IRQ", fast::nil(),
             mInt.readMemory(0, kIntOut));

  // Assert external interrupt -> wakes node 0 in O(1)!
  mInt.setExternalInterrupt(0, true);
  expectTrue("external interrupt woke sleeping node", !mInt.isSleeping(0));
  expectWord("active count == 1 after IRQ wakeup", 1u, mInt.activeNodeCount());
  mInt.run(64);
  expectWord("external interrupt handler executed", fast::integer(0xbeefu),
             mInt.readMemory(0, kIntOut));
  expectTrue("no catastrophe after external IRQ", !mInt.view(0).catastrophe);
}

void testDecodedPageInvalidationSelfModifyingCode() {
  // Write a small stub at RAM 0x30000 that writes INT(11) to 0x3800 and returns
  // via LDIPR FIP; execute it (populating DecodedPage for page 0x300), then
  // overwrite 0x30000 with a stub that writes INT(22) to 0x3801 and returns!
  constexpr std::uint32_t kDynCode = 0x30000u;
  constexpr std::uint32_t kOut = 0x3800u;
  fast::FastMachine m(1);

  // Call vector 0 -> kDynCode
  m.loaderWrite(0, 0x80u, fast::instructionPointer(true, false, kDynCode, false, true));

  // Initial stub at 0x30000:
  //   0x30000: INT(11)
  //   0x30001: WRITE r0, 0(a2)
  //   0x30002: LDIPR FIP
  m.loaderWrite(0, kDynCode + 0, fast::integer(11));
  loadFastInsn(m, 0, kDynCode + 1, fast::instruction(
      fast::Opcode::Write, 0, 0, fast::operandMemoryImmediate(0, 2)));
  loadFastInsn(m, 0, kDynCode + 2, fast::instruction(
      fast::Opcode::LoadIpR, 0, 0, fast::registerOperand(false, false, 0x0c)));

  std::uint32_t pc = 0x1000;
  // a1 = kDynCode (len 8), a2 = kOut (len 4)
  m.loaderWrite(0, pc++, fast::address(false, false, kDynCode, 8));
  loadFastInsn(m, 0, pc++, fast::instruction(
      fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x05)));
  m.loaderWrite(0, pc++, fast::address(false, false, kOut, 4));
  loadFastInsn(m, 0, pc++, fast::instruction(
      fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x06)));

  // First call: executes original stub at 0x30000 -> writes INT(11) to kOut+0.
  loadFastInsn(m, 0, pc++, fast::instruction(
      fast::Opcode::Call, 0, 0, fast::operandImmediate(0)));

  // Self-modify 0x30000..0x30001:
  //   0x30000 := INT(22)
  //   0x30001 := WRITE r0, 1(a2)
  m.loaderWrite(0, pc++, fast::integer(22));
  loadFastInsn(m, 0, pc++, fast::instruction(
      fast::Opcode::Write, 0, 0, fast::operandMemoryImmediate(0, 1)));
  m.loaderWrite(0, pc++, fast::instructionPair(
      fast::instruction(fast::Opcode::Write, 0, 0, fast::operandMemoryImmediate(1, 2)),
      fast::instruction(fast::Opcode::Nop, 0, 0, 0)));
  loadFastInsn(m, 0, pc++, fast::instruction(
      fast::Opcode::Write, 0, 0, fast::operandMemoryImmediate(1, 1)));

  // Second call: must see newly written instructions -> writes INT(22) to kOut+1!
  loadFastInsn(m, 0, pc++, fast::instruction(
      fast::Opcode::Call, 0, 0, fast::operandImmediate(0)));
  loadFastInsn(m, 0, pc, fast::instruction(
      fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

  m.run(256);
  expectTrue("self-modifying no catastrophe", !m.view(0).catastrophe);
  expectWord("first stub call wrote 11", fast::integer(11), m.readMemory(0, kOut + 0));
  expectWord("modified stub call wrote 22", fast::integer(22), m.readMemory(0, kOut + 1));
  expectTrue("decoded page invalidation occurred",
             m.stats().decodedPageInvalidations >= 1);
}

void testCowBroadcastIsolation() {
  fast::FastMachine m(4);
  m.writeCommonWord(0x4000u, fast::integer(0x1234u));
  for (std::size_t n = 0; n < 4; ++n) {
    expectWord("initial common word visible on all nodes", fast::integer(0x1234u),
               m.readMemory(n, 0x4000u));
  }
  // Node 2 diverges on page 0x40.
  m.writeMemory(2, 0x4000u, fast::integer(0x9999u));
  expectWord("node 2 sees diverged word", fast::integer(0x9999u),
             m.readMemory(2, 0x4000u));
  expectWord("node 0 still sees common word", fast::integer(0x1234u),
             m.readMemory(0, 0x4000u));
  expectWord("node 3 still sees common word", fast::integer(0x1234u),
             m.readMemory(3, 0x4000u));

  // Subsequent writeCommonWord updates both common and diverged nodes.
  m.writeCommonWord(0x4001u, fast::integer(0x7777u));
  for (std::size_t n = 0; n < 4; ++n) {
    expectWord("post-diverge common write visible everywhere",
               fast::integer(0x7777u), m.readMemory(n, 0x4001u));
  }
  expectWord("node 2 kept its private word at 0x4000", fast::integer(0x9999u),
             m.readMemory(2, 0x4000u));
}

void testIsaEdgeCases() {
  // 1) ASH >= 32 and ASH <= -32
  expectWord("ASH -32 negative", fast::integer(0xffff'ffffu),
             runFastBinary("ASH -32", fast::Opcode::ArithmeticShift,
                           fast::integer(0xffff'ffffu),
                           fast::integer(static_cast<std::uint32_t>(-32))));
  expectWord("ASH 0 << 32", fast::integer(0u),
             runFastBinary("ASH 0<<32", fast::Opcode::ArithmeticShift,
                           fast::integer(0u), fast::integer(32u)));
  expectWord("ASH -1 << 32 unchecked", fast::integer(0u),
             runFastBinary("ASH -1<<32 unchecked", fast::Opcode::ArithmeticShift,
                           fast::integer(0xffff'ffffu), fast::integer(32u), false));
  expectWord("ASH(-1, 32) checked overflow",
             static_cast<std::uint64_t>(fast::Fault::Overflow),
             static_cast<std::uint64_t>(runFastBinaryExpectFault(
                 "ASH(-1, 32)", fast::Opcode::ArithmeticShift,
                 fast::integer(0xffff'ffffu), fast::integer(32u))));

  // 2) EQUAL(INT, FUT) & NEQUAL(INT, CFUT) tag fault precedence
  expectWord("EQUAL(INT, FUT) raises Future",
             static_cast<std::uint64_t>(fast::Fault::Future),
             static_cast<std::uint64_t>(runFastBinaryExpectFault(
                 "EQUAL(INT, FUT)", fast::Opcode::EqualData,
                 fast::integer(5), fast::word(fast::Tag::Future, 1))));
  expectWord("NEQUAL(INT, CFUT) raises CFuture",
             static_cast<std::uint64_t>(fast::Fault::CFuture),
             static_cast<std::uint64_t>(runFastBinaryExpectFault(
                 "NEQUAL(INT, CFUT)", fast::Opcode::NotEqualData,
                 fast::integer(5), fast::word(fast::Tag::CFuture, 1))));

  // 3) 1020-word queue cap for qbm == 0x3ff
  {
    fast::FastMachine m(2, /*threads=*/2, /*quantum=*/64);
    constexpr std::uint32_t kSendHandler = 0x1300;
    constexpr std::uint32_t kMarker = 0x3200;
    m.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(fast::Fault::Send),
                  fast::instructionPointer(true, true, kSendHandler, false, true));

    std::uint32_t pc1 = 0x1000;
    m.loaderWrite(1, pc1++, fast::integer(1));
    loadFastInsn(m, 1, pc1++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x14)));
    m.loaderWrite(1, pc1++, fast::address(false, false, 0x2000, 0x3ff));
    loadFastInsn(m, 1, pc1++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x10)));
    m.loaderWrite(1, pc1++, fast::address(false, false, 0x2000, 1016));
    loadFastInsn(m, 1, pc1++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x11)));
    loadFastInsn(m, 1, pc1, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

    std::uint32_t pc = 0x1000;
    for (int i = 0; i < 8; ++i) {
      loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Nop, 0, 0, 0));
    }
    m.loaderWrite(0, pc++, fast::integer(1));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Send, 0, 0, fast::operandR(0)));
    m.loaderWrite(0, pc++, fast::message(true, false, 0x1500, 2));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Read, 1, 0, fast::operandR(0)));
    m.loaderWrite(0, pc++, fast::integer(11));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Read, 2, 0, fast::operandR(0)));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Send2End, 0, 2, fast::operandR(1)));

    m.loaderWrite(0, pc++, fast::integer(1));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Send, 0, 0, fast::operandR(0)));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Send2End, 0, 2, fast::operandR(1)));
    loadFastInsn(m, 0, pc, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

    std::uint32_t spc = kSendHandler;
    m.loaderWrite(0, spc++, fast::address(false, false, kMarker, 1));
    loadFastInsn(m, 0, spc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x05)));
    m.loaderWrite(0, spc++, fast::integer(1));
    loadFastInsn(m, 0, spc++, fast::instruction(
        fast::Opcode::Write, 0, 0, fast::operandMemoryImmediate(0, 1)));
    loadFastInsn(m, 0, spc, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

    m.run(512);
    const fast::NodeView v0 = m.view(0);
    const fast::NodeView v1 = m.view(1);
    expectTrue("QHL 1020 cap no catastrophe", !v0.catastrophe && !v1.catastrophe);
    expectWord("QHL 1020 cap triggered Fault::Send", fast::integer(1),
               m.readMemory(0, kMarker));
    expectWord("QHL occupancy remained 1020", 1020u,
               fast::data(v1.queueHeadLength[0]) & 0x3ffu);
    expectTrue("queueFull asserted at 1020", v1.queueFull[0]);
  }

  // 4) SUSPEND Fault::Early executes handler
  {
    fast::FastMachine m(1);
    constexpr std::uint32_t kHandler = 0x1200;
    constexpr std::uint32_t kEarlyHandler = 0x1240;
    constexpr std::uint32_t kMarkerAddr = 0x3000;
    m.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(fast::Fault::Early),
                  fast::instructionPointer(true, true, kEarlyHandler, false, true));

    std::uint32_t pc = 0x1000;
    m.loaderWrite(0, pc++, fast::address(false, false, 0x200, 0x0f));
    loadFastInsn(m, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x10)));
    m.loaderWrite(0, pc++, fast::address(false, false, 0x200, 4));
    loadFastInsn(m, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x11)));
    m.loaderWrite(0, pc++, fast::boolean(false));
    loadFastInsn(m, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x1a)));
    loadFastInsn(m, pc, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

    m.loaderWrite(0, 0x200, fast::message(true, false, kHandler, 8));
    loadFastInsn(m, kHandler, fast::instruction(fast::Opcode::Suspend, 0, 0, 0));

    std::uint32_t epc = kEarlyHandler;
    m.loaderWrite(0, epc++, fast::address(false, false, kMarkerAddr, 1));
    loadFastInsn(m, epc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x05)));
    m.loaderWrite(0, epc++, fast::integer(0x55));
    loadFastInsn(m, epc++, fast::instruction(
        fast::Opcode::Write, 0, 0, fast::operandMemoryImmediate(0, 1)));
    loadFastInsn(m, epc, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

    m.run(64);
    const fast::NodeView v = m.view(0);
    expectTrue("SUSPEND Early did not catastrophe", !v.catastrophe);
    expectWord("SUSPEND Early lastFault",
               static_cast<std::uint64_t>(fast::Fault::Early), v.lastFault);
    expectWord("SUSPEND Early handler executed", fast::integer(0x55),
               m.readMemory(0, kMarkerAddr));
  }

  // 5) ENTER ROM protection
  {
    fast::FastMachine m(1);
    constexpr std::uint32_t kRomRow = 0x1800;
    const fast::Word orig0 = fast::integer(0x1111'2222u);
    const fast::Word orig1 = fast::integer(0x3333'4444u);
    m.loaderWrite(0, kRomRow + 0, orig0);
    m.loaderWrite(0, kRomRow + 1, orig1);

    std::uint32_t pc = 0x1000;
    m.loaderWrite(0, pc++, fast::address(false, false, kRomRow, 0x00f));
    loadFastInsn(m, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x13)));
    m.loaderWrite(0, pc++, fast::integer(0));
    loadFastInsn(m, pc++, fast::instruction(fast::Opcode::Read, 1, 0, fast::operandR(0)));
    m.loaderWrite(0, pc++, fast::integer(0xdead'beefu));
    loadFastInsn(m, pc++, fast::instruction(fast::Opcode::Read, 2, 0, fast::operandR(0)));
    loadFastInsn(m, pc++, fast::instruction(fast::Opcode::Enter, 0, 2, fast::operandR(1)));
    loadFastInsn(m, pc, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

    m.run(64);
    expectWord("ENTER ROM data protected", orig0, m.readMemory(0, kRomRow + 0));
    expectWord("ENTER ROM key protected", orig1, m.readMemory(0, kRomRow + 1));
  }

  // 6) offerSend staging retry without word duplication
  {
    fast::FastMachine m(2, /*threads=*/2, /*quantum=*/64);
    constexpr std::uint32_t kSendHandler = 0x1300;
    constexpr std::uint32_t kMsgHandler = 0x1400;
    constexpr std::uint32_t kOutAddr = 0x3100;
    m.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(fast::Fault::Send),
                  fast::instructionPointer(true, true, kSendHandler, false, true));

    std::uint32_t pc = 0x1000;
    m.loaderWrite(0, pc++, fast::address(false, false, 0x200, 3));
    loadFastInsn(m, 0, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x10)));
    m.loaderWrite(0, pc++, fast::address(false, false, 0x200, 4));
    loadFastInsn(m, 0, pc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x11)));
    m.loaderWrite(0, pc++, fast::integer(0));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Send, 0, 0, fast::operandR(0)));
    m.loaderWrite(0, pc++, fast::message(true, false, kMsgHandler, 2));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Read, 1, 0, fast::operandR(0)));
    m.loaderWrite(0, pc++, fast::integer(99));
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Read, 2, 0, fast::operandR(0)));
    const std::uint32_t retryPc = pc;
    loadFastInsn(m, 0, pc++, fast::instruction(fast::Opcode::Send2End, 0, 2, fast::operandR(1)));
    loadFastInsn(m, 0, pc, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

    std::uint32_t spc = kSendHandler;
    m.loaderWrite(0, spc++, fast::address(false, false, 0x200, 15));
    loadFastInsn(m, 0, spc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x10)));
    m.loaderWrite(0, spc++, fast::address(false, false, 0x200, 0));
    loadFastInsn(m, 0, spc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x11)));
    m.loaderWrite(0, spc++, fast::instructionPointer(true, false, retryPc, false, true));
    loadFastInsn(m, 0, spc, fast::instruction(fast::Opcode::LoadIp, 0, 0, fast::operandR(0)));

    std::uint32_t mpc = kMsgHandler;
    m.loaderWrite(0, mpc++, fast::address(false, false, kOutAddr, 4));
    loadFastInsn(m, 0, mpc++, fast::instruction(
        fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x05)));
    loadFastInsn(m, 0, mpc++, fast::instruction(
        fast::Opcode::Read, 1, 0, fast::operandMemoryImmediate(1, 3)));
    loadFastInsn(m, 0, mpc++, fast::instruction(
        fast::Opcode::Write, 0, 1, fast::operandMemoryImmediate(0, 1)));
    loadFastInsn(m, 0, mpc, fast::instruction(fast::Opcode::Suspend, 0, 0, 0));

    loadFastInsn(m, 1, 0x1000, fast::instruction(
        fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)));

    m.run(256);
    const fast::NodeView v = m.view(0);
    expectTrue("offerSend retry no catastrophe", !v.catastrophe);
    expectWord("offerSend retry payload", fast::integer(99), m.readMemory(0, kOutAddr));
    expectWord("offerSend retry no duplication", fast::nil(), m.readMemory(0, 0x202));
    expectWord("offerSend retry qhl drained", 0u, fast::data(v.queueHeadLength[0]) & 0x3ffu);
  }
}

// ---------------------------------------------------------------------------
// 2. Differential comparison against golden::Machine on compiled images
// ---------------------------------------------------------------------------

struct DiffProgram {
  std::string name;
  std::size_t nodes;
  std::uint64_t events;
  std::vector<std::pair<std::size_t, std::uint32_t>> checkLocations;
};

void runDifferentialTest(const DiffProgram& prog) {
  const fs::path imagePath = findCompilerImage(prog.name);

  gold::Machine goldenMachine(prog.nodes);
  goldenMachine.setTracingEnabled(false);
  jmachine::image_io::loadImage(
      imagePath.string(), prog.nodes,
      [&](std::uint32_t addr, std::uint64_t val) {
        goldenMachine.writeCommonWord(addr, val);
      },
      [&](std::size_t node, std::uint32_t addr, std::uint64_t val) {
        goldenMachine.loaderWrite(node, addr, val);
      });
  goldenMachine.run(prog.events);
  for (std::size_t n = 0; n < prog.nodes; ++n) {
    expectTrue(prog.name + " golden no catastrophe", !goldenMachine.view(n).catastrophe);
  }

  for (const std::size_t threads : {std::size_t{1}, std::size_t{4}}) {
    fast::FastMachine fastMachine(prog.nodes, threads, /*quantum=*/64);
    jmachine::image_io::loadImage(
        imagePath.string(), prog.nodes,
        [&](std::uint32_t addr, std::uint64_t val) {
          fastMachine.writeCommonWord(addr, val);
        },
        [&](std::size_t node, std::uint32_t addr, std::uint64_t val) {
          fastMachine.loaderWrite(node, addr, val);
        });
    fastMachine.run(prog.events);
    for (std::size_t n = 0; n < prog.nodes; ++n) {
      expectTrue(prog.name + " fast(t=" + std::to_string(threads) + ") no catastrophe",
                 !fastMachine.view(n).catastrophe);
    }
    for (const auto& [node, addr] : prog.checkLocations) {
      const std::uint64_t expected = goldenMachine.readMemory(node, addr);
      const std::uint64_t actual = fastMachine.readMemory(node, addr);
      expectWord(prog.name + " t=" + std::to_string(threads) + " node="
                     + std::to_string(node) + " addr=0x"
                     + ([](std::uint32_t a) {
                         std::ostringstream oss;
                         oss << std::hex << a;
                         return oss.str();
                       })(addr),
                 expected, actual);
    }
  }
  std::cout << "  PASS diff: " << prog.name << " (" << prog.nodes
            << " nodes, t=1 & t=4 matched golden)\n";
}

void testDifferentialCompiledImages() {
  const std::vector<DiffProgram> programs = {
      {"factorial", 1, 10000, {{0, 0x300}}},
      {"remote_call", 2, 50000, {{0, 0x300}, {1, 0x800}}},
      {"code_cache", 2, 500000,
       {{0, 0x300}, {1, 0x800}, {0, 0x705}, {0, 0x707},
        {1, 0x704}, {1, 0x706}, {1, 0x30000}, {1, 0x307b8}}},
      {"historical_factorial", 2, 1000000,
       {{0, 0x300}, {0, 0x708}, {1, 0x708}, {0, 0x702}, {1, 0x702}}},
      {"historical_dirichlet", 4, 1000000,
       {{0, 0x300}, {0, 0x800}, {1, 0x800}, {2, 0x800}, {3, 0x800},
        {0, 0x802}, {1, 0x802}, {2, 0x802}, {3, 0x802},
        {0, 0x803}, {1, 0x803}, {2, 0x803}, {3, 0x803},
        {0, 0x80b}, {0, 0x80c}, {0, 0x80d}, {0, 0x80e}, {0, 0x80f}}},
      {"reclamation", 2, 1000000,
       {{0, 0x300}, {1, 0x800}, {1, 0x700}, {1, 0x702}, {1, 0x703}}},
      {"atomics", 1, 200000,
       {{0, 0x300}, {0, 0x803}, {0, 0x804}, {0, 0x805}, {0, 0x806},
        {0, 0x807}, {0, 0x80a}, {0, 0x80b}, {0, 0x80c}, {0, 0x80d}, {0, 0x80e}}},
      {"bit_fields", 1, 400000,
       {{0, 0x300}, {0, 0x800}, {0, 0x801}, {0, 0x803},
        {0, 0x80a}, {0, 0x80d}, {0, 0x810}, {0, 0x811}}},
  };
  for (const DiffProgram& prog : programs) {
    runDifferentialTest(prog);
  }
}

// ---------------------------------------------------------------------------
// 3. 512-node mesh512 verification + throughput benchmark (1-thread & 4-thread)
// ---------------------------------------------------------------------------

void testMesh512AndThroughput() {
  const fs::path imagePath = findCompilerImage("mesh512");
  constexpr std::size_t kNodes = 512;
  constexpr std::uint64_t kMaxEvents = 60'000'000;

  for (const std::size_t threads : {std::size_t{1}, std::size_t{4}}) {
    fast::FastMachine m(kNodes, threads, /*quantum=*/64);
    jmachine::image_io::loadImage(
        imagePath.string(), kNodes,
        [&](std::uint32_t addr, std::uint64_t val) {
          m.writeCommonWord(addr, val);
        },
        [&](std::size_t node, std::uint32_t addr, std::uint64_t val) {
          m.loaderWrite(node, addr, val);
        });

    const auto t0 = std::chrono::steady_clock::now();
    m.run(kMaxEvents);
    const auto t1 = std::chrono::steady_clock::now();
    const double wallMs =
        std::chrono::duration<double, std::milli>(t1 - t0).count();

    for (std::size_t n = 0; n < kNodes; ++n) {
      expectTrue("mesh512 no catastrophe", !m.view(n).catastrophe);
    }
    expectWord("mesh512 0:300", 0x10000021bull, m.readMemory(0, 0x300));
    expectWord("mesh512 511:800", 0x10000001cull, m.readMemory(511, 0x800));
    expectWord("mesh512 0:701", 0x100000000ull, m.readMemory(0, 0x701));
    expectWord("mesh512 256:701", 0x100001000ull, m.readMemory(256, 0x701));
    expectWord("mesh512 511:701", 0x100001ce7ull, m.readMemory(511, 0x701));
    expectWord("mesh512 0:705", 0x100000001ull, m.readMemory(0, 0x705));
    expectWord("mesh512 0:707", 0x100000001ull, m.readMemory(0, 0x707));
    expectWord("mesh512 511:704", 0x100000001ull, m.readMemory(511, 0x704));
    expectWord("mesh512 511:706", 0x100000001ull, m.readMemory(511, 0x706));
    expectWord("mesh512 511:30000", 0xc30180000ull, m.readMemory(511, 0x30000));
    expectWord("mesh512 all 512 nodes parked sleeping", 0u, m.activeNodeCount());

    const fast::RunStats s = m.stats();
    const double mips =
        (wallMs > 0.0) ? (static_cast<double>(s.retiredInstructions) / 1e3 / wallMs)
                       : 0.0;
    std::cout << std::dec << std::fixed << std::setprecision(2)
              << "  PASS mesh512 (threads=" << threads << "): "
              << "retired=" << s.retiredInstructions
              << " wall=" << wallMs << " ms"
              << " throughput=" << mips << " MIPS"
              << " epochs=" << s.activeEpochs
              << " sleeping_skips=" << s.sleepingNodeSkips
              << " msgs=" << s.messagesDelivered << '\n';
  }

  // Parallel compute throughput benchmark: all 512 nodes run an arithmetic
  // loop concurrently (no idle nodes), comparing 1-thread vs 4-thread MIPS!
  {
    constexpr std::uint32_t kIters = 2000;
    double wall1 = 0.0;
    double wall4 = 0.0;
    for (const std::size_t threads : {std::size_t{1}, std::size_t{4}}) {
      fast::FastMachine m(kNodes, threads, /*quantum=*/256);
      // Broadcast a tight checked integer loop to all 512 nodes:
      //   r1 = kIters, r2 = 0
      // loop:
      //   r2 = r2 + r1
      //   r1 = r1 - 1
      //   BRNZ r1, loop
      //   BR -1
      std::uint32_t pc = 0x1000;
      m.writeCommonWord(pc++, fast::boolean(false));
      m.writeCommonWord(pc++, fast::instructionPair(
          fast::instruction(fast::Opcode::WriteR, 0, 0, fast::registerOperand(false, false, 0x1c)),
          fast::instruction(fast::Opcode::Nop, 0, 0, 0)));
      m.writeCommonWord(pc++, fast::integer(kIters));
      m.writeCommonWord(pc++, fast::instructionPair(
          fast::instruction(fast::Opcode::Read, 1, 0, fast::operandR(0)),
          fast::instruction(fast::Opcode::Read, 2, 0, fast::operandImmediate(0))));
      const std::uint32_t loopPc = pc;
      m.writeCommonWord(pc++, fast::instructionPair(
          fast::instruction(fast::Opcode::Add, 2, 2, fast::operandR(1)),
          fast::instruction(fast::Opcode::Sub, 1, 1, fast::operandImmediate(1))));
      const int disp = static_cast<int>(loopPc) - static_cast<int>(pc + 1);
      const unsigned enc = static_cast<unsigned>(disp) & 0x7fu;
      m.writeCommonWord(pc++, fast::instructionPair(
          fast::instruction(fast::Opcode::BranchNotZero,
                            static_cast<std::uint8_t>((enc >> 5) & 3u), 1,
                            static_cast<std::uint8_t>(0x20u | (enc & 0x1fu))),
          fast::instruction(fast::Opcode::Nop, 0, 0, 0)));
      m.writeCommonWord(pc, fast::instructionPair(
          fast::instruction(fast::Opcode::Branch, 3, 0, fast::operandImmediate(-1)),
          fast::instruction(fast::Opcode::Nop, 0, 0, 0)));

      const auto t0 = std::chrono::steady_clock::now();
      m.run(20'000'000);
      const auto t1 = std::chrono::steady_clock::now();
      const double wallMs =
          std::chrono::duration<double, std::milli>(t1 - t0).count();
      if (threads == 1) wall1 = wallMs;
      if (threads == 4) wall4 = wallMs;

      const std::uint32_t expectedSum = kIters * (kIters + 1u) / 2u;
      for (std::size_t n = 0; n < kNodes; ++n) {
        expectWord("512-node compute result", fast::integer(expectedSum),
                   m.view(n).registers[2]);
      }
      expectWord("512-node compute all parked", 0u, m.activeNodeCount());
      const fast::RunStats s = m.stats();
      const double mips =
          (wallMs > 0.0) ? (static_cast<double>(s.retiredInstructions) / 1e3 / wallMs)
                         : 0.0;
      std::cout << std::dec << std::fixed << std::setprecision(2)
                << "  BENCH 512-node parallel compute (threads=" << threads << "): "
                << "retired=" << s.retiredInstructions
                << " wall=" << wallMs << " ms"
                << " throughput=" << mips << " MIPS\n";
    }
    if (wall4 > 0.0) {
      std::cout << std::fixed << std::setprecision(2)
                << "  BENCH 512-node 4-thread speedup: " << (wall1 / wall4)
                << "x\n";
    }
  }
}

}  // namespace

int main() {
  try {
    std::cout << "Running FastMachine unit tests...\n";
    testActiveNodeSleepAndWakeup();
    testDecodedPageInvalidationSelfModifyingCode();
    testCowBroadcastIsolation();
    testIsaEdgeCases();
    std::cout << "  PASS unit tests\n";

    std::cout << "Running differential tests vs golden::Machine...\n";
    testDifferentialCompiledImages();

    std::cout << "Running 512-node mesh512 & throughput benchmarks...\n";
    testMesh512AndThroughput();

    std::cout << "PASS: all fastsim unit, differential, and 512-node mesh tests\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FASTSIM TEST EXCEPTION: " << error.what() << '\n';
    return 1;
  }
}

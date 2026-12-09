#include "Vj_node_fpu_test_top.h"
#include "verilated.h"

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

double sc_time_stamp() { return 0.0; }

namespace {

constexpr std::uint32_t kBootAddr = 0x01000;
constexpr std::uint32_t kRamBase = 0x02000;
constexpr std::uint32_t kFpuBase = 0xfff00;

constexpr std::uint32_t kTagInt = 1;
constexpr std::uint32_t kTagAddr = 3;

constexpr std::uint32_t kStart = std::uint32_t{1} << 31;
constexpr std::uint32_t kTininessAfter = std::uint32_t{1} << 9;
constexpr std::uint32_t kFmtF32 = 0u << 5;
constexpr std::uint32_t kFmtF64 = 1u << 5;

constexpr std::uint32_t kOpAdd = 0;
constexpr std::uint32_t kOpMul = 2;
constexpr std::uint32_t kOpFma = 3;
constexpr std::uint32_t kOpDiv = 4;
constexpr std::uint32_t kOpSqrt = 5;
constexpr std::uint32_t kOpCompare = 6;
constexpr std::uint32_t kOpF32ToF64 = 11;
constexpr std::uint32_t kOpF64ToF32 = 12;
constexpr std::uint32_t kOpInvalid = 31;

constexpr std::uint32_t kStatusDone = 1u << 1;
constexpr std::uint32_t kStatusWriteError = 1u << 11;

constexpr std::uint32_t kRegControl = 0;
constexpr std::uint32_t kRegALo = 1;
constexpr std::uint32_t kRegAHi = 2;
constexpr std::uint32_t kRegBLo = 3;
constexpr std::uint32_t kRegBHi = 4;
constexpr std::uint32_t kRegCLo = 5;
constexpr std::uint32_t kRegCHi = 6;
constexpr std::uint32_t kRegResLo = 7;
constexpr std::uint32_t kRegResHi = 8;
constexpr std::uint32_t kRegStatus = 9;

[[noreturn]] void fail(const std::string& msg) {
  std::cerr << "J_NODE_FPU TEST FAIL: " << msg << '\n';
  std::exit(1);
}

std::uint64_t mdpWord(std::uint32_t tag, std::uint32_t data) {
  return (std::uint64_t{tag & 0xfu} << 32) | std::uint64_t{data};
}

std::uint64_t mdpInt(std::uint32_t value) { return mdpWord(kTagInt, value); }

std::uint64_t mdpAddr(std::uint32_t base, std::uint32_t length) {
  const std::uint32_t data = ((base & 0xfffffu) << 10) | (length & 0x3ffu);
  return mdpWord(kTagAddr, data);
}

std::uint32_t mdpInsn(std::uint32_t opcode, std::uint32_t op2,
                      std::uint32_t op1, std::uint32_t op0) {
  return ((opcode & 0x3fu) << 11) | ((op2 & 0x3u) << 9) | ((op1 & 0x3u) << 7) |
         (op0 & 0x7fu);
}

std::uint64_t mdpPair(std::uint32_t high, std::uint32_t low) {
  return (std::uint64_t{3} << 34) | (std::uint64_t{high & 0x1ffffu} << 17) |
         std::uint64_t{low & 0x1ffffu};
}

std::uint32_t op0MemI(std::uint32_t off4, std::uint32_t addrReg) {
  return (1u << 6) | ((off4 & 0xfu) << 2) | (addrReg & 0x3u);
}

std::uint32_t insnNop() { return mdpInsn(0x00, 0, 0, 0); }

std::uint32_t insnReadMem(std::uint32_t destR, std::uint32_t addrReg,
                          std::uint32_t off6) {
  return mdpInsn(0x01, destR, (off6 >> 4) & 3u, op0MemI(off6 & 0xfu, addrReg));
}

std::uint32_t insnWriteMem(std::uint32_t srcR, std::uint32_t addrReg,
                           std::uint32_t off6) {
  return mdpInsn(0x02, (off6 >> 4) & 3u, srcR, op0MemI(off6 & 0xfu, addrReg));
}

std::uint32_t insnWriter(std::uint32_t srcR, std::uint32_t reg5) {
  return mdpInsn(0x04, 0, srcR, reg5 & 0x1fu);
}

std::uint32_t insnAddImm(std::uint32_t destR, std::uint32_t srcR,
                         std::uint32_t imm5) {
  return mdpInsn(0x0b, destR, srcR, 0x20u | (imm5 & 0x1fu));
}

std::uint32_t insnAndImm(std::uint32_t destR, std::uint32_t srcR,
                         std::uint32_t imm5) {
  return mdpInsn(0x18, destR, srcR, 0x20u | (imm5 & 0x1fu));
}

std::uint32_t insnBz(std::uint32_t srcR, int disp7) {
  const std::uint32_t d = static_cast<std::uint32_t>(disp7) & 0x7fu;
  return mdpInsn(0x3e, (d >> 5) & 3u, srcR, 0x20u | (d & 0x1fu));
}

std::uint32_t insnBr(int disp7) {
  const std::uint32_t d = static_cast<std::uint32_t>(disp7) & 0x7fu;
  return mdpInsn(0x38, (d >> 5) & 3u, 0, 0x20u | (d & 0x1fu));
}

std::uint32_t f32Bits(float v) { return std::bit_cast<std::uint32_t>(v); }
std::uint64_t f64Bits(double v) { return std::bit_cast<std::uint64_t>(v); }

// Tiny MDP program builder targeting A1 = FPU MMIO base and A2 = RAM output base.
class ProgramBuilder {
 public:
  ProgramBuilder() {
    // Load A1 = mdp_addr(kFpuBase, 16), A2 = mdp_addr(kRamBase, 64).
    emitWord(mdpAddr(kFpuBase, 16));
    emitPair(insnWriter(0, 0x05), insnNop());  // A1 = R0
    emitWord(mdpAddr(kRamBase, 64));
    emitPair(insnWriter(0, 0x06), insnNop());  // A2 = R0
  }

  void writeFpu(std::uint32_t reg, std::uint32_t value) {
    emitWord(mdpInt(value));
    emitPair(insnWriteMem(0, 1, reg), insnNop());
  }

  void writeRam(std::uint32_t slot, std::uint32_t value) {
    emitWord(mdpInt(value));
    emitPair(insnWriteMem(0, 2, slot), insnNop());
  }

  void pollStatusUntilDoneAndStore(std::uint32_t statusSlot) {
    // Word W:   READ R1, [A1+9] ; AND R2, R1, #2
    // Word W+1: BZ R2, #-2      ; WRITE R1, [A2+statusSlot]
    emitPair(insnReadMem(1, 1, kRegStatus), insnAndImm(2, 1, 2));
    emitPair(insnBz(2, -2), insnWriteMem(1, 2, statusSlot));
  }

  void readStatusAndStore(std::uint32_t statusSlot) {
    emitPair(insnReadMem(1, 1, kRegStatus), insnWriteMem(1, 2, statusSlot));
  }

  void storeResultPair(std::uint32_t loSlot, std::uint32_t hiSlot) {
    emitPair(insnReadMem(1, 1, kRegResLo), insnWriteMem(1, 2, loSlot));
    emitPair(insnReadMem(1, 1, kRegResHi), insnWriteMem(1, 2, hiSlot));
  }

  void emitRamRoundTripCheck(std::uint32_t srcSlot, std::uint32_t dstSlot,
                             std::uint32_t addImm) {
    emitPair(insnReadMem(1, 2, srcSlot), insnAddImm(2, 1, addImm));
    emitPair(insnWriteMem(2, 2, dstSlot), insnNop());
  }

  void emitSentinelAndHalt(std::uint32_t sentinelSlot, std::uint32_t sentinel) {
    writeRam(sentinelSlot, sentinel);
    emitPair(insnBr(-1), insnNop());
  }

  const std::vector<std::uint64_t>& words() const { return words_; }

 private:
  void emitWord(std::uint64_t w) { words_.push_back(w); }
  void emitPair(std::uint32_t hi, std::uint32_t lo) {
    words_.push_back(mdpPair(hi, lo));
  }

  std::vector<std::uint64_t> words_;
};

std::vector<std::uint64_t> buildNode0Program() {
  ProgramBuilder p;

  // Normal RAM access BEFORE FPU operations.
  p.writeRam(20, 0x12345678u);
  p.emitRamRoundTripCheck(20, 21, 1);

  // 1) binary32 ADD: 12.5f + (-2.25f) = 10.25f
  p.writeFpu(kRegALo, f32Bits(12.5f));
  p.writeFpu(kRegBLo, f32Bits(-2.25f));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpAdd);
  p.pollStatusUntilDoneAndStore(0);
  p.storeResultPair(1, 2);
  p.writeFpu(kRegStatus, kStatusDone);

  // 2) binary32 MUL: -3.5f * 4.0f = -14.0f
  p.writeFpu(kRegALo, f32Bits(-3.5f));
  p.writeFpu(kRegBLo, f32Bits(4.0f));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpMul);
  p.pollStatusUntilDoneAndStore(3);
  p.storeResultPair(4, 5);
  p.writeFpu(kRegStatus, kStatusDone);

  // 3) binary64 DIV: 7.0 / 2.0 = 3.5
  const std::uint64_t divA = f64Bits(7.0);
  const std::uint64_t divB = f64Bits(2.0);
  p.writeFpu(kRegALo, static_cast<std::uint32_t>(divA));
  p.writeFpu(kRegAHi, static_cast<std::uint32_t>(divA >> 32));
  p.writeFpu(kRegBLo, static_cast<std::uint32_t>(divB));
  p.writeFpu(kRegBHi, static_cast<std::uint32_t>(divB >> 32));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF64 | kOpDiv);
  p.pollStatusUntilDoneAndStore(6);
  p.storeResultPair(7, 8);
  p.writeFpu(kRegStatus, kStatusDone);

  // 4) binary64 SQRT: sqrt(2.25) = 1.5
  const std::uint64_t sqrtA = f64Bits(2.25);
  p.writeFpu(kRegALo, static_cast<std::uint32_t>(sqrtA));
  p.writeFpu(kRegAHi, static_cast<std::uint32_t>(sqrtA >> 32));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF64 | kOpSqrt);
  p.pollStatusUntilDoneAndStore(9);
  p.storeResultPair(10, 11);
  p.writeFpu(kRegStatus, kStatusDone);

  // 5) binary64 COMPARE: 1.5 < 2.5 -> LT (4'b0001)
  const std::uint64_t cmpA = f64Bits(1.5);
  const std::uint64_t cmpB = f64Bits(2.5);
  p.writeFpu(kRegALo, static_cast<std::uint32_t>(cmpA));
  p.writeFpu(kRegAHi, static_cast<std::uint32_t>(cmpA >> 32));
  p.writeFpu(kRegBLo, static_cast<std::uint32_t>(cmpB));
  p.writeFpu(kRegBHi, static_cast<std::uint32_t>(cmpB >> 32));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF64 | kOpCompare);
  p.pollStatusUntilDoneAndStore(12);
  p.writeFpu(kRegStatus, kStatusDone);

  // 6) binary64 FMA (exercises 0xfff05..0xfff06 OPERAND_C): 3.0 * 4.5 + 1.25 = 14.75
  const std::uint64_t fmaA = f64Bits(3.0);
  const std::uint64_t fmaB = f64Bits(4.5);
  const std::uint64_t fmaC = f64Bits(1.25);
  p.writeFpu(kRegALo, static_cast<std::uint32_t>(fmaA));
  p.writeFpu(kRegAHi, static_cast<std::uint32_t>(fmaA >> 32));
  p.writeFpu(kRegBLo, static_cast<std::uint32_t>(fmaB));
  p.writeFpu(kRegBHi, static_cast<std::uint32_t>(fmaB >> 32));
  p.writeFpu(kRegCLo, static_cast<std::uint32_t>(fmaC));
  p.writeFpu(kRegCHi, static_cast<std::uint32_t>(fmaC >> 32));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF64 | kOpFma);
  p.pollStatusUntilDoneAndStore(13);
  p.storeResultPair(14, 15);
  p.writeFpu(kRegStatus, kStatusDone);

  // 7) Invalid op sticky STATUS[11] check + W1C clear.
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpInvalid);
  p.readStatusAndStore(16);
  p.writeFpu(kRegStatus, kStatusWriteError);
  p.readStatusAndStore(17);

  // Normal RAM access AFTER FPU operations.
  p.emitRamRoundTripCheck(20, 22, 2);

  p.emitSentinelAndHalt(31, 0x600d0000u);
  return p.words();
}

std::vector<std::uint64_t> buildNode1Program() {
  ProgramBuilder p;

  // Compact binary32-only node (`FPU_ENABLE_F64 = 0`):
  // 1) binary32 ADD: 1.5f + 2.25f = 3.75f
  p.writeFpu(kRegALo, f32Bits(1.5f));
  p.writeFpu(kRegBLo, f32Bits(2.25f));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpAdd);
  p.pollStatusUntilDoneAndStore(0);
  p.storeResultPair(1, 2);
  p.writeFpu(kRegStatus, kStatusDone);

  // 2) binary32 DIV: 1.0f / 3.0f = 0x3eaaaaab (inexact)
  p.writeFpu(kRegALo, f32Bits(1.0f));
  p.writeFpu(kRegBLo, f32Bits(3.0f));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpDiv);
  p.pollStatusUntilDoneAndStore(3);
  p.storeResultPair(4, 5);
  p.writeFpu(kRegStatus, kStatusDone);

  // 3) binary32 SQRT: sqrt(6.25f) = 2.5f
  p.writeFpu(kRegALo, f32Bits(6.25f));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpSqrt);
  p.pollStatusUntilDoneAndStore(6);
  p.storeResultPair(7, 8);
  p.writeFpu(kRegStatus, kStatusDone);

  // 4) binary32 COMPARE: 5.0f > 2.0f -> GT (4'b0100)
  p.writeFpu(kRegALo, f32Bits(5.0f));
  p.writeFpu(kRegBLo, f32Bits(2.0f));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpCompare);
  p.pollStatusUntilDoneAndStore(9);
  p.writeFpu(kRegStatus, kStatusDone);

  // 5) Rejected binary64 op when ENABLE_F64 == 0 -> sticky STATUS[11].
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF64 | kOpAdd);
  p.readStatusAndStore(10);
  p.writeFpu(kRegStatus, kStatusWriteError);
  p.readStatusAndStore(11);

  // 6) Rejected F32_TO_F64 and F64_TO_F32 when ENABLE_F64 == 0 -> sticky STATUS[11].
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpF32ToF64);
  p.readStatusAndStore(12);
  p.writeFpu(kRegStatus, kStatusWriteError);
  p.readStatusAndStore(13);

  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpF64ToF32);
  p.readStatusAndStore(17);
  p.writeFpu(kRegStatus, kStatusWriteError);
  p.readStatusAndStore(18);

  // 7) Subsequent binary32 MUL still succeeds cleanly: 2.5f * 3.0f = 7.5f
  p.writeFpu(kRegALo, f32Bits(2.5f));
  p.writeFpu(kRegBLo, f32Bits(3.0f));
  p.writeFpu(kRegControl, kStart | kTininessAfter | kFmtF32 | kOpMul);
  p.pollStatusUntilDoneAndStore(14);
  p.storeResultPair(15, 16);
  p.writeFpu(kRegStatus, kStatusDone);

  p.emitSentinelAndHalt(31, 0x600d0001u);
  return p.words();
}

}  // namespace

int main(int argc, char** argv) {
  Verilated::commandArgs(argc, argv);
  VerilatedContext context;
  auto dut = std::make_unique<Vj_node_fpu_test_top>(&context);

  auto tick = [&]() {
    dut->clk = 0;
    dut->eval();
    context.timeInc(1);
    dut->clk = 1;
    dut->eval();
    context.timeInc(1);
  };

  auto loadWord = [&](int node, std::uint32_t addr, std::uint64_t word) {
    dut->debug_node = node;
    dut->debug_address = addr;
    dut->debug_wdata = word;
    dut->debug_write = 1;
    tick();
    dut->debug_write = 0;
  };

  auto readWord = [&](int node, std::uint32_t addr) -> std::uint64_t {
    dut->debug_node = node;
    dut->debug_address = addr;
    dut->debug_write = 0;
    dut->eval();
    return dut->debug_rdata;
  };

  auto expectIntSlot = [&](int node, std::uint32_t slot,
                           std::uint32_t expected, const std::string& label) {
    const std::uint64_t w = readWord(node, kRamBase + slot);
    if ((w >> 32) != kTagInt || static_cast<std::uint32_t>(w) != expected) {
      std::cerr << std::hex << "J_NODE_FPU TEST FAIL: node " << std::dec << node
                << " " << label << " expected INT 0x" << std::hex << expected
                << " got tag=" << std::dec << (w >> 32) << " data=0x"
                << std::hex << static_cast<std::uint32_t>(w) << '\n';
      std::exit(1);
    }
  };

  dut->clk = 0;
  dut->reset = 1;
  dut->run_enable = 0;
  dut->debug_write = 0;
  dut->debug_node = 0;
  dut->debug_address = 0;
  dut->debug_wdata = 0;
  for (int i = 0; i < 3; ++i) tick();

  const auto prog0 = buildNode0Program();
  const auto prog1 = buildNode1Program();
  for (std::size_t i = 0; i < prog0.size(); ++i) {
    loadWord(0, kBootAddr + static_cast<std::uint32_t>(i), prog0[i]);
  }
  for (std::size_t i = 0; i < prog1.size(); ++i) {
    loadWord(1, kBootAddr + static_cast<std::uint32_t>(i), prog1[i]);
  }

  dut->reset = 0;
  dut->run_enable = 1;

  bool node0Done = false;
  bool node1Done = false;
  for (int cycle = 0; cycle < 20000; ++cycle) {
    tick();
    if (dut->node0_catastrophe || dut->node0_last_fault != 0) {
      fail("node 0 faulted: catastrophe=" + std::to_string(dut->node0_catastrophe) +
           " last_fault=" + std::to_string(dut->node0_last_fault));
    }
    if (dut->node1_catastrophe || dut->node1_last_fault != 0) {
      fail("node 1 faulted: catastrophe=" + std::to_string(dut->node1_catastrophe) +
           " last_fault=" + std::to_string(dut->node1_last_fault));
    }
    if (dut->fpu_window_leaked) {
      fail("FPU MMIO address leaked to backing RAM port");
    }
    node0Done = (readWord(0, kRamBase + 31) == mdpInt(0x600d0000u));
    node1Done = (readWord(1, kRamBase + 31) == mdpInt(0x600d0001u));
    if (node0Done && node1Done) break;
  }

  if (!node0Done || !node1Done) {
    fail("timeout waiting for MDP programs to finish (node0Done=" +
         std::to_string(node0Done) + ", node1Done=" + std::to_string(node1Done) +
         ")");
  }

  // Verify Node 0 (full F32 + F64) results in RAM.
  expectIntSlot(0, 20, 0x12345678u, "RAM pre-FPU value");
  expectIntSlot(0, 21, 0x12345679u, "RAM pre-FPU roundtrip");
  expectIntSlot(0, 22, 0x1234567au, "RAM post-FPU roundtrip");

  expectIntSlot(0, 0, kStatusDone, "f32 ADD status");
  expectIntSlot(0, 1, f32Bits(10.25f), "f32 ADD result low");
  expectIntSlot(0, 2, 0u, "f32 ADD result high");

  expectIntSlot(0, 3, kStatusDone, "f32 MUL status");
  expectIntSlot(0, 4, f32Bits(-14.0f), "f32 MUL result low");
  expectIntSlot(0, 5, 0u, "f32 MUL result high");

  const std::uint64_t expDiv = f64Bits(3.5);
  expectIntSlot(0, 6, kStatusDone, "f64 DIV status");
  expectIntSlot(0, 7, static_cast<std::uint32_t>(expDiv), "f64 DIV result low");
  expectIntSlot(0, 8, static_cast<std::uint32_t>(expDiv >> 32), "f64 DIV result high");

  const std::uint64_t expSqrt = f64Bits(1.5);
  expectIntSlot(0, 9, kStatusDone, "f64 SQRT status");
  expectIntSlot(0, 10, static_cast<std::uint32_t>(expSqrt), "f64 SQRT result low");
  expectIntSlot(0, 11, static_cast<std::uint32_t>(expSqrt >> 32), "f64 SQRT result high");

  // f64 COMPARE: 1.5 < 2.5 -> LT = 4'b0001 in STATUS[10:7].
  expectIntSlot(0, 12, kStatusDone | (0x1u << 7), "f64 COMPARE status");

  const std::uint64_t expFma = f64Bits(14.75);
  expectIntSlot(0, 13, kStatusDone, "f64 FMA status");
  expectIntSlot(0, 14, static_cast<std::uint32_t>(expFma), "f64 FMA result low");
  expectIntSlot(0, 15, static_cast<std::uint32_t>(expFma >> 32), "f64 FMA result high");

  // Invalid op sticky STATUS[11] set, then cleared via W1C.
  expectIntSlot(0, 16, kStatusWriteError, "invalid op STATUS[11] set");
  expectIntSlot(0, 17, 0u, "invalid op STATUS[11] cleared");

  // Verify Node 1 (compact F32-only, ENABLE_F64 = 0) results in RAM.
  expectIntSlot(1, 0, kStatusDone, "f32-only ADD status");
  expectIntSlot(1, 1, f32Bits(3.75f), "f32-only ADD result low");
  expectIntSlot(1, 2, 0u, "f32-only ADD result high");

  // 1.0f / 3.0f = 0x3eaaaaab with inexact flag (bit 0 of flags -> STATUS[2]).
  expectIntSlot(1, 3, kStatusDone | (1u << 2), "f32-only DIV status");
  expectIntSlot(1, 4, f32Bits(1.0f / 3.0f), "f32-only DIV result low");
  expectIntSlot(1, 5, 0u, "f32-only DIV result high");

  expectIntSlot(1, 6, kStatusDone, "f32-only SQRT status");
  expectIntSlot(1, 7, f32Bits(2.5f), "f32-only SQRT result low");
  expectIntSlot(1, 8, 0u, "f32-only SQRT result high");

  // f32 COMPARE: 5.0f > 2.0f -> GT = 4'b0100 in STATUS[10:7].
  expectIntSlot(1, 9, kStatusDone | (0x4u << 7), "f32-only COMPARE status");

  // Rejected f64 ADD and F32_TO_F64 on ENABLE_F64=0 node; prior compare_reg
  // (GT = 4'b0100 in STATUS[10:7]) must remain intact because launch was rejected.
  constexpr std::uint32_t kPriorGt = 0x4u << 7;
  expectIntSlot(1, 10, kStatusWriteError | kPriorGt,
                "f32-only rejected f64 ADD STATUS[11]");
  expectIntSlot(1, 11, kPriorGt, "f32-only cleared STATUS[11] after f64 ADD");
  expectIntSlot(1, 12, kStatusWriteError | kPriorGt,
                "f32-only rejected F32_TO_F64 STATUS[11]");
  expectIntSlot(1, 13, kPriorGt, "f32-only cleared STATUS[11] after F32_TO_F64");
  expectIntSlot(1, 17, kStatusWriteError | kPriorGt,
                "f32-only rejected F64_TO_F32 STATUS[11]");
  expectIntSlot(1, 18, kPriorGt, "f32-only cleared STATUS[11] after F64_TO_F32");

  expectIntSlot(1, 14, kStatusDone, "f32-only post-error MUL status");
  expectIntSlot(1, 15, f32Bits(7.5f), "f32-only post-error MUL result low");
  expectIntSlot(1, 16, 0u, "f32-only post-error MUL result high");

  std::cout << "PASS: per-core j_node_fpu verified for both ENABLE_F64=1 (node0="
            << dut->node0_retired << " insns) and ENABLE_F64=0 (node1="
            << dut->node1_retired << " insns)\n";
  return 0;
}

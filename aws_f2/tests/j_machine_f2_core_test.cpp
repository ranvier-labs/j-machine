#include "Vj_machine_f2_core_test_top.h"
#include "verilated.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using Top = Vj_machine_f2_core_test_top;

constexpr std::uint64_t kHostMemoryBase = 0x0000'0020'0000'0000ull;
constexpr std::uint64_t kWordMask = 0x0000'000f'ffff'ffffull;

constexpr std::uint32_t REG_CONTROL = 0x08;
constexpr std::uint32_t REG_STATUS = 0x0c;
constexpr std::uint32_t REG_MEMORY_BASE_LOW = 0x10;
constexpr std::uint32_t REG_MEMORY_BASE_HIGH = 0x14;
constexpr std::uint32_t REG_DEBUG_NODE = 0x20;
constexpr std::uint32_t REG_RETIRED_LOW = 0x28;
constexpr std::uint32_t REG_RETIRED_HIGH = 0x2c;

constexpr std::uint8_t TAG_INT = 0x1;
constexpr std::uint8_t TAG_BOOL = 0x2;
constexpr std::uint8_t TAG_ADDR = 0x3;
constexpr std::uint8_t TAG_MSG = 0x5;

constexpr std::uint8_t OP_NOP = 0x00;
constexpr std::uint8_t OP_READ = 0x01;
constexpr std::uint8_t OP_WRITE = 0x02;
constexpr std::uint8_t OP_WRITER = 0x04;
constexpr std::uint8_t OP_ADD = 0x0b;
constexpr std::uint8_t OP_SUSPEND = 0x30;
constexpr std::uint8_t OP_SEND = 0x34;
constexpr std::uint8_t OP_SEND2E = 0x37;
constexpr std::uint8_t OP_BR = 0x38;

[[noreturn]] void fail(const std::string& message) {
  std::cerr << "FAIL: " << message << '\n';
  std::exit(1);
}

void expect(bool condition, const std::string& message) {
  if (!condition) fail(message);
}

std::uint64_t word(std::uint8_t tag, std::uint32_t data) {
  return (std::uint64_t{tag} << 32) | data;
}
std::uint64_t integer(std::uint32_t v) { return word(TAG_INT, v); }
std::uint64_t boolean(bool v) { return word(TAG_BOOL, v ? 1u : 0u); }
std::uint64_t address(bool reloc, bool invalid, std::uint32_t base,
                      std::uint16_t length) {
  const std::uint32_t d = (std::uint32_t{reloc} << 31)
                        | (std::uint32_t{invalid} << 30)
                        | ((base & 0xfffffu) << 10) | (length & 0x3ffu);
  return word(TAG_ADDR, d);
}
std::uint64_t message(bool unchecked, bool fault, std::uint32_t handler,
                      std::uint16_t length) {
  const std::uint32_t d = (std::uint32_t{unchecked} << 31)
                        | (std::uint32_t{fault} << 30)
                        | ((handler & 0xfffffu) << 10) | (length & 0x3ffu);
  return word(TAG_MSG, d);
}
std::uint32_t insn(std::uint8_t opcode, std::uint8_t op2,
                   std::uint8_t op1, std::uint8_t op0) {
  return (std::uint32_t{opcode & 0x3fu} << 11) | (std::uint32_t{op2 & 3u} << 9)
       | (std::uint32_t{op1 & 3u} << 7) | (op0 & 0x7fu);
}
std::uint64_t pair(std::uint32_t hi, std::uint32_t lo = 0) {
  return (std::uint64_t{3} << 34) | (std::uint64_t{hi & 0x1ffffu} << 17)
       | std::uint64_t{lo & 0x1ffffu};
}
std::uint8_t op_r(unsigned n) { return static_cast<std::uint8_t>(n & 3u); }
std::uint8_t op_mem_i(unsigned off, unsigned a) {
  return static_cast<std::uint8_t>(0x40u | ((off & 0xfu) << 2) | (a & 3u));
}
std::uint8_t op_imm5(int v) {
  return static_cast<std::uint8_t>(0x20u | (v & 0x1f));
}
std::uint8_t regop(bool bg, bool prio, std::uint8_t num) {
  return static_cast<std::uint8_t>((std::uint8_t{bg} << 6)
                                   | (std::uint8_t{prio} << 5) | (num & 0x1fu));
}

std::uint64_t wideBits(const WData* words, int lowBit, int width) {
  std::uint64_t result = 0;
  for (int bit = 0; bit < width; ++bit) {
    const int src = lowBit + bit;
    if ((words[src / 32] >> (src % 32)) & 1u) {
      result |= std::uint64_t{1} << bit;
    }
  }
  return result;
}

void setWideBits(WData* words, int lowBit, int width, std::uint64_t value) {
  for (int bit = 0; bit < width; ++bit) {
    const int dst = lowBit + bit;
    const WData mask = WData{1} << (dst % 32);
    if ((value >> bit) & 1u) {
      words[dst / 32] |= mask;
    } else {
      words[dst / 32] &= ~mask;
    }
  }
}

struct PendingAw {
  std::uint16_t id;
  std::uint64_t addr;
};

struct PendingW {
  std::array<std::uint64_t, 8> lanes;
  std::uint64_t strb;
};

struct PendingB {
  std::uint16_t id;
  unsigned delay;
};

struct PendingR {
  std::uint16_t id;
  std::array<std::uint64_t, 8> lanes;
  unsigned delay;
};

class HostPcimModel {
 public:
  explicit HostPcimModel(std::uint32_t seed) : rng_(seed) {}

  void writeWord(unsigned node, std::uint32_t wordAddr, std::uint64_t val) {
    ram_[(std::uint64_t{node} << 20) | (wordAddr & 0xfffffu)] = val & kWordMask;
  }

  std::uint64_t readWord(unsigned node, std::uint32_t wordAddr) const {
    const auto it = ram_.find((std::uint64_t{node} << 20) | (wordAddr & 0xfffffu));
    return it == ram_.end() ? 0ull : it->second;
  }

  void setHoldResponses(bool hold) { holdResponses_ = hold; }

  bool hasInFlight() const {
    return !awQueue_.empty() || !wQueue_.empty()
        || !bQueue_.empty() || !rQueue_.empty()
        || activeB_ || activeR_;
  }

  std::uint64_t writeCount() const { return writeCount_; }
  std::uint64_t readCount() const { return readCount_; }

  void driveBeforeEdge(Top& top) {
    // Randomize ready signals (still ensuring forward progress).
    top.pcim_awready = (rng_() % 3 != 0) ? 1 : 0;
    top.pcim_wready = (rng_() % 3 != 0) ? 1 : 0;
    top.pcim_arready = (rng_() % 3 != 0) ? 1 : 0;

    if (!activeB_ && !holdResponses_) {
      for (std::size_t i = 0; i < bQueue_.size(); ++i) {
        if (bQueue_[i].delay == 0) {
          currentB_ = bQueue_[i];
          bQueue_.erase(bQueue_.begin() + static_cast<std::ptrdiff_t>(i));
          activeB_ = true;
          break;
        }
      }
    }
    if (!activeR_ && !holdResponses_) {
      for (std::size_t i = 0; i < rQueue_.size(); ++i) {
        if (rQueue_[i].delay == 0) {
          currentR_ = rQueue_[i];
          rQueue_.erase(rQueue_.begin() + static_cast<std::ptrdiff_t>(i));
          activeR_ = true;
          break;
        }
      }
    }

    top.pcim_bvalid = activeB_ ? 1 : 0;
    top.pcim_bid = activeB_ ? currentB_.id : 0;
    top.pcim_bresp = 0;

    top.pcim_rvalid = activeR_ ? 1 : 0;
    top.pcim_rid = activeR_ ? currentR_.id : 0;
    top.pcim_rresp = 0;
    top.pcim_rlast = 1;
    for (int i = 0; i < 16; ++i) top.pcim_rdata[i] = 0;
    if (activeR_) {
      for (int lane = 0; lane < 8; ++lane) {
        setWideBits(top.pcim_rdata, lane * 64, 36, currentR_.lanes[lane]);
      }
    }
  }

  void sampleAtEdge(const Top& top) {
    for (auto& b : bQueue_) if (b.delay > 0) --b.delay;
    for (auto& r : rQueue_) if (r.delay > 0) --r.delay;

    if (activeB_ && top.pcim_bready) activeB_ = false;
    if (activeR_ && top.pcim_rready) activeR_ = false;

    if (top.pcim_awvalid && top.pcim_awready) {
      awQueue_.push_back(PendingAw{top.pcim_awid, top.pcim_awaddr});
    }
    if (top.pcim_wvalid && top.pcim_wready) {
      PendingW w{};
      w.strb = top.pcim_wstrb;
      for (int lane = 0; lane < 8; ++lane) {
        w.lanes[lane] = wideBits(top.pcim_wdata, lane * 64, 36);
      }
      wQueue_.push_back(w);
    }
    while (!awQueue_.empty() && !wQueue_.empty()) {
      const PendingAw aw = awQueue_.front();
      const PendingW w = wQueue_.front();
      awQueue_.pop_front();
      wQueue_.pop_front();
      applyWrite(aw.addr, w);
      ++writeCount_;
      bQueue_.push_back(PendingB{aw.id, static_cast<unsigned>(rng_() % 4)});
    }
    if (top.pcim_arvalid && top.pcim_arready) {
      PendingR r{};
      r.id = top.pcim_arid;
      r.delay = static_cast<unsigned>(rng_() % 4);
      readBeat(top.pcim_araddr, r.lanes);
      ++readCount_;
      rQueue_.push_back(r);
    }
  }

 private:
  void decodeBeat(std::uint64_t byteAddr, unsigned& node,
                  std::uint32_t& baseWord) const {
    expect(byteAddr >= kHostMemoryBase, "PCIM address below host_memory_base");
    const std::uint64_t offset = byteAddr - kHostMemoryBase;
    expect((offset & 0x3full) == 0, "PCIM address not 64-byte aligned");
    node = static_cast<unsigned>(offset >> 23);
    expect(node < 2, "PCIM node out of 2-node range");
    baseWord = static_cast<std::uint32_t>((offset & ((1ull << 23) - 1)) >> 3);
  }

  void applyWrite(std::uint64_t byteAddr, const PendingW& w) {
    unsigned node = 0;
    std::uint32_t baseWord = 0;
    decodeBeat(byteAddr, node, baseWord);
    for (int lane = 0; lane < 8; ++lane) {
      if (((w.strb >> (lane * 8)) & 0xffu) == 0xffu) {
        writeWord(node, baseWord + static_cast<std::uint32_t>(lane), w.lanes[lane]);
      }
    }
  }

  void readBeat(std::uint64_t byteAddr, std::array<std::uint64_t, 8>& out) const {
    unsigned node = 0;
    std::uint32_t baseWord = 0;
    decodeBeat(byteAddr, node, baseWord);
    for (int lane = 0; lane < 8; ++lane) {
      out[lane] = readWord(node, baseWord + static_cast<std::uint32_t>(lane));
    }
  }

  std::mt19937 rng_;
  std::unordered_map<std::uint64_t, std::uint64_t> ram_;
  std::deque<PendingAw> awQueue_;
  std::deque<PendingW> wQueue_;
  std::vector<PendingB> bQueue_;
  std::vector<PendingR> rQueue_;
  bool activeB_ = false;
  PendingB currentB_{};
  bool activeR_ = false;
  PendingR currentR_{};
  bool holdResponses_ = false;
  std::uint64_t writeCount_ = 0;
  std::uint64_t readCount_ = 0;
};

void stepCycle(Top& top, HostPcimModel& host) {
  host.driveBeforeEdge(top);
  top.clk = 0;
  top.eval();
  host.sampleAtEdge(top);
  top.clk = 1;
  top.eval();
}

void oclWrite(Top& top, HostPcimModel& host, std::uint32_t addr,
              std::uint32_t data) {
  top.ocl_awaddr = addr;
  top.ocl_awvalid = 1;
  top.ocl_wdata = data;
  top.ocl_wstrb = 0xf;
  top.ocl_wvalid = 1;
  top.ocl_bready = 1;
  bool awDone = false;
  bool wDone = false;
  for (int guard = 0; guard < 16 && !(awDone && wDone); ++guard) {
    top.eval();
    if (top.ocl_awvalid && top.ocl_awready) awDone = true;
    if (top.ocl_wvalid && top.ocl_wready) wDone = true;
    stepCycle(top, host);
    if (awDone) top.ocl_awvalid = 0;
    if (wDone) top.ocl_wvalid = 0;
  }
  expect(awDone && wDone, "OCL write AW/W timeout");
  for (int guard = 0; guard < 16; ++guard) {
    if (top.ocl_bvalid) {
      expect(top.ocl_bresp == 0, "OCL write returned error");
      stepCycle(top, host);
      top.ocl_bready = 0;
      return;
    }
    stepCycle(top, host);
  }
  fail("OCL write B timeout");
}

std::uint32_t oclRead(Top& top, HostPcimModel& host, std::uint32_t addr) {
  top.ocl_araddr = addr;
  top.ocl_arvalid = 1;
  top.ocl_rready = 1;
  bool arDone = false;
  for (int guard = 0; guard < 16 && !arDone; ++guard) {
    top.eval();
    if (top.ocl_arvalid && top.ocl_arready) arDone = true;
    stepCycle(top, host);
    if (arDone) top.ocl_arvalid = 0;
  }
  expect(arDone, "OCL read AR timeout");
  for (int guard = 0; guard < 16; ++guard) {
    if (top.ocl_rvalid) {
      expect(top.ocl_rresp == 0, "OCL read returned error");
      const std::uint32_t val = top.ocl_rdata;
      stepCycle(top, host);
      top.ocl_rready = 0;
      return val;
    }
    stepCycle(top, host);
  }
  fail("OCL read R timeout");
}

void loadTwoNodeProgram(HostPcimModel& host) {
  auto putInsn = [&](unsigned node, std::uint32_t loc, std::uint32_t enc) {
    host.writeWord(node, loc, pair(enc, insn(OP_NOP, 0, 0, 0)));
  };
  auto loadCommon = [&](unsigned node, std::uint16_t nnr) {
    std::uint32_t pc = 0x1000;
    host.writeWord(node, pc++, integer(nnr));
    putInsn(node, pc++, insn(OP_WRITER, 0, 0, regop(false, false, 0x14)));
    host.writeWord(node, pc++, address(false, false, 0x200, 0x03f));
    putInsn(node, pc++, insn(OP_WRITER, 0, 0, regop(false, false, 0x10)));
    host.writeWord(node, pc++, address(false, false, 0x200, 0));
    putInsn(node, pc++, insn(OP_WRITER, 0, 0, regop(false, false, 0x11)));
    host.writeWord(node, pc++, address(false, false, 0x240, 0x03f));
    putInsn(node, pc++, insn(OP_WRITER, 0, 0, regop(false, true, 0x10)));
    host.writeWord(node, pc++, address(false, false, 0x240, 0));
    putInsn(node, pc++, insn(OP_WRITER, 0, 0, regop(false, true, 0x11)));
    host.writeWord(node, pc++, address(false, false, 0x400, 0x010));
    putInsn(node, pc++, insn(OP_WRITER, 0, 0, regop(true, true, 0x05)));
    host.writeWord(node, pc++, boolean(false));
    putInsn(node, pc++, insn(OP_WRITER, 0, 0, regop(false, false, 0x1c)));
    putInsn(node, pc++, insn(OP_WRITER, 0, 0, regop(false, false, 0x1a)));
    return pc;
  };

  std::uint32_t pc = loadCommon(0, 0);
  host.writeWord(0, pc++, integer(7));
  putInsn(0, pc++, insn(OP_READ, 1, 0, op_r(0)));
  host.writeWord(0, pc++, integer(5));
  putInsn(0, pc++, insn(OP_ADD, 2, 1, op_r(0)));
  host.writeWord(0, pc++, address(false, false, 0x400, 0x010));
  putInsn(0, pc++, insn(OP_WRITER, 0, 0, regop(false, false, 0x05)));
  putInsn(0, pc++, insn(OP_WRITE, 0, 2, op_mem_i(0, 1)));
  host.writeWord(0, pc++, integer(1));
  putInsn(0, pc++, insn(OP_SEND, 1, 0, op_r(0)));
  host.writeWord(0, pc++, message(false, false, 0x1100, 2));
  putInsn(0, pc++, insn(OP_READ, 1, 0, op_r(0)));
  host.writeWord(0, pc++, integer(42));
  putInsn(0, pc++, insn(OP_READ, 2, 0, op_r(0)));
  putInsn(0, pc++, insn(OP_SEND2E, 1, 2, op_r(1)));
  putInsn(0, pc, insn(OP_BR, 3, 0, op_imm5(-1)));

  pc = loadCommon(1, 1);
  putInsn(1, pc, insn(OP_BR, 3, 0, op_imm5(-1)));
  pc = 0x1100;
  putInsn(1, pc++, insn(OP_READ, 0, 0, op_mem_i(1, 3)));
  putInsn(1, pc++, insn(OP_WRITE, 0, 0, op_mem_i(2, 1)));
  putInsn(1, pc, insn(OP_SUSPEND, 0, 0, 0));
}

}  // namespace

int main(int argc, char** argv) {
  Verilated::commandArgs(argc, argv);
  Top top;
  top.ocl_awaddr = 0;
  top.ocl_awvalid = 0;
  top.ocl_wdata = 0;
  top.ocl_wstrb = 0;
  top.ocl_wvalid = 0;
  top.ocl_bready = 0;
  top.ocl_araddr = 0;
  top.ocl_arvalid = 0;
  top.ocl_rready = 0;
  top.pcim_awready = 0;
  top.pcim_wready = 0;
  top.pcim_bid = 0;
  top.pcim_bresp = 0;
  top.pcim_bvalid = 0;
  top.pcim_arready = 0;
  top.pcim_rid = 0;
  top.pcim_rresp = 0;
  top.pcim_rlast = 1;
  top.pcim_rvalid = 0;
  for (int i = 0; i < 16; ++i) top.pcim_rdata[i] = 0;

  HostPcimModel host(0x5a17f2u);
  loadTwoNodeProgram(host);

  top.reset = 1;
  for (int i = 0; i < 4; ++i) stepCycle(top, host);
  top.reset = 0;

  // Program host_memory_base and start execution via OCL.
  oclWrite(top, host, REG_MEMORY_BASE_LOW,
           static_cast<std::uint32_t>(kHostMemoryBase & 0xffff'ffffu));
  oclWrite(top, host, REG_MEMORY_BASE_HIGH,
           static_cast<std::uint32_t>(kHostMemoryBase >> 32));
  oclWrite(top, host, REG_CONTROL, 1);

  bool completed = false;
  for (int cycle = 0; cycle < 20000; ++cycle) {
    stepCycle(top, host);
    expect(!top.any_catastrophe, "catastrophe during first F2 core run");
    if (host.readWord(0, 0x400) == integer(12)
        && host.readWord(1, 0x402) == integer(42)) {
      completed = true;
      break;
    }
  }
  expect(completed, "2-node program did not complete over OCL + PCIM");

  const std::uint32_t status = oclRead(top, host, REG_STATUS);
  expect((status & 0x1cu) == 0, "unexpected memory error or catastrophe in STATUS");
  oclWrite(top, host, REG_DEBUG_NODE, 0);
  // Allow 1 cycle for registered debug mux stage to reflect debug_node=0.
  stepCycle(top, host);
  const std::uint32_t ret0Lo = oclRead(top, host, REG_RETIRED_LOW);
  const std::uint32_t ret0Hi = oclRead(top, host, REG_RETIRED_HIGH);
  expect((std::uint64_t{ret0Hi} << 32 | ret0Lo) > 0, "node 0 retired count > 0");

  // Now test soft_reset WHILE PCIM is busy!
  // Hold PCIM B/R responses until memory_busy is asserted.
  host.setHoldResponses(true);
  bool sawBusy = false;
  for (int cycle = 0; cycle < 500; ++cycle) {
    stepCycle(top, host);
    if (top.memory_busy) {
      sawBusy = true;
      break;
    }
  }
  expect(sawBusy, "PCIM never became busy while responses were held");

  // Issue soft_reset via OCL REG_CONTROL = 2 while memory_busy == 1.
  oclWrite(top, host, REG_CONTROL, 0x2);
  expect((oclRead(top, host, REG_CONTROL) & 0x2u) != 0,
         "soft_reset must remain active while PCIM is busy");
  expect((oclRead(top, host, REG_STATUS) & 0x02u) != 0,
         "memory_busy must remain set while responses are held");

  // Step several cycles while responses are still held; soft_reset must stay high.
  for (int i = 0; i < 16; ++i) stepCycle(top, host);
  expect((oclRead(top, host, REG_CONTROL) & 0x2u) != 0,
         "soft_reset cleared prematurely before PCIM drained");

  // Release held PCIM responses; PCIM must drain cleanly and clear soft_reset!
  host.setHoldResponses(false);
  bool drained = false;
  for (int i = 0; i < 200; ++i) {
    stepCycle(top, host);
    if (!top.memory_busy && (oclRead(top, host, REG_CONTROL) & 0x2u) == 0) {
      drained = true;
      break;
    }
  }
  expect(drained, "PCIM did not drain and clear soft_reset");
  expect(!host.hasInFlight(), "host model still had orphan PCIM transactions");

  // Verify mesh actually reset (retired == 0) and can re-run cleanly from scratch!
  stepCycle(top, host);
  expect(oclRead(top, host, REG_RETIRED_LOW) == 0,
         "node 0 retired count was not cleared by soft_reset");
  host.writeWord(0, 0x400, 0);
  host.writeWord(1, 0x402, 0);
  oclWrite(top, host, REG_CONTROL, 1);

  bool completedSecond = false;
  for (int cycle = 0; cycle < 20000; ++cycle) {
    stepCycle(top, host);
    expect(!top.any_catastrophe, "catastrophe during post-soft_reset run");
    if (host.readWord(0, 0x400) == integer(12)
        && host.readWord(1, 0x402) == integer(42)) {
      completedSecond = true;
      break;
    }
  }
  expect(completedSecond, "2-node program did not re-run cleanly after soft_reset");

  top.final();
  std::cout << "PASS: AWS F2 core end-to-end 2-node execution via OCL + PCIM "
               "(writes=" << host.writeCount()
            << ", reads=" << host.readCount()
            << ") and busy-PCIM soft_reset drain/restart\n";
  return 0;
}

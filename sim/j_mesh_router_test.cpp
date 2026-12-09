#include "Vj_mesh_router.h"
#include "verilated.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr int kPorts = 7;
constexpr int kVcs = 2;

constexpr int kPortLocal = 0;
constexpr int kPortXNeg = 1;
constexpr int kPortXPos = 2;
constexpr int kPortYNeg = 3;
constexpr int kPortYPos = 4;
constexpr int kPortZNeg = 5;
constexpr int kPortZPos = 6;

constexpr std::uint32_t kDimX = 0;
constexpr std::uint32_t kDimY = 1;
constexpr std::uint32_t kDimZ = 2;

// Must match -GX_COORD=2 -GY_COORD=3 -GZ_COORD=4 in sim/BUILD.bazel.
constexpr std::uint32_t kRouterX = 2;
constexpr std::uint32_t kRouterY = 3;
constexpr std::uint32_t kRouterZ = 4;

struct Flit {
  std::uint32_t data;
  bool tail;
};

[[noreturn]] void fail(const std::string& msg) {
  std::cerr << "J_MESH_ROUTER TEST FAIL: " << msg << '\n';
  std::exit(1);
}

std::uint32_t makeHeader(std::uint32_t dim, std::uint32_t coord) {
  return (1u << 17) | ((dim & 3u) << 15) | (coord & 0x3fu);
}

std::uint32_t makeData(std::uint32_t payload) { return payload & 0x1ffffu; }

int laneIndex(int port, int vc) { return port * kVcs + vc; }

class RouterHarness {
 public:
  RouterHarness() : dut_{std::make_unique<Vj_mesh_router>(&context_)} {
    reset();
  }

  void reset() {
    dut_->clk = 0;
    dut_->reset = 1;
    dut_->in_valid = 0;
    dut_->in_tail = 0;
    dut_->out_ready = 0x3fffu;  // All 14 (port, vc) outputs ready.
    for (int i = 0; i < 8; ++i) dut_->in_flit[i] = 0;
    for (int i = 0; i < 3; ++i) tick();
    dut_->reset = 0;
    dut_->eval();
  }

  void eval() { dut_->eval(); }

  void tick() {
    dut_->clk = 0;
    dut_->eval();
    context_.timeInc(1);
    dut_->clk = 1;
    dut_->eval();
    context_.timeInc(1);
    dut_->clk = 0;
    dut_->eval();
  }

  void setInValid(int port, int vc, bool v) {
    setBit(dut_->in_valid, port, vc, v);
  }
  void setInTail(int port, int vc, bool v) {
    setBit(dut_->in_tail, port, vc, v);
  }
  void setOutReady(int port, int vc, bool v) {
    setBit(dut_->out_ready, port, vc, v);
  }
  void setAllOutReady(bool v) { dut_->out_ready = v ? 0x3fffu : 0u; }
  void clearAllInputs() {
    dut_->in_valid = 0;
    dut_->in_tail = 0;
    for (int i = 0; i < 8; ++i) dut_->in_flit[i] = 0;
  }

  bool inReady(int port, int vc) const {
    return getBit(dut_->in_ready, port, vc);
  }
  bool outValid(int port, int vc) const {
    return getBit(dut_->out_valid, port, vc);
  }
  bool outTail(int port, int vc) const {
    return getBit(dut_->out_tail, port, vc);
  }

  void setInFlit(int port, int vc, std::uint32_t flit) {
    const int bitPos = laneIndex(port, vc) * 18;
    const int wordIdx = bitPos / 32;
    const int shift = bitPos % 32;
    const std::uint32_t val = flit & 0x3ffffu;
    if (shift <= 14) {
      dut_->in_flit[wordIdx] =
          (dut_->in_flit[wordIdx] & ~(0x3ffffu << shift)) | (val << shift);
    } else {
      const int loBits = 32 - shift;
      const std::uint32_t loMask = (std::uint32_t{1} << loBits) - 1u;
      const int hiBits = 18 - loBits;
      const std::uint32_t hiMask = (std::uint32_t{1} << hiBits) - 1u;
      dut_->in_flit[wordIdx] =
          (dut_->in_flit[wordIdx] & ~(loMask << shift)) |
          ((val & loMask) << shift);
      dut_->in_flit[wordIdx + 1] =
          (dut_->in_flit[wordIdx + 1] & ~hiMask) | (val >> loBits);
    }
  }

  std::uint32_t outFlit(int port, int vc) const {
    const int bitPos = laneIndex(port, vc) * 18;
    const int wordIdx = bitPos / 32;
    const int shift = bitPos % 32;
    if (shift <= 14) {
      return (dut_->out_flit[wordIdx] >> shift) & 0x3ffffu;
    }
    const int loBits = 32 - shift;
    const std::uint32_t lo = dut_->out_flit[wordIdx] >> shift;
    const std::uint32_t hi =
        dut_->out_flit[wordIdx + 1] & ((std::uint32_t{1} << (18 - loBits)) - 1u);
    return (hi << loBits) | lo;
  }

 private:
  static void setBit(SData& field, int port, int vc, bool v) {
    const SData mask = static_cast<SData>(1u << laneIndex(port, vc));
    if (v) {
      field |= mask;
    } else {
      field &= ~mask;
    }
  }

  static bool getBit(SData field, int port, int vc) {
    return ((field >> laneIndex(port, vc)) & 1u) != 0;
  }

  VerilatedContext context_;
  std::unique_ptr<Vj_mesh_router> dut_;
};

void expectPacketEqual(const std::vector<Flit>& got,
                       const std::vector<Flit>& expected,
                       const std::string& label) {
  if (got.size() != expected.size()) {
    fail(label + ": expected " + std::to_string(expected.size()) +
         " flits, got " + std::to_string(got.size()));
  }
  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (got[i].data != expected[i].data || got[i].tail != expected[i].tail) {
      fail(label + ": flit " + std::to_string(i) + " mismatch (expected data=" +
           std::to_string(expected[i].data) + " tail=" +
           std::to_string(expected[i].tail) + ", got data=" +
           std::to_string(got[i].data) + " tail=" +
           std::to_string(got[i].tail) + ")");
    }
  }
}

// (a) VC1 held backpressured (out_ready[o][1] == 0) NEVER blocks VC0.
void testVcIndependence() {
  RouterHarness h;
  h.setAllOutReady(true);
  h.setOutReady(kPortXPos, 1, false);  // Hold VC1 backpressured on X_POS.

  const std::vector<Flit> vc1Pkt = {
      {makeHeader(kDimX, 5), false},
      {makeData(0x11101), false},
      {makeData(0x11102), true},
  };
  std::size_t vc1Idx = 0;

  // Fill LOCAL VC1's 2-entry elastic buffer until in_ready[LOCAL][1] drops.
  for (int cyc = 0; cyc < 4 && vc1Idx < vc1Pkt.size(); ++cyc) {
    h.setInValid(kPortLocal, 1, true);
    h.setInFlit(kPortLocal, 1, vc1Pkt[vc1Idx].data);
    h.setInTail(kPortLocal, 1, vc1Pkt[vc1Idx].tail);
    h.eval();
    if (h.inReady(kPortLocal, 1)) ++vc1Idx;
    h.tick();
  }
  if (vc1Idx != 2 || h.inReady(kPortLocal, 1) || !h.outValid(kPortXPos, 1)) {
    fail("VC1 did not saturate its 2-entry buffer and assert stalled out_valid");
  }

  // Keep driving the 3rd VC1 flit (stalled) while sending TWO VC0 packets to the
  // exact same output port X_POS: one from LOCAL (same input port!) and one from X_NEG.
  const std::vector<Flit> vc0LocalPkt = {
      {makeHeader(kDimX, 5), false},
      {makeData(0x0a001), false},
      {makeData(0x0a002), false},
      {makeData(0x0a003), true},
  };
  const std::vector<Flit> vc0XNegPkt = {
      {makeHeader(kDimX, 6), false},
      {makeData(0x0b001), false},
      {makeData(0x0b002), true},
  };

  std::vector<Flit> rxVc0;
  std::size_t idx0 = 0;
  std::size_t idx1 = 0;
  for (int cyc = 0; cyc < 32; ++cyc) {
    // Keep VC1 stalled request asserted.
    h.setInValid(kPortLocal, 1, true);
    h.setInFlit(kPortLocal, 1, vc1Pkt[vc1Idx].data);
    h.setInTail(kPortLocal, 1, vc1Pkt[vc1Idx].tail);

    // Feed LOCAL VC0 first, then X_NEG VC0.
    if (idx0 < vc0LocalPkt.size()) {
      h.setInValid(kPortLocal, 0, true);
      h.setInFlit(kPortLocal, 0, vc0LocalPkt[idx0].data);
      h.setInTail(kPortLocal, 0, vc0LocalPkt[idx0].tail);
    } else {
      h.setInValid(kPortLocal, 0, false);
    }
    if (idx0 >= vc0LocalPkt.size() && idx1 < vc0XNegPkt.size()) {
      h.setInValid(kPortXNeg, 0, true);
      h.setInFlit(kPortXNeg, 0, vc0XNegPkt[idx1].data);
      h.setInTail(kPortXNeg, 0, vc0XNegPkt[idx1].tail);
    } else {
      h.setInValid(kPortXNeg, 0, false);
    }

    h.eval();
    if (h.inReady(kPortLocal, 1)) {
      fail("VC1 unexpectedly accepted a flit while out_ready[X_POS][1] == 0");
    }
    if (!h.outValid(kPortXPos, 1)) {
      fail("VC1 dropped out_valid while backpressured");
    }
    if (idx0 < vc0LocalPkt.size()) {
      if (!h.inReady(kPortLocal, 0)) fail("VC0 on LOCAL stalled by VC1");
      ++idx0;
    } else if (idx1 < vc0XNegPkt.size()) {
      if (!h.inReady(kPortXNeg, 0)) fail("VC0 on X_NEG stalled by VC1");
      ++idx1;
    }
    if (h.outValid(kPortXPos, 0)) {
      rxVc0.push_back({h.outFlit(kPortXPos, 0), h.outTail(kPortXPos, 0)});
    }
    h.tick();
    if (rxVc0.size() == vc0LocalPkt.size() + vc0XNegPkt.size()) break;
  }

  std::vector<Flit> expVc0 = vc0LocalPkt;
  expVc0.insert(expVc0.end(), vc0XNegPkt.begin(), vc0XNegPkt.end());
  expectPacketEqual(rxVc0, expVc0, "VC0 while VC1 backpressured on X_POS");

  // Release VC1 backpressure and verify the entire VC1 packet drains intact.
  h.setInValid(kPortLocal, 0, false);
  h.setInValid(kPortXNeg, 0, false);
  h.setOutReady(kPortXPos, 1, true);
  std::vector<Flit> rxVc1;
  for (int cyc = 0; cyc < 16; ++cyc) {
    if (vc1Idx < vc1Pkt.size()) {
      h.setInValid(kPortLocal, 1, true);
      h.setInFlit(kPortLocal, 1, vc1Pkt[vc1Idx].data);
      h.setInTail(kPortLocal, 1, vc1Pkt[vc1Idx].tail);
    } else {
      h.setInValid(kPortLocal, 1, false);
    }
    h.eval();
    if (vc1Idx < vc1Pkt.size() && h.inReady(kPortLocal, 1)) ++vc1Idx;
    if (h.outValid(kPortXPos, 1)) {
      rxVc1.push_back({h.outFlit(kPortXPos, 1), h.outTail(kPortXPos, 1)});
    }
    h.tick();
    if (rxVc1.size() == vc1Pkt.size()) break;
  }
  expectPacketEqual(rxVc1, vc1Pkt, "VC1 drain after releasing backpressure");

  // Also verify VC independence on J_PORT_LOCAL (e.g. Z_NEG VC1 stalled -> Z_NEG VC0 passes).
  h.reset();
  h.setOutReady(kPortLocal, 1, false);
  const std::vector<Flit> zVc1 = {{makeData(0x15501), false}, {makeData(0x15502), true}};
  const std::vector<Flit> zVc0 = {{makeData(0x05501), false}, {makeData(0x05502), true}};
  for (int i = 0; i < 2; ++i) {
    h.setInValid(kPortZNeg, 1, true);
    h.setInFlit(kPortZNeg, 1, zVc1[i].data);
    h.setInTail(kPortZNeg, 1, zVc1[i].tail);
    h.eval();
    h.tick();
  }
  h.setInValid(kPortZNeg, 1, false);
  if (h.inReady(kPortZNeg, 1) || !h.outValid(kPortLocal, 1)) {
    fail("Z_NEG VC1 did not stall on LOCAL output");
  }
  std::vector<Flit> rxLocalVc0;
  std::size_t z0Idx = 0;
  for (int cyc = 0; cyc < 12; ++cyc) {
    if (z0Idx < zVc0.size()) {
      h.setInValid(kPortZNeg, 0, true);
      h.setInFlit(kPortZNeg, 0, zVc0[z0Idx].data);
      h.setInTail(kPortZNeg, 0, zVc0[z0Idx].tail);
    } else {
      h.setInValid(kPortZNeg, 0, false);
    }
    h.eval();
    if (z0Idx < zVc0.size() && h.inReady(kPortZNeg, 0)) ++z0Idx;
    if (h.outValid(kPortLocal, 0)) {
      rxLocalVc0.push_back({h.outFlit(kPortLocal, 0), h.outTail(kPortLocal, 0)});
    }
    h.tick();
    if (rxLocalVc0.size() == zVc0.size()) break;
  }
  expectPacketEqual(rxLocalVc0, zVc0, "VC0 on LOCAL while VC1 backpressured");
}

// (b) Round-robin arbitration fairness across contending input ports (Y/Z not starved).
void testRoundRobinFairness() {
  RouterHarness h;
  const std::array<int, 4> contenders = {kPortLocal, kPortXNeg, kPortYNeg, kPortZNeg};
  constexpr int kPktsPerPort = 8;

  std::array<std::deque<Flit>, kPorts> txQueues;
  for (int port : contenders) {
    for (int p = 0; p < kPktsPerPort; ++p) {
      const std::uint32_t tag = (static_cast<std::uint32_t>(port) << 12) |
                                (static_cast<std::uint32_t>(p) << 4);
      txQueues[port].push_back({makeData(tag | 0x1u), false});
      txQueues[port].push_back({makeData(tag | 0x2u), true});
    }
  }

  // Pre-load 1 flit into all 4 contending ports simultaneously with output held off
  // for 1 cycle so all 4 heads contend from cycle 0 of arbitration.
  h.setOutReady(kPortLocal, 0, false);
  for (int port : contenders) {
    h.setInValid(port, 0, true);
    h.setInFlit(port, 0, txQueues[port].front().data);
    h.setInTail(port, 0, txQueues[port].front().tail);
  }
  h.eval();
  for (int port : contenders) {
    if (!h.inReady(port, 0)) fail("fairness pre-load not ready");
    txQueues[port].pop_front();
  }
  h.tick();

  // Release output and continuously feed all 4 contending ports.
  h.setOutReady(kPortLocal, 0, true);
  std::vector<int> winOrder;
  std::array<int, kPorts> completedPerPort{};
  int activePort = -1;
  int expectedSeq[kPorts]{};

  for (int cyc = 0; cyc < 512; ++cyc) {
    for (int port : contenders) {
      if (!txQueues[port].empty()) {
        h.setInValid(port, 0, true);
        h.setInFlit(port, 0, txQueues[port].front().data);
        h.setInTail(port, 0, txQueues[port].front().tail);
      } else {
        h.setInValid(port, 0, false);
      }
    }
    h.eval();
    for (int port : contenders) {
      if (!txQueues[port].empty() && h.inReady(port, 0)) {
        txQueues[port].pop_front();
      }
    }
    if (h.outValid(kPortLocal, 0)) {
      const std::uint32_t flit = h.outFlit(kPortLocal, 0);
      const bool tail = h.outTail(kPortLocal, 0);
      const int srcPort = static_cast<int>((flit >> 12) & 0x7u);
      const int seq = static_cast<int>((flit >> 4) & 0xffu);
      const int flitKind = static_cast<int>(flit & 0xfu);
      if (!tail) {
        if (activePort != -1 || flitKind != 1) {
          fail("wormhole interleaving violation on head flit");
        }
        activePort = srcPort;
        if (seq != expectedSeq[srcPort]) fail("out-of-order packet on port");
        winOrder.push_back(srcPort);
      } else {
        if (activePort != srcPort || flitKind != 2 || seq != expectedSeq[srcPort]) {
          fail("wormhole interleaving violation on tail flit");
        }
        activePort = -1;
        ++expectedSeq[srcPort];
        ++completedPerPort[srcPort];
      }
    }
    h.tick();
    if (winOrder.size() == contenders.size() * kPktsPerPort && activePort == -1) {
      break;
    }
  }

  for (int port : contenders) {
    if (completedPerPort[port] != kPktsPerPort) {
      fail("port " + std::to_string(port) + " completed " +
           std::to_string(completedPerPort[port]) + " packets, expected " +
           std::to_string(kPktsPerPort));
    }
  }
  // Verify strict round-robin order 0 -> 1 -> 3 -> 5 across all 8 rounds.
  for (std::size_t i = 0; i < winOrder.size(); ++i) {
    const int expectedPort = contenders[i % contenders.size()];
    if (winOrder[i] != expectedPort) {
      fail("round-robin order violated at grant " + std::to_string(i) +
           ": expected port " + std::to_string(expectedPort) + ", got " +
           std::to_string(winOrder[i]));
    }
  }

  // Also test contention on mesh port Z_POS from X_NEG, Y_NEG, Z_NEG with header stripping.
  h.reset();
  const std::array<int, 3> zContenders = {kPortXNeg, kPortYNeg, kPortZNeg};
  constexpr int kZPkts = 4;
  std::array<std::deque<Flit>, kPorts> zQueues;
  for (int p = 0; p < kZPkts; ++p) {
    // X_NEG strips X=2 and Y=3, then routes Z=6 -> Z_POS.
    zQueues[kPortXNeg].push_back({makeHeader(kDimX, kRouterX), false});
    zQueues[kPortXNeg].push_back({makeHeader(kDimY, kRouterY), false});
    zQueues[kPortXNeg].push_back({makeHeader(kDimZ, 6), false});
    zQueues[kPortXNeg].push_back({makeData((1u << 12) | static_cast<std::uint32_t>(p)), true});
    // Y_NEG strips Y=3, then routes Z=6 -> Z_POS.
    zQueues[kPortYNeg].push_back({makeHeader(kDimY, kRouterY), false});
    zQueues[kPortYNeg].push_back({makeHeader(kDimZ, 6), false});
    zQueues[kPortYNeg].push_back({makeData((3u << 12) | static_cast<std::uint32_t>(p)), true});
    // Z_NEG routes Z=6 -> Z_POS directly.
    zQueues[kPortZNeg].push_back({makeHeader(kDimZ, 6), false});
    zQueues[kPortZNeg].push_back({makeData((5u << 12) | static_cast<std::uint32_t>(p)), true});
  }

  std::array<int, kPorts> zCompleted{};
  bool expectHeader = true;
  for (int cyc = 0; cyc < 256; ++cyc) {
    for (int port : zContenders) {
      if (!zQueues[port].empty()) {
        h.setInValid(port, 0, true);
        h.setInFlit(port, 0, zQueues[port].front().data);
        h.setInTail(port, 0, zQueues[port].front().tail);
      } else {
        h.setInValid(port, 0, false);
      }
    }
    h.eval();
    for (int port : zContenders) {
      if (!zQueues[port].empty() && h.inReady(port, 0)) {
        zQueues[port].pop_front();
      }
    }
    if (h.outValid(kPortZPos, 0)) {
      const std::uint32_t flit = h.outFlit(kPortZPos, 0);
      const bool tail = h.outTail(kPortZPos, 0);
      if (expectHeader) {
        if (flit != makeHeader(kDimZ, 6) || tail) {
          fail("Z_POS contention packet did not start with Z=6 header");
        }
        expectHeader = false;
      } else {
        if (!tail) fail("Z_POS contention payload missing tail");
        const int srcPort = static_cast<int>((flit >> 12) & 0x7u);
        ++zCompleted[srcPort];
        expectHeader = true;
      }
    }
    h.tick();
    if (zCompleted[kPortXNeg] == kZPkts && zCompleted[kPortYNeg] == kZPkts &&
        zCompleted[kPortZNeg] == kZPkts) {
      break;
    }
  }
  for (int port : zContenders) {
    if (zCompleted[port] != kZPkts) {
      fail("Z_POS contention: port " + std::to_string(port) + " only got " +
           std::to_string(zCompleted[port]) + " packets");
    }
  }
}

// (c) 1 flit/cycle sustained throughput via 2-entry elastic buffers + registered in_ready.
void testOneFlitPerCycleThroughput() {
  RouterHarness h;
  constexpr int kStreamLen = 32;
  std::vector<Flit> txStream;
  txStream.push_back({makeHeader(kDimX, 5), false});
  for (int i = 1; i < kStreamLen - 1; ++i) {
    txStream.push_back({makeData(0x0c000u + static_cast<std::uint32_t>(i)), false});
  }
  txStream.push_back({makeData(0x0cfffu), true});

  std::vector<Flit> rxStream;
  int txIdx = 0;
  int firstOutCycle = -1;
  int lastOutCycle = -1;

  for (int cyc = 0; cyc < kStreamLen + 2; ++cyc) {
    if (txIdx < kStreamLen) {
      h.setInValid(kPortXNeg, 0, true);
      h.setInFlit(kPortXNeg, 0, txStream[txIdx].data);
      h.setInTail(kPortXNeg, 0, txStream[txIdx].tail);
    } else {
      h.setInValid(kPortXNeg, 0, false);
    }
    h.eval();
    if (txIdx < kStreamLen) {
      if (!h.inReady(kPortXNeg, 0)) {
        fail("throughput test stalled in_ready at cycle " + std::to_string(cyc));
      }
      ++txIdx;
    }
    if (h.outValid(kPortXPos, 0)) {
      if (firstOutCycle == -1) firstOutCycle = cyc;
      lastOutCycle = cyc;
      rxStream.push_back({h.outFlit(kPortXPos, 0), h.outTail(kPortXPos, 0)});
    }
    h.tick();
  }

  expectPacketEqual(rxStream, txStream, "32-flit sustained throughput stream");
  if (firstOutCycle != 1 || (lastOutCycle - firstOutCycle + 1) != kStreamLen) {
    fail("throughput not 1 flit/cycle without bubbles (first=" +
         std::to_string(firstOutCycle) + " last=" +
         std::to_string(lastOutCycle) + ")");
  }

  // Confirm registered in_ready (no combinational out_ready -> in_ready path).
  h.reset();
  h.setOutReady(kPortXPos, 0, false);
  for (int i = 0; i < 2; ++i) {
    h.setInValid(kPortXNeg, 0, true);
    h.setInFlit(kPortXNeg, 0, i == 0 ? makeHeader(kDimX, 5) : makeData(0x0123));
    h.setInTail(kPortXNeg, 0, i == 1);
    h.eval();
    if (!h.inReady(kPortXNeg, 0)) fail("2-entry buffer not ready before full");
    h.tick();
  }
  h.setInValid(kPortXNeg, 0, false);
  h.eval();
  if (h.inReady(kPortXNeg, 0)) fail("full 2-entry buffer kept in_ready high");

  // Toggle out_ready high combinationally WITHOUT a clock edge; in_ready MUST stay 0.
  h.setOutReady(kPortXPos, 0, true);
  h.eval();
  if (h.inReady(kPortXNeg, 0)) {
    fail("combinational path detected from out_ready to in_ready");
  }
  h.tick();
  if (!h.inReady(kPortXNeg, 0)) {
    fail("in_ready did not recover after draining 1 flit from 2-entry buffer");
  }
}

// (d) X/Y/Z dimension routing turns, header stripping, and post-tail state reset.
void testDimensionRoutingAndHeaderStripping() {
  RouterHarness h;

  auto runSinglePacket = [&](int inPort, int expectedOutPort,
                             const std::vector<Flit>& tx,
                             const std::vector<Flit>& expectedRx,
                             const std::string& label) {
    std::vector<Flit> rx;
    std::size_t txIdx = 0;
    for (int cyc = 0; cyc < 32; ++cyc) {
      if (txIdx < tx.size()) {
        h.setInValid(inPort, 0, true);
        h.setInFlit(inPort, 0, tx[txIdx].data);
        h.setInTail(inPort, 0, tx[txIdx].tail);
      } else {
        h.setInValid(inPort, 0, false);
      }
      h.eval();
      if (txIdx < tx.size() && h.inReady(inPort, 0)) ++txIdx;

      for (int p = 0; p < kPorts; ++p) {
        for (int vc = 0; vc < kVcs; ++vc) {
          if (h.outValid(p, vc)) {
            if (p != expectedOutPort || vc != 0) {
              fail(label + ": unexpected output on port=" + std::to_string(p) +
                   " vc=" + std::to_string(vc));
            }
            rx.push_back({h.outFlit(p, vc), h.outTail(p, vc)});
          }
        }
      }
      h.tick();
      if (txIdx == tx.size() && rx.size() == expectedRx.size()) break;
    }
    h.clearAllInputs();
    expectPacketEqual(rx, expectedRx, label);
  };

  // 1) X pass-through +X (no strip).
  runSinglePacket(
      kPortLocal, kPortXPos,
      {{makeHeader(kDimX, 5), false}, {makeData(0x0101), false}, {makeData(0x0102), true}},
      {{makeHeader(kDimX, 5), false}, {makeData(0x0101), false}, {makeData(0x0102), true}},
      "X+ pass-through");

  // 2) X pass-through -X (no strip).
  runSinglePacket(
      kPortXPos, kPortXNeg,
      {{makeHeader(kDimX, 0), false}, {makeData(0x0201), true}},
      {{makeHeader(kDimX, 0), false}, {makeData(0x0201), true}},
      "X- pass-through");

  // 3) X -> Y+ turn (strips X=2 header).
  runSinglePacket(
      kPortXNeg, kPortYPos,
      {{makeHeader(kDimX, kRouterX), false},
       {makeHeader(kDimY, 5), false},
       {makeHeader(kDimZ, 6), false},
       {makeData(0x0301), false},
       {makeData(0x0302), true}},
      {{makeHeader(kDimY, 5), false},
       {makeHeader(kDimZ, 6), false},
       {makeData(0x0301), false},
       {makeData(0x0302), true}},
      "X->Y+ turn with X header strip");

  // 4) X -> Y- turn (strips X=2 header).
  runSinglePacket(
      kPortXPos, kPortYNeg,
      {{makeHeader(kDimX, kRouterX), false},
       {makeHeader(kDimY, 1), false},
       {makeData(0x0401), true}},
      {{makeHeader(kDimY, 1), false}, {makeData(0x0401), true}},
      "X->Y- turn with X header strip");

  // 5) X -> Z+ turn (strips X=2 AND Y=3 headers).
  runSinglePacket(
      kPortXNeg, kPortZPos,
      {{makeHeader(kDimX, kRouterX), false},
       {makeHeader(kDimY, kRouterY), false},
       {makeHeader(kDimZ, 6), false},
       {makeData(0x0501), true}},
      {{makeHeader(kDimZ, 6), false}, {makeData(0x0501), true}},
      "X->Z+ turn with X+Y header strip");

  // 6) Y -> Z- turn (Y_POS starts at expected_dimension = Y, strips Y=3).
  runSinglePacket(
      kPortYPos, kPortZNeg,
      {{makeHeader(kDimY, kRouterY), false},
       {makeHeader(kDimZ, 1), false},
       {makeData(0x0601), true}},
      {{makeHeader(kDimZ, 1), false}, {makeData(0x0601), true}},
      "Y->Z- turn with Y header strip");

  // 7) Full X -> Y -> Z -> LOCAL delivery (strips X=2, Y=3, Z=4!).
  runSinglePacket(
      kPortXNeg, kPortLocal,
      {{makeHeader(kDimX, kRouterX), false},
       {makeHeader(kDimY, kRouterY), false},
       {makeHeader(kDimZ, kRouterZ), false},
       {makeData(0x0701), false},
       {makeData(0x0702), true}},
      {{makeData(0x0701), false}, {makeData(0x0702), true}},
      "X->Y->Z->LOCAL full header strip");

  // 8) Z -> LOCAL delivery (Z_NEG starts at expected_dimension = Z, strips Z=4).
  runSinglePacket(
      kPortZNeg, kPortLocal,
      {{makeHeader(kDimZ, kRouterZ), false},
       {makeData(0x0801), false},
       {makeData(0x0802), true}},
      {{makeData(0x0801), false}, {makeData(0x0802), true}},
      "Z->LOCAL with Z header strip");

  // 9) Post-tail expected_dimension reset check on X_NEG (immediately after test 7).
  runSinglePacket(
      kPortXNeg, kPortXPos,
      {{makeHeader(kDimX, 5), false}, {makeData(0x0901), true}},
      {{makeHeader(kDimX, 5), false}, {makeData(0x0901), true}},
      "post-tail expected_dimension reset on X_NEG");
}

}  // namespace

int main(int argc, char** argv) {
  Verilated::commandArgs(argc, argv);
  testVcIndependence();
  testRoundRobinFairness();
  testOneFlitPerCycleThroughput();
  testDimensionRoutingAndHeaderStripping();
  std::cout << "PASS: j_mesh_router VC independence, round-robin fairness, "
               "1 flit/cycle throughput, and X/Y/Z routing + header stripping\n";
  return 0;
}

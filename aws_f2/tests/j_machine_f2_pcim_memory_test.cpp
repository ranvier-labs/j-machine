#include "Vj_machine_f2_pcim_memory_test_top.h"
#include "verilated.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Top = Vj_machine_f2_pcim_memory_test_top;

[[noreturn]] void fail(const std::string& message) {
  std::cerr << "FAIL: " << message << '\n';
  std::exit(1);
}

void expect(bool condition, const std::string& message) {
  if (!condition) fail(message);
}

void tick(Top& top) {
  top.clk = 0;
  top.eval();
  top.clk = 1;
  top.eval();
}

void clearInputs(Top& top) {
  top.quiesce = 0;
  top.cpu_request_valid = 0;
  top.cpu_request_write = 0;
  top.cpu_request_address0 = 0;
  top.cpu_request_address1 = 0;
  top.cpu_request_address2 = 0;
  top.cpu_request_address3 = 0;
  top.cpu_request_wdata0 = 0;
  top.cpu_request_wdata1 = 0;
  top.cpu_request_wdata2 = 0;
  top.cpu_request_wdata3 = 0;
  top.qrb_write = 0;
  top.qrb_row_address0 = 0;
  top.qrb_row_address1 = 0;
  top.qrb_row_address2 = 0;
  top.qrb_row_address3 = 0;
  for (int w = 0; w < 5; ++w) {
    top.qrb_write_data0[w] = 0;
    top.qrb_write_data1[w] = 0;
    top.qrb_write_data2[w] = 0;
    top.qrb_write_data3[w] = 0;
  }
  top.qrb_write_enable0 = 0;
  top.qrb_write_enable1 = 0;
  top.qrb_write_enable2 = 0;
  top.qrb_write_enable3 = 0;
  top.pcim_awready = 0;
  top.pcim_wready = 0;
  top.pcim_bid = 0;
  top.pcim_bresp = 0;
  top.pcim_bvalid = 0;
  top.pcim_arready = 0;
  top.pcim_rid = 0;
  for (int w = 0; w < 16; ++w) top.pcim_rdata[w] = 0;
  top.pcim_rresp = 0;
  top.pcim_rlast = 1;
  top.pcim_rvalid = 0;
  top.clear_errors = 0;
}

std::uint64_t wideBits(const WData* words, int lowBit, int width) {
  std::uint64_t result = 0;
  for (int bit = 0; bit < width; ++bit) {
    const int source = lowBit + bit;
    if ((words[source / 32] >> (source % 32)) & 1u) {
      result |= std::uint64_t{1} << bit;
    }
  }
  return result;
}

void setWideBits(WData* words, int lowBit, int width, std::uint64_t value) {
  for (int bit = 0; bit < width; ++bit) {
    const int destination = lowBit + bit;
    const WData mask = WData{1} << (destination % 32);
    if ((value >> bit) & 1u) {
      words[destination / 32] |= mask;
    } else {
      words[destination / 32] &= ~mask;
    }
  }
}

void completeSingleWrite(Top& top, bool awFirst, std::uint8_t response = 0) {
  const std::uint16_t id = top.pcim_awid;
  if (awFirst) {
    // Split handshake: accept AW while stalling W.
    top.pcim_awready = 1;
    top.pcim_wready = 0;
    tick(top);
    top.pcim_awready = 0;
    expect(!top.pcim_awvalid && top.pcim_wvalid,
           "AW completed while W remained valid");
    top.pcim_wready = 1;
    tick(top);
    top.pcim_wready = 0;
  } else {
    // Split handshake: accept W while stalling AW.
    top.pcim_awready = 0;
    top.pcim_wready = 1;
    tick(top);
    top.pcim_wready = 0;
    expect(top.pcim_awvalid && !top.pcim_wvalid,
           "W completed while AW remained valid");
    top.pcim_awready = 1;
    tick(top);
    top.pcim_awready = 0;
  }
  expect(top.pcim_bready, "write response channel was not ready");
  top.pcim_bid = id;
  top.pcim_bresp = response;
  top.pcim_bvalid = 1;
  tick(top);
  top.pcim_bvalid = 0;
  top.pcim_bresp = 0;
}

}  // namespace

int main(int argc, char** argv) {
  Verilated::commandArgs(argc, argv);
  Top top;
  clearInputs(top);
  top.host_memory_base = 0x0000'0010'0000'0000ull;
  top.reset = 1;
  tick(top);
  tick(top);
  top.reset = 0;
  tick(top);

  // 1) Split AW-before-W handshake with distinct per-node address/data on node 2.
  top.cpu_request_valid = 0b0100;
  top.cpu_request_write = 0b0100;
  top.cpu_request_address0 = 0x999;
  top.cpu_request_address2 = 0x123;
  top.cpu_request_wdata0 = 0x11111;
  top.cpu_request_wdata2 = 0xabcde;
  top.eval();
  expect(top.cpu_request_ready == 0b0100, "node 2 write was not selected");
  tick(top);
  top.cpu_request_valid = 0;
  top.cpu_request_write = 0;
  const std::uint64_t expectedWriteAddress = top.host_memory_base
      + (std::uint64_t{2} << 23) + (std::uint64_t{0x123 >> 3} << 6);
  expect(top.pcim_awvalid && top.pcim_wvalid, "write channels not issued");
  expect(top.pcim_awaddr == expectedWriteAddress, "processor write address");
  expect(top.pcim_wstrb == (std::uint64_t{0xff} << (3 * 8)),
         "processor write strobes");
  expect(wideBits(top.pcim_wdata, 3 * 64, 36) == 0xabcde,
         "processor write payload");
  tick(top);
  expect(top.pcim_awaddr == expectedWriteAddress, "stalled AW address changed");
  completeSingleWrite(top, /*awFirst=*/true);
  expect(!top.busy, "write did not return to idle");

  // 2) Architectural ROM ignores BOTH CPU writes and QRB writes (no PCIM beat).
  top.cpu_request_valid = 0b0001;
  top.cpu_request_write = 0b0001;
  top.cpu_request_address0 = 0x1000;
  top.eval();
  expect(top.cpu_request_ready == 0b0001, "CPU ROM write acknowledged");
  tick(top);
  top.cpu_request_valid = 0;
  top.cpu_request_write = 0;
  top.eval();
  expect(!top.busy && !top.pcim_awvalid, "CPU ROM write escaped to PCIM");

  top.qrb_write = 0b0010;
  top.qrb_row_address1 = 0x400; // word address 0x1000 (ROM)
  top.qrb_write_enable1 = 0b1111;
  top.eval();
  expect(top.qrb_ready == 0b0010, "QRB ROM write acknowledged");
  tick(top);
  top.qrb_write = 0;
  top.eval();
  expect(!top.busy && !top.pcim_awvalid, "QRB ROM write escaped to PCIM");

  // 3) Lower-half QRB row (row_address[0] == 0) with W-before-AW split handshake.
  top.qrb_write = 0b0001;
  top.qrb_row_address0 = 0x10; // beat 0x8, lower half (lanes 0..3)
  top.qrb_write_enable0 = 0b1111;
  setWideBits(top.qrb_write_data0, 0, 36, 0xa00000001ull);
  setWideBits(top.qrb_write_data0, 36, 36, 0xb00000002ull);
  setWideBits(top.qrb_write_data0, 72, 36, 0xc00000003ull);
  setWideBits(top.qrb_write_data0, 108, 36, 0xd00000004ull);
  top.eval();
  expect(top.qrb_ready == 0b0001, "lower-half QRB write selected");
  tick(top);
  top.qrb_write = 0;
  expect(top.pcim_awaddr == top.host_memory_base + (std::uint64_t{0x8} << 6),
         "lower-half QRB address");
  expect(top.pcim_wstrb == 0x0000'0000'ffff'ffffull,
         "lower-half QRB strobes");
  expect(wideBits(top.pcim_wdata, 0 * 64, 36) == 0xa00000001ull, "lower QRB lane 0");
  expect(wideBits(top.pcim_wdata, 3 * 64, 36) == 0xd00000004ull, "lower QRB lane 3");
  completeSingleWrite(top, /*awFirst=*/false);
  expect(!top.busy, "lower-half QRB returned to idle");

  // 4) Upper-half QRB row (row_address[0] == 1) wins over simultaneous CPU traffic.
  top.cpu_request_valid = 0b0010;
  top.cpu_request_address1 = 0x20;
  top.qrb_write = 0b1000;
  top.qrb_row_address3 = 1; // beat 0, upper half (lanes 4..7)
  top.qrb_write_enable3 = 0b1111;
  setWideBits(top.qrb_write_data3, 0, 36, 0x100000001ull);
  setWideBits(top.qrb_write_data3, 36, 36, 0x200000002ull);
  setWideBits(top.qrb_write_data3, 72, 36, 0x300000003ull);
  setWideBits(top.qrb_write_data3, 108, 36, 0x400000004ull);
  top.eval();
  expect(top.qrb_ready == 0b1000 && top.cpu_request_ready == 0,
         "queue-row priority over CPU");
  tick(top);
  top.qrb_write = 0;
  top.cpu_request_valid = 0;
  expect(top.pcim_wstrb == 0xffff'ffff'0000'0000ull,
         "queue-row upper-half strobes");
  for (int lane = 0; lane < 4; ++lane) {
    const auto laneValue = static_cast<std::uint64_t>(lane + 1);
    const std::uint64_t expected = (laneValue << 32) | laneValue;
    expect(wideBits(top.pcim_wdata, (lane + 4) * 64, 36) == expected,
           "queue-row upper lane " + std::to_string(lane));
  }
  completeSingleWrite(top, /*awFirst=*/true, /*response=*/2);
  expect(top.write_error, "write error sticky");

  // 5) Multi-outstanding concurrent reads across all 4 nodes + round-robin
  //    fairness + per-node hazard prevention + out-of-order RID completion!
  top.cpu_request_valid = 0b1111;
  top.cpu_request_write = 0;
  top.cpu_request_address0 = 0x100; // lane 0
  top.cpu_request_address1 = 0x101; // lane 1
  top.cpu_request_address2 = 0x102; // lane 2
  top.cpu_request_address3 = 0x103; // lane 3
  top.pcim_arready = 1;

  std::array<unsigned, 4> acceptedOrder{};
  std::array<std::uint16_t, 4> nodeToRid{};
  std::array<bool, 4> nodeSeen{};
  for (int step = 0; step < 4; ++step) {
    top.eval();
    const unsigned readyMask = top.cpu_request_ready;
    expect(readyMask != 0 && (readyMask & (readyMask - 1)) == 0,
           "exactly one node accepted per cycle");
    unsigned node = 0;
    while (((readyMask >> node) & 1u) == 0) ++node;
    expect(!nodeSeen[node], "round-robin visited each node once");
    nodeSeen[node] = true;
    acceptedOrder[step] = node;
    tick(top);
  }
  // All 4 nodes are now in flight concurrently! Verify none can accept a 2nd op!
  top.eval();
  expect(top.cpu_request_ready == 0,
         "per-node hazard prevention blocks 2nd op while node is in flight");
  top.cpu_request_valid = 0;

  // Capture the 4 issued AR transactions (arvalid was asserted on cycles 1..4).
  // Wait: AR for step 0 was accepted during step 1's tick! Let's re-run cleanly
  // with arready=0 during acceptance so we inspect every ARID explicitly!
  top.pcim_arready = 0;
  // Drain the 4 reads first via reset, then run explicit ARID tracking test.
  top.reset = 1;
  tick(top);
  top.reset = 0;

  top.cpu_request_valid = 0b1111;
  top.cpu_request_write = 0;
  top.cpu_request_address0 = 0x200; // lane 0
  top.cpu_request_address1 = 0x201; // lane 1
  top.cpu_request_address2 = 0x202; // lane 2
  top.cpu_request_address3 = 0x203; // lane 3
  top.pcim_arready = 0;
  for (int step = 0; step < 4; ++step) {
    top.eval();
    unsigned node = 0;
    while (((top.cpu_request_ready >> node) & 1u) == 0) ++node;
    acceptedOrder[step] = node;
    tick(top);
  }
  top.eval();
  expect(top.cpu_request_ready == 0, "all 4 nodes in flight blocks re-issue");
  top.cpu_request_valid = 0;

  // Accept all 4 AR beats one by one and record each node's ARID.
  top.pcim_arready = 1;
  for (int step = 0; step < 4; ++step) {
    top.eval();
    expect(top.pcim_arvalid, "AR beat valid for slot " + std::to_string(step));
    const unsigned node = acceptedOrder[step];
    const std::uint64_t expectedAddr = top.host_memory_base
        + (std::uint64_t{node} << 23) + (std::uint64_t{0x200 >> 3} << 6);
    expect(top.pcim_araddr == expectedAddr, "multi-outstanding AR addr");
    nodeToRid[node] = top.pcim_arid;
    tick(top);
  }
  top.pcim_arready = 0;
  top.eval();
  expect(!top.pcim_arvalid, "all 4 AR beats drained");

  // Complete R responses OUT OF ORDER: nodes 2, 0, 3, 1!
  const std::array<unsigned, 4> oooOrder = {2, 0, 3, 1};
  const std::array<std::uint64_t, 4> expectedWords = {
      0x1'11111110ull, 0x2'22222221ull, 0x3'33333332ull, 0x4'44444443ull};
  for (const unsigned node : oooOrder) {
    expect(top.pcim_rready, "rready asserted while reads in flight");
    for (int w = 0; w < 16; ++w) top.pcim_rdata[w] = 0;
    setWideBits(top.pcim_rdata, static_cast<int>(node) * 64, 36, expectedWords[node]);
    top.pcim_rid = nodeToRid[node];
    top.pcim_rresp = 0;
    top.pcim_rlast = 1;
    top.pcim_rvalid = 1;
    tick(top);
    top.pcim_rvalid = 0;
    expect(top.cpu_response_valid == (1u << node), "OOO response node mask");
    expect(top.cpu_response_dram_error == 0, "OOO response no error");
    const std::uint64_t got = node == 0 ? top.cpu_response_rdata0
                            : node == 1 ? top.cpu_response_rdata1
                            : node == 2 ? top.cpu_response_rdata2
                                        : top.cpu_response_rdata3;
    expect(got == expectedWords[node], "OOO response payload for node " + std::to_string(node));
  }
  expect(!top.busy, "all 4 multi-outstanding reads retired");

  // 6) Unexpected !pcim_rlast drains safely without wedging and sets read_error + dram_error.
  top.cpu_request_valid = 0b0010;
  top.cpu_request_write = 0;
  top.cpu_request_address1 = 9; // beat 1, lane 1
  top.eval();
  expect(top.cpu_request_ready == 0b0010, "node 1 read accepted for !rlast test");
  tick(top);
  top.cpu_request_valid = 0;
  top.eval();
  const std::uint16_t rlastTestId = top.pcim_arid;
  top.pcim_arready = 1;
  tick(top);
  top.pcim_arready = 0;

  // Beat 0: unexpected rlast=0 -> must drain (busy stays 1, rready stays 1, no response yet).
  top.pcim_rid = rlastTestId;
  top.pcim_rresp = 0;
  top.pcim_rlast = 0;
  top.pcim_rvalid = 1;
  tick(top);
  expect(top.busy && top.pcim_rready, "slot stays open draining !rlast burst");
  expect(top.read_error, "read_error set on !rlast");
  expect(top.cpu_response_valid == 0, "no premature response before rlast");

  // Beat 1: terminating rlast=1 -> slot releases cleanly and delivers dram_error!
  setWideBits(top.pcim_rdata, 64, 36, 0xf12345678ull);
  top.pcim_rlast = 1;
  tick(top);
  top.pcim_rvalid = 0;
  expect(!top.busy, "slot released cleanly after draining !rlast");
  expect(top.cpu_response_valid == 0b0010, "response delivered on rlast");
  expect(top.cpu_response_dram_error == 0b0010, "dram_error propagated after !rlast");
  expect(top.cpu_response_rdata1 == 0xf12345678ull, "rdata delivered");

  // 7) Per-bit W1C clear_errors[1:0]: set both write_error and read_error,
  //    then clear each bit independently!
  top.cpu_request_valid = 0b0001;
  top.cpu_request_write = 0b0001;
  top.cpu_request_address0 = 0x300;
  tick(top);
  top.cpu_request_valid = 0;
  top.cpu_request_write = 0;
  completeSingleWrite(top, /*awFirst=*/true, /*response=*/2);
  expect(top.write_error && top.read_error, "both write_error and read_error set");

  top.clear_errors = 0b01; // clear write_error ONLY
  tick(top);
  top.clear_errors = 0;
  expect(!top.write_error && top.read_error, "W1C bit 0 cleared only write_error");

  top.clear_errors = 0b10; // clear read_error ONLY
  tick(top);
  top.clear_errors = 0;
  expect(!top.write_error && !top.read_error, "W1C bit 1 cleared read_error");

  // 8) Quiesce mode: blocks new requests while draining in-flight read and
  //    suppressing cpu_response_valid.
  top.cpu_request_valid = 0b0001;
  top.cpu_request_write = 0;
  top.cpu_request_address0 = 0x400;
  tick(top);
  top.cpu_request_valid = 0b0010; // node 1 tries to issue while quiesced
  top.quiesce = 1;
  top.eval();
  expect(top.cpu_request_ready == 0, "quiesce blocked new CPU request");
  top.pcim_arready = 1;
  tick(top);
  top.pcim_arready = 0;
  top.pcim_rid = 0;
  top.pcim_rlast = 1;
  top.pcim_rvalid = 1;
  tick(top);
  top.pcim_rvalid = 0;
  expect(!top.busy, "in-flight read drained during quiesce");
  expect(top.cpu_response_valid == 0, "response suppressed during quiesce");

  top.final();
  std::cout << "PASS: AWS F2 PCIM multi-outstanding AXI4 slots, distinct "
               "per-node muxing, split AW/W, lower/upper QRB, ROM protection, "
               "round-robin fairness, OOO completion, !rlast drain, per-bit "
               "W1C errors, and quiesce\n";
  return 0;
}

#include "Vcl_j_machine_ocl.h"
#include "verilated.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

using Top = Vcl_j_machine_ocl;

constexpr std::uint32_t REG_ID = 0x00;
constexpr std::uint32_t REG_VERSION = 0x04;
constexpr std::uint32_t REG_CONTROL = 0x08;
constexpr std::uint32_t REG_STATUS = 0x0c;
constexpr std::uint32_t REG_MEMORY_BASE_LOW = 0x10;
constexpr std::uint32_t REG_MEMORY_BASE_HIGH = 0x14;
constexpr std::uint32_t REG_MEMORY_BYTES_LOW = 0x18;
constexpr std::uint32_t REG_MEMORY_BYTES_HIGH = 0x1c;
constexpr std::uint32_t REG_DEBUG_NODE = 0x20;
constexpr std::uint32_t REG_NODE_STATUS = 0x24;
constexpr std::uint32_t REG_RETIRED_LOW = 0x28;
constexpr std::uint32_t REG_RETIRED_HIGH = 0x2c;
constexpr std::uint32_t REG_IP_DATA = 0x30;
constexpr std::uint32_t REG_IP_TAG = 0x34;
constexpr std::uint32_t REG_R0_DATA = 0x38;
constexpr std::uint32_t REG_R0_TAG = 0x3c;
constexpr std::uint32_t REG_MEMORY_ERRORS = 0x40;

constexpr std::uint8_t RESP_OKAY = 0;
constexpr std::uint8_t RESP_SLVERR = 2;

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
  top.s_awaddr = 0;
  top.s_awvalid = 0;
  top.s_wdata = 0;
  top.s_wstrb = 0;
  top.s_wvalid = 0;
  top.s_bready = 0;
  top.s_araddr = 0;
  top.s_arvalid = 0;
  top.s_rready = 0;
  top.memory_busy = 0;
  top.memory_write_error = 0;
  top.memory_read_error = 0;
  top.any_catastrophe = 0;
  top.debug_node_number = 0;
  top.debug_background = 0;
  top.debug_priority = 0;
  top.debug_interrupt_mask = 0;
  top.debug_fault_mode = 0;
  top.debug_unchecked_mode = 0;
  top.debug_last_fault = 0;
  top.debug_catastrophe = 0;
  top.debug_retired_instructions = 0;
  top.debug_ip = 0;
  top.debug_r0 = 0;
  top.debug_queue_pending = 0;
  top.debug_queue_full = 0;
}

struct ReadResult {
  std::uint32_t data;
  std::uint8_t resp;
};

ReadResult axiRead(Top& top, std::uint32_t addr, unsigned stallCycles = 0) {
  top.s_araddr = addr;
  top.s_arvalid = 1;
  top.s_rready = 0;
  top.eval();
  expect(top.s_arready, "arready should be asserted");
  tick(top);
  top.s_arvalid = 0;
  for (unsigned s = 0; s < stallCycles; ++s) {
    expect(top.s_rvalid, "rvalid dropped while rready stalled");
    tick(top);
  }
  expect(top.s_rvalid, "rvalid should be asserted");
  const ReadResult result{top.s_rdata, top.s_rresp};
  top.s_rready = 1;
  tick(top);
  top.s_rready = 0;
  top.eval();
  expect(!top.s_rvalid, "rvalid did not clear after rready");
  return result;
}

enum class WriteOrder { Simultaneous, AwFirst, WFirst };

std::uint8_t axiWrite(Top& top, std::uint32_t addr, std::uint32_t data,
                      std::uint8_t strb = 0xf,
                      WriteOrder order = WriteOrder::Simultaneous,
                      unsigned bStallCycles = 0) {
  top.s_bready = 0;
  if (order == WriteOrder::Simultaneous) {
    top.s_awaddr = addr;
    top.s_awvalid = 1;
    top.s_wdata = data;
    top.s_wstrb = strb;
    top.s_wvalid = 1;
    top.eval();
    expect(top.s_awready && top.s_wready, "awready/wready simultaneous");
    tick(top);
    top.s_awvalid = 0;
    top.s_wvalid = 0;
  } else if (order == WriteOrder::AwFirst) {
    top.s_awaddr = addr;
    top.s_awvalid = 1;
    top.eval();
    expect(top.s_awready, "awready aw-first");
    tick(top);
    top.s_awvalid = 0;
    top.eval();
    expect(!top.s_bvalid, "bvalid asserted before W arrived");
    expect(!top.s_awready && top.s_wready, "aw held while waiting for W");
    tick(top);
    top.s_wdata = data;
    top.s_wstrb = strb;
    top.s_wvalid = 1;
    tick(top);
    top.s_wvalid = 0;
  } else {
    top.s_wdata = data;
    top.s_wstrb = strb;
    top.s_wvalid = 1;
    top.eval();
    expect(top.s_wready, "wready w-first");
    tick(top);
    top.s_wvalid = 0;
    top.eval();
    expect(!top.s_bvalid, "bvalid asserted before AW arrived");
    expect(top.s_awready && !top.s_wready, "w held while waiting for AW");
    tick(top);
    top.s_awaddr = addr;
    top.s_awvalid = 1;
    tick(top);
    top.s_awvalid = 0;
  }
  for (unsigned s = 0; s < bStallCycles; ++s) {
    expect(top.s_bvalid, "bvalid dropped while bready stalled");
    tick(top);
  }
  expect(top.s_bvalid, "bvalid not asserted after AW+W");
  const std::uint8_t resp = top.s_bresp;
  top.s_bready = 1;
  tick(top);
  top.s_bready = 0;
  top.eval();
  expect(!top.s_bvalid, "bvalid did not clear after bready");
  return resp;
}

}  // namespace

int main(int argc, char** argv) {
  Verilated::commandArgs(argc, argv);
  Top top;
  clearInputs(top);
  top.reset = 1;
  tick(top);
  tick(top);
  top.reset = 0;

  // Static identification & aperture size registers + stalled R stability.
  {
    const auto id = axiRead(top, REG_ID, 2);
    expect(id.resp == RESP_OKAY && id.data == 0x4a4d4632u, "REG_ID");
    const auto ver = axiRead(top, REG_VERSION);
    expect(ver.resp == RESP_OKAY && ver.data == 0x00010000u, "REG_VERSION");
    const auto bytesLo = axiRead(top, REG_MEMORY_BYTES_LOW);
    const auto bytesHi = axiRead(top, REG_MEMORY_BYTES_HIGH);
    expect(bytesLo.data == 0 && bytesHi.data == 1, "4 GiB aperture bytes");
  }

  // Invalid read and read-only / invalid writes return SLVERR.
  {
    const auto bad = axiRead(top, 0x100);
    expect(bad.resp == RESP_SLVERR && bad.data == 0xdeadbeefu, "invalid read");
    expect(axiWrite(top, REG_ID, 0x1234) == RESP_SLVERR, "RO REG_ID write");
    expect(axiWrite(top, REG_STATUS, 0) == RESP_SLVERR, "RO REG_STATUS write");
    expect(axiWrite(top, 0x100, 0) == RESP_SLVERR, "invalid addr write");
  }

  // Reject enabling run_enable while host_memory_base is zero or misaligned.
  {
    expect(axiWrite(top, REG_CONTROL, 1) == RESP_SLVERR,
           "run_enable must fail when base == 0");
    expect(!top.run_enable, "run_enable remained 0 on zero base");

    // Set misaligned base (low 6 bits nonzero) using AW-first decoupled write.
    expect(axiWrite(top, REG_MEMORY_BASE_LOW, 0x00000020u, 0xf,
                    WriteOrder::AwFirst, 2) == RESP_OKAY,
           "misaligned base low write");
    expect(axiWrite(top, REG_CONTROL, 1) == RESP_SLVERR,
           "run_enable must fail when base misaligned");
    expect(!top.run_enable, "run_enable remained 0 on misaligned base");
  }

  // Partial wstrb writes + W-first decoupled arrival on base registers.
  {
    // Clear low byte (making it 64-byte aligned) and set upper bytes.
    expect(axiWrite(top, REG_MEMORY_BASE_LOW, 0x12345600u, 0x1,
                    WriteOrder::WFirst) == RESP_OKAY,
           "partial wstrb low byte");
    expect(top.host_memory_base == 0x0ull, "low byte cleared to 0");
    expect(axiWrite(top, REG_MEMORY_BASE_LOW, 0x123456c0u, 0x5,
                    WriteOrder::Simultaneous) == RESP_OKAY,
           "partial wstrb bytes 0 and 2");
    expect((top.host_memory_base & 0xffffffffull) == 0x003400c0ull,
           "partial wstrb result low");
    expect(axiWrite(top, REG_MEMORY_BASE_HIGH, 0x00000010u, 0xf,
                    WriteOrder::AwFirst) == RESP_OKAY,
           "base high write");
    expect(top.host_memory_base == 0x00000010003400c0ull, "full 64-bit base");
  }

  // Reject REG_MEMORY_BASE writes while memory_busy == 1.
  {
    top.memory_busy = 1;
    expect(axiWrite(top, REG_MEMORY_BASE_LOW, 0x0) == RESP_SLVERR,
           "base low rejected when memory_busy");
    expect(axiWrite(top, REG_MEMORY_BASE_HIGH, 0x0) == RESP_SLVERR,
           "base high rejected when memory_busy");
    expect(top.host_memory_base == 0x00000010003400c0ull,
           "base unchanged while memory_busy");
    top.memory_busy = 0;
  }

  // Enable run_enable on valid aligned non-zero base; reject base writes while running.
  {
    expect(axiWrite(top, REG_CONTROL, 1) == RESP_OKAY, "run_enable valid");
    expect(top.run_enable == 1, "run_enable asserted");
    expect(axiWrite(top, REG_MEMORY_BASE_LOW, 0x0) == RESP_SLVERR,
           "base low rejected when run_enable");
    expect(axiWrite(top, REG_MEMORY_BASE_HIGH, 0x0) == RESP_SLVERR,
           "base high rejected when run_enable");
  }

  // 2-bit per-bit W1C REG_MEMORY_ERRORS.
  {
    top.memory_write_error = 1;
    top.memory_read_error = 1;
    const auto errs = axiRead(top, REG_MEMORY_ERRORS);
    expect(errs.data == 0x3u, "both errors visible");

    // Write 0x1: clear_memory_errors pulses 2'b01 on the write_fire cycle.
    top.s_awaddr = REG_MEMORY_ERRORS;
    top.s_awvalid = 1;
    top.s_wdata = 0x1;
    top.s_wstrb = 0xf;
    top.s_wvalid = 1;
    top.s_bready = 1;
    tick(top);
    top.s_awvalid = 0;
    top.s_wvalid = 0;
    expect(top.clear_memory_errors == 0b01, "W1C bit 0 only");
    tick(top);
    expect(top.clear_memory_errors == 0b00, "W1C bit 0 is single-cycle pulse");

    // Write 0x2: clear_memory_errors pulses 2'b10.
    top.s_awaddr = REG_MEMORY_ERRORS;
    top.s_awvalid = 1;
    top.s_wdata = 0x2;
    top.s_wstrb = 0xf;
    top.s_wvalid = 1;
    tick(top);
    top.s_awvalid = 0;
    top.s_wvalid = 0;
    expect(top.clear_memory_errors == 0b10, "W1C bit 1 only");
    tick(top);
    expect(top.clear_memory_errors == 0b00, "W1C bit 1 cleared");
    top.s_bready = 0;
  }

  // Latched anti-tear 64-bit retired & 36-bit IP / R0 reads.
  {
    top.debug_retired_instructions = 0x00000001ffff'fffeull;
    const auto retLo = axiRead(top, REG_RETIRED_LOW);
    expect(retLo.data == 0xffff'fffeull, "retired low");
    // Simulate rollover between reading LOW and HIGH!
    top.debug_retired_instructions = 0x000000020000'0005ull;
    const auto retHi = axiRead(top, REG_RETIRED_HIGH);
    expect(retHi.data == 0x00000001u, "retired high latched tear-free");

    top.debug_ip = (std::uint64_t{0x4} << 32) | 0x12345678u;
    const auto ipLo = axiRead(top, REG_IP_DATA);
    expect(ipLo.data == 0x12345678u, "IP data");
    top.debug_ip = (std::uint64_t{0x9} << 32) | 0xaaaaaaaaU;
    const auto ipTag = axiRead(top, REG_IP_TAG);
    expect(ipTag.data == 0x4u, "IP tag latched tear-free");

    top.debug_r0 = (std::uint64_t{0x5} << 32) | 0x87654321u;
    const auto r0Lo = axiRead(top, REG_R0_DATA);
    expect(r0Lo.data == 0x87654321u, "R0 data");
    top.debug_r0 = (std::uint64_t{0x1} << 32) | 0x11111111u;
    const auto r0Tag = axiRead(top, REG_R0_TAG);
    expect(r0Tag.data == 0x5u, "R0 tag latched tear-free");
  }

  // Soft reset holds while memory_busy == 1, rejects run_enable, clears when !memory_busy.
  {
    top.memory_busy = 1;
    expect(axiWrite(top, REG_CONTROL, 0x2) == RESP_OKAY, "soft_reset request");
    expect(!top.run_enable, "soft_reset cleared run_enable");
    expect(top.soft_reset == 1, "soft_reset asserted");
    tick(top);
    tick(top);
    expect(top.soft_reset == 1, "soft_reset held while memory_busy == 1");
    expect(axiWrite(top, REG_CONTROL, 0x1) == RESP_SLVERR,
           "run_enable rejected while soft_reset active");
    const auto ctrl = axiRead(top, REG_CONTROL);
    expect(ctrl.data == 0x2u, "REG_CONTROL reflects active soft_reset");

    top.memory_busy = 0;
    tick(top);
    expect(top.soft_reset == 0, "soft_reset cleared once !memory_busy");
  }

  top.final();
  std::cout << "PASS: AWS F2 OCL AXI-Lite decoupled AW/W, partial wstrb, "
               "SLVERR guards, per-bit W1C errors, anti-tear latched reads, "
               "and soft_reset drain handshake\n";
  return 0;
}

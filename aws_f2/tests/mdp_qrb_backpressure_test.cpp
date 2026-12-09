#include "Vmdp_qrb_backpressure_test_top.h"
#include "verilated.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

using Top = Vmdp_qrb_backpressure_test_top;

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

std::uint64_t addrWord(std::uint32_t base, std::uint16_t length) {
  return (std::uint64_t{3} << 32)
       | (std::uint64_t{base & 0xfffffu} << 10)
       | (length & 0x3ffu);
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

void clearInputs(Top& top) {
  top.queue_register_write = 0;
  top.queue_register_priority = 0;
  top.queue_register_select_qhl = 0;
  top.queue_register_wdata = 0;
  top.receive_valid = 0;
  top.receive_word0 = 0;
  top.receive_word1 = 0;
  top.receive_tail = 0;
  top.suspend_valid = 0;
  top.suspend_priority = 0;
  top.suspend_message_length = 0;
  top.qrb_ready = 0;
}

void writeQueueReg(Top& top, unsigned prio, bool selectQhl, std::uint64_t val) {
  top.queue_register_write = 1;
  top.queue_register_priority = prio;
  top.queue_register_select_qhl = selectQhl ? 1 : 0;
  top.queue_register_wdata = val;
  tick(top);
  top.queue_register_write = 0;
}

void driveWord(Top& top, unsigned prio, std::uint64_t word, bool tail = false) {
  top.receive_valid = 1u << prio;
  if (prio == 0) top.receive_word0 = word;
  else top.receive_word1 = word;
  top.receive_tail = tail ? (1u << prio) : 0u;
  top.eval();
}

void acceptWord(Top& top, unsigned prio, std::uint64_t word,
                const std::string& context, bool tail = false) {
  driveWord(top, prio, word, tail);
  expect((top.receive_ready & (1u << prio)) != 0, context + " was not accepted");
  tick(top);
}

void expectRow(const Top& top, std::uint32_t address,
               const std::array<std::uint64_t, 4>& words,
               const std::string& context) {
  expect(top.qrb_write, context + " valid");
  expect(top.qrb_row_address == address, context + " address");
  expect(top.qrb_write_enable == 0xf, context + " enables");
  for (int lane = 0; lane < 4; ++lane) {
    expect(wideBits(top.qrb_write_data, lane * 36, 36) == words[lane],
           context + " lane " + std::to_string(lane));
  }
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

  // 1) Original elastic backpressure + lossless same-cycle replacement on p0.
  writeQueueReg(top, 0, false, addrWord(0x100, 0xf));
  writeQueueReg(top, 0, true, addrWord(0x100, 0));

  const std::array<std::uint64_t, 4> first = {
      0x100000001ull, 0x200000002ull, 0x300000003ull, 0x400000004ull};
  for (int lane = 0; lane < 3; ++lane) {
    acceptWord(top, 0, first[lane], "first row word " + std::to_string(lane));
  }
  driveWord(top, 0, first[3]);
  expect(top.receive_ready == 0b01, "first committing word was not buffered");
  expectRow(top, 0x40, first, "first direct row");
  tick(top);
  top.receive_valid = 0;
  top.eval();
  expectRow(top, 0x40, first, "first pending row");
  tick(top);
  expectRow(top, 0x40, first, "first stalled row");

  const std::array<std::uint64_t, 4> second = {
      0x500000005ull, 0x600000006ull, 0x700000007ull, 0x800000008ull};
  for (int lane = 0; lane < 3; ++lane) {
    acceptWord(top, 0, second[lane], "second row word " + std::to_string(lane));
    expectRow(top, 0x40, first, "first row while second accumulates");
  }
  driveWord(top, 0, second[3]);
  expect(top.receive_ready == 0, "second committing word escaped backpressure");
  expectRow(top, 0x40, first, "first row before replacement");
  tick(top);

  top.qrb_ready = 1;
  top.eval();
  expect(top.receive_ready == 0b01, "replacement commit was not accepted");
  expectRow(top, 0x40, first, "first row at replacement handshake");
  tick(top);
  top.receive_valid = 0;
  top.qrb_ready = 0;
  top.eval();
  expectRow(top, 0x41, second, "second pending row");
  tick(top);
  expectRow(top, 0x41, second, "second stalled row");

  top.qrb_ready = 1;
  tick(top);
  top.qrb_ready = 0;
  top.eval();
  expect(!top.qrb_write, "pending row did not retire");
  expect((top.qhl0 & 0x3ffu) == 8, "p0 occupancy is 8 after two rows");

  // 2) Priority-1 preemption + short (<4 word) tail-padded message!
  writeQueueReg(top, 1, false, addrWord(0x200, 0xf));
  writeQueueReg(top, 1, true, addrWord(0x200, 0));
  top.qrb_ready = 1;
  // Offer BOTH p0 and p1 simultaneously -> p1 must win!
  top.receive_valid = 0b11;
  top.receive_word0 = 0xaaaa00001ull;
  top.receive_word1 = 0x500440002ull; // p1 header
  top.receive_tail = 0b00;
  top.eval();
  expect(top.receive_ready == 0b10, "priority-1 preempted priority-0 on tie");
  tick(top);

  // Second word of p1 has receive_tail=1 -> short 2-word message commits with
  // lanes 2 and 3 padded with NIL (0)!
  top.receive_valid = 0b11;
  top.receive_word1 = 0x10000002aull;
  top.receive_tail = 0b10;
  top.eval();
  expect(top.receive_ready == 0b10, "priority-1 tail word preempted p0");
  expectRow(top, 0x80, {0x500440002ull, 0x10000002aull, 0ull, 0ull},
            "short <4-word tail-padded row");
  tick(top);
  top.receive_valid = 0;
  top.receive_tail = 0;
  top.eval();
  expect((top.qhl1 & 0x3ffu) == 4, "p1 occupancy increased by 4 for 2-word msg");
  expect((top.queue_pending & 0b10) != 0, "p1 queue_pending asserted");

  // 3) Simultaneous QRB commit + SUSPEND on the SAME priority (p0)!
  //    p0 currently has base=0x100, occupancy=8. Pre-load 3 words into p0 row
  //    buffer, then on the 4th (committing) word assert suspend_valid for a
  //    4-word message (length=2 -> align4=4) on p0 in the EXACT SAME CYCLE!
  //    Net result must be: head advances 0x100 -> 0x104 AND occupancy stays
  //    8 + 4 - 4 = 8 (NOT 4 and NOT 12)!
  top.qrb_ready = 1;
  const std::array<std::uint64_t, 4> third = {
      0x900000009ull, 0xa0000000aull, 0xb0000000bull, 0xc0000000cull};
  for (int lane = 0; lane < 3; ++lane) {
    acceptWord(top, 0, third[lane], "third row word " + std::to_string(lane));
  }
  top.receive_valid = 0b01;
  top.receive_word0 = third[3];
  top.receive_tail = 0b01;
  top.suspend_valid = 1;
  top.suspend_priority = 0;
  top.suspend_message_length = 2; // align4(2) = 4
  top.eval();
  expect(top.receive_ready == 0b01, "simultaneous commit accepted");
  expect(top.suspend_ready && !top.suspend_early, "simultaneous suspend accepted");
  expectRow(top, 0x42, third, "simultaneous commit row address");
  tick(top);
  top.receive_valid = 0;
  top.receive_tail = 0;
  top.suspend_valid = 0;
  top.eval();
  const std::uint32_t p0HeadAfter = static_cast<std::uint32_t>((top.qhl0 >> 10) & 0xfffffu);
  const std::uint32_t p0LenAfter = static_cast<std::uint32_t>(top.qhl0 & 0x3ffu);
  expect(p0HeadAfter == 0x104u, "simultaneous commit+suspend advanced head to 0x104");
  expect(p0LenAfter == 8u, "simultaneous commit+suspend net occupancy is 8 (8+4-4)");

  // 4) 1024-word (qbm = 0x3ff) queue boundary: cap at 1020 without 1024 -> 0 wrap!
  writeQueueReg(top, 0, false, addrWord(0x2000, 0x3ff));
  writeQueueReg(top, 0, true, addrWord(0x2000, 1016));
  top.eval();
  expect((top.queue_full & 0b01) == 0, "not full at 1016");
  // Commit one 2-word (4-word allocated) message -> occupancy = 1020, queue_full = 1.
  acceptWord(top, 0, 0x500440002ull, "1020-cap word 0");
  acceptWord(top, 0, 0x100000099ull, "1020-cap word 1 (tail)", /*tail=*/true);
  top.receive_valid = 0;
  top.receive_tail = 0;
  top.eval();
  expect((top.qhl0 & 0x3ffu) == 1020u, "qhl occupancy reached 1020");
  expect((top.queue_full & 0b01) != 0, "queue_full asserted at 1020");
  // Next message must be backpressured (receive_ready == 0), NOT accepted/wrapped!
  driveWord(top, 0, 0x500440002ull, /*tail=*/true);
  expect((top.receive_ready & 0b01) == 0,
         "1020-word cap backpressures instead of wrapping 1024 -> 0");

  top.final();
  std::cout << "PASS: MDP QRB elastic backpressure, lossless replacement, "
               "priority-1 preemption, short tail-padded row, simultaneous "
               "commit+SUSPEND, and 1024-word (1020 cap) boundary\n";
  return 0;
}

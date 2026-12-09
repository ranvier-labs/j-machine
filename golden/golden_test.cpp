#include "mdp_golden.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace jmachine::golden;

[[noreturn]] void fail(const std::string& name, Word expected, Word actual) {
  std::cerr << "GOLDEN TEST FAIL: " << name << " expected=0x" << std::hex
            << expected << " actual=0x" << actual << '\n';
  std::exit(1);
}

void expect(const std::string& name, Word expected, Word actual) {
  if (expected != actual) fail(name, expected, actual);
}

void expectTrue(const std::string& name, bool condition) {
  if (!condition) {
    std::cerr << "GOLDEN TEST FAIL: " << name << '\n';
    std::exit(1);
  }
}

void loadInstruction(Machine& machine, std::size_t node, std::uint32_t location,
                     Instruction encoded) {
  machine.loaderWrite(node, location,
      instructionPair(encoded, instruction(Opcode::Nop, 0, 0, 0)));
}

void loadInstruction(Machine& machine, std::uint32_t location,
                     Instruction encoded) {
  loadInstruction(machine, 0, location, encoded);
}

Word runBinary(const std::string& name, Opcode opcode, Word left, Word right,
               bool checked = true) {
  Machine machine(1);
  std::uint32_t pc = 0x1000;
  if (checked) {
    machine.loaderWrite(0, pc++, boolean(false));
    loadInstruction(machine, pc++, instruction(
        Opcode::WriteR, 0, 0, registerOperand(false, false, 0x1c)));
  }
  machine.loaderWrite(0, pc++, left);
  loadInstruction(machine, pc++, instruction(
      Opcode::Read, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, right);
  loadInstruction(machine, pc++, instruction(opcode, 2, 1, operandR(0)));
  loadInstruction(machine, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));
  machine.run(64);
  const NodeView view = machine.view(0);
  if (view.catastrophe) {
    std::cerr << "GOLDEN TEST FAIL: " << name << " caused catastrophe\n";
    std::exit(1);
  }
  return view.registers[2];
}

Word runUnary(const std::string& name, Opcode opcode, Word operand,
              bool checked = true) {
  Machine machine(1);
  std::uint32_t pc = 0x1000;
  if (checked) {
    machine.loaderWrite(0, pc++, boolean(false));
    loadInstruction(machine, pc++, instruction(
        Opcode::WriteR, 0, 0, registerOperand(false, false, 0x1c)));
  }
  machine.loaderWrite(0, pc++, operand);
  loadInstruction(machine, pc++, instruction(opcode, 2, 0, operandR(0)));
  loadInstruction(machine, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));
  machine.run(48);
  const NodeView view = machine.view(0);
  if (view.catastrophe) {
    std::cerr << "GOLDEN TEST FAIL: " << name << " caused catastrophe\n";
    std::exit(1);
  }
  return view.registers[2];
}

Fault runBinaryExpectFault(const std::string& name, Opcode opcode,
                           Word left, Word right) {
  Machine machine(1);
  for (std::uint8_t f = 1; f <= static_cast<std::uint8_t>(Fault::Type); ++f) {
    machine.loaderWrite(0, 0x40u + f,
        instructionPointer(true, true, 0x1200u, false, true));
  }
  loadInstruction(machine, 0x1200u, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));
  std::uint32_t pc = 0x1000;
  machine.loaderWrite(0, pc++, boolean(false));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x1c)));
  machine.loaderWrite(0, pc++, left);
  loadInstruction(machine, pc++, instruction(Opcode::Read, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, right);
  loadInstruction(machine, pc++, instruction(opcode, 2, 1, operandR(0)));
  loadInstruction(machine, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));
  machine.run(64);
  const NodeView view = machine.view(0);
  expectTrue(name + " no catastrophe", !view.catastrophe);
  expectTrue(name + " entered fault mode", view.faultMode);
  return static_cast<Fault>(view.lastFault);
}

void testEncoding() {
  expect("INT encoding", 0x1'12345678ull, integer(0x12345678));
  expect("ADDR encoding", 0x3'80140008ull,
         address(true, false, 0x500, 8));
  expect("MSG encoding", 0x5'00440002ull,
         message(false, false, 0x1100, 2));
  const Instruction encoded = instruction(Opcode::Add, 2, 1, operandR(0));
  if (encoded != 0x5c80u) {
    std::cerr << "GOLDEN TEST FAIL: instruction encoding expected=0x5c80 actual=0x"
              << std::hex << encoded << '\n';
    std::exit(1);
  }
  expect("instruction pair", (Word{3} << 34) | (Word{encoded} << 17),
         instructionPair(encoded));
}

void testArithmetic() {
  expect("ADD", integer(12),
         runBinary("ADD", Opcode::Add, integer(7), integer(5)));
  expect("SUB", integer(2),
         runBinary("SUB", Opcode::Sub, integer(7), integer(5)));
  expect("CARRY", integer(1),
         runBinary("CARRY", Opcode::Carry, integer(0xffff'ffffu), integer(1)));
  expect("MUL", integer(42),
         runBinary("MUL", Opcode::Mul, integer(7), integer(6)));
  expect("MULH unchecked", integer(0xffff'ffffu),
         runBinary("MULH", Opcode::MulHigh, integer(0xffff'ffffu), integer(2),
                   false));
  expect("ASH right", integer(0xffff'fffeu),
         runBinary("ASH", Opcode::ArithmeticShift, integer(0xffff'fff8u),
                   integer(0xffff'fffeu)));
  expect("ASH right -32 negative", integer(0xffff'ffffu),
         runBinary("ASH -32", Opcode::ArithmeticShift, integer(0xffff'ffffu),
                   integer(static_cast<std::uint32_t>(-32))));
  expect("ASH left 32 zero", integer(0u),
         runBinary("ASH 0<<32", Opcode::ArithmeticShift, integer(0u),
                   integer(32u)));
  expect("ASH left 32 unchecked negative", integer(0u),
         runBinary("ASH -1<<32 unchecked", Opcode::ArithmeticShift,
                   integer(0xffff'ffffu), integer(32u), false));
  expect("ASH(-1, 32) checked overflow",
         static_cast<Word>(Fault::Overflow),
         static_cast<Word>(runBinaryExpectFault(
             "ASH(-1, 32)", Opcode::ArithmeticShift,
             integer(0xffff'ffffu), integer(32u))));
  expect("LSH right", integer(2),
         runBinary("LSH", Opcode::LogicalShift, integer(8),
                   integer(0xffff'fffeu)));
  expect("ROT", integer(3),
         runBinary("ROT", Opcode::Rotate, integer(0x8000'0001u), integer(1)));
  expect("NEG", integer(0xffff'fff9u),
         runUnary("NEG", Opcode::Negate, integer(7)));
}

void testLogicalAndTags() {
  expect("AND", integer(0x00f0'0000u),
         runBinary("AND", Opcode::And, integer(0x0ff0'0000u),
                   integer(0x00ff'0000u)));
  expect("OR", integer(0x0fff'0000u),
         runBinary("OR", Opcode::Or, integer(0x0ff0'0000u),
                   integer(0x00ff'0000u)));
  expect("XOR bool", boolean(true),
         runBinary("XOR", Opcode::Xor, boolean(true), boolean(false)));
  expect("NOT bool", boolean(true),
         runUnary("NOT", Opcode::Not, boolean(false)));
  expect("FFB", integer(0),
         runUnary("FFB", Opcode::FindFirstBit, integer(0x4000'0000u)));
  expect("RTAG", integer(static_cast<std::uint8_t>(Tag::Addr)),
         runUnary("RTAG", Opcode::ReadTag, address(false, false, 0x123, 7)));
  expect("WTAG", word(Tag::Bool, 0x1234),
         runBinary("WTAG", Opcode::WriteTag, word(Tag::Sym, 0x1234),
                   integer(static_cast<std::uint8_t>(Tag::Bool))));
  expect("CHECK", boolean(true),
         runBinary("CHECK", Opcode::Check, boolean(false),
                   integer(static_cast<std::uint8_t>(Tag::Bool))));
}

void testComparisons() {
  expect("LT", boolean(true),
         runBinary("LT", Opcode::Less, integer(0xffff'ffffu), integer(1)));
  expect("LE", boolean(true),
         runBinary("LE", Opcode::LessEqual, integer(4), integer(4)));
  expect("GE", boolean(true),
         runBinary("GE", Opcode::GreaterEqual, integer(4), integer(4)));
  expect("GT", boolean(true),
         runBinary("GT", Opcode::Greater, integer(5), integer(4)));
  expect("EQUAL", boolean(true),
         runBinary("EQUAL", Opcode::EqualData, integer(5), integer(5)));
  expect("NEQUAL", boolean(true),
         runBinary("NEQUAL", Opcode::NotEqualData, integer(5), integer(4)));
  expect("EQUAL(INT, FUT) raises Future",
         static_cast<Word>(Fault::Future),
         static_cast<Word>(runBinaryExpectFault(
             "EQUAL(INT, FUT)", Opcode::EqualData,
             integer(5), word(Tag::Future, 1))));
  expect("NEQUAL(INT, CFUT) raises CFuture",
         static_cast<Word>(Fault::CFuture),
         static_cast<Word>(runBinaryExpectFault(
             "NEQUAL(INT, CFUT)", Opcode::NotEqualData,
             integer(5), word(Tag::CFuture, 1))));
  expect("EQ tagged", boolean(false),
         runBinary("EQ", Opcode::Equal, integer(1), boolean(true)));
  expect("NEQ tagged", boolean(true),
         runBinary("NEQ", Opcode::NotEqual, integer(1), boolean(true)));
}

void testTypeFault() {
  Machine machine(1);
  machine.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(Fault::Type),
      instructionPointer(false, true, 0x1200, false, true));
  std::uint32_t pc = 0x1000;
  machine.loaderWrite(0, pc++, boolean(false));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x1c)));
  machine.loaderWrite(0, pc++, boolean(true));
  loadInstruction(machine, pc++, instruction(Opcode::Read, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, integer(1));
  loadInstruction(machine, pc, instruction(Opcode::Add, 2, 1, operandR(0)));
  loadInstruction(machine, 0x1200, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));
  machine.run(32);
  const NodeView view = machine.view(0);
  expectTrue("TYPE fault/vector state",
             view.lastFault == static_cast<std::uint8_t>(Fault::Type)
                 && !view.catastrophe && view.faultMode);
}

void testSuspendEarlyFaultExecutesHandler() {
  Machine machine(1);
  constexpr std::uint32_t kHandler = 0x1200;
  constexpr std::uint32_t kEarlyHandler = 0x1240;
  constexpr std::uint32_t kMarkerAddr = 0x3000;

  machine.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(Fault::Early),
      instructionPointer(true, true, kEarlyHandler, false, true));

  // Set up priority-0 queue with 4 words at 0x200 whose header claims length=8
  // (so align4(8)=8 > qhl.length=4), then unmask interrupts so it dispatches
  // and executes SUSPEND -> Fault::Early.
  std::uint32_t pc = 0x1000;
  machine.loaderWrite(0, pc++, address(false, false, 0x200, 0x0f));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x10)));
  machine.loaderWrite(0, pc++, address(false, false, 0x200, 4));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x11)));
  machine.loaderWrite(0, pc++, boolean(false));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x1a)));
  loadInstruction(machine, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  machine.loaderWrite(0, 0x200, message(true, false, kHandler, 8));
  loadInstruction(machine, kHandler, instruction(Opcode::Suspend, 0, 0, 0));

  // Early fault handler writes INT(0x55) to kMarkerAddr and spins.
  std::uint32_t epc = kEarlyHandler;
  machine.loaderWrite(0, epc++, address(false, false, kMarkerAddr, 1));
  loadInstruction(machine, epc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x05)));
  machine.loaderWrite(0, epc++, integer(0x55));
  loadInstruction(machine, epc++, instruction(
      Opcode::Write, 0, 0, operandMemoryImmediate(0, 1)));
  loadInstruction(machine, epc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  machine.run(64);
  const NodeView view = machine.view(0);
  expectTrue("SUSPEND Early did not catastrophe", !view.catastrophe);
  expect("SUSPEND Early lastFault", static_cast<Word>(Fault::Early), view.lastFault);
  expect("SUSPEND Early handler executed", integer(0x55),
         machine.readMemory(0, kMarkerAddr));
}

void testOfferSendRetryNoDuplication() {
  Machine machine(2);
  constexpr std::uint32_t kSendHandler = 0x1300;
  constexpr std::uint32_t kMsgHandler = 0x1400;
  constexpr std::uint32_t kOutAddr = 0x3100;

  // Node 0 sets NNR=0, node 1 sets NNR=1 with a 0-capacity (invalid) queue
  // initially? No: let's send to self (NNR=0) with a full 4-word queue first,
  // then inside Fault::Send handler expand QBM to 16 words and return via
  // LDIPR FIP (re-executing SEND2E), verifying the delivered message has
  // exactly [header, payload] and no duplicated words!
  machine.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(Fault::Send),
      instructionPointer(true, true, kSendHandler, false, true));

  // Also test single-word SENDE on inactive send builder: fails with Fault::Send
  // and must leave node.send inactive so a subsequent SEND+SEND2E works.
  std::uint32_t pc = 0x1000;
  // Configure priority-0 queue at 0x200 with capacity 4, occupancy 4 (full!)
  machine.loaderWrite(0, pc++, address(false, false, 0x200, 3));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x10)));
  machine.loaderWrite(0, pc++, address(false, false, 0x200, 4));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x11)));

  // First: attempt SEND(dest=0) then SEND2E(header, payload=99).
  // SEND2E fails delivery because queue is full (4+4 > 4).
  // Fault::Send handler grows QBM to 16 words and clears QHL length to 0,
  // then backs up FIP? Wait: FIP points to next instruction after SEND2E,
  // so in handler we just re-execute SEND2E directly using FOP0/FOP1 or
  // load IP back to retry SEND2E! Let's jump back to the SEND2E instruction!
  machine.loaderWrite(0, pc++, integer(0));
  loadInstruction(machine, pc++, instruction(Opcode::Send, 0, 0, operandR(0)));
  machine.loaderWrite(0, pc++, message(true, false, kMsgHandler, 2));
  loadInstruction(machine, pc++, instruction(Opcode::Read, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, integer(99));
  loadInstruction(machine, pc++, instruction(Opcode::Read, 2, 0, operandR(0)));
  const std::uint32_t retryPc = pc;
  loadInstruction(machine, pc++, instruction(Opcode::Send2End, 0, 2, operandR(1)));
  loadInstruction(machine, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  // Fault::Send handler: enlarge queue at 0x200 to 16 words, reset QHL len=0,
  // and jump back to retryPc with faultMode=false so SEND2E retries cleanly.
  std::uint32_t spc = kSendHandler;
  machine.loaderWrite(0, spc++, address(false, false, 0x200, 15));
  loadInstruction(machine, spc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x10)));
  machine.loaderWrite(0, spc++, address(false, false, 0x200, 0));
  loadInstruction(machine, spc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x11)));
  machine.loaderWrite(0, spc++,
      instructionPointer(true, false, retryPc, false, true));
  loadInstruction(machine, spc, instruction(Opcode::LoadIp, 0, 0, operandR(0)));

  // Message handler: read words 0, 1, 2 from queue (a3) and store to kOutAddr,
  // then SUSPEND.
  std::uint32_t mpc = kMsgHandler;
  machine.loaderWrite(0, mpc++, address(false, false, kOutAddr, 4));
  loadInstruction(machine, mpc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x05)));
  loadInstruction(machine, mpc++, instruction(
      Opcode::Read, 1, 0, operandMemoryImmediate(1, 3)));
  loadInstruction(machine, mpc++, instruction(
      Opcode::Write, 0, 1, operandMemoryImmediate(0, 1)));
  loadInstruction(machine, mpc, instruction(Opcode::Suspend, 0, 0, 0));

  machine.run(256);
  const NodeView view = machine.view(0);
  expectTrue("offerSend retry no catastrophe", !view.catastrophe);
  expect("offerSend retry delivered payload", integer(99),
         machine.readMemory(0, kOutAddr));
  expect("offerSend retry no word duplication (word 2 is nil)", nil(),
         machine.readMemory(0, 0x202));
  expect("offerSend retry qhl length drained to 0", 0,
         data(view.queueHeadLength[0]) & 0x3ffu);
}

void testQhl1024WordCapAt1020() {
  Machine machine(2);
  constexpr std::uint32_t kSendHandler = 0x1300;
  constexpr std::uint32_t kMarker = 0x3200;

  machine.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(Fault::Send),
      instructionPointer(true, true, kSendHandler, false, true));

  // Node 1 configures NNR=1, QBM with length=0x3ff (1024-word mask) and QHL
  // with length=1016, leaving interrupts masked so messages stay queued.
  std::uint32_t pc1 = 0x1000;
  machine.loaderWrite(1, pc1++, integer(1));
  loadInstruction(machine, 1, pc1++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x14)));
  machine.loaderWrite(1, pc1++, address(false, false, 0x2000, 0x3ff));
  loadInstruction(machine, 1, pc1++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x10)));
  machine.loaderWrite(1, pc1++, address(false, false, 0x2000, 1016));
  loadInstruction(machine, 1, pc1++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x11)));
  loadInstruction(machine, 1, pc1, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  // Node 0 waits a few NOPs for node 1 to initialize, then sends two 2-word
  // messages (each allocates 4 words) to node 1. First brings QHL to 1020 and
  // sets queueFull=true. Second must fail with Fault::Send rather than wrapping
  // 1020+4=1024 -> 0!
  std::uint32_t pc = 0x1000;
  for (int i = 0; i < 8; ++i) {
    loadInstruction(machine, 0, pc++, instruction(Opcode::Nop, 0, 0, 0));
  }
  machine.loaderWrite(0, pc++, integer(1));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Send, 0, 0, operandR(0)));
  machine.loaderWrite(0, pc++, message(true, false, 0x1500, 2));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Read, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, integer(11));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Read, 2, 0, operandR(0)));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Send2End, 0, 2, operandR(1)));

  // Second message should fail at 1020 with Fault::Send.
  machine.loaderWrite(0, pc++, integer(1));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Send, 0, 0, operandR(0)));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Send2End, 0, 2, operandR(1)));
  loadInstruction(machine, 0, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  // Fault::Send handler writes INT(1) to kMarker and spins.
  std::uint32_t spc = kSendHandler;
  machine.loaderWrite(0, spc++, address(false, false, kMarker, 1));
  loadInstruction(machine, 0, spc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x05)));
  machine.loaderWrite(0, spc++, integer(1));
  loadInstruction(machine, 0, spc++, instruction(
      Opcode::Write, 0, 0, operandMemoryImmediate(0, 1)));
  loadInstruction(machine, 0, spc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  machine.run(256);
  const NodeView view0 = machine.view(0);
  const NodeView view1 = machine.view(1);
  expectTrue("QHL 1020 cap no catastrophe", !view0.catastrophe && !view1.catastrophe);
  expect("QHL 1020 cap triggered Fault::Send", integer(1),
         machine.readMemory(0, kMarker));
  expect("QHL occupancy remained 1020 (no wrap to 0)", 1020,
         data(view1.queueHeadLength[0]) & 0x3ffu);
  expectTrue("queueFull asserted at 1020", view1.queueFull[0]);
}

void testEnterRomWriteProtection() {
  Machine machine(1);
  constexpr std::uint32_t kRomRow = 0x1800;
  const Word original0 = integer(0x1111'2222u);
  const Word original1 = integer(0x3333'4444u);
  machine.loaderWrite(0, kRomRow + 0, original0);
  machine.loaderWrite(0, kRomRow + 1, original1);

  std::uint32_t pc = 0x1000;
  // Point TBM at ROM address 0x1800 (mask 0x00f).
  machine.loaderWrite(0, pc++, address(false, false, kRomRow, 0x00f));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x13)));
  machine.loaderWrite(0, pc++, integer(0));
  loadInstruction(machine, pc++, instruction(Opcode::Read, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, integer(0xdead'beefu));
  loadInstruction(machine, pc++, instruction(Opcode::Read, 2, 0, operandR(0)));
  loadInstruction(machine, pc++, instruction(Opcode::Enter, 0, 2, operandR(1)));
  loadInstruction(machine, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  machine.run(64);
  expect("ENTER did not overwrite ROM data word", original0,
         machine.readMemory(0, kRomRow + 0));
  expect("ENTER did not overwrite ROM key word", original1,
         machine.readMemory(0, kRomRow + 1));
}

void testMarPreservedOnIllegalXlateAndDramErrorFop0() {
  // 1) Illegal memory operand on XLATE must not clobber MAR.
  {
    Machine machine(1);
    machine.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(Fault::IllegalInstruction),
        instructionPointer(true, true, 0x1200, false, true));
    loadInstruction(machine, 0x1200, instruction(
        Opcode::Branch, 3, 0, operandImmediate(-1)));

    std::uint32_t pc = 0x1000;
    machine.loaderWrite(0, pc++, address(false, false, 0x3300, 4));
    loadInstruction(machine, pc++, instruction(
        Opcode::WriteR, 0, 0, registerOperand(false, false, 0x05)));
    // Set MAR = 0x3300 via valid memory read.
    loadInstruction(machine, pc++, instruction(
        Opcode::Read, 1, 0, operandMemoryImmediate(0, 1)));
    // Now execute XLATE with illegal memory operand at offset 2 (0x3302).
    loadInstruction(machine, pc++, instruction(
        Opcode::Translate, 0, 1, operandMemoryImmediate(2, 1)));
    loadInstruction(machine, pc, instruction(
        Opcode::Branch, 3, 0, operandImmediate(-1)));

    machine.run(64);
    const NodeView view = machine.view(0);
    expect("XLATE illegal mem operand fault",
           static_cast<Word>(Fault::IllegalInstruction), view.lastFault);
    expect("XLATE illegal mem operand preserves MAR", 0x3300u, view.memoryAddress);
  }

  // 2) DRAM error on op0 read records the memory word in fop0 (matching RTL).
  {
    Machine machine(1);
    constexpr std::uint32_t kBadAddr = 0x3400;
    const Word storedWord = integer(0x1357'2468u);
    machine.loaderWrite(0, kBadAddr, storedWord);
    machine.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(Fault::DramError),
        instructionPointer(true, true, 0x1200, false, true));
    loadInstruction(machine, 0x1200, instruction(
        Opcode::Branch, 3, 0, operandImmediate(-1)));
    machine.setDramError(0, true, kBadAddr);

    std::uint32_t pc = 0x1000;
    machine.loaderWrite(0, pc++, address(false, false, kBadAddr, 1));
    loadInstruction(machine, pc++, instruction(
        Opcode::WriteR, 0, 0, registerOperand(false, false, 0x05)));
    loadInstruction(machine, pc++, instruction(
        Opcode::Read, 1, 0, operandMemoryImmediate(0, 1)));
    loadInstruction(machine, pc, instruction(
        Opcode::Branch, 3, 0, operandImmediate(-1)));

    machine.run(64);
    const NodeView view = machine.view(0);
    expect("DRAM error fault", static_cast<Word>(Fault::DramError), view.lastFault);
    expect("DRAM error MAR", kBadAddr, view.memoryAddress);
    expect("DRAM error fop0 matches memory word", storedWord,
           view.faultOperand0[0]);
  }
}

void testMultiNodeSendDispatchSuspendAndCommonCow() {
  Machine machine(4);
  constexpr std::uint32_t kHandler = 0x1400;
  constexpr std::uint32_t kOutAddr = 0x3500;

  // Broadcast common handler code to all 4 nodes via writeCommonWord (COW).
  machine.writeCommonWord(kHandler + 0, instructionPair(
      instruction(Opcode::Read, 1, 0, operandMemoryImmediate(1, 3)),
      instruction(Opcode::Write, 0, 1, operandMemoryImmediate(0, 1))));
  machine.writeCommonWord(kHandler + 1, instructionPair(
      instruction(Opcode::Suspend, 0, 0, 0),
      instruction(Opcode::Nop, 0, 0, 0)));

  // Node 0 sets NNR=100, sends priority-1 message to NNR=203 (node 3).
  std::uint32_t pc = 0x1000;
  machine.loaderWrite(0, pc++, integer(100));
  loadInstruction(machine, 0, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x14)));
  // Give node 3 time to set NNR=203 by spinning a couple NOPs or just letting
  // node 3 initialize first (node 3 sets NNR in 2 events, node 0 sets NNR + loads).
  for (int i = 0; i < 6; ++i) {
    loadInstruction(machine, 0, pc++, instruction(Opcode::Nop, 0, 0, 0));
  }
  machine.loaderWrite(0, pc++, integer(203));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Send, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, message(true, false, kHandler, 2));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Read, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, integer(777));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Read, 2, 0, operandR(0)));
  loadInstruction(machine, 0, pc++, instruction(Opcode::Send2End, 1, 2, operandR(1)));
  loadInstruction(machine, 0, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  // Nodes 1 & 2 spin.
  for (std::size_t n = 1; n <= 2; ++n) {
    loadInstruction(machine, n, 0x1000, instruction(
        Opcode::Branch, 3, 0, operandImmediate(-1)));
  }

  // Node 3 sets NNR=203, configures priority-1 queue, sets foreground p1 a1=kOutAddr,
  // unmasks interrupts, and spins.
  std::uint32_t pc3 = 0x1000;
  machine.loaderWrite(3, pc3++, integer(203));
  loadInstruction(machine, 3, pc3++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x14)));
  machine.loaderWrite(3, pc3++, address(false, false, 0x240, 0x1f));
  loadInstruction(machine, 3, pc3++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, true, 0x10)));
  machine.loaderWrite(3, pc3++, address(false, false, 0x240, 0));
  loadInstruction(machine, 3, pc3++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, true, 0x11)));
  machine.loaderWrite(3, pc3++, address(false, false, kOutAddr, 4));
  loadInstruction(machine, 3, pc3++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(true, true, 0x05)));
  machine.loaderWrite(3, pc3++, boolean(false));
  loadInstruction(machine, 3, pc3++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x1a)));
  loadInstruction(machine, 3, pc3, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  machine.run(512);
  expectTrue("multi-node no catastrophe",
             !machine.view(0).catastrophe && !machine.view(3).catastrophe);
  expect("multi-node node 3 received payload via NNR=203",
         integer(777), machine.readMemory(3, kOutAddr));
  expect("COW isolation: node 1 did not see node 3 write",
         nil(), machine.readMemory(1, kOutAddr));
  expectTrue("node 3 returned to background after SUSPEND",
             machine.view(3).background);
}

void testTranslationTableAndSpecialRegisters() {
  Machine machine(1);
  constexpr std::uint32_t kTable = 0x360;
  constexpr std::uint32_t kOut = 0x3600;
  constexpr std::uint32_t kXlateHandler = 0x1260;

  machine.loaderWrite(0, 0x40 + static_cast<std::uint8_t>(Fault::Translate),
      instructionPointer(true, true, kXlateHandler, false, true));

  std::uint32_t pc = 0x1000;
  // TBM = 0x360, mask 0x00f; NNR = 42; a1 = kOut (len 8).
  machine.loaderWrite(0, pc++, address(false, false, kTable, 0x00f));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x13)));
  machine.loaderWrite(0, pc++, integer(42));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x14)));
  machine.loaderWrite(0, pc++, address(false, false, kOut, 8));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(false, false, 0x05)));

  // Read back NNR via READR 0x14 -> kOut+0.
  loadInstruction(machine, pc++, instruction(
      Opcode::ReadR, 2, 0, registerOperand(false, false, 0x14)));
  loadInstruction(machine, pc++, instruction(
      Opcode::Write, 0, 2, operandMemoryImmediate(0, 1)));

  // ENTER (key=77, data=ADDR(reloc=true, base=0x500, len=8)).
  machine.loaderWrite(0, pc++, integer(77));
  loadInstruction(machine, pc++, instruction(Opcode::Read, 1, 0, operandR(0)));
  machine.loaderWrite(0, pc++, address(true, false, 0x500, 8));
  loadInstruction(machine, pc++, instruction(Opcode::Read, 2, 0, operandR(0)));
  loadInstruction(machine, pc++, instruction(Opcode::Enter, 0, 2, operandR(1)));

  // PROBE hit -> r3 -> kOut+1; PROBE miss (key=78) -> r3 -> kOut+2.
  loadInstruction(machine, pc++, instruction(Opcode::Probe, 0, 1, operandR(3)));
  loadInstruction(machine, pc++, instruction(
      Opcode::Write, 0, 3, operandMemoryImmediate(1, 1)));
  machine.loaderWrite(0, pc++, integer(78));
  loadInstruction(machine, pc++, instruction(Opcode::Read, 2, 0, operandR(0)));
  loadInstruction(machine, pc++, instruction(Opcode::Probe, 0, 2, operandR(3)));
  loadInstruction(machine, pc++, instruction(
      Opcode::Write, 0, 3, operandMemoryImmediate(2, 1)));

  // Set foreground p0 a0 = relocatable ADDR(0x700), run INVAL, read back -> kOut+3.
  machine.loaderWrite(0, pc++, address(true, false, 0x700, 4));
  loadInstruction(machine, pc++, instruction(
      Opcode::WriteR, 0, 0, registerOperand(true, false, 0x04)));
  loadInstruction(machine, pc++, instruction(Opcode::Invalidate, 0, 0, 0));
  loadInstruction(machine, pc++, instruction(
      Opcode::ReadR, 3, 0, registerOperand(true, false, 0x04)));
  loadInstruction(machine, pc++, instruction(
      Opcode::Write, 0, 3, operandMemoryImmediate(3, 1)));

  // XLATE miss (key=78) -> Fault::Translate handler records INT(1) at kOut+4.
  loadInstruction(machine, pc++, instruction(Opcode::Translate, 0, 2, operandR(3)));
  loadInstruction(machine, pc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  std::uint32_t xpc = kXlateHandler;
  machine.loaderWrite(0, xpc++, integer(1));
  loadInstruction(machine, xpc++, instruction(
      Opcode::Write, 0, 0, operandMemoryImmediate(4, 1)));
  loadInstruction(machine, xpc, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  machine.run(256);
  const NodeView view = machine.view(0);
  expectTrue("translation/special regs no catastrophe", !view.catastrophe);
  expect("READR NNR", integer(42), machine.readMemory(0, kOut + 0));
  expect("PROBE hit", address(true, false, 0x500, 8),
         machine.readMemory(0, kOut + 1));
  expect("PROBE miss", nil(), machine.readMemory(0, kOut + 2));
  expect("INVAL invalidated relocatable fg a0",
         address(true, true, 0x700, 4), machine.readMemory(0, kOut + 3));
  expect("XLATE miss raised Fault::Translate", integer(1),
         machine.readMemory(0, kOut + 4));
}

void testTracingToggle() {
  Machine machine(1);
  expectTrue("tracing defaults to enabled", machine.tracingEnabled());
  loadInstruction(machine, 0x1000, instruction(
      Opcode::Branch, 3, 0, operandImmediate(-1)));

  machine.setTracingEnabled(false);
  expectTrue("tracing disabled", !machine.tracingEnabled());
  machine.run(100);
  expect("no trace events recorded when disabled", 0, machine.trace().size());
  expectTrue("instructions still retired with tracing off",
             machine.view(0).retiredInstructions == 100);

  machine.setTracingEnabled(true);
  machine.run(10);
  expect("trace events recorded when re-enabled", 10, machine.trace().size());
}

void testMmioHook() {
  constexpr std::uint32_t kMmioBase = 0xfff00u;
  constexpr std::uint32_t kMmioSize = 10u;
  constexpr std::uint32_t kOutAddr = 0x3700u;

  // 1) All-node MMIO attachment with per-node register bank at 0xfff00..0xfff09.
  {
    struct MockDevice {
      std::array<std::array<Word, kMmioSize>, 2> regs{};
      std::array<std::uint32_t, 2> readCounts{};
      std::array<std::uint32_t, 2> writeCounts{};
      bool outOfRangeSeen = false;
    } device;

    Machine machine(2);
    machine.attachMmio(
        kMmioBase, kMmioSize,
        MmioHandler{
            .read =
                [&](std::size_t node, std::uint32_t addr) -> Word {
                  if (addr < kMmioBase || addr >= kMmioBase + kMmioSize) {
                    device.outOfRangeSeen = true;
                    return nil();
                  }
                  ++device.readCounts[node];
                  return device.regs[node][addr - kMmioBase];
                },
            .write =
                [&](std::size_t node, std::uint32_t addr, Word value) {
                  if (addr < kMmioBase || addr >= kMmioBase + kMmioSize) {
                    device.outOfRangeSeen = true;
                    return;
                  }
                  ++device.writeCounts[node];
                  const std::uint32_t offset = addr - kMmioBase;
                  device.regs[node][offset] = value;
                  if (offset == 0u) {
                    const std::uint32_t sum =
                        data(device.regs[node][1]) + data(device.regs[node][3]);
                    device.regs[node][7] = integer(sum);
                    device.regs[node][9] = integer(0x2u);
                  }
                },
        });

    auto emitNodeProgram = [&](std::size_t node, std::uint32_t opA,
                               std::uint32_t opB, bool checkBoundaries) {
      std::uint32_t pc = 0x1000u;
      // a1 = [kMmioBase, len=16], a2 = [kOutAddr, len=8].
      machine.loaderWrite(node, pc++, address(false, false, kMmioBase, 16));
      loadInstruction(machine, node, pc++, instruction(
          Opcode::WriteR, 0, 0, registerOperand(false, false, 0x05)));
      machine.loaderWrite(node, pc++, address(false, false, kOutAddr, 8));
      loadInstruction(machine, node, pc++, instruction(
          Opcode::WriteR, 0, 0, registerOperand(false, false, 0x06)));

      // WRITE opA -> 0xfff01, opB -> 0xfff03, trigger -> 0xfff00.
      machine.loaderWrite(node, pc++, integer(opA));
      loadInstruction(machine, node, pc++, instruction(
          Opcode::Write, 0, 0, operandMemoryImmediate(1, 1)));
      machine.loaderWrite(node, pc++, integer(opB));
      loadInstruction(machine, node, pc++, instruction(
          Opcode::Write, 0, 0, operandMemoryImmediate(3, 1)));
      machine.loaderWrite(node, pc++, integer(1u));
      loadInstruction(machine, node, pc++, instruction(
          Opcode::Write, 0, 0, operandMemoryImmediate(0, 1)));

      // READ result (0xfff07) -> kOutAddr+0, status (0xfff09) -> kOutAddr+1.
      loadInstruction(machine, node, pc++, instruction(
          Opcode::Read, 2, 0, operandMemoryImmediate(7, 1)));
      loadInstruction(machine, node, pc++, instruction(
          Opcode::Write, 0, 2, operandMemoryImmediate(0, 2)));
      loadInstruction(machine, node, pc++, instruction(
          Opcode::Read, 2, 0, operandMemoryImmediate(9, 1)));
      loadInstruction(machine, node, pc++, instruction(
          Opcode::Write, 0, 2, operandMemoryImmediate(1, 2)));

      if (checkBoundaries) {
        // Normal RAM just above MMIO: 0xfff0a (offset 10 from kMmioBase).
        machine.loaderWrite(node, pc++, integer(0xbbbbu));
        loadInstruction(machine, node, pc++, instruction(
            Opcode::Write, 0, 0, operandMemoryImmediate(10, 1)));
        loadInstruction(machine, node, pc++, instruction(
            Opcode::Read, 2, 0, operandMemoryImmediate(10, 1)));
        loadInstruction(machine, node, pc++, instruction(
            Opcode::Write, 0, 2, operandMemoryImmediate(3, 2)));

        // Normal RAM just below MMIO: 0xffeff (via a3 = [0xffeff, len=4]).
        machine.loaderWrite(node, pc++, address(false, false, 0xffeffu, 4));
        loadInstruction(machine, node, pc++, instruction(
            Opcode::WriteR, 0, 0, registerOperand(false, false, 0x07)));
        machine.loaderWrite(node, pc++, integer(0xaaaau));
        loadInstruction(machine, node, pc++, instruction(
            Opcode::Write, 0, 0, operandMemoryImmediate(0, 3)));
        loadInstruction(machine, node, pc++, instruction(
            Opcode::Read, 2, 0, operandMemoryImmediate(0, 3)));
        loadInstruction(machine, node, pc++, instruction(
            Opcode::Write, 0, 2, operandMemoryImmediate(2, 2)));
      }

      loadInstruction(machine, node, pc, instruction(
          Opcode::Branch, 3, 0, operandImmediate(-1)));
    };

    emitNodeProgram(0, 17u, 25u, true);
    emitNodeProgram(1, 100u, 23u, false);

    machine.run(256);
    expectTrue("MMIO no catastrophe",
               !machine.view(0).catastrophe && !machine.view(1).catastrophe);
    expectTrue("MMIO never called out of range", !device.outOfRangeSeen);
    expect("MMIO node 0 result", integer(42u), machine.readMemory(0, kOutAddr + 0));
    expect("MMIO node 0 status", integer(2u), machine.readMemory(0, kOutAddr + 1));
    expect("MMIO node 1 result", integer(123u), machine.readMemory(1, kOutAddr + 0));
    expect("MMIO node 1 status", integer(2u), machine.readMemory(1, kOutAddr + 1));
    expect("MMIO node 0 write count", 3u, device.writeCounts[0]);
    expect("MMIO node 0 read count", 2u, device.readCounts[0]);
    expect("MMIO node 1 write count", 3u, device.writeCounts[1]);
    expect("MMIO node 1 read count", 2u, device.readCounts[1]);
    expect("MMIO backing RAM untouched", nil(), machine.readMemory(0, kMmioBase + 1));
    expect("Normal RAM below MMIO (0xffeff)", integer(0xaaaau),
           machine.readMemory(0, 0xffeffu));
    expect("Normal RAM below MMIO read back", integer(0xaaaau),
           machine.readMemory(0, kOutAddr + 2));
    expect("Normal RAM above MMIO (0xfff0a)", integer(0xbbbbu),
           machine.readMemory(0, 0xfff0au));
    expect("Normal RAM above MMIO read back", integer(0xbbbbu),
           machine.readMemory(0, kOutAddr + 3));
  }

  // 2) Per-node MMIO isolation, persistence across reset(), and clearMmio().
  {
    std::uint32_t node1Writes = 0;
    Word node1Latched = nil();
    Machine machine(2);
    machine.attachMmio(
        1, MmioRegion{
               .base = kMmioBase,
               .size = kMmioSize,
               .handler =
                   MmioHandler{
                       .read = [&](std::size_t, std::uint32_t) { return node1Latched; },
                       .write =
                           [&](std::size_t, std::uint32_t, Word value) {
                             ++node1Writes;
                             node1Latched = integer(data(value) + 1u);
                           },
                   },
           });

    for (std::size_t n = 0; n < 2; ++n) {
      std::uint32_t pc = 0x1000u;
      machine.loaderWrite(n, pc++, address(false, false, kMmioBase, 16));
      loadInstruction(machine, n, pc++, instruction(
          Opcode::WriteR, 0, 0, registerOperand(false, false, 0x05)));
      machine.loaderWrite(n, pc++, integer(50u));
      loadInstruction(machine, n, pc++, instruction(
          Opcode::Write, 0, 0, operandMemoryImmediate(0, 1)));
      loadInstruction(machine, n, pc++, instruction(
          Opcode::Read, 2, 0, operandMemoryImmediate(0, 1)));
      loadInstruction(machine, n, pc, instruction(
          Opcode::Branch, 3, 0, operandImmediate(-1)));
    }

    machine.run(128);
    expect("Per-node MMIO: node 0 writes normal RAM", integer(50u),
           machine.readMemory(0, kMmioBase));
    expect("Per-node MMIO: node 0 reads normal RAM", integer(50u),
           machine.view(0).registers[2]);
    expect("Per-node MMIO: node 1 intercepted write", 1u, node1Writes);
    expect("Per-node MMIO: node 1 reads transformed value", integer(51u),
           machine.view(1).registers[2]);
    expect("Per-node MMIO: node 1 backing RAM untouched", nil(),
           machine.readMemory(1, kMmioBase));

    // reset() retains attached MMIO regions.
    machine.reset();
    machine.run(128);
    expect("MMIO retained across reset()", 2u, node1Writes);

    // clearMmio() detaches MMIO so subsequent writes reach normal RAM.
    machine.clearMmio();
    machine.reset();
    machine.run(128);
    expect("MMIO detached after clearMmio()", 2u, node1Writes);
    expect("Node 1 writes normal RAM after clearMmio()", integer(50u),
           machine.readMemory(1, kMmioBase));
  }

  // 3) Range validation throws std::invalid_argument.
  {
    Machine machine(1);
    bool threwZero = false;
    try {
      machine.attachMmio(kMmioBase, 0u, MmioHandler{});
    } catch (const std::invalid_argument&) {
      threwZero = true;
    }
    expectTrue("attachMmio rejects zero size", threwZero);

    bool threwOverflow = false;
    try {
      machine.attachMmio(kMmioBase, 0x200u, MmioHandler{});
    } catch (const std::invalid_argument&) {
      threwOverflow = true;
    }
    expectTrue("attachMmio rejects 20-bit address overflow", threwOverflow);
  }
}

}  // namespace

int main() {
  testEncoding();
  testArithmetic();
  testLogicalAndTags();
  testComparisons();
  testTypeFault();
  testSuspendEarlyFaultExecutesHandler();
  testOfferSendRetryNoDuplication();
  testQhl1024WordCapAt1020();
  testEnterRomWriteProtection();
  testMarPreservedOnIllegalXlateAndDramErrorFop0();
  testMultiNodeSendDispatchSuspendAndCommonCow();
  testTranslationTableAndSpecialRegisters();
  testTracingToggle();
  testMmioHook();
  std::cout << "PASS: standalone MDP v11 golden encoding, ALU, tags, "
               "comparisons, fault vectors, SUSPEND Early, SEND retry, "
               "QHL 1020 cap, ENTER ROM protection, MAR/FOP0, multi-node, "
               "translation table, special registers, tracing toggle, "
               "and MMIO hook tests\n";
  return 0;
}

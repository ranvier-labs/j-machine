#include "Vj_fpu_mmio.h"
#include "Vj_fpu_mmio_hardfloat.h"
#include "verilated.h"

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

double sc_time_stamp() { return 0.0; }

namespace {

constexpr std::uint32_t kBase = 0xfff00;
constexpr std::uint64_t kIntTag = std::uint64_t{1} << 32;
constexpr std::uint32_t kStart = std::uint32_t{1} << 31;
constexpr std::uint32_t kTininessAfter = std::uint32_t{1} << 9;
constexpr std::uint32_t kStatusBusy = 1u << 0;
constexpr std::uint32_t kStatusDone = 1u << 1;
constexpr std::uint32_t kStatusWriteError = 1u << 11;

[[noreturn]] void fail(const std::string& message) {
  std::cerr << "FPU MMIO TEST FAIL: " << message << '\n';
  std::exit(1);
}

std::uint64_t intWord(std::uint32_t value) { return kIntTag | value; }

struct MemoryResponse {
  std::uint64_t word;
  bool error;
};

class Fixture {
 public:
  Fixture() : dut_{std::make_unique<Vj_fpu_mmio_hardfloat>(&context_)} {
    dut_->clk = 0;
    dut_->reset = 1;
    dut_->memory_request_valid = 0;
    dut_->memory_request_write = 0;
    dut_->memory_request_address = kBase;
    dut_->memory_request_wdata = intWord(0);
    for (int i = 0; i < 3; ++i) tick();
    dut_->reset = 0;
    tick();
  }

  MemoryResponse transact(bool write, std::uint32_t address,
                          std::uint64_t word = intWord(0)) {
    dut_->memory_request_write = write;
    dut_->memory_request_address = address;
    dut_->memory_request_wdata = word;
    dut_->memory_request_valid = 1;
    for (int cycles = 0; !dut_->memory_request_ready; ++cycles) {
      if (cycles == 512) fail("memory request remained stalled");
      tick();
    }
    tick();
    dut_->memory_request_valid = 0;
    for (int cycles = 0; !dut_->memory_response_valid; ++cycles) {
      if (cycles == 512) fail("memory response did not arrive");
      tick();
    }
    MemoryResponse response{dut_->memory_response_rdata,
                            static_cast<bool>(dut_->memory_response_error)};
    tick();
    return response;
  }

  void write(std::uint32_t offset, std::uint32_t value) {
    const MemoryResponse response =
        transact(true, kBase + offset, intWord(value));
    if (response.error) fail("valid MMIO write returned an error");
  }

  std::uint32_t read(std::uint32_t offset) {
    const MemoryResponse response = transact(false, kBase + offset);
    if (response.error) fail("valid MMIO read returned an error");
    if ((response.word >> 32) != 1) fail("MMIO read did not return an INT word");
    return static_cast<std::uint32_t>(response.word);
  }

  std::uint32_t waitDone() {
    for (int polls = 0; polls < 128; ++polls) {
      const std::uint32_t status = read(9);
      if (status & kStatusDone) return status;
    }
    fail("operation did not set done");
  }

  void verifyReadyIndependentOfInputs() {
    dut_->memory_request_valid = 0;
    dut_->eval();
    const int baseReady = dut_->memory_request_ready;
    dut_->memory_request_valid = 1;
    dut_->memory_request_write = 1;
    dut_->memory_request_address = kBase;
    dut_->memory_request_wdata = intWord(kStart | kTininessAfter);
    dut_->eval();
    if (dut_->memory_request_ready != baseReady) {
      fail("memory_request_ready depended combinationally on valid/write/wdata");
    }
    dut_->memory_request_valid = 0;
    dut_->eval();
  }

 private:
  void tick() {
    dut_->clk = 0;
    dut_->eval();
    context_.timeInc(1);
    dut_->clk = 1;
    dut_->eval();
    context_.timeInc(1);
  }

  VerilatedContext context_;
  std::unique_ptr<Vj_fpu_mmio_hardfloat> dut_;
};

std::uint32_t f32Bits(float value) {
  return std::bit_cast<std::uint32_t>(value);
}

std::uint64_t f64Bits(double value) {
  return std::bit_cast<std::uint64_t>(value);
}

void runBinary32Add(Fixture& fixture) {
  fixture.write(1, f32Bits(12.5f));
  fixture.write(3, f32Bits(-2.25f));
  fixture.write(0, kStart | kTininessAfter);
  const std::uint32_t status = fixture.waitDone();
  if ((status & kStatusBusy) || ((status >> 2) & 0x1f) != 0) {
    fail("binary32 add status is not done/exact");
  }
  if (fixture.read(7) != f32Bits(10.25f) || fixture.read(8) != 0) {
    fail("binary32 add MMIO result mismatch");
  }
  fixture.write(9, kStatusDone);
  if (fixture.read(9) & kStatusDone) fail("status write-one-to-clear failed");
}

void runBinary64Divide(Fixture& fixture) {
  const std::uint64_t a = f64Bits(7.0);
  const std::uint64_t b = f64Bits(2.0);
  fixture.write(1, static_cast<std::uint32_t>(a));
  fixture.write(2, static_cast<std::uint32_t>(a >> 32));
  fixture.write(3, static_cast<std::uint32_t>(b));
  fixture.write(4, static_cast<std::uint32_t>(b >> 32));
  fixture.write(0, kStart | kTininessAfter | (1u << 5) | 4u);
  const std::uint32_t status = fixture.waitDone();
  if (((status >> 2) & 0x1f) != 0) fail("binary64 divide raised flags");
  const std::uint64_t result = std::uint64_t{fixture.read(7)} |
                               (std::uint64_t{fixture.read(8)} << 32);
  if (result != f64Bits(3.5)) fail("binary64 divide MMIO result mismatch");
}

void runErrorChecks(Fixture& fixture) {
  // Establish a known prior CONTROL value (binary64 DIV, tininess after).
  const std::uint32_t priorControl = kTininessAfter | (1u << 5) | 4u;
  fixture.write(0, priorControl);
  if (fixture.read(0) != priorControl) {
    fail("CONTROL register did not retain written value");
  }

  // Non-INT tag write rejected.
  MemoryResponse response = fixture.transact(true, kBase + 1, 0x200000000ull);
  if (!response.error) fail("non-INT operand write was accepted");

  // Out-of-range read rejected.
  response = fixture.transact(false, kBase + 10);
  if (!response.error) fail("out-of-range MMIO read was accepted");

  // Reserved operation start rejected and MUST NOT clobber prior control_reg.
  response =
      fixture.transact(true, kBase, intWord(kStart | kTininessAfter | 31u));
  if (!response.error) fail("reserved operation was accepted");
  if (fixture.read(9) & kStatusBusy) {
    fail("invalid operation left the service busy");
  }
  if (fixture.read(0) != priorControl) {
    fail("invalid operation start clobbered prior control_reg");
  }

  // Invalid rounding modes 3'b101 (5) and 3'b111 (7) rejected without clobbering.
  for (std::uint32_t badRnd : {5u, 7u}) {
    response = fixture.transact(
        true, kBase, intWord(kStart | kTininessAfter | (badRnd << 6) | 0u));
    if (!response.error) {
      fail("invalid rounding mode " + std::to_string(badRnd) + " was accepted");
    }
    if (fixture.read(9) & kStatusBusy) {
      fail("invalid rounding mode left the service busy");
    }
    if (fixture.read(0) != priorControl) {
      fail("invalid rounding mode start clobbered prior control_reg");
    }
  }

  // Read-only RESULT_LOW (7) and RESULT_HIGH (8) writes rejected.
  const std::uint32_t savedResLow = fixture.read(7);
  const std::uint32_t savedResHigh = fixture.read(8);
  response = fixture.transact(true, kBase + 7, intWord(0xdeadbeefu));
  if (!response.error) fail("write to read-only RESULT_LOW was accepted");
  response = fixture.transact(true, kBase + 8, intWord(0xcafebabeu));
  if (!response.error) fail("write to read-only RESULT_HIGH was accepted");
  if (fixture.read(7) != savedResLow || fixture.read(8) != savedResHigh) {
    fail("rejected writes corrupted RESULT registers");
  }

  // Verify sticky write_error (STATUS[11]) is set and clears via W1C.
  if (!(fixture.read(9) & kStatusWriteError)) {
    fail("sticky write_error bit STATUS[11] was not set after write errors");
  }
  fixture.write(9, kStatusWriteError);
  if (fixture.read(9) & kStatusWriteError) {
    fail("sticky write_error bit STATUS[11] did not clear via W1C");
  }
}

void runBusyStartAndConcurrentWriteTest(Fixture& fixture) {
  const std::uint64_t a = f64Bits(9.0);
  const std::uint64_t b = f64Bits(2.0);
  fixture.write(1, static_cast<std::uint32_t>(a));
  fixture.write(2, static_cast<std::uint32_t>(a >> 32));
  fixture.write(3, static_cast<std::uint32_t>(b));
  fixture.write(4, static_cast<std::uint32_t>(b >> 32));
  const std::uint32_t divControl = kTininessAfter | (1u << 5) | 4u;
  fixture.write(0, kStart | divControl);

  // Immediately verify memory_request_ready is NOT combinationally gated by start/busy.
  fixture.verifyReadyIndependentOfInputs();

  // Attempting to start another operation while busy must return error immediately
  // without stalling and without clobbering control_reg or the in-flight DIV.
  const MemoryResponse busyStart =
      fixture.transact(true, kBase, intWord(kStart | kTininessAfter | 0u));
  if (!busyStart.error) {
    fail("start while busy did not report error");
  }
  if (fixture.read(0) != divControl) {
    fail("busy start attempt clobbered control_reg");
  }

  // Overwrite operand registers while DIV is still executing; in-flight DIV must
  // still produce 9.0 / 2.0 = 4.5.
  fixture.write(1, f32Bits(999.0f));
  fixture.write(3, f32Bits(111.0f));

  const std::uint32_t status = fixture.waitDone();
  if (((status >> 2) & 0x1f) != 0) fail("in-flight binary64 div raised flags");
  const std::uint64_t result = std::uint64_t{fixture.read(7)} |
                               (std::uint64_t{fixture.read(8)} << 32);
  if (result != f64Bits(4.5)) {
    fail("concurrent operand writes corrupted in-flight binary64 divide");
  }
  fixture.write(9, kStatusDone | kStatusWriteError);
}

void runBackpressuredLaunchIsolationTest() {
  // Directly exercise j_fpu_mmio with service_request_ready held low so
  // service_request_valid && !service_request_ready spans multiple cycles while
  // software writes OPERAND_A/B/C and CONTROL. Both our explicit checks and the
  // SVA property `request_held_until_accepted` must pass!
  VerilatedContext context;
  auto dut = std::make_unique<Vj_fpu_mmio>(&context);
  auto tick = [&]() {
    dut->clk = 0;
    dut->eval();
    context.timeInc(1);
    dut->clk = 1;
    dut->eval();
    context.timeInc(1);
  };
  auto mmioTransact = [&](bool write, std::uint32_t offset,
                          std::uint64_t word = intWord(0)) -> MemoryResponse {
    dut->memory_request_write = write;
    dut->memory_request_address = kBase + offset;
    dut->memory_request_wdata = word;
    dut->memory_request_valid = 1;
    for (int i = 0; !dut->memory_request_ready; ++i) {
      if (i == 64) fail("direct MMIO stalled");
      tick();
    }
    tick();
    dut->memory_request_valid = 0;
    for (int i = 0; !dut->memory_response_valid; ++i) {
      if (i == 64) fail("direct MMIO missing response");
      tick();
    }
    MemoryResponse resp{dut->memory_response_rdata,
                        static_cast<bool>(dut->memory_response_error)};
    tick();
    return resp;
  };

  dut->clk = 0;
  dut->reset = 1;
  dut->memory_request_valid = 0;
  dut->service_request_ready = 0;
  dut->service_response_valid = 0;
  dut->service_response_result = 0;
  dut->service_response_exception_flags = 0;
  dut->service_response_compare = 0;
  for (int i = 0; i < 3; ++i) tick();
  dut->reset = 0;
  tick();

  const std::uint64_t origA = 0x1122334455667788ull;
  const std::uint64_t origB = 0x99aabbccddeeff00ull;
  const std::uint64_t origC = 0x0123456789abcdefull;
  const std::uint32_t origCtrl = kTininessAfter | (2u << 6) | (1u << 5) | 3u;  // FMA, f64, round_min

  if (mmioTransact(true, 1, intWord(static_cast<std::uint32_t>(origA))).error) fail("write A low");
  if (mmioTransact(true, 2, intWord(static_cast<std::uint32_t>(origA >> 32))).error) fail("write A high");
  if (mmioTransact(true, 3, intWord(static_cast<std::uint32_t>(origB))).error) fail("write B low");
  if (mmioTransact(true, 4, intWord(static_cast<std::uint32_t>(origB >> 32))).error) fail("write B high");
  if (mmioTransact(true, 5, intWord(static_cast<std::uint32_t>(origC))).error) fail("write C low");
  if (mmioTransact(true, 6, intWord(static_cast<std::uint32_t>(origC >> 32))).error) fail("write C high");

  // Launch while service_request_ready == 0!
  if (mmioTransact(true, 0, intWord(kStart | origCtrl)).error) fail("launch FMA");
  if (!dut->service_request_valid) fail("service_request_valid did not assert");

  // Overwrite EVERY operand register and CONTROL (without start) while
  // service_request_valid && !service_request_ready!
  if (mmioTransact(true, 1, intWord(0xaaaa1111u)).error) fail("overwrite A low");
  if (mmioTransact(true, 2, intWord(0xaaaa2222u)).error) fail("overwrite A high");
  if (mmioTransact(true, 3, intWord(0xbbbb1111u)).error) fail("overwrite B low");
  if (mmioTransact(true, 4, intWord(0xbbbb2222u)).error) fail("overwrite B high");
  if (mmioTransact(true, 5, intWord(0xcccc1111u)).error) fail("overwrite C low");
  if (mmioTransact(true, 6, intWord(0xcccc2222u)).error) fail("overwrite C high");
  if (mmioTransact(true, 0, intWord(0u)).error) fail("overwrite CONTROL without start");

  // Verify the stalled service_request_* ports STILL hold the exact launched request!
  if (!dut->service_request_valid ||
      dut->service_request_operation != 3u ||
      dut->service_request_format != 1u ||
      dut->service_request_rounding != 2u ||
      dut->service_request_tininess_after_rounding != 1u ||
      dut->service_request_a != origA ||
      dut->service_request_b != origB ||
      dut->service_request_c != origC) {
    fail("MMIO writes mutated stalled service_request_* ports");
  }

  // Now accept the service request and return a response.
  dut->service_request_ready = 1;
  tick();
  dut->service_request_ready = 0;
  if (dut->service_request_valid) fail("accepted service_request_valid stayed high");

  dut->service_response_valid = 1;
  dut->service_response_result = 0xfeedfacecafebeefull;
  dut->service_response_exception_flags = 0b00001;
  dut->service_response_compare = 0;
  tick();
  dut->service_response_valid = 0;
  tick();

  const std::uint32_t resLo = static_cast<std::uint32_t>(mmioTransact(false, 7).word);
  const std::uint32_t resHi = static_cast<std::uint32_t>(mmioTransact(false, 8).word);
  if (resLo != 0xcafebeefu || resHi != 0xfeedfaceu) {
    fail("direct MMIO response result mismatch");
  }
  // Confirm the overwritten staging registers preserved the new values for op #2.
  if (static_cast<std::uint32_t>(mmioTransact(false, 1).word) != 0xaaaa1111u ||
      static_cast<std::uint32_t>(mmioTransact(false, 0).word) != 0u) {
    fail("staged operand/control registers did not keep post-launch writes");
  }
}

}  // namespace

int main(int argc, char** argv) {
  Verilated::commandArgs(argc, argv);
  Fixture fixture;
  runBinary32Add(fixture);
  runBinary64Divide(fixture);
  runErrorChecks(fixture);
  runBusyStartAndConcurrentWriteTest(fixture);
  runBackpressuredLaunchIsolationTest();
  std::cout << "PASS: tagged-word floating-point MMIO ABI, launch isolation, "
               "error handling, and HardFloat backend\n";
  return 0;
}

#include "Vj_fpu_hardfloat.h"
#include "verilated.h"

extern "C" {
#include "softfloat.h"
}

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <string>

double sc_time_stamp() { return 0.0; }

namespace {

enum Operation : std::uint8_t {
  Add = 0,
  Sub = 1,
  Mul = 2,
  Fma = 3,
  Div = 4,
  Sqrt = 5,
  Compare = 6,
  I32ToFloat = 7,
  U32ToFloat = 8,
  FloatToI32 = 9,
  FloatToU32 = 10,
  F32ToF64 = 11,
  F64ToF32 = 12,
};

enum Format : std::uint8_t { Binary32 = 0, Binary64 = 1 };

constexpr std::array<std::uint8_t, 6> kAllRoundingModes = {
    softfloat_round_near_even,
    softfloat_round_minMag,
    softfloat_round_min,
    softfloat_round_max,
    softfloat_round_near_maxMag,
    softfloat_round_odd,
};

struct Result {
  std::uint64_t bits;
  std::uint8_t flags;
  std::uint8_t compare;
};

[[noreturn]] void fail(const std::string& message) {
  std::cerr << "HARDFLOAT TEST FAIL: " << message << '\n';
  std::exit(1);
}

std::string hex(std::uint64_t value) {
  std::ostringstream out;
  out << "0x" << std::hex << value;
  return out.str();
}

bool isNaN32(std::uint32_t bits) {
  return (bits & 0x7f800000u) == 0x7f800000u && (bits & 0x007fffffu) != 0;
}

bool isNaN64(std::uint64_t bits) {
  return (bits & 0x7ff0000000000000ull) == 0x7ff0000000000000ull &&
         (bits & 0x000fffffffffffffull) != 0;
}

class Fixture {
 public:
  Fixture() : dut_{std::make_unique<Vj_fpu_hardfloat>(&context_)} {
    dut_->clk = 0;
    dut_->reset = 1;
    dut_->request_valid = 0;
    dut_->response_ready = 0;
    dut_->request_operation = Add;
    dut_->request_format = Binary32;
    dut_->request_rounding = softfloat_round_near_even;
    dut_->request_tininess_after_rounding = 1;
    dut_->request_a = 0;
    dut_->request_b = 0;
    dut_->request_c = 0;
    for (int i = 0; i < 3; ++i) tick();
    dut_->reset = 0;
    tick();
  }

  Result run(Operation operation, Format format, std::uint64_t a,
             std::uint64_t b = 0, std::uint64_t c = 0,
             std::uint8_t rounding = softfloat_round_near_even,
             bool tininessAfterRounding = true,
             bool perturbInputsWhileBusy = false) {
    dut_->request_operation = operation;
    dut_->request_format = format;
    dut_->request_rounding = rounding;
    dut_->request_tininess_after_rounding = tininessAfterRounding ? 1 : 0;
    dut_->request_a = a;
    dut_->request_b = b;
    dut_->request_c = c;
    dut_->request_valid = 1;

    for (int cycles = 0; !dut_->request_ready; ++cycles) {
      if (cycles == 512) fail("request did not become ready");
      tick();
    }
    tick();
    dut_->request_valid = 0;

    if (perturbInputsWhileBusy) {
      // Mutate every request port while the operation is in flight to verify
      // latching of tininess_after_rounding, rounding, op, format, and operands.
      dut_->request_tininess_after_rounding = tininessAfterRounding ? 0 : 1;
      dut_->request_rounding = (rounding == softfloat_round_min)
                                   ? softfloat_round_max
                                   : softfloat_round_min;
      dut_->request_operation = (operation == Div) ? Sqrt : Div;
      dut_->request_format = (format == Binary32) ? Binary64 : Binary32;
      dut_->request_a = ~a;
      dut_->request_b = ~b;
      dut_->request_c = ~c;
    }

    for (int cycles = 0; !dut_->response_valid; ++cycles) {
      if (cycles == 512) fail("response did not become valid");
      if (perturbInputsWhileBusy) {
        dut_->request_tininess_after_rounding =
            (cycles & 1) ? (tininessAfterRounding ? 0 : 1)
                         : (tininessAfterRounding ? 1 : 0);
      }
      tick();
    }
    const Result result{
        dut_->response_result,
        static_cast<std::uint8_t>(dut_->response_exception_flags),
        static_cast<std::uint8_t>(dut_->response_compare),
    };

    // The service contract retains every response field under backpressure.
    tick();
    if (!dut_->response_valid || dut_->response_result != result.bits ||
        dut_->response_exception_flags != result.flags ||
        dut_->response_compare != result.compare) {
      fail("response changed while response_ready was low");
    }
    dut_->response_ready = 1;
    tick();
    dut_->response_ready = 0;
    if (dut_->response_valid) fail("accepted response remained valid");
    return result;
  }

  void verifyRequestReadyIndependentOfOpAndFormat() {
    dut_->request_valid = 0;
    dut_->eval();
    const int baseline = dut_->request_ready;
    if (!baseline) fail("idle FPU did not assert request_ready");
    for (std::uint8_t op = Add; op <= F64ToF32; ++op) {
      for (std::uint8_t fmt : {Binary32, Binary64}) {
        dut_->request_operation = op;
        dut_->request_format = fmt;
        dut_->eval();
        if (dut_->request_ready != baseline) {
          fail("request_ready depended combinationally on operation/format while idle");
        }
      }
    }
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
  std::unique_ptr<Vj_fpu_hardfloat> dut_;
};

void expectBits(const std::string& name, std::uint64_t expected,
                const Result& actual) {
  if (actual.bits != expected) {
    fail(name + " expected " + hex(expected) + ", got " + hex(actual.bits));
  }
}

void expectFlags(const std::string& name, std::uint8_t expected,
                 const Result& actual) {
  if (actual.flags != expected) {
    fail(name + " flags expected " + hex(expected) + ", got " +
         hex(actual.flags));
  }
}

std::uint32_t f32Bits(float value) {
  return std::bit_cast<std::uint32_t>(value);
}

std::uint64_t f64Bits(double value) {
  return std::bit_cast<std::uint64_t>(value);
}

void checkF32Result(const std::string& label, std::uint32_t expectedBits,
                    std::uint8_t expectedFlags, const Result& actual) {
  const bool bothNaN = isNaN32(expectedBits) &&
                       isNaN32(static_cast<std::uint32_t>(actual.bits)) &&
                       (actual.bits >> 32) == 0;
  if (!bothNaN && actual.bits != expectedBits) {
    fail(label + " expected " + hex(expectedBits) + ", got " + hex(actual.bits));
  }
  if (actual.flags != expectedFlags) {
    fail(label + " flags expected " + hex(expectedFlags) + ", got " +
         hex(actual.flags));
  }
}

void checkF64Result(const std::string& label, std::uint64_t expectedBits,
                    std::uint8_t expectedFlags, const Result& actual) {
  const bool bothNaN = isNaN64(expectedBits) && isNaN64(actual.bits);
  if (!bothNaN && actual.bits != expectedBits) {
    fail(label + " expected " + hex(expectedBits) + ", got " + hex(actual.bits));
  }
  if (actual.flags != expectedFlags) {
    fail(label + " flags expected " + hex(expectedFlags) + ", got " +
         hex(actual.flags));
  }
}

void directedTests(Fixture& fixture) {
  fixture.verifyRequestReadyIndependentOfOpAndFormat();

  Result result = fixture.run(Add, Binary32, f32Bits(1.5f), f32Bits(2.25f));
  expectBits("binary32 add", f32Bits(3.75f), result);
  expectFlags("binary32 add", 0, result);

  result = fixture.run(Sub, Binary64, f64Bits(7.0), f64Bits(2.5));
  expectBits("binary64 sub", f64Bits(4.5), result);
  expectFlags("binary64 sub", 0, result);

  result = fixture.run(Mul, Binary32, f32Bits(-3.0f), f32Bits(0.5f));
  expectBits("binary32 mul", f32Bits(-1.5f), result);
  expectFlags("binary32 mul", 0, result);

  result = fixture.run(Fma, Binary64, f64Bits(1.5), f64Bits(4.0), f64Bits(-1.0));
  expectBits("binary64 fma", f64Bits(5.0), result);
  expectFlags("binary64 fma", 0, result);

  result = fixture.run(Div, Binary32, f32Bits(7.0f), f32Bits(2.0f));
  expectBits("binary32 div", f32Bits(3.5f), result);
  expectFlags("binary32 div", 0, result);

  result = fixture.run(Sqrt, Binary64, f64Bits(81.0));
  expectBits("binary64 sqrt", f64Bits(9.0), result);
  expectFlags("binary64 sqrt", 0, result);

  result = fixture.run(Div, Binary64, f64Bits(1.0), f64Bits(0.0));
  expectBits("divide by zero", f64Bits(std::numeric_limits<double>::infinity()),
             result);
  expectFlags("divide by zero", softfloat_flag_infinite, result);

  result = fixture.run(Sqrt, Binary32, f32Bits(-1.0f));
  if (!isNaN32(static_cast<std::uint32_t>(result.bits))) {
    fail("sqrt(-1) did not produce a binary32 NaN");
  }
  expectFlags("sqrt invalid", softfloat_flag_invalid, result);

  result = fixture.run(Mul, Binary32, 0x7f7fffffu, f32Bits(2.0f));
  expectBits("binary32 overflow", 0x7f800000u, result);
  expectFlags("binary32 overflow",
              softfloat_flag_overflow | softfloat_flag_inexact, result);

  result = fixture.run(Compare, Binary64, f64Bits(-2.0), f64Bits(3.0));
  if (result.compare != 0b0001 || result.flags != 0) {
    fail("ordered comparison did not report less-than");
  }
  result = fixture.run(Compare, Binary32, 0x7fc00000u, f32Bits(3.0f));
  if (result.compare != 0b1000 || result.flags != 0) {
    fail("quiet-NaN comparison did not report unordered without invalid");
  }
  // Signaling NaN comparison must set invalid and unordered.
  result = fixture.run(Compare, Binary32, 0x7f800001u, f32Bits(3.0f));
  if (result.compare != 0b1000 || result.flags != softfloat_flag_invalid) {
    fail("signaling-NaN comparison did not report unordered + invalid");
  }
  // +0.0 == -0.0 must be equal without flags.
  result = fixture.run(Compare, Binary64, 0x0000000000000000ull,
                       0x8000000000000000ull);
  if (result.compare != 0b0010 || result.flags != 0) {
    fail("+0.0 == -0.0 comparison failed");
  }

  result = fixture.run(I32ToFloat, Binary32, 0x01000001u);
  expectBits("i32 to binary32", 0x4b800000u, result);
  expectFlags("i32 to binary32", softfloat_flag_inexact, result);

  result = fixture.run(U32ToFloat, Binary64, 0xffffffffu);
  expectBits("u32 to binary64", f64Bits(4294967295.0), result);
  expectFlags("u32 to binary64", 0, result);

  result = fixture.run(FloatToI32, Binary32, f32Bits(3.75f), 0, 0,
                       softfloat_round_minMag);
  expectBits("binary32 to i32", 3, result);
  expectFlags("binary32 to i32", softfloat_flag_inexact, result);

  result = fixture.run(F32ToF64, Binary32, f32Bits(-6.25f));
  expectBits("binary32 to binary64", f64Bits(-6.25), result);
  expectFlags("binary32 to binary64", 0, result);

  result = fixture.run(F64ToF32, Binary64, f64Bits(1.0 / 10.0));
  expectBits("binary64 to binary32",
             f32Bits(static_cast<float>(1.0 / 10.0)), result);
  expectFlags("binary64 to binary32", softfloat_flag_inexact, result);
}

void cornerMatrixTests(Fixture& fixture) {
  // Exercise NaN/sNaN/Inf/+-0/subnormal/min-normal/max-finite across all 6
  // rounding modes and both tininess modes to verify mulAddRecFN folding of
  // ADD/SUB/MUL, FMA, DIV, SQRT, and width conversions against SoftFloat.
  constexpr std::array<std::uint32_t, 12> f32Corners = {
      0x00000000u,  // +0.0
      0x80000000u,  // -0.0
      0x00000001u,  // +min subnormal
      0x80000001u,  // -min subnormal
      0x007fffffu,  // +max subnormal
      0x00800000u,  // +min normal (2^-126)
      0x3f7fffffu,  // 1 - 2^-24 (triggers tininess before vs after rounding!)
      0x3f800000u,  // +1.0
      0xbf800000u,  // -1.0
      0x7f7fffffu,  // +max finite
      0x7f800000u,  // +Inf
      0x7fc00000u,  // qNaN
  };
  constexpr std::array<std::uint32_t, 2> f32ExtraSpecials = {
      0xff800000u,  // -Inf
      0x7f800001u,  // sNaN
  };

  for (std::uint8_t rounding : kAllRoundingModes) {
    for (bool tininessAfter : {false, true}) {
      softfloat_roundingMode = rounding;
      softfloat_detectTininess = tininessAfter
                                     ? softfloat_tininess_afterRounding
                                     : softfloat_tininess_beforeRounding;

      // Signed-zero, Inf, NaN, and subnormal pairs for Add/Sub/Mul.
      for (std::uint32_t aBits : f32Corners) {
        for (std::uint32_t bBits : f32Corners) {
          const float32_t a{aBits};
          const float32_t b{bBits};
          for (Operation op : {Add, Sub, Mul}) {
            softfloat_exceptionFlags = 0;
            float32_t expected{0};
            if (op == Add) expected = f32_add(a, b);
            if (op == Sub) expected = f32_sub(a, b);
            if (op == Mul) expected = f32_mul(a, b);
            const std::uint8_t expectedFlags = softfloat_exceptionFlags;
            const Result actual =
                fixture.run(op, Binary32, aBits, bBits, 0, rounding, tininessAfter);
            checkF32Result("f32 corner op=" + std::to_string(op) +
                               " rnd=" + std::to_string(rounding) +
                               " tiny=" + std::to_string(tininessAfter),
                           expected.v, expectedFlags, actual);
          }
        }
      }

      // Extra -Inf / sNaN pairs for Add/Sub/Mul/Fma/Div.
      for (std::uint32_t aBits : f32ExtraSpecials) {
        for (std::uint32_t bBits : {0x00000000u, 0x80000000u, 0x3f800000u,
                                    0x7f800000u, 0xff800000u}) {
          const float32_t a{aBits};
          const float32_t b{bBits};
          const float32_t c{0x80000000u};
          for (Operation op : {Add, Sub, Mul, Fma, Div}) {
            softfloat_exceptionFlags = 0;
            float32_t expected{0};
            if (op == Add) expected = f32_add(a, b);
            if (op == Sub) expected = f32_sub(a, b);
            if (op == Mul) expected = f32_mul(a, b);
            if (op == Fma) expected = f32_mulAdd(a, b, c);
            if (op == Div) expected = f32_div(a, b);
            const std::uint8_t expectedFlags = softfloat_exceptionFlags;
            const Result actual = fixture.run(op, Binary32, aBits, bBits, c.v,
                                              rounding, tininessAfter);
            checkF32Result("f32 special op=" + std::to_string(op), expected.v,
                           expectedFlags, actual);
          }
        }
      }

      // F32ToF64 corners.
      for (std::uint32_t aBits : {0x00000000u, 0x80000000u, 0x00000001u,
                                  0x807fffffu, 0x00800000u, 0x7f7fffffu,
                                  0x7f800000u, 0xff800000u, 0x7fc00000u,
                                  0x7f800001u}) {
        softfloat_exceptionFlags = 0;
        const float64_t expected = f32_to_f64(float32_t{aBits});
        const std::uint8_t expectedFlags = softfloat_exceptionFlags;
        const Result actual = fixture.run(F32ToF64, Binary32, aBits, 0, 0,
                                          rounding, tininessAfter);
        checkF64Result("f32_to_f64 corner", expected.v, expectedFlags, actual);
      }

      // F64ToF32 corners (including tininess before vs after rounding boundary!).
      for (std::uint64_t aBits : {
               0x0000000000000000ull,  // +0.0
               0x8000000000000000ull,  // -0.0
               0x0000000000000001ull,  // +min f64 subnormal -> f32 underflow
               0x380fffffffffffffull,  // just below f32 min normal (tininess boundary!)
               0x3810000000000000ull,  // exact f32 min normal
               0x47effffff0000000ull,  // just above f32 max finite
               0x7ff0000000000000ull,  // +Inf
               0xfff0000000000000ull,  // -Inf
               0x7ff8000000000000ull,  // qNaN
               0x7ff0000000000001ull,  // sNaN
           }) {
        softfloat_exceptionFlags = 0;
        const float32_t expected = f64_to_f32(float64_t{aBits});
        const std::uint8_t expectedFlags = softfloat_exceptionFlags;
        const Result actual = fixture.run(F64ToF32, Binary64, aBits, 0, 0,
                                          rounding, tininessAfter);
        checkF32Result("f64_to_f32 corner", expected.v, expectedFlags, actual);
      }
    }
  }

  // Binary64 signed-zero/Inf/NaN/subnormal corners across all 6 rounding modes.
  constexpr std::array<std::uint64_t, 10> f64Corners = {
      0x0000000000000000ull,  // +0.0
      0x8000000000000000ull,  // -0.0
      0x0000000000000001ull,  // +min subnormal
      0x000fffffffffffffull,  // +max subnormal
      0x0010000000000000ull,  // +min normal
      0x3fefffffffffffffull,  // 1 - 2^-53
      0x3ff0000000000000ull,  // +1.0
      0xbff0000000000000ull,  // -1.0
      0x7ff0000000000000ull,  // +Inf
      0x7ff8000000000000ull,  // qNaN
  };
  for (std::uint8_t rounding : kAllRoundingModes) {
    softfloat_roundingMode = rounding;
    softfloat_detectTininess = softfloat_tininess_beforeRounding;
    for (std::uint64_t aBits : f64Corners) {
      for (std::uint64_t bBits : f64Corners) {
        const float64_t a{aBits};
        const float64_t b{bBits};
        for (Operation op : {Add, Sub, Mul}) {
          softfloat_exceptionFlags = 0;
          float64_t expected{0};
          if (op == Add) expected = f64_add(a, b);
          if (op == Sub) expected = f64_sub(a, b);
          if (op == Mul) expected = f64_mul(a, b);
          const std::uint8_t expectedFlags = softfloat_exceptionFlags;
          const Result actual =
              fixture.run(op, Binary64, aBits, bBits, 0, rounding, false);
          checkF64Result("f64 corner op=" + std::to_string(op) +
                             " rnd=" + std::to_string(rounding),
                         expected.v, expectedFlags, actual);
        }
      }
    }
  }
}

void integerConversionTests(Fixture& fixture) {
  // Test FloatToU32, FloatToI32, I32ToFloat, U32ToFloat across all 6 rounding modes.
  constexpr std::array<std::uint32_t, 14> f32IntInputs = {
      0x00000000u,  // +0.0
      0x80000000u,  // -0.0
      0xbf000000u,  // -0.5
      0xbf800000u,  // -1.0
      0x3fc00000u,  // +1.5
      0x40200000u,  // +2.5
      0x4effffffu,  // ~2^31 - 128
      0x4f000000u,  // 2^31 (overflows i32, exact in u32)
      0x4f7fffffu,  // ~2^32 - 256
      0x4f800000u,  // 2^32 (overflows u32)
      0xcf000000u,  // -2^31 (exact min i32)
      0xcf000001u,  // < -2^31 (overflows i32)
      0x7f800000u,  // +Inf
      0x7fc00000u,  // qNaN
  };
  constexpr std::array<std::uint64_t, 12> f64IntInputs = {
      0x0000000000000000ull,  // +0.0
      0x8000000000000000ull,  // -0.0
      0xbfe0000000000000ull,  // -0.5
      0xbff0000000000000ull,  // -1.0
      0x3ff8000000000000ull,  // +1.5
      0x41dfffffffc00000ull,  // 2^31 - 1
      0x41e0000000000000ull,  // 2^31
      0x41efffffffe00000ull,  // 2^32 - 1
      0x41f0000000000000ull,  // 2^32
      0xc1e0000000000000ull,  // -2^31
      0xfff0000000000000ull,  // -Inf
      0x7ff8000000000000ull,  // qNaN
  };

  for (std::uint8_t rounding : kAllRoundingModes) {
    softfloat_roundingMode = rounding;
    softfloat_detectTininess = softfloat_tininess_afterRounding;

    auto expectedRiscvExceptionInt = [](bool signedOut, bool isNaN,
                                        bool isNeg) -> std::uint32_t {
      const bool maxInt = isNaN || !isNeg;
      if (signedOut) return maxInt ? 0x7fffffffu : 0x80000000u;
      return maxInt ? 0xffffffffu : 0x00000000u;
    };

    for (std::uint32_t aBits : f32IntInputs) {
      const bool nan = isNaN32(aBits);
      const bool neg = (aBits >> 31) != 0;

      // FloatToU32 (binary32)
      softfloat_exceptionFlags = 0;
      std::uint32_t expU32 =
          static_cast<std::uint32_t>(f32_to_ui32(float32_t{aBits}, rounding, true));
      const std::uint8_t expU32Flags = softfloat_exceptionFlags;
      if (expU32Flags & softfloat_flag_invalid) {
        expU32 = expectedRiscvExceptionInt(false, nan, neg);
      }
      const Result actU32 = fixture.run(FloatToU32, Binary32, aBits, 0, 0, rounding);
      expectBits("f32_to_u32 rnd=" + std::to_string(rounding) + " in=" + hex(aBits),
                 expU32, actU32);
      expectFlags("f32_to_u32 rnd=" + std::to_string(rounding) + " in=" + hex(aBits),
                  expU32Flags, actU32);

      // FloatToI32 (binary32)
      softfloat_exceptionFlags = 0;
      std::uint32_t expI32 =
          static_cast<std::uint32_t>(f32_to_i32(float32_t{aBits}, rounding, true));
      const std::uint8_t expI32Flags = softfloat_exceptionFlags;
      if (expI32Flags & softfloat_flag_invalid) {
        expI32 = expectedRiscvExceptionInt(true, nan, neg);
      }
      const Result actI32 = fixture.run(FloatToI32, Binary32, aBits, 0, 0, rounding);
      expectBits("f32_to_i32 rnd=" + std::to_string(rounding) + " in=" + hex(aBits),
                 expI32, actI32);
      expectFlags("f32_to_i32 rnd=" + std::to_string(rounding) + " in=" + hex(aBits),
                  expI32Flags, actI32);
    }

    for (std::uint64_t aBits : f64IntInputs) {
      const bool nan = isNaN64(aBits);
      const bool neg = (aBits >> 63) != 0;

      // FloatToU32 (binary64)
      softfloat_exceptionFlags = 0;
      std::uint32_t expU32 =
          static_cast<std::uint32_t>(f64_to_ui32(float64_t{aBits}, rounding, true));
      const std::uint8_t expU32Flags = softfloat_exceptionFlags;
      if (expU32Flags & softfloat_flag_invalid) {
        expU32 = expectedRiscvExceptionInt(false, nan, neg);
      }
      const Result actU32 = fixture.run(FloatToU32, Binary64, aBits, 0, 0, rounding);
      expectBits("f64_to_u32 rnd=" + std::to_string(rounding) + " in=" + hex(aBits),
                 expU32, actU32);
      expectFlags("f64_to_u32 rnd=" + std::to_string(rounding) + " in=" + hex(aBits),
                  expU32Flags, actU32);

      // FloatToI32 (binary64)
      softfloat_exceptionFlags = 0;
      std::uint32_t expI32 =
          static_cast<std::uint32_t>(f64_to_i32(float64_t{aBits}, rounding, true));
      const std::uint8_t expI32Flags = softfloat_exceptionFlags;
      if (expI32Flags & softfloat_flag_invalid) {
        expI32 = expectedRiscvExceptionInt(true, nan, neg);
      }
      const Result actI32 = fixture.run(FloatToI32, Binary64, aBits, 0, 0, rounding);
      expectBits("f64_to_i32 rnd=" + std::to_string(rounding) + " in=" + hex(aBits),
                 expI32, actI32);
      expectFlags("f64_to_i32 rnd=" + std::to_string(rounding) + " in=" + hex(aBits),
                  expI32Flags, actI32);
    }

    for (std::uint32_t intVal : {0u, 1u, 0x01000001u, 0x7fffffffu,
                                 0x80000000u, 0x80000001u, 0xffffffffu}) {
      softfloat_exceptionFlags = 0;
      const float32_t expI32F32 = i32_to_f32(static_cast<std::int32_t>(intVal));
      const std::uint8_t expI32F32Flags = softfloat_exceptionFlags;
      checkF32Result("i32_to_f32", expI32F32.v, expI32F32Flags,
                     fixture.run(I32ToFloat, Binary32, intVal, 0, 0, rounding));

      softfloat_exceptionFlags = 0;
      const float32_t expU32F32 = ui32_to_f32(intVal);
      const std::uint8_t expU32F32Flags = softfloat_exceptionFlags;
      checkF32Result("u32_to_f32", expU32F32.v, expU32F32Flags,
                     fixture.run(U32ToFloat, Binary32, intVal, 0, 0, rounding));
    }
  }
}

void tininessLatchAndIterativePerturbationTests(Fixture& fixture) {
  // 1. Verify beforeRounding vs afterRounding separation on MUL, FMA, and
  // F64ToF32 where exact value lies in (2^emin * (1 - 2^-p), 2^emin):
  //   f32: (2^-126 * (1 + 2^-23)) * (1 - 2^-23) = 2^-126 * (1 - 2^-46)
  //   f64: (2^-1022 * (1 + 2^-52)) * (1 - 2^-52) = 2^-1022 * (1 - 2^-104)
  //   f64->f32: 0x380fffffffffffff = 2^-126 * (1 - 2^-53)
  softfloat_roundingMode = softfloat_round_near_even;

  {
    const std::uint32_t a = 0x00800001u;
    const std::uint32_t b = 0x3f7ffffeu;
    softfloat_detectTininess = softfloat_tininess_beforeRounding;
    softfloat_exceptionFlags = 0;
    const float32_t expBefore = f32_mul(float32_t{a}, float32_t{b});
    const std::uint8_t flagsBefore = softfloat_exceptionFlags;

    softfloat_detectTininess = softfloat_tininess_afterRounding;
    softfloat_exceptionFlags = 0;
    const float32_t expAfter = f32_mul(float32_t{a}, float32_t{b});
    const std::uint8_t flagsAfter = softfloat_exceptionFlags;

    if (flagsBefore != (softfloat_flag_underflow | softfloat_flag_inexact) ||
        flagsAfter != softfloat_flag_inexact) {
      fail("f32 mul tininess reference setup failed");
    }
    checkF32Result("f32 mul tininess before", expBefore.v, flagsBefore,
                   fixture.run(Mul, Binary32, a, b, 0, softfloat_round_near_even,
                               false));
    checkF32Result("f32 mul tininess after", expAfter.v, flagsAfter,
                   fixture.run(Mul, Binary32, a, b, 0, softfloat_round_near_even,
                               true));
    checkF32Result("f32 fma tininess before", expBefore.v, flagsBefore,
                   fixture.run(Fma, Binary32, a, b, 0x00000000u,
                               softfloat_round_near_even, false));
    checkF32Result("f32 fma tininess after", expAfter.v, flagsAfter,
                   fixture.run(Fma, Binary32, a, b, 0x00000000u,
                               softfloat_round_near_even, true));
  }

  {
    const std::uint64_t a = 0x0010000000000001ull;
    const std::uint64_t b = 0x3feffffffffffffeull;
    softfloat_detectTininess = softfloat_tininess_beforeRounding;
    softfloat_exceptionFlags = 0;
    const float64_t expBefore = f64_mul(float64_t{a}, float64_t{b});
    const std::uint8_t flagsBefore = softfloat_exceptionFlags;

    softfloat_detectTininess = softfloat_tininess_afterRounding;
    softfloat_exceptionFlags = 0;
    const float64_t expAfter = f64_mul(float64_t{a}, float64_t{b});
    const std::uint8_t flagsAfter = softfloat_exceptionFlags;

    if (flagsBefore != (softfloat_flag_underflow | softfloat_flag_inexact) ||
        flagsAfter != softfloat_flag_inexact) {
      fail("f64 mul tininess reference setup failed");
    }
    checkF64Result("f64 mul tininess before", expBefore.v, flagsBefore,
                   fixture.run(Mul, Binary64, a, b, 0, softfloat_round_near_even,
                               false));
    checkF64Result("f64 mul tininess after", expAfter.v, flagsAfter,
                   fixture.run(Mul, Binary64, a, b, 0, softfloat_round_near_even,
                               true));
  }

  {
    const std::uint64_t narrowBoundary = 0x380fffffffffffffull;
    softfloat_detectTininess = softfloat_tininess_beforeRounding;
    softfloat_exceptionFlags = 0;
    const float32_t expBefore = f64_to_f32(float64_t{narrowBoundary});
    const std::uint8_t flagsBefore = softfloat_exceptionFlags;

    softfloat_detectTininess = softfloat_tininess_afterRounding;
    softfloat_exceptionFlags = 0;
    const float32_t expAfter = f64_to_f32(float64_t{narrowBoundary});
    const std::uint8_t flagsAfter = softfloat_exceptionFlags;

    if (flagsBefore != (softfloat_flag_underflow | softfloat_flag_inexact) ||
        flagsAfter != softfloat_flag_inexact) {
      fail("f64_to_f32 tininess reference setup failed");
    }
    checkF32Result("f64_to_f32 tininess before", expBefore.v, flagsBefore,
                   fixture.run(F64ToF32, Binary64, narrowBoundary, 0, 0,
                               softfloat_round_near_even, false));
    checkF32Result("f64_to_f32 tininess after", expAfter.v, flagsAfter,
                   fixture.run(F64ToF32, Binary64, narrowBoundary, 0, 0,
                               softfloat_round_near_even, true));
  }

  // 2. Flip request_tininess_after_rounding (and all other request_* inputs)
  // mid-operation during iterative binary32/binary64 DIV and SQRT, verifying
  // iterative_tininess and operands are latched at acceptance.
  for (bool tininessAfter : {false, true}) {
    softfloat_detectTininess = tininessAfter ? softfloat_tininess_afterRounding
                                             : softfloat_tininess_beforeRounding;

    const std::uint32_t f32DivA = 0x00800001u;
    const std::uint32_t f32DivB = 0x40400000u;  // 3.0f -> subnormal underflow
    softfloat_exceptionFlags = 0;
    const float32_t expDiv32 = f32_div(float32_t{f32DivA}, float32_t{f32DivB});
    const std::uint8_t expDiv32Flags = softfloat_exceptionFlags;
    checkF32Result(
        "f32 div perturbed", expDiv32.v, expDiv32Flags,
        fixture.run(Div, Binary32, f32DivA, f32DivB, 0,
                    softfloat_round_near_even, tininessAfter,
                    /*perturbInputsWhileBusy=*/true));

    const std::uint64_t f64DivA = 0x0010000000000001ull;
    const std::uint64_t f64DivB = 0x4008000000000000ull;  // 3.0 -> subnormal underflow
    softfloat_exceptionFlags = 0;
    const float64_t expDiv64 = f64_div(float64_t{f64DivA}, float64_t{f64DivB});
    const std::uint8_t expDiv64Flags = softfloat_exceptionFlags;
    checkF64Result(
        "f64 div perturbed", expDiv64.v, expDiv64Flags,
        fixture.run(Div, Binary64, f64DivA, f64DivB, 0,
                    softfloat_round_near_even, tininessAfter,
                    /*perturbInputsWhileBusy=*/true));

    softfloat_exceptionFlags = 0;
    const float32_t expSqrt32 = f32_sqrt(float32_t{0x00000003u});
    const std::uint8_t expSqrt32Flags = softfloat_exceptionFlags;
    checkF32Result(
        "f32 sqrt perturbed", expSqrt32.v, expSqrt32Flags,
        fixture.run(Sqrt, Binary32, 0x00000003u, 0, 0,
                    softfloat_round_near_even, tininessAfter,
                    /*perturbInputsWhileBusy=*/true));

    softfloat_exceptionFlags = 0;
    const float64_t expSqrt64 = f64_sqrt(float64_t{0x0000000000000003ull});
    const std::uint8_t expSqrt64Flags = softfloat_exceptionFlags;
    checkF64Result(
        "f64 sqrt perturbed", expSqrt64.v, expSqrt64Flags,
        fixture.run(Sqrt, Binary64, 0x0000000000000003ull, 0, 0,
                    softfloat_round_near_even, tininessAfter,
                    /*perturbInputsWhileBusy=*/true));
  }
}

void randomizedTests(Fixture& fixture) {
  std::mt19937_64 random{0x4a4d414348494e45ull};
  for (int index = 0; index < 600; ++index) {
    const std::uint8_t rounding =
        kAllRoundingModes[static_cast<std::size_t>(index) % kAllRoundingModes.size()];
    const bool tininessAfter = (index & 1) != 0;
    softfloat_roundingMode = rounding;
    softfloat_detectTininess = tininessAfter
                                   ? softfloat_tininess_afterRounding
                                   : softfloat_tininess_beforeRounding;

    std::uint32_t aBits = static_cast<std::uint32_t>(random()) & 0xfeffffffu;
    std::uint32_t bBits = static_cast<std::uint32_t>(random()) & 0xfeffffffu;
    std::uint32_t cBits = static_cast<std::uint32_t>(random()) & 0xfeffffffu;
    const float32_t a{aBits};
    const float32_t b{bBits};
    const float32_t c{cBits};
    for (Operation operation : {Add, Sub, Mul, Div, Fma}) {
      softfloat_exceptionFlags = 0;
      float32_t expected{0};
      if (operation == Add) expected = f32_add(a, b);
      if (operation == Sub) expected = f32_sub(a, b);
      if (operation == Mul) expected = f32_mul(a, b);
      if (operation == Div) expected = f32_div(a, b);
      if (operation == Fma) expected = f32_mulAdd(a, b, c);
      const std::uint8_t expectedFlags = softfloat_exceptionFlags;
      const Result result =
          fixture.run(operation, Binary32, aBits, bBits, cBits, rounding,
                      tininessAfter);
      checkF32Result("random f32 op=" + std::to_string(operation) +
                         " vec=" + std::to_string(index),
                     expected.v, expectedFlags, result);
    }
    const std::uint32_t positiveBits = aBits & 0x7fffffffu;
    softfloat_exceptionFlags = 0;
    const float32_t expectedSqrt = f32_sqrt(float32_t{positiveBits});
    const std::uint8_t expectedSqrtFlags = softfloat_exceptionFlags;
    checkF32Result("random f32 sqrt vec=" + std::to_string(index),
                   expectedSqrt.v, expectedSqrtFlags,
                   fixture.run(Sqrt, Binary32, positiveBits, 0, 0, rounding,
                               tininessAfter));
  }

  for (int index = 0; index < 240; ++index) {
    const std::uint8_t rounding =
        kAllRoundingModes[static_cast<std::size_t>(index) % kAllRoundingModes.size()];
    const bool tininessAfter = (index & 1) != 0;
    softfloat_roundingMode = rounding;
    softfloat_detectTininess = tininessAfter
                                   ? softfloat_tininess_afterRounding
                                   : softfloat_tininess_beforeRounding;

    std::uint64_t aBits = random() & 0xffdfffffffffffffull;
    std::uint64_t bBits = random() & 0xffdfffffffffffffull;
    std::uint64_t cBits = random() & 0xffdfffffffffffffull;
    const float64_t a{aBits};
    const float64_t b{bBits};
    const float64_t c{cBits};
    for (Operation operation : {Add, Sub, Mul, Div, Fma}) {
      softfloat_exceptionFlags = 0;
      float64_t expected{0};
      if (operation == Add) expected = f64_add(a, b);
      if (operation == Sub) expected = f64_sub(a, b);
      if (operation == Mul) expected = f64_mul(a, b);
      if (operation == Div) expected = f64_div(a, b);
      if (operation == Fma) expected = f64_mulAdd(a, b, c);
      const std::uint8_t expectedFlags = softfloat_exceptionFlags;
      const Result result =
          fixture.run(operation, Binary64, aBits, bBits, cBits, rounding,
                      tininessAfter);
      checkF64Result("random f64 op=" + std::to_string(operation) +
                         " vec=" + std::to_string(index),
                     expected.v, expectedFlags, result);
    }
    const std::uint64_t positiveBits = aBits & 0x7fffffffffffffffull;
    softfloat_exceptionFlags = 0;
    const float64_t expectedSqrt = f64_sqrt(float64_t{positiveBits});
    const std::uint8_t expectedSqrtFlags = softfloat_exceptionFlags;
    checkF64Result("random f64 sqrt vec=" + std::to_string(index),
                   expectedSqrt.v, expectedSqrtFlags,
                   fixture.run(Sqrt, Binary64, positiveBits, 0, 0, rounding,
                               tininessAfter));
  }
}

}  // namespace

int main(int argc, char** argv) {
  Verilated::commandArgs(argc, argv);
  Fixture fixture;
  directedTests(fixture);
  cornerMatrixTests(fixture);
  integerConversionTests(fixture);
  tininessLatchAndIterativePerturbationTests(fixture);
  randomizedTests(fixture);
  std::cout << "PASS: 3-stage pipelined HardFloat service, folded FMA, all 6 "
               "rounding modes, tininess latching, corners, and randomized IEEE results\n";
  return 0;
}

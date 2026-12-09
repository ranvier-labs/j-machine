module j_fpu_hardfloat #(
  parameter bit ENABLE_F64 = 1'b1
) (
  input  logic clk,
  input  logic reset,

  input  logic request_valid,
  output logic request_ready,
  input  j_fpu_pkg::j_fpu_operation_t request_operation,
  input  j_fpu_pkg::j_fpu_format_t request_format,
  input  j_fpu_pkg::j_fpu_rounding_t request_rounding,
  input  logic request_tininess_after_rounding,
  input  logic [63:0] request_a,
  input  logic [63:0] request_b,
  input  logic [63:0] request_c,

  output logic response_valid,
  input  logic response_ready,
  output logic [63:0] response_result,
  output j_fpu_pkg::j_fpu_exception_flags_t response_exception_flags,
  output j_fpu_pkg::j_fpu_compare_t response_compare
);
  import j_fpu_pkg::*;

  // Recoded +1.0 constants for folding ADD/SUB into mulAddRecFN.
  localparam logic [32:0] REC32_ONE = {1'b0, 9'h100, 23'b0};
  localparam logic [64:0] REC64_ONE = {1'b0, 12'h800, 52'b0};

  // Stage 0: Recode IEEE binary32/binary64 inputs before the stage-1 register.
  logic [32:0] in_rec32_a;
  logic [32:0] in_rec32_b;
  logic [32:0] in_rec32_c;
  logic [64:0] in_rec64_a;
  logic [64:0] in_rec64_b;
  logic [64:0] in_rec64_c;

  fNToRecFN #(.expWidth(8), .sigWidth(24)) to_rec32_a (
    .in(request_a[31:0]),
    .out(in_rec32_a)
  );
  fNToRecFN #(.expWidth(8), .sigWidth(24)) to_rec32_b (
    .in(request_b[31:0]),
    .out(in_rec32_b)
  );
  fNToRecFN #(.expWidth(8), .sigWidth(24)) to_rec32_c (
    .in(request_c[31:0]),
    .out(in_rec32_c)
  );
  generate
    if (ENABLE_F64) begin : gen_to_rec64
      fNToRecFN #(.expWidth(11), .sigWidth(53)) to_rec64_a (
        .in(request_a),
        .out(in_rec64_a)
      );
      fNToRecFN #(.expWidth(11), .sigWidth(53)) to_rec64_b (
        .in(request_b),
        .out(in_rec64_b)
      );
      fNToRecFN #(.expWidth(11), .sigWidth(53)) to_rec64_c (
        .in(request_c),
        .out(in_rec64_c)
      );
    end else begin : gen_no_to_rec64
      assign in_rec64_a = 65'b0;
      assign in_rec64_b = 65'b0;
      assign in_rec64_c = 65'b0;
    end
  endgenerate

  // Stage 1 registers: recoded operands and operation metadata.
  logic s1_valid;
  j_fpu_operation_t s1_op;
  j_fpu_format_t s1_fmt;
  j_fpu_rounding_t s1_rnd;
  logic s1_tininess;
  logic [31:0] s1_raw_a;
  logic [32:0] s1_rec32_a;
  logic [32:0] s1_rec32_b;
  logic [32:0] s1_rec32_c;
  logic [64:0] s1_rec64_a;
  logic [64:0] s1_rec64_b;
  logic [64:0] s1_rec64_c;

  // Stage 2: Execute datapaths (FMA with folded ADD/SUB/MUL, compare, convert,
  // and iterative DIV/SQRT launch).
  logic [1:0] fma_op;
  logic [32:0] fma32_b;
  logic [32:0] fma32_c;
  logic [64:0] fma64_b;
  logic [64:0] fma64_c;
  logic [32:0] rec32_fma;
  logic [4:0] flags32_fma;
  logic [64:0] rec64_fma;
  logic [4:0] flags64_fma;

  always_comb begin
    fma_op = (s1_op == J_FPU_SUB) ? 2'b01 : 2'b00;
    if (s1_op == J_FPU_ADD || s1_op == J_FPU_SUB) begin
      fma32_b = REC32_ONE;
      fma32_c = s1_rec32_b;
      fma64_b = REC64_ONE;
      fma64_c = s1_rec64_b;
    end else if (s1_op == J_FPU_MUL) begin
      // Match signed-zero product sign in both round_min and all other modes.
      fma32_b = s1_rec32_b;
      fma32_c = {s1_rec32_a[32] ^ s1_rec32_b[32], 32'b0};
      fma64_b = s1_rec64_b;
      fma64_c = {s1_rec64_a[64] ^ s1_rec64_b[64], 64'b0};
    end else begin
      fma32_b = s1_rec32_b;
      fma32_c = s1_rec32_c;
      fma64_b = s1_rec64_b;
      fma64_c = s1_rec64_c;
    end
  end

  mulAddRecFN #(.expWidth(8), .sigWidth(24)) fma32 (
    .control(s1_tininess),
    .op(fma_op),
    .a(s1_rec32_a),
    .b(fma32_b),
    .c(fma32_c),
    .roundingMode(s1_rnd),
    .out(rec32_fma),
    .exceptionFlags(flags32_fma)
  );
  generate
    if (ENABLE_F64) begin : gen_fma64
      mulAddRecFN #(.expWidth(11), .sigWidth(53)) fma64 (
        .control(s1_tininess),
        .op(fma_op),
        .a(s1_rec64_a),
        .b(fma64_b),
        .c(fma64_c),
        .roundingMode(s1_rnd),
        .out(rec64_fma),
        .exceptionFlags(flags64_fma)
      );
    end else begin : gen_no_fma64
      assign rec64_fma = 65'b0;
      assign flags64_fma = 5'b0;
    end
  endgenerate

  logic compare32_lt;
  logic compare32_eq;
  logic compare32_gt;
  logic compare32_unordered;
  logic [4:0] compare32_flags;
  logic compare64_lt;
  logic compare64_eq;
  logic compare64_gt;
  logic compare64_unordered;
  logic [4:0] compare64_flags;

  compareRecFN #(.expWidth(8), .sigWidth(24)) compare32 (
    .a(s1_rec32_a),
    .b(s1_rec32_b),
    .signaling(1'b0),
    .lt(compare32_lt),
    .eq(compare32_eq),
    .gt(compare32_gt),
    .unordered(compare32_unordered),
    .exceptionFlags(compare32_flags)
  );
  generate
    if (ENABLE_F64) begin : gen_compare64
      compareRecFN #(.expWidth(11), .sigWidth(53)) compare64 (
        .a(s1_rec64_a),
        .b(s1_rec64_b),
        .signaling(1'b0),
        .lt(compare64_lt),
        .eq(compare64_eq),
        .gt(compare64_gt),
        .unordered(compare64_unordered),
        .exceptionFlags(compare64_flags)
      );
    end else begin : gen_no_compare64
      assign compare64_lt = 1'b0;
      assign compare64_eq = 1'b0;
      assign compare64_gt = 1'b0;
      assign compare64_unordered = 1'b0;
      assign compare64_flags = 5'b0;
    end
  endgenerate

  logic [32:0] rec32_from_i32;
  logic [64:0] rec64_from_i32;
  logic [4:0] flags32_from_i32;
  logic [4:0] flags64_from_i32;
  logic integer_input_signed;
  assign integer_input_signed = s1_op == J_FPU_I32_TO_FLOAT;

  iNToRecFN #(.intWidth(32), .expWidth(8), .sigWidth(24)) i32_to_rec32 (
    .control(s1_tininess),
    .signedIn(integer_input_signed),
    .in(s1_raw_a),
    .roundingMode(s1_rnd),
    .out(rec32_from_i32),
    .exceptionFlags(flags32_from_i32)
  );
  generate
    if (ENABLE_F64) begin : gen_i32_to_rec64
      iNToRecFN #(.intWidth(32), .expWidth(11), .sigWidth(53)) i32_to_rec64 (
        .control(s1_tininess),
        .signedIn(integer_input_signed),
        .in(s1_raw_a),
        .roundingMode(s1_rnd),
        .out(rec64_from_i32),
        .exceptionFlags(flags64_from_i32)
      );
    end else begin : gen_no_i32_to_rec64
      assign rec64_from_i32 = 65'b0;
      assign flags64_from_i32 = 5'b0;
    end
  endgenerate

  logic [31:0] integer32_from_f32;
  logic [31:0] integer32_from_f64;
  logic [2:0] int_flags_from_f32;
  logic [2:0] int_flags_from_f64;
  logic integer_output_signed;
  assign integer_output_signed = s1_op == J_FPU_FLOAT_TO_I32;

  recFNToIN #(.expWidth(8), .sigWidth(24), .intWidth(32)) rec32_to_i32 (
    .control(s1_tininess),
    .in(s1_rec32_a),
    .roundingMode(s1_rnd),
    .signedOut(integer_output_signed),
    .out(integer32_from_f32),
    .intExceptionFlags(int_flags_from_f32)
  );
  generate
    if (ENABLE_F64) begin : gen_rec64_to_i32
      recFNToIN #(.expWidth(11), .sigWidth(53), .intWidth(32)) rec64_to_i32 (
        .control(s1_tininess),
        .in(s1_rec64_a),
        .roundingMode(s1_rnd),
        .signedOut(integer_output_signed),
        .out(integer32_from_f64),
        .intExceptionFlags(int_flags_from_f64)
      );
    end else begin : gen_no_rec64_to_i32
      assign integer32_from_f64 = 32'b0;
      assign int_flags_from_f64 = 3'b0;
    end
  endgenerate

  logic [64:0] rec64_from_f32;
  logic [32:0] rec32_from_f64;
  logic [4:0] flags_f32_to_f64;
  logic [4:0] flags_f64_to_f32;

  generate
    if (ENABLE_F64) begin : gen_f64_cvt
      recFNToRecFN #(
        .inExpWidth(8),
        .inSigWidth(24),
        .outExpWidth(11),
        .outSigWidth(53)
      ) widen_f32 (
        .control(s1_tininess),
        .in(s1_rec32_a),
        .roundingMode(s1_rnd),
        .out(rec64_from_f32),
        .exceptionFlags(flags_f32_to_f64)
      );
      recFNToRecFN #(
        .inExpWidth(11),
        .inSigWidth(53),
        .outExpWidth(8),
        .outSigWidth(24)
      ) narrow_f64 (
        .control(s1_tininess),
        .in(s1_rec64_a),
        .roundingMode(s1_rnd),
        .out(rec32_from_f64),
        .exceptionFlags(flags_f64_to_f32)
      );
    end else begin : gen_no_f64_cvt
      assign rec64_from_f32 = 65'b0;
      assign flags_f32_to_f64 = 5'b0;
      assign rec32_from_f64 = 33'b0;
      assign flags_f64_to_f32 = 5'b0;
    end
  endgenerate

  logic iterative_pending;
  j_fpu_format_t iterative_format;
  logic iterative_sqrt;
  logic iterative_tininess;

  logic div32_in_ready;
  logic div32_in_valid;
  logic div32_out_valid;
  logic [32:0] rec32_div;
  logic [4:0] flags32_div;
  logic div32_sqrt_op_out;
  logic div64_in_ready;
  logic div64_in_valid;
  logic div64_out_valid;
  logic [64:0] rec64_div;
  logic [4:0] flags64_div;
  logic div64_sqrt_op_out;

  logic s1_iterative;
  assign s1_iterative = s1_op == J_FPU_DIV || s1_op == J_FPU_SQRT;
  assign div32_in_valid = s1_valid && s1_iterative && s1_fmt == J_FPU_BINARY32;
  assign div64_in_valid = ENABLE_F64 && s1_valid && s1_iterative && s1_fmt == J_FPU_BINARY64;

  divSqrtRecFN_small #(.expWidth(8), .sigWidth(24), .options(0)) div_sqrt32 (
    .nReset(~reset),
    .clock(clk),
    .control(iterative_tininess),
    .inReady(div32_in_ready),
    .inValid(div32_in_valid),
    .sqrtOp(s1_op == J_FPU_SQRT),
    .a(s1_rec32_a),
    .b(s1_rec32_b),
    .roundingMode(s1_rnd),
    .outValid(div32_out_valid),
    .sqrtOpOut(div32_sqrt_op_out),
    .out(rec32_div),
    .exceptionFlags(flags32_div)
  );
  generate
    if (ENABLE_F64) begin : gen_div_sqrt64
      divSqrtRecFN_small #(.expWidth(11), .sigWidth(53), .options(0)) div_sqrt64 (
        .nReset(~reset),
        .clock(clk),
        .control(iterative_tininess),
        .inReady(div64_in_ready),
        .inValid(div64_in_valid),
        .sqrtOp(s1_op == J_FPU_SQRT),
        .a(s1_rec64_a),
        .b(s1_rec64_b),
        .roundingMode(s1_rnd),
        .outValid(div64_out_valid),
        .sqrtOpOut(div64_sqrt_op_out),
        .out(rec64_div),
        .exceptionFlags(flags64_div)
      );
    end else begin : gen_no_div_sqrt64
      assign div64_in_ready = 1'b1;
      assign div64_out_valid = 1'b0;
      assign div64_sqrt_op_out = 1'b0;
      assign rec64_div = 65'b0;
      assign flags64_div = 5'b0;
    end
  endgenerate

  // Stage 2 combinational result mux (prior to stage-2 register & unrecoding).
  logic exec_is_recoded;
  logic exec_result_is_64;
  logic [32:0] exec_rec32;
  logic [64:0] exec_rec64;
  logic [63:0] exec_direct_result;
  j_fpu_exception_flags_t exec_flags;
  j_fpu_compare_t exec_compare;

  always_comb begin
    exec_is_recoded = 1'b0;
    exec_result_is_64 = s1_fmt == J_FPU_BINARY64;
    exec_rec32 = 33'b0;
    exec_rec64 = 65'b0;
    exec_direct_result = 64'b0;
    exec_flags = 5'b0;
    exec_compare = 4'b0;
    unique case (s1_op)
      J_FPU_ADD, J_FPU_SUB, J_FPU_MUL, J_FPU_FMA: begin
        exec_is_recoded = 1'b1;
        exec_rec32 = rec32_fma;
        exec_rec64 = rec64_fma;
        exec_flags = (s1_fmt == J_FPU_BINARY32) ? flags32_fma : flags64_fma;
      end
      J_FPU_COMPARE: begin
        if (s1_fmt == J_FPU_BINARY32) begin
          exec_compare = {
            compare32_unordered, compare32_gt, compare32_eq, compare32_lt};
          exec_flags = compare32_flags;
        end else begin
          exec_compare = {
            compare64_unordered, compare64_gt, compare64_eq, compare64_lt};
          exec_flags = compare64_flags;
        end
      end
      J_FPU_I32_TO_FLOAT, J_FPU_U32_TO_FLOAT: begin
        exec_is_recoded = 1'b1;
        exec_rec32 = rec32_from_i32;
        exec_rec64 = rec64_from_i32;
        exec_flags = (s1_fmt == J_FPU_BINARY32) ? flags32_from_i32 : flags64_from_i32;
      end
      J_FPU_FLOAT_TO_I32, J_FPU_FLOAT_TO_U32: begin
        if (s1_fmt == J_FPU_BINARY32) begin
          exec_direct_result = {32'b0, integer32_from_f32};
          exec_flags = {
            int_flags_from_f32[2] | int_flags_from_f32[1],
            3'b000,
            int_flags_from_f32[0]
          };
        end else begin
          exec_direct_result = {32'b0, integer32_from_f64};
          exec_flags = {
            int_flags_from_f64[2] | int_flags_from_f64[1],
            3'b000,
            int_flags_from_f64[0]
          };
        end
      end
      J_FPU_F32_TO_F64: begin
        exec_is_recoded = 1'b1;
        exec_result_is_64 = 1'b1;
        exec_rec64 = rec64_from_f32;
        exec_flags = flags_f32_to_f64;
      end
      J_FPU_F64_TO_F32: begin
        exec_is_recoded = 1'b1;
        exec_result_is_64 = 1'b0;
        exec_rec32 = rec32_from_f64;
        exec_flags = flags_f64_to_f32;
      end
      default: begin end
    endcase
  end

  // Stage 2 registers -> shared recFNToFN (2 instances total) -> Stage 3 response.
  logic s2_valid;
  logic s2_is_recoded;
  logic s2_result_is_64;
  logic [32:0] s2_rec32;
  logic [64:0] s2_rec64;
  logic [63:0] s2_direct_result;
  j_fpu_exception_flags_t s2_flags;
  j_fpu_compare_t s2_compare;

  logic [31:0] s2_bits32;
  logic [63:0] s2_bits64;

  recFNToFN #(.expWidth(8), .sigWidth(24)) from_rec32 (
    .in(s2_rec32),
    .out(s2_bits32)
  );
  generate
    if (ENABLE_F64) begin : gen_from_rec64
      recFNToFN #(.expWidth(11), .sigWidth(53)) from_rec64 (
        .in(s2_rec64),
        .out(s2_bits64)
      );
    end else begin : gen_no_from_rec64
      assign s2_bits64 = 64'b0;
    end
  endgenerate

  logic response_valid_reg;
  logic [63:0] response_result_reg;
  j_fpu_exception_flags_t response_exception_flags_reg;
  j_fpu_compare_t response_compare_reg;

  logic pipe_busy;
  logic iterative_done;

  assign pipe_busy = s1_valid || s2_valid;
  assign iterative_done = iterative_pending &&
      ((iterative_format == J_FPU_BINARY32 && div32_out_valid) ||
       (iterative_format == J_FPU_BINARY64 && div64_out_valid));
  // request_ready is independent of request_operation/request_format.
  assign request_ready = !iterative_pending && !pipe_busy &&
      !response_valid_reg && div32_in_ready && div64_in_ready;

  logic _unused_ok;
  assign _unused_ok = &{1'b0, div32_sqrt_op_out, div64_sqrt_op_out, iterative_sqrt,
      div64_in_valid, request_a[63:32], request_b[63:32], request_c[63:32],
      fma64_b, fma64_c, s1_rec64_a, s1_rec64_b, s1_rec64_c, s2_rec64};

  always_ff @(posedge clk) begin
    if (reset) begin
      s1_valid <= 1'b0;
      s1_op <= J_FPU_ADD;
      s1_fmt <= J_FPU_BINARY32;
      s1_rnd <= J_FPU_ROUND_NEAR_EVEN;
      s1_tininess <= 1'b0;
      s1_raw_a <= 32'b0;
      s1_rec32_a <= 33'b0;
      s1_rec32_b <= 33'b0;
      s1_rec32_c <= 33'b0;
      s1_rec64_a <= 65'b0;
      s1_rec64_b <= 65'b0;
      s1_rec64_c <= 65'b0;
      iterative_pending <= 1'b0;
      iterative_format <= J_FPU_BINARY32;
      iterative_sqrt <= 1'b0;
      iterative_tininess <= 1'b0;
      s2_valid <= 1'b0;
      s2_is_recoded <= 1'b0;
      s2_result_is_64 <= 1'b0;
      s2_rec32 <= 33'b0;
      s2_rec64 <= 65'b0;
      s2_direct_result <= 64'b0;
      s2_flags <= 5'b0;
      s2_compare <= 4'b0;
      response_valid_reg <= 1'b0;
      response_result_reg <= 64'b0;
      response_exception_flags_reg <= 5'b0;
      response_compare_reg <= 4'b0;
    end else begin
      if (response_valid_reg && response_ready) begin
        response_valid_reg <= 1'b0;
      end

      // Stage 0 -> Stage 1: accept and register recoded request.
      if (request_valid && request_ready) begin
        s1_valid <= 1'b1;
        s1_op <= request_operation;
        s1_fmt <= request_format;
        s1_rnd <= request_rounding;
        s1_tininess <= request_tininess_after_rounding;
        s1_raw_a <= request_a[31:0];
        s1_rec32_a <= in_rec32_a;
        s1_rec32_b <= in_rec32_b;
        s1_rec32_c <= in_rec32_c;
        if (ENABLE_F64) begin
          s1_rec64_a <= in_rec64_a;
          s1_rec64_b <= in_rec64_b;
          s1_rec64_c <= in_rec64_c;
        end
        if (request_operation == J_FPU_DIV || request_operation == J_FPU_SQRT) begin
          iterative_tininess <= request_tininess_after_rounding;
        end
      end

      // Stage 1 -> Stage 2: either launch iterative unit or capture execute output.
      if (s1_valid) begin
        s1_valid <= 1'b0;
        if (s1_iterative) begin
          iterative_pending <= 1'b1;
          iterative_format <= s1_fmt;
          iterative_sqrt <= s1_op == J_FPU_SQRT;
        end else begin
          s2_valid <= 1'b1;
          s2_is_recoded <= exec_is_recoded;
          s2_result_is_64 <= exec_result_is_64;
          s2_rec32 <= exec_rec32;
          if (ENABLE_F64) begin
            s2_rec64 <= exec_rec64;
          end
          s2_direct_result <= exec_direct_result;
          s2_flags <= exec_flags;
          s2_compare <= exec_compare;
        end
      end

      // Iterative completion -> Stage 2 (shared recFNToFN unrecoding).
      if (iterative_done) begin
        iterative_pending <= 1'b0;
        s2_valid <= 1'b1;
        s2_is_recoded <= 1'b1;
        s2_result_is_64 <= iterative_format == J_FPU_BINARY64;
        s2_rec32 <= rec32_div;
        if (ENABLE_F64) begin
          s2_rec64 <= rec64_div;
        end
        s2_direct_result <= 64'b0;
        s2_flags <= (iterative_format == J_FPU_BINARY32) ? flags32_div : flags64_div;
        s2_compare <= 4'b0;
      end

      // Stage 2 -> Stage 3: unrecode and register response.
      if (s2_valid) begin
        s2_valid <= 1'b0;
        response_valid_reg <= 1'b1;
        response_result_reg <= s2_is_recoded
            ? (s2_result_is_64 ? s2_bits64 : {32'b0, s2_bits32})
            : s2_direct_result;
        response_exception_flags_reg <= s2_flags;
        response_compare_reg <= s2_compare;
      end
    end
  end

  assign response_valid = response_valid_reg;
  assign response_result = response_result_reg;
  assign response_exception_flags = response_exception_flags_reg;
  assign response_compare = response_compare_reg;

`ifndef SYNTHESIS
  property response_stable_while_stalled;
    @(posedge clk) disable iff (reset)
      response_valid && !response_ready |=> response_valid &&
        $stable({response_result, response_exception_flags, response_compare});
  endproperty
  assert property (response_stable_while_stalled);

  property iterative_launch_ready;
    @(posedge clk) disable iff (reset)
      s1_valid && s1_iterative |->
        (s1_fmt == J_FPU_BINARY32 ? div32_in_ready : div64_in_ready);
  endproperty
  assert property (iterative_launch_ready);

  property iterative_operation_matches_response;
    @(posedge clk) disable iff (reset)
      iterative_done |->
        (iterative_format == J_FPU_BINARY32 ? div32_sqrt_op_out :
          div64_sqrt_op_out) == iterative_sqrt;
  endproperty
  assert property (iterative_operation_matches_response);

  property no_f64_when_disabled;
    @(posedge clk) disable iff (reset)
      (request_valid && request_ready && !ENABLE_F64) |->
        (request_format == J_FPU_BINARY32 &&
         request_operation != J_FPU_F32_TO_F64 &&
         request_operation != J_FPU_F64_TO_F32);
  endproperty
  assert property (no_f64_when_disabled);
`endif
endmodule

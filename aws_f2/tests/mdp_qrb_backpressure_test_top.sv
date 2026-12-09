module mdp_qrb_backpressure_test_top (
  input  logic clk,
  input  logic reset,
  input  logic queue_register_write,
  input  logic queue_register_priority,
  input  logic queue_register_select_qhl,
  input  logic [35:0] queue_register_wdata,
  input  logic [1:0] receive_valid,
  output logic [1:0] receive_ready,
  input  logic [35:0] receive_word0,
  input  logic [35:0] receive_word1,
  input  logic [1:0] receive_tail,
  input  logic suspend_valid,
  input  logic suspend_priority,
  input  logic [9:0] suspend_message_length,
  output logic suspend_ready,
  output logic suspend_early,
  output logic [35:0] qhl0,
  output logic [35:0] qhl1,
  output logic [1:0] queue_pending,
  output logic [1:0] queue_full,
  input  logic qrb_ready,
  output logic qrb_write,
  output logic [17:0] qrb_row_address,
  output logic [143:0] qrb_write_data,
  output logic [3:0] qrb_write_enable
);
  import j_machine_pkg::*;

  logic [J_PRIORITIES-1:0][MDP_WORD_WIDTH-1:0] receive_word_vector;
  /* verilator lint_off UNUSEDSIGNAL */
  mdp_word_t qbm [J_PRIORITIES];
  /* verilator lint_on UNUSEDSIGNAL */
  mdp_word_t qhl [J_PRIORITIES];

  always_comb begin
    receive_word_vector[0] = receive_word0;
    receive_word_vector[1] = receive_word1;
    qhl0 = qhl[0];
    qhl1 = qhl[1];
  end

  mdp_message_unit dut (
    .clk,
    .reset,
    .qrb_ready,
    .receive_valid,
    .receive_ready,
    .receive_word(receive_word_vector),
    .receive_tail,
    .queue_register_write,
    .queue_register_priority,
    .queue_register_select_qhl,
    .queue_register_wdata,
    .qbm,
    .qhl,
    .suspend_valid,
    .suspend_priority,
    .suspend_message_length,
    .suspend_ready,
    .suspend_early,
    .queue_pending,
    .queue_full,
    .qrb_write,
    .qrb_row_address,
    .qrb_write_data,
    .qrb_write_enable
  );
endmodule

// Per-core J-Machine node wrapper pairing one `j_node` with one private
// HardFloat FPU (`j_fpu_mmio_hardfloat`) directly on that node's memory port.
// Keeping this wrapper in `rtl/fpu/` leaves `rtl/j_node.sv` independent of
// `@berkeley_hardfloat` while offering a pin-compatible drop-in replacement for
// `j_node` with configurable FPU base address and binary64 enable.
module j_node_fpu #(
  parameter j_machine_pkg::mdp_phys_addr_t FPU_BASE_ADDRESS = 20'hfff00,
  parameter bit FPU_ENABLE_F64 = 1'b1
) (
  input  logic clk,
  input  logic reset,
  input  logic run_enable,
  input  logic external_interrupt,

  output logic memory_request_valid,
  input  logic memory_request_ready,
  output logic memory_request_write,
  output j_machine_pkg::mdp_phys_addr_t memory_request_address,
  output j_machine_pkg::mdp_word_t memory_request_wdata,
  input  logic memory_response_valid,
  input  j_machine_pkg::mdp_word_t memory_response_rdata,
  input  logic memory_response_dram_error,

  input  logic qrb_ready,
  output logic qrb_write,
  output logic [j_machine_pkg::MDP_ADDR_WIDTH-3:0] qrb_row_address,
  output logic [j_machine_pkg::MDP_ROW_WIDTH-1:0] qrb_write_data,
  output logic [j_machine_pkg::MDP_ROW_WORDS-1:0] qrb_write_enable,

  output logic [j_machine_pkg::J_PRIORITIES-1:0] network_tx_valid,
  input  logic [j_machine_pkg::J_PRIORITIES-1:0] network_tx_ready,
  output logic [j_machine_pkg::J_PRIORITIES-1:0][j_machine_pkg::J_FLIT_WIDTH-1:0] network_tx_flit,
  output logic [j_machine_pkg::J_PRIORITIES-1:0] network_tx_tail,
  input  logic [j_machine_pkg::J_PRIORITIES-1:0] network_rx_valid,
  output logic [j_machine_pkg::J_PRIORITIES-1:0] network_rx_ready,
  input  logic [j_machine_pkg::J_PRIORITIES-1:0][j_machine_pkg::J_FLIT_WIDTH-1:0] network_rx_flit,
  input  logic [j_machine_pkg::J_PRIORITIES-1:0] network_rx_tail,

  output logic [15:0] node_number,
  output logic background,
  output logic current_priority,
  output logic interrupt_mask,
  output logic fault_mode,
  output logic unchecked_mode,
  output logic [4:0] last_fault,
  output logic catastrophe,
  output logic [63:0] retired_instructions,
  output j_machine_pkg::mdp_word_t debug_current_ip,
  output j_machine_pkg::mdp_word_t debug_r0,
  output logic debug_fetch,
  output logic [7:0][j_machine_pkg::MDP_WORD_WIDTH-1:0] debug_registers,
  output logic [j_machine_pkg::J_PRIORITIES-1:0] queue_pending,
  output logic [j_machine_pkg::J_PRIORITIES-1:0] queue_full
);
  import j_machine_pkg::*;

  logic node_mem_req_valid;
  logic node_mem_req_ready;
  logic node_mem_req_write;
  mdp_phys_addr_t node_mem_req_address;
  mdp_word_t node_mem_req_wdata;
  logic node_mem_resp_valid;
  mdp_word_t node_mem_resp_rdata;
  logic node_mem_resp_dram_error;

  logic fpu_mem_req_valid;
  logic fpu_mem_req_ready;
  logic fpu_mem_req_write;
  mdp_phys_addr_t fpu_mem_req_address;
  mdp_word_t fpu_mem_req_wdata;
  logic fpu_mem_resp_valid;
  mdp_word_t fpu_mem_resp_rdata;
  logic fpu_mem_resp_error;

  logic is_fpu_address;
  logic read_pending;
  logic read_from_fpu;

  assign is_fpu_address = (node_mem_req_address >= FPU_BASE_ADDRESS)
      && (node_mem_req_address <= (FPU_BASE_ADDRESS + 20'd9));

  assign memory_request_valid = node_mem_req_valid && !is_fpu_address && !read_pending;
  assign memory_request_write = node_mem_req_write;
  assign memory_request_address = node_mem_req_address;
  assign memory_request_wdata = node_mem_req_wdata;

  assign fpu_mem_req_valid = node_mem_req_valid && is_fpu_address && !read_pending;
  assign fpu_mem_req_write = node_mem_req_write;
  assign fpu_mem_req_address = node_mem_req_address;
  assign fpu_mem_req_wdata = node_mem_req_wdata;

  assign node_mem_req_ready = !read_pending
      && (is_fpu_address ? fpu_mem_req_ready : memory_request_ready);

  assign node_mem_resp_valid = read_pending
      ? (read_from_fpu ? fpu_mem_resp_valid : memory_response_valid)
      : 1'b0;
  assign node_mem_resp_rdata = read_from_fpu
      ? fpu_mem_resp_rdata : memory_response_rdata;
  assign node_mem_resp_dram_error = read_from_fpu
      ? fpu_mem_resp_error : memory_response_dram_error;

  always_ff @(posedge clk) begin
    if (reset) begin
      read_pending <= 1'b0;
      read_from_fpu <= 1'b0;
    end else begin
      if (read_pending && node_mem_resp_valid) begin
        read_pending <= 1'b0;
      end else if (node_mem_req_valid && node_mem_req_ready && !node_mem_req_write) begin
        read_pending <= 1'b1;
        read_from_fpu <= is_fpu_address;
      end
    end
  end

  j_node node (
    .clk,
    .reset,
    .run_enable,
    .external_interrupt,
    .memory_request_valid(node_mem_req_valid),
    .memory_request_ready(node_mem_req_ready),
    .memory_request_write(node_mem_req_write),
    .memory_request_address(node_mem_req_address),
    .memory_request_wdata(node_mem_req_wdata),
    .memory_response_valid(node_mem_resp_valid),
    .memory_response_rdata(node_mem_resp_rdata),
    .memory_response_dram_error(node_mem_resp_dram_error),
    .qrb_ready,
    .qrb_write,
    .qrb_row_address,
    .qrb_write_data,
    .qrb_write_enable,
    .network_tx_valid,
    .network_tx_ready,
    .network_tx_flit,
    .network_tx_tail,
    .network_rx_valid,
    .network_rx_ready,
    .network_rx_flit,
    .network_rx_tail,
    .node_number,
    .background,
    .current_priority,
    .interrupt_mask,
    .fault_mode,
    .unchecked_mode,
    .last_fault,
    .catastrophe,
    .retired_instructions,
    .debug_current_ip,
    .debug_r0,
    .debug_fetch,
    .debug_registers,
    .queue_pending,
    .queue_full
  );

  j_fpu_mmio_hardfloat #(
    .BASE_ADDRESS(FPU_BASE_ADDRESS),
    .RESPOND_ON_WRITE(1'b0),
    .ENABLE_F64(FPU_ENABLE_F64)
  ) fpu (
    .clk,
    .reset,
    .memory_request_valid(fpu_mem_req_valid),
    .memory_request_ready(fpu_mem_req_ready),
    .memory_request_write(fpu_mem_req_write),
    .memory_request_address(fpu_mem_req_address),
    .memory_request_wdata(fpu_mem_req_wdata),
    .memory_response_valid(fpu_mem_resp_valid),
    .memory_response_rdata(fpu_mem_resp_rdata),
    .memory_response_error(fpu_mem_resp_error)
  );

`ifndef SYNTHESIS
  property request_targets_mutually_exclusive;
    @(posedge clk) disable iff (reset)
      !(memory_request_valid && fpu_mem_req_valid);
  endproperty
  assert property (request_targets_mutually_exclusive);

  property response_targets_mutually_exclusive;
    @(posedge clk) disable iff (reset)
      !(memory_response_valid && fpu_mem_resp_valid);
  endproperty
  assert property (response_targets_mutually_exclusive);

  property fpu_response_matches_pending;
    @(posedge clk) disable iff (reset)
      fpu_mem_resp_valid |-> (read_pending && read_from_fpu);
  endproperty
  assert property (fpu_response_matches_pending);

  property ram_response_matches_pending;
    @(posedge clk) disable iff (reset)
      memory_response_valid |-> (read_pending && !read_from_fpu);
  endproperty
  assert property (ram_response_matches_pending);
`endif
endmodule

// Test harness instantiating two independent per-core `j_node_fpu` nodes:
// - Node 0: full binary32 + binary64 per-core FPU (`FPU_ENABLE_F64 = 1'b1`)
// - Node 1: compact binary32-only per-core FPU (`FPU_ENABLE_F64 = 1'b0`)
// Each node has its own private backing RAM (`0x00000..0x03fff`) and private FPU
// mapped at `0xfff00..0xfff09`.
module j_node_fpu_test_top (
  input  logic clk,
  input  logic reset,
  input  logic run_enable,

  input  logic debug_write,
  input  logic debug_node,
  input  logic [13:0] debug_address,
  input  j_machine_pkg::mdp_word_t debug_wdata,
  output j_machine_pkg::mdp_word_t debug_rdata,

  output logic node0_catastrophe,
  output logic node1_catastrophe,
  output logic [4:0] node0_last_fault,
  output logic [4:0] node1_last_fault,
  output logic [63:0] node0_retired,
  output logic [63:0] node1_retired,
  output j_machine_pkg::mdp_word_t node0_ip,
  output j_machine_pkg::mdp_word_t node1_ip,
  output logic fpu_window_leaked
);
  import j_machine_pkg::*;

  localparam int NODES = 2;
  localparam int RAM_WORDS = 16384;
  localparam mdp_phys_addr_t FPU_BASE = 20'hfff00;

  logic [NODES-1:0] mem_req_valid;
  logic [NODES-1:0] mem_req_ready;
  logic [NODES-1:0] mem_req_write;
  logic [NODES-1:0][MDP_ADDR_WIDTH-1:0] mem_req_address;
  logic [NODES-1:0][MDP_WORD_WIDTH-1:0] mem_req_wdata;
  logic [NODES-1:0] mem_resp_valid;
  logic [NODES-1:0][MDP_WORD_WIDTH-1:0] mem_resp_rdata;
  logic [NODES-1:0] mem_resp_dram_error;

  logic [NODES-1:0] node_catastrophe;
  logic [NODES-1:0][4:0] node_last_fault;
  logic [NODES-1:0][63:0] node_retired;
  logic [NODES-1:0][MDP_WORD_WIDTH-1:0] node_ip;

  /* verilator lint_off UNUSEDSIGNAL */
  logic [NODES-1:0] qrb_write;
  logic [NODES-1:0][MDP_ADDR_WIDTH-3:0] qrb_row_address;
  logic [NODES-1:0][MDP_ROW_WIDTH-1:0] qrb_write_data;
  logic [NODES-1:0][MDP_ROW_WORDS-1:0] qrb_write_enable;
  logic [NODES-1:0][J_PRIORITIES-1:0] net_tx_valid;
  logic [NODES-1:0][J_PRIORITIES-1:0][J_FLIT_WIDTH-1:0] net_tx_flit;
  logic [NODES-1:0][J_PRIORITIES-1:0] net_tx_tail;
  logic [NODES-1:0][J_PRIORITIES-1:0] net_rx_ready;
  logic [NODES-1:0][15:0] node_number;
  logic [NODES-1:0] node_background;
  logic [NODES-1:0] node_priority;
  logic [NODES-1:0] node_interrupt_mask;
  logic [NODES-1:0] node_fault_mode;
  logic [NODES-1:0] node_unchecked_mode;
  logic [NODES-1:0][MDP_WORD_WIDTH-1:0] node_r0;
  logic [NODES-1:0] node_debug_fetch;
  logic [NODES-1:0][7:0][MDP_WORD_WIDTH-1:0] node_debug_registers;
  logic [NODES-1:0][J_PRIORITIES-1:0] node_queue_pending;
  logic [NODES-1:0][J_PRIORITIES-1:0] node_queue_full;
  /* verilator lint_on UNUSEDSIGNAL */

  mdp_word_t ram_store [NODES][0:RAM_WORDS-1];
  logic [NODES-1:0] leaked_reg;

  generate
    for (genvar i = 0; i < NODES; i++) begin : gen_nodes
      localparam bit ENABLE_F64 = (i == 0) ? 1'b1 : 1'b0;

      j_node_fpu #(
        .FPU_BASE_ADDRESS(FPU_BASE),
        .FPU_ENABLE_F64(ENABLE_F64)
      ) node_fpu (
        .clk,
        .reset,
        .run_enable,
        .external_interrupt(1'b0),
        .memory_request_valid(mem_req_valid[i]),
        .memory_request_ready(mem_req_ready[i]),
        .memory_request_write(mem_req_write[i]),
        .memory_request_address(mem_req_address[i]),
        .memory_request_wdata(mem_req_wdata[i]),
        .memory_response_valid(mem_resp_valid[i]),
        .memory_response_rdata(mem_resp_rdata[i]),
        .memory_response_dram_error(mem_resp_dram_error[i]),
        .qrb_ready(1'b1),
        .qrb_write(qrb_write[i]),
        .qrb_row_address(qrb_row_address[i]),
        .qrb_write_data(qrb_write_data[i]),
        .qrb_write_enable(qrb_write_enable[i]),
        .network_tx_valid(net_tx_valid[i]),
        .network_tx_ready('1),
        .network_tx_flit(net_tx_flit[i]),
        .network_tx_tail(net_tx_tail[i]),
        .network_rx_valid('0),
        .network_rx_ready(net_rx_ready[i]),
        .network_rx_flit('0),
        .network_rx_tail('0),
        .node_number(node_number[i]),
        .background(node_background[i]),
        .current_priority(node_priority[i]),
        .interrupt_mask(node_interrupt_mask[i]),
        .fault_mode(node_fault_mode[i]),
        .unchecked_mode(node_unchecked_mode[i]),
        .last_fault(node_last_fault[i]),
        .catastrophe(node_catastrophe[i]),
        .retired_instructions(node_retired[i]),
        .debug_current_ip(node_ip[i]),
        .debug_r0(node_r0[i]),
        .debug_fetch(node_debug_fetch[i]),
        .debug_registers(node_debug_registers[i]),
        .queue_pending(node_queue_pending[i]),
        .queue_full(node_queue_full[i])
      );

      assign mem_req_ready[i] = 1'b1;

      always_ff @(posedge clk) begin
        if (reset) begin
          mem_resp_valid[i] <= 1'b0;
          mem_resp_rdata[i] <= '0;
          mem_resp_dram_error[i] <= 1'b0;
          leaked_reg[i] <= 1'b0;
        end else begin
          mem_resp_valid[i] <= 1'b0;
          mem_resp_dram_error[i] <= 1'b0;

          if (mem_req_valid[i] && mem_req_ready[i]) begin
            if (mem_req_address[i] >= FPU_BASE && mem_req_address[i] <= (FPU_BASE + 20'd9)) begin
              leaked_reg[i] <= 1'b1;
            end
            if (mem_req_write[i]) begin
              if (mem_req_address[i] < 20'(RAM_WORDS)
                  && !(mem_req_address[i] >= 20'h01000 && mem_req_address[i] <= 20'h01fff)) begin
                ram_store[i][mem_req_address[i][13:0]] <= mem_req_wdata[i];
              end
            end else begin
              mem_resp_valid[i] <= 1'b1;
              mem_resp_rdata[i] <= (mem_req_address[i] < 20'(RAM_WORDS))
                  ? ram_store[i][mem_req_address[i][13:0]]
                  : '0;
            end
          end
        end

        if (debug_write && debug_node == i[0]) begin
          ram_store[i][debug_address] <= debug_wdata;
        end
      end
    end
  endgenerate

  assign debug_rdata = ram_store[debug_node][debug_address];
  assign node0_catastrophe = node_catastrophe[0];
  assign node1_catastrophe = node_catastrophe[1];
  assign node0_last_fault = node_last_fault[0];
  assign node1_last_fault = node_last_fault[1];
  assign node0_retired = node_retired[0];
  assign node1_retired = node_retired[1];
  assign node0_ip = node_ip[0];
  assign node1_ip = node_ip[1];
  assign fpu_window_leaked = |leaked_reg;
endmodule

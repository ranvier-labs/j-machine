module j_machine_f2_core_test_top (
  input  logic clk,
  input  logic reset,

  input  logic [31:0] ocl_awaddr,
  input  logic ocl_awvalid,
  output logic ocl_awready,
  input  logic [31:0] ocl_wdata,
  input  logic [3:0] ocl_wstrb,
  input  logic ocl_wvalid,
  output logic ocl_wready,
  output logic [1:0] ocl_bresp,
  output logic ocl_bvalid,
  input  logic ocl_bready,
  input  logic [31:0] ocl_araddr,
  input  logic ocl_arvalid,
  output logic ocl_arready,
  output logic [31:0] ocl_rdata,
  output logic [1:0] ocl_rresp,
  output logic ocl_rvalid,
  input  logic ocl_rready,

  output logic memory_busy,
  output logic any_catastrophe,

  output logic [15:0] pcim_awid,
  output logic [63:0] pcim_awaddr,
  output logic pcim_awvalid,
  input  logic pcim_awready,
  output logic [15:0] pcim_wid,
  output logic [511:0] pcim_wdata,
  output logic [63:0] pcim_wstrb,
  output logic pcim_wlast,
  output logic pcim_wvalid,
  input  logic pcim_wready,
  input  logic [15:0] pcim_bid,
  input  logic [1:0] pcim_bresp,
  input  logic pcim_bvalid,
  output logic pcim_bready,
  output logic [15:0] pcim_arid,
  output logic [63:0] pcim_araddr,
  output logic pcim_arvalid,
  input  logic pcim_arready,
  input  logic [15:0] pcim_rid,
  input  logic [511:0] pcim_rdata,
  input  logic [1:0] pcim_rresp,
  input  logic pcim_rlast,
  input  logic pcim_rvalid,
  output logic pcim_rready
);
  logic run_enable;
  logic soft_reset;
  logic [63:0] host_memory_base;
  logic [0:0] debug_node;
  logic [1:0] clear_memory_errors;
  logic memory_write_error;
  logic memory_read_error;
  logic [15:0] debug_node_number;
  logic debug_background;
  logic debug_priority;
  logic debug_interrupt_mask;
  logic debug_fault_mode;
  logic debug_unchecked_mode;
  logic [4:0] debug_last_fault;
  logic debug_catastrophe;
  logic [63:0] debug_retired_instructions;
  logic [j_machine_pkg::MDP_WORD_WIDTH-1:0] debug_ip;
  logic [j_machine_pkg::MDP_WORD_WIDTH-1:0] debug_r0;
  logic [j_machine_pkg::J_PRIORITIES-1:0] debug_queue_pending;
  logic [j_machine_pkg::J_PRIORITIES-1:0] debug_queue_full;

  /* verilator lint_off UNUSEDSIGNAL */
  logic [7:0] unused_awlen;
  logic [2:0] unused_awsize;
  logic [1:0] unused_awburst;
  logic [3:0] unused_awcache;
  logic unused_awlock;
  logic [2:0] unused_awprot;
  logic [3:0] unused_awqos;
  logic [54:0] unused_awuser;
  logic [63:0] unused_wuser;
  logic [7:0] unused_arlen;
  logic [2:0] unused_arsize;
  logic [1:0] unused_arburst;
  logic [3:0] unused_arcache;
  logic unused_arlock;
  logic [2:0] unused_arprot;
  logic [3:0] unused_arqos;
  logic [54:0] unused_aruser;
  /* verilator lint_on UNUSEDSIGNAL */

  cl_j_machine_ocl #(.NODE_INDEX_WIDTH(1)) ocl (
    .clk,
    .reset,
    .s_awaddr(ocl_awaddr),
    .s_awvalid(ocl_awvalid),
    .s_awready(ocl_awready),
    .s_wdata(ocl_wdata),
    .s_wstrb(ocl_wstrb),
    .s_wvalid(ocl_wvalid),
    .s_wready(ocl_wready),
    .s_bresp(ocl_bresp),
    .s_bvalid(ocl_bvalid),
    .s_bready(ocl_bready),
    .s_araddr(ocl_araddr),
    .s_arvalid(ocl_arvalid),
    .s_arready(ocl_arready),
    .s_rdata(ocl_rdata),
    .s_rresp(ocl_rresp),
    .s_rvalid(ocl_rvalid),
    .s_rready(ocl_rready),
    .run_enable,
    .soft_reset,
    .host_memory_base,
    .debug_node,
    .clear_memory_errors,
    .memory_busy,
    .memory_write_error,
    .memory_read_error,
    .any_catastrophe,
    .debug_node_number,
    .debug_background,
    .debug_priority,
    .debug_interrupt_mask,
    .debug_fault_mode,
    .debug_unchecked_mode,
    .debug_last_fault,
    .debug_catastrophe,
    .debug_retired_instructions,
    .debug_ip,
    .debug_r0,
    .debug_queue_pending,
    .debug_queue_full
  );

  j_machine_f2_core #(
    .X_SIZE(2),
    .Y_SIZE(1),
    .Z_SIZE(1),
    .MAX_OUTSTANDING(4)
  ) core (
    .clk,
    .reset,
    .mesh_reset(soft_reset),
    .pcim_quiesce(soft_reset),
    .run_enable(run_enable && !soft_reset),
    .host_memory_base,
    .debug_node,
    .clear_memory_errors,
    .memory_busy,
    .memory_write_error,
    .memory_read_error,
    .any_catastrophe,
    .debug_node_number,
    .debug_background,
    .debug_priority,
    .debug_interrupt_mask,
    .debug_fault_mode,
    .debug_unchecked_mode,
    .debug_last_fault,
    .debug_catastrophe,
    .debug_retired_instructions,
    .debug_ip,
    .debug_r0,
    .debug_queue_pending,
    .debug_queue_full,
    .pcim_awid,
    .pcim_awaddr,
    .pcim_awlen(unused_awlen),
    .pcim_awsize(unused_awsize),
    .pcim_awburst(unused_awburst),
    .pcim_awcache(unused_awcache),
    .pcim_awlock(unused_awlock),
    .pcim_awprot(unused_awprot),
    .pcim_awqos(unused_awqos),
    .pcim_awuser(unused_awuser),
    .pcim_awvalid,
    .pcim_awready,
    .pcim_wid,
    .pcim_wdata,
    .pcim_wstrb,
    .pcim_wlast,
    .pcim_wuser(unused_wuser),
    .pcim_wvalid,
    .pcim_wready,
    .pcim_bid,
    .pcim_bresp,
    .pcim_bvalid,
    .pcim_bready,
    .pcim_arid,
    .pcim_araddr,
    .pcim_arlen(unused_arlen),
    .pcim_arsize(unused_arsize),
    .pcim_arburst(unused_arburst),
    .pcim_arcache(unused_arcache),
    .pcim_arlock(unused_arlock),
    .pcim_arprot(unused_arprot),
    .pcim_arqos(unused_arqos),
    .pcim_aruser(unused_aruser),
    .pcim_arvalid,
    .pcim_arready,
    .pcim_rid,
    .pcim_rdata,
    .pcim_rresp,
    .pcim_rlast,
    .pcim_ruser(64'b0),
    .pcim_rvalid,
    .pcim_rready
  );
endmodule

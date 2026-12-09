module j_machine_f2_pcim_memory_test_top (
  input  logic clk,
  input  logic reset,
  input  logic quiesce,
  input  logic [63:0] host_memory_base,
  input  logic [3:0] cpu_request_valid,
  output logic [3:0] cpu_request_ready,
  input  logic [3:0] cpu_request_write,
  input  logic [19:0] cpu_request_address0,
  input  logic [19:0] cpu_request_address1,
  input  logic [19:0] cpu_request_address2,
  input  logic [19:0] cpu_request_address3,
  input  logic [35:0] cpu_request_wdata0,
  input  logic [35:0] cpu_request_wdata1,
  input  logic [35:0] cpu_request_wdata2,
  input  logic [35:0] cpu_request_wdata3,
  output logic [3:0] cpu_response_valid,
  output logic [35:0] cpu_response_rdata0,
  output logic [35:0] cpu_response_rdata1,
  output logic [35:0] cpu_response_rdata2,
  output logic [35:0] cpu_response_rdata3,
  output logic [3:0] cpu_response_dram_error,
  input  logic [3:0] qrb_write,
  output logic [3:0] qrb_ready,
  input  logic [17:0] qrb_row_address0,
  input  logic [17:0] qrb_row_address1,
  input  logic [17:0] qrb_row_address2,
  input  logic [17:0] qrb_row_address3,
  input  logic [143:0] qrb_write_data0,
  input  logic [143:0] qrb_write_data1,
  input  logic [143:0] qrb_write_data2,
  input  logic [143:0] qrb_write_data3,
  input  logic [3:0] qrb_write_enable0,
  input  logic [3:0] qrb_write_enable1,
  input  logic [3:0] qrb_write_enable2,
  input  logic [3:0] qrb_write_enable3,
  output logic busy,
  output logic write_error,
  output logic read_error,
  input  logic [1:0] clear_errors,
  output logic [15:0] pcim_awid,
  output logic [63:0] pcim_awaddr,
  output logic pcim_awvalid,
  input  logic pcim_awready,
  output logic [15:0] pcim_wid,
  output logic [511:0] pcim_wdata,
  output logic [63:0] pcim_wstrb,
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
  logic [3:0][19:0] addresses;
  logic [3:0][35:0] write_words;
  logic [3:0][35:0] response_words;
  logic [3:0][17:0] row_addresses;
  logic [3:0][143:0] row_data;
  logic [3:0][3:0] row_enable;

  /* verilator lint_off UNUSEDSIGNAL */
  logic [7:0] unused_awlen;
  logic [2:0] unused_awsize;
  logic [1:0] unused_awburst;
  logic [3:0] unused_awcache;
  logic unused_awlock;
  logic [2:0] unused_awprot;
  logic [3:0] unused_awqos;
  logic [54:0] unused_awuser;
  logic unused_wlast;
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

  always_comb begin
    addresses[0] = cpu_request_address0;
    addresses[1] = cpu_request_address1;
    addresses[2] = cpu_request_address2;
    addresses[3] = cpu_request_address3;
    write_words[0] = cpu_request_wdata0;
    write_words[1] = cpu_request_wdata1;
    write_words[2] = cpu_request_wdata2;
    write_words[3] = cpu_request_wdata3;
    row_addresses[0] = qrb_row_address0;
    row_addresses[1] = qrb_row_address1;
    row_addresses[2] = qrb_row_address2;
    row_addresses[3] = qrb_row_address3;
    row_data[0] = qrb_write_data0;
    row_data[1] = qrb_write_data1;
    row_data[2] = qrb_write_data2;
    row_data[3] = qrb_write_data3;
    row_enable[0] = qrb_write_enable0;
    row_enable[1] = qrb_write_enable1;
    row_enable[2] = qrb_write_enable2;
    row_enable[3] = qrb_write_enable3;
    cpu_response_rdata0 = response_words[0];
    cpu_response_rdata1 = response_words[1];
    cpu_response_rdata2 = response_words[2];
    cpu_response_rdata3 = response_words[3];
  end

  j_machine_f2_pcim_memory #(
    .NODES(4),
    .NODE_INDEX_WIDTH(2),
    .MAX_OUTSTANDING(4)
  ) dut (
    .clk,
    .reset,
    .quiesce,
    .host_memory_base,
    .cpu_request_valid,
    .cpu_request_ready,
    .cpu_request_write,
    .cpu_request_address(addresses),
    .cpu_request_wdata(write_words),
    .cpu_response_valid,
    .cpu_response_rdata(response_words),
    .cpu_response_dram_error,
    .qrb_write,
    .qrb_ready,
    .qrb_row_address(row_addresses),
    .qrb_write_data(row_data),
    .qrb_write_enable(row_enable),
    .busy,
    .write_error,
    .read_error,
    .clear_errors,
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
    .pcim_wlast(unused_wlast),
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

module j_machine_f2_pcim_memory #(
  parameter int NODES = 512,
  parameter int NODE_INDEX_WIDTH = NODES <= 1 ? 1 : $clog2(NODES),
  parameter int MAX_OUTSTANDING = 8,
  parameter int GROUP_SIZE = 16
) (
  input  logic clk,
  input  logic reset,
  input  logic quiesce,
  input  logic [63:0] host_memory_base,

  input  logic [NODES-1:0] cpu_request_valid,
  output logic [NODES-1:0] cpu_request_ready,
  input  logic [NODES-1:0] cpu_request_write,
  input  logic [NODES-1:0][j_machine_pkg::MDP_ADDR_WIDTH-1:0]
      cpu_request_address,
  input  logic [NODES-1:0][j_machine_pkg::MDP_WORD_WIDTH-1:0]
      cpu_request_wdata,
  output logic [NODES-1:0] cpu_response_valid,
  output logic [NODES-1:0][j_machine_pkg::MDP_WORD_WIDTH-1:0]
      cpu_response_rdata,
  output logic [NODES-1:0] cpu_response_dram_error,

  input  logic [NODES-1:0] qrb_write,
  output logic [NODES-1:0] qrb_ready,
  input  logic [NODES-1:0][j_machine_pkg::MDP_ADDR_WIDTH-3:0]
      qrb_row_address,
  input  logic [NODES-1:0][j_machine_pkg::MDP_ROW_WIDTH-1:0]
      qrb_write_data,
  input  logic [NODES-1:0][j_machine_pkg::MDP_ROW_WORDS-1:0]
      qrb_write_enable,

  output logic busy,
  output logic write_error,
  output logic read_error,
  input  logic [1:0] clear_errors,

  output logic [15:0] pcim_awid,
  output logic [63:0] pcim_awaddr,
  output logic [7:0] pcim_awlen,
  output logic [2:0] pcim_awsize,
  output logic [1:0] pcim_awburst,
  output logic [3:0] pcim_awcache,
  output logic pcim_awlock,
  output logic [2:0] pcim_awprot,
  output logic [3:0] pcim_awqos,
  output logic [54:0] pcim_awuser,
  output logic pcim_awvalid,
  input  logic pcim_awready,

  output logic [15:0] pcim_wid,
  output logic [511:0] pcim_wdata,
  output logic [63:0] pcim_wstrb,
  output logic pcim_wlast,
  output logic [63:0] pcim_wuser,
  output logic pcim_wvalid,
  input  logic pcim_wready,

  input  logic [15:0] pcim_bid,
  input  logic [1:0] pcim_bresp,
  input  logic pcim_bvalid,
  output logic pcim_bready,

  output logic [15:0] pcim_arid,
  output logic [63:0] pcim_araddr,
  output logic [7:0] pcim_arlen,
  output logic [2:0] pcim_arsize,
  output logic [1:0] pcim_arburst,
  output logic [3:0] pcim_arcache,
  output logic pcim_arlock,
  output logic [2:0] pcim_arprot,
  output logic [3:0] pcim_arqos,
  output logic [54:0] pcim_aruser,
  output logic pcim_arvalid,
  input  logic pcim_arready,

  input  logic [15:0] pcim_rid,
  input  logic [511:0] pcim_rdata,
  input  logic [1:0] pcim_rresp,
  input  logic pcim_rlast,
  /* verilator lint_off UNUSEDSIGNAL */
  input  logic [63:0] pcim_ruser,
  /* verilator lint_on UNUSEDSIGNAL */
  input  logic pcim_rvalid,
  output logic pcim_rready
);
  import j_machine_pkg::*;

  localparam int SLOT_WIDTH = MAX_OUTSTANDING <= 1 ? 1 : $clog2(MAX_OUTSTANDING);
  localparam int NUM_GROUPS = (NODES + GROUP_SIZE - 1) / GROUP_SIZE;
  localparam int GROUP_INDEX_WIDTH = NUM_GROUPS <= 1 ? 1 : $clog2(NUM_GROUPS);
  localparam int LOCAL_INDEX_WIDTH = GROUP_SIZE <= 1 ? 1 : $clog2(GROUP_SIZE);

  // Per-node in-flight hazard tracker: at most one outstanding PCIM operation
  // per node guarantees per-node ordering (including QRB writes completing
  // before any subsequent CPU read to that node).
  logic [NODES-1:0] node_inflight;

  // Write transaction slot table & ordered AW/W issue FIFOs.
  logic [MAX_OUTSTANDING-1:0] wslot_valid;
  logic [NODE_INDEX_WIDTH-1:0] wslot_node [MAX_OUTSTANDING];
  logic [63:0] wslot_addr [MAX_OUTSTANDING];
  logic [511:0] wslot_data [MAX_OUTSTANDING];
  logic [63:0] wslot_strb [MAX_OUTSTANDING];

  logic [SLOT_WIDTH-1:0] aw_fifo [MAX_OUTSTANDING];
  logic [SLOT_WIDTH:0] aw_head;
  logic [SLOT_WIDTH:0] aw_tail;
  logic [SLOT_WIDTH-1:0] w_fifo [MAX_OUTSTANDING];
  logic [SLOT_WIDTH:0] w_head;
  logic [SLOT_WIDTH:0] w_tail;

  // Read transaction slot table & ordered AR issue FIFO.
  logic [MAX_OUTSTANDING-1:0] rslot_valid;
  logic [MAX_OUTSTANDING-1:0] rslot_error;
  logic [NODE_INDEX_WIDTH-1:0] rslot_node [MAX_OUTSTANDING];
  logic [2:0] rslot_lane [MAX_OUTSTANDING];
  logic [63:0] rslot_addr [MAX_OUTSTANDING];

  logic [SLOT_WIDTH-1:0] ar_fifo [MAX_OUTSTANDING];
  logic [SLOT_WIDTH:0] ar_head;
  logic [SLOT_WIDTH:0] ar_tail;

  logic has_free_wslot;
  logic [SLOT_WIDTH-1:0] free_wslot;
  logic has_free_rslot;
  logic [SLOT_WIDTH-1:0] free_rslot;

  logic [NODES-1:0] qrb_eligible;
  logic [NODES-1:0] cpu_eligible;

  logic selected_valid;
  logic selected_qrb;
  logic [NODE_INDEX_WIDTH-1:0] selected_node;
  logic selected_write;
  logic selected_rom_write;
  logic [63:0] selected_address;
  logic [2:0] selected_lane;
  logic [511:0] selected_wdata;
  logic [63:0] selected_wstrb;

  // Each architectural word occupies one 64-bit lane. Eight consecutive words
  // therefore fit exactly in one F2 PCIM beat. A node occupies 8 MiB, and all
  // 512 complete 20-bit address spaces occupy a contiguous 4 GiB aperture.
  function automatic logic [63:0] cpu_byte_address(
      input logic [NODE_INDEX_WIDTH-1:0] node,
      input logic [MDP_ADDR_WIDTH-1:3] beat_address
  );
    cpu_byte_address = host_memory_base
        + (64'(node) << 23)
        + (64'(beat_address) << 6);
  endfunction

  function automatic logic [63:0] qrb_byte_address(
      input logic [NODE_INDEX_WIDTH-1:0] node,
      input logic [MDP_ADDR_WIDTH-3:1] beat_address
  );
    qrb_byte_address = host_memory_base
        + (64'(node) << 23)
        + (64'(beat_address) << 6);
  endfunction

  always_comb begin
    has_free_wslot = 1'b0;
    free_wslot = '0;
    for (int slot = 0; slot < MAX_OUTSTANDING; slot++) begin
      if (!has_free_wslot && !wslot_valid[slot]) begin
        has_free_wslot = 1'b1;
        free_wslot = SLOT_WIDTH'(slot);
      end
    end

    has_free_rslot = 1'b0;
    free_rslot = '0;
    for (int slot = 0; slot < MAX_OUTSTANDING; slot++) begin
      if (!has_free_rslot && !rslot_valid[slot]) begin
        has_free_rslot = 1'b1;
        free_rslot = SLOT_WIDTH'(slot);
      end
    end

    for (int idx = 0; idx < NODES; idx++) begin
      qrb_eligible[idx] = !quiesce && qrb_write[idx] && !node_inflight[idx]
          && has_free_wslot;
      cpu_eligible[idx] = !quiesce && cpu_request_valid[idx] && !node_inflight[idx]
          && (cpu_request_write[idx] ? has_free_wslot : has_free_rslot);
    end
  end

  // Two-level pipelined hierarchical tree arbiter for large meshes (NODES >
  // GROUP_SIZE), collapsing to a direct single-group round-robin arbiter for
  // small test meshes (NODES <= GROUP_SIZE).
  generate
    if (NUM_GROUPS == 1) begin : gen_single_group_arb
      logic [NODE_INDEX_WIDTH-1:0] rr_node;

      always_comb begin
        selected_valid = 1'b0;
        selected_qrb = 1'b0;
        selected_node = '0;
        for (int offset = 0; offset < NODES; offset++) begin
          logic [NODE_INDEX_WIDTH-1:0] candidate;
          candidate = NODE_INDEX_WIDTH'((int'(rr_node) + offset) % NODES);
          if (!selected_valid && qrb_eligible[candidate]) begin
            selected_valid = 1'b1;
            selected_qrb = 1'b1;
            selected_node = candidate;
          end
        end
        for (int offset = 0; offset < NODES; offset++) begin
          logic [NODE_INDEX_WIDTH-1:0] candidate;
          candidate = NODE_INDEX_WIDTH'((int'(rr_node) + offset) % NODES);
          if (!selected_valid && cpu_eligible[candidate]) begin
            selected_valid = 1'b1;
            selected_qrb = 1'b0;
            selected_node = candidate;
          end
        end
      end

      always_ff @(posedge clk) begin
        if (reset) begin
          rr_node <= '0;
        end else if (selected_valid) begin
          rr_node <= NODE_INDEX_WIDTH'((int'(selected_node) + 1) % NODES);
        end
      end
    end else begin : gen_tree_arb
      logic [GROUP_INDEX_WIDTH-1:0] group_rr_ptr;
      logic [LOCAL_INDEX_WIDTH-1:0] local_rr_ptr [NUM_GROUPS];

      logic [NUM_GROUPS-1:0] grp_qrb_valid_d;
      logic [NODE_INDEX_WIDTH-1:0] grp_qrb_node_d [NUM_GROUPS];
      logic [NUM_GROUPS-1:0] grp_cpu_valid_d;
      logic [NODE_INDEX_WIDTH-1:0] grp_cpu_node_d [NUM_GROUPS];

      logic [NUM_GROUPS-1:0] grp_qrb_valid_q;
      logic [NODE_INDEX_WIDTH-1:0] grp_qrb_node_q [NUM_GROUPS];
      logic [NUM_GROUPS-1:0] grp_cpu_valid_q;
      logic [NODE_INDEX_WIDTH-1:0] grp_cpu_node_q [NUM_GROUPS];

      logic [GROUP_INDEX_WIDTH-1:0] selected_group;

      // Stage 1: parallel GROUP_SIZE-way round-robin within each group.
      always_comb begin
        for (int g = 0; g < NUM_GROUPS; g++) begin
          grp_qrb_valid_d[g] = 1'b0;
          grp_qrb_node_d[g] = '0;
          grp_cpu_valid_d[g] = 1'b0;
          grp_cpu_node_d[g] = '0;
          for (int offset = 0; offset < GROUP_SIZE; offset++) begin
            int local_idx;
            int global_idx;
            local_idx = (int'(local_rr_ptr[g]) + offset) % GROUP_SIZE;
            global_idx = g * GROUP_SIZE + local_idx;
            if (global_idx < NODES) begin
              if (!grp_qrb_valid_d[g] && qrb_eligible[global_idx]) begin
                grp_qrb_valid_d[g] = 1'b1;
                grp_qrb_node_d[g] = NODE_INDEX_WIDTH'(global_idx);
              end
              if (!grp_cpu_valid_d[g] && cpu_eligible[global_idx]) begin
                grp_cpu_valid_d[g] = 1'b1;
                grp_cpu_node_d[g] = NODE_INDEX_WIDTH'(global_idx);
              end
            end
          end
        end
      end

      // Stage 2: NUM_GROUPS-way round-robin across registered group winners,
      // re-checking live eligibility so accepted/quiesced candidates are never
      // double-issued.
      always_comb begin
        selected_valid = 1'b0;
        selected_qrb = 1'b0;
        selected_node = '0;
        selected_group = '0;

        for (int offset = 0; offset < NUM_GROUPS; offset++) begin
          logic [GROUP_INDEX_WIDTH-1:0] g;
          g = GROUP_INDEX_WIDTH'((int'(group_rr_ptr) + offset) % NUM_GROUPS);
          if (!selected_valid && grp_qrb_valid_q[g]
              && qrb_eligible[grp_qrb_node_q[g]]) begin
            selected_valid = 1'b1;
            selected_qrb = 1'b1;
            selected_node = grp_qrb_node_q[g];
            selected_group = g;
          end
        end
        for (int offset = 0; offset < NUM_GROUPS; offset++) begin
          logic [GROUP_INDEX_WIDTH-1:0] g;
          g = GROUP_INDEX_WIDTH'((int'(group_rr_ptr) + offset) % NUM_GROUPS);
          if (!selected_valid && grp_cpu_valid_q[g]
              && cpu_eligible[grp_cpu_node_q[g]]) begin
            selected_valid = 1'b1;
            selected_qrb = 1'b0;
            selected_node = grp_cpu_node_q[g];
            selected_group = g;
          end
        end
      end

      always_ff @(posedge clk) begin
        if (reset) begin
          group_rr_ptr <= '0;
          grp_qrb_valid_q <= '0;
          grp_cpu_valid_q <= '0;
          for (int g = 0; g < NUM_GROUPS; g++) begin
            local_rr_ptr[g] <= '0;
            grp_qrb_node_q[g] <= '0;
            grp_cpu_node_q[g] <= '0;
          end
        end else begin
          grp_qrb_valid_q <= grp_qrb_valid_d;
          grp_cpu_valid_q <= grp_cpu_valid_d;
          for (int g = 0; g < NUM_GROUPS; g++) begin
            grp_qrb_node_q[g] <= grp_qrb_node_d[g];
            grp_cpu_node_q[g] <= grp_cpu_node_d[g];
          end
          if (selected_valid) begin
            group_rr_ptr <= GROUP_INDEX_WIDTH'(
                (int'(selected_group) + 1) % NUM_GROUPS);
            local_rr_ptr[selected_group] <= LOCAL_INDEX_WIDTH'(
                (int'(selected_node) + 1) % GROUP_SIZE);
          end
        end
      end
    end
  endgenerate

  always_comb begin
    selected_write = 1'b0;
    selected_rom_write = 1'b0;
    selected_address = '0;
    selected_lane = '0;
    selected_wdata = '0;
    selected_wstrb = '0;
    if (selected_valid && selected_qrb) begin
      selected_write = 1'b1;
      // Architectural ROM ($01000-$01fff, rows $00400-$007ff) is write-protected
      // on queue-row commits as well as CPU writes.
      selected_rom_write = qrb_row_address[selected_node] >= 18'h00400
          && qrb_row_address[selected_node] <= 18'h007ff;
      selected_address = qrb_byte_address(
          selected_node, qrb_row_address[selected_node][MDP_ADDR_WIDTH-3:1]);
      selected_lane = {qrb_row_address[selected_node][0], 2'b00};
      for (int word_index = 0; word_index < MDP_ROW_WORDS; word_index++) begin
        selected_wdata[(int'(selected_lane) + word_index)*64 +: MDP_WORD_WIDTH]
            = qrb_write_data[selected_node][word_index*MDP_WORD_WIDTH
                                            +: MDP_WORD_WIDTH];
        if (qrb_write_enable[selected_node][word_index]) begin
          selected_wstrb[(int'(selected_lane) + word_index)*8 +: 8] = 8'hff;
        end
      end
    end else if (selected_valid) begin
      selected_write = cpu_request_write[selected_node];
      selected_rom_write = selected_write
          && cpu_request_address[selected_node] >= 20'h01000
          && cpu_request_address[selected_node] <= 20'h01fff;
      selected_address = cpu_byte_address(
          selected_node,
          cpu_request_address[selected_node][MDP_ADDR_WIDTH-1:3]);
      selected_lane = cpu_request_address[selected_node][2:0];
      selected_wdata[selected_lane*64 +: MDP_WORD_WIDTH]
          = cpu_request_wdata[selected_node];
      selected_wstrb[selected_lane*8 +: 8] = 8'hff;
    end
  end

  always_comb begin
    cpu_request_ready = '0;
    qrb_ready = '0;
    if (selected_valid) begin
      if (selected_qrb) begin
        qrb_ready[selected_node] = 1'b1;
      end else begin
        cpu_request_ready[selected_node] = 1'b1;
      end
    end
  end

  logic aw_empty;
  logic w_empty;
  logic ar_empty;
  logic [SLOT_WIDTH-1:0] aw_front_slot;
  logic [SLOT_WIDTH-1:0] w_front_slot;
  logic [SLOT_WIDTH-1:0] ar_front_slot;

  assign aw_empty = aw_head == aw_tail;
  assign w_empty = w_head == w_tail;
  assign ar_empty = ar_head == ar_tail;
  assign aw_front_slot = aw_fifo[aw_head[SLOT_WIDTH-1:0]];
  assign w_front_slot = w_fifo[w_head[SLOT_WIDTH-1:0]];
  assign ar_front_slot = ar_fifo[ar_head[SLOT_WIDTH-1:0]];

  assign busy = (|wslot_valid) || (|rslot_valid);

  assign pcim_awid = {{(16-SLOT_WIDTH){1'b0}}, aw_front_slot};
  assign pcim_awaddr = wslot_addr[aw_front_slot];
  assign pcim_awlen = 8'b0;
  assign pcim_awsize = 3'd6;
  assign pcim_awburst = 2'b01;
  assign pcim_awcache = 4'b0011;
  assign pcim_awlock = 1'b0;
  assign pcim_awprot = 3'b000;
  assign pcim_awqos = 4'b0000;
  assign pcim_awuser = 55'b0;
  assign pcim_awvalid = !aw_empty;

  assign pcim_wid = {{(16-SLOT_WIDTH){1'b0}}, w_front_slot};
  assign pcim_wdata = wslot_data[w_front_slot];
  assign pcim_wstrb = wslot_strb[w_front_slot];
  assign pcim_wlast = 1'b1;
  assign pcim_wuser = 64'b0;
  assign pcim_wvalid = !w_empty;
  assign pcim_bready = |wslot_valid;

  assign pcim_arid = {{(16-SLOT_WIDTH){1'b0}}, ar_front_slot};
  assign pcim_araddr = rslot_addr[ar_front_slot];
  assign pcim_arlen = 8'b0;
  assign pcim_arsize = 3'd6;
  assign pcim_arburst = 2'b01;
  assign pcim_arcache = 4'b0011;
  assign pcim_arlock = 1'b0;
  assign pcim_arprot = 3'b000;
  assign pcim_arqos = 4'b0000;
  assign pcim_aruser = 55'b0;
  assign pcim_arvalid = !ar_empty;
  assign pcim_rready = |rslot_valid;

  always_ff @(posedge clk) begin
    cpu_response_valid <= '0;
    cpu_response_dram_error <= '0;

    if (reset) begin
      node_inflight <= '0;
      wslot_valid <= '0;
      aw_head <= '0;
      aw_tail <= '0;
      w_head <= '0;
      w_tail <= '0;
      rslot_valid <= '0;
      rslot_error <= '0;
      ar_head <= '0;
      ar_tail <= '0;
      for (int idx = 0; idx < NODES; idx++) begin
        cpu_response_rdata[idx] <= '0;
      end
      write_error <= 1'b0;
      read_error <= 1'b0;
      for (int slot = 0; slot < MAX_OUTSTANDING; slot++) begin
        wslot_node[slot] <= '0;
        wslot_addr[slot] <= '0;
        wslot_data[slot] <= '0;
        wslot_strb[slot] <= '0;
        aw_fifo[slot] <= '0;
        w_fifo[slot] <= '0;
        rslot_node[slot] <= '0;
        rslot_lane[slot] <= '0;
        rslot_addr[slot] <= '0;
        ar_fifo[slot] <= '0;
      end
    end else begin
      if (clear_errors[0]) write_error <= 1'b0;
      if (clear_errors[1]) read_error <= 1'b0;

      // Accept a newly arbitrated request into an available write or read slot.
      if (selected_valid && !selected_rom_write) begin
        if (selected_write) begin
          wslot_valid[free_wslot] <= 1'b1;
          wslot_node[free_wslot] <= selected_node;
          wslot_addr[free_wslot] <= selected_address;
          wslot_data[free_wslot] <= selected_wdata;
          wslot_strb[free_wslot] <= selected_wstrb;
          aw_fifo[aw_tail[SLOT_WIDTH-1:0]] <= free_wslot;
          aw_tail <= aw_tail + 1'b1;
          w_fifo[w_tail[SLOT_WIDTH-1:0]] <= free_wslot;
          w_tail <= w_tail + 1'b1;
          node_inflight[selected_node] <= 1'b1;
        end else begin
          rslot_valid[free_rslot] <= 1'b1;
          rslot_error[free_rslot] <= 1'b0;
          rslot_node[free_rslot] <= selected_node;
          rslot_lane[free_rslot] <= selected_lane;
          rslot_addr[free_rslot] <= selected_address;
          ar_fifo[ar_tail[SLOT_WIDTH-1:0]] <= free_rslot;
          ar_tail <= ar_tail + 1'b1;
          node_inflight[selected_node] <= 1'b1;
        end
      end

      // Advance independent AXI4 AW, W, and AR issue queues.
      if (pcim_awvalid && pcim_awready) begin
        aw_head <= aw_head + 1'b1;
      end
      if (pcim_wvalid && pcim_wready) begin
        w_head <= w_head + 1'b1;
      end
      if (pcim_arvalid && pcim_arready) begin
        ar_head <= ar_head + 1'b1;
      end

      // Complete write response for matching BID slot.
      if (pcim_bvalid && pcim_bready) begin
        logic [SLOT_WIDTH-1:0] b_slot;
        b_slot = pcim_bid[SLOT_WIDTH-1:0];
        if (pcim_bid[15:SLOT_WIDTH] == '0 && wslot_valid[b_slot]) begin
          wslot_valid[b_slot] <= 1'b0;
          node_inflight[wslot_node[b_slot]] <= 1'b0;
          if (pcim_bresp != 2'b00) write_error <= 1'b1;
        end else begin
          write_error <= 1'b1;
        end
      end

      // Complete read response for matching RID slot. Unexpected !pcim_rlast
      // beats are drained before releasing the slot so the R channel cannot
      // wedge on a malformed multi-beat response.
      if (pcim_rvalid && pcim_rready) begin
        logic [SLOT_WIDTH-1:0] r_slot;
        logic beat_error;
        r_slot = pcim_rid[SLOT_WIDTH-1:0];
        beat_error = (pcim_rresp != 2'b00) || !pcim_rlast;
        if (pcim_rid[15:SLOT_WIDTH] == '0 && rslot_valid[r_slot]) begin
          if (beat_error) begin
            read_error <= 1'b1;
            rslot_error[r_slot] <= 1'b1;
          end
          if (pcim_rlast) begin
            rslot_valid[r_slot] <= 1'b0;
            rslot_error[r_slot] <= 1'b0;
            node_inflight[rslot_node[r_slot]] <= 1'b0;
            if (!quiesce) begin
              cpu_response_valid[rslot_node[r_slot]] <= 1'b1;
              cpu_response_rdata[rslot_node[r_slot]]
                  <= pcim_rdata[rslot_lane[r_slot]*64 +: MDP_WORD_WIDTH];
              cpu_response_dram_error[rslot_node[r_slot]]
                  <= rslot_error[r_slot] || beat_error;
            end
          end
        end else begin
          read_error <= 1'b1;
        end
      end
    end
  end

`ifndef SYNTHESIS
  property stable_aw_while_stalled;
    @(posedge clk) disable iff (reset)
      pcim_awvalid && !pcim_awready |=>
          pcim_awvalid && $stable({pcim_awid, pcim_awaddr, pcim_awlen,
                                  pcim_awsize, pcim_awburst});
  endproperty
  assert property (stable_aw_while_stalled);

  property stable_w_while_stalled;
    @(posedge clk) disable iff (reset)
      pcim_wvalid && !pcim_wready |=>
          pcim_wvalid && $stable({pcim_wid, pcim_wdata, pcim_wstrb, pcim_wlast});
  endproperty
  assert property (stable_w_while_stalled);

  property stable_ar_while_stalled;
    @(posedge clk) disable iff (reset)
      pcim_arvalid && !pcim_arready |=>
          pcim_arvalid && $stable({pcim_arid, pcim_araddr, pcim_arlen,
                                  pcim_arsize, pcim_arburst});
  endproperty
  assert property (stable_ar_while_stalled);
`endif
endmodule

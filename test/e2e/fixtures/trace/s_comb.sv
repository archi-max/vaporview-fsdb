// Design S : a port reached through an always_comb copy, as CVA6's sram.sv aligns write data
// (p_align) before a generate loop of SRAM wrappers. s_full.vcd dumps everything; s.vcd drops the port copies and the
// comb outputs (as an FSDB without linked port copies does), so their values must come through the design.
module s_leaf (
  input  logic [7:0] wdata_i,
  input  logic       be_i,
  input  logic [7:0] fn_i,
  output logic [7:0] q_o
);
  assign q_o = be_i ? wdata_i : fn_i;
endmodule

module s_mid (
  input logic [7:0] wdata_i,
  input logic       be_i
);
  logic [15:0] wdata_aligned;
  logic [1:0]  be_aligned;
  logic [7:0]  scr;
  function automatic logic [7:0] swizzle(input logic [7:0] x);
    for (int i = 0; i < 8; i++) swizzle[i] = x[7 - i];
  endfunction
  always_comb begin : p_align
    wdata_aligned      = '0;
    be_aligned         = '0;
    wdata_aligned[7:0] = wdata_i;
    be_aligned[0]      = be_i;
  end
  always_comb scr = swizzle(wdata_i);
  // (writes the high byte only while be_i: otherwise it keeps the old one, which the inputs at that time do not give)
  logic [15:0] part;
  always_comb begin : p_part
    part[7:0] = wdata_i;
    if (be_i) part[15:8] = 8'hff;
  end
  for (genvar k = 0; k < 2; k++) begin : gen_cut
    s_leaf u_leaf (.wdata_i(wdata_aligned[k*8 +: 8]), .be_i(be_aligned[k]), .fn_i(scr), .q_o());
  end
endmodule

module tb_s;
  logic [7:0] bank_wdata = 8'h00;
  logic       bank_be = 1'b0;
  s_mid u_mid (.wdata_i(bank_wdata), .be_i(bank_be));
  initial begin
    $dumpfile("s_full.vcd");
    $dumpvars(0, tb_s);
    #10 bank_wdata = 8'h5a; bank_be = 1'b1;
    #10 bank_wdata = 8'h3c; bank_be = 1'b0;
    #10 $finish;
  end
endmodule

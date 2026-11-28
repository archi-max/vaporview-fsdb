// Design M: a signal read through an interface modport (the dump names it master[1].Slave.w_data) and an element of a
// two-dimensional unpacked array (tag_mirror[3][1]).
interface m_if;
  logic [7:0] w_data;
  logic       w_valid;
  modport Master (output w_data, output w_valid);
  modport Slave  (input  w_data, input  w_valid);
endinterface

module m_src (m_if.Master m, input logic [7:0] d, input logic v);
  assign m.w_data  = d ^ 8'h0f;
  assign m.w_valid = v;
endmodule

module m_sink (input logic clk, m_if.Slave s, output logic [7:0] got);
  always_ff @(posedge clk) if (s.w_valid) got <= s.w_data;
endmodule

module m_bus (input logic clk, input logic [7:0] d, input logic v, input logic [1:0] sel);
  m_if master [2] ();
  logic [7:0] got0, got1;
  logic [7:0] tag_mirror [4][2];
  m_src  u_src0 (.m(master[0]), .d(d), .v(v));
  m_src  u_src1 (.m(master[1]), .d(~d), .v(v));
  m_sink u_sink0 (.clk(clk), .s(master[0]), .got(got0));
  m_sink u_sink1 (.clk(clk), .s(master[1]), .got(got1));
  always_ff @(posedge clk) if (v) tag_mirror[sel][1] <= d;
endmodule

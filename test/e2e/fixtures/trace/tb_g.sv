`timescale 1ns/1ns
module tb_g;
  logic clk = 0, flush_i = 1;
  logic [3:0] data_i = 4'h6;
  logic [3:0] q_o, e_o;
  g_arb dut (.*);
  always #5 clk = ~clk;
  initial begin
`ifdef FSDB
    $fsdbDumpfile("g.fsdb"); $fsdbDumpvars(0, tb_g, "+all");
`endif
    $dumpfile("g.vcd"); $dumpvars(0, tb_g);
    #20 flush_i = 0;      // t=20: r and e_o follow data_i
    #20 $finish;          // t=40
  end
endmodule

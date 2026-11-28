module tb_m;
  logic clk = 0, v = 0;
  logic [7:0] d = 8'h00;
  logic [1:0] sel = 2'd0;
  always #5 clk = ~clk;
  m_bus dut (.clk(clk), .d(d), .v(v), .sel(sel));
  initial begin
    #12 d = 8'h31; v = 1; sel = 2'd3;
    #10 d = 8'h52; sel = 2'd2;
    #10 v = 0;
    #20 $finish;
  end
endmodule

// Design G: a module's own ports read inside nested generate blocks (an if-generate and a for-generate).
module g_arb #(parameter N = 2) (
  input  logic       clk,
  input  logic       flush_i,
  input  logic [3:0] data_i,
  output logic [3:0] q_o,
  output logic [3:0] e_o
);
  if (N > 1) begin : gen_arbiter
    if (1) begin : gen_int_rr
      logic [3:0] r;
      always @* begin
        if (flush_i) r = 4'h0;
        else         r = data_i;
      end
    end
    assign q_o = gen_int_rr.r;
  end
  for (genvar i = 0; i < 1; i++) begin : gen_lane
    assign e_o = flush_i ? 4'hf : data_i + 4'h1;
  end
endmodule

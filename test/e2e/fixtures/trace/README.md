Synthetic driver-tracing fixtures (e2e), from cmux scripts/waveform-viewer-checks/trace (designs A and P
and their plain dumps, simulator headers neutralised). a.f / p.f: the slang arguments (vaporview.trace.designArgs:
["-f", "a.f"]). The answers the e2e checks are the ones cmux's case suite pins for these designs (test/trace/cases.js).

Design H (h_bus.sv, tb_h.sv, h.f): a shared bus with two drivers (two tri-state assigns, lines 11 and 12); sel turns from b (line 12) to a (line 11) at 30. h.vcd from Icarus (date line neutralised). For the driver highlight e2e (multi-driver).

Design L (l_loop.sv, tb_l.sv, l.f): an always_comb whose write `v[i] = 1'b1;` (line 11) sits in a for loop with a
parameter bound, under `if (en[i] && c[i])`; v = '0 (line 8) before it. c turns 2'b10 at 10 (v[1] from line 11, i = 1),
en turns 2'b01 at 20 (v back to 0). l.vcd from Icarus (date line neutralised). For Trace Driver through a for loop.

Design G (g_arb.sv, tb_g.sv, g.f): the module's own ports (flush_i, data_i) read inside nested generate blocks
(gen_arbiter.gen_int_rr, an if-generate; gen_lane[0], a for-generate); flush_i falls at 20. g.vcd from Icarus (date
line neutralised). For tracing a port named through the generate scope that reads it (gen_arbiter.gen_int_rr.flush_i
is the module's flush_i, as SystemVerilog resolves the name upward).

Design M (m_bus.sv, tb_m.sv, m.f): an interface array `m_if master [2]` with modports Master and Slave (m_src writes
w_data through Master, m_sink reads it through Slave) and a two-dimensional array `tag_mirror [4][2]` written by
`tag_mirror[sel][1] <= d;` (line 27): [3][1] = 8'h31 at the 15 edge, [2][1] = 8'h52 at 25. m.vcd is hand-written with
the names a simulator's dump gives them (each modport a scope under the interface instance, master[1].Slave.w_data;
array elements as tag_mirror[3][1]), since Icarus does not elaborate interfaces. For Trace on modport and
multi-dimensional names.

Design S (s_comb.sv, s.f; gen-s.sh): a port wired from an always_comb copy, as CVA6's sram.sv aligns write data
(p_align) before its generate loop of SRAM wrappers: u_mid.wdata_aligned[k*8 +: 8] feeds gen_cut[k].u_leaf.wdata_i, and
scr (an always_comb through a function call) feeds fn_i; part (always_comb p_part) writes its high byte only while
be_i. bank_wdata = 8'h5a, bank_be = 1 at 10; 8'h3c, 0 at 20.
s_full.vcd from Icarus (date line neutralised); s.vcd drops u_mid's port copies and comb outputs and every u_leaf port,
as an FSDB without linked port copies stores it, so their values come through the design.

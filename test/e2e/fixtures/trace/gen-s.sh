#!/bin/sh
# Regenerates s_full.vcd from s_comb.sv with Icarus Verilog (iverilog -g2012; the $date block, the genvar parameter
# vars and the function's scope (swizzle, no vars) dropped: the FSDB twin's reader takes no parameter vars or function
# scopes), and s.vcd: the same dump without u_mid's port copies
# and comb outputs (wdata_i, be_i, wdata_aligned, be_aligned, scr, part) and every u_leaf port, as an FSDB without
# linked port copies stores it. (Icarus aliases u_mid.be_i to tb_s.bank_be: an id a kept var uses stays.)
set -e
cd "$(dirname "$0")"
iverilog -g2012 -o /tmp/s_comb.vvp s_comb.sv
vvp -n /tmp/s_comb.vvp >/dev/null
sed -i.bak '/^\$date/,/^\$end/d' s_full.vcd && rm -f s_full.vcd.bak /tmp/s_comb.vvp
awk '/^\$scope function /{ fn = 1 } fn { if ($0 ~ /^\$scope /) fd++; else if ($0 ~ /^\$upscope/) fd--; if (fd == 0) fn = 0; next }
  /^\$var parameter /{ drop[$4] = 1; next } /^\$comment Show the parameter values/{next}
  /^\$dumpall$/{held=1; next} held && /^\$end$/{held=0; next} held{print "$dumpall"; held=0}
  /^b[01xzXZ]+ / && drop[$2] {next} {print}' s_full.vcd > s_full.tmp && mv s_full.tmp s_full.vcd
awk '
  /^\$scope / { depth++; scope[depth] = $3 }
  /^\$upscope/ { depth-- }
  /^\$var / {
    name = $5; id = $4; sc = scope[depth]
    if ((sc == "u_mid" && name ~ /^(wdata_i|be_i|wdata_aligned|be_aligned|scr|part)$/) || sc == "u_leaf") { cand[id] = 1; next }
    keep[id] = 1
  }
  /^#/ { for (i in cand) if (!(i in keep)) drop[i] = 1 }
  /^[01xzXZ][^ ]+$/ && drop[substr($0, 2)] { next }
  /^b[01xzXZ]+ / && drop[$2] { next }
  { print }
' s_full.vcd > s.vcd

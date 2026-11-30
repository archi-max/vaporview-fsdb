#!/bin/bash
# SPDX-License-Identifier: MIT
# direct-inputs.sh <wisp-helper> <good.fsdb> [refused.fsdb...]: direct FSDB read checks that need FSDB files (none ship
# with the tree). Needs a helper built with direct FSDB read on.
#   good: it opens and answers a count; the open-scan / check thread default (directThreads) follows the CPUs the process may run on
#         (taskset -c 0..K-1 -> directThreads = K, capped at 16; WISP_VERIFY_THREADS overrides). Skipped without taskset.
#   good, lazy == scan: valueAt over every signal at the start and the end, and count, give the same reply with the
#         default lazy open as with WISP_DIRECT_OPEN=scan (the whole-file check before values); verify passes.
#   good, memory bound: with a bound below the RSS (WISP_WORKER_RSS_MB=1, WISP_RSS_HEADROOM_MB=-100000), a valueAt
#         while the background check still runs (WISP_TEST_VERIFY_DELAY_MS) is answered (the check's memory is the
#         open's), and after verify the same valueAt is refused with "worker memory limit" (the bound is back; SKIP when the
#         measured memory after verify is under 4 MB, as on a few-signal file: no refusal can apply).
#   good, bound state (stats memoryBound: the hard bound the helper last gave the library, and whether it is held off):
#         while the check runs, after a window (the LOD path re-sets the bound around its call), hardMB is 0 and heldOff
#         true; after verify, a count (not a loading command) is enough for hardMB > 0 and heldOff false.
#   good, stored reads after a computed build (only with computed names: outsideWrites effective; else SKIP): with the
#         refusal line moved to halfway between the RSS before and after the first computed window
#         (WISP_TEST_BOUND_AFTER_COMPUTED), a stored valueAt next is answered, the computed structures are dropped (stats
#         computed.built false, memoryBound.computedReleases 1), and a computed window after it is answered with each
#         computed row given values or its reason by name. Planted red: WISP_TEST_MEM_NO_RELEASE=1 (the helper before
#         this check) refuses the stored valueAt with "worker memory limit". SKIP (check and red) when the first computed
#         window adds under 64 MB of measured memory: the moved bound is then inside allocator noise.
#   good, own-stream list from the open (only with computed names; else SKIP): with outsideWrites effective, the first
#         computed window takes the effective rule's own-stream list from the open's plan (stats computed.ownStreams
#         open); its replies for up to 2,000 computed ids over the whole span equal those with the list's own planner
#         pass (WISP_TEST_OWN_STREAMS_PASS=1, ownStreams pass).
#   good, name keys: with WISP_TEST_STRIP_CHECK=1 every name key the computed side makes equals derive_side's strip_name
#         (stats computed.stripMismatches 0), and the replies are the same.
#   check start (WISP_VERIFY_START): open (default) starts the check at open; request and off do not start it (not at
#         open, not after 2 s idle), a value before it is unverified, verify checks as many signals as the default and
#         values after it are verified; idle:1: a value before the check is unverified, the check starts after 1 s
#         without a request (stats idleChecks 1), verify passes over every signal and a value after it is verified;
#         idle:3 with a request every second stays deferred; on a refused file (lazy open), request mode: verify
#         refuses the file and a later value is refused.
#   good, pages given back: after verify the dump's mapping holds at most 64 kB resident (smaps), stats checkPageDrops
#         >= 1, a value read after it equals the one before the check, and stats boundKB (what the memory bounds count:
#         resident less file-backed) is below rssKB.
#   good, windows lazy == scan: a window over every signal from 0 to the end and a 1% window give the same rows and
#         counts with the lazy open as with WISP_DIRECT_OPEN=scan; the whole-dump window also the same totals (a lazy read
#         that reaches the dump's end has the count), the 1% window's rows omit total where the lazy open has not read
#         the signal whole (its count is not decoded on first use).
#   good, one signal withdrawn: the background check refuses a stream after a window of it was served (planted:
#         WISP_TEST_STREAM_REFUSE_ID, the check held back by WISP_TEST_VERIFY_DELAY_MS): the window is answered
#         verified:false, then one line {"event":"signalRefused","signalId":S,...} comes after it, and a later window
#         of S answers the refusal for S only (another signal still gets rows). Red: WISP_TEST_SIGREFUSE_SILENT=1 (no
#         line) must fail the same check.
#   refused (files the converter refuses as a whole): the open is refused with code fileRefused; or the open succeeds
#         (lazy) and verify is refused with fileRefused, and no requested signal of signals 1-8 is a bare null: every
#         null valueAt entry has its reason in errors[] and every count entry without a count has an error.
# Exit 0 = all PASS.
set -u
H=${1:?usage: direct-inputs.sh <wisp-helper> <good.fsdb> [refused.fsdb...]}; G=${2:?good.fsdb}; shift 2; fails=0
ask() { printf '%s\n' "$@" | "$H" 3>&1 1>/dev/null 2>/dev/null; }
ok() { echo "PASS $*"; }; bad() { echo "FAIL $*"; fails=$((fails+1)); }
r=$(ask '{"id":1,"cmd":"open","file":"'"$G"'"}' '{"id":2,"cmd":"count","signalIds":[1]}')
case "$(printf '%s\n' "$r" | grep '"id":2')" in *'"result"'*) ok "good: opens and counts";; *) bad "good: $(printf '%s\n' "$r" | grep -m1 'error')";; esac
th() { printf '%s\n' '{"id":1,"cmd":"open","file":"'"$G"'"}' '{"id":2,"cmd":"stats"}' | "$@" "$H" 3>&1 1>/dev/null 2>/dev/null | grep -o '"directThreads":[0-9]*' | head -1 | cut -d: -f2; }
if command -v taskset > /dev/null; then
  n=$(nproc); for k in 1 2 4; do [ "$k" -le "$n" ] || continue; g=$(th taskset -c 0-$((k-1)))
    [ "$g" = "$k" ] && ok "threads: taskset -c 0-$((k-1)) -> $g" || bad "threads: taskset -c 0-$((k-1)) -> ${g:-none}, want $k"; done
  g=$(th env WISP_VERIFY_THREADS=3 taskset -c 0); [ "$g" = 3 ] && ok "threads: WISP_VERIFY_THREADS=3 overrides" || bad "threads: override -> ${g:-none}, want 3"
else echo "SKIP threads: no taskset"; fi
# good: lazy == scan, verify
n=$(printf '%s\n' '{"id":1,"cmd":"open","file":"'"$G"'"}' | "$H" 3>&1 1>/dev/null 2>/dev/null | grep -o '"netlistIdCount":[0-9]*' | cut -d: -f2)
te=$(printf '%s\n' '{"id":1,"cmd":"open","file":"'"$G"'"}' | "$H" 3>&1 1>/dev/null 2>/dev/null | grep -o '"timeEnd":[0-9.e+]*' | cut -d: -f2)
if [ -n "$n" ] && [ -n "$te" ]; then
  ids=$(seq -s, 1 "$n")
  q=('{"id":1,"cmd":"open","file":"'"$G"'"}' '{"id":2,"cmd":"valueAt","signalIds":['"$ids"'],"t":0,"prev":false}' \
     '{"id":3,"cmd":"valueAt","signalIds":['"$ids"'],"t":'"$te"',"prev":true}' '{"id":4,"cmd":"count","signalIds":['"$ids"']}')
  h() { printf '%s\n' "${q[@]}" | env "$@" "$H" 3>&1 1>/dev/null 2>/dev/null | grep -E '"id":[234][,}]' | sed 's/"ms":[0-9.e+-]*//g; s/"cold":[0-9]*//g' | md5sum | cut -c1-16; }
  a=$(h WISP_DIRECT_OPEN=lazy); b=$(h WISP_DIRECT_OPEN=scan)
  [ "$a" = "$b" ] && ok "good: lazy == scan over $n signals (valueAt start/end, count)" || bad "good: lazy $a != scan $b"
else bad "good: no signal count or end time in the open reply"; fi
r=$(ask '{"id":1,"cmd":"open","file":"'"$G"'"}' '{"id":2,"cmd":"verify"}')
case "$(printf '%s\n' "$r" | grep '"id":2')" in *'"ok":true'*) ok "good: verify passes";; *) bad "good: verify: $(printf '%s\n' "$r" | grep '"id":2' | cut -c1-160)";; esac
mb() { printf '%s\n' "$@" | env WISP_WORKER_RSS_MB=1 WISP_RSS_HEADROOM_MB=-100000 WISP_TEST_VERIFY_DELAY_MS=4000 "$H" 3>&1 1>/dev/null 2>/dev/null | grep '"id":2[,}]'; }
va='{"id":2,"cmd":"valueAt","signalIds":[1],"t":0,"prev":false}'
case "$(mb '{"id":1,"cmd":"open","file":"'"$G"'"}' "$va")" in *'"result"'*) ok "good: memory bound held off while the check runs";; *) bad "good: memory bound while the check runs: $(mb '{"id":1,"cmd":"open","file":"'"$G"'"}' "$va" | cut -c1-160)";; esac
# (a refusal needs the measured memory over twice the 1 MB bound: on a smaller process the check cannot apply; SKIP under 4 MB)
mk=$(printf '%s\n' '{"id":1,"cmd":"open","file":"'"$G"'"}' '{"id":3,"cmd":"verify"}' '{"id":9,"cmd":"stats"}' | env WISP_WORKER_RSS_MB=1 WISP_RSS_HEADROOM_MB=-100000 "$H" 3>&1 1>/dev/null 2>/dev/null | tr -d '\000' | grep -a '"id":9[,}]' | grep -ao '"boundKB":[0-9]*' | cut -d: -f2)
if [ "${mk:-0}" -lt 4096 ]; then echo "SKIP good: memory bound back after the check: the measured memory after verify is ${mk:-?} kB, under 4,096 kB (twice the 1 MB bound plus margin), so no refusal can apply on this input"
else case "$(mb '{"id":1,"cmd":"open","file":"'"$G"'"}' '{"id":3,"cmd":"verify"}' "$va")" in *'worker memory limit'*) ok "good: memory bound back after the check (measured memory $mk kB)";; *) bad "good: memory bound after the check ($mk kB): $(mb '{"id":1,"cmd":"open","file":"'"$G"'"}' '{"id":3,"cmd":"verify"}' "$va" | cut -c1-160)";; esac; fi
st() { printf '%s\n' "$@" | env WISP_TEST_VERIFY_DELAY_MS=${DLY:-0} "$H" 3>&1 1>/dev/null 2>/dev/null | grep -a '"id":9[,}]' | grep -ao '"memoryBound":{[^}]*}'; }
wq='{"id":2,"cmd":"window","signals":[{"signalId":1}],"t0":0,"t1":1000000,"buckets":64,"lod":true}'
x=$(DLY=4000 st '{"id":1,"cmd":"open","file":"'"$G"'"}' "$wq" '{"id":9,"cmd":"stats"}')
case "$x" in *'"hardMB":0,'*'"heldOff":true'*) ok "good: bound held off while the check runs, after a window: $x";; *) bad "good: bound while the check runs, after a window: ${x:-no memoryBound in stats}";; esac
x=$(st '{"id":1,"cmd":"open","file":"'"$G"'"}' '{"id":3,"cmd":"verify"}' '{"id":4,"cmd":"count","signalIds":[1]}' '{"id":9,"cmd":"stats"}')
case "$x" in *'"heldOff":false'*) case "$x" in *'"hardMB":0,'*) bad "good: bound after the check + count: $x";; *) ok "good: bound set again after the check, by a count: $x";; esac;; *) bad "good: bound after the check + count: ${x:-no memoryBound in stats}";; esac
# check start (WISP_VERIFY_START): sv <setting> <request lines; "sleep N" waits N s>: the replies of one session
sv() { local v=$1; shift; { for x in "$@"; do case "$x" in sleep\ *) sleep "${x#sleep }";; *) printf '%s\n' "$x";; esac; done; } | env WISP_VERIFY_START="$v" "$H" 3>&1 1>/dev/null 2>/dev/null | tr -d '\000'; }
fld() { printf '%s\n' "$1" | grep -a "\"id\":$2[,}]" | grep -ao "\"$3\":[^,}]*" | head -1 | cut -d: -f2- | tr -d '"'; }
# good, stored reads after a computed build (the check is not started, so the bound is not held off)
ow='{"id":1,"cmd":"open","file":"'"$G"'","outsideWrites":"effective"}'
cs=$(printf '%s\n' "$ow" '{"id":2,"cmd":"stats"}' | WISP_VERIFY_START=request "$H" 3>&1 1>/dev/null 2>/dev/null | tr -d '\000' | grep -a '"id":2[,}]' | grep -ao '"computed":{[^}]*}')
c1=$(printf '%s' "$cs" | grep -o '"firstId":[0-9]*' | cut -d: -f2); cn=$(printf '%s' "$cs" | grep -o '"signals":[0-9]*' | cut -d: -f2)
if [ -n "$c1" ] && [ "${cn:-0}" -gt 0 ]; then
  cids=$(seq -s, "$c1" $(( c1 + (cn < 50 ? cn : 50) - 1 )))
  cw() { printf '{"id":%s,"cmd":"window","signals":[%s],"t0":0,"t1":%s,"buckets":64}' "$1" "$cids" "${te:-1000000}"; }
  rb() { printf '%s\n' "$ow" '{"id":21,"cmd":"stats"}' "$(cw 3)" '{"id":4,"cmd":"stats"}' '{"id":5,"cmd":"valueAt","signalIds":[1],"t":0,"prev":false}' '{"id":6,"cmd":"stats"}' "$(cw 7)" \
    | env WISP_VERIFY_START=request WISP_TEST_BOUND_AFTER_COMPUTED=1 "$@" "$H" 3>&1 1>/dev/null 2>/dev/null | tr -d '\000'; }
  r=$(rb); k0=$(fld "$r" 21 boundKB); kb=$(fld "$r" 4 boundKB)
  # the moved bound sits halfway into the build's memory: under 64 MB of build memory that is inside allocator noise and
  # the outcome varies run to run, so the check and its red SKIP with the measured size (Coral VME: about 540 MB)
  if [ $(( ${kb:-0} - ${k0:-0} )) -lt 65536 ]; then
    echo "SKIP good: stored reads after a computed build (and its planted red): the first computed window added $(( ${kb:-0} - ${k0:-0} )) kB (${k0:-?} -> ${kb:-?} kB), under 65,536 kB, too little for a memory-bound check on this input"
  else
  y=$(rb WISP_TEST_MEM_NO_RELEASE=1)
  b4=$(fld "$r" 4 built); v5=$(printf '%s\n' "$r" | grep -a '"id":5[,}]'); b6=$(fld "$r" 6 built); rl=$(fld "$r" 6 computedReleases)
  w7=$(printf '%s\n' "$r" | grep -a '"id":7[,}]'); bare=$(printf '%s' "$w7" | grep -ao '{"signalId":[0-9]*[^{}]*' | grep -vc '"error"\|"records"\|"exact"')
  k4=$(fld "$r" 4 boundKB); k6=$(fld "$r" 6 boundKB); yv=$(printf '%s\n' "$y" | grep -a '"id":5[,}]')
  [ "$b4" = true ] && [[ "$v5" == *'"values":["'* ]] && [ "$b6" = false ] && [ "$rl" = 1 ] && [[ "$w7" == *'"result"'* && "$w7" != *'worker memory limit'* ]] && [ "$bare" = 0 ] \
    && ok "good: stored valueAt answered over the moved line after a computed build (resident $k4 -> $k6 kB, computed structures dropped, computedReleases 1); the next computed window answered by name" \
    || bad "good: stored reads after a computed build: built ${b4:-?}/${b6:-?}, releases ${rl:-?}, valueAt ${v5:0:160}, window ${w7:0:200}, bare rows ${bare:-?}"
  [[ "$yv" == *'worker memory limit'* ]] && ok "good: planted red (WISP_TEST_MEM_NO_RELEASE=1): the stored valueAt refused: ${yv:0:120}" \
    || bad "good: planted red: the stored valueAt was not refused: ${yv:0:160}"
  fi
else echo "SKIP good: stored reads after a computed build: no computed names on this file (${cs:-no computed stats})"; fi
if [ -n "$c1" ] && [ "${cn:-0}" -gt 0 ]; then
  oids=$(seq -s, "$c1" $(( c1 + (cn < 2000 ? cn : 2000) - 1 )))
  os() { printf '%s\n' "$ow" '{"id":3,"cmd":"window","signals":['"$oids"'],"t0":0,"t1":'"${te:-1000000}"',"buckets":4194304}' '{"id":4,"cmd":"stats"}' \
    | env WISP_VERIFY_START=request "$@" "$H" 3>&1 1>/dev/null 2>/dev/null | tr -d '\000'; }
  r=$(os); y=$(os WISP_TEST_OWN_STREAMS_PASS=1)
  ha=$(printf '%s\n' "$r" | grep -a '"id":3[,}]' | sed -E 's/"(ms|cold|cached|bucketBytes)":[0-9.e+-]+,?//g' | md5sum | cut -c1-16)
  hb=$(printf '%s\n' "$y" | grep -a '"id":3[,}]' | sed -E 's/"(ms|cold|cached|bucketBytes)":[0-9.e+-]+,?//g' | md5sum | cut -c1-16)
  oa=$(fld "$r" 4 ownStreams); ob=$(fld "$y" 4 ownStreams); ba=$(fld "$r" 4 buildMs); bb=$(fld "$y" 4 buildMs)
  [ "$oa" = open ] && [ "$ob" = pass ] && [ "$ha" = "$hb" ] && [[ "$r" == *'"id":3,"result"'* ]] \
    && ok "good: own-stream list from the open: replies equal the separate pass's ($ha; build ${ba%.*} ms vs ${bb%.*} ms)" \
    || bad "good: own-stream list from the open: ownStreams ${oa:-?}/${ob:-?}, replies $ha vs $hb"
  z=$(os WISP_TEST_STRIP_CHECK=1); hz=$(printf '%s\n' "$z" | grep -a '"id":3[,}]' | sed -E 's/"(ms|cold|cached|bucketBytes)":[0-9.e+-]+,?//g' | md5sum | cut -c1-16)
  sm=$(fld "$z" 4 stripMismatches)
  [ "$sm" = 0 ] && [ "$hz" = "$ha" ] && ok "good: name keys: every key equals derive_side's strip_name (WISP_TEST_STRIP_CHECK=1: 0 differences), same replies" \
    || bad "good: name keys: ${sm:-?} differences from strip_name, replies $hz vs $ha"
fi
op='{"id":1,"cmd":"open","file":"'"$G"'"}'; vq='{"id":3,"cmd":"valueAt","signalIds":[1],"t":0,"prev":false}'
r=$(sv open "$op" '{"id":2,"cmd":"verify"}' '{"id":9,"cmd":"stats"}'); dn0=$(fld "$r" 9 checkDone)
r0=$(sv open "$op" '{"id":2,"cmd":"stats"}'); c0=$(fld "$r0" 2 check); m0=$(fld "$r0" 2 checkStart)
[ "$m0" = open ] && [ "$c0" != deferred ] && [ -n "$dn0" ] && ok "check start open: starts at open ($c0 at once), $dn0 signals checked after verify" || bad "check start open: checkStart ${m0:-?} check ${c0:-?} done ${dn0:-?}"
# reply (the default): deferred at open and while no value is asked (2 s), started once the first value reply is out
r=$(sv "" "$op" '{"id":2,"cmd":"stats"}' 'sleep 2' '{"id":4,"cmd":"stats"}' "${vq/\"id\":3/\"id\":5}" 'sleep 1' '{"id":6,"cmd":"stats"}' '{"id":7,"cmd":"verify"}' '{"id":8,"cmd":"stats"}')
a=$(fld "$r" 2 check); b=$(fld "$r" 4 check); c=$(fld "$r" 6 check); ms=$(fld "$r" 2 checkStart); v5=$(fld "$r" 5 verified); y=$(printf '%s\n' "$r" | grep -a '"id":7[,}]'); dn=$(fld "$r" 8 checkDone)
[ "$ms" = reply ] && [ "$a" = deferred ] && [ "$b" = deferred ] && [ "$v5" = false ] && [ -n "$c" ] && [ "$c" != deferred ] && [[ "$y" == *'"ok":true'* ]] && [ "$dn" = "$dn0" ] \
  && ok "check start reply (default): deferred at open and after 2 s without a value, the first value unverified, started after it ($c), verify passes over all $dn signals" \
  || bad "check start reply (default): start ${ms:-?} at open ${a:-?}, after 2 s ${b:-?}, first value verified ${v5:-?}, after it ${c:-?}, verify ${y:0:120}, done ${dn:-?} of ${dn0:-?}"
for v in request off; do
  r=$(sv $v "$op" '{"id":2,"cmd":"stats"}' "$vq" 'sleep 2' '{"id":4,"cmd":"stats"}' '{"id":5,"cmd":"verify"}' '{"id":6,"cmd":"stats"}' "${vq/\"id\":3/\"id\":7}")
  a=$(fld "$r" 2 check); b=$(fld "$r" 4 check); y=$(printf '%s\n' "$r" | grep -a '"id":5[,}]'); c=$(fld "$r" 6 check); dn=$(fld "$r" 6 checkDone)
  v3=$(fld "$r" 3 verified); v7=$(fld "$r" 7 verified); ms=$(fld "$r" 2 checkStart)
  [ "$ms" = request ] && [ "$a" = deferred ] && [ "$b" = deferred ] && [[ "$y" == *'"ok":true'* ]] && [ "$c" = ok ] && [ "$dn" = "$dn0" ] && [ "$v3" = false ] && [ "$v7" = true ] \
    && ok "check start $v: not started at open or after 2 s idle; a value before is unverified; verify checks all $dn signals (as the default), values after it verified" \
    || bad "check start $v: start ${ms:-?} at open ${a:-?}, after 2 s ${b:-?}, verify ${y:0:120}, after ${c:-?} done ${dn:-?} of ${dn0:-?}, verified ${v3:-?}/${v7:-?}"
done
r=$(sv idle:1 "$op" '{"id":2,"cmd":"stats"}' "$vq" 'sleep 3' '{"id":4,"cmd":"stats"}' '{"id":5,"cmd":"verify"}' '{"id":6,"cmd":"stats"}' "${vq/\"id\":3/\"id\":7}")
a=$(fld "$r" 2 check); b=$(fld "$r" 4 check); ic=$(fld "$r" 4 idleChecks); y=$(printf '%s\n' "$r" | grep -a '"id":5[,}]'); dn=$(fld "$r" 6 checkDone); ms=$(fld "$r" 2 checkStart)
v3=$(fld "$r" 3 verified); v7=$(fld "$r" 7 verified)
[ "$ms" = idle ] && [ "$a" = deferred ] && [ "$b" != deferred ] && [ "$ic" = 1 ] && [[ "$y" == *'"ok":true'* ]] && [ "$dn" = "$dn0" ] && [ "$v3" = false ] && [ "$v7" = true ] \
  && ok "check start idle:1: deferred at open (a value then unverified), started after 1 s without a request ($b, idleChecks 1); verify passes over all $dn signals, a value after it verified" \
  || bad "check start idle:1: start ${ms:-?} at open ${a:-?}, after 3 s ${b:-?} idleChecks ${ic:-?}, verify ${y:0:120}, done ${dn:-?} of ${dn0:-?}, verified ${v3:-?}/${v7:-?}"
r=$(sv idle:3 "$op" 'sleep 1' '{"id":2,"cmd":"stats"}' 'sleep 1' '{"id":3,"cmd":"stats"}' 'sleep 1' '{"id":4,"cmd":"stats"}' 'sleep 1' '{"id":5,"cmd":"stats"}')
b=$(fld "$r" 5 check); ic=$(fld "$r" 5 idleChecks)
[ "$b" = deferred ] && [ "$ic" = 0 ] && ok "check start idle:3: a request every second for 4 s keeps it deferred" || bad "check start idle:3 with requests every second: ${b:-?} idleChecks ${ic:-?}"
# good, pages given back: after verify the dump's mapping holds (almost) no resident pages (smaps Rss of the mapping at
# most 64 kB) and stats checkPageDrops >= 1; a value read after it is the same as before the check
pg() { local f=$1 r rp; coproc PG { exec "$H" 3>&1 1>/dev/null 2>/dev/null; }
  exec 5>&"${PG[1]}" 6<&"${PG[0]}"; eval "exec ${PG[1]}>&- ${PG[0]}<&-"
  printf '%s\n' '{"id":1,"cmd":"open","file":"'"$f"'"}' '{"id":2,"cmd":"valueAt","signalIds":[1],"t":0,"prev":false}' '{"id":3,"cmd":"verify"}' '{"id":4,"cmd":"stats"}' >&5
  while IFS= read -r -t 60 r <&6; do r=${r//$'\0'/}; printf '%s\n' "$r"; [[ "$r" == '{"id":4,'* ]] && break; done
  rp=$(awk -v D="$(readlink -f "$f")" '/^[0-9a-f]+-[0-9a-f]+ /{p=$6} /^Rss:/{if (p==D) s+=$2} END{print s+0}' /proc/$PG_PID/smaps 2>/dev/null)
  printf '%s\n' '{"id":5,"cmd":"valueAt","signalIds":[1],"t":0,"prev":false}' >&5
  while IFS= read -r -t 60 r <&6; do r=${r//$'\0'/}; printf '%s\n' "$r"; [[ "$r" == '{"id":5,'* ]] && break; done
  echo "mapRssKB $rp"; exec 5>&- 6<&-; wait $PG_PID 2>/dev/null; }
r=$(pg "$G" 2>/dev/null); kb=$(printf '%s\n' "$r" | grep -ao 'mapRssKB [0-9]*' | cut -d' ' -f2); pd=$(fld "$r" 4 checkPageDrops)
bk=$(fld "$r" 4 boundKB); rk=$(fld "$r" 4 rssKB)
v2=$(printf '%s\n' "$r" | grep -a '"id":2[,}]' | grep -ao '"values":\[[^]]*\]'); v5=$(printf '%s\n' "$r" | grep -a '"id":5[,}]' | grep -ao '"values":\[[^]]*\]')
[ -n "$kb" ] && [ "$kb" -le 64 ] && [ "${pd:-0}" -ge 1 ] && [ -n "$bk" ] && [ -n "$rk" ] && [ "$bk" -lt "$rk" ] && [ -n "$v2" ] && [ "$v2" = "$v5" ] && ok "pages given back: the dump's mapping holds $kb kB after verify (checkPageDrops $pd), the same value after; the bound counts $bk of $rk kB resident" \
  || bad "pages given back: mapping ${kb:-?} kB after verify, checkPageDrops ${pd:-?}, values ${v2:-?} / ${v5:-?}, boundKB ${bk:-?} rssKB ${rk:-?}"
# good, windows lazy == scan; one signal withdrawn (python: window replies carry a binary part)
wq=$(python3 -I - "$H" "$G" <<'EOF'
import json, os, subprocess, sys, time, hashlib
H, G = sys.argv[1:3]
def session(env, reqs):
    # reqs: list of (dict, pause_s after); returns the output lines in order (json objects with _bin)
    e = dict(os.environ); e.update(env)
    p = subprocess.Popen([H], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=e); f = p.stdout
    out = []
    def readline():
        l = f.readline()
        if not l: return None
        try: j = json.loads(l.strip(b'\x00\r\n'))
        except ValueError: return {}
        b = j.get('binLength') or 0
        j['_bin'] = f.read(b) if b else b''; return j
    for q, pause in reqs:
        p.stdin.write((json.dumps(q) + '\n').encode()); p.stdin.flush()
        while True:  # until the reply to q (event lines are kept too)
            j = readline()
            if j is None: break
            if not j: continue
            out.append(j)
            if j.get('id') == q['id']: break
        if pause: time.sleep(pause)
    p.stdin.close()
    while True:
        j = readline()
        if j is None: break
        if j: out.append(j)
    p.wait(); return out
op = {'id': 1, 'cmd': 'open', 'file': G}
o = [x for x in session({}, [(op, 0)]) if x.get('id') == 1][0]['result']
te = float(o['metadata']['timeEnd']); n = int(o['metadata']['netlistIdCount'])
# the signals a window can ask: one count per id (an unknown id refuses a whole request), the first 2,000 ids
cq = [({'id': 10 + k, 'cmd': 'count', 'signalIds': [k]}, 0) for k in range(1, min(n, 2000) + 1)]
cnt = [x['result']['counts'][0] for x in session({}, [(op, 0)] + cq) if x.get('id', 0) >= 10 and 'result' in x]
ids = [c['signalId'] for c in cnt if 'error' not in c and 'count' in c]
def win(i, a, b, sel=None): return {'id': i, 'cmd': 'window', 'signals': [{'signalId': s} for s in (sel or ids)], 't0': a, 't1': b, 'buckets': 4096}
def norm(j, total):
    ents = [{k: v for k, v in e.items() if k not in ('walkMs', 'cached') and (total or k != 'total')} for e in j['result']['signals']]
    return hashlib.sha256(j['_bin'] + json.dumps(ents, sort_keys=True).encode()).hexdigest()[:16]
res = {}
for mode in ('lazy', 'scan'):
    out = session({'WISP_DIRECT_OPEN': mode}, [(op, 0), (win(2, round(te * 0.50), round(te * 0.51)), 0), (win(3, 0, te), 0)])
    rep = {j['id']: j for j in out if 'id' in j}
    res[mode] = (norm(rep[2], False), norm(rep[3], True), sum('total' in e for e in rep[2]['result']['signals']))
print('WIN', 'same' if res['lazy'][:2] == res['scan'][:2] else 'differ', len(ids), res['lazy'][2], res['scan'][2])
# one signal withdrawn: the first signal a count reports with changes and no error
cand = [c['signalId'] for c in cnt if c.get('count', 0) > 1 and 'error' not in c and c.get('kind') is None]
S, other = cand[0], cand[1]
for red in (False, True):
    env = {'WISP_TEST_STREAM_REFUSE_ID': str(S), 'WISP_TEST_VERIFY_DELAY_MS': '1500'}
    if red: env['WISP_TEST_SIGREFUSE_SILENT'] = '1'
    out = session(env, [(op, 0), (win(2, 0, te, [S, other]), 3.0), ({'id': 3, 'cmd': 'stats'}, 0), (win(4, 0, te, [S, other]), 0)])
    seq = [('ev' if 'event' in j else j.get('id')) for j in out]
    rep = {j['id']: j for j in out if 'id' in j}
    ev = [j for j in out if j.get('event') == 'signalRefused']
    w2 = rep.get(2, {}); w4 = rep.get(4, {})
    s2 = w2.get('result', {}).get('signals', []); s4 = w4.get('result', {}).get('signals', [])
    good = (w2.get('verified') is False and len(s2) == 2 and 'error' not in s2[0] and s2[0].get('count', 0) > 0
            and len(ev) == 1 and ev[0].get('signalId') == S and 'planted test refusal' in ev[0].get('error', '')
            and seq.index('ev') > seq.index(2)
            and len(s4) == 2 and 'planted test refusal' in s4[0].get('error', '') and 'error' not in s4[1] and s4[1].get('count', 0) > 0)
    print('WD', 'red' if red else 'fix', 'ok' if good else 'notok', S, other, seq, (ev[0].get('error', '')[:80] if ev else '-'), (s4[0].get('error', '')[:60] if s4 else '-'))
EOF
)
w1=$(printf '%s\n' "$wq" | grep '^WIN ')
case "$w1" in "WIN same "*) ok "windows lazy == scan over $(echo "$w1" | cut -d' ' -f3) signals (whole dump with totals, 1% window rows; lazy totals on the 1% window: $(echo "$w1" | cut -d' ' -f4), scan: $(echo "$w1" | cut -d' ' -f5))";; *) bad "windows lazy vs scan: ${w1:-no result}";; esac
wf=$(printf '%s\n' "$wq" | grep '^WD fix '); wr=$(printf '%s\n' "$wq" | grep '^WD red ')
case "$wf" in "WD fix ok "*) ok "one signal withdrawn (check start reply, the default: it starts after the window and still withdraws): ${wf:10:200}";; *) bad "one signal withdrawn: ${wf:-no result}";; esac
case "$wr" in "WD red notok "*) ok "red: without the withdrawal line the same check fails";; *) bad "red: the check passed without the withdrawal line: ${wr:-no result}";; esac
for f in "$@"; do
  r=$(sv request '{"id":1,"cmd":"open","file":"'"$f"'"}' '{"id":2,"cmd":"stats"}' '{"id":3,"cmd":"verify"}' '{"id":4,"cmd":"count","signalIds":[1]}')
  o=$(printf '%s\n' "$r" | grep -a '"id":1[,}]'); [[ "$o" != *'"result"'* ]] && continue   # (refused at open: checked below)
  y=$(printf '%s\n' "$r" | grep -a '"id":3[,}]'); z=$(printf '%s\n' "$r" | grep -a '"id":4[,}]')
  [ "$(fld "$r" 2 check)" = deferred ] && [[ "$y" == *'"code":"fileRefused"'* ]] && [[ "$z" == *'"code":"fileRefused"'* ]] \
    && ok "check start request, refused file: deferred, verify refuses the file, a later value is refused: $(basename "$f")" || bad "check start request on $(basename "$f"): ${y:0:120} | ${z:0:120}"
done
for f in "$@"; do
  r=$(ask '{"id":1,"cmd":"open","file":"'"$f"'"}' '{"id":2,"cmd":"count","signalIds":[1,2,3,4,5,6,7,8]}' '{"id":3,"cmd":"valueAt","signalIds":[1,2,3,4,5,6,7,8],"t":0,"prev":false}' '{"id":4,"cmd":"verify"}')
  o=$(printf '%s\n' "$r" | grep '"id":1'); c=$(printf '%s\n' "$r" | grep '"id":2'); v=$(printf '%s\n' "$r" | grep '"id":3'); y=$(printf '%s\n' "$r" | grep '"id":4')
  if [[ "$o" != *'"result"'* ]]; then [[ "$o" == *'"code":"fileRefused"'* ]] && ok "refused at open: $(basename "$f")" || bad "open of $(basename "$f"): $o"; continue; fi
  [[ "$y" == *'"code":"fileRefused"'* ]] && ok "verify refuses: $(basename "$f")" || bad "verify of $(basename "$f"): ${y:0:160}"
  # a bare null: values[i] null with no errors[i]; count entries: each has count or error (a request-level error is fine)
  if [[ "$v" == *'"result"'* ]]; then
    mapfile -t VA < <(printf '%s' "$v" | grep -o '"values":\[[^]]*\]' | grep -oE '"[^"]*"|null' | tail -n +2)
    mapfile -t EA < <(printf '%s' "$v" | grep -oE '"errors":\[("([^"\\]|\\.)*"|null|,)*\]' | grep -oE '"([^"\\]|\\.)*"|null' | tail -n +2)
    bare=0; for i in "${!VA[@]}"; do [ "${VA[$i]}" = null ] && [ "${EA[$i]:-null}" = null ] && bare=$((bare+1)); done
    [ $bare = 0 ] && ok "no bare null in valueAt: $(basename "$f")" || bad "$(basename "$f"): $bare valueAt nulls with no errors[]"
  fi
  if [[ "$c" == *'"result"'* ]]; then nb=$(printf '%s' "$c" | grep -o '{"signalId":[0-9]*[^}]*}' | grep -vc '"count":\|"error":')
    [ "$nb" = 0 ] && ok "every count entry has a count or a reason: $(basename "$f")" || bad "$(basename "$f"): $nb count entries with neither"; fi
done
echo "direct-inputs: $([ $fails = 0 ] && echo PASS || echo FAIL) ($fails fail)"; [ $fails = 0 ]

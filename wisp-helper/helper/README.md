<!-- SPDX-License-Identifier: MIT -->
<!-- doc: helper/README.md | written: 2026-11-30 -->
# helper/: the waveform helper
AI;DR: this page was written with AI and has not yet been reviewed by the maintainer.

This page describes snapshot 15.16.

The helper, called Wisp, serves waveform data to viewers, scripts and agents over a pipe. Its program is
`wisp-helper`, and its settings start with `WISP_`. It is one process with a thread pool. It opens a waveform file
and answers requests on it (below).

It reads two formats, each in its own form:
- WCZ files;
- FSDB files, in place, with the FSDB converter's own reader and planner, compiled from this repository. No file is
  written, and no FSDB reader library is needed.

Any other file is refused.

## Build

```
make helper                 # from the repository root: build/helper/wisp-helper
sh build.sh <outdir>        # the same build by hand: <outdir>/wisp-helper
```

It builds on Linux and on macOS (arm64 and x86_64). It needs GCC 11 or newer (C++17), or on macOS the Xcode clang,
a C compiler, zlib (on macOS the SDK's) and pthreads. The zstd decompressor is included. On an older compiler the
build stops at once and names the requirement (exit code 2).

The build prints `direct FSDB read: on (<dir>)` when it finds the converter's source, and `off` otherwise. A helper
built with it off refuses FSDB files and says how to build it with the FSDB reader.

### macOS

The build is the same command, with Apple clang and the SDK's zlib. For Intel Macs:
`CXX="clang++ -arch x86_64" CC="clang -arch x86_64" sh build.sh <outdir>`. What differs from Linux:
- the threads for the FSDB checks use the hardware CPU count. macOS has no CPU affinity masks, so `taskset` limits
  do not apply;
- the resident memory used by the memory bounds and by `stats` (`rssKB`) is the task's resident size from the
  kernel. On Linux it comes from `/proc/self/statm` and `/proc/self/status`. Both count the mapped file's resident
  pages;
- `--workers auto` takes the available memory as free + inactive + purgeable + speculative pages. On Linux it is
  `MemAvailable` in `/proc/meminfo`. `WISP_HOST_AVAIL_MB` sets it on both;
- freed memory goes back to the system with `malloc_zone_pressure_relief` (Linux: `malloc_trim`), and buffers of
  64 KiB or more (Linux: 1 MiB) are mapped and unmapped directly;
- read-ahead advice is the same call, and how far the kernel reads ahead is the kernel's own.

The helper's tests (tests/check.sh) pass on macOS arm64 and x86_64.

## Run

```
wisp-helper [--workers N] [--cache-mb MB] [--text-budget-mb MB]
```

Requests are JSON objects, one per line, on stdin. Replies are JSON lines on file descriptor 3, or on stdout when
descriptor 3 is not open. A reply that carries binary data gives its length (`binLength`), and the bytes follow it on
the same descriptor. The first line the helper writes is `{"id":0,"ready":true,...}`. At the end of stdin it closes
the file and exits with code 0.

An example on the counter file of [quickstart.md](../docs/quickstart.md), with descriptor 3 closed so the replies go
to stdout:

```
printf '%s\n' '{"id":1,"cmd":"open","file":"counter.wcz"}' \
  '{"id":2,"cmd":"children","scopeOffsetIdx":0,"scopePath":"top"}' \
  '{"id":3,"cmd":"valueAt","signalIds":[4],"t":100}' | build/helper/wisp-helper 3>&-
```

The replies, shortened where `...` stands:

```
{"id":0,"ready":true,"pid":...,"workers":4}
{"id":1,"result":{"metadata":{...,"timeStart":0,"timeEnd":200,...,"timeUnit":"ns"},"top":[{"name":"top","type":"module","netlistId":0,"scopeOffsetIdx":0}],...,"source":"wcz",...},"ms":0.326}
{"id":2,"result":{"scopes":[{"name":"u_cnt","type":"module","netlistId":1,"scopeOffsetIdx":1}],"vars":[{"name":"clk",...,"signalId":1,"width":1,...},{"name":"rst_n",...,"signalId":2,...},{"name":"en",...,"signalId":3,...}]},"ms":0.022}
{"id":3,"result":{"values":["0111"],"cold":1},"ms":0.059}
```

Signal id 4 is `top.u_cnt.count`, listed by a `children` request on `scopeOffsetIdx` 1 and `scopePath`
`top.u_cnt`. On a WCZ file a helper signal id is the `wcz-dump` signal number plus 1, so `wcz-dump at counter.wcz 3 100`
prints the same `0111`.

## Requests

Each request has a `cmd` field and an optional `id`, which the reply carries back:

| request | fields | returns |
|---|---|---|
| `open` | `file`; `force` for a `.FAILED` file | the file's summary |
| `close` | - | `{}` |
| `children` | `scopeOffsetIdx` (from `open`'s `top` or a parent reply's `scopes`) and `scopePath` (the scope's full name, needed to list its variables) | the scopes and variables under it |
| `stats` | - | memory, threads, settings; an FSDB open's computed names |
| `verify` | - | `ok` and `ms` after the whole-file check (below) |
| `assertions` | `netlistId` (an assertion's, from `children`); `t0` and `t1` for a window | `words` and `records` (`[time, begin, word]` each, in the file's order) from the file's assertion records |
| `window` | `signals`, `t0`, `t1` | the changes of each signal |
| `valueAt` | `signalIds`, `t`, `prev` | `values`, and `prev` when set |
| `count` | `signalIds`, `exact` | the change count of each signal; a computed signal is refused |
| `edge` | `signalId`, `t`, `dir`, `kind` | a time |
| `search` | `signalId`, `t`, `dir`, `value`, `wildcard` | a time |
| `derive` | `expr` | `signalId`, `width`, `count`, `bits`, `xz`, `operands`, `materialized` |
| `free` | `signalIds`, or none for all | `{}` |
| `cancel` | `target`, or its own `id` | `cancelled`, `dropped`, `running` |

Notes:
- `edge` and `search` look forward with `dir` 1 and back with `dir` -1. `kind` is `any`, `rise`, `fall`,
  `posedge`, `negedge` or `edge`. `value` is a string of `0`, `1`, `x`, `z` (either case) and `?`.
- `derive` makes a signal computed from stored ones, which the value requests answer like a stored one.
- `free` drops decoded data.
- `cancel` drops the queued or running request with that id. Its reply is
  `{"result":{"cancelled":true,"dropped":<n>,"running":<0|1>}}`, or `cancelled: false` when nothing matched, and the
  dropped request gets a line `{"id":...,"cancelled":true}`.

`signals`, `aliasHints`, `searchAll`, `searchText`, `clockVerify`, `clockInfo` and `warm` are accepted and answer that
this helper does not support them. Any other `cmd` gets `unknown command`.

## Replies

The hierarchy leaves out three reserved scopes and everything under them: `$trans_root` (transaction records),
`$hidden_class` (the class definitions, also where it sits under `$object_root`) and `$unreferenced_value_ids` (the
converter's scope for value ids that no declaration names). Every other scope is listed, also one whose name starts
with `$`: some tools name unnamed blocks that way (`$unm_blk_1`, `$ivl_for_loop0`). The value requests accept exactly
the signal ids of the listed scopes.

`$object_root` is listed at the top level. It holds the class objects the simulation created: one scope per class,
one scope per object under it (`uvm_root@1`), and the object's members as variables. A member has a signal id when the
file carries its values; otherwise its entry has `signalId: null` and the reason, like any other name without values.

A name the file declares with no values is still listed: its entry has `signalId: null` and an `unavailable` field
with the state (`absent` or `unsupported`) and the reason the file names. A generic reason is given only when the file
names none.

A signal that cannot be read, for example because of a damaged block, gets an error and no value:
- a `window` reply gives the signal an `error`;
- a `valueAt` reply gives it `null` in `values` (and in `prev`), and the reason in `errors`, a list with one entry per
  requested id (`null` for the ids that were read). `errors` is present only when a requested signal failed;
- a `count` entry gives the reason in `error`, and `unknown: true` unless the request set `exact`.

For a string or real signal, `valueAt` with `prev` loads the signal first, and prints `prev.value` the same way as
`values`.

Files the open refuses:
- a WCZ file whose end time is before some signal's last change, as `wcz-check` refuses it;
- a file whose name ends in `.FAILED`, or a link to one: a converter output that failed its self-check (code
  `failedFile`; the reply names the `.diff.tsv` report). `"force": true` in the open request opens it anyway, and the
  result then has `"selfCheckFailed": true`. The check is by name only, so a renamed copy opens normally.

The default of 4 reader threads is meant to serve the same values as a one-thread read. Large damaged files, and FSDB
files read with several threads, are not covered by tests. Run `wcz-check` on a file you think is damaged.

## Reading an FSDB file

The helper reads an FSDB file with the converter's reader and rules, so it lists the same hierarchy, the same
values and the same names with no values as the converted file ([docs/fsdb-support.md](../docs/fsdb-support.md)).
There is one difference: where the converter refused to link a port copy (for example a forced one), the helper
shows `port copy: values not linked yet`, and the converted file shows the converter's reason.

Opening plans the file and runs the converter's checks on the plan, its time bounds and the width limit of 1,048,576
bits. A file the converter refuses for these does not open: the error has code `fileRefused` and the text `this FSDB
file cannot be read directly: ` followed by the converter's message. The open reads the declarations and index
blocks, and no values.

Values do not wait for the whole file. A request decodes the records it needs, with the converter's checks on each
record it reads. A signal that fails gets `the converter refuses this signal: <message> (stored signal <name>)`, and the other
signals still answer.

The whole-file check runs in the background. `WISP_VERIFY_START` sets when it starts:
- `open`: at the open;
- `reply` (the default): right after the helper sends its first value reply. From that reply until the check
  ends, value replies carry `"verified": false`;
- `idle:<seconds>` (0 to 86400): once the client has sent no request for that long. Every request starts the wait
  again;
- `request`, or `off`: only on a `verify` request.

Any other value of the setting refuses an FSDB open (`fileRefused`); a WCZ open ignores it. With
`WISP_DIRECT_OPEN=full` or `scan`, the check still runs before the first value. `stats` gives `checkStart` (open,
reply, idle or request), `check` (`deferred` until it starts), `checkDone` (signals checked) and `idleChecks` (checks
started after the idle wait).

What this means for requests:
- until the check has passed, an answer can come from a file the converter would refuse as a whole. Every value
  reply carries `"verified"`, and it is `false` until the check has passed, in every mode;
- a stream the converter refuses on its own shows as a normal signal in hierarchy replies until it is first read;
- a request checks only the records it reads. When the background check later refuses a signal whose rows were
  already sent (for example because of a record the request did not read), the helper sends one line:
  `{"event":"signalRefused","signalId":<id>,"error":"<message>","code":"signalRefused"}`. It withdraws that
  signal's rows in every answer sent before it, and later requests for the signal get the message. The other
  signals are not affected;
- a `window` reply gives a signal's `total` (its change count over the whole dump) only once the helper knows it:
  after a read of the signal over the whole dump, after `count`, or after the background check has reached it.
  `count` decodes the whole signal if it has to;
- when the check refuses the file, the helper sends one line that answers no request:
  `{"event":"fileRefused","error":"<message>","code":"fileRefused","withdrawn":<n>,"msAfterOpen":<ms>}`. It withdraws
  the n answers given with `"verified": false`, and every later value request gets `fileRefused`;
- `verify` starts the check at once if it has not started, in every mode, waits for it, and replies `{"ok": true,
  "ms": ...}`, or `fileRefused` with the message. A program that cannot take back an answer should send `verify` and
  wait, or use the full open;
- while the check runs, it uses the same CPUs as the requests. How much this adds to a first read is not measured;
- while the check runs, its memory counts as part of the open, also when it starts after the open, and no value
  request is refused with `worker memory limit`.
- the pages of the dump that the check reads are given back as it goes: every 64 signals the helper looks at its
  file-backed resident memory and gives the dump's pages back once that passes `WISP_CHECK_FILE_MB` (default 256;
  0 = only when the check ends). They are given back once more when the check ends. A page read again later faults
  back in from the file, usually from the page cache. `stats` `checkPageDrops` counts the times;
- memory the helper has freed goes back to the system after the open, after the check and after each window request
  that computed names (on Linux and macOS). Without it the freed memory still counts as in use, and a later request
  gets less room for its computed names. `stats` `memoryGiveBacks` counts the times.

With `WISP_DIRECT_OPEN=full`, the open scans every stored stream first, and the first value waits until every record
has been decoded and checked. A file the converter refuses then gives no value at all. This open reads the whole
file, so its time and memory grow with the file.

Other points on an FSDB open:
- strings and reals are read as the converter reads them. A real is given as text, the shortest decimal that reads
  back to the same value, and `NaN` for every NaN;
- events are listed with no values (state `unsupported`);
- the open reply has `source` set to `fsdb`, no zoom-out summaries (`caps.lod` is false) and no dump-off list;
- damaged blocks and index errors give an error for the damaged signals;
- a file whose recorded begin or end time does not match its stored time periods does not open (`file time bounds
  do not match the stored periods`);
- a file changed while it is open is not detected;
- a dump whose plan is over the plan size cap is refused at open with the converter's message, followed by the
  setting that raises the cap on this path: `RUN_PLAN_BUDGET_MB` (64 to 32768), with the value the plan needs when
  the message gives its size. It raises both the planner's cap and the reader's. A byte count in
  `FPLAN_MAX_PLAN_BYTES` or `RUN_PLAN_MAX_PLAN_BYTES` replaces the cap it applies to. `RUN_PLAN_LOOKAHEAD_MB` is a
  converter setting; the helper does not read it;
- not tested yet: the escaped-name rule and `unconsumed declaration bytes` through the helper, an unknown value
  encoding inside a stream, a signal wider than 1,048,576 bits, more than 1,048,576
  changes of one signal at one time.

Port links work as in the converter, with links and full scope on and no force log by default. Without a force log,
a forced port copy that leaves no stored history is not detected.

Converting the FSDB file to WCZ is optional, at the cost of one conversion. The open, the first data and window
requests on both are compared on the [benchmarks page](../docs/benchmarks.md) where measured.

### Computed signals on an FSDB open

Port copies declared with `port copy: values not linked yet` can be computed from the dump's own description of the
logic, over the window a request asks for. With `"outsideWrites": "none"` in the open request, your statement
that the run wrote no design signal from outside the logic (no force, deposit or C-code write), they are computed by
the rules for such a run. With `"outsideWrites": "unknown"`, those
names stay with no values.

`"outsideWrites": "effective"` (the default, also when the open does not give it) computes the same names by the effective rule of
[docs/convert.md](../docs/convert.md#values-from-the-dump-alone), with no statement about the run: a name with its own
stored changes takes them, a port copy whose stored changes start after the dump start is computed up to the first
of them, and a name computed from a listed signal with no stored changes of its own is refused by name.
Any other value of `outsideWrites` refuses the open. The work for a computed name starts with the first `window`
request that asks for it, so the open takes the same time in all three settings.

The three settings, one line each:
- `"none"`: you state that the run wrote no design signal from outside the logic, and the names are computed by the
  rules for such a run;
- `"effective"` (the default): no statement about the run; the names are computed by the effective rule above;
- `"unknown"`: no name is computed; the names stay with no values.

`"computedRoutes"` (true by default) finds the inputs of computed names also through two routes that the default
of `wcz-from-fsdb` uses: the third port-copy table and the port copies listed only for one signal stored without
values (route options in [docs/convert.md](../docs/convert.md#values-from-the-dump-alone)). The dump's tail tuple
table is read in both settings. `"computedRoutes": false` computes the names without the two routes, as the helper did
before this setting. Any other value refuses the open. `stats` gives the setting as
`computed.routes`.

With it:
- each such bit-vector name gets a signal id after the stored signals (`stats` gives `computed.firstId` and
  `computed.signals`);
- a `window` request with those ids computes them over [t0, t1] only, by the same rules as the dump-alone route of
  [docs/convert.md](../docs/convert.md#values-from-the-dump-alone). The answers have the form of stored rows, with no
  `total`;
- `valueAt`, `count`, `edge` and `search` on a computed id answer `a computed signal answers window requests only`,
  before and after a window on that id. No count of a computed signal is kept between requests;
- a name that cannot be computed answers its reason by name, and the other rows are not affected.

Memory:
- the first computed request reads the dump's logic records once per open. Its memory is first estimated from the
  file and checked against the memory left. If it does not fit, the computed names of that request answer the reason
  by name, and a later computed request estimates again. If the read fails, every computed name of that open answers
  the reason by name until the file is opened again;
- each request then uses the memory left at its start, half for the evaluation's caches and half for the rows it
  keeps. A name over that is refused by name (`rows over the memory room of this request`, `history over this
  request's memory room`).

With `WISP_FORCE_LOG` set, computed names are refused by name. Nothing refuses delays, power-aware behaviour or
sampled views on this path, as on the dump-alone route of
[docs/convert.md](../docs/convert.md#values-from-the-dump-alone).

## Settings

| setting | default | what it does |
|---|---|---|
| `--workers N`, `WISP_WORKERS` | 4 | reader threads, 1 to 8 |
| `--cache-mb MB` | 256 MiB cache; 2,048 MB read limit | the decoded-block cache, and the read limit (below) |
| `WCB_BLOCK_LRU_MB` | 256 | the decoded-block cache; wins over `--cache-mb` |
| `WISP_CACHE_MB` | 2,048 | the read limit only |
| `WISP_WORKER_RSS_MB` | the largest of 1,536, a quarter of the machine's memory, and twice `WCB_STORE_MB` (128) + 512 | the memory bound in MB. Over it, held rows are dropped; over twice it, a loading request is refused with `worker memory limit` |
| `--text-budget-mb MB`, `WISP_TEXT_BUDGET_MB` | 16 MiB | the memory budget for string rows, at least 1; the option wins over the variable |
| `WISP_DIRECT_OPEN` | `lazy` | `full` or `scan`: check the whole FSDB file before the first value. Any other value refuses the open |
| `WISP_VERIFY_THREADS` | the CPUs the helper may use, at most 16 | threads for the FSDB checks |
| `WISP_VERIFY_START` | `reply` | when the whole-file check starts: `open`, `reply`, `idle:<seconds>`, `request` or `off` (FSDB files) |
| `WISP_IDLE_RELEASE_MS` | 30000 | after this long with no request, gives back caches and resident pages; 0 never does |
| `WISP_PORT_LINKS` | 1 | 0: no port copy is linked (FSDB files) |
| `WISP_FULL_SCOPE` | 1 | 0: links stay on and no copy is linked, as the converter's setting (FSDB files) |
| `WISP_FORCE_LOG` | none | the simulator's force log (FSDB files). A log that cannot be read refuses the open |
| `WISP_BLOCK_READAHEAD` | 1 | 0: no read-ahead advice for data blocks of two pages or more (WCZ files) |
| `WISP_FOOTER_PREFETCH` | 1 | 0: no footer read-ahead at open; `defer`: from a thread after the open (WCZ files) |
| `WISP_FOOTER_FD` | 1 | 0: read the footers through the memory map; same answers (WCZ files) |
| `WISP_INDEX_DIR` | `/tmp/<user>-wisp-helper/index` | where the per-file index directory is made |
| `WCZ_INCLUDE`, `WISP_CONVERTER_DIR` | the repository's `include/` and FSDB converter | build paths for the WCZ reader headers and the FSDB reader |

The read limit is the MB divided by the workers. With neither `--cache-mb` nor `WISP_CACHE_MB` given, each worker
gets at least 256 MB. With the defaults and 4 workers, one signal may use up to 512 MB, and the helper refuses a
loading request once its memory passes twice `WISP_WORKER_RSS_MB` (3,072 MB on a machine with 6,144 MB of memory or less). A port-link setting other than 0 or 1 refuses the open. WCZ files ignore the port-link
settings. The footers are those of the value sections.

The memory bounds (`WISP_WORKER_RSS_MB` and the bounds derived from it) count resident memory less the mapped
files' pages on Linux (the kernel can drop those clean pages at any time). `stats` gives this measure as `boundKB`
and the whole resident size as `rssKB`. On macOS the bounds count the whole resident size.

The helper checks the bound at the start of each loading request (`window`, `valueAt`, `edge`, `search`), so it
limits the memory held between requests. Over the bound, held rows are dropped. Over twice the bound, the memory that
the first computed request read for computed names is given back before anything is refused, and the request is
answered if the process is then under twice the bound. The next computed request reads that memory again inside its
own room, or answers its computed names' reasons by name. Inside a request, the memory it may add is the room left
under twice the bound at its start; the computed names' records are checked against it by an estimate made before
they are read. `stats` `memoryBound` gives `innerMB` and `hardMB` (the bound and twice it), `physMB` (the machine's
memory the default comes from) and `computedReleases` (the times computed names' memory was given back).

## Layout and tests

| path | contents |
|---|---|
| `src/` | the request loop, thread pool, protocol values and file open |
| `lib/addon/` | the store and answer code over WCZ, and the FSDB source over the converter's reader |
| `lib/shim/`, `lib/src/` | a small interface layer, a JSON printer and parser, utilities |
| `lib/third_party/zstd/` | the zstd decompressor |
| `tests/` | the helper's checks |

`make check` runs `tests/check.sh` on the repository's WCZ vector and hand-made bytes. Among its cases: open,
children, value and close; `derive` nesting; damaged or missing FSDB data (refused, no value); a damaged block in
`valueAt`, which gives a reason; string and real rows with `prev`; the port-link setting refusals; the `.FAILED` name
refusal; a file that is neither format; the thread default; and the read-ahead and footer modes on a WCZ file from a
generated VCD.

Tests that need FSDB files, of which the repository ships none, say SKIP without inputs:
- `make check-helper-inputs HELPER_TEST_GOOD=<good.fsdb> HELPER_TEST_REFUSED="<refused.fsdb>..."`;
- `make check-helper-computed HELPER_TEST_COMPUTED="<dump.fsdb>..."`: the computed answers and replies, refusals
  under low memory bounds and a failure inside the computation, a force log, and reopening with and without the
  statement.

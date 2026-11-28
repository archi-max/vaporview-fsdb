# FSDB in VaporView FSDB

This page covers opening FSDB files: where the reader runs, what a waveform row shows, how large files load, the
settings that change it, and what to do when a signal shows "no value". The rest of the viewer is in the
[viewer guide](../VIEWER.md); installing is in the [README](../README.md#quickstart).

## Opening an FSDB file

The extension reads FSDB with wisp-helper, a reader that ships inside the VSIX. Nothing else is installed or loaded:
no simulator, no other waveform tool and no shared library.

### On your own machine

Install the VSIX for your platform (`linux-x64` on Linux, `universal` on macOS) and open the file:

```bash
code path/to/run.fsdb
```

or use **File > Open** in VS Code. The waveform editor opens with the netlist in the VaporView FSDB side bar.
wisp-helper runs on Linux x86-64 (glibc 2.17 or newer) and on macOS 13.3 or newer (Apple silicon and Intel). On
Windows, open FSDB files through Remote-SSH or WSL.

### Over Remote-SSH

Dumps are often too large to copy. Open them where they were written instead:

1. Connect to the Linux host with Remote-SSH.
2. In the remote window's terminal, install the `linux-x64` VSIX:
   `code --install-extension vaporview-fsdb-<version>-linux-x64.vsix`. This installs the extension on the host, so
   wisp-helper runs next to the file.
3. Open the file from the remote Explorer, or run `code path/to/run.fsdb` in the remote terminal.

The file is read on the host. Only what the viewer needs for the visible range crosses the link.
`vaporview.wisp.remoteMode` (default `auto`) tunes loading for a remote link when the extension runs remotely:
fewer round trips, and small signals load whole in the background.

To use a wisp-helper other than the packaged one, set `vaporview.wispHelperPath` in your user or remote settings.
A workspace cannot set it.

## What a row shows

At any time, a signal's row shows one of three things.

### A stored value

The value the dump holds for that time, including the simulator's own `x` and `z`. When the dump records several
changes at one time, the row shows the last. Before a signal's first stored change it has no value, and the row says
so; it does not draw that stretch as `x`.

### A computed value

Some signals have no values of their own in the dump. They are **port copies**: the same net seen from another
level of the hierarchy, recorded as a connection to the signal that holds the values.

- With `vaporview.wisp.portLinks` on (the default), a port copy that connects to one whole stored signal gets that
  signal's values.
- Other port copies, such as a bit or part select of a stored signal or the output of a small piece of logic, stay
  "no value (port copy: values not linked yet)" by default. If your simulation wrote nothing from outside the logic
  (no force, no deposit, no write from C code), set `vaporview.wisp.outsideWrites` to `none` for that folder and
  reopen the file. The reader then computes those port copies from the dump's own description of the logic, over
  the range you are looking at, and they show as ordinary rows.
- A port copy the reader cannot compute keeps "no value" with the reason.

`outsideWrites` is a statement about your run that the reader cannot check. With a force or a deposit on a port, a
computed copy could show a value the simulator never had, so leave the setting at `unknown` for those runs. If your
simulator writes a force log, point `vaporview.wisp.forceLog` at it: forced port copies are then detected and never
linked.

The first computed read after an open prepares the computed signals once; the status bar says "Preparing computed
signals for this file (once per open)…". Later reads do not repeat it.

### A value "via …"

Trace Driver, Trace to Root, debug mode and the editor link can also read a signal that the dump does not hold
through your design: a port connection, a continuous assign or an `always_comb`. That value is labelled with where
it came from, for example `via top.u_core.en (port connection)`. It needs the design (see
[Set up tracing](../README.md#set-up-tracing)).

### No value, with the reason

When none of the above gives a value, the row says **no value** with a short reason, and its hover gives the full
text. "No value" is never drawn as `x`, never compared as `x` in a breakpoint condition, and never shown as `x` in
inline values. The short reasons are:

| Shown | Means |
|---|---|
| `no value (port copy)` | a port copy whose values are not linked |
| `no value (not in dump)` | the dump has no value for this signal at this time |
| `no value (memory)` | computing it needs more memory than `vaporview.wisp.planBudgetMB` allows |
| `no value (not computable)` | the reader or the design could not derive it; the hover says why |

[Troubleshooting](#troubleshooting-by-no-value-reason) below goes through each one.

Names the dump declares but holds no values for are listed greyed in the netlist with the reason. They cannot be
added as rows.

## How a file loads

### Lazy open

Opening an FSDB file reads its hierarchy and its index, not its values. The netlist is ready once that is done, and
each signal's values are read the first time a row, a trace or a debug step asks for them.
`vaporview.wisp.directOpen` picks the mode:

- `lazy` (default): values come at once, and the whole-file check (below) runs in the background.
- `full`: the whole-file check runs before the first value. The open is slower and reads the whole file, but
  nothing is ever shown from a file the reader refuses.

### Windowed loading

With `vaporview.wisp.windowing` on (the default), a signal with many changes loads for the visible range only, as
per-pixel summaries, and nearby ranges are fetched ahead of time. Small signals still load whole. Zooming or
scrolling fetches what comes into view. When a range holds more changes than can be drawn, the row says "too dense at
this zoom (zoom in to read)". Turning windowing off loads every signal whole, which needs memory in proportion to the
signal's history.

`vaporview.wisp.workers` sets the reader's threads (0: the reader's default) and `vaporview.wisp.cacheMb` the size
of its cache of decoded blocks (0: the reader's default).

### The background whole-file check

After a lazy open, the reader checks every stored signal in the file once: that each block decodes and that the
values are ones it reads. This is the check that `directOpen: full` runs before the first value.

- `vaporview.wisp.verifyStart` sets when it starts. `idle:30` (default): after 30 seconds without a request, so it
  does not compete with your first reads; any request restarts the wait. `open`: right at the open. `request` or
  `off`: never on its own.
- `vaporview.wisp.checkThreads` sets how many threads it uses (default 2; 0: every CPU the reader may use, at most
  16).

What it costs: it reads the whole file once, using those threads for that time, and while it runs its memory counts as part
of the open. The reader gives back the pages of the file it has read, so they do not add to its
own memory: on Linux as it goes, and on every platform when the check ends. The operating system may still keep the
file in its file cache, which it frees when other programs need the memory. A read you make while the check runs
shares the CPU with it. Lower `checkThreads` on a shared machine, or
set `verifyStart` to `request` and accept that values stay unchecked.

Values read before the check finishes come from a file that has not been checked yet. If the check then refuses the
file, everything already on screen stays, an error names the file and the reason, and no new values are read from
it. A failed check does not always mean the file is damaged: it can also be a part of the file the reader does not
support.

## Very large files

The reader's main memory cost at open is its read plan, an index of where every signal's records are. Its size grows
with the number of signals and records in the file. `vaporview.wisp.planBudgetMB` sets the memory budget for it:

- `auto` (default): 40% of the RAM of the machine running the reader, at least 4096 and at most 32768 MiB. Under
  `auto`, computed signals (`outsideWrites` none) may use at most 8 GB, so on very large dumps they show
  "no value (memory)" right away instead of a long first read.
- a number from 64 to 32768: that many MiB for the plan. Computed signals may then use the same, up to 40% of
  the RAM, without the 8 GB limit.
- `off`: the reader's own default.

A file whose plan does not fit is not opened. The message says that this is a size limit and not a damaged file,
and gives the value to set: "Set "vaporview.wisp.planBudgetMB" to at least N … and open the file again". The setting
applies to files opened after the change. If the plan needs more than the largest budget, the message says so and
names the two byte caps that can be raised in `vaporview.wisp.env`.

On a remote host, the budget applies to that host's memory, so set it in the remote settings.

Computed signals on a very large dump need memory in proportion to the dump. If you have the RAM, set
`planBudgetMB` to a number to allow more; the first read of such a signal then builds it for the whole file, which
can take a while.

## Limits and refusals

### Files that do not open

The reader refuses a whole file it cannot read safely, with its reason in the message:

- a truncated or damaged file, or a block that fails its checksum;
- a record or value format the reader does not support;
- begin and end times that do not match the stored time ranges;
- a file with no signal tree (dumping was never switched on, or the file holds only a header);
- a read plan over `planBudgetMB` (see [Very large files](#very-large-files));
- a signal wider than 1,048,576 bits.

The reader cannot always tell a damaged file from one written in a form it does not support. Keep the message and
the dump options of the run if you report one.

### Signals listed with no values

These are in the netlist, greyed, with the reason:

- events and assertions;
- class objects and handles (class members of a plain bit or vector type are read);
- variables of a type the reader does not decode, and strings or reals stored in a form it does not decode;
- unpacked arrays or structs of more than 1,000,000 elements, such as large memories;
- port copies the reader does not link or compute (see [A computed value](#a-computed-value)).

Strings and reals that it does decode show as text. Enums show as plain vectors of their width. A file that changes
on disk while it is open is not detected; reopen it.

## Troubleshooting by "no value" reason

Hover the row (or the inline value) for the full reason. The status bar also counts the signals that cannot be read
and says why.

**`no value (port copy)`.** The full text is "port copy: values not linked yet".

- If the run had no force, deposit or C-code write, set `vaporview.wisp.outsideWrites` to `none` for the folder
  (Folder settings) and reopen the file.
- If `vaporview.wisp.portLinks` is off, turn it on.
- If the run used forces, leave `outsideWrites` at `unknown`. Give the simulator's force log in
  `vaporview.wisp.forceLog` so forced copies are known, and read the signal through the design ("via …") in a trace
  or debug session instead.

**`no value (not in dump)`.** The dump has nothing for this signal at this time.

- Before the signal's first change: the dump started recording it later. Move the marker later.
- Whole signal: check the scope and depth your dump command recorded, and re-dump with it included.
- In a trace or the editor link, a signal of the design that the dump does not hold is read through the design
  where possible ("via …"); this is what is left when that is not possible either.

**`no value (memory)`.** Full text: "computed signals need more memory than vaporview.wisp.planBudgetMB allows".

- Set `vaporview.wisp.planBudgetMB` to a number of MiB the machine can spare, and reopen.
- Look at a shorter range first; computed signals are read for the range asked.

**`no value (not computable: …)`.** The reason after the colon says what stopped it, for example:

- "no single driver": the net has several drivers, so no one value can be picked;
- "not a port connection or continuous assign": the value comes from logic the resolver does not re-execute;
- "it depends on a signal with no value": an input has no value at this time; fix that one first;
- "more than N connections deep" or "a connection cycle": the chain of connections is too long or loops;
- a reason from the reader for a computed port copy (a rule it cannot apply yet, or the memory room of one request).

Read the driving signal instead, or add it to the waveform and use Trace Driver from there.

**"unreadable: … (retrying)" or "loading (helper is slow)"** on a row is not a "no value". The read failed or is
still running and will be tried again. If the status bar says "the file may be damaged", the failure is in the
file's bytes. Copy the file again or re-dump it.

**The file was refused after it opened.** The whole-file check failed. Values already shown stay, but read them with
care. Open the file with `vaporview.wisp.directOpen` set to `full` to see the refusal before any value.

## Settings

Every FSDB setting, as named in VS Code's Settings editor:

| Setting | Default | What it does |
|---|---|---|
| `vaporview.wispHelperPath` | empty | Path to wisp-helper. Empty: the packaged one |
| `vaporview.wisp.windowing` | on | Load large signals in windows; off loads every signal whole |
| `vaporview.wisp.remoteMode` | `auto` | Loading tuned for a remote link; `auto` = on when the extension runs remotely |
| `vaporview.wisp.workers` | 0 | Reader threads (0: the reader's default) |
| `vaporview.wisp.cacheMb` | 0 | Decoded-block cache in MiB (0: the reader's default) |
| `vaporview.wisp.portLinks` | on | Link port copies to the signal they connect to |
| `vaporview.wisp.outsideWrites` | `unknown` | `none`: the run wrote nothing from outside the logic, so unlinked port copies are computed (reopen to apply) |
| `vaporview.wisp.forceLog` | empty | The simulator's force log, so forced port copies are detected |
| `vaporview.wisp.directOpen` | `lazy` | `lazy`: values at once, check in the background; `full`: check first |
| `vaporview.wisp.verifyStart` | `idle:30` | When the background whole-file check starts: `idle:<seconds>`, `open`, `request` or `off` |
| `vaporview.wisp.checkThreads` | 2 | Threads for the whole-file check (0: every CPU the reader may use, at most 16) |
| `vaporview.wisp.planBudgetMB` | `auto` | Memory budget in MiB for the read plan and computed signals: `auto`, 64 to 32768, or `off` |
| `vaporview.wisp.env` | `{}` | Extra environment variables for wisp-helper |

`portLinks` and `outsideWrites` can be set per folder. The others are per machine, so with Remote-SSH they apply to
the host.

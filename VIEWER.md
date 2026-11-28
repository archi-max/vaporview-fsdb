<!-- vscode-port: the viewer guide inherited from upstream VaporView 1.6.1 (GPL-3.0, by Lloyd Ramseyer
and contributors), moved out of README.md for VaporView FSDB . -->
# Viewer guide (inherited from VaporView 1.6.1)

# Waveform Viewer Features

- Native support for VCD, FST, and GHW files
- Panning and zooming using touchpad gestures or mouse scroll
- Signal customization, grouping, and reordering in the viewer
- Time markers - main and alt marker
- Color theme responsive waveform color palette
- Search for values within a waveform dump
- Search for variables and scopes in the netlist
- Custom signals from bit range
- Terminal Links for timestamps and instance paths
- Remote waveform viewing via VScode SSH and surfer surver
- IDE integration with other language extensions

VaporView FSDB reads FSDB and WCZ through wisp-helper (see Platforms in the README), not through the upstream FSDB addon. For use of other waveform dump formats such as LXT, VZT, GTKwave offers conversion tools. Proprietary formats such as WLF and VPD can also be converted, but require you to compile GTKwave. See the [GTKwave Manual](https://gtkwave.sourceforge.net/gtkwave.pdf) for details - page 16, and 69 for an overview.

WDB formats can now be converted directly to FST files using [wdbcvt](https://github.com/filmil/wdbcvt).

# VScode IDE Integration

## Terminal Links

The viewer associates timestamps and netlist paths as links in the terminal. These links are activated by **Ctrl + Clicking** on the link. Timestamp links will place the marker at the designated timestamp and move the viewer to that marker (if necessary) whereas netlist path links will add the designated signal into the viewer. The following formats are recognized by the viewer:

- UVM timestamp - ie: `@ 50000`
- Timestamp with Units - ie: `50,000 ns` (comma is optional)
- Netlist elements - ie: `top.submodule.signal`

When clicking on instance path links, paths that point to a variable will add that variable to the viewer. However, if the path points to a scope, it will instead reveal and select that scope in the netlist view.

## Interoperability With Other Extensions

List of extensions that connect to the viewer:

- [SV Pathfinder](https://marketplace.visualstudio.com/items?itemName=heyfey.sv-pathfinder) - RTL Linking and tracing - [Github](https://github.com/heyfey/sv-pathfinder)
- [slang-server](https://marketplace.visualstudio.com/items?itemName=Hudson-River-Trading.vscode-slang) - System Verilog Language Server - [Github](https://github.com/hudson-trading/slang-server)
- [ossschem](https://github.com/markusdd/ossschem) - open-source RTL schematic tracer

### API details

The viewer has a set of commands and event emitters that allow interaction with other extensions. This lets other extensions add features such as RTL linking, in-editor debugging and firmware tracing, independent of the HDL and simulator. See the [API docs](https://github.com/Lramseyer/vaporview/blob/main/API_DOCS.md) if you are interested in integrating the viewer into your extension.

### Waveform Control Protocol

The viewer implements the Waveform Viewer Control Protocol (WCP) for controlling
waveforms from other VS Code extensions and external tools. See the
[WCP integration guide](WCP_DOCS.md) for endpoint discovery,
configuration, supported commands, and protocol details.

## Remote Waveform Viewing

The viewer allows you to connect to a remote machine and open up waveforms remotely via [VScode Remote Development](https://code.visualstudio.com/docs/remote/ssh) or [Surfer surver](https://gitlab.com/surfer-project/surfer#server-mode-experimental). Remote development should work out of the box, however to connect to a Surfer surver, you will need to enter in the command "**> vaporview.openRemoteViewer**" and paste in the URL for the Surfer surver. Alternatively, if the URL is in a VScode terminal, it can be connected to automatically by clicking on the link.

# Controls

## Keyboard Shortcuts

- **Ctrl + Scroll Wheel** - Zoom in and out on waveforms
- **Ctrl + 0** - Zoom out to fit
- **Shift + Scroll Wheel** - Scroll up and down on waveforms
- **Up/Down Arrow** - Select signal above/below selected signal
- **Alt + Up/Down Arrow** - Rearrange selected signal
- **Ctrl/Cmd + A** - Select all signals
- **Left/Right Arrow** - Move marker to previous/next value change of selected signal
- **Alt + Left/Right Arrow** - Move Alt-marker to previous/next value change of selected signal
- **Alt + Click or Middle Click** - Set Alt-marker
- **Home** and **End** - Scroll to the beginning and end (respectively) of the waveform
- **Delete** or **Backspace** - Remove Selected Signal
- **Ctrl/Cmd + Z** or **Ctrl/Cmd + Shift + Z** - Undo or Redo action
- **Ctrl/Cmd + F** - Search netlist
- **F2** - Rename selected item
- **G** - Create new group from selected items
- **1** through **8** - Change selected signal color
- **Escape** - Abort click and drag event (Rearranging signals, zoom, scrolling)

## Adding and Removing Signals

Signals may be added or removed through the netlist view. Click on the VaporView FSDB icon in the Activity Bar, and it will show the netlist for the opened waveform file.

### Adding Signals

![](https://github.com/Lramseyer/vaporview/blob/main/readme_assets/add_signals.gif?raw=true)

To Add a signal, double click on it in the netlist view or click the "+" icon on the right.

Signals can also be added by dragging and dropping them from the netlist view to the viewer. Make sure to hold **Shift** before dropping them into the viewer (this is unfortunately a VScode requirement.)

### Removing Signals

To remove a signal, you can either select the signal or set of signals you would like to remove and hit **Delete** or **Backspace**. You can also right click on a signal in the viewer and select **remove signal** from the menu.

### Other less common ways

Multiple signals can be added or removed by selecting the signals you would like to add or remove, and then right click and select **Add/Remove selected signals** from the menu.

Signals can be added via a terminal link, and they can be added or removed via API commands.

## Scrolling

The scroll wheel (or touchpad scroll) is used to pan in time or scroll up or down. By default, auto detect scrolling mode is enabled. To toggle between scrolling modes, click the **"Auto detect Mouse/Touchpad Scrolling"**, **"Enable Touchpad Scrolling"**, or **"Enable Mouse Scrolling"** Button on the top right.

### Mouse Scrolling

Scroll wheel scrolls sideways by default. To scroll up or down, either hold Shift and scroll, or hover the cursor over to the signal name labels on the left and scroll normally.

### Touchpad Scrolling

![](https://github.com/Lramseyer/vaporview/blob/main/readme_assets/touchpad_scroll.gif?raw=true)

## Zooming

Zooming can be done one of 3 ways:

- Hold **Ctrl**, and **Scroll**, or use the pinch gesture in touchpad mode
- Use the Zoom in/out buttons on the top right
- Click and drag over the area you wish to zoom in on
  - Note that zoom animations can be disabled in the settings

![](https://github.com/Lramseyer/vaporview/blob/main/readme_assets/zoom.gif?raw=true)

## Rearranging signals

![](https://github.com/Lramseyer/vaporview/blob/main/readme_assets/rearrange.gif?raw=true)

To rearrange signals, simply click on the label and drag the signal to where you want it.

Alternatively, you can select a signal, hold **Alt**, and press the **Up** or **Down** Arrows to reorder (similar to how you reorder lines in the text editor)

## Marker Handling

![](https://github.com/Lramseyer/vaporview/blob/main/readme_assets/marker.gif?raw=true)

There are two markers in the viewer: a normal marker, and an alt-marker. To place the marker, simply click where you want it to be placed. Keep in mind that it will snap to edge if applicable. To place the alt-marker, either **Middle Click**, or **Alt + Click** where you would like to place it. The alt-marker will also snap to an edge if applicable.

It should also be noted that signals can be selected by clicking on them, You can also use the **Up/Down** Arrow keys to move the selection.

### Next/Previous Edge

To move the marker to the nearest edge _**of the selected signal**_, you can either click the control bar buttons, or use the **Left/Right** Arrow Keys. Alternatively, the viewer also supports the Verdi bindings of using **"N"** and **"Shift + N"** to go to the next and previous edge respectively. If no signals are selected, the marker will step forward or backward 1 time unit.

To move to the next positive edge or negative edge, you will have to use the control bar buttons. This only applies to single bit waveforms.

### Placing markers as links from log files

When log files are opened in the terminal, the viewer will automatically parse out timestamps. Use **Ctrl + Click** to place a marker and move to that timestamp. Note that if multiple viewers are open, it will place a marker in the last active viewer.

### Finding values and transitions in a particular waveform

Finding a particular transition or a value in a waveform is done in relation to the selected signal and the marker (similar to how Visual Studio Code handles search in relation to the text cursor)

Value search finds exact values in the signal's current format:

- **Hexadecimal:** an `x` digit matches any value of that nibble.
- **Binary:** `x` and `z` match literally.
- **Decimal and signed decimal:** exact values.
- **RISC-V rows:** the search text is a regular expression over the instruction text.

## Value Formatting

The viewer can display values in different number formats. To change the value format, right click on the signal in the viewer and select **Format Values** -> and select the value format you wish to display. Note that some values have limitations when displaying values with non-2-state bits in them, and will fall back to displaying the value as Binary. For details see the table below:

| Value Format   | Non-2-state Supported | Justify Direction |
| -------------- | --------------------- | ----------------- |
| Binary         | ✅ Yes                | Right             |
| Hexadecimal    | ✅ Yes                | Right             |
| Octal          | ✅ Yes                | Right             |
| Decimal        | ❌ No                 | Left              |
| Fixed Point    | ❌ No                 | Left              |
| Floating Point | ❌ No                 | Left              |
| ASCII          | ❌ No                 | Left              |
| Epoch Time (ns)| ❌ No                 | Left              |
| Enum           | ❌ No                 | Left              |
| RISC-V instruction | ❌ No             | Left              |

RISC-V rows (**Format Values** -> **RISC-V**) show a 32-bit or 16-bit value as its disassembled instruction, with ABI or x0-x31 register names, and with or without pseudo-instructions.

### Value Aliases

**Load Value Alias File...** loads a table of names for values from a `.alias` or `.rc` file, JSON or CSV. **Format Values** -> **Alias Table...** shows a signal through one of the loaded tables, and **Remove Alias** takes it off again. Saved sessions remember the alias files they use.

## Waveform Color

The viewer supports 8 different waveform colors. The colors are based off the [semantic token colors](https://code.visualstudio.com/api/language-extensions/syntax-highlight-guide) for VScode text as defined by the color theme. Colors are selected based on background contrast and uniqueness. To change the color, right click on the waveform, select **Color** -> and select the color you wish to use. Alternatively you can use the number keys **1** through **8** to change the color of the selected signal.

![](https://github.com/Lramseyer/vaporview/blob/main/readme_assets/color_themes.gif?raw=true)

## Waveform Render Types

Aside from the binary and multi-bit waveform renderers, the viewer supports displaying analog signals. Any multi-bit variable or Real type supports this. Analog signals can be displayed wither as a linear or stepped line. In the case of binary values, the Y value can be evaluated as either a signed or unsigned value. To change the Render Type, right click on the signal in the viewer and select **Render Type** -> and select the render type you wish to use for the signal.

### Multi-bit display type

The multi-bit renderer defaults to shaded shapes, but the more traditional outlined shapes can be enabled in the settings by de-selecting "Fill Multi Bit Values" ("vaporview.fillMultiBitValues": false)

### Analog Waveforms

The viewer supports analog waveforms for Real and Bit Vector data types. For Bit Vector data types, waveforms can be interpreted as signed or unsigned values. Analog waveforms support different row heights as well as vertical zooming.

To adjust the row height, right click on the signal, and select your desired row height. To vertically zoom, select the signal and press **Alt +/-** to vertically zoom

## Custom Signals

The viewer allows users to create custom signals from a subset of bits from a multi-bit signal. To create a custom signal, right click on a multi-bit variable, and select **New Signal From Bit Range...** This will prompt the user in the command bar for a bit range. This allows for single bit or multi bit inputs, and will create a new custom signal that can be moved and displayed independently of the original signal.

Alternatively, signals can be automatically split into all individual bits, nibbles, bytes, words, etc. To do this, right click on the multi-bit variable, go to **Create Signals From**, and select bit width. This will create a group with all of the bits split (starting from bit 0.)

## Time Units

You can change the Time Units in one of 2 ways: clicking the Time Status Bar in the lower right hand corner of the window, or by right clicking on the time ruler and selecting units from the **Time Unit** menu.

## Saving and loading sessions

The viewer allows you to save and load your signal list. This can be done either by right clicking anywhere in the viewer or netlist and selecting **"Save VaporView FSDB Session"** or **"Load VaporView FSDB Session"**. You can also save a session by pressing **Ctrl + S**. Saved user sessions are tracked like a text document in VScode. So once you specify a file (by either saving or loading a file) VScode will track changes and automatically update the file when pressing **Ctrl + S**. If you make changes and close without saving, it will prompt you about unsaved changes.

## Copying selection as WaveDrom

If you would like to export a portion of the viewer as WaveDrom, the viewer supports that ...with some limitations. Since WaveDrom is a simplified format for making waveform diagrams, not all of the precise timing detail can be captured in WaveDrom.

A maximum of 32 events can be copied as WaveDrom. To select a copy range, simply place the marker and alt-marker at the start and end of your selection range (ordering doesn't matter) Right click on the waveforms, and select **"Copy Selection as WaveDrom"** from the menu. The WaveDrom JSON text will then be copied into your clipboard.

All displayed signals will be copied in order that they are displayed in the viewer. They will be named with their full module path, and the number format for the values will copy as displayed in the viewer as well.

### Without a WaveDrom clock set

![](https://github.com/Lramseyer/vaporview/blob/main/readme_assets/wavedrom_no_clk.png?raw=true)

To unset the waveDrom clock, right click on the waveforms, and select **"Unset WaveDrom Clock"**

When no WaveDrom clock is set, an "event" is classified by a value transition of any of the displayed signals. If multiple signals change value at the same time, that counts as only one event. Due to the limitations of WaveDrom, time events may not be spaced out proportionally.

### With a WaveDrom clock

![](https://github.com/Lramseyer/vaporview/blob/main/readme_assets/wavedrom_with_clk.png?raw=true)

To set which signal will be the WaveDrom Clock, right click on the signal you wish to be the clock, and select **"Set WaveDrom Clock Rising"** or **"Set WaveDrom Clock Falling"**. When a clock is set, a WaveDrom event will be counted on the edge of the selected clock. If other displayed signals do not have a value transition on the edge of the selected clock, the first (if it exists) value transition that occurs between the current and next clock edge will be logged. If multiple value transitions for a given signal (that is not the clock) occur in one clock cycle, it will only copy the first value transition. Note that because of this limitation, the WaveDrom output will not contain all of the information.

# Debug mode

VaporView FSDB can step through a waveform like a program. Open a dump and run **Debug This Waveform** (F5 in the
viewer, or the button in the editor title bar). The session stops at the marker's cycle (or the first cycle). When
the design is set up (see Set up tracing in the README), the SystemVerilog source shows the stopped line after the
first step or breakpoint hit; at the first stop, and at any stop without the design, Call Stack shows the waveform
file instead. **Stop Debugging the Waveform** ends it.

## Moving through cycles

- **Step:** F10 steps one cycle forward, Ctrl+F10 (Cmd+F10 on macOS) one cycle back.
- **Continue:** F5 runs to the next cycle where a breakpoint holds; Ctrl+F6 (Cmd+F6) runs back to the previous one.
  With no breakpoint enabled, F5 plays instead (from the first cycle when the marker is on the last one), and Ctrl+F6
  says "No breakpoint is enabled".
- **First / last cycle:** Ctrl+Shift+F6 / Ctrl+F11 (Cmd+Shift+F6 / Cmd+F11).
- **Play:** Ctrl+F7 (Cmd+F7), or Play in the debug toolbar, moves the marker a cycle at a time and stops at the next
  breakpoint hit. Ctrl+F8 / Ctrl+Shift+F8 play faster / slower; the launch option `rate` sets cycles per second.
- **Clock:** a cycle is a rising edge of the clock. The session picks one under the top scopes (clk, clock, clk_i, …);
  right-click a 1-bit row and choose **Use Selected Signal as Clock** to use another; **Use Automatic Clock** (command
  palette) goes back.

## Breakpoints

- **On a signal:** right-click a row and choose **Break When Changes**, **Break When Equals…** or **Break When Text
  Matches…** (also in the command palette). Text Matches looks at the row's text in its current value format: an
  enum row shown in hexadecimal matches its hex value, not the member name; enum names on rows need slang-server (see
  the README).
- **By name:** in the Breakpoints view, add a function breakpoint: `top.sig` (any change), `top.sig == value`, or
  `top.sig ~ /regex/ format`.
- **On a source line:** F9 on a line of the design. It holds in the cycles where the signals that line assigns
  change, in the instance the session is on. Alt+F7 sets it for any instance of the module; **Choose Instance for
  Module…** (editor right-click) picks the instance. Source-line breakpoints need the design.
- **Condition:** edit any breakpoint and give a SystemVerilog expression, such as `cnt == 8'hff && valid`; it
  breaks only in cycles where the expression is true.
- **On a Locals variable:** right-click it and choose **Break on Value Change**.

A search that takes more than 2 s shows "Searching for … at *time* of *end*" in the status bar; Pause stops it.
Continue right after adding a breakpoint waits until the breakpoint is resolved ("Resolving breakpoints…"), and
stops with a message if it isn't resolved within 10 s.

## Values

- **Locals:** the signals of the instance the session is on (the stopped instance, or the one under the editor
  cursor), with its sub-scopes to expand.
- **Watches and Evaluate:** SystemVerilog expressions over the dump at the current cycle (4-state; sized and unsized
  numbers, concatenation, replication, the ternary operator), in the Watch view, the Debug Console and hovers.
  **Evaluate Expression…** (command palette) and **Evaluate at Cycle…** (editor right-click) ask for one directly.
- **In the editor:** the stopped line's values appear as quiet text after it (a → b where they changed this cycle).
  Margin bars mark the lines that drove a change; hover one to see what changed. Set
  `vaporview.debug.inlineValues` to `all` for every visible line, or `off`.
- A signal the dump has no value for shows "no value" with the reason, never x, in Locals, watches, conditions and
  the editor.

## Launch options

A `launch.json` configuration of type `vaporview-waveform` (request `attach`) takes:

| Option | Meaning |
|---|---|
| `waveform` | the dump to debug (default: the active viewer) |
| `clock` | the clock's dump path, such as `top.clk` (default: chosen automatically) |
| `instance` | the instance Locals shows at start, such as `top.u0` |
| `lineBreakpointInstances` | `this` (default): line breakpoints hold in the session's instance; `any`: in any instance |
| `rate` | cycles per second for play (default 10) |

# Requirements

This extension requires VScode 1.102.0 or later

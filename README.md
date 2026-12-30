# Trapdoor

Trapdoor is a classic Mac remote-control agent. A host on the network sends text commands. The Mac runs them with the Toolbox and returns text or a screenshot. Milestone M1 is an application (`APPL`, creator `TrDr`). The session and command core do not own the window, so a later INIT (M2) can call the same core.

Licence: MIT. The implementation is clean-room. MiniVNC is GPL-3.0 and was not copied.

## Wire protocol (TD1)

Lines end in CR. LF is accepted. Text is MacRoman. A request is:

```
TD1 <seq> <command> [arg ...]\r
[KEY value\r ...]
LEN <n>\r
<n raw bytes>
.\r
```

`LEN` is optional. Args are space-separated. Quote with `"..."` and escape `"` and `\` as `\"` and `\\`. HFS paths contain colons, so quote them. `seq` is chosen by the client and echoed.

A reply is:

```
TD1 <seq> OK|ERR <code> [text]\r
KEY value\r ...
LEN <n>\r
<n raw bytes>
.\r
```

The first line after connect must be `TD1 0 HELLO <token>`. A wrong or missing token closes the connection. The agent answers `TD1 0 OK` plus capability keys, then `.`.

Toolbox errors are the OSErr (for example `-43` file not found). Agent codes:

| Code | Meaning |
| --- | --- |
| 1001 | bad syntax |
| 1002 | unknown command |
| 1003 | not allowed |
| 1004 | busy |
| 1005 | authentication required |
| 1006 | too big |
| 1007 | timeout |
| 1008 | not on this system |

Headers are at most 1 KB, not counting a `LEN` body.

## Commands

`ping`, `caps`, `about`, `status`, `ls`, `vols`, `launch`, `apps`, `front`, `windows`, `front_window`, `click`, `move`, `key`, `type`, `screenshot`, `screen_sig`, `wait_for_screen_change`, `bye`.

`launch` uses `LaunchApplication` and needs a file path (`"HD:Text:SimpleText"`). `click x y` takes an optional repeat count. `key` takes a name (`return`, `left`, `a`, `shift`). `type` takes quoted text. `bye` closes this connection. In reverse mode the agent dials again.

`screenshot` with no arguments grabs the whole screen. `screenshot x y w h` grabs that rectangle in full-resolution coordinates. Keys, from `KEY=value` on the host or from TD1 key lines:

| Key | Meaning |
| --- | --- |
| `FMT raw` | Unpacked rows. The default is PackBits, one packet stream per row. |
| `STEP 2` or `STEP 4` | Downscale by that many source pixels on both axes. |
| `MAXW n` | Same idea, with the interval raised so the result is at most `n` pixels wide (`n` is 1..4096). No upscale. A 333-pixel width capped at 120 uses step 3 and comes back 111 wide. |
| `MONO 1` | 1-bit black and white. |
| `INDEXED 1` | Indexed colour with the colour table. This is already the body for a 1, 2, 4, or 8-bit screen. |

`STEP` and `MAXW` combine: the interval is the larger of the two. `MONO 1` and `INDEXED 1` together are a syntax error. Step 1 copies pixels. A larger step takes each `STEP` by `STEP` block. On a 1-bit screen, and for `MONO`, the output pixel is black when the share of black in the block is darker than that cell of a 4×4 Bayer pattern, so a checker stays gray instead of turning solid. Indexed colour snaps to the nearest colour that appears in the block. 16-bit and 32-bit pixels are the average of the block. If the block does not fit in the scratch row, that row falls back to one source pixel at `X + i * STEP`.

The body starts with the colour table (`CLUT` entries of three big-endian 16-bit channels) and then the pixels. Reply keys `W`, `H`, `DEPTH`, `ROW`, and `FMT` describe that body, not the screen before sampling. Also sent: `X`, `Y`, `STEP` (the interval actually used), `MONO`, `INDEXED`, `SRCW`, `SRCH`, and `MAXW` when a cap was asked for. 1-bit index 0 is white when the screen has no table. `MONO` uses that same convention and sends a two-entry table, white then black. A pixel is black when `30*R + 59*G + 11*B` is below half scale, so pure red and pure blue become black and pure green and white stay white.

`INDEXED 1` on a 1, 2, 4, or 8-bit screen keeps the colour table. On a 16-bit or 32-bit screen it does not build a palette: the pixels stay direct, `CLUT` is 0, and `INDEXED` is 0. `MONO 1` still reduces those screens to 1-bit.

`screen_sig` takes no arguments and no image body. It mixes a grid of pixels into `SIG` (eight lowercase hex digits) and reports `W`, `H`, `DEPTH`, and `STEP`. `STEP` is a power of two chosen so the grid is at most about 8192 samples (8 on a 640×480 or 512×342 screen, 16 on 1024×768). The same grid is what `wait_for_screen_change` compares. The cursor is hidden while the grid is read, and each row is copied with interrupts masked, so repeating `screen_sig` on a still screen returns the same `SIG`. The status window is part of the screen: a new last-command line changes `SIG`. A change smaller than the stride can be missed. The signature is a point sample of that grid. The picture, for a step above 1, is the Bayer block described above.

`wait_for_screen_change` waits until that signature differs, or until the timeout. Forms:

```
wait_for_screen_change
wait_for_screen_change 5
wait_for_screen_change 5 56c61765
wait_for_screen_change TIMEOUT=5 SIG=56c61765
```

The timeout is seconds, default 5, and values above 60 are capped at 60. Zero compares once and does not wait. Without `SIG`, the first sample is the baseline. The reply is `OK` with `CHANGED 1` or `CHANGED 0`, the new `SIG`, and `W`, `H`, `DEPTH`, `STEP`, `TIMEOUT`. Between samples the agent calls `td_app_yield`, so MacTCP is polled and queued input is delivered. The host `--timeout` has to be longer than this wait.

`windows` lists visible windows. Each body line is the owning application, a tab, the window title, a tab, and the global structure bounds `left top right bottom`. Those bounds include the title bar. An empty title is `?`. A tab or a line break inside a name is written as a space. Keys are `COUNT`, `SCOPE`, and `FRONT`. `SCOPE` is `all` when every running application was sampled, and `front` when only the front application could be read. `PARTIAL 1` means a process was skipped. `TRUNC 1` means the list stopped at 32 windows. On System 6 the single application's windows are `SCOPE all`.

`front_window` names the front process in the text line. Keys are `APP`, `TITLE`, `LEFT`, `TOP`, `RIGHT`, and `BOTTOM` for that process's front visible window. If it has none, the keys are `APP` and `NONE 1`.

`front` and `apps` read the front process again after a click or a key. If the switch has not happened yet, they wait until it has, or until the input queue has been empty for a short time, and they stop within about a second and a half.

## Transports

Both modes speak the same protocol. The host sends `HELLO` first.

Listen mode is a MacTCP passive open on port 7177. Reverse mode dials out. Reverse is the default, because Snow's NAT only allows outbound connections: the guest reaches the host's `127.0.0.1` by connecting to `10.0.0.1`.

Defaults, from `'STR#'` resource 128:

| String | Meaning | Default |
| --- | --- | --- |
| 1 | token | `trapdoor` |
| 2 | listen port | `7177` |
| 3 | reverse host | `10.0.0.1` |
| 4 | reverse port | `7177` |

An empty reverse host turns reverse off and the app listens instead. Change the strings in `src/Trapdoor.r` and rebuild (see Build). While a reverse connection is up, the listen socket is not open. After a drop, reverse mode waits about three seconds and dials again.

MacTCP calls are asynchronous and polled from the event loop. No completion routine is installed. If the `.IPP` driver is missing, the status window says so and the app keeps running.

## App

The status window shows MacTCP, mode, connection state, peer, local address, and the last command. `status` returns the same text. The app uses `WaitNextEvent`, accepts suspend and resume, and keeps serving in the background, which is what happens when it is launched from Startup Items and the Finder comes forward.

When Gestalt says the Cursor Device Manager is present, `click` and `move` use it (`CrsrDevMoveTo`, `CrsrDevButtonDown`, `CrsrDevButtonUp`). The button comes up from a Time Manager task, so the click is a real device event. A click on another application's window reaches that application while Trapdoor is front. A click on Trapdoor's own window still reaches Trapdoor. The manager is not on System 6. If Gestalt says it is present but no device can be opened, `click` and `move` fall back to the filter below. An error from the manager after the device is open is returned as that error.

Systems without the manager keep a `jGNEFilter` in the system heap. A click or a key is copied over a null event when the process inside `GetNextEvent` is the front process. The filter decides that from a visible hilited window, or from the front process name, or from Trapdoor's `A5` when Trapdoor is front. The Process Manager then brings forward the application that owns the window under the point. A cursor move is copied for whichever process is inside `GetNextEvent`. An event still queued after about two seconds is dropped, and the reply is `1007` with text `dropped`. The filter does not call the Process Manager. It is 68000 code. On a System 7.5 PowerPC it runs through the 68k emulator, which is how `GetNextEvent` is entered on that system. It is not a PowerPC universal procedure pointer.

On the filter path, cursor position is written to `MouseTemp`, `RawMouse`, `Mouse`, `CrsrNew`, and `CrsrCouple`. The mouse button low-memory byte is left up so a click is not treated as a drag. Keys update the keymap when the event is delivered.

## Host client

`host/trapdoor_client.py` is Python 3 and uses only the standard library.

Wait for the Mac to dial out, then take a screenshot:

```
python3 host/trapdoor_client.py --listen 7177 screenshot screen.png
```

Connect to an agent that is listening:

```
python3 host/trapdoor_client.py --connect 192.168.1.20:7177 status vols
```

Other flags: `--token`, `--timeout`, `--log replies.txt`, `--script commands.txt`, `--no-bye`. A script file is raw MacRoman. Blank lines and lines starting with `#` are skipped. A trailing `*.png` on `screenshot` is the local output path and is not sent on the wire. `KEY=value` tokens become key lines, for example `screenshot FMT=raw STEP=2 MAXW=320 MONO=1 shot.png` or `wait_for_screen_change TIMEOUT=5 SIG=56c61765`. The client decodes `MONO` and `INDEXED` from the reported `DEPTH` and colour table. `STEP` is not applied a second time.

Paths are MacRoman. A Unicode character below 256 that MacRoman cannot encode is sent as that byte, so U+0083 is the byte `0x83`. On the System 7.5.5 test disk, the SimpleText folder name ends in byte `0x7F`, not `0x83`:

```
HD:Text/Doc Readers<0x7F>:SimpleText v1.1.1
```

Put the path in a `--script` file as raw MacRoman. A shell single-quoted `\u007f` is six characters, not that byte.

## Build

`make test` does not need Retro68. `make 68k` and `make ppc` need a Retro68 toolchain and nilLib (TD1 framing, PackBits, and the MacTCP listen/reverse helper). Both paths are overridable. Nothing in the build requires a particular absolute directory.

```
make test
make 68k RETRO68=/path/to/Retro68-build/toolchain NILLIB=/path/to/nillib
make ppc RETRO68=/path/to/Retro68-build/toolchain NILLIB=/path/to/nillib
```

That writes `dist/Trapdoor-68k.bin`, `dist/Trapdoor-68k.dsk`, `dist/Trapdoor-PPC.bin`, and `dist/Trapdoor-PPC.dsk`. The `.bin` files are MacBinary.

Reverse host, listen port, and token live in `src/Trapdoor.r` as `'STR#'` 128. Edit that file and rebuild. An empty third string selects listen mode. No ResEdit step is required.

## Testing in Snow

Snow can boot a System 7.5.5 disk headless. `host/snow-startup-image.sh` copies a master image and puts the MacBinary agent in the System Folder's Startup Items, so Trapdoor launches without Finder clicks. It needs hfsutils (`hmount`, `hcopy`, and the rest) on `PATH`. The fifth argument is the system-folder name and defaults to `System 7.5.5 (min)`.

```
host/snow-startup-image.sh MASTER.dsk dist/Trapdoor-68k.bin /tmp/trapdoor-test.dsk
```

Give Snow that writable image and SCSI Ethernet NAT. `--scsi-ethernet 3` selects the NIC used for this test. The guest reaches the host's loopback by connecting to `10.0.0.1`. Start the host client first:

```
python3 host/trapdoor_client.py --listen 7177 status
```

Reverse mode is the default: `'STR#'` 128 string 3 is `10.0.0.1` and string 4 is `7177`. To point reverse at another host, change string 3 in `src/Trapdoor.r` and rebuild. To switch to listen mode, set string 3 to `""` and rebuild. The app then passive-opens string 2 (default `7177`). The host connects with `--connect <guest>:7177`. Listen mode has not been verified on a real network.

An earlier 68k build was exercised on Snow's Mac IIx (640x480, 1-bit, 8 MB): HELLO, status, ping, ls, vols, and launching SimpleText. Use the `0x7F` folder byte shown above. The Sprout round-1 changes were run in Snow on a Mac IIx with System 7.5.5 (r1f, 30 Dec 2026): `front_window` works, `windows` lists other applications, a click on the desktop while Trapdoor is front brings the Finder forward, a click on the Trapdoor window brings Trapdoor forward, and `type` reaches SimpleText while it is front (r1g). `front` can still name the previous application right after a click, and `windows` can still credit one application with another application window. The Sprout round-2 screenshot modes were run in Snow on the same machine (r2a, r2c, 30 Dec 2026): `STEP=2`, `STEP=4`, `MAXW=160`, `MONO=1`, `INDEXED=1` and a rectangle with `STEP=2` returned the expected sizes and decoded to PNG, and `STEP=3` returned 1001. After the round-2b fix, repeated `screen_sig` calls on a still screen agree and `wait_for_screen_change` returns `CHANGED 0` when nothing changes and `CHANGED 1` after SimpleText launches. A blinking text caret is a real screen change, so a wait can return `CHANGED 1` while a document window is idle. `MONO=1` replies in about 2 seconds.

## Limits

- A full 16-bit or 32-bit screen can exceed the 400000-byte capture buffer and returns 1006. Pass a smaller rectangle, or `STEP` or `MAXW`. Capture still keeps one output row, not a second framebuffer.
- `screen_sig` and `wait_for_screen_change` sample a coarse grid. A one-pixel edit, or a blink smaller than `STEP`, can leave `SIG` unchanged. The cursor is hidden for the sample and does not change `SIG`. A still screen is stable. Text in the Trapdoor status window is a real change. `INDEXED` does not quantize 16-bit or 32-bit screens.
- Sampling another application's windows waits until that application is the current one, copies the window list from a Time Manager task, and gives up after a bounded wait. `SCOPE front` means only the front application was read. A sample is kept only when every window record is in the current application heap or the system heap, so a half-switched process is not labeled with another application's windows. Menus are not listed.
- On a 24-bit machine, screenshot calls `SwapMMUMode` around the pixel copy so a slot-space frame buffer is readable. Addresses are not stripped to 24 bits.
- Without the Cursor Device Manager, a click or a key is delivered to the front process inside `GetNextEvent`. The Process Manager brings forward the application that owns the window under the point. An event still queued after about two seconds is dropped (`1007`, text `dropped`, key `DROPPED`). There is no drag gesture.
- The `jGNEFilter` block is left in the system heap on quit (a few hundred bytes until restart).
- If a future PowerPC system calls `jGNEFilter` with native code, this 68000 filter will not run. System 7.5 does not do that.
- M2, the INIT form, is not built.
- Listen mode has not been verified on a real network.

## Credits

Trapdoor uses [Retro68](https://github.com/autc04/Retro68) and nilLib's TD1, PackBits, MacTCP, and screen-sample modules. The front-window sample, the Cursor Device clicks, and the screenshot step, mono cut, and screen signature are adapted from Sprout. See `THIRD-PARTY`. MacTCP structure layouts follow Apple's public interfaces.

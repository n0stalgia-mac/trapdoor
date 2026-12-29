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

`ping`, `caps`, `about`, `status`, `ls`, `vols`, `launch`, `apps`, `front`, `windows`, `click`, `move`, `key`, `type`, `screenshot`, `bye`.

`launch` uses `LaunchApplication` and needs a file path (`"HD:Text:SimpleText"`). `click x y` takes an optional repeat count. `key` takes a name (`return`, `left`, `a`, `shift`). `type` takes quoted text. `screenshot` with no arguments grabs the whole screen. `screenshot x y w h` grabs that rectangle. A `FMT raw` key asks for unpacked rows; the default is PackBits, one packet stream per row. The body starts with the colour table (`CLUT` entries of three big-endian 16-bit channels) and then the pixels. 1-bit index 0 is white when the screen has no table. `bye` closes this connection. In reverse mode the agent dials again.

`windows` lists visible windows of this process only. System 7 keeps a separate window list per process.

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

Mouse and key commands are posted into a small queue and delivered by a `jGNEFilter` in the system heap. The filter copies one queued event over a null event when `CurrentA5` is not Trapdoor's. With Trapdoor in the background, the process inside `GetNextEvent` is the front application, so the click or key reaches that application. Clicks are not delivered while Trapdoor itself is front. The filter does not call the Process Manager. It is 68000 code. On a System 7.5 PowerPC it runs through the 68k emulator, which is how `GetNextEvent` is entered on that system. It is not a PowerPC universal procedure pointer.

Cursor position is written to `MouseTemp`, `RawMouse`, `Mouse`, `CrsrNew`, and `CrsrCouple`. The mouse button low-memory byte is left up so a click is not treated as a drag. Keys update the keymap when the event is delivered.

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

Other flags: `--token`, `--timeout`, `--log replies.txt`, `--script commands.txt`, `--no-bye`. A script file is raw MacRoman. Blank lines and lines starting with `#` are skipped. A trailing `*.png` on `screenshot` is the local output path and is not sent on the wire. `KEY=value` tokens become key lines, for example `screenshot FMT=raw shot.png`.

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

An earlier 68k build was exercised on Snow's Mac IIx (640x480, 1-bit, 8 MB): HELLO, status, ping, ls, vols, and launching SimpleText. Use the `0x7F` folder byte shown above. The click, screenshot, and `front`/`apps` changes in this tree have not been run in the emulator.

## Limits

- A full 16-bit or 32-bit screen can exceed the 400000-byte capture buffer and returns 1006. Pass a smaller rectangle.
- `windows` does not see other applications' windows.
- On a 24-bit machine, screenshot calls `SwapMMUMode` around the pixel copy so a slot-space frame buffer is readable. Addresses are not stripped to 24 bits.
- A click is delivered only while some other application is inside `GetNextEvent`. It is not delivered when Trapdoor is the front process.
- The `jGNEFilter` block is left in the system heap on quit (a few hundred bytes until restart).
- If a future PowerPC system calls `jGNEFilter` with native code, this 68000 filter will not run. System 7.5 does not do that.
- M2, the INIT form, is not built.
- Listen mode has not been verified on a real network.

## Credits

Trapdoor uses [Retro68](https://github.com/autc04/Retro68) and nilLib's TD1, PackBits, and MacTCP modules. MacTCP structure layouts follow Apple's public interfaces.

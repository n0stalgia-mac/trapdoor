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

`ping`, `caps`, `about`, `status`, `get_status`, `get_system_info`, `get_network_info`, `list_extensions`, `list_control_panels`, `list_fonts`, `get_application_info`, `ls`, `vols`, `get_file_info`, `download_file`, `upload_file`, `create_folder`, `copy_file`, `delete_file`, `read_text`, `write_text`, `search_files`, `rename_file`, `move_file`, `list_resources`, `get_resource`, `launch`, `apps`, `activate_app`, `open_document`, `quit_app`, `send_appleevent`, `execute_applescript`, `front`, `windows`, `front_window`, `front_state`, `menus`, `menu_items`, `get_menu_state`, `menu_select`, `dialog_text`, `controls`, `click_control`, `click`, `move`, `mouse_drag`, `key`, `type`, `type_text`, `get_clipboard`, `set_clipboard`, `screenshot`, `screen_sig`, `wait_for_screen_change`, `wait_for_dialog`, `wait_for_process`, `wait_for_window`, `bye`.

`launch` uses `LaunchApplication` and needs a file path (`"HD:Text:SimpleText"`). `click x y` takes an optional repeat count. `key` takes a name (`return`, `left`, `a`, `shift`) and optional modifier words after it. `type` and `type_text` take quoted text. `bye` closes this connection. In reverse mode the agent dials again.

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
wait_for_screen_change TIMEOUT=5 NOISE=0
```

The timeout is seconds, default 5, and values above 60 are capped at 60. Zero compares once and does not wait. Without `SIG`, the first sample is the baseline. `NOISE` is `1` or `0`, default `1`. `NOISE 1` ignores a difference that fits in a 16-by-32 source-pixel box, which is a blinking text caret or the mouse cursor, until that small signature holds still for one caret period (`CaretTime`, clamped to 8..90 ticks, or 30 when the low-memory value is below 8). A typed character is that small, so it is reported after one caret period rather than on the next sample. A window, dialog, or menu is larger and is reported on the sample that shows it. `NOISE 0` reports the first hash change. The reply is `OK` with `CHANGED 1` or `CHANGED 0`, the new `SIG`, and `W`, `H`, `DEPTH`, `STEP`, `TIMEOUT`, `NOISE`. Between samples the agent calls `td_app_yield`, so MacTCP is polled and queued input is delivered. The host `--timeout` has to be longer than this wait.

`windows` lists visible windows. Each body line is the owning application, a tab, the window title, a tab, and the global structure bounds `left top right bottom`. Those bounds include the title bar. A window with no title, including an alert, has an empty title field. A title handle that is not text is reported empty. A tab or a line break inside a name is written as a space. An unknown application name is still `?`. Keys are `COUNT`, `SCOPE`, and `FRONT`. `SCOPE` is `all` when every running application was sampled, and `front` when only the front application could be read. `PARTIAL 1` means a process was skipped. `TRUNC 1` means the list stopped at 32 windows. On System 6 the single application's windows are `SCOPE all`.

`front_window` names the front process in the text line. Keys are `APP`, `TITLE`, `LEFT`, `TOP`, `RIGHT`, and `BOTTOM` for that process's front visible window. If it has none, the keys are `APP` and `NONE 1`.

`front`, `apps`, and `front_state` read the front process again after a click or a key. A cursor click waits inside the click: it wakes the previous process, and if the point is in Trapdoor's window and the front process has not changed after about a third of a second, Trapdoor brings itself forward so `GetFrontProcess` agrees. A posted key settles once its input queue has been empty for about a second. The wait stops within about two seconds. If Trapdoor's window is hilited and Trapdoor was not already front, the reply names Trapdoor and calls `SetFrontProcess` so the next sample agrees.

`front_state` takes no arguments. The text line is the front application. Keys: `APP`, and `NONE 1` when it has no visible window. Otherwise `TITLE`, `LEFT`, `TOP`, `RIGHT`, `BOTTOM` (structure bounds, title bar included), `KIND` (`windowKind`; `2` is a dialog or an alert), `DIALOG` (`1` when `KIND` is 2), `ALERT` (`1` if that dialog's item list contains an icon, `0` if the list was read and has none, `-1` if it could not be read), `MODAL` (`1` or `0`), and `VARIANT`. On a 24-bit system `VARIANT` is the high nibble of `windowDefProc` when that nibble is non-zero, otherwise the low 4 bits. `dBoxProc` (`1`), `movableDBoxProc` (`5`), an alert (`7`), and a movable alert (`9`) are modal. Any other known variant is `0`, including a window that is not a dialog. On a 32-bit system `VARIANT` is `-1`. `MODAL` is then `1` when the dialog's item list has an icon. Otherwise a title bar of about 20 pixels with no close box is modal, a title bar with a close box is not, a plain box or a drop shadow is not, and a frame on every side is modal. Unreadable regions are `0`.

`menus` takes no arguments. Each body line is menu id, tab, title, tab, enabled (`1` or `0`). The Apple menu title (character `0x14`) is written `Apple`. Keys: `COUNT`, `APP`, `TRUNC` (`1` if the bar was longer than 16 menus).

`menu_items` takes a menu id or a title. Further words are joined, so `menu_items Save As` is one title. An all-digit argument is the menu id when that id is on the bar. Each body line is index, tab, text, tab, enabled, tab, mark, tab, command-key equivalent, tab, submenu (`1` or `0`). The mark is the character when it is printable, otherwise the decimal (`18` is the check mark). A hierarchical item has submenu `1`, an empty mark, and an empty equivalent. Keys: `COUNT`, `APP`, `MENU`, `ID`, `TRUNC`. `1001` `ambiguous` if the title matches two menus. `1008` `not found` if it matches none.

`get_menu_state` takes no positional arguments. `MENU` is a title or a decimal id. An all-digit `MENU` is the id first, then a title. `ITEM` is a title, or an index when no title matches. `ITEM` without `MENU` is `1001` `item`. Two menus with that title are `1001` `ambiguous`. None is `1008` `not found`. No sample is `1008` `no sample`.

```
get_menu_state
get_menu_state MENU=File
get_menu_state MENU=File ITEM=Quit
```

Each body line is menu id, tab, title, tab, menu enabled (`1` or `0`), tab, item index, tab, item text, tab, item enabled, tab, checked, tab, command key, CR. Checked is the check mark (`18`) and not a submenu. A command key is a byte from 32 to 126. A submenu item is not checked and has an empty command key. The Apple menu title (character `0x14`) is written `Apple`. A menu with no items is one line with item index 0. An empty item stays empty. The list stops at about 40 lines. Keys: `COUNT`, `APP`, `TRUNC`. When one menu was requested and found, also `MENU` and `ID`.

`menu_select <menu> <item>` chooses an item in the front application. The first word is the menu (id or title). The remaining words are the item title, or an all-digit token is the item index when no title matches. A command-key equivalent is posted with the command modifier (`VIA key`), without shift for a letter. Otherwise the button is held down on the menu title and released on the item (`VIA mouse`). That path posts the gesture; it does not report whether the application ran the item. `1003` `disabled` if the menu or the item is disabled. `1008` `submenu` for a hierarchical item. `1008` `no shortcut` when there is no equivalent and the menu geometry could not be read. `1007` `dropped` if the event was not delivered.

`dialog_text` takes no arguments. It reads the front window when that window is a dialog or an alert (`windowKind` 2). Each body line is the dialog item number, tab, kind (`static`, `button`, `checkbox`, or `radio`), tab, enabled, tab, text, tab, and global bounds `left top right bottom`. `^0` through `^3` in static text are replaced from ParamText. Edit text is not read. Keys: `COUNT`, `APP`, `TITLE`, `TRUNC`. `1008` `no dialog` when the front window is not a dialog or an alert.

`controls` with no arguments lists the front window. `controls <title>` lists that window of the front application; further words are joined. Each body line is a 1-based index in this list (not the dialog item number), tab, title, tab, type (`button`, `checkbox`, `radio`, `scroll`, or `control`), tab, value, tab, enabled, tab, and global bounds. `scroll` is an empty title whose maximum and minimum differ by more than 1. On a 32-bit system the control variant is not in the defproc handle, so a control is `button`, `checkbox`, or `radio` only when it came from a dialog item, and otherwise `control` unless the scroll test matches. Keys: `COUNT`, `APP`, `TITLE`, `TRUNC`. `1008` `no window` when the named window is not visible.

`click_control <label>` clicks the centre of a control through the same path as `click`. The label is case-insensitive. Further words are joined. An all-digit token is the `controls` index when no title matches. `1001` `ambiguous`, `1003` `disabled`, `1008` `not found`.

`mouse_drag x1 y1 x2 y2 [steps]` presses at `(x1, y1)`, moves to `(x2, y2)` in `steps` segments with the button held, and releases. `steps` defaults to 12 and must be from 1 to 32. The last segment lands on the end point. Coordinates are global QuickDraw points, the same as `click`.

```
mouse_drag 20 40 200 40
mouse_drag 20 40 200 40 8
```

When the Cursor Device Manager is present the reply key `VIA` is `crsr`. The button goes down at the start, the first move is about 48 ms later, and each further move is about 16 ms. The button comes up from a Time Manager task. If Gestalt says the manager is present but no device can be opened, the filter path below is used. An error after the device is open is returned as that error.

Without the manager, `VIA` is `filter`. The mouse-down is posted with the hold bit (`TD_HOLD`). The timer is told to go before that delivery is waited on. TextEdit tracks inside the mouse-down and does not yield, so a move that starts only after the wait returns is never seen. On 68k, `Button`, `StillDown`, `WaitMouseUp`, and `GetMouse` are patched for the gesture. The application sees the button held and the pointer on the segment the timer last wrote. The button traps write the toolbox Boolean `$0100` at `4(SP)`. TextEdit tests that word after `_WaitMouseUp`, so a result left only in D0 is read as button-up and the drag ends as a click. `GetMouse` stores the global point and jumps to the original trap, which still runs `GlobalToLocal`. The timer does not leave `MBState` down while those patches are in: on an ADB Mac the driver treats that as a real release and posts mouse-up. It holds the start for about 48 ms after go, moves one segment every 8 ms, holds the end for about 32 ms, then the patches call through and the button reads as up. A mouse-up is posted at the end point. The patches come off when the gesture ends, on quit, and if the post fails. `STEPS` is the count used. The reply means the gesture was posted. `1007` `dropped` if the mouse-down or mouse-up is not delivered, or if the timer does not finish.

`key <name> [CMD|SHIFT|OPT|CTRL|CAPS ...]` posts a key-down and a key-up. The name is unchanged: `key a`, `key left`, `key shift`, `key return`. Words after the name are modifiers. `CMD` and `command`, `SHIFT`, `OPT` and `option`, `CTRL` and `control`, and `CAPS` and `capslock` are accepted in either case.

```
key a
key a CMD
key left SHIFT
key s CMD SHIFT OPT CTRL
```

`SHIFT` changes an unshifted US letter or symbol, so `key a SHIFT` is `A` and `key 1 SHIFT` is `!`. `key A` is still `A` with shift. `CMD`, `OPT`, `CTRL`, and `CAPS` set that bit and leave the character alone, so `key s CMD` is `s` with the command bit. The bits are on the event. The keymap bit is set for the named key when the event is delivered, not for the modifier keys. Option characters are not translated through the KCHR. `key shift` still presses the shift key itself.

`type` and `type_text` are the same command. The first argument is the text, quoted on the wire when it contains a space. Further words are the same modifiers, applied to every character.

```
type "Hello"
type_text "Hello"
type_text "ab" SHIFT
type "s" CMD
```

At most 100 characters. A character that is not on the US keyboard is `1008`. An empty string posts nothing and replies `OK`.

`get_clipboard` takes no arguments. It returns the TEXT desk scrap. The body is the MacRoman bytes. Keys are `BYTES` (the byte count), `TYPE` (`TEXT` when a TEXT entry exists, including a zero-length one, otherwise `NONE`), and `WHERE`. `LEN` is only the body marker. A reply does not use it as a key.

`WHERE` comes from `InfoScrap`: `mem` when `scrapState` is positive (the scrap is in memory), `file` when it is zero (the scrap is in the Clipboard file), and `none` when it is negative (nothing is loaded). A file scrap is read with `LoadScrap` and then `GetScrap`. An empty scrap, a scrap with no TEXT, or a missing Clipboard file is `OK` with `BYTES 0`, `TYPE NONE`, and no body, so there is no `LEN` line. Other scrap types are ignored. TEXT longer than 16383 bytes is `1006` and is not copied.

On System 7 and later, Trapdoor brings itself forward first, so the front application is suspended and can write its private scrap into the desk scrap, then Trapdoor switches back. That is two short waits. If the switch does not finish, the reply is `1008` `no sync` and the previous application is brought forward again when it can be. System 6 has one application, so there is no switch. The same Scrap Manager traps are used on both.

`set_clipboard <text>` replaces the desk scrap. The text is one argument, quoted the same way as `type`.

```
set_clipboard "Hello"
set_clipboard ""
```

`ZeroScrap` clears the scrap. A non-empty argument is then `PutScrap` of type TEXT. The reply keys are `BYTES` and `TYPE` (`TEXT`, or `NONE` when the argument is empty). There is no body, so there is no `LEN` line. The argument is at most 255 MacRoman bytes, which is one TD1 argument, and it cannot contain a NUL. On System 7 and later the same front-application switch as `get_clipboard` runs, so the application that comes forward again can see the new scrap count. If `PutScrap` fails, the scrap has already been cleared.

`wait_for_dialog` waits, yielding through `td_app_yield`, until the front window is a dialog or an alert. Forms:

```
wait_for_dialog
wait_for_dialog 5
wait_for_dialog TIMEOUT=5
```

The timeout is seconds, default 5, capped at 60. Zero polls once. The reply is `OK` with `FOUND` and `CHANGED` set to the same `1` or `0`, plus `TIMEOUT`. When one is found, also `APP`, `TITLE`, and `KIND`.

`activate_app`, `open_document`, `quit_app`, `send_appleevent`, and `wait_for_process` need the Process Manager. On System 6 they return `1008` `no process` and do not call that trap. `open_document` and `quit_app` and `send_appleevent` also need the Apple Event Manager (`1008` `no events`). `execute_applescript` needs it too, and also the Component Manager and the AppleScript component (`1008` `no components`, `1008` `no applescript`). `wait_for_window` works on System 6: there is one application, and both scopes read it.

`activate_app <name>` brings a running application to the front with `SetFrontProcess`. Further words are joined, so `activate_app Simple Text` is one name. The name is at most 31 characters. A longer name, or no name, is `1001`. The name is matched as described below. If that process is already front, the reply is immediate. Otherwise the agent waits until `GetFrontProcess` names it, or about 120 ticks, or 80 yields, whichever comes first. The reply is `OK` with `APP` set to the process name the system reports. `1008` `no sync` if it does not become front. Not running is `-600` `not running`. A `SetFrontProcess` error is that OSErr.

```
activate_app SimpleText
activate_app Simple Text
```

`activate_app`, `quit_app`, `wait_for_process`, and `send_appleevent` by name share one match. The process name is the name `apps` reports. Comparison is case-insensitive. An exact process name wins, and the first exact name is kept. Otherwise a process matches when the query is a prefix of its process name, so `SimpleText` matches `SimpleText v1.1.1`. When the application file name differs from the process name, the query may also equal that file name or be a prefix of it. One such process is accepted. Two or more is `1001` `ambiguous`. The walk stops at 64 processes. `APP` is the process name from that walk. A signature lookup is exact and is a separate path.

`open_document <document path> [application path]` opens one file. One argument, or two. Quote a path that contains a space. The words are not joined. A directory is `-43`. A missing file is the OSErr from the path walk.

```
open_document "HD:Documents:Read Me"
open_document "HD:Documents:Read Me" "HD:Applications:SimpleText"
```

With no application path, the document is sent to the Finder (`odoc` Apple event): signature `MACS`, or else the process named Finder. `VIA` is `event`. `APP` is that process name. If the Finder is not running, the reply is `1008` `no finder`.

With an application path, the file must be type `APPL` or the reply is `-50` `not app`. If that application is already running (same file, or the same creator and file name), it receives `odoc` and `VIA` is `event`. Otherwise the application is launched with the document and `VIA` is `launch`. `APP` is then the application file name. If launch fails and the returned process is that application, the document is sent with `odoc` and the launch error is dropped. `APP` is the process name in that case. The reply does not wait for a window. An alias file is opened as itself. The Alias Manager is required to name the document (`1008` `no alias`). A launch parameter block over 4 KiB is `1006`.

`quit_app <name>` sends the Finder quit event (`aevt` / `quit`) to a running application. The name is joined and matched the same way as `activate_app`, at most 31 characters. `OK` means the event was sent. It does not mean the process has exited. A save dialog can stay up. `APP` is the process name. Not running is `-600` `not running`. An ambiguous name is `1001` `ambiguous`.

```
quit_app SimpleText
```

`send_appleevent <class> <id> <name>` sends an Apple event with no direct object. `class` and `id` are four-character codes. The rest of the line is the process name, joined, at most 31 characters, and matched the same way as `activate_app`. `send_appleevent <class> <id> SIG=<four characters>` targets the creator signature. A signature is exact. A name and `SIG` together are `1001`. A code that is not exactly four bytes is `1001`. The reply keys are `CLASS`, `ID`, and `APP` (the process name). There is no `LEN` key. `OK` means the event was accepted for delivery (`kAENoReply`). Open a document with `open_document`, not with this command. An ambiguous name is `1001` `ambiguous`.

```
send_appleevent aevt quit SimpleText
send_appleevent aevt oapp SIG=ttxt
```

`execute_applescript` runs one AppleScript when the Open Scripting Architecture is present. The source is either one quoted argument or a `LEN` body and no arguments. A key, both forms together, or any other argument count is `1001` `execute_applescript`. The argument is at most 255 bytes. A return ends the header line, so a script of more than one line is a body. The body is at most 4096 bytes. A larger body is `1006` before the command runs. An empty script, or one that is only spaces, tabs, and returns, is `1001` `empty`. A zero byte in the source is `1001` `bad`. Line feeds and CRLF in the source become returns before it is compiled.

```
execute_applescript "return 6 * 7"
```

```
execute_applescript
LEN 26
return 6 * 7
return "ok"
.
```

The second example's body is 26 bytes: `return 6 * 7`, a return, `return "ok"`, and a return. The bytes are MacRoman. The host client sends a one-line shell argument as the quoted form. An argument that contains a newline, or `execute_applescript @/path/to/file`, is sent as the body. `@` names a host file of raw bytes, which should be MacRoman. A script whose text starts with `@` has to be a body, because the client treats a leading `@` as a host path. `--script` is still a command file. A line in that file can name the source with `@`. The client joins shell words after `execute_applescript` until the next command.

A value is `OK` `execute_applescript`, `BYTES` (the display length), and `RESULT` `value`. The body is the AppleScript display text, including the quotes AppleScript puts on a string. There is no `LEN` key. A script that returns no value is `BYTES` 0 and `RESULT` `none`, with no body. A value whose display is empty is `BYTES` 0 and `RESULT` `value`.

```
TD1 n OK 0 execute_applescript
BYTES 2
RESULT value
LEN 2
42
.
```

A script error is `ERR`, the AppleScript error number, and a short message. `STAGE` is `compile`, `runtime`, or `display`. `BYTES` is the message length. The body is the message when `BYTES` is not 0. A message longer than 8192 bytes is cut to 8192, and `BYTES` is that length. The number is still the AppleScript number. Returns in the short text are spaces. The body keeps the returns. When the component returns no message, the short text is the stage and there is no body.

```
TD1 n ERR 5 user error
STAGE runtime
BYTES 10
LEN 10
user error
.
```

A display longer than 8192 bytes is `1006` `too big` with `STAGE` `display`. The script has already run. A toolbox error while building the source descriptor is that OSErr and the text `source`.

Without the Apple Event Manager the reply is `1008` `no events`. Without the Component Manager it is `1008` `no components`. When the AppleScript component cannot be opened, or `AppleScriptLib` is missing, it is `1008` `no applescript`. System 6 hits `no events` and does not call those traps. A failed open is not cached. A component that opens is kept for the life of the process. Each command disposes its script id, result id, and descriptors.

The component's active proc calls `td_app_yield` at most once per tick while the script compiles or runs, so the Mac still handles events and MacTCP. The socket is not read until the script returns. There is no timeout. A script runs to completion.

`wait_for_process <name> [seconds]` waits, yielding through `td_app_yield`, until a process with that name is running. The name is joined. It is at most 31 characters (`1001` when it is longer or empty, including when waiting until it is gone). The timeout is seconds, default 5, capped at 60. Zero polls once.

```
wait_for_process SimpleText
wait_for_process SimpleText 5
wait_for_process SimpleText TIMEOUT=5
wait_for_process SimpleText 5 GONE=1
wait_for_process "App 2" TIMEOUT=5
```

`GONE 1`, or `STATE gone`, or `STATE exited`, waits until no process still has that name. `GONE 0` and `STATE running` wait until one is running, which is the default. `GONE` and `STATE` must agree or the reply is `1001`. When `TIMEOUT` is set, a trailing number is part of the name. When it is not, and the last word is all digits, that word is the timeout. `wait_for_process App 2` is the name App and a timeout of 2 seconds. Use `TIMEOUT=` when the name itself ends with a number.

The reply is `OK` with `FOUND` (`1` when the wait succeeded, `0` on timeout), `TIMEOUT`, and `STATE` (`running` or `gone`, whichever was seen). `APP` is included when a match is running, and it is the process name `apps` reports. The name is matched the same way as `activate_app`. The walk stops at 64 processes. `gone` means none of those processes match. An ambiguous name is `1001` `ambiguous` on the first look, including a gone wait.

`wait_for_window <title> [seconds]` waits until a visible window has that title. The title is exact and case-insensitive. Further words are joined. The timeout is peeled the same way as `wait_for_process`. An empty title is `1001`. A title longer than 127 characters is `1006`. A title of `?` does not match a window whose title is empty. `windows` leaves that title empty.

```
wait_for_window untitled
wait_for_window "untitled" TIMEOUT=3 SCOPE=front
wait_for_window "Save As" 5 SCOPE=all
```

`SCOPE all` (the default) samples every running application. `SCOPE front` samples the front application only. On System 6 both read the one running application. The reply is `OK` with `FOUND`, `TIMEOUT`, and `SCOPE`. It does not send `CHANGED`. When a window is found, also `APP` (the owner, which is not always the front application), `TITLE`, `LEFT`, `TOP`, `RIGHT`, and `BOTTOM`. The first match in the sample is the one reported. When none is found and the last sample skipped a process, `PARTIAL` is `1`. A sample that cannot run is `1008` `no sample`. `SCOPE all` can take a moment, because each look walks every process.

`status` is the connection report (MacTCP, mode, peer, local address, last command). `get_status` is the machine snapshot: system version, machine type, CPU, architecture, front application, physical RAM, logical memory, free heap, temporary memory, uptime, screen size and depth, pointer, and 24-bit or 32-bit addressing. A fact that could not be read is left out, so the reply stays within 16 keys. There is no body. `about` and `caps` still report free heap as `RAM`. `get_status` and `get_system_info` report physical RAM as `RAM` and free heap as `FREE`.

`get_system_info` and `get_network_info` take no arguments and no keys. The facts are the body, one `KEY` tab `VALUE` line each. `COUNT` is the number of lines. `TRUNC` is sent only when the buffer stopped the list.

`get_system_info` reads Gestalt when that trap exists (System 6.0.4 and later). Before that it uses `SysEnvirons` and low memory, and the body includes `ENVIRONS` `1` so `MACHINE` is the `SysEnvirons` code, not a Gestalt machine id. A missing Gestalt selector is omitted. The reply is still `OK`. Fields when they can be read: `SYS`, `MACHINE`, `MODEL`, `CPU`, `CPU_CODE`, `ARCH`, `RAM`, `LOGICAL`, `FREE`, `TEMP`, `ADDR` (`24` or `32`), `ADDR_CAPABLE`, `W`, `H`, `DEPTH`, `FPU`, `FPU_CODE`, `MMU`, `MMU_CODE`, `ROM`, `VM`, `QD`, `QD_CODE`, `CLOCK`, `UPTIME`. `MODEL` is a name only for the machine ids in the Retro68 headers.

`get_network_info` reads MacTCP with `GetAddr` and does not change settings. While Trapdoor's own `.IPP` stream has an asynchronous call in flight, the address cached at open is used. On PowerPC, when Gestalt says Open Transport is present, the default interface is read through `OpenTransportLib` and `OpenTptInetLib` and those libraries are closed again. The application does not link them. Classic 68K does not call Open Transport. `OT_READ` is `no` there, and the address comes from MacTCP when `.IPP` opens.

```
get_network_info
```

Body lines, only those that were read: `MACTCP`, `OT`, `OT_LOADED`, `OT_TCP`, `OT_ATTR` (eight hex digits), `OT_READ`, `IP`, `MASK`, `BCAST`, `GATEWAY`, `DNS`, `MAC`, `MTU`, `SOURCE` (`mactcp` or `ot`), and `OT_IP` when MacTCP and Open Transport disagree. A call that succeeds with address `0.0.0.0` still reports that address.

`list_extensions` and `list_control_panels` list files in the System Folder's Extensions and Control Panels folders. No arguments. Each body line is `name`, tab, file type, tab, creator. `COUNT` is the number of lines sent. `TRUNC` is `0` or `1`. It is `1` when the buffer or a 4096-item cap stopped the walk. Directories are skipped. An empty folder is `COUNT` `0`, `TRUNC` `0`, and no body. Without the Folder Manager the reply is `1008` `no folders`. The disabled Extensions and Control Panels folders are not listed.

`list_fonts` lists font family names, one name per line, from `'FOND'` resources. `COUNT` and `TRUNC` are the same idea. A family name that repeats is listed once.

`get_application_info` takes a path or a running process name. Further words are joined, so `Simple Text` is one name. A string that contains `:` is an HFS path. Anything else is a process name (`CurApName` when there is no Process Manager).

```
get_application_info "HD:Applications:SimpleText"
get_application_info Simple Text
```

No keys and no body on the request. The reply keys are `PATH`, `TYPE`, `CREATOR`, `VERSION`, and `RUNNING` (`1` or `0`). A missing fact is left out. `VERSION` is the short string in the `'vers'` 1 resource, or `major.minor.bug` from the first two bytes when that string is missing. A path longer than 255 bytes, or one with a return in it, is the body instead of `PATH`, and `BYTES` is its length. A folder is `-50` `folder`. An unknown process name is `1008` `not found`. Two processes with that name are `1001` `ambiguous`. A path that does not resolve is that file error.

## Files

Paths are the same HFS paths `ls` walks. Quote a path that contains a space. A name is at most 31 characters. These commands send no JSON. A reply key is never named `LEN`. `LEN` is only the marker that a body follows. Counts are `BYTES`, `DATA`, `RSRC`, or `TOTAL`.

`get_file_info <path>` reports one file or folder.

```
get_file_info "HD:Folder:File"
get_file_info "HD:"
```

The reply is `OK` `get_file_info` with `TYPE`, `CREATOR`, `FLAGS`, `DATA`, `RSRC`, `CREATED`, `MODIFIED`, `FOLDER`, and `LOCKED`. `FLAGS` is the Finder flags as an unsigned number from 0 to 65535. `DATA` and `RSRC` are logical fork sizes. `CREATED` and `MODIFIED` are seconds since 1904. `FOLDER` and `LOCKED` are `1` or `0`. `LOCKED` is the file-lock bit. A folder has `DATA` 0, `RSRC` 0, and `FOLDER` 1. A directory has no type or creator, so those two keys are `????` (each zero byte is printed as `?`). A file whose type is four `?` characters, or four zero bytes, looks the same. A missing file is the OSErr from the path walk, often `-43`.

`download_file <path>` sends the file as MacBinary II: a 128-byte header, the data fork, pad to 128 bytes, the resource fork, and pad to 128 bytes. The header name is the catalog leaf. Both forks and the Finder info are in the stream. A folder is `-50` `folder`. Combined forks over 128 MiB are `1006` `too big`.

```
download_file "HD:Folder:File"
download_file "HD:Folder:File" OFFSET=0 LENGTH=4096
```

`OFFSET` defaults to 0. `LENGTH` is the chunk size, at most 4096, and defaults to the rest of the stream or 4096, whichever is smaller. `LENGTH` 0 is `1001` `length`. `OFFSET` past the end is `1001` `offset`. `OFFSET` equal to the total size returns `BYTES` 0 and `EOF` 1, with no body. The reply keys are `TOTAL` (the whole MacBinary length), `OFFSET`, `BYTES` (this chunk), and `EOF`. `LEN` then introduces `BYTES` of payload. Pad bytes in the stream are zero.

`upload_file <path>` writes a MacBinary II body. The file name is the path leaf, not the name in the header. Both forks are written. Type, creator, Finder flags, icon position, and both dates are restored. A date of 0 is written as 0, and any other date is written as that value. The resource fork matches the MacBinary bytes, including offsets `0x10` through `0xFF`. Closing a changed resource fork of at least 128 bytes makes the File Manager copy the catalog record onto offset `0x30`. Those bytes are read back before that close and written again after the file has its final name and Finder info. That repair does not change the dates. The lock is applied after the repair. A locked file cannot be renamed, and it cannot be written. The comment and the put-away field are cleared. A header with a comment, a second header, or a bad CRC is `1001` `macbinary`, and any partial upload is discarded.

```
upload_file "HD:Folder:File"
OVERWRITE 1
OFFSET 0
TOTAL 256
LEN 256
<macbinary bytes>
.
```

The body is at most 4096 bytes, the same cap as the parse buffer. An empty body is `1001` `body`. `OVERWRITE` `1` is required to replace a file. Absent or `0` returns `-48` `exists`. Any other value is `1001` `overwrite`. A folder is `-50` `folder` even with `OVERWRITE`. An alias is `1003` `alias` and is not replaced. `copy_file` and `delete_file` still treat an alias as the alias file.

`OFFSET` must be the number of bytes already accepted. `OFFSET` 0 starts over and deletes the previous temporary file. A different path with any other `OFFSET`, while an upload is open, is `1004` `busy`. A wrong offset on the open upload is `1001` `offset` and discards it. Send `TOTAL` on a chunked upload. It is the MacBinary length. If `TOTAL` is omitted, the Mac waits for the canonical length, including both pads. The host client always sends `TOTAL`.

While the upload is open the reply is `OK` `upload_file` with `OFFSET`, `TOTAL` once the header is known, and `EOF` 0. When it finishes, `EOF` is 1 and the reply also has `DATA`, `RSRC`, `TYPE`, `CREATOR`, and `FLAGS`. There is no `BYTES` key. The bytes land in a temporary file (`TDmb` and eight hex digits) in the destination directory, and that file is renamed into place only after both forks match the header. The resource-fork repair is written to the final name, after that rename. Overwrite renames the old file aside (`TDob`...), puts the new file in its place, clears the lock on the backup, and deletes the backup. `delete_file` does not clear a lock. If the new file is in place and the backup cannot be deleted, the reply is still `OK` and `LEFT` is the leftover name. If the rename into place fails and the original is put back, the reply is that rename error. If the original cannot be put back, the reply is `ERR` `rename` and `LEFT` is the backup. `bye`, a dropped connection, and a new connection delete an unfinished temporary file.

`create_folder <path>` makes one directory. The reply is `OK` `create_folder` with `FOLDER` 1. An existing name is `-48` `exists`. A path that is only a volume (`HD:` or `:`) is `1001`. A trailing colon names the same leaf.

```
create_folder "HD:Folder:New"
```

`copy_file <from> <to>` copies both forks and the Finder info. The destination resource fork matches the source, including offsets `0x10` through `0xFF`. The same File Manager close copies the destination's catalog record onto offset `0x30`, and those bytes are written back from the source afterwards. The lock is applied after that write. The destination must not exist (`-48` `exists`). A folder source is `-50` `folder`. The copy reads and writes, so it can cross volumes. The reply keys match `get_file_info`. A failure after the destination is created deletes it.

```
copy_file "HD:Folder:Src" "HD:Folder:Dst"
```

`delete_file <path>` deletes one file with `PBHDelete`. A folder is `1003` `folder`. It does not recurse, does not clear a lock, and does not use the Trash. A locked file returns the toolbox lock error.

```
delete_file "HD:Folder:File"
```

`read_text <path>` reads the data fork. `OFFSET` defaults to 0. `LENGTH` defaults to the rest of the fork or 4096, whichever is smaller, and is at most 4096. `LENGTH` 0 is `1001` `length`. `OFFSET` past the end is `1001` `offset`. `OFFSET` equal to the file size returns `BYTES` 0 and `EOF` 1, with no body. Reply keys: `OFFSET`, `BYTES`, `TOTAL` (the data fork size), `EOF`. The body is those bytes. A CR stays a CR. A folder is `-50` `folder`. An alias is read as the alias file.

```
read_text "HD:Folder:File"
read_text "HD:Folder:File" OFFSET=0 LENGTH=100
```

`write_text <path> [text]` creates a file or writes its data fork. The text is the second argument or a `LEN` body, not both. Neither writes an empty file. `LF` and `CRLF` become one `CR`. A bare `CR` stays. `BYTES` is the length after that conversion.

```
write_text "HD:Folder:File" "hello"
write_text "HD:Folder:File" APPEND=1
write_text "HD:Folder:File"
OVERWRITE 1
CREATOR ttxt
LEN 7
one<CR>two
.
```

`APPEND` `1` appends, and creates the file when it is missing. `OVERWRITE` `1` replaces the data fork only, and creates the file when it is missing. Both flags, or any other value, is `1001`. An existing file with neither flag is `-48` `exists`. A new file is type `TEXT` and creator `ttxt`. `CREATOR` is four characters and is used only for a new file. A `CREATOR` that is not four characters is `1001` `creator` even when the file already exists. An existing file keeps its type, creator, and resource fork. A locked file is `-45` `locked` and is not unlocked. An alias is `1003` `alias`. A folder is `-50` `folder`. A data fork that would pass 2 GiB is `1006` `too big`. An empty append to an existing file changes nothing. Reply keys: `BYTES`, `TOTAL` (the data fork size after the write), `APPEND` (`0` or `1`), `NEW` (`1` when the file was created).

`search_files <folder> [name]` walks a folder for matching files. The second argument is `NAME` when the `NAME` key is absent. Both together is `1001` `name`. At least one of `NAME`, `PATTERN`, `EXT`, `TYPE`, or `CREATOR` is required. `NAME` and `PATTERN` together is `1001` `name`. The other filters combine. `PATTERN` is one `*` and `?`, and folds `A`–`Z` only. `EXT` is the part after the last dot, with no dot in the key, at most 31 characters. `TYPE` and `CREATOR` are four bytes. Names and patterns are at most 64 characters.

```
search_files "HD:Folder:" "ReadMe"
search_files "HD:Folder:" NAME=ReadMe
search_files "HD:Folder:" PATTERN=Read*
search_files "HD:Folder:" EXT=txt TYPE=TEXT CREATOR=ttxt LIMIT=32 DEPTH=16
```

`DEPTH` defaults to 16. `0` is this folder only. Above 32 is `1001`. `LIMIT` defaults to 32 and must be from 1 to 64. Matching files are listed. Folders are walked and are not listed. The search root is not listed. An alias directory (Finder flag `0x8000`) is not descended. The walk stops after 512 catalog entries or about 180 ticks, and yields while it runs. A name that contains a zero byte is skipped. A path longer than 255 is omitted. Those stops set `TRUNC` `1` and still return the matches already collected. A catalog error fails the command. Reply keys: `COUNT`, `SCANNED`, `TRUNC`. Each body line is `f`, tab, path, tab, type, tab, creator, tab, data fork size, tab, resource fork size, CR.

`rename_file <path> <name>` renames a file or a folder in place. Two arguments, no keys, no body. The new leaf is 1 to 31 characters, with no colon and no byte below 32. An existing different name is `-48` `exists`. The same HFS name with different bytes (case) is renamed. Identical bytes are left as they are. A volume-only path is `1001`. A missing file is `-43`. The reply is `OK` `rename_file` with `NAME`.

```
rename_file "HD:A:Old" "New"
```

`move_file <path> <folder>` moves a file or a folder into an existing folder. The leaf name is kept. Two arguments, no keys, no body. An existing leaf in the destination is `-48` `exists`. A destination that is not a folder is `-50` `folder`. The same volume uses `PBCatMove`. A different volume copies both forks, restores the resource-fork prefix the File Manager stamps at close, and deletes the source only after that copy succeeds. A folder is not moved into itself or into a descendant (`-122` `inside`). A locked file on the copy path is `-45` `locked`. Combined forks over 128 MiB are `1006` `too big`. A folder tree is copied to depth 32. Alias files are copied as files. A single file whose source cannot be deleted after the copy is removed from the destination. A folder whose source cannot be deleted after the copy is left in both places. The reply is `OK` `move_file` with `FOLDER` and `NAME`.

```
move_file "HD:A:File" "HD:B:"
```

`list_resources <path>` lists the resource map. It does not load resources. `TYPE` is an optional four-character filter. `OFFSET` skips that many matches and defaults to 0. `LIMIT` defaults to 32 and must be from 1 to 32. An empty resource fork is `COUNT` 0 and `TOTAL` 0. A bad map is `-199` `bad map`. A folder is `-50` `folder`. Each body line is type, tab, id, tab, name, tab, size, CR. A nonprintable type byte is `?`. A tab or a line break in a name is a space. An unnamed resource has an empty name. Reply keys: `COUNT` (lines written), `TOTAL` (matches in the map), `TRUNC`. `NEXT` is the next `OFFSET` when more remain.

```
list_resources "HD:File"
list_resources "HD:File" TYPE=vers OFFSET=0 LIMIT=32
```

`get_resource <path>` returns one resource. `TYPE` and `ID` are required. `ID` is from -32768 to 32767. `OFFSET` and `LENGTH` follow `read_text`, and `LENGTH` is at most 4096. `LENGTH` 0 is `1001` `length`. `OFFSET` past the resource is `1001` `offset`. `OFFSET` equal to the size, including an empty resource at 0, returns `BYTES` 0 and `EOF` 1, with no body. The file is opened read-only and `CurResFile` is restored. Two resources with that type and id are `1001` `duplicate`. A missing resource is `-192` `not found`. A compressed resource is the on-disk bytes and `COMP` is 1. It is not decompressed. Reply keys: `TYPE`, `ID`, `BYTES`, `TOTAL` (the size in the map), `OFFSET`, `EOF`, `COMP`. On 68K, if neither `HOpenResFile` nor `OpenRFPerm` exists, the reply is `1008` `unavailable`.

```
get_resource "HD:File" TYPE=vers ID=1 OFFSET=0 LENGTH=4096
get_resource "HD:File" TYPE=SIZE ID=-1
```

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

When Gestalt says the Cursor Device Manager is present, `click`, `move`, and `mouse_drag` use it (`CrsrDevMoveTo`, `CrsrDevButtonDown`, `CrsrDevButtonUp`). The button comes up from a Time Manager task, so the click is a real device event. A click on another application's window reaches that application while Trapdoor is front. A click on Trapdoor's own window still reaches Trapdoor. The manager is not on System 6. If Gestalt says it is present but no device can be opened, `click`, `move`, and `mouse_drag` fall back to the filter below. An error from the manager after the device is open is returned as that error.

Systems without the manager keep a `jGNEFilter` in the system heap. A click or a key is copied over a null event when the process inside `GetNextEvent` is the front process. The filter decides that from a visible hilited window, or from the front process name, or from Trapdoor's `A5` when Trapdoor is front. The Process Manager then brings forward the application that owns the window under the point. A cursor move is copied for whichever process is inside `GetNextEvent`. An event still queued after about two seconds is dropped, and the reply is `1007` with text `dropped`. The filter does not call the Process Manager. It is 68000 code. On a System 7.5 PowerPC it runs through the 68k emulator, which is how `GetNextEvent` is entered on that system. It is not a PowerPC universal procedure pointer.

On the filter path, cursor position is written to `MouseTemp`, `RawMouse`, `Mouse`, `CrsrNew`, and `CrsrCouple`. The mouse button low-memory byte is left up so a click is not treated as a drag, unless the destination byte has bit 7 set (`TD_HOLD`) on a mouse-down. `menu_select` uses that hold. A Time Manager task keeps the button down and moves the pointer for a menu drag, because `MenuSelect` does not call `GetNextEvent` and the cursor task samples the hardware button, which is up. `mouse_drag` does not leave `MBState` down on 68k. It patches `Button`, `StillDown`, `WaitMouseUp`, and `GetMouse` for the gesture, and the same timer publishes the pointer. An ADB driver posts mouse-up if `MBState` is forced down while the hardware button is up. Keys update the keymap for the named key when the event is delivered. Modifier words set the event bits. They do not hold the modifier keys down in the keymap.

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

An `@` path on `download_file` or `upload_file` is a host file. The shell words of one file command are joined, so these are each one command. `status vols` is still two commands. A whole command can also be a single quoted argument.

```
python3 host/trapdoor_client.py --listen 7177 download_file "HD:Folder:File" @/tmp/out.bin
python3 host/trapdoor_client.py --connect 192.168.1.20:7177 upload_file @/tmp/in.bin "HD:Folder:File" OVERWRITE=1
python3 host/trapdoor_client.py --connect 192.168.1.20:7177 upload_file @notes.txt "HD:Notes" TYPE=TEXT CREATOR=ttxt OVERWRITE=1
```

The client fetches and sends MacBinary II in 4096-byte chunks. It sends `OFFSET`, `LENGTH`, `TOTAL`, and `OVERWRITE`. Putting `OFFSET`, `TOTAL`, or `LENGTH` on an `@` transfer is an error, because the client owns the chunks. `TYPE`, `CREATOR`, `FLAGS` (a decimal 0..65535), and `RSRC=@file` are encode hints for a plain file. They are not sent. `TYPE` and `CREATOR` default to `????` and are four bytes. A path that ends in `.bin` and parses as MacBinary II is transferred raw, so a download keeps both forks in that file and an upload keeps the header's type, dates, and lock. Any other download writes the data fork to the path and, when the resource fork is not empty, writes `path.rsrc`. The client holds the assembled stream. The Mac streams one chunk at a time. In a script, the Mac path is MacRoman and the `@` path is UTF-8.

Paths are MacRoman. A Unicode character below 256 that MacRoman cannot encode is sent as that byte, so U+0083 is the byte `0x83`. On the System 7.5.5 test disk, the SimpleText folder name ends in byte `0x7F`, not `0x83`:

```
HD:Text/Doc Readers<0x7F>:SimpleText v1.1.1
```

Put the path in a `--script` file as raw MacRoman. A shell single-quoted `\u007f` is six characters, not that byte.

## MCP server

`host/trapdoor_mcp.py` is a Model Context Protocol server on standard input and output. It is Python 3 and uses only the standard library. Messages are newline-delimited JSON-RPC. A `Content-Length` frame is accepted as well, and the reply uses the same framing. Logs go to stderr. stdout is reserved for MCP messages.

The tool names follow Sprout where Trapdoor has that command. Each `tools/call` becomes a TD1 command through `host/trapdoor_client.py`. The result text is the TD1 status line, the reply keys, and the body. `screenshot` also returns a PNG image when the pixels decode.

The Mac connection stays open across calls. If it drops before a command frame is sent, that call connects again and is tried once. If the frame was sent and the reply is lost, the call returns an error and the next call opens a new connection. A click or a key is not sent twice.

Wait for the Mac to dial out:

```
python3 host/trapdoor_mcp.py --listen 7177
```

Connect to an agent that is listening:

```
python3 host/trapdoor_mcp.py --connect 192.168.1.20:7177
```

`--token` defaults to `trapdoor`. `--timeout` is seconds for one reply and for the reverse-mode accept. The default is 30. A 60-second wait needs a longer timeout. The same settings can come from the environment: `TRAPDOOR_CONNECT` (`host:port`), `TRAPDOOR_HOST` with `TRAPDOOR_PORT` (port defaults to 7177), `TRAPDOOR_LISTEN`, `TRAPDOOR_TOKEN`, and `TRAPDOOR_TIMEOUT`. A flag overrides the environment. `--listen` and `--connect` together are an error.

```
python3 host/trapdoor_mcp.py --self-test
```

`--self-test` checks `initialize`, `tools/list`, and `tools/call` with a fake Mac. `make test` runs it.

A client sends `initialize`, then the notification `notifications/initialized`, then `tools/list` and `tools/call`. The JSON-RPC method `ping` does not call the Mac. The tool named `ping` does. `download_file` and `upload_file` take an HFS `path`. `local_path` is a host file and follows the host client's `@` rules: a name ending in `.bin` that is MacBinary II keeps both forks, and any other file is the data fork. `upload_file` also accepts base64 `data`. One call is the whole file. The wrapper sends the 4096-byte chunks. `file_type`, `creator`, `flags`, and `rsrc` are the host client's encode hints. `overwrite` must be true to replace a file.

`read_text` takes `path`, `offset`, and `length`. `write_text` takes `path`, `text`, `creator`, `append`, and `overwrite`. `append` and `overwrite` together are refused before the command is sent. A single line shorter than 256 MacRoman bytes is an argument. A line break, a leading `@`, or a longer text is a `LEN` body. `search_files` takes `path`, `name`, `pattern`, `extension`, `file_type`, `creator`, `max_depth`, and `limit`. `rename_file` takes `source` and `new_name`. `move_file` takes `source` and `destination`. `list_resources` takes `path`, `resource_type`, `offset`, and `limit`. `get_resource` takes `path`, `resource_type`, `id`, `offset`, and `length`. `get_menu_state` takes `menu` and `item`. `item` without `menu` is refused before the command is sent. The wire keys are `TYPE`, `ID`, `MENU`, and `ITEM`.

An MCP client can launch it with the working directory set to this repository:

```json
{
  "mcpServers": {
    "trapdoor": {
      "command": "python3",
      "args": ["host/trapdoor_mcp.py", "--listen", "7177"],
      "env": {"TRAPDOOR_TOKEN": "trapdoor", "TRAPDOOR_TIMEOUT": "90"}
    }
  }
}
```

Use an absolute path for `args` when the client does not start in the repository. `get_front_state` is the Trapdoor `front_state` sample. Menus, controls, and dialog text are their own tools. Timeouts on the wire are seconds. `timeout_ms` is converted and capped at 60. `execute_applescript` runs to completion. `launch` and `launch_app` take an HFS path.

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

An earlier 68k build was exercised on Snow's Mac IIx (640x480, 1-bit, 8 MB): HELLO, status, ping, ls, vols, and launching SimpleText. Use the `0x7F` folder byte shown above. The Sprout round-1 changes were run in Snow on a Mac IIx with System 7.5.5 (r1f, 30 Dec 2026): `front_window` works, `windows` lists other applications, a click on the desktop while Trapdoor is front brings the Finder forward, a click on the Trapdoor window brings Trapdoor forward, and `type` reaches SimpleText while it is front (r1g). On that run, `front` still named the previous application right after a click, and `windows` credited one application with another's window. Round 3 changes the settle and the window sample; those two cases have not been run again. Round 12 waits inside a cursor click and calls `SetFrontProcess` when the point is in Trapdoor's window and `GetFrontProcess` is still the previous application. That path has not been run on Snow. The Sprout round-2 screenshot modes were run in Snow on the same machine (r2a, r2c, 30 Dec 2026): `STEP=2`, `STEP=4`, `MAXW=160`, `MONO=1`, `INDEXED=1` and a rectangle with `STEP=2` returned the expected sizes and decoded to PNG, and `STEP=3` returned 1001. After the round-2b fix, repeated `screen_sig` calls on a still screen agree and `wait_for_screen_change` returns `CHANGED 0` when nothing changes and `CHANGED 1` after SimpleText launches. `wait_for_screen_change` defaults to `NOISE 1`, so a blinking caret or a cursor-sized change waits one caret period before `CHANGED 1`. `NOISE 0` keeps the older any-hash behaviour. This filter has not been run on Snow. `MONO=1` replies in about 2 seconds.

## Limits

- A full 16-bit or 32-bit screen can exceed the 400000-byte capture buffer and returns 1006. Pass a smaller rectangle, or `STEP` or `MAXW`. Capture still keeps one output row, not a second framebuffer.
- `screen_sig` and `wait_for_screen_change` sample a coarse grid. A one-pixel edit, or a blink smaller than `STEP`, can leave `SIG` unchanged. The cursor is hidden for the sample. `NOISE 1` (the default for the wait) also ignores a sample change that fits in a 16-by-32 source-pixel box until that signature holds for one caret period. A still screen is stable. Text in the Trapdoor status window is a real change. `INDEXED` does not quantize 16-bit or 32-bit screens.
- Sampling another application's windows, menus, dialog items, or controls waits until that application is the current one, copies from a Time Manager task, and gives up after a bounded wait. The copy calls no traps and does not run the other process's menu, control, or window definition. A window or control is read only when it sits in the application zone or, for the front process, the system zone. Menu lists, menu records, and window titles may also sit in the system heap or elsewhere in that process's partition. The system zone header can lie below 0x2000, and a block there is still in the heap. `SCOPE front` means only the front application was read. A window sample is kept only when `ApplZone` lies in that process's partition, so a new `CurApName` is not labeled with the previous windows. System-heap windows are reported for the front process only. On a 24-bit machine the high byte of a handle is stripped before the pointer is used. A handle or a record has to be even. A menu-list byte, a menu item, or a character of a Pascal string may be odd, so an odd-length title is still copied. Menus are capped at 16, items at 32, and dialog or control rows at 20. Edit text is not read. A custom menu definition that does not use the standard item list will not parse. On a 32-bit system `VARIANT` is `-1`. `MODAL` is `0` or `1`. `ALERT` may be `-1` when the item list cannot be read.
- On a 24-bit machine, screenshot calls `SwapMMUMode` around the pixel copy so a slot-space frame buffer is readable. Addresses are not stripped to 24 bits.
- Without the Cursor Device Manager, a click or a key is delivered to the front process inside `GetNextEvent`. The Process Manager brings forward the application that owns the window under the point. An event still queued after about two seconds is dropped (`1007`, text `dropped`, key `DROPPED`). `menu_select` without a command key holds the button from a Time Manager task. `MenuSelect` does not call `GetNextEvent`, and the cursor task samples the hardware button, which is up. `mouse_drag` on 68k patches `Button`, `StillDown`, `WaitMouseUp`, and `GetMouse` until the gesture ends, and moves the pointer from a Time Manager task that is already running when the mouse-down is delivered. TextEdit does not yield inside its tracking loop. The patches are removed when the gesture ends, on quit, and if the post fails. `VIA mouse` or `VIA filter` means the gesture was posted. `mouse_drag` uses at most 32 segments. Modifier keys are event bits, not keymap holds, and option characters are not translated through the KCHR. The trap stubs are a 136-byte system-heap block kept for the process.
- `get_clipboard` and `set_clipboard` use the desk scrap only. An application that does not copy its private scrap on suspend will not show that text. The Clipboard file is read when `InfoScrap` says the scrap is on disk. TEXT is capped at 16383 bytes. `set_clipboard` takes one TD1 argument, at most 255 bytes, with no embedded NUL. A failed `PutScrap` leaves the scrap cleared. On System 7 the commands briefly bring Trapdoor forward and then switch back.
- The `jGNEFilter` block is left in the system heap on quit (a few hundred bytes until restart).
- If a future PowerPC system calls `jGNEFilter` with native code, this 68000 filter will not run. System 7.5 does not do that.
- M2, the INIT form, is not built.
- File transfer keeps one 4096-byte chunk on the Mac. Combined forks over 128 MiB are refused. `upload_file` replaces a file only with `OVERWRITE` `1`, and refuses an alias. `delete_file` does not clear a lock, does not delete a folder, and does not use the Trash. A MacBinary comment is rejected. The host client holds the assembled stream. These commands have not been run on Snow or on a real Mac.
- `read_text` and `get_resource` return at most 4096 bytes. `write_text` takes at most 4096 bytes and converts `LF` to `CR`. `search_files` returns at most 64 files, scans at most 512 catalog entries, and stops after about 180 ticks. `list_resources` returns at most 32 resources. `get_menu_state` returns at most about 40 lines and does not call the menu definition. A cross-volume `move_file` of a folder that cannot delete the source afterwards leaves the source and the copy. These commands have not been run on Snow or on a real Mac.
- Listen mode has not been verified on a real network.

## Credits

Trapdoor uses [Retro68](https://github.com/autc04/Retro68) and nilLib's TD1, PackBits, MacTCP, and screen-sample modules. The front-window sample, the menu and dialog sample, the Cursor Device clicks and drag, the TEXT scrap, the screenshot step, mono cut, and screen signature, the MacBinary II header and fork copy, and the system, network, and inventory reads are adapted from Sprout. See `THIRD-PARTY`. MacTCP structure layouts follow Apple's public interfaces.

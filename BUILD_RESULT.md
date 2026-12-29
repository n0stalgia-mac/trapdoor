# Trapdoor M1 build result

Built on 2026-12-29. Local tree only. Nothing was pushed. Emulators were not run.

## What was built

Trapdoor M1 is an application (`APPL`, creator `TrDr`) plus a Python host client. The session core (`td_session`) has no Toolbox calls. The classic shell is `td_app`. Commands, screenshots, and the `jGNEFilter` live beside it.

Both disk images are MacBinary-wrapped applications named Trapdoor. `'STR#'` 128 is token `trapdoor`, listen port `7177`, reverse host `10.0.0.1`, reverse port `7177`. `'SIZE' (-1)` flags are `0x5880`: accept suspend/resume, can background, does activate on foreground switch, 32-bit compatible. Preferred heap 2048K, minimum 1024K.

## Dist outputs

| File | Bytes | sha256 |
| --- | --- | --- |
| dist/Trapdoor-68k.bin | 54912 | `83974cbc03b027f2cd23b6a9655e108234ae09c65de621d8e8871ba1a6119b6d` |
| dist/Trapdoor-68k.dsk | 819200 | `058b20e22786982c362291d03b41805b1de45f6e2e51bfe73b5a86eb2dc1077b` |
| dist/Trapdoor-PPC.bin | 66816 | `2bdaaad44f0840d8223b9528f19bab41884eab87857b9dfb9581a243fe259180` |
| dist/Trapdoor-PPC.dsk | 819200 | `f7c32a641bfafb753a4223ce00e34694e7c4228d6db7afa0dc2887cb6a8048f9` |

## Tests

`make test` in this tree: host C tests (`tests/test_host`) printed `ok`. `python3 host/trapdoor_client.py --self-test` printed `self-test ok`. Those cover quoting, TD1 request parse, HELLO auth, one command per feed, PackBits, key codes, MacRoman `0x83`, and PNG encoding for 1-bit, 8-bit, 16-bit, and 32-bit screenshots.

`make 68k` and `make ppc` both exited 0. Retro68 gcc 16.1.0. The 68k and PowerPC compiles warn that low-memory byte stores look out of bounds (`jGNEFilter` at `0x29A`). The generated code still reads and writes that address as a 32-bit pointer. Checked in the 68k object and the PowerPC object.

nilLib `make test` exited 0 with no `FAIL` lines. `tests/test_td1.c` printed `ok td1`, including the check that a listen server returns to `NL_SRV_LISTEN` after the accepted client closes and the server observes EOF. nilLib was not committed.

## Commands

`ping`, `caps`, `about`, `status`, `ls`, `vols`, `launch`, `apps`, `front`, `windows`, `click`, `move`, `key`, `type`, `screenshot`, `bye`. Unknown commands return `ERR 1002`.

## Transport defaults

Reverse mode is on. The agent dials `10.0.0.1` port `7177`. The host sends `TD1 0 HELLO trapdoor` first. On drop, the agent waits about three seconds and dials again. Listen mode (passive open on `7177`) is used when `'STR#'` 128 string 3 is empty. While reverse is connected, the listen socket is not open. Snow NAT: the guest reaches the host's `127.0.0.1` by connecting to `10.0.0.1`, so the host client for that test is `python3 host/trapdoor_client.py --listen 7177`.

## nilLib files left uncommitted

`include/nillib/td1.h`, `packbits.h`, `shotpng.h`, `mtcplisten.h`, `src/td1/td1.c`, `src/packbits/packbits.c`, `src/shotpng/shotpng.c`, `src/mactcp/mtcplisten.c`, `tests/test_td1.c`, plus the Makefile, README, and `tests/test_main.c` edits that build those modules. Other dirty files in that repo were left alone.

## Not working, or not tried here

- No emulator run. Reverse connect, MacTCP, screenshots, and front-app clicks are untested on a real System 7 machine.
- A full 16-bit or 32-bit screen can exceed the 400000-byte capture buffer and returns 1006. A smaller rectangle fits. 640x480 at 8-bit fits.
- `windows` lists only Trapdoor's own windows. System 7 keeps a window list per process.
- The `jGNEFilter` is 68000 code in the system heap. System 7.5 PowerPC runs `GetNextEvent` through the 68k emulator, so the same blob is installed there. A native PowerPC `GetNextEvent` would not call it. The block is not disposed on quit.
- 24-bit QuickDraw pointer masking is not applied. The target is 32-bit clean System 7.5.5.
- M2 (INIT) is not built. The session core is separate from the application shell so it can move later.

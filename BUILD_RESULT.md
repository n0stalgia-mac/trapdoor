# Trapdoor M1 build result

Built on 2026-12-29. Local tree only. Nothing was pushed. This build was not run in an emulator. The previous 68k image (`d676384b…`) was exercised on Snow: reverse connection, HELLO, status, launch, screenshot, click, and bye worked. `front` returned `ERR -600` and then Trapdoor crashed. This build changes that call.

## What was built

Trapdoor M1 is an application (`APPL`, creator `TrDr`) plus a Python host client. The session core (`td_session`) has no Toolbox calls. The classic shell is `td_app`. Commands, screenshots, and the `jGNEFilter` live beside it.

Both disk images are MacBinary-wrapped applications named Trapdoor. `'STR#'` 128 is token `trapdoor`, listen port `7177`, reverse host `10.0.0.1`, reverse port `7177`. `'SIZE' (-1)` flags are `0x5880`: accept suspend/resume, can background, does activate on foreground switch, 32-bit compatible. Preferred heap 2048K, minimum 1024K.

## Dist outputs

| File | Bytes | sha256 |
| --- | --- | --- |
| dist/Trapdoor-68k.bin | 55040 | `2dc62a8112cfe1baa1419b170da8bf4b2b41ae7fa38ac0e8fbbb8af2e2813db9` |
| dist/Trapdoor-68k.dsk | 819200 | `0552a200c9748ac73530e3f7d81a8e4cec254a127aa46a158ee4786919647e25` |
| dist/Trapdoor-PPC.bin | 66816 | `6385fe214778449729ed3b29aeaca7f5f7efe6c4172808e8497bb0673037737f` |
| dist/Trapdoor-PPC.dsk | 819200 | `029052edc37ea8c1e852c0bb04f88689a8c339d55daf46a331ea38c301b9a58a` |

## Tests

`make test` in this tree: host C tests (`tests/test_host`) printed `ok`. `python3 host/trapdoor_client.py --self-test` printed `self-test ok`. Those cover quoting, TD1 request parse, HELLO auth, one command per feed, PackBits, key codes, MacRoman `0x83`, and PNG encoding for 1-bit, 8-bit, 16-bit, and 32-bit screenshots.

`make 68k` and `make ppc` both exited 0. Retro68 gcc 16.1.0. The compiles warn that low-memory byte stores look out of bounds (`jGNEFilter` at `0x29A`, and on 68k `MMU32Bit` / `ScrnBase`). The generated code still reads and writes those addresses as 32-bit pointers.

nilLib sources were not changed for this rebuild, so nilLib `make test` was not run again. The previous nilLib `make test` had exited 0. nilLib was not committed.

## Commands

`ping`, `caps`, `about`, `status`, `ls`, `vols`, `launch`, `apps`, `front`, `windows`, `click`, `move`, `key`, `type`, `screenshot`, `bye`. Unknown commands return `ERR 1002`.

## Transport defaults

Reverse mode is on. The agent dials `10.0.0.1` port `7177`. The host sends `TD1 0 HELLO trapdoor` first. On drop, the agent waits about three seconds and dials again. Listen mode (passive open on `7177`) is used when `'STR#'` 128 string 3 is empty. While reverse is connected, the listen socket is not open. Snow NAT: the guest reaches the host's `127.0.0.1` by connecting to `10.0.0.1`, so the host client for that test is `python3 host/trapdoor_client.py --listen 7177`.

## nilLib files left uncommitted

`include/nillib/td1.h`, `packbits.h`, `shotpng.h`, `mtcplisten.h`, `src/td1/td1.c`, `src/packbits/packbits.c`, `src/shotpng/shotpng.c`, `src/mactcp/mtcplisten.c`, `tests/test_td1.c`, plus the Makefile, README, and `tests/test_main.c` edits that build those modules. Other dirty files in that repo were left alone.

## Fixes in this build

- `front` / `apps`: selector `0x39` is `GetProcessFromLayer`, not a one-argument `GetFrontProcess`. Apple's glue pushes a layer of `-1` (the front process) and then the selector. The old inline pushed only the selector, so the trap treated the PSN pointer as a layer, returned `procNotFound` (-600), and popped four parameter bytes the caller had not pushed. That is the `ERR -600 front` followed by the illegal-instruction crash, including when Trapdoor itself is in front. The 68k inline is now `move.l #-1,-(sp)` / `move.w #$39,-(sp)` / `_OSDispatch`. PowerPC still calls InterfaceLib's `GetFrontProcess`, which already has that glue. Click, screenshot, and launch were not changed.
- The `lea 14(sp),sp` after `GetProcessInformation` is the deferred pop of `memset`'s 12 argument bytes plus the 2-byte result. The trap has already popped the selector and both pointers. `GetNextProcess` and `SameProcess` pop only the result word, which matches those calls.
- Click: the `jGNEFilter` no longer calls `_OSDispatch`. It injects only when `CurrentA5` is not Trapdoor's, which is the front application while Trapdoor is in the background. The button low-memory byte stays up so the click is not a drag. Snow confirmed a click no longer crashes.
- Screenshot: on a 24-bit machine the pixel copy is wrapped in `SwapMMUMode`, so a slot-space frame buffer is not read as low RAM. A pixmap base whose high byte is already zero is replaced with `ScrnBase` when that pointer is in slot space. Raw and PackBits both use that copy. Snow confirmed a clean copy of the real screen.
- `front` and `apps` pass a stack `FSSpec` as `processAppSpec`. Inside Macintosh allows nil; an earlier crash on System 7.5.5 matched a nil pointer there.

## Not working, or not tried here

- This build was not run in an emulator. The previous image's click, screenshot, launch, and bye behaviour was verified on Snow. `front` and `apps` were not: `front` crashed before `apps` was sent.
- A full 16-bit or 32-bit screen can exceed the 400000-byte capture buffer and returns 1006. A smaller rectangle fits. 640x480 at 8-bit fits.
- `windows` lists only Trapdoor's own windows. System 7 keeps a window list per process.
- Clicks are not delivered while Trapdoor is the front process.
- The `jGNEFilter` is 68000 code in the system heap. System 7.5 PowerPC runs `GetNextEvent` through the 68k emulator, so the same blob is installed there. A native PowerPC `GetNextEvent` would not call it. The block is not disposed on quit.
- Screenshot addresses are not stripped to 24 bits. The 68k capture enters 32-bit mode for the copy. PowerPC does not; those machines are 32-bit.
- M2 (INIT) is not built. The session core is separate from the application shell so it can move later.
- Listen mode has not been verified on a real network.

## Snow verification of this build (run13, 2026-12-29 23:09 AEST)

Mac IIx, System 7.5.5, Snow headless with --scsi-ethernet 3. The test disk was the configured image (guest MacTCP 10.0.0.2), with the reverse host patched to 192.168.1.122, the pi4server host running the client on port 7177. Trapdoor started from Startup Items and dialled back.

| Command | Result |
| --- | --- |
| HELLO trapdoor | OK, 68030, System 7.5.5, reverse mode |
| status | OK |
| front (Trapdoor in front) | OK, Trapdoor |
| apps | OK, COUNT 2: Finder, * Trapdoor |
| launch SimpleText | OK |
| front | OK, SimpleText v1.1.1 |
| apps | OK, COUNT 3: Finder, Trapdoor, * SimpleText v1.1.1 |
| screenshot | OK, clean 640x480 1-bit image of the SimpleText screen |
| click 16 30 | OK, no crash; Trapdoor's window came to the front |
| front | OK, replied SimpleText v1.1.1, although the screen just after the click already showed Trapdoor in front |
| screenshot | OK, clean image with Trapdoor in front |
| click 300 200 | OK, no crash, pointer moved to 300,200 |
| status | OK |
| apps | OK, COUNT 3: Finder, * Trapdoor, SimpleText v1.1.1 |
| bye | OK |

No system error dialog appeared. The nilLib TD1, PackBits, screenshot PNG and MacTCP listen modules are committed in nilLib as ac9047c.

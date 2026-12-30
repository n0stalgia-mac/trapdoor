#!/usr/bin/env python3
"""Trapdoor host client. Python 3 standard library only.

--listen PORT waits for the classic Mac to reverse-connect, then sends
TD1 0 HELLO. --connect HOST:PORT dials a listening agent. Commands are
extra arguments or lines in --script (the file is MacRoman). A trailing
*.png on a screenshot command is the local output path, not a wire
argument. KEY=value tokens become TD1 key lines
(screenshot FMT=raw STEP=2 MAXW=320 MONO=1, or
wait_for_screen_change TIMEOUT=5 SIG=0123abcd).

An @path on download_file or upload_file is a host file. The client
chunks MacBinary II. It sends OFFSET, LENGTH, TOTAL, and OVERWRITE.
TYPE, CREATOR, FLAGS, and RSRC are host-only encode hints.

execute_applescript takes one source. A one-line shell argument is
quoted on the wire. An argument that contains a newline, or
execute_applescript @path, is sent as a LEN body. @path is a host file
of raw bytes (MacRoman). --script stays a command file. A line in it
can name the source with @.

Paths on the wire are MacRoman. A Unicode code point below 256 that
MacRoman cannot encode is sent as that byte, so U+0083 is the byte 0x83.
"""

import argparse
import binascii
import os
import socket
import struct
import sys
import time
import zlib

DEFAULT_TOKEN = "trapdoor"
DEFAULT_TIMEOUT = 30


class ProtoError(Exception):
    pass


def to_mac(text):
    """Unicode or bytes to MacRoman. Unmappable code points under 256 pass through."""
    if isinstance(text, bytes):
        return text
    out = bytearray()
    for ch in text:
        try:
            out += ch.encode("mac_roman")
        except UnicodeEncodeError:
            o = ord(ch)
            if o < 256:
                out.append(o)
            else:
                raise ProtoError("cannot encode %r to MacRoman" % (ch,))
    return bytes(out)


def from_mac(data):
    return data.decode("mac_roman", errors="replace")


def quote_arg(raw):
    if not raw or any(c <= 32 or c in (0x22, 0x5C) for c in raw):
        out = bytearray(b'"')
        for c in raw:
            if c in (0x22, 0x5C):
                out.append(0x5C)
            out.append(c)
        out.append(0x22)
        return bytes(out)
    return raw


def tokenize(line):
    toks = []
    i = 0
    n = len(line)
    while i < n:
        while i < n and line[i] in (9, 32):
            i += 1
        if i >= n:
            break
        if line[i] == 0x22:
            i += 1
            buf = bytearray()
            while i < n and line[i] != 0x22:
                if line[i] == 0x5C and i + 1 < n:
                    i += 1
                buf.append(line[i])
                i += 1
            if i < n and line[i] == 0x22:
                i += 1
            toks.append(bytes(buf))
        else:
            j = i
            while j < n and line[j] not in (9, 32):
                j += 1
            toks.append(line[i:j])
            i = j
    return toks


def assemble_command(cmd, args, keys, body=None):
    """Command line, key lines, optional length-prefixed body, and the dot.

    A key named LEN is refused. LEN on the wire is only the body marker.
    """
    for key, _val in keys:
        if key.upper() == b"LEN":
            raise ProtoError("LEN is the body marker")
    parts = [quote_arg(cmd)]
    for arg in args:
        parts.append(quote_arg(arg))
    out = b" ".join(parts) + b"\r"
    for key, val in keys:
        out += key + b" " + val + b"\r"
    if body is not None:
        payload = bytes(body)
        out += b"LEN %d\r" % len(payload)
        out += payload
    out += b".\r"
    return out


def prepare_command(line, body=None):
    """Return (wire_without_prefix, png_path or None)."""
    toks = tokenize(line.strip())
    if not toks:
        raise ProtoError("empty command")
    cmd = toks[0]
    args = []
    keys = []
    for tok in toks[1:]:
        eq = tok.find(b"=")
        key = tok[:eq] if eq > 0 else b""
        if eq > 0 and key.isalpha():
            keys.append((key, tok[eq + 1:]))
        else:
            args.append(tok)
    png = None
    if cmd.lower() == b"screenshot" and args and args[-1].lower().endswith(b".png"):
        png = args.pop()
    return assemble_command(cmd, args, keys, body), png


def packbits_decode(src, dst_len):
    out = bytearray()
    i = 0
    while len(out) < dst_len:
        if i >= len(src):
            raise ProtoError("packbits ended early")
        s = src[i]
        i += 1
        if s >= 128:
            s -= 256
        if s == -128:
            continue
        if s >= 0:
            count = s + 1
            if i + count > len(src) or len(out) + count > dst_len:
                raise ProtoError("packbits literal overrun")
            out += src[i:i + count]
            i += count
        else:
            count = 1 - s
            if i >= len(src) or len(out) + count > dst_len:
                raise ProtoError("packbits run overrun")
            out += bytes([src[i]]) * count
            i += 1
    return bytes(out), i


def _chunk(tag, data):
    crc = zlib.crc32(tag + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)


def write_png(path, width, height, rgb_rows):
    raw = b"".join(b"\x00" + row for row in rgb_rows)
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + _chunk(b"IHDR", ihdr) + _chunk(b"IDAT", zlib.compress(raw, 9)) + _chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def _clut_rgb(clut, index):
    if clut and 0 <= index < len(clut):
        r, g, b = clut[index]
        return bytes((r >> 8, g >> 8, b >> 8))
    return None


def pixels_to_rgb(keys, body):
    """Decode a screenshot body to 8-bit RGB bytes, one pixel after another.

    W, H, DEPTH, and ROW describe the pixels in the body. STEP, MAXW, MONO,
    and INDEXED are reported by the Mac so a host can place the image; they
    are not applied again here. MONO is already 1-bit. INDEXED keeps the CLUT.
    """

    def num(name, default=0):
        if name not in keys:
            return default
        return int(keys[name].split()[0])

    w = num("W")
    h = num("H")
    depth = num("DEPTH")
    row = num("ROW")
    clut_n = num("CLUT")
    fmt = keys.get("FMT", "packbits").strip().lower()
    if w <= 0 or h <= 0 or row <= 0 or depth not in (1, 2, 4, 8, 16, 32):
        raise ProtoError("screenshot keys are incomplete")
    need = clut_n * 6
    if len(body) < need:
        raise ProtoError("screenshot body shorter than the colour table")
    clut = []
    for i in range(clut_n):
        off = i * 6
        clut.append(struct.unpack(">HHH", body[off:off + 6]))
    pix = body[need:]
    rows = []
    if fmt == "raw":
        expect = h * row
        if len(pix) < expect:
            raise ProtoError("raw screenshot is short")
        rows = [pix[i * row:(i + 1) * row] for i in range(h)]
    else:
        off = 0
        for _ in range(h):
            decoded, used = packbits_decode(pix[off:], row)
            rows.append(decoded)
            off += used
    rgb_rows = []
    for src in rows:
        rgb = bytearray()
        if depth == 1:
            for x in range(w):
                bit = (src[x >> 3] >> (7 - (x & 7))) & 1
                col = _clut_rgb(clut, bit)
                if col is None:
                    col = b"\x00\x00\x00" if bit else b"\xff\xff\xff"
                rgb += col
        elif depth in (2, 4, 8):
            shift = {2: 2, 4: 1, 8: 0}[depth]
            mask = (1 << depth) - 1
            for x in range(w):
                if depth == 8:
                    idx = src[x]
                elif depth == 4:
                    byte = src[x >> 1]
                    idx = (byte >> 4) & 15 if (x & 1) == 0 else byte & 15
                else:
                    byte = src[x >> 2]
                    idx = (byte >> ((3 - (x & 3)) * 2)) & 3
                col = _clut_rgb(clut, idx)
                if col is None:
                    level = 0 if mask == 0 else (idx * 255) // mask
                    col = bytes((level, level, level))
                rgb += col
            del shift
        elif depth == 16:
            for x in range(w):
                v = (src[x * 2] << 8) | src[x * 2 + 1]
                r = (v >> 10) & 31
                g = (v >> 5) & 31
                b = v & 31
                rgb += bytes(((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2)))
        else:
            for x in range(w):
                p = src[x * 4:x * 4 + 4]
                rgb += bytes((p[1], p[2], p[3]))
        rgb_rows.append(bytes(rgb))
    return w, h, b"".join(rgb_rows)


def pixels_to_png(path, keys, body):
    w, h, rgb = pixels_to_rgb(keys, body)
    row = w * 3
    rows = [rgb[i:i + row] for i in range(0, h * row, row)]
    write_png(path, w, h, rows)


def _recv_until(sock, buf, deadline, pred):
    while not pred(buf):
        if time.time() > deadline:
            raise ProtoError("timeout")
        sock.settimeout(max(0.05, min(1.0, deadline - time.time())))
        try:
            chunk = sock.recv(8192)
        except socket.timeout:
            continue
        if not chunk:
            raise ProtoError("connection closed")
        buf.extend(chunk)
        if len(buf) > 8 * 1024 * 1024:
            raise ProtoError("reply too large")


def _take_line(buf):
    for i, c in enumerate(buf):
        if c in (10, 13):
            line = bytes(buf[:i])
            del buf[:i + 1]
            if c == 13 and buf and buf[0] == 10:
                del buf[0]
            return line
    return None


def read_reply(sock, deadline):
    buf = bytearray()
    lines = []
    while True:
        _recv_until(sock, buf, deadline, lambda b: _take_line_ready(b))
        line = _take_line(buf)
        if line is None:
            raise ProtoError("truncated header")
        if line == b".":
            break
        if line[:4].upper() == b"LEN " or (len(line) >= 3 and line[:3].upper() == b"LEN" and (len(line) == 3 or line[3] in (9, 32))):
            n = int(line.split()[1])
            _recv_until(sock, buf, deadline, lambda b, n=n: len(b) >= n)
            body = bytes(buf[:n])
            del buf[:n]
            _recv_until(sock, buf, deadline, lambda b: _take_line_ready(b))
            dot = _take_line(buf)
            if dot != b".":
                raise ProtoError("missing screenshot dot")
            return _parse_header(lines), body
        if line == b"":
            continue
        lines.append(line)
    return _parse_header(lines), b""


def _take_line_ready(buf):
    return any(c in (10, 13) for c in buf)


def _parse_header(lines):
    if not lines:
        raise ProtoError("empty reply")
    parts = lines[0].split(b" ")
    if len(parts) < 3 or parts[0].upper() != b"TD1":
        raise ProtoError("not a TD1 reply: %r" % (lines[0],))
    seq = int(parts[1])
    kind = parts[2].upper()
    if kind not in (b"OK", b"ERR"):
        raise ProtoError("reply is not OK or ERR")
    rest = parts[3:]
    code = 0
    text = b""
    if rest:
        try:
            code = int(rest[0])
            text = b" ".join(rest[1:])
        except ValueError:
            text = b" ".join(rest)
    keys = {}
    for line in lines[1:]:
        if not line:
            continue
        sp = line.find(b" ")
        if sp < 0:
            keys[from_mac(line)] = ""
        else:
            keys[from_mac(line[:sp])] = from_mac(line[sp + 1:])
    return {
        "seq": seq,
        "ok": kind == b"OK",
        "code": code,
        "text": from_mac(text),
        "keys": keys,
    }


def send_frame(sock, seq, command_body):
    frame = b"TD1 " + str(seq).encode("ascii") + b" " + command_body
    sock.sendall(frame)


def log_write(path, text):
    if not path:
        return
    with open(path, "a", encoding="utf-8") as f:
        f.write(text)
        if not text.endswith("\n"):
            f.write("\n")


MBIN_HDR = 128
MBIN_MAX = 128 * 1024 * 1024
MBIN_STREAM_MAX = MBIN_HDR + MBIN_MAX + 254
CHUNK = 4096

# Shell words after a file command belong to that command until the next
# one of these. A path that contains a colon, or an @ file, is not a command.
COMMANDS = {
    "ping", "caps", "about", "status", "ls", "vols", "launch", "apps",
    "activate_app", "open_document", "quit_app", "send_appleevent",
    "front", "windows", "front_window", "front_state", "menus",
    "menu_items", "menu_select", "dialog_text", "controls", "click_control",
    "click", "move", "mouse_drag", "key", "type", "type_text",
    "get_clipboard", "set_clipboard", "screenshot", "screen_sig",
    "wait_for_screen_change", "wait_for_dialog", "wait_for_process",
    "wait_for_window", "bye", "get_file_info", "download_file",
    "upload_file", "create_folder", "copy_file", "delete_file",
    "execute_applescript",
}


def mbin_pad(n):
    return (-int(n)) & 127


def mbin_layout(data_len, rsrc_len):
    data_at = MBIN_HDR
    data_end = MBIN_HDR + data_len
    rsrc_at = data_end + mbin_pad(data_len)
    rsrc_end = rsrc_at + rsrc_len
    total = rsrc_end + mbin_pad(rsrc_len)
    return data_at, data_end, rsrc_at, rsrc_end, total


def mbin_forks_ok(data_len, rsrc_len):
    if data_len > MBIN_MAX or rsrc_len > MBIN_MAX - data_len:
        return False
    return True


def mbin_total_ok(data_len, rsrc_len, total):
    if not mbin_forks_ok(data_len, rsrc_len):
        return False
    minimum = MBIN_HDR + data_len
    if rsrc_len:
        minimum += mbin_pad(data_len) + rsrc_len
    if total < minimum:
        return False
    if total - minimum > mbin_pad(minimum):
        return False
    return True


def _store16(buf, off, value):
    u = value & 0xFFFF
    buf[off] = (u >> 8) & 0xFF
    buf[off + 1] = u & 0xFF


def _load16s(buf, off):
    u = (buf[off] << 8) | buf[off + 1]
    if u & 0x8000:
        return u - 65536
    return u


def macbinary_encode(name, data, rsrc, typ, creator, flags=0, vpos=0, hpos=0,
                      fldr=0, locked=0, created=0, modified=0):
    """MacBinary II stream. name, typ, and creator are raw bytes."""
    if isinstance(name, str):
        name = to_mac(name)
    if isinstance(data, str):
        data = to_mac(data)
    if isinstance(rsrc, str):
        rsrc = to_mac(rsrc)
    if isinstance(typ, str):
        typ = to_mac(typ)
    if isinstance(creator, str):
        creator = to_mac(creator)
    if not 1 <= len(name) <= 31 or b"\x00" in name:
        raise ProtoError("name")
    if len(typ) != 4 or len(creator) != 4:
        raise ProtoError("type")
    if not 0 <= int(flags) <= 65535:
        raise ProtoError("flags")
    if not mbin_forks_ok(len(data), len(rsrc)):
        raise ProtoError("too big")
    hdr = bytearray(MBIN_HDR)
    hdr[1] = len(name)
    hdr[2:2 + len(name)] = name
    hdr[65:69] = typ
    hdr[69:73] = creator
    hdr[73] = (int(flags) >> 8) & 0xFF
    hdr[101] = int(flags) & 0xFF
    _store16(hdr, 75, int(vpos))
    _store16(hdr, 77, int(hpos))
    _store16(hdr, 79, int(fldr))
    hdr[81] = 1 if locked else 0
    hdr[83:87] = struct.pack(">I", len(data))
    hdr[87:91] = struct.pack(">I", len(rsrc))
    hdr[91:95] = struct.pack(">I", int(created) & 0xFFFFFFFF)
    hdr[95:99] = struct.pack(">I", int(modified) & 0xFFFFFFFF)
    hdr[122] = 129
    hdr[123] = 129
    crc = binascii.crc_hqx(bytes(hdr[:124]), 0) & 0xFFFF
    hdr[124] = (crc >> 8) & 0xFF
    hdr[125] = crc & 0xFF
    return (bytes(hdr) + bytes(data) + (b"\x00" * mbin_pad(len(data))) +
            bytes(rsrc) + (b"\x00" * mbin_pad(len(rsrc))))


def macbinary_decode(blob):
    """Return (info, data_fork, resource_fork). Raises ProtoError."""
    if len(blob) < MBIN_HDR:
        raise ProtoError("macbinary")
    hdr = blob[:MBIN_HDR]
    if hdr[0] != 0:
        raise ProtoError("macbinary")
    n = hdr[1]
    if n < 1 or n > 63:
        raise ProtoError("macbinary")
    if hdr[74] != 0 or hdr[82] != 0:
        raise ProtoError("macbinary")
    if hdr[99] != 0 or hdr[100] != 0:
        raise ProtoError("macbinary")
    if hdr[120] != 0 or hdr[121] != 0:
        raise ProtoError("macbinary")
    if hdr[122] != 129 or hdr[123] != 129:
        raise ProtoError("macbinary")
    crc = binascii.crc_hqx(hdr[:124], 0) & 0xFFFF
    if hdr[124] != ((crc >> 8) & 0xFF) or hdr[125] != (crc & 0xFF):
        raise ProtoError("macbinary")
    if b"\x00" in hdr[2:2 + n]:
        raise ProtoError("macbinary")
    data_len = struct.unpack(">I", hdr[83:87])[0]
    rsrc_len = struct.unpack(">I", hdr[87:91])[0]
    if not mbin_total_ok(data_len, rsrc_len, len(blob)):
        raise ProtoError("macbinary")
    data_at, data_end, rsrc_at, rsrc_end, _total = mbin_layout(data_len, rsrc_len)
    data = blob[data_at:data_end]
    rsrc = blob[rsrc_at:rsrc_end] if rsrc_len else b""
    if len(data) != data_len or len(rsrc) != rsrc_len:
        raise ProtoError("macbinary")
    info = {
        "name": hdr[2:2 + n],
        "type": hdr[65:69],
        "creator": hdr[69:73],
        "flags": (hdr[73] << 8) | hdr[101],
        "vpos": _load16s(hdr, 75),
        "hpos": _load16s(hdr, 77),
        "fldr": _load16s(hdr, 79) & 0xFFFF,
        "locked": 1 if hdr[81] else 0,
        "data_len": data_len,
        "rsrc_len": rsrc_len,
        "created": struct.unpack(">I", hdr[91:95])[0],
        "modified": struct.unpack(">I", hdr[95:99])[0],
    }
    return info, data, rsrc


def mac_leaf(path):
    leaf = b""
    for part in path.split(b":"):
        if part:
            leaf = part
    if not leaf or len(leaf) > 31 or b"\x00" in leaf:
        raise ProtoError("name")
    return leaf


def _script_text(raw):
    if isinstance(raw, bytes):
        return raw.decode("latin-1"), True
    return raw, False


def _wire_bytes(text, script):
    if script:
        return text.encode("latin-1")
    return to_mac(text)


def _host_path(text, script):
    if script:
        return text.encode("latin-1").decode("utf-8", "surrogateescape")
    return text


def tokenize_str(line):
    toks = []
    i = 0
    n = len(line)
    while i < n:
        while i < n and line[i] in ("\t", " "):
            i += 1
        if i >= n:
            break
        if line[i] == '"':
            i += 1
            buf = []
            while i < n and line[i] != '"':
                if line[i] == "\\" and i + 1 < n:
                    i += 1
                buf.append(line[i])
                i += 1
            if i < n and line[i] == '"':
                i += 1
            toks.append("".join(buf))
        else:
            j = i
            while j < n and line[j] not in ("\t", " "):
                j += 1
            toks.append(line[i:j])
            i = j
    return toks


def quote_token(text):
    if text and not any(ord(c) <= 32 or c in '"\\' for c in text):
        return text
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def _is_command_token(tok):
    if not tok or any(c.isspace() for c in tok):
        return False
    if tok.startswith("@") or "=" in tok or ":" in tok:
        return False
    return tok.lower() in COMMANDS


def group_argv(args):
    """Join shell words of one file command. Other words stay separate."""
    out = []
    i = 0
    while i < len(args):
        word = args[i]
        if any(c.isspace() for c in word):
            out.append(word)
            i += 1
            continue
        if word.lower() in ("download_file", "upload_file", "get_file_info",
                            "create_folder", "copy_file", "delete_file"):
            j = i + 1
            while j < len(args) and not _is_command_token(args[j]):
                j += 1
            out.append(" ".join(quote_token(args[k]) for k in range(i, j)))
            i = j
            continue
        if word.lower() == "execute_applescript":
            j = i + 1
            while j < len(args) and not _is_command_token(args[j]):
                j += 1
            if j == i + 1:
                out.append(word)
            else:
                source = " ".join(args[i + 1:j])
                out.append(word + " " + quote_token(source))
            i = j
            continue
        out.append(word)
        i += 1
    return out


def plan_transfer(raw):
    """Describe an @ download or upload. None when the line is a raw command.

    The local path is not part of the wire text. OFFSET, TOTAL, and LENGTH
    on an @ transfer are refused: the client owns the chunks.
    """
    text, script = _script_text(raw)
    toks = tokenize_str(text.strip())
    if not toks:
        return None
    cmd = toks[0].lower()
    if cmd not in ("download_file", "upload_file"):
        return None
    if not any(tok.startswith("@") for tok in toks[1:]):
        return None
    args = []
    keys = []
    local = None
    for tok in toks[1:]:
        if tok.startswith("@"):
            if local is not None:
                raise ProtoError("one local path")
            if len(tok) < 2:
                raise ProtoError("local path")
            local = _host_path(tok[1:], script)
            continue
        eq = tok.find("=")
        key = tok[:eq] if eq > 0 else ""
        if eq > 0 and key.isalpha():
            keys.append((key, tok[eq + 1:]))
        else:
            args.append(tok)
    if local is None or len(args) != 1:
        raise ProtoError(cmd)
    mac = _wire_bytes(args[0], script)
    extra = []
    typ = None
    creator = None
    flags = None
    rsrc = None
    overwrite = False
    for key, val in keys:
        name = key.upper()
        if name in ("OFFSET", "TOTAL", "LENGTH"):
            raise ProtoError("the host sends " + name)
        if cmd == "upload_file" and name == "TYPE":
            typ = _wire_bytes(val, script)
            if len(typ) != 4:
                raise ProtoError("type")
        elif cmd == "upload_file" and name == "CREATOR":
            creator = _wire_bytes(val, script)
            if len(creator) != 4:
                raise ProtoError("creator")
        elif cmd == "upload_file" and name == "FLAGS":
            if not val.isdigit() or int(val) > 65535:
                raise ProtoError("flags")
            flags = int(val)
        elif cmd == "upload_file" and name == "RSRC":
            if not val.startswith("@") or len(val) < 2:
                raise ProtoError("rsrc")
            rsrc = _host_path(val[1:], script)
        elif cmd == "upload_file" and name == "OVERWRITE":
            if val not in ("0", "1"):
                raise ProtoError("overwrite")
            overwrite = val == "1"
        else:
            extra.append((_wire_bytes(key, script), _wire_bytes(val, script)))
    return {
        "op": "download" if cmd == "download_file" else "upload",
        "cmd": _wire_bytes(toks[0], script),
        "mac": mac,
        "local": local,
        "extra": extra,
        "type": typ,
        "creator": creator,
        "flags": flags,
        "rsrc": rsrc,
        "overwrite": overwrite,
    }


SCRIPT_MAX = 4096


def plan_script(raw):
    """Describe an execute_applescript body. None when it stays one argument.

    A one-line source is left for prepare_command, which quotes it.
    A newline in that argument, or @path, is a LEN body of at most 4096
    bytes. @path is read as raw bytes. The Mac expects MacRoman.
    """
    text, script = _script_text(raw)
    toks = tokenize_str(text.strip())
    if len(toks) != 2 or toks[0].lower() != "execute_applescript":
        return None
    arg = toks[1]
    cmd = _wire_bytes(toks[0], script)
    if arg.startswith("@"):
        if len(arg) < 2:
            raise ProtoError("local path")
        body = _read_capped(_host_path(arg[1:], script), SCRIPT_MAX)
        return {"cmd": cmd, "body": body}
    if "\n" in arg or "\r" in arg:
        body = _wire_bytes(arg, script)
        if len(body) > SCRIPT_MAX:
            raise ProtoError("too big")
        return {"cmd": cmd, "body": body}
    return None


def _read_capped(path, cap):
    size = os.path.getsize(path)
    if size > cap:
        raise ProtoError("too big")
    with open(path, "rb") as handle:
        return handle.read()


def upload_blob(plan):
    raw = _read_capped(plan["local"], MBIN_STREAM_MAX)
    if plan["local"].lower().endswith(".bin"):
        try:
            macbinary_decode(raw)
            return raw
        except ProtoError:
            pass
    rsrc = b""
    if plan["rsrc"]:
        rsrc = _read_capped(plan["rsrc"], MBIN_MAX)
    return macbinary_encode(
        mac_leaf(plan["mac"]),
        raw,
        rsrc,
        plan["type"] or b"????",
        plan["creator"] or b"????",
        flags=0 if plan["flags"] is None else plan["flags"],
    )


def write_download(local, blob):
    info, data, rsrc = macbinary_decode(blob)
    if local.lower().endswith(".bin"):
        with open(local, "wb") as handle:
            handle.write(blob)
        return info
    with open(local, "wb") as handle:
        handle.write(data)
    if rsrc:
        with open(local + ".rsrc", "wb") as handle:
            handle.write(rsrc)
    return info


def _need_key(keys, name):
    if name not in keys or keys[name] == "":
        raise ProtoError("missing " + name)
    word = keys[name].split()[0]
    if not word.isdigit():
        raise ProtoError("bad " + name)
    return int(word)


def _show(head, extra, log_path):
    print(head + extra)
    log_write(log_path, head + extra)


def _show_reply(reply, body, log_path, note):
    head = "TD1 %d %s %s %s" % (
        reply["seq"], "OK" if reply["ok"] else "ERR", reply["code"], reply["text"])
    extra = ""
    if note:
        extra += "\n" + note
    elif body and b"\x00" in body:
        extra += "\n[%d body bytes]" % len(body)
    elif body:
        extra += "\n" + from_mac(body).replace("\r", "\n")
    for key, val in reply["keys"].items():
        extra += "\n  %s %s" % (key, val)
    _show(head, extra, log_path)


def run_transfer(sock, seq, plan, timeout, log_path):
    """Send one @ transfer. Returns (next_seq, status)."""
    status = 0
    if plan["op"] == "download":
        parts = []
        offset = 0
        total = None
        while True:
            keys = [(b"OFFSET", b"%d" % offset), (b"LENGTH", b"%d" % CHUNK)]
            keys.extend(plan["extra"])
            frame = assemble_command(plan["cmd"], [plan["mac"]], keys)
            deadline = time.time() + timeout
            send_frame(sock, seq, frame)
            reply, chunk = read_reply(sock, deadline)
            seq += 1
            _show_reply(reply, chunk, log_path, None)
            if not reply["ok"]:
                return seq, 1
            got = _need_key(reply["keys"], "OFFSET")
            nbytes = _need_key(reply["keys"], "BYTES")
            tot = _need_key(reply["keys"], "TOTAL")
            eof = reply["keys"].get("EOF", "")
            if got != offset or len(chunk) != nbytes:
                raise ProtoError("short chunk")
            if tot > MBIN_STREAM_MAX:
                raise ProtoError("too big")
            if total is None:
                total = tot
            elif total != tot:
                raise ProtoError("total changed")
            if nbytes == 0 and eof != "1":
                raise ProtoError("empty chunk")
            parts.append(chunk)
            offset += nbytes
            if eof == "1" or offset >= total:
                break
        blob = b"".join(parts)
        if len(blob) != total:
            raise ProtoError("short download")
        info = write_download(plan["local"], blob)
        note = "wrote %s (%d bytes, data %d, resource %d)" % (
            plan["local"], len(blob), info["data_len"], info["rsrc_len"])
        _show(note, "", log_path)
        return seq, status
    blob = upload_blob(plan)
    if len(blob) < MBIN_HDR or len(blob) > MBIN_STREAM_MAX:
        raise ProtoError("size")
    macbinary_decode(blob)
    offset = 0
    ow = b"1" if plan["overwrite"] else b"0"
    total = len(blob)
    while offset < total:
        chunk = blob[offset:offset + CHUNK]
        keys = [
            (b"OFFSET", b"%d" % offset),
            (b"TOTAL", b"%d" % total),
            (b"OVERWRITE", ow),
        ]
        keys.extend(plan["extra"])
        frame = assemble_command(plan["cmd"], [plan["mac"]], keys, chunk)
        deadline = time.time() + timeout
        send_frame(sock, seq, frame)
        reply, body = read_reply(sock, deadline)
        seq += 1
        _show_reply(reply, body, log_path, None)
        if not reply["ok"]:
            return seq, 1
        got = _need_key(reply["keys"], "OFFSET")
        if got != offset + len(chunk):
            raise ProtoError("offset")
        offset += len(chunk)
        eof = reply["keys"].get("EOF", "")
        if offset >= total and eof != "1":
            raise ProtoError("upload incomplete")
        if eof == "1":
            break
    return seq, status


def run_commands(sock, token, commands, timeout, log_path, no_bye):
    deadline = time.time() + timeout
    send_frame(sock, 0, b"HELLO " + quote_arg(to_mac(token)) + b"\r.\r")
    reply, body = read_reply(sock, deadline)
    show = "HELLO %s %s %s" % ("OK" if reply["ok"] else "ERR", reply["code"], reply["text"])
    for k, v in reply["keys"].items():
        show += "\n  %s %s" % (k, v)
    print(show)
    log_write(log_path, show)
    if not reply["ok"]:
        return 1
    status = 0
    seq = 1
    sent_bye = False
    for raw in commands:
        if isinstance(raw, str) and not raw.strip():
            continue
        if isinstance(raw, bytes) and not raw.strip():
            continue
        plan = plan_transfer(raw)
        if plan:
            seq, st = run_transfer(sock, seq, plan, timeout, log_path)
            if st:
                status = 1
            continue
        scripted = plan_script(raw)
        if scripted:
            command_body = assemble_command(scripted["cmd"], [], [], scripted["body"])
            png = None
        else:
            line = raw if isinstance(raw, bytes) else to_mac(raw)
            if not line.strip():
                continue
            command_body, png = prepare_command(line)
        if command_body.lower().startswith(b"bye"):
            sent_bye = True
        deadline = time.time() + timeout
        send_frame(sock, seq, command_body)
        reply, body = read_reply(sock, deadline)
        head = "TD1 %d %s %s %s" % (reply["seq"], "OK" if reply["ok"] else "ERR", reply["code"], reply["text"])
        extra = ""
        if png and reply["ok"]:
            pixels_to_png(png.decode("utf-8", "surrogateescape"), reply["keys"], body)
            extra = "\nwrote %s (%d bytes)" % (png.decode("utf-8", "surrogateescape"), len(body))
        elif body and not png:
            if b"\x00" in body:
                extra = "\n[%d body bytes]" % len(body)
            else:
                extra = "\n" + from_mac(body).replace("\r", "\n")
        for k, v in reply["keys"].items():
            extra += "\n  %s %s" % (k, v)
        print(head + extra)
        log_write(log_path, head + extra)
        if not reply["ok"]:
            status = 1
        seq += 1
    if not no_bye and not sent_bye:
        deadline = time.time() + timeout
        send_frame(sock, seq, b"bye\r.\r")
        reply, body = read_reply(sock, deadline)
        line = "bye %s %s" % ("OK" if reply["ok"] else "ERR", reply["text"])
        print(line)
        log_write(log_path, line)
    return status


def connect_args(args):
    if args.listen is not None and args.connect:
        raise ProtoError("use either --listen or --connect")
    if args.listen is None and not args.connect:
        raise ProtoError("need --listen PORT or --connect HOST:PORT")
    if args.listen is not None:
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("0.0.0.0", args.listen))
        srv.listen(1)
        srv.settimeout(args.timeout)
        print("listening on %d" % args.listen, file=sys.stderr)
        try:
            conn, addr = srv.accept()
        finally:
            srv.close()
        print("agent %s:%d" % addr, file=sys.stderr)
        return conn
    host, _, port_s = args.connect.rpartition(":")
    if not host or not port_s:
        raise ProtoError("--connect needs HOST:PORT")
    conn = socket.create_connection((host, int(port_s)), args.timeout)
    return conn


def load_script(path):
    raw = open(path, "rb").read()
    raw = raw.replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    lines = []
    for line in raw.split(b"\n"):
        line = line.strip()
        if not line or line.startswith(b"#"):
            continue
        lines.append(line)
    return lines


def read_png_rgb(path):
    data = open(path, "rb").read()
    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ProtoError("not a png")
    i = 8
    w = h = None
    idat = bytearray()
    while i + 12 <= len(data):
        n = struct.unpack(">I", data[i:i + 4])[0]
        tag = data[i + 4:i + 8]
        chunk = data[i + 8:i + 8 + n]
        i += 12 + n
        if tag == b"IHDR":
            w, h, depth, color, _comp, _filt, _inter = struct.unpack(">IIBBBBB", chunk)
            if depth != 8 or color != 2:
                raise ProtoError("png is not 8-bit rgb")
        elif tag == b"IDAT":
            idat.extend(chunk)
        elif tag == b"IEND":
            break
    raw = zlib.decompress(bytes(idat))
    stride = 1 + w * 3
    if len(raw) < h * stride:
        raise ProtoError("png short")
    rgb = bytearray()
    for y in range(h):
        row = raw[y * stride:(y + 1) * stride]
        if row[0] != 0:
            raise ProtoError("png filter")
        rgb.extend(row[1:])
    return w, h, bytes(rgb)


def self_test():
    # U+0083 is not a MacRoman character; the byte must pass through.
    # U+00C9 is MacRoman 0x83 (E acute).
    assert to_mac("\u0083") == b"\x83"
    assert to_mac("\u00c9") == b"\x83"
    assert to_mac(b"HD:") == b"HD:"
    body, png = prepare_command(to_mac('screenshot 1 2 3 4 shot.png'))
    assert png == b"shot.png"
    assert body.lower().startswith(b"screenshot ")
    assert b"shot.png" not in body
    body, png = prepare_command(b"screenshot FMT=raw out.PNG")
    assert png.lower().endswith(b".png")
    assert b"FMT raw" in body
    body, png = prepare_command(b"screenshot 0 0 64 48 STEP=4 MAXW=40 MONO=1 shot.png")
    assert png == b"shot.png"
    assert b"STEP 4" in body and b"MAXW 40" in body and b"MONO 1" in body
    assert b"shot.png" not in body
    body, png = prepare_command(b"screenshot INDEXED=1 FMT=raw")
    assert png is None and b"INDEXED 1" in body and b"FMT raw" in body
    body, png = prepare_command(b"screen_sig")
    assert png is None and body.lower().startswith(b"screen_sig")
    body, png = prepare_command(b"wait_for_screen_change 5 SIG=56c61765")
    assert b"wait_for_screen_change 5" in body.lower()
    assert b"SIG 56c61765" in body
    body, png = prepare_command(b"wait_for_screen_change TIMEOUT=9 SIG=aabbccdd")
    assert b"TIMEOUT 9" in body and b"SIG aabbccdd" in body
    body, png = prepare_command(b"mouse_drag 10 20 30 40 8")
    assert body.lower().startswith(b"mouse_drag 10 20 30 40 8")
    body, png = prepare_command(b"key a CMD")
    assert body.lower().startswith(b"key a cmd")
    body, png = prepare_command(b"key s CMD SHIFT OPT CTRL")
    assert b"CMD" in body and b"SHIFT" in body and b"OPT" in body and b"CTRL" in body
    body, png = prepare_command(b'type_text "hello"')
    assert body.lower().startswith(b"type_text hello")
    body, png = prepare_command(b'type_text "say \\"hi\\"" CMD')
    assert b"type_text " in body.lower() and b"CMD" in body
    body, png = prepare_command(b'set_clipboard "hello world"')
    assert body.lower().startswith(b"set_clipboard ") and b'"hello world"' in body
    body, png = prepare_command(b"get_clipboard")
    assert body.lower().startswith(b"get_clipboard")
    body, png = prepare_command(b"activate_app SimpleText")
    assert png is None and body.lower().startswith(b"activate_app simpletext")
    body, png = prepare_command(b'open_document "HD:Documents:Read Me" "HD:Apps:SimpleText"')
    assert b'"HD:Documents:Read Me"' in body and b"HD:Apps:SimpleText" in body
    body, png = prepare_command(b"quit_app SimpleText")
    assert body.lower().startswith(b"quit_app simpletext")
    body, png = prepare_command(b"send_appleevent aevt quit SimpleText")
    assert body.lower().startswith(b"send_appleevent aevt quit simpletext")
    body, png = prepare_command(b"send_appleevent aevt oapp SIG=ttxt")
    assert b"SIG ttxt" in body and body.lower().startswith(b"send_appleevent aevt oapp")
    body, png = prepare_command(b"wait_for_process SimpleText 5 GONE=1")
    assert b"wait_for_process SimpleText 5" in body and b"GONE 1" in body
    body, png = prepare_command(b'wait_for_window "untitled" TIMEOUT=3 SCOPE=front')
    assert body.lower().startswith(b"wait_for_window untitled")
    assert b"TIMEOUT 3" in body and b"SCOPE front" in body
    enc, used = packbits_decode(bytes([0xFC, 0x41]), 5)
    assert enc == b"AAAAA" and used == 2
    enc, used = packbits_decode(bytes([2, 65, 66, 67]), 3)
    assert enc == b"ABC" and used == 4
    # 2x2 1-bit, left pixel of each row black, CLUT white/black, packbits.
    row = bytes([0x80])
    packed = bytes([0x00, 0x80])  # one literal
    clut = struct.pack(">HHH", 65535, 65535, 65535) + struct.pack(">HHH", 0, 0, 0)
    payload = clut + packed + packed
    keys = {
        "W": "2", "H": "2", "DEPTH": "1", "ROW": "1", "FMT": "packbits", "CLUT": "2",
        "STEP": "1", "MONO": "1", "INDEXED": "0",
    }
    write_path = "/tmp/trapdoor-self.png"
    pixels_to_png(write_path, keys, payload)
    pw, ph, rgb = read_png_rgb(write_path)
    assert (pw, ph) == (2, 2)
    assert rgb == b"\x00\x00\x00\xff\xff\xff" * 2
    # 8-bit indexed, STEP is already applied by the Mac. Index 1 is red.
    clut = struct.pack(">HHH", 0, 0, 0) + struct.pack(">HHH", 65535, 0, 0)
    pixels_to_png(write_path, {
        "W": "1", "H": "1", "DEPTH": "8", "ROW": "1", "FMT": "raw", "CLUT": "2",
        "STEP": "4", "INDEXED": "1", "SRCW": "4", "SRCH": "4",
    }, clut + b"\x01")
    pw, ph, rgb = read_png_rgb(write_path)
    assert (pw, ph) == (1, 1) and rgb == b"\xff\x00\x00"
    # 4-bit indexed: high nibble then low nibble, CLUT white then red.
    clut4 = struct.pack(">HHH", 65535, 65535, 65535) + struct.pack(">HHH", 65535, 0, 0)
    pixels_to_png(write_path, {
        "W": "2", "H": "1", "DEPTH": "4", "ROW": "1", "FMT": "raw", "CLUT": "2",
        "INDEXED": "1", "STEP": "2",
    }, clut4 + b"\x01")
    pw, ph, rgb = read_png_rgb(write_path)
    assert (pw, ph) == (2, 1) and rgb == b"\xff\xff\xff\xff\x00\x00"
    # 16-bit pure red and 32-bit pure blue. Direct colour, no CLUT.
    pixels_to_png(write_path, {
        "W": "1", "H": "1", "DEPTH": "16", "ROW": "2", "FMT": "raw", "CLUT": "0",
        "INDEXED": "0", "STEP": "1",
    }, bytes([0x7C, 0x00]))
    assert read_png_rgb(write_path)[2] == b"\xff\x00\x00"
    pixels_to_png(write_path, {
        "W": "1", "H": "1", "DEPTH": "32", "ROW": "4", "FMT": "raw", "CLUT": "0",
        "INDEXED": "0", "MONO": "0",
    }, bytes([0x00, 0x00, 0x00, 0xFF]))
    assert read_png_rgb(write_path)[2] == b"\x00\x00\xff"
    header = _parse_header([b"TD1 4 OK 0 pong", b"AGENT Trapdoor"])
    assert header["ok"] and header["seq"] == 4 and header["keys"]["AGENT"] == "Trapdoor"

    def parse_bytes(blob):
        pair = socket.socketpair()
        a, b = pair
        try:
            b.sendall(blob)
            b.shutdown(socket.SHUT_WR)
            return read_reply(a, time.time() + 2)
        finally:
            a.close()
            b.close()

    # BYTES is the count. LEN is only the body marker, after the keys.
    reply, body = parse_bytes(
        b"TD1 3 OK 0 get_clipboard\r"
        b"BYTES 9\rTYPE TEXT\rWHERE mem\r"
        b"LEN 9\r"
        b"from host.\r")
    assert reply["ok"] and reply["seq"] == 3 and reply["text"] == "get_clipboard"
    assert reply["keys"]["BYTES"] == "9"
    assert reply["keys"]["TYPE"] == "TEXT" and reply["keys"]["WHERE"] == "mem"
    assert "LEN" not in reply["keys"]
    assert body == b"from host"
    # Empty scrap: no LEN line at all.
    reply, body = parse_bytes(
        b"TD1 4 OK 0 get_clipboard\r"
        b"BYTES 0\rTYPE NONE\rWHERE none\r.\r")
    assert body == b"" and reply["keys"]["BYTES"] == "0"
    assert reply["keys"]["TYPE"] == "NONE" and reply["keys"]["WHERE"] == "none"
    assert "LEN" not in reply["keys"]
    # set_clipboard has BYTES and no body. A LEN key here would swallow TYPE.
    reply, body = parse_bytes(
        b"TD1 5 OK 0 set_clipboard\rBYTES 4\rTYPE TEXT\r.\r")
    assert body == b"" and reply["keys"]["BYTES"] == "4"
    assert reply["keys"]["TYPE"] == "TEXT"
    # A CR inside the body is payload, not a header line.
    reply, body = parse_bytes(
        b"TD1 6 OK 0 get_clipboard\r"
        b"BYTES 5\rTYPE TEXT\rWHERE file\r"
        b"LEN 5\r"
        b"ab\rcd.\r")
    assert body == b"ab\rcd" and reply["keys"]["WHERE"] == "file"

    # MacBinary II round trip. CRC matches binascii.crc_hqx.
    # Header bytes are also the C test's golden vector.
    golden = macbinary_encode(
        b"Hello", b"A", b"", b"TEXT", b"ttxt",
        flags=0x8001, vpos=-2, hpos=3, fldr=4, locked=1,
        created=0x01020304, modified=0x05060708)
    assert binascii.crc_hqx(golden[:124], 0) == int.from_bytes(golden[124:126], "big")
    assert golden[:128].hex() == (
        "000548656c6c6f00000000000000000000000000000000000000000000000000"
        "0000000000000000000000000000000000000000000000000000000000000000"
        "0054455854747478748000fffe00030004010000000001000000000102030405"
        "06070800000100000000000000000000000000000000000000008181070c0000"
    )
    info, data, rsrc = macbinary_decode(golden)
    assert data == b"A" and rsrc == b""
    assert info["name"] == b"Hello" and info["type"] == b"TEXT"
    assert info["creator"] == b"ttxt" and info["flags"] == 0x8001
    assert info["vpos"] == -2 and info["hpos"] == 3 and info["fldr"] == 4
    assert info["locked"] == 1
    assert info["created"] == 0x01020304 and info["modified"] == 0x05060708
    assert golden[128:] == b"A" + (b"\x00" * 127)
    for data_n in (0, 1, 128, 129):
        for rsrc_n in (0, 1, 200):
            payload = bytes((i * 3 + 1) & 0xFF for i in range(data_n))
            fork = bytes((i * 5 + 7) & 0xFF for i in range(rsrc_n))
            blob = macbinary_encode(
                b"Round", payload, fork, b"TEXT", b"ttxt",
                flags=0x2C00, vpos=-1, hpos=8, fldr=9, locked=0,
                created=100, modified=200)
            _at, data_end, rsrc_at, rsrc_end, total = mbin_layout(data_n, rsrc_n)
            assert len(blob) == total
            assert blob[data_end:rsrc_at] == b"\x00" * (rsrc_at - data_end)
            assert blob[rsrc_end:] == b"\x00" * (len(blob) - rsrc_end)
            assert binascii.crc_hqx(blob[:124], 0) == int.from_bytes(blob[124:126], "big")
            got, d2, r2 = macbinary_decode(blob)
            assert d2 == payload and r2 == fork
            assert got["flags"] == 0x2C00 and got["created"] == 100
            assert got["vpos"] == -1 and got["hpos"] == 8 and got["locked"] == 0
            parts = [blob[i:i + 100] for i in range(0, len(blob), 100)]
            assert b"".join(parts) == blob
            assert macbinary_decode(b"".join(parts))[1:] == (payload, fork)
            wide = [blob[i:i + CHUNK] for i in range(0, len(blob), CHUNK)]
            assert macbinary_decode(b"".join(wide))[1:] == (payload, fork)
    bad = bytearray(golden)
    bad[124] ^= 0xFF
    try:
        macbinary_decode(bytes(bad))
        raise AssertionError("bad crc")
    except ProtoError:
        pass
    commented = bytearray(golden)
    commented[99] = 1
    crc = binascii.crc_hqx(bytes(commented[:124]), 0) & 0xFFFF
    commented[124] = (crc >> 8) & 0xFF
    commented[125] = crc & 0xFF
    try:
        macbinary_decode(bytes(commented))
        raise AssertionError("comment")
    except ProtoError:
        pass

    framed, _png = prepare_command(b"upload_file HD:X", b"abc")
    assert framed == b"upload_file HD:X\rLEN 3\rabc.\r"
    head = framed.split(b"LEN 3\r", 1)[0]
    for line in head.split(b"\r"):
        if line:
            assert line.split(b" ")[0].upper() != b"LEN"
    try:
        prepare_command(b"upload_file HD:X LEN=9", b"abc")
        raise AssertionError("len key")
    except ProtoError:
        pass

    grouped = group_argv([
        "download_file", "HD:Folder:My File", "@/tmp/out.bin", "status"])
    assert grouped == [
        'download_file "HD:Folder:My File" @/tmp/out.bin', "status"]
    plan = plan_transfer(grouped[0])
    assert plan["op"] == "download" and plan["local"] == "/tmp/out.bin"
    assert plan["mac"] == b"HD:Folder:My File"
    wire = assemble_command(
        plan["cmd"], [plan["mac"]],
        [(b"OFFSET", b"0"), (b"LENGTH", b"4096")] + plan["extra"])
    assert b"/tmp/out.bin" not in wire and b"@" not in wire
    assert b'"HD:Folder:My File"' in wire
    assert b"OFFSET 0\r" in wire and b"LENGTH 4096\r" in wire
    assert b"LEN " not in wire
    try:
        plan_transfer('download_file "HD:A" @/tmp/x OFFSET=1')
        raise AssertionError("host offset")
    except ProtoError:
        pass
    try:
        plan_transfer('upload_file @/tmp/a "HD:B" TOTAL=10')
        raise AssertionError("host total")
    except ProtoError:
        pass
    try:
        plan_transfer("upload_file @/tmp/a HD:B LENGTH=4")
        raise AssertionError("host length")
    except ProtoError:
        pass
    plan = plan_transfer(
        'upload_file "@/tmp/my file.bin" "HD:Notes" '
        "TYPE=TEXT CREATOR=ttxt OVERWRITE=1 FLAGS=32769")
    assert plan["local"] == "/tmp/my file.bin"
    assert plan["mac"] == b"HD:Notes"
    assert plan["type"] == b"TEXT" and plan["creator"] == b"ttxt"
    assert plan["overwrite"] is True and plan["flags"] == 32769
    sample = macbinary_encode(b"Notes", b"hi", b"", b"TEXT", b"ttxt")
    up = assemble_command(plan["cmd"], [plan["mac"]], [
        (b"OFFSET", b"0"),
        (b"TOTAL", b"%d" % len(sample)),
        (b"OVERWRITE", b"1"),
    ], sample)
    assert b"TYPE" not in up and b"CREATOR" not in up and b"FLAGS" not in up
    assert b"my file.bin" not in up
    assert b"OVERWRITE 1\r" in up and b"TOTAL " in up and b"LEN " in up
    script = b'upload_file @/tmp/caf\xc3\xa9.bin "HD:N\x83tes"'
    plan = plan_transfer(script)
    assert plan["local"] == "/tmp/caf\u00e9.bin"
    assert plan["mac"] == b"HD:N\x83tes"
    plan = plan_transfer("download_file HD:A @/tmp/caf\u00e9.bin")
    assert plan["local"] == "/tmp/caf\u00e9.bin"
    assert plan_transfer(b"download_file HD:A OFFSET=0") is None
    assert plan_transfer("ls") is None

    wire, _png = prepare_command(b'execute_applescript "return 6 * 7"')
    assert b'execute_applescript "return 6 * 7"' in wire
    assert b"LEN " not in wire
    grouped = group_argv(["execute_applescript", "return 6 * 7", "ping"])
    assert grouped == ['execute_applescript "return 6 * 7"', "ping"]
    assert plan_script(grouped[0]) is None
    multiline = 'execute_applescript "return 1\nreturn 2"'
    planned = plan_script(multiline)
    assert planned is not None and planned["cmd"] == b"execute_applescript"
    assert planned["body"] == b"return 1\nreturn 2"
    framed = assemble_command(planned["cmd"], [], [], planned["body"])
    assert framed.startswith(b"execute_applescript\rLEN ")
    head, rest = framed.split(b"LEN ", 1)
    assert b"\n" not in head and b"return 2" not in head
    assert rest.endswith(b"\rreturn 1\nreturn 2.\r") or planned["body"] in framed
    assert b"LEN " in framed.split(planned["body"], 1)[0]
    import tempfile
    fd, path = tempfile.mkstemp()
    os.write(fd, b'return 1\rreturn 2\r')
    os.close(fd)
    try:
        planned = plan_script("execute_applescript @" + path)
        assert planned["body"] == b"return 1\rreturn 2\r"
        framed = assemble_command(planned["cmd"], [], [], planned["body"])
        assert framed.startswith(b"execute_applescript\rLEN ")
        assert b"@" not in framed.split(b"LEN ", 1)[0]
        big = path + ".big"
        with open(big, "wb") as handle:
            handle.write(b"x" * (SCRIPT_MAX + 1))
        try:
            plan_script("execute_applescript @" + big)
            raise AssertionError("script too big")
        except ProtoError:
            pass
        os.unlink(big)
    finally:
        os.unlink(path)
    try:
        plan_script('execute_applescript "' + ("x\n" * (SCRIPT_MAX + 1)) + '"')
        raise AssertionError("newline too big")
    except ProtoError:
        pass
    print("self-test ok")
    return 0


def main(argv):
    p = argparse.ArgumentParser(description="Talk to a Trapdoor agent.")
    p.add_argument("--listen", type=int, default=None, help="wait for a reverse connection on PORT")
    p.add_argument("--connect", default=None, help="HOST:PORT of a listening agent")
    p.add_argument("--token", default=DEFAULT_TOKEN)
    p.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT)
    p.add_argument("--script", default=None, help="MacRoman command file")
    p.add_argument("--log", default=None)
    p.add_argument("--no-bye", action="store_true")
    p.add_argument("--self-test", action="store_true")
    p.add_argument("commands", nargs="*")
    args = p.parse_args(argv)
    if args.self_test:
        return self_test()
    commands = []
    if args.script:
        commands.extend(load_script(args.script))
    commands.extend(group_argv(args.commands))
    sock = connect_args(args)
    try:
        sock.settimeout(args.timeout)
        return run_commands(sock, args.token, commands, args.timeout, args.log, args.no_bye)
    finally:
        try:
            sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        sock.close()


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (ProtoError, OSError, ValueError) as exc:
        print("error: %s" % exc, file=sys.stderr)
        sys.exit(1)

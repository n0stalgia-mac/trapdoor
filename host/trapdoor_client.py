#!/usr/bin/env python3
"""Trapdoor host client. Python 3 standard library only.

--listen PORT waits for the classic Mac to reverse-connect, then sends
TD1 0 HELLO. --connect HOST:PORT dials a listening agent. Commands are
extra arguments or lines in --script (the file is MacRoman). A trailing
*.png on a screenshot command is the local output path, not a wire
argument. KEY=value tokens become TD1 key lines
(screenshot FMT=raw STEP=2 MAXW=320 MONO=1, or
wait_for_screen_change TIMEOUT=5 SIG=0123abcd).

Paths are MacRoman. A Unicode code point below 256 that MacRoman cannot
encode is sent as that byte, so U+0083 is the byte 0x83.
"""

import argparse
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


def prepare_command(line):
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
    parts = [quote_arg(cmd)]
    for a in args:
        parts.append(quote_arg(a))
    body = b" ".join(parts) + b"\r"
    for k, v in keys:
        body += k + b" " + v + b"\r"
    body += b".\r"
    return body, png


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
    commands.extend(args.commands)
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

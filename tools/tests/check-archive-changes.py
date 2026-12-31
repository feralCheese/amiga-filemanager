#!/usr/bin/env python3
"""Changing existing archives (change changing-archives), checked on the PC.

Runs the real fm_zip.c, fm_lha.c and fm_arc.c in lhahost.exe (lha-host/) and
reads the results with readers written here, byte for byte, and with other
programs: Python's zipfile, tar (libarchive), delharc and lhasa.

  adding     files and drawers go into every test archive: the old bytes stay,
             the new contents are right
  removing   every entry of every test archive is deleted once and renamed once:
             all others are the same byte for byte
  commands   replace, trees, several changes at once, refusals, cancel
  failing    every single write, rename and delete fails: once with an error,
             once as a full disk, once as if the power went. Nothing that was
             in the archive before may be lost.

Usage: python check-archive-changes.py [adding] [removing] [commands] [failing]
(all by default; lha-host/build.sh first)
"""
import binascii
import concurrent.futures as cf
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = os.path.join(HERE, "lha-host")
EXE = os.path.join(HOST, "lhahost.exe")
REPO = os.path.abspath(os.path.join(HERE, "..", "..", "..", ".."))
DELHARC = os.path.join(REPO, "src-research", "delharc", "target", "release",
                       "examples", "extract_all.exe")
LHASA = os.path.join(HOST, "lhasa", "lhasa_x.exe")
CORPUS = os.path.join(REPO, "src-research", "lhasa", "test", "archives")
TAR = r"C:\Windows\System32\tar.exe"
fails = []
done = 0


def check(ok, what, *more):
    global done
    done += 1
    if not ok:
        fails.append(what)
        if len(fails) < 25:
            print("  FAIL " + what, *more)
    return ok


def run(args, cwd, **env):
    e = dict(os.environ, **{k: str(v) for k, v in env.items()})
    # (the C program sees the bytes of the ANSI code page)
    args = [a.encode("latin1").decode("cp1252") for a in args]
    r = subprocess.run([EXE] + args, cwd=cwd, capture_output=True, env=e)
    out = (r.stdout + r.stderr).decode("latin1")
    if "LEAK" in out or r.returncode not in (0, 1, 9):
        check(False, "leak or crash: %r %r" % (args, env), out[-200:])
    return r.returncode, out


# ---- readers -----------------------------------------------------------------

class Bad(Exception):
    pass


def zip_entries(b, strict=True):
    """[(name, everything that must stay the same)] in directory order."""
    at = b.rfind(b"PK\5\6")
    while at >= 0:
        if at + 22 > len(b):  # (cut off)
            at = b.rfind(b"PK\5\6", 0, at)
            continue
        n, size, off, cl = struct.unpack("<HIIH", b[at + 10:at + 22])
        if at + 22 + cl <= len(b) and off + size <= at and (
                not n or b[off:off + 4] == b"PK\1\2"):
            break
        at = b.rfind(b"PK\5\6", 0, at)
    if at < 0:
        raise Bad("no end record")
    if strict and at + 22 + cl != len(b):
        raise Bad("%d bytes behind the end" % (len(b) - at - 22 - cl))
    out = []
    p = off
    for _ in range(n):
        if b[p:p + 4] != b"PK\1\2":
            raise Bad("directory")
        nl, xl, cml = struct.unpack("<HHH", b[p + 28:p + 34])
        flags, = struct.unpack("<H", b[p + 8:p + 10])
        cs, = struct.unpack("<I", b[p + 20:p + 24])
        lho, = struct.unpack("<I", b[p + 42:p + 46])
        name = b[p + 46:p + 46 + nl]
        if b[lho:lho + 4] != b"PK\3\4":
            raise Bad("local header of %r" % name)
        ln, lx = struct.unpack("<HH", b[lho + 26:lho + 30])
        if b[lho + 30:lho + 30 + ln] != name:
            raise Bad("names differ: %r" % name)
        d = lho + 30 + ln + lx
        end = d + cs
        if flags & 8:
            end += 16 if b[end:end + 4] == b"PK\7\x08" else 12
        if end > off:
            raise Bad("data of %r" % name)
        out.append((name.decode("latin1").rstrip("/"), dict(
            head=b[p:p + 28], rest=b[p + 32:p + 42], name=name,
            extra=b[p + 46 + nl:p + 46 + nl + xl],
            note=b[p + 46 + nl + xl:p + 46 + nl + xl + cml],
            local=b[lho:lho + 26], lextra=b[lho + 30 + ln:d], data=b[d:end],
            method=struct.unpack("<H", b[p + 10:p + 12])[0],
            crc=struct.unpack("<I", b[p + 16:p + 20])[0],
            dir=name.endswith(b"/"))))
        p += 46 + nl + xl + cml
    if p != off + size:
        raise Bad("size of the directory")
    return out, b[at + 22:at + 22 + cl]


def lha_entries(b, strict=True):
    out = []
    p = 0
    while p < len(b) and b[p]:
        lev = b[p + 20]
        cs, us = struct.unpack("<II", b[p + 7:p + 15])
        name, path, note = b"", b"", b""
        if lev < 2:
            hs = b[p] + 2
            if sum(b[p + 2:p + hs]) & 255 != b[p + 1]:
                raise Bad("checksum")
            nl = b[p + 21]
            raw = b[p + 22:p + 22 + nl]
            name, _, note = raw.partition(b"\0")
            crc, = struct.unpack("<H", b[p + 22 + nl:p + 24 + nl])
            q = p + hs - 2 if lev else 0
            end = p + hs + cs
            data = p + hs
            sz = 2
        else:
            hs, = struct.unpack("<H", b[p:p + 2])
            sz = 2
            q = p + 24
            if lev == 3:
                hs, = struct.unpack("<I", b[p + 24:p + 28])
                sz, q = 4, p + 28
            crc, = struct.unpack("<H", b[p + 21:p + 23])
            if b[p + 23:p + 24] == b"K" and lev == 2:
                hs += 2
            end = p + hs + cs
            data = p + hs
        while q:
            x = int.from_bytes(b[q:q + sz], "little")
            q += sz
            if not x:
                break
            t, v = b[q], b[q + 1:q + x - sz]
            if t == 1:
                name = v
            elif t == 2:
                path = v.replace(b"\xff", b"/")
            elif t == 0x3f or t == 0x71:
                note = v
            q += x - sz
            if lev == 1:
                data = q
        if lev == 1:
            data += 2 if data != p + hs else 0
        if end > len(b):
            raise Bad("data")
        full = path + (b"/" if path and not path.endswith(b"/") and name
                       else b"") + name
        parts = [x for x in full.replace(b"\\", b"/").split(b"/")
                 if x not in (b"", b".")]
        out.append((b"/".join(parts).decode("latin1"), dict(
            raw=b[p:end], data=b[data:end], method=b[p + 2:p + 7], crc=crc,
            size=us, note=note.rstrip(b"\0"), dir=b[p + 2:p + 7] == b"-lhd-")))
        p = end
    if strict and p >= len(b):
        raise Bad("no end marker")
    return out, b""


def entries(path, strict=True):
    b = open(path, "rb").read()
    return (zip_entries if path.endswith(".zip") else lha_entries)(b, strict)


# ---- test archives -------------------------------------------------------------

rnd = random.Random(42)
TEXT = b"".join(b"Line %d of a text that can be packed.\n" % (i % 97)
                for i in range(400))
NOISE = bytes(rnd.getrandbits(8) for _ in range(9000))


def dos(y=1995, m=5, d=17, hh=13, mm=45, ss=12):
    return (hh << 11 | mm << 5 | ss >> 1), ((y - 1980) << 9 | m << 5 | d)


def make_zip(items, comment=b"", gap=b""):
    """items: dicts name, data; optional method, flags, extra, lextra, note,
    host, ext, desc (0, 12 or 16 bytes behind the data)."""
    body, cd = b"", b""
    for it in items:
        data = it.get("data", b"")
        method = it.get("method", 8 if data else 0)
        packed = data
        if method == 8:
            c = zlib.compressobj(9, zlib.DEFLATED, -15)
            packed = c.compress(data) + c.flush()
        crc = binascii.crc32(data)
        desc = it.get("desc", 0)
        flags = it.get("flags", 0) | (8 if desc else 0)
        t, d = dos()
        ex, lx = it.get("extra", b""), it.get("lextra", it.get("extra", b""))
        off = len(body)
        z = (0, 0, 0) if desc else (crc, len(packed), len(data))
        body += struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, flags, method, t, d,
                            *z, len(it["name"]), len(lx)) + it["name"] + lx + packed
        if desc:
            body += (b"PK\7\x08" if desc == 16 else b"") + struct.pack(
                "<III", crc, len(packed), len(data))
        body += gap
        cd += struct.pack("<IBBHHHHHIIIHHHHHII", 0x02014B50, 20,
                          it.get("host", 3), 20, flags, method, t, d, crc,
                          len(packed), len(data), len(it["name"]), len(ex),
                          len(it.get("note", b"")), 0, 0,
                          it.get("ext", 0o100644 << 16), off
                          ) + it["name"] + ex + it.get("note", b"")
    return body + cd + struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(items),
                                   len(items), len(cd), len(body),
                                   len(comment)) + comment


def uname(n):
    v = b"\1" + struct.pack("<I", binascii.crc32(n)) + n
    return struct.pack("<HH", 0x7075, len(v)) + v


def zips():
    N = lambda **k: k
    plain = [N(name=b"readme.txt", data=TEXT), N(name=b"noise.bin", data=NOISE),
             N(name=b"empty"), N(name=b"docs/", ext=0o040755 << 16),
             N(name=b"docs/a.txt", data=b"doc a\n"),
             N(name=b"docs/b.txt", data=b"doc b\n" * 50, note=b"a comment"),
             N(name=b"src/lib/x.c", data=b"int x;\n"),
             N(name=b"src/lib/y.c", data=b"int y;\n", method=0),
             N(name=b"src/main.c", data=TEXT[:3000])]
    z = {
        "plain": make_zip(plain),
        "comment": make_zip(plain, b"The comment of the archive.\r\n" * 9),
        "streamed": make_zip([dict(x, desc=16 if i % 2 else 12)
                              for i, x in enumerate(plain)]),
        "extras": make_zip([dict(x, extra=struct.pack("<HHIH", 0x5455, 6, i, 3)
                                 + uname(x["name"]),
                                 lextra=struct.pack("<HHIH", 0x5455, 6, i, 7)
                                 + uname(x["name"])
                                 + struct.pack("<HH", 0x7855, 700) + bytes(700))
                            for i, x in enumerate(plain)]),
        "odd": make_zip([N(name=b"secret", data=NOISE[:500], method=0, flags=1),
                         N(name=b"method99", data=NOISE[:900], method=99),
                         N(name=b"big.lzma", data=NOISE[:300], method=14),
                         N(name="gr\u00fc\u00dfe/\u00e4.txt".encode(), data=b"utf",
                           flags=0x800),
                         N(name=b"caf\xe9/men\xfc", data=b"latin", host=0, ext=0x20)]),
        "case": make_zip([N(name=b"readme", data=b"small"),
                          N(name=b"README", data=b"LARGE"),
                          N(name=b"Dir/one", data=b"1"),
                          N(name=b"dir/two", data=b"2")]),
        "twice": make_zip([N(name=b"same", data=b"first"),
                           N(name=b"other", data=b"x"),
                           N(name=b"same", data=b"second")]),
        "gaps": make_zip(plain, gap=NOISE[:1500]),
        "many": make_zip([N(name=b"d%02d/file%04d.txt" % (i % 23, i),
                            data=b"%d " % i * (i % 40)) for i in range(700)]),
        "none": make_zip([]),
    }
    return {k + ".zip": v for k, v in z.items()}


def crc16(d):
    c = 0
    for x in d:
        c ^= x
        for _ in range(8):
            c = c >> 1 ^ (0xA001 if c & 1 else 0)
    return c


def lha0(level, name, data, os_=b"A", note=b"", path=b"", unix=False):
    """One stored entry with a header of the given level."""
    t, d = dos()
    crc = crc16(data)
    m = b"-lh0-"
    if not name and not data:
        m = b"-lhd-"
    if level < 2:
        nm = name if level else (path.replace(b"/", b"\\") + b"\\" + name
                                 if path else name)
        if note:
            nm += b"\0" + note
        ext = b""
        if level == 1 and path:
            v = b"\2" + path.replace(b"/", b"\xff") + b"\xff"
            ext = struct.pack("<H", len(v) + 2) + v
        h = m + struct.pack("<II", len(data) + len(ext), len(data))
        h += struct.pack("<HH", t, d) + b"\x20" + bytes([level, len(nm)]) + nm
        h += struct.pack("<H", crc)
        if level:
            h += os_ + (ext + b"\0\0" if ext else b"\0\0")[:2]
            ext = ext[2:] + b"\0\0" if ext else b""
        n = len(h)
        return bytes([n, sum(h) & 255]) + h + ext + data
    ex = b""
    sz = 2 if level == 2 else 4
    P = "<H" if level == 2 else "<I"
    items = [(0, b"\0\0"), (1, name)] + ([(2, path.replace(b"/", b"\xff")
                                          + b"\xff")] if path else [])
    if note:
        items.append((0x3F, note))
    if unix:
        items += [(0x50, struct.pack("<H", 0o100640)), (0x51, b"\1\0\2\0")]
    sizes = [len(v) + 1 + sz for _, v in items] + [0]
    ex = struct.pack(P, sizes[0])
    for i, (k, v) in enumerate(items):
        ex += bytes([k]) + v + struct.pack(P, sizes[i + 1])
    fixed = m + struct.pack("<IIIBBH", len(data), len(data), 800000000, 0x20,
                            level, crc) + (b"U" if unix else os_)
    if level == 2:
        total = 2 + len(fixed) + len(ex)
        pad = b"\0" if total & 255 == 0 else b""
        h = struct.pack("<H", total + len(pad)) + fixed + ex + pad
        at = 24 + 2 + 1
    else:
        total = 2 + len(fixed) + 4 + len(ex)
        h = struct.pack("<H", 4) + fixed + struct.pack("<I", total) + ex
        at = 28 + 4 + 1
    c = crc16(h)
    h = h[:at] + struct.pack("<H", c) + h[at + 2:]
    return h + data


def lhas():
    a = {}
    for lev in range(4):
        a["level%d" % lev] = b"".join([
            lha0(lev, b"readme.txt", TEXT),
            lha0(lev, b"noted", b"abc", note=b"its comment"),
            lha0(lev, b"a.txt", b"doc a", path=b"docs"),
            lha0(lev, b"b.txt", NOISE[:2000], path=b"docs"),
            lha0(lev, b"x.c", b"int x;", path=b"src/lib"),
            lha0(lev, b"empty", b"")]) + b"\0"
    a["mixed"] = b"".join([lha0(i % 4, b"f%d" % i, b"%d" % i * i * 9,
                                path=b"p%d/q" % (i % 3)) for i in range(12)]) + b"\0"
    a["unix"] = lha0(2, b"u.txt", b"unix", path=b"home/me", unix=True) + lha0(
        2, b"v.txt", b"unix too", unix=True) + b"\0"
    a["case"] = lha0(1, b"readme", b"small") + lha0(1, b"README", b"LARGE") + b"\0"
    a["noend"] = lha0(1, b"one", b"1") + lha0(1, b"two", b"2")
    a["behind"] = lha0(1, b"one", b"1") + b"\0" + NOISE[:800]
    a["many"] = b"".join(lha0(1, b"file%04d" % i, b"%d " % i * (i % 40),
                              path=b"d%02d" % (i % 23)) for i in range(500)) + b"\0"
    a["none"] = b"\0"
    out = {k + ".lha": v for k, v in a.items()}
    fx = os.path.join(HERE, "lha-fixtures")
    for f in sorted(os.listdir(fx)):
        if f.endswith(".lzh"):
            out["fx_" + f] = open(os.path.join(fx, f), "rb").read()
    out["amiga_note.lha"] = open(os.path.join(HERE, "note-fixtures", "amiga.lha"),
                                 "rb").read()
    for f in ("larc333/lz5.lzs", "larc333/lzs.lzs", "lha213/lh5.lzh",
              "lharc113/lh1.lzh", "lha_amiga_122/lh1.lzh", "lha_amiga_212/lh5.lzh",
              "lha_amiga_212/subdir.lzh", "lha_os2_208/lh5.lzh",
              "lha_unix114i/lh5.lzh", "lha_unix114i/symlink.lzh", "lha255e/lh7.lzh",
              "unlha32/lh7.lzh", "lhark04d/lh7.lzh", "maclha_224/l2_lh5.lzh"):
        p = os.path.join(CORPUS, f)
        if os.path.exists(p):
            out["c_" + f.replace("/", "_").rsplit(".", 1)[0] + ".lzh"] = \
                open(p, "rb").read()
    return out


def listing(arch, cwd):
    rc, out = run(["list", arch], cwd)
    names = []
    for l in out.splitlines():
        p = l.rsplit(" ", 5)
        if len(p) == 6:
            names.append(p[0])
    return rc, names


def contents(arch, cwd):
    """What File Manager extracts: {name: bytes}, or None."""
    d = tempfile.mkdtemp(dir=cwd)
    rc, out = run(["extract", arch, os.path.basename(d)], cwd)
    got = {}
    for r, _, fs in os.walk(d):
        for f in fs:
            p = os.path.join(r, f)
            got[os.path.relpath(p, d).replace(os.sep, "/").encode(
                sys.getfilesystemencoding(), "replace").decode("latin1")] = \
                open(p, "rb").read()
    shutil.rmtree(d, ignore_errors=True)
    return rc, got, out


FILES = {"new.txt": TEXT[:5000], "new.bin": NOISE[:6000], "tiny": b"t",
         "nothing": b""}


def bench(tmp, name, data):
    d = tempfile.mkdtemp(dir=tmp)
    for k, v in FILES.items():
        open(os.path.join(d, k), "wb").write(v)
    ext = os.path.splitext(name)[1]
    a = "t" + ext
    open(os.path.join(d, a), "wb").write(data)
    return d, a


def left_over(d):
    return [f for f in os.listdir(d) if f.startswith("FileManager")]


def others_read(d, a, want, what):
    """Other programs read the archive; want: {name: contents} of new files."""
    p = os.path.join(d, a)
    if a.endswith(".zip"):
        try:
            with zipfile.ZipFile(p) as z:
                for n, c in want.items():
                    check(z.read(n) == c, what + ": zipfile reads " + n)
        except Exception as e:
            check(False, what + ": zipfile", e)
        r = subprocess.run([TAR, "-tf", p], capture_output=True)
        check(r.returncode == 0, what + ": tar lists it", r.stderr[:200])
        return
    for exe, key in ((DELHARC, "delharc"), (LHASA, "lhasa")):
        if key == "delharc" and "lhark" in what:
            continue  # it stops at LHark's own -lh7-, also in the original
        o = os.path.join(d, "o_" + key)
        shutil.rmtree(o, ignore_errors=True)
        os.makedirs(o)
        r = subprocess.run([exe, p, o], capture_output=True)
        for n, c in want.items():
            q = os.path.join(o, *n.split("/"))
            check(os.path.exists(q) and open(q, "rb").read() == c,
                  what + ": %s reads %s" % (key, n), r.stderr[-200:])


def same_entries(a, b):
    """The entries of a and b are the same, byte for byte, in this order."""
    return a == b


def adding(tmp, sets):
    def one(name, data):
        d, a = bench(tmp, name, data)
        p = os.path.join(d, a)
        old, note = entries(p, False)
        ops = ["add:new.txt=new.txt", "add:new.bin=Zz/deep/er.bin", "mkdir:Zz/dr",
               "add:nothing=nothing", "add:tiny=docs/tiny"]
        rc, out = run(["change", a] + ops, d)
        if not check(rc == 0, name + ": add", out[-300:]):
            return
        now, note2 = entries(p)
        b = open(p, "rb").read()
        check(now[:len(old)] == old and note2 == note, name + ": old entries stay")
        if a.endswith(".zip"):
            check(b[:len(data)] == data, name + ": old bytes stay")
        else:
            end = sum(len(e["raw"]) for _, e in old)
            check(b[:end] == data[:end], name + ": old bytes stay")
        check([n for n, _ in now[len(old):]]
              == ["new.txt", "Zz/deep/er.bin", "Zz/dr", "nothing", "docs/tiny"],
              name + ": new entries", [n for n, _ in now[len(old):]])
        want = {"new.txt": FILES["new.txt"], "Zz/deep/er.bin": FILES["new.bin"],
                "nothing": b"", "docs/tiny": b"t"}
        rc, got, out = contents(a, d)
        check(all(got.get(n) == c for n, c in want.items()),
              name + ": File Manager extracts them", out[-300:])
        others_read(d, a, want, name)
        # Once more: an archive that was added to.
        rc, out = run(["change", a, "cut:new.bin=cut", "add:tiny=again"], d)
        third, _ = entries(p)
        check(rc == 0 and third[:-1] == now and third[-1][0] == "again",
              name + ": add again, after a cancelled one", out[-200:])
        others_read(d, a, {"again": b"t", "new.txt": FILES["new.txt"]},
                    name + " twice")
        check(not left_over(d), name + ": nothing left over")
        shutil.rmtree(d, ignore_errors=True)
    return [(one, n, x) for n, x in sets.items()]


def removing(tmp, sets):
    def one(name, data):
        d, a = bench(tmp, name, data)
        p = os.path.join(d, a)
        old, note = entries(p, False)
        rc, lst = listing(a, d)
        names = [n for n in lst if not n.endswith("/")]
        if len(names) > 40:
            names = names[::len(names) // 40]
        for n in names:
            twice = [i for i, (m, _) in enumerate(old) if m == n]
            if not twice:
                continue  # (a name that File Manager changes for AmigaDOS)
            open(p, "wb").write(data)
            rc, out = run(["change", a, "del:" + n], d)
            if not check(rc == 0, "%s: delete %s" % (name, n), out[-200:]):
                continue
            now, note2 = entries(p)
            rest = [e for e in old if e[0] != n]
            up = n.rsplit("/", 1)[0] if "/" in n else ""
            while up and not any(m.lower() == up.lower()
                                 or m.lower().startswith(up.lower() + "/")
                                 for m, _ in rest):
                kept = [e for e in now if e[0] == up and e[1]["dir"]]
                check(len(kept) == 1, "%s: drawer %s stays" % (name, up))
                now = [e for e in now if e not in kept]
                break
            check(now == rest and note2 == note,
                  "%s: the rest stays without %s" % (name, n))
            open(p, "wb").write(data)
            to = (n.rsplit("/", 1)[0] + "/" if "/" in n else "") + "Another name"
            rc, out = run(["change", a, "mv:%s=%s" % (n, to)], d)
            if not check(rc == 0, "%s: rename %s" % (name, n), out[-200:]):
                continue
            now, note2 = entries(p)
            check(note2 == note and len(now) == len(old)
                  and all(x == y for i, (x, y) in enumerate(zip(now, old))
                          if i not in twice)
                  and all(now[i][0] == to and now[i][1]["data"] == old[i][1]["data"]
                          and now[i][1]["crc"] == old[i][1]["crc"]
                          and now[i][1]["note"] == old[i][1]["note"]
                          and now[i][1]["method"] == old[i][1]["method"]
                          for i in twice),
                  "%s: %s renamed, the rest stays" % (name, n))
        # Everything goes, one after the other.
        open(p, "wb").write(data)
        tops, seen = [], set()
        for x in lst:
            top, _, below = x.partition("/")
            if "/" not in x or top.lower() not in seen:
                tops.append(top)
            if "/" in x:
                seen.add(top.lower())
        rc, out = run(["change", a] + ["rm:" + n for n in dict.fromkeys(tops)], d)
        if lst and all("/" in x or x for x in lst):
            now, _ = entries(p)
            check(rc == 0 and not [n for n, e in now if e.get("method") != b"-lhd-"
                                   and not e["dir"]] or "PROT" in out,
                  name + ": all deleted", out[-200:], [n for n, _ in now][:5])
            rc, l2 = listing(a, d)
            check(rc == 0, name + ": an empty archive opens")
            rc, out = run(["change", a, "add:tiny=x"], d)
            check(rc == 0 and contents(a, d)[1].get("x") == b"t",
                  name + ": add to an empty archive", out[-200:])
        check(not left_over(d), name + ": nothing left over")
        shutil.rmtree(d, ignore_errors=True)
    return [(one, n, x) for n, x in sets.items()]


def commands(tmp, sets):
    jobs = []

    def case(name, ops, want, new=None, rc0=0, says=None, env=None, drawers=()):
        """want(old names) -> names afterwards, in any order."""
        def one(arch, data):
            d, a = bench(tmp, arch, data)
            p = os.path.join(d, a)
            old, _ = entries(p, False)
            rc, out = run(["change", a] + ops, d, **(env or {}))
            t = "%s: %s" % (arch, name)
            check((rc == 0) == (rc0 == 0), t + ": result", rc, out[-300:])
            if says:
                check(says in out, t + ": says " + says, out[-300:])
            now, _ = entries(p, False)
            w = want([n for n, _ in old])
            check(sorted(n for n, _ in now) == sorted(w), t + ": entries",
                  sorted(n for n, _ in now), sorted(w))
            if w == [n for n, _ in old] and rc0:
                check(open(p, "rb").read() == data, t + ": not one byte changed")
            keep = dict(old)
            for n, e in now:
                if n in keep and n not in (new or {}) and n in w:
                    check(e == keep[n], t + ": %s is the same" % n)
            got = contents(a, d)[1]
            for n, c in (new or {}).items():
                check(got.get(n) == c, t + ": contents of " + n)
            check(not left_over(d), t + ": nothing left over")
            shutil.rmtree(d, ignore_errors=True)
        for arch in ("plain.zip", "streamed.zip", "extras.zip", "level0.lha",
                     "level1.lha", "level2.lha", "level3.lha"):
            jobs.append((one, arch, sets[arch]))

    keep = lambda o: o
    T, B = FILES["new.txt"], FILES["new.bin"]
    case("replace", ["replace:new.bin=readme.txt"], keep, {"readme.txt": B})
    case("replace, other case", ["replace:new.bin=ReadMe.TXT"],
         lambda o: [n if n != "readme.txt" else "ReadMe.TXT" for n in o],
         {"ReadMe.TXT": B})
    case("add, replace, add", ["add:tiny=one", "replace:new.txt=docs/a.txt",
                               "add:new.bin=two", "stat:one", "stat:readme.txt"],
         lambda o: o + ["one", "two"], {"docs/a.txt": T, "one": b"t", "two": B},
         says="stat one: file 1 added 1")
    case("the same twice", ["replace:tiny=readme.txt", "replace:new.txt=readme.txt"],
         keep, rc0=1, says="EXISTS")
    case("an added one again", ["add:tiny=one", "replace:new.txt=one"],
         lambda o: o + ["one"], {"one": b"t"}, rc0=1, says="EXISTS")
    case("add where one is", ["add:tiny=readme.txt"], keep, rc0=1, says="EXISTS")
    case("tree", ["rm:docs"], lambda o: [n for n in o if not n.startswith("docs")])
    case("tree inside a drawer", ["rm:src/lib"],
         lambda o: [n for n in o if not n.startswith("src/lib")]
         + ([] if "src/main.c" in o else ["src"]))
    case("rename a drawer", ["mv:src=code"],
         lambda o: ["code" + n[3:] if n.startswith("src") else n for n in o],
         {"code/lib/x.c": None} and None)
    case("rename twice", ["mv:docs=x", "mv:src=docs", "mv:x=src"],
         lambda o: ["docs" + n[3:] if n.startswith("src") else
                    "src" + n[4:] if n.startswith("docs") else n for n in o])
    case("rename, then replace", ["mv:docs=x", "replace:tiny=x/a.txt"],
         lambda o: ["x" + n[4:] if n.startswith("docs") else n for n in o],
         {"x/a.txt": b"t"})
    case("rename, then delete", ["mv:docs=x", "del:x/a.txt", "stat:docs/b.txt",
                                 "stat:x/b.txt"],
         lambda o: ["x" + n[4:] if n.startswith("docs") else n for n in o
                    if n != "docs/a.txt"], says="stat docs/b.txt: NOTFOUND")
    case("move into a drawer", ["mv:readme.txt=docs/readme.txt"],
         lambda o: [n if n != "readme.txt" else "docs/readme.txt" for n in o])
    case("only the case", ["mv:docs=DOCS"],
         lambda o: ["DOCS" + n[4:] if n.startswith("docs") else n for n in o])
    case("rename onto another", ["mv:readme.txt=empty"], keep, rc0=1, says="EXISTS")
    case("drawer into itself", ["mv:docs=docs/in"], keep, rc0=1, says="NOTSUP")
    case("a full drawer", ["del:docs"], keep, rc0=1, says="NOTEMPTY")
    case("not there", ["del:nobody"], keep, rc0=1, says="NOTFOUND")
    case("cancelled", ["del:readme.txt", "mv:docs=x", "cancel"], keep)
    case("replace cancelled", ["replace:new.txt=readme.txt", "cancel"], keep)
    case("add, cancelled", ["add:tiny=one", "cancel"], lambda o: o + ["one"])
    case("add, replace, cancelled", ["add:tiny=one", "replace:new.txt=readme.txt",
                                     "cancel"], lambda o: o + ["one"])
    case("no room to delete", ["del:empty"], keep, rc0=1, says="ROOM", env={"FREE": 3})
    case("no room to replace", ["replace:tiny=readme.txt"], keep, rc0=1,
         says="ROOM", env={"FREE": 3})
    case("room to add", ["add:tiny=one"], lambda o: o + ["one"], {"one": b"t"},
         env={"FREE": 12})
    case("only looking", ["stat:docs"], keep, says="stat docs: drawer")

    def meanwhile(arch, data):
        d, a = bench(tmp, arch, data)
        rc, out = run(["change", a, "del:readme.txt", "other:"], d)
        check(rc and "INUSE" in out and not left_over(d)
              and open(os.path.join(d, a), "rb").read() == data + b"!",
              arch + ": changed by another program meanwhile", out[-200:])
        rc, out = run(["change", a] + ["rm:src", "mv:docs=x", "del:readme.txt"], d)
        shutil.rmtree(d, ignore_errors=True)
    def cut_off(arch, data):
        d, a = bench(tmp, arch, data)
        rc, out = run(["change", a, "del:noise.bin", "cut:new.bin=x"], d)
        check(rc and open(os.path.join(d, a), "rb").read() == data
              and not left_over(d), arch + ": a long entry cut off in a small "
              "archive", out[-200:])
        shutil.rmtree(d, ignore_errors=True)
    jobs.append((cut_off, "plain.zip", sets["plain.zip"]))
    jobs += [(meanwhile, n, sets[n]) for n in ("plain.zip", "level1.lha")]

    def refused(arch, data):
        d, a = bench(tmp, arch, data)
        for op in ("add:tiny=x", "del:readme.txt", "mkdir:x", "mv:readme.txt=x"):
            rc, out = run(["change", a, op], d)
            check(rc and open(os.path.join(d, a), "rb").read() == data,
                  "%s: %s refused, nothing changed" % (arch, op), out[-200:])
        check(not left_over(d), arch + ": nothing left over")
        shutil.rmtree(d, ignore_errors=True)
    z, l = sets["plain.zip"], sets["level1.lha"]
    cd = z.rindex(b"PK\5\6")
    off, = struct.unpack("<I", z[cd + 16:cd + 20])
    bad = {
        "short.zip": z[:-200], "text.zip": TEXT, "zero.zip": b"",
        "directory.zip": z[:z.index(b"PK\1\2", off + 4)] + b"XX"
        + z[z.index(b"PK\1\2", off + 4) + 2:],
        "offset.zip": z[:off + 42] + b"\xff\xff\xff\x7f" + z[off + 46:],
        "zip64.zip": z[:cd + 16] + b"\xff" * 4 + z[cd + 20:],
        "disks.zip": z[:cd + 4] + b"\1\0" + z[cd + 6:],
        "short.lha": l[:-300], "text.lha": TEXT, "zero.lha": b"",
        "header.lha": l[:len(lha0(1, b"readme.txt", TEXT)) + 9] + b"\xff"
        + l[len(lha0(1, b"readme.txt", TEXT)) + 10:],
        "zeros.lha": bytes(500)}
    jobs += [(refused, n, x) for n, x in bad.items()]

    def protected(arch, data):
        d, a = bench(tmp, arch, data)
        p = os.path.join(d, a)
        rc, out = run(["change", a, "rm:ro"], d)
        check(rc and "PROT" in out and open(p, "rb").read() == data,
              arch + ": a protected file in the drawer", out[-200:])
        rc, out = run(["change", a, "force:ro"], d)
        check(rc == 0 and [n for n, _ in entries(p)[0]] == ["free"],
              arch + ": force", out[-200:])
        shutil.rmtree(d, ignore_errors=True)
    jobs.append((protected, "protected.zip", make_zip([
        dict(name=b"free", data=b"1"), dict(name=b"ro/a", data=b"2"),
        dict(name=b"ro/b", data=b"3", ext=0o100444 << 16)])))
    ro = bytearray(lha0(1, b"b", b"3", path=b"ro"))
    ro[19] = 1  # AmigaDOS: not deletable
    ro[1] = sum(ro[2:2 + ro[0]]) & 255
    jobs.append((protected, "protected.lha", lha0(1, b"free", b"1")
                 + lha0(1, b"a", b"2", path=b"ro") + bytes(ro) + b"\0"))
    return jobs


def failing(tmp, sets):
    jobs = []
    commands = {
        "add": (["add:new.txt=n1", "mkdir:dd", "add:new.bin=n2"], None),
        "add small": (["add:tiny=n1"], None),
        "delete": (["del:readme.txt"], {"readme.txt"}),
        "tree and rename": (["rm:docs", "mv:src=code"], {"docs", "src"}),
        "replace": (["replace:new.bin=readme.txt"], {"readme.txt"}),
        "add, replace": (["add:tiny=n1", "replace:new.txt=readme.txt"],
                         {"readme.txt"}),
    }

    def one(arch, data, title, ops, touched, how, n, good):
        d, a = bench(tmp, arch, data)
        p = os.path.join(d, a)
        old, note = entries(p, False)
        rc, out = run(["change", a] + ops, d, FAIL="%d:%s" % (n, how))
        t = "%s: %s, %s at %d" % (arch, title, how, n)
        tmpf = left_over(d)
        if how != "stop":
            check(not tmpf or "INUSE" in out, t + ": nothing left over", tmpf)
        elif not check(rc == 9, t + ": stopped", rc, out[-200:]):
            return
        # Some file is a complete archive with all the old entries, or the
        # finished new one.
        states = []
        for f in [a] + tmpf:
            q = os.path.join(d, f)
            if not os.path.exists(q):
                continue
            c = f if f == a else "c%d%s" % (len(states), a[1:])
            if f != a:
                shutil.copy(q, os.path.join(d, c))
            try:
                now, note2 = entries(os.path.join(d, c), False)
            except (Bad, struct.error, IndexError) as e:
                now, note2 = None, None
            rcl, got, outl = contents(c, d)
            states.append((f, now, note2, rcl, got))
        ok = False
        for f, now, note2, rcl, got in states:
            if now is None or note2 != note or rcl:
                continue
            if now[:len(old)] == old and (how == "stop" or f == a):
                ok = True  # the old archive, perhaps with something added
                extra = now[len(old):]
                ok = all(got.get(m) in FILES.values() or e["dir"]
                         for m, e in extra)
            elif now == good:
                ok = True
        check(ok, t + ": an archive is left", [(f, now and [x for x, _ in now], r)
                                              for f, now, _, r, _ in states],
              out[-300:])
        if how != "stop":
            check(os.path.exists(p), t + ": under its own name")
            try:
                entries(p)  # nothing behind the end
            except Bad as e:
                # Too short for an end record: other programs must cope.
                b = open(p, "rb").read()
                check(b[:len(data)] == data
                      and len(b) - len(data) < 22 + len(note), t + ": the end", e)
                others_read(d, a, {n: c for n, c in contents(a, d)[1].items()}, t)
                r = subprocess.run(["unzip", "-tq", p], capture_output=True)
                check(r.returncode < 2, t + ": unzip", r.stdout[-200:])
            # and it goes on working
            FREE = run(["change", a, "add:tiny=later"], d)
            check(FREE[0] == 0 and contents(a, d)[1].get("later") == b"t",
                  t + ": can be changed afterwards", FREE[1][-200:])
        elif os.path.exists(p) and touched is None:
            rc, out = run(["change", a, "add:tiny=later"], d)
            ok = rc == 0
            if ok:
                now, _ = entries(p)
                ok = now[:len(old)] == old and now[-1][0] == "later"
            check(ok, t + ": the next change repairs it", out[-200:])
            others_read(d, a, {"later": b"t"}, t)
        shutil.rmtree(d, ignore_errors=True)

    for arch in ("plain.zip", "comment.zip", "level1.lha", "level2.lha"):
        for title, (ops, touched) in commands.items():
            d, a = bench(tmp, arch, sets[arch])
            rc, out = run(["change", a] + ops, d)
            if not check(rc == 0, "%s: %s" % (arch, title), out[-200:]):
                continue
            count = int(out.split("disk changes:")[1].split()[0])
            good, _ = entries(os.path.join(d, a))
            for how in ("error", "full", "stop"):
                for n in range(1, count + 1):
                    jobs.append((one, arch, sets[arch], title, ops, touched, how,
                                 n, good))
    return jobs


def main():
    sys.stdout.reconfigure(errors="backslashreplace")
    want = sys.argv[1:] or ["adding", "removing", "commands", "failing"]
    sets = dict(zips(), **lhas())
    tmp = tempfile.mkdtemp(prefix="fmarc_")
    try:
        with cf.ThreadPoolExecutor(12) as ex:
            for w in want:
                n0, f0 = done, len(fails)
                jobs = globals()[w](tmp, sets)
                for f in [ex.submit(*j) for j in jobs]:
                    f.result()
                print("%s: %d checks, %d failed" % (w, done - n0,
                                                    len(fails) - f0), flush=True)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("PASS" if not fails else "%d FAILED" % len(fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())

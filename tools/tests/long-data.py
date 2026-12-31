"""Files whose names begin alike, for t-card.ps1 -Long, and their check
(change memory-and-long-names).

long-data.py make DIR       adds to DIR: data/L/L.zip, L.lha, N.lha (for CARD:),
                            data/ol, data/oz; longdisk/ (the drive LONG:);
                            dH.adf, dI.adf: empty FFS and long-name FFS
                            floppies called FFS and LNFS
long-data.py check WHERE ORIG [+path[=text]] [-path] ...
    WHERE against ORIG (floppy images or folders; ORIG "-": empty): the
    objects named, and only they, may have come (+, with this text) or gone.
    A drawer's text is DIR. A name ending in "*" stands for any one object that begins so.
"""
import os
import shutil
import struct
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from adfdisk import Disk  # noqa: E402

P = 'A_name_that_is_31_characters_lo'  # exactly 31
ONE, TWO = P + 'ng_and_then_some.txt', P + 'ng_second_file.txt'
BOX = 'A_drawer_whose_name_is_too_long_as_well'
BOX2 = 'A_drawer_whose_name_is_too_long_number_two'
N106 = ('N106_' + 'abcdefghi_' * 11)[:102] + '.txt'
ALL = {P: 'SHORT', ONE: 'LONGONE', TWO: 'LONGTWO', 'plain.txt': 'PLAIN',
       BOX + '/inside.txt': 'INSIDE', BOX2 + '/inside2.txt': 'INSIDE2'}
PAIR = {P: 'SHORT', ONE: 'LONGONE'}
DEEP = '/'.join(['deep', 'x' * 56, 'y' * 56, 'z' * 56])
DISK = {'all': ALL, 'one': PAIR, 'two': PAIR, 'out': {'x': 'x'},
        'big': {N106: 'N106'},
        'icon': {ONE: 'LONGONE', ONE + '.info': 'ICON'},
        DEEP: {'file': 'DEEPFILE'}}


def crc16(d):
    c = 0
    for b in d:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return c


def lha(files):
    o = b''
    for n, d in files.items():
        n, d = n.replace('/', '\\').encode(), d.encode()
        h = b'-lh0-' + struct.pack('<LLHHBB', len(d), len(d), 0x6000, 0x1A6C,
                                   0x20, 0) + bytes([len(n)]) + n \
            + struct.pack('<H', crc16(d))
        o += bytes([len(h), sum(h) & 255]) + h + d
    return o + b'\0'


def floppy(kind, name):
    """An empty, formatted 880K floppy with DOS type DOS\\kind."""
    d = bytearray(1760 * 512)
    d[0:4] = b'DOS' + bytes([kind])
    r = bytearray(512)
    struct.pack_into('>L', r, 0, 2)
    struct.pack_into('>L', r, 12, 72)
    struct.pack_into('>l', r, 312, -1)
    struct.pack_into('>L', r, 316, 881)
    for o in (420, 472, 484):
        struct.pack_into('>3L', r, o, 9000 + kind, 60, 0)
    r[432] = len(name)
    r[433:433 + len(name)] = name.encode()
    struct.pack_into('>L', r, 508, 1)
    struct.pack_into('>L', r, 20, -sum(struct.unpack('>128L', r)) & 0xFFFFFFFF)
    b = bytearray(512)
    bits = [1] * 1758  # blocks 2.. free
    bits[880 - 2] = bits[881 - 2] = 0
    for i, v in enumerate(bits):
        if v:
            o = 4 + i // 32 * 4
            struct.pack_into('>L', b, o,
                             struct.unpack_from('>L', b, o)[0] | 1 << i % 32)
    struct.pack_into('>L', b, 0, -sum(struct.unpack('>128L', b)) & 0xFFFFFFFF)
    d[880 * 512:881 * 512], d[881 * 512:882 * 512] = r, b
    return d


def put(base, files):
    for n, c in files.items():
        p = '\\\\?\\' + os.path.abspath(os.path.join(base, *n.split('/')))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'w', newline='') as f:
            f.write(c)


def make(out):
    d = os.path.join(out, 'data')
    for n in ('ol/x', 'oz/x', 'L/x'):
        put(d, {n: 'x'})
    with zipfile.ZipFile(os.path.join(d, 'L', 'L.zip'), 'w',
                         zipfile.ZIP_DEFLATED) as z:
        for n, c in ALL.items():
            zi = zipfile.ZipInfo(n, (1993, 3, 12, 12, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, c)
    with open(os.path.join(d, 'L', 'L.lha'), 'wb') as f:
        f.write(lha(ALL))
    # Nested as deep as listings go, for the stack (deep.txt).
    with open(os.path.join(d, 'L', 'N.lha'), 'wb') as f:
        f.write(lha({'a/b/c/d/f1': '1', 'a/b/c/d/f2': '2'}))
    shutil.rmtree(os.path.join(out, 'longdisk'), ignore_errors=True)
    for n, f in DISK.items():
        put(os.path.join(out, 'longdisk', *n.split('/')), f)
    for letter, kind, name in (('H', 1, 'FFS'), ('I', 7, 'LNFS')):
        with open(os.path.join(out, 'd%s.adf' % letter), 'wb') as f:
            f.write(floppy(kind, name))


class Floppy(Disk):
    """Also FFS data blocks and the names of DOS\\6 and DOS\\7."""
    def name(self, h):
        o = 328 if self.d[3] >= 6 else 432
        b = self.blk(h)
        return b[o + 1:o + 1 + b[o]].decode('latin1')

    def kids(self, n):
        for i in range(72):
            h = self.lng(n, 24 + 4 * i)
            while h:
                yield self.name(h), h
                h = self.lng(h, 496)

    def content(self, n):
        if not self.d[3] & 1:
            return super().content(n)
        size, h, out = self.size(n), n, b''
        while h and len(out) < size:
            for i in range(self.lng(h, 8)):
                out += self.blk(self.lng(h, 308 - 4 * i))
            h = self.lng(h, 504)
        return out[:size]


def read(where):
    if where == '-':
        return {}
    if os.path.isdir(where):
        out, root = {}, '\\\\?\\' + os.path.abspath(where)
        for p, ds, fs in os.walk(root):
            rel = os.path.relpath(p, root).replace('\\', '/')
            rel = '' if rel == '.' else rel + '/'
            for x in ds:
                out[rel + x] = 'DIR'
            for x in fs:
                if not x.endswith('.uaem') and x != '_UAEFSDB.___':
                    out[rel + x] = open(os.path.join(p, x),
                                        encoding='latin1').read()
        return out
    k = Floppy(where)
    return {p: 'DIR' if k.lng(n, 508) == 2 else k.content(n).decode('latin1')
            for p, n in k.walk()}


def check(where, orig, wants):
    now, was = read(where), read(orig)
    come = {p: t for p, t in now.items() if was.get(p) != t}
    gone = {p for p in was if p not in now}
    bad = []
    for w in wants:
        p, _, t = w[1:].partition('=')
        if w[0] == '-':
            if p in gone:
                gone.discard(p)
            else:
                bad.append(w)
            continue
        hit = [q for q in come if (q == p or p.endswith('*')
                                   and q.startswith(p[:-1]))
               and (not t or come[q] == t)]
        if hit:
            if p.endswith('*'):
                print('   ', p, 'is', hit[0])
            del come[hit[0]]
        else:
            bad.append(w)
    for w in bad:
        print('BAD not so:', w)
    for p in sorted(come):
        print('BAD came or changed: %s=%s' % (p, come[p][:40]))
    for p in sorted(gone):
        print('BAD gone:', p)
    n = len(bad) + len(come) + len(gone)
    print(os.path.basename(where), 'ok' if not n else '%d problems' % n)
    return n


if __name__ == '__main__':
    if sys.argv[1] == 'make':
        make(sys.argv[2])
    else:
        sys.exit(1 if check(sys.argv[2], sys.argv[3], sys.argv[4:]) else 0)

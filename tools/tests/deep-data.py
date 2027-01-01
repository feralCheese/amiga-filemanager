"""Deeply nested drawers (change deep-drawers), for t-card.ps1 -Disks L and
check-deep.py, and the check of what came of them.

deep-data.py make DIR        dL.adf, volume DEEP:
    zNN.zip lNN.lha   NN = 13 32 33: d01/d02/..., with a file in each: f01 ...
    tNN/              the same as drawers on the disk, NN = 04 13 33
    t100/             100 drawers called a, for deleting; also z100.zip, l100.lha
    one/z32.zip       alone in its drawer
    o1 ... o4         empty drawers, to copy into
deep-data.py check IMAGE PATH LEVELS
    the drawers d01/... are below PATH on the floppy, LEVELS of them and no
    more, each with its file and the file's text and date
"""
import datetime
import importlib.util
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from adfdisk import Disk  # noqa: E402


def module(name, f):
    sp = importlib.util.spec_from_file_location(name, os.path.join(HERE, f))
    m = importlib.util.module_from_spec(sp)
    sp.loader.exec_module(m)
    return m


def text(n):
    return b'level %d' % n


def names(levels):
    """(drawer path, file name) of each level."""
    p = ''
    for n in range(1, levels + 1):
        p += ('/' if p else '') + 'd%02d' % n
        yield p, 'f%02d' % n


def zip_bytes(levels):
    ca = module('ca', 'check-archive-changes.py')
    return ca.make_zip([dict(name=('%s/%s' % (p, f)).encode(), data=text(i + 1),
                             host=1, ext=0x0F << 16)
                        for i, (p, f) in enumerate(names(levels))])


def lha_bytes(levels):
    ca = module('ca', 'check-archive-changes.py')
    return b''.join(ca.lha0(1, f.encode(), text(i + 1), path=p.encode())
                    for i, (p, f) in enumerate(names(levels))) + b'\0'


def hundred(k):
    """t100 with 100 drawers a/a/... (and o1 ... o4), written into the image
    itself: the path is too long for the PC's programs."""
    bm = k.lng(880, 316)

    def block():
        for n in range(900, 1760):
            i, bit = bm * 512 + 4 + (n - 2) // 32 * 4, 1 << (n - 2) % 32
            v = struct.unpack('>L', k.d[i:i + 4])[0]
            if v & bit:
                k.d[i:i + 4] = struct.pack('>L', v & ~bit)
                return n
        sys.exit('no free block')

    def drawer(parent, name):
        n, h = block(), len(name)
        for c in name.upper().encode():
            h = (h * 13 + c) & 0x7FF
        slot = 24 + 4 * (h % 72)
        k.d[n * 512:n * 512 + 512] = bytes(512)
        k.put(n, 0, 2)
        k.put(n, 4, n)
        k.d[n * 512 + 432] = len(name)
        k.d[n * 512 + 433:n * 512 + 433 + len(name)] = name.encode()
        k.put(n, 496, k.lng(parent, slot))
        k.put(n, 500, parent)
        k.put(n, 508, 2)
        k.put(parent, slot, n)
        k.fix(n)
        k.fix(parent)
        return n

    for c in '1234':
        drawer(880, 'o' + c)
    n = drawer(880, 't100')
    for _ in range(100):
        n = drawer(n, 'a')
    k.d[bm * 512:bm * 512 + 4] = bytes(4)
    s = sum(struct.unpack('>128L', k.blk(bm)))
    k.d[bm * 512:bm * 512 + 4] = struct.pack('>L', -s & 0xFFFFFFFF)


def hundred_zip():
    ca = module('ca', 'check-archive-changes.py')
    return ca.make_zip([dict(name=b'a/' * 100 + b'f', data=b'x', host=1,
                             ext=0x0F << 16)])


def hundred_lha():
    ca = module('ca', 'check-archive-changes.py')
    return ca.lha0(1, b'f', b'x', path=b'/'.join([b'a'] * 100)) + b'\0'


def make(out):
    tw = module('tw', 'twin-disk.py')
    d = os.path.join(out, 'deep')
    files = {'zz': b'last'}
    for n in (13, 32, 33):
        files['z%d.zip' % n] = zip_bytes(n)
        files['l%d.lha' % n] = lha_bytes(n)
    files['one/z32.zip'] = zip_bytes(32)
    files['z100.zip'] = hundred_zip()
    files['l100.lha'] = hundred_lha()
    for n in (4, 13, 33):
        for i, (p, f) in enumerate(names(n)):
            files['t%02d/%s/%s' % (n, p, f)] = text(i + 1)
    for n, t in files.items():
        q = '\\\\?\\' + os.path.abspath(os.path.join(d, *n.split('/')))
        os.makedirs(os.path.dirname(q), exist_ok=True)
        with open(q, 'wb') as f:
            f.write(t)
    img = os.path.join(out, 'dL.adf')
    x = subprocess.run([tw.EXE2ADF, '-i', os.path.join(d, 'zz'), '-a', img,
                        '-l', 'DEEP', '-d', d], capture_output=True, text=True)
    if '[ERROR]' in x.stdout + x.stderr or not os.path.exists(img):
        sys.exit(x.stdout + x.stderr)
    k, b = Disk(img), 880 * 512
    k.d[b + 432] = 4
    k.d[b + 433:b + 463] = b'DEEP'.ljust(30, b'\0')
    k.fix(880)
    hundred(k)
    day = (datetime.date(1995, 5, 17) - datetime.date(1978, 1, 1)).days
    for p, n in list(k.walk()):
        if p[0] == 't':
            k.d[n * 512 + 420:n * 512 + 432] = struct.pack('>3l', day,
                                                           13 * 60 + 45, 600)
            k.fix(n)
    have = {p for p, _ in k.walk()}
    miss = [n for n in files if n not in have]
    if miss:
        sys.exit('not on the disk: %s' % miss[:4])
    with open(img, 'wb') as f:
        f.write(k.d)


def check(img, path, levels):
    k = Disk(img)
    have = {p.lower(): n for p, n in k.walk()}
    path = path.strip('/').lower()
    pre = path + '/' if path else ''
    bad = []
    want = list(names(levels))
    for i, (p, f) in enumerate(want):
        n = have.get(pre + p + '/' + f)
        if n is None:
            bad.append('no ' + f)
        elif k.content(n) != text(i + 1):
            bad.append('contents of ' + f)
        elif k.lng(n, 420) < 6000 or k.lng(n, 420) > 6400:
            bad.append('date of %s: day %d' % (f, k.lng(n, 420)))
    top = [p for p in have if (p + '/').startswith(pre + 'd01/')]
    if len(top) != 2 * levels:
        bad.append('%d objects, not %d' % (len(top), 2 * levels))
    print('%s %s: %s' % (os.path.basename(img), path or '(root)',
                         '; '.join(bad[:5]) if bad else '%d levels ok' % levels))
    return len(bad)


if __name__ == '__main__':
    if sys.argv[1] == 'make':
        make(sys.argv[2])
    else:
        sys.exit(1 if check(sys.argv[2], sys.argv[3], int(sys.argv[4])) else 0)

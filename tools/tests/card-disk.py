"""Data floppy for t-card.ps1 (change edit-file-comments), and its check.

card-disk.py stage DIR           files for exe2adf -d
card-disk.py mark IMAGE          volume CARD, comments, dates, protection
card-disk.py check IMAGE ORIG [name=comment ...]
    every object must have the comment given, or else a header block equal
    to ORIG's; dates and protection bits never change.
"""
import importlib.util
import os
import struct
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from adfdisk import Disk  # noqa: E402 (tools/adfdisk.py)
C79 = ''.join(chr(ord('0') + i % 10) for i in range(79))
EDIT = 'Final version, do not edit'
# One object to a drawer, so that "Select All" picks it.
FILES = {'a/report': EDIT, 'b/plain': '', 'l/long': C79, 'd/locked': 'keep out',
         'g/esc': EDIT, 'h/gadget': EDIT, 'i/max': '', 'j/mouse': EDIT,
         'k/tree': ''}

BOXES = ['e/box', 'm/box', 'n/box', 'o/box', 'p/box']


def stage(out):
    spec = importlib.util.spec_from_file_location(
        'mnf', os.path.join(HERE, 'make-note-fixtures.py'))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    for f in FILES:
        p = os.path.join(out, f)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        open(p, 'w', newline='').write('contents of ' + f + '\n')
    for b in BOXES:  # drawers that take a while to count
        for d in range(4):
            for i in range(9):
                p = os.path.join(out, b, 'd%d' % d, 'f%02d' % i)
                os.makedirs(os.path.dirname(p), exist_ok=True)
                open(p, 'w').write('x')
    tree = [('one/', '', ''), ('one/long', 'l', C79), ('two/', '', ''),
            ('two/none', 'n', '')]
    os.makedirs(os.path.join(out, 'f'))
    with open(os.path.join(out, 'f', 'X.lha'), 'wb') as f:
        for p, d, c in tree:
            f.write(m.lha_entry(p, d.encode(), c, 'nul'))
        f.write(b'\0')
    os.makedirs(os.path.join(out, 'z'))
    with zipfile.ZipFile(os.path.join(out, 'z', 'X.zip'), 'w') as z:
        for p, d, c in tree:
            zi = zipfile.ZipInfo(p, (1991, 3, 12, 0, 0, 0))
            zi.create_system, zi.external_attr = 1, 0x0F << 16
            zi.comment = c.encode()
            z.writestr(zi, d)


def mark(path):
    k = Disk(path)
    k.d[880 * 512 + 432] = 4
    k.d[880 * 512 + 433:880 * 512 + 463] = b'CARD'.ljust(30, b'\0')
    k.fix(880)
    for _, n in list(k.walk()):
        k.d[n * 512 + 420:n * 512 + 432] = struct.pack('>3l', 4818, 845, 1550)
        k.fix(n)
    for f, c in list(FILES.items()) + [(b, 'drawer note') for b in BOXES]:
        n = k.find(f)
        k.set_note(n, c)
        if f == 'd/locked':
            k.d[n * 512 + 320:n * 512 + 324] = struct.pack('>L', 0x05)
        k.fix(n)
    open(path, 'wb').write(k.d)


def check(path, orig, wants):
    a, b, bad = Disk(path), Disk(orig), 0
    want = {w.split('=', 1)[0].lower(): w.split('=', 1)[1] for w in wants}
    old = {k.lower(): n for k, n in b.walk()}
    for name, n in sorted((k.lower(), n) for k, n in a.walk()):
        o = old.get(name)
        if o is None:
            continue
        same = a.blk(n) == b.blk(o)
        w = want.pop(name, None)
        if w is None:
            ok = same
        else:
            ok = a.note(n) == w and a.blk(n)[420:432] == b.blk(o)[420:432] \
                and a.blk(n)[320:324] == b.blk(o)[320:324]
        if not ok or w is not None:
            print('OK ' if ok else 'BAD', name, repr(a.note(n)),
                  '' if ok else 'wanted %r' % (w if w is not None else 'no change'))
        bad += not ok
    for w in want:
        print('BAD', w, 'not on the disk')
    bad += len(want)
    print('%d objects, %d problems' % (len(old), bad))
    return bad


if __name__ == '__main__':
    if sys.argv[1] == 'stage':
        stage(sys.argv[2])
    elif sys.argv[1] == 'mark':
        mark(sys.argv[2])
    else:
        sys.exit(1 if check(sys.argv[2], sys.argv[3], sys.argv[4:]) else 0)

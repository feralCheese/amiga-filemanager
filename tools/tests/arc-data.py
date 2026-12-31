"""A floppy with archives to be changed, for t-card.ps1 -Disks J (change
changing-archives), and its check.

arc-data.py make DIR              dJ.adf, volume ARC: (and dG.adf, its twin)
    big.zip    490K, does not fit on the disk a second time
    mid.zip    100K, does; hello, some/ and noise in it
    mv.zip mv.lha   in/sub/S3, out/A B B.info, w/W1 WD/inner, many/D00-D19
    src/       S1 S1.info S2 sub/S3 sub/S4       dest/  (something to keep)
    new/small  extra/extra  full/F1 F2 (20K, 60K)
arc-data.py check IMAGE [name=text | name/ | -name] ...
    objects of the disk itself, as in archive-list.py ("=*": any text)
"""
import importlib.util
import os
import random
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)
from adfdisk import Disk  # noqa: E402
spec = importlib.util.spec_from_file_location('tw', os.path.join(HERE, 'twin-disk.py'))
tw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tw)
spec = importlib.util.spec_from_file_location(
    'ca', os.path.join(HERE, 'check-archive-changes.py'))
ca = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ca)


def make(out):
    r = random.Random(5)
    noise = lambda n: r.getrandbits(8 * n).to_bytes(n, 'big')
    N = lambda name, data, **k: dict(name=name, data=data, host=1,
                                     ext=0x0F << 16, **k)
    d = os.path.join(out, 'arc')
    for p in ('src/sub', 'dest', 'new', 'extra', 'full'):
        os.makedirs(os.path.join(d, p), exist_ok=True)
    big = [N(b'noise1', noise(30000), method=0), N(b'one/small', b'small one'),
           N(b'noise2', noise(460000), method=0)]
    mid = [N(b'some/a', b'a'), N(b'hello', b'hello ' * 200),
           N(b'noise', noise(100000), method=0)]
    mv = [('in/sub/S3', b'OLD S3'), ('out/A', b'text A'), ('out/B', b'text B'),
          ('out/B.info', b'icon B'), ('w/W1', b'text W1'), ('w/WD/inner', b'inner')
          ] + [('many/D%02d' % i, b'%d' % i * 40) for i in range(20)]
    files = {
        'big.zip': ca.make_zip(big), 'mid.zip': ca.make_zip(mid, b'Mid comment'),
        'mv.zip': ca.make_zip([N(n.encode(), t) for n, t in mv]),
        'mv.lha': b''.join(ca.lha0(1, n.rsplit('/', 1)[1].encode(), t,
                                   path=n.rsplit('/', 1)[0].encode())
                           for n, t in mv) + b'\0',
        'src/S1': b'text S1', 'src/S1.info': b'icon S1', 'src/S2': b'text S2 ' * 300,
        'src/sub/S3': b'NEW S3', 'src/sub/S4': b'text S4', 'dest/keep': b'keep',
        'new/small': b'another small', 'extra/extra': b'extra',
        'full/F1': noise(20000), 'full/F2': noise(60000),
        'fill': noise(44000), 'zz': b'last'}  # (exe2adf stops at the -i file, so it is the last one)
    for n, t in files.items():
        with open(os.path.join(d, n), 'wb') as f:
            f.write(t)
    img = os.path.join(out, 'dJ.adf')
    x = subprocess.run([tw.EXE2ADF, '-i', os.path.join(d, 'zz'), '-a', img,
                        '-l', 'ARC', '-d', d], capture_output=True, text=True)
    if '[ERROR]' in x.stdout + x.stderr or not os.path.exists(img):
        sys.exit(x.stdout + x.stderr)
    k, b = Disk(img), 880 * 512
    k.d[b + 432] = 3
    k.d[b + 433:b + 463] = b'ARC'.ljust(30, b'\0')
    k.fix(880)
    for n in ('mid.zip', 'mv.lha'):  # must survive a rewrite
        h = k.find(n)
        k.set_note(h, 'note of ' + n)
        k.d[h * 512 + 320:h * 512 + 324] = struct.pack('>L', 0x40)  # s
        k.fix(h)
    with open(img, 'wb') as f:
        f.write(k.d)
    for o in (420, 472, 484):  # dG: the same disk by name, made on another day
        k.d[b + o:b + o + 12] = struct.pack('>3l', 9100, 60, 0)
    k.fix(880)
    with open(os.path.join(out, 'dG.adf'), 'wb') as f:
        f.write(k.d)


def check(img, wants):
    k = Disk(img)
    have = {p.lower(): n for p, n in k.walk()}
    bad = 0
    for p in have:
        if 'filemanager.tmp' in p:
            print('BAD', p, 'was left over')
            bad += 1
    for w in wants:
        n, eq, t = w.partition('=')
        if w.startswith('-'):
            ok = w[1:].lower() not in have
        elif n.startswith('note:'):
            h = have.get(n[5:].lower())
            ok = h and k.note(h) == t and k.lng(h, 320) & 0xFF == 0x40
        else:
            h = have.get(n.rstrip('/').lower())
            ok = h is not None and (not eq or t == '*' or k.content(h).decode(
                'latin1').rstrip('\n') == t)
        if not ok:
            print('BAD', w)
            bad += 1
    print('%s: %s' % (os.path.basename(img), 'ok' if not bad else
                      '%d problems' % bad))
    return bad


if __name__ == '__main__':
    if sys.argv[1] == 'make':
        make(sys.argv[2])
    else:
        sys.exit(1 if check(sys.argv[2], sys.argv[3:]) else 0)

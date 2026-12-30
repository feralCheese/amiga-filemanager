"""Disks that share a name, for t-card.ps1 -Disks (change same-name-disks).

twin-disk.py make DIR              dA..dF.adf:
    A, B  "Twin", made on different days     C  "Other"
    D     an exact twin of A (name and date), other contents
    E     "Empty", another name altogether
    F     "TWIN": a twin by name, in capitals
twin-disk.py check BASE [A:+drawer] [B:-d/victim] ...
    BASE-d<letter>.adf against the originals in the runner's folder given by
    TWIN_ORIG: only the objects named may have come (+) or gone (-).
"""
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from adfdisk import Disk  # noqa: E402

EXE2ADF = os.path.join(os.path.expanduser('~'), '.vscode', 'extensions',
                       'bartmanabyss.amiga-debug-1.8.2', 'bin', 'win32',
                       'exe2adf.exe')
DISKS = {'A': ('Twin', 5000), 'B': ('Twin', 6000), 'C': ('Other', 7000),
         'D': ('Twin', 5000), 'E': ('Empty', 8000),
         'F': ('TWIN', 9000)}


def make(out):
    for t, (vol, day) in DISKS.items():
        d = os.path.join(out, 'twin-' + t)
        os.makedirs(os.path.join(d, 'd'), exist_ok=True)
        os.makedirs(os.path.join(d, 'o'), exist_ok=True)
        who = os.path.join(d, 'who_' + t)
        for p, s in ((who, 'disk ' + t), (os.path.join(d, 'd', 'victim'), t),
                     (os.path.join(d, 'd', 'only_' + t), t),
                     (os.path.join(d, 'o', 'single_' + t), t)):
            with open(p, 'w', newline='') as f:
                f.write(s + '\n')
        img = os.path.join(out, 'd%s.adf' % t)
        r = subprocess.run([EXE2ADF, '-i', who, '-a', img, '-l', vol, '-d', d],
                           capture_output=True, text=True)
        if '[ERROR]' in r.stdout + r.stderr or not os.path.exists(img):
            sys.exit(r.stdout + r.stderr)
        k, b = Disk(img), 880 * 512
        k.d[b + 432] = len(vol)
        k.d[b + 433:b + 463] = vol.encode().ljust(30, b'\0')
        for o in (420, 472, 484):
            k.d[b + o:b + o + 12] = struct.pack('>3l', day, 60, 0)
        k.fix(880)
        with open(img, 'wb') as f:
            f.write(k.d)


def check(base, wants):
    bad = 0
    orig = os.environ['TWIN_ORIG']
    for t in DISKS:
        have = {p for p, _ in Disk('%s-d%s.adf' % (base, t)).walk()}
        was = {p for p, _ in Disk(os.path.join(orig, 'd%s.adf' % t)).walk()}
        want = {w[2:] for w in wants if w.startswith(t + ':')}
        got = {'+' + p for p in have - was} | {'-' + p for p in was - have}
        if got != want:
            bad += 1
            print('BAD disk', t, 'changed', sorted(got), 'wanted', sorted(want))
    print(os.path.basename(base), 'ok' if not bad else '%d disks wrong' % bad)
    return bad


if __name__ == '__main__':
    if sys.argv[1] == 'make':
        make(sys.argv[2])
    else:
        sys.exit(1 if check(sys.argv[2], sys.argv[3:]) else 0)

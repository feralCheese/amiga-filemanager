"""Deeply nested drawers (change deep-drawers) on the PC: fm_ops and fm_find
with the archive providers, by lhahost (lha-host/build.sh builds it).

    python check-deep.py [LHAHOST]
"""
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
HOST = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, 'lha-host',
                                                          'lhahost.exe')
sp = importlib.util.spec_from_file_location('dd', os.path.join(HERE,
                                                               'deep-data.py'))
dd = importlib.util.module_from_spec(sp)
sp.loader.exec_module(dd)
DEEP = 'drawers nested too deeply'
n = bad = 0
tmp = tempfile.mkdtemp(prefix='fd')


def long(p):
    return '\\\\?\\' + os.path.abspath(os.path.join(tmp, p))


def check(ok, what, *more):
    global n, bad
    n += 1
    if not ok:
        bad += 1
        print('FAILED', what, *more)


def op(want, *ops):
    """Run ops; want: what each line has to end with / contain."""
    r = subprocess.run([HOST, 'op', *ops], cwd=tmp, capture_output=True,
                       text=True)
    lines = r.stdout.splitlines()
    want = [want] if isinstance(want, str) else want
    check(len(lines) == len(ops) and all(w in l for w, l in zip(want, lines)),
          ops, lines, r.returncode, r.stderr[:200])
    return lines


def tree(p):
    out = {}
    for d, _, fs in os.walk(long(p)):
        for f in fs:
            with open(os.path.join(d, f), 'rb') as h:
                out[os.path.relpath(os.path.join(d, f), long(p)).replace(
                    '\\', '/')] = h.read()
    return out


def want(levels):
    return {'%s/%s' % (p, f): dd.text(i + 1)
            for i, (p, f) in enumerate(dd.names(levels))}


def put(p, b):
    os.makedirs(os.path.dirname(long(p)), exist_ok=True)
    with open(long(p), 'wb') as f:
        f.write(b)


def members(a):
    if a.endswith('.zip'):
        with zipfile.ZipFile(long(a)) as z:
            return {i.filename: z.read(i) for i in z.infolist()
                    if not i.is_dir()}
    subprocess.run([HOST, 'extract', a, 'x'], cwd=tmp, capture_output=True)
    return None


for lv in (4, 13, 32, 33):
    put('z%d.zip' % lv, dd.zip_bytes(lv))
    put('l%d.lha' % lv, dd.lha_bytes(lv))
    for k, v in want(lv).items():
        put('t%d/%s' % (lv, k), v)
for a, b in (('a.zip', dd.hundred_zip()), ('a.lha', dd.hundred_lha())):
    put(a, b)
    os.makedirs(long('o'), exist_ok=True)
    op('ok', 'count:' + a + '/a')
    op(DEEP, 'copy:%s/a=o/a' % a)
    op(DEEP, 'test:%s/' % a)
    shutil.rmtree(long('o/a'), ignore_errors=True)
    op(['ok', '0 files, 0 drawers, 0 bytes: ok'], 'del:%s/a' % a,
       'count:%s/' % a)

for lv in (4, 13, 32, 33):
    ok = lv <= 32
    all_ = '%d files, %d drawers' % (lv, lv)
    size = sum(len(v) for v in want(lv).values())
    for s in ('z%d.zip' % lv, 'l%d.lha' % lv, 't%d' % lv):
        arc = '.' in s
        root = s + '/' if arc else s
        # Properties of the outermost drawer, and of where it is
        op('%d files, %d drawers, %d bytes: %s' % (
            lv, lv - 1, size, 'ok' if ok else 'too deep to copy: ok'),
           'count:%s/d01' % s)
        op('%d found%s: ok' % (min(lv, 33) - (not ok), '' if ok else
                               ' (some drawers not searched)'),
           'find:%s=f*' % root)
        if arc:
            op('%d files: %s' % (lv if ok else 32, 'ok' if ok else DEEP),
               'test:' + root)
        # unpack or copy
        op('ok' if ok else DEEP, 'copy:%s/d01=o/%s' % (s, lv))
        if ok:
            got = tree('o')
            check(got == {k.replace('d01', str(lv), 1): v
                          for k, v in want(lv).items()}, 'copied', s, len(got))
        shutil.rmtree(long('o'))
        os.makedirs(long('o'))
        # within one place any depth goes
        op('1 items: ok', 'move:%s/d01=%s/e01' % (s, s))
        op('1 items: ok', 'move:%s/e01=%s/d01' % (s, s))
        # pack, or into another archive
        for to in ('n.zip', 'n.lha'):
            if to[-3:] == s[-3:]:
                continue
            op('ok' if ok else DEEP, 'copy:%s/d01=%s/d01' % (s, to))
            if ok:
                op('%d files: ok' % lv, 'test:%s/' % to)
                if to[2] == 'z':
                    check(members(to) == want(lv), 'packed', s, to)
            if os.path.exists(long(to)):
                os.remove(long(to))
        # move out and into an archive: the source goes, the copy is whole
        if ok:
            shutil.copytree(long(s), long('b')) if not arc else \
                shutil.copy(long(s), long('b' + s))
            m = 'b' + s if arc else 'b'
            op('ok', 'move:%s/d01=o/d01' % m)
            check(tree('o') == want(lv), 'moved out', s)
            op('0 files, 0 drawers', 'count:%s' % (m + '/' if arc else m))
            op(['ok', '%d files: ok' % lv], 'move:o/d01=n.zip/d01',
               'test:n.zip/')
            check(tree('o') == {} and not os.listdir(long('o')), 'moved in', s)
            check(members('n.zip') == want(lv), 'moved in', s)
            # merging into the same drawers again, and deleting
            op('ok', 'copy:%s/d01=o/d01' % s)
            op('ok', 'copy:%s/d01=o/d01' % s)
            check(tree('o') == want(lv), 'merged', s)
            op(['ok', '0 files, 0 drawers', 'ok', '0 files, 0 drawers'],
               'del:n.zip/d01', 'count:n.zip/', 'del:o/d01', 'count:o')
            os.remove(long('n.zip'))
            shutil.rmtree(long(m)) if not arc else os.remove(long(m))

# a drawer that cannot be read
e = dict(os.environ, NODIR='d07')
r = subprocess.run([HOST, 'op', 'find:t13=f*', 'count:t13/d01'], cwd=tmp,
                   capture_output=True, text=True, env=e).stdout.splitlines()
check('6 found (some drawers not searched): ok' in r[0]
      and '(some unread): ok' in r[1], 'unreadable', r)

# without memory: the reason is given, nothing is lost or left
shutil.rmtree(long('o'))
runs = 0
for o in ('copy:z13.zip/d01=o/d01', 'copy:l13.lha/d01=o/d01',
          'copy:t13/d01=o/d01', 'move:m.zip/d01=o/d01', 'move:m13/d01=n.zip/d01',
          'test:z13.zip/', 'test:l13.lha/', 'count:z13.zip/d01', 'find:z13.zip/=*'):
    k, calls = 0, 0  # (0: nothing fails, for the number of requests)
    while k <= calls:
        os.makedirs(long('o'))
        shutil.copy(long('z13.zip'), long('m.zip'))
        shutil.copytree(long('t13'), long('m13'))
        r = subprocess.run([HOST, 'op', o], cwd=tmp, capture_output=True,
                           text=True, env=dict(os.environ,
                                                    NOMEM=str(k or 999999)))
        out = r.stdout
        calls = max(calls, int(out.split(' requests')[0].split()[-1]))
        runs += 1
        done = out.splitlines()[0].endswith(': ok') if out else False
        check(r.returncode in (0, 1) and 'LEAK' not in out
              and (done or 'not enough memory' in out), 'memory', o, k, out)
        if o.startswith('find') or o.startswith('count'):
            check(not k or 'some' in out or not done, 'memory', o, k, out)
        if o.startswith('move'):
            src = members('m.zip') if 'm.zip' in o else tree('m13')
            if os.path.exists(long('n.zip')):
                dst = members('n.zip')
            else:
                dst = tree('o')
            check(src == want(13) or dst == want(13), 'lost', o, k, out)
        shutil.rmtree(long('o'))
        shutil.rmtree(long('m13'))
        for f in ('m.zip', 'n.zip'):
            if os.path.exists(long(f)):
                os.remove(long(f))
        check(not [f for f in os.listdir(tmp) if f.startswith('FileM')],
              'left over', o, k)
        k += 1
print('%d runs without memory' % runs)

shutil.rmtree('\\\\?\\' + tmp)
print('%d checks, %d failed' % (n, bad))
sys.exit(bad != 0)

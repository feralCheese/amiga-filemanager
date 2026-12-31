"""What is in an archive that a test changed (change changing-archives).

archive-list.py WHERE [ARCHIVE] [name=text | name/ | -name] ...
    WHERE: a floppy image (then ARCHIVE is a path on it) or a .zip/.lha file.
    Without names: list it. With names: these entries must be there, with this
    text (or "*": any), as a drawer, or not be there; "only" as the first
    name: and no others. The unpacking is done by lhahost.exe, the real
    archive code of File Manager built for the PC.
"""
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sp = importlib.util.spec_from_file_location(
    'c', os.path.join(HERE, 'check-archive-changes.py'))
c = importlib.util.module_from_spec(sp)
sp.loader.exec_module(c)


def main():
    where, args = sys.argv[1], sys.argv[2:]
    tmp = tempfile.mkdtemp(prefix='fmal_')
    try:
        name = where
        if where.lower().endswith('.adf'):
            name, args = args[0], args[1:]
        f = os.path.join(tmp, 't' + os.path.splitext(name)[1].lower())
        if where.lower().endswith('.adf'):
            r = subprocess.run([sys.executable, '-I',
                                os.path.join(HERE, 'adf-get.py'), where, name, f],
                               capture_output=True, text=True)
            if not os.path.exists(f):
                print('BAD', name, 'is not on the disk', r.stderr.strip()[-80:])
                return 1
        else:
            shutil.copy(where, f)
        try:
            ents, _ = c.entries(f)
        except Exception as e:
            print('BAD', name, 'is damaged:', e)
            return 1
        rc, got, out = c.contents(os.path.basename(f), tmp)
        bad = 0
        if rc:
            print('BAD', out[-300:])
            bad += 1
        there = {n.lower(): (n, e) for n, e in ents}
        if not args:
            for n, e in ents:
                print('  %-40s %s' % (n + ('/' if e['dir'] else ''),
                                      e['note'].decode('latin1')))
        only = args[:1] == ['only']
        wanted = set()
        for a in args[only:]:
            if a.startswith('-'):
                if a[1:].lower() in there or any(
                        k.startswith(a[1:].lower() + '/') for k in there):
                    print('BAD', a[1:], 'is still there')
                    bad += 1
                continue
            n, eq, text = a.partition('=')
            wanted.add(n.rstrip('/').lower())
            if n.endswith('/'):
                ok = there.get(n[:-1].lower(), ('', {}))[1].get('dir')
            else:
                t = {k.lower(): v for k, v in got.items()}.get(n.lower())
                ok = t is not None and (not eq or text == '*' or t.decode(
                    'latin1').rstrip('\n') == text)
            if not ok:
                print('BAD', a, 'is not there' if n.rstrip('/').lower()
                      not in there else 'differs')
                bad += 1
        if only:
            for k in there:
                if k not in wanted:
                    print('BAD', there[k][0], 'was not expected')
                    bad += 1
        print('%s: %d entries, %s' % (name, len(ents), 'ok' if not bad else
                                      '%d problems' % bad))
        return bad
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


sys.exit(1 if main() else 0)

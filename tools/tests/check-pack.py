"""After the 6.3 pack test: validate an archive the Amiga created.

Reads FILEMANAGER:<archive> from the live winuae/filemanager.adf, runs
Python's zipfile integrity test on it, and compares every entry with the
source file of the same path on the floppy (bytes and protection bits).
With --extracted DIR also compares the archive's files with DIR/<path> on
the floppy (the round trip back out of the archive).

Each entry's date, in the central directory and in its local header, must be
its source's (change keep-file-dates): 2-second steps, 1980 at the earliest.
So must its comment (change keep-file-comments), and an entry without one must
have only the 8 bytes of extra data that carry the protection bits.

Run: python -I check-pack.py [Test.zip] [--extracted ZipTest] [--adf IMAGE]
Exit code 1 on any mismatch.
"""
import datetime
import io
import os
import struct
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ADF = os.path.join(HERE, '..', '..', '..', 'winuae', 'filemanager.adf')
if '--adf' in sys.argv:
    ADF = sys.argv.pop(sys.argv.index('--adf') + 1)
    sys.argv.remove('--adf')
d = open(ADF, 'rb').read()


def blk(n):
    return d[n * 512:(n + 1) * 512]


def lng(b, o):
    return struct.unpack('>l', b[o:o + 4])[0]


def children(n):
    b, out = blk(n), {}
    for i in range(72):
        h = lng(b, 24 + 4 * i)
        while h:
            hb = blk(h)
            out[hb[433:433 + hb[432]].decode('latin1').lower()] = h
            h = lng(hb, 496)
    return out


def lookup(path):
    n = 880
    for part in [p for p in path.split('/') if p]:
        n = children(n).get(part.lower())
        if n is None:
            return None
    return n


def content(n):
    # Through the block tables, as AmigaDOS reads: KS3.x leaves the data
    # blocks' own "next" links stale when a file is patched.
    e, out = blk(n), b''
    size, h = lng(e, 324), n
    while h and len(out) < size:
        b = blk(h)
        for i in range(lng(b, 8)):
            db = blk(lng(b, 308 - 4 * i))
            out += db[24:24 + lng(db, 12)]
        h = lng(b, 504)  # extension block
    return out[:size]


def amiga_prot(n):
    # AmigaDOS stores r/w/e/d as "denied"; the archive stores "allowed".
    return (lng(blk(n), 320) ^ 0x0F) & 0xFF


def amiga_date(n):
    # DateStamp of the header block, as a ZIP can store it.
    b = blk(n)
    t = datetime.datetime(1978, 1, 1) + datetime.timedelta(
        days=lng(b, 420), minutes=lng(b, 424), seconds=lng(b, 428) // 50)
    t = max(t, datetime.datetime(1980, 1, 1))
    return (t.year, t.month, t.day, t.hour, t.minute, t.second & ~1)


def amiga_comment(n):
    b = blk(n)
    return b[329:329 + b[328]]


def local_date(data, off):
    t, dd = struct.unpack('<HH', data[off + 10:off + 14])
    return (1980 + (dd >> 9), dd >> 5 & 15, dd & 31, t >> 11, t >> 5 & 63,
            (t & 31) * 2)


def main():
    args = sys.argv[1:]
    name = next((a for a in args if not a.startswith('--')), 'Test.zip')
    extracted = None
    if '--extracted' in args:
        extracted = args[args.index('--extracted') + 1]
    n = lookup(name)
    if n is None:
        print('BAD', name, 'not on the floppy')
        return 1
    data = content(n)
    z = zipfile.ZipFile(io.BytesIO(data))
    bad = 0
    first = z.testzip()
    print('OK ' if first is None else 'BAD', 'zipfile.testzip()', first or '')
    bad += first is not None
    for zi in z.infolist():
        src = lookup(zi.filename)
        host, prot = zi.create_system, zi.external_attr >> 16
        line = '%-34s host=%d prot=%02x' % (zi.filename, host, prot)
        if src is None:
            print('BAD', line, 'no source')
            bad += 1
            continue
        ok = host == 1 and prot == amiga_prot(src)
        when = amiga_date(src)
        line += ' %04d-%02d-%02d %02d:%02d:%02d' % zi.date_time
        if not (zi.date_time == when == local_date(data, zi.header_offset)):
            line += ' DATE, source %r' % (when,)
            ok = False
        note = amiga_comment(src)
        extra = struct.unpack('<H', data[zi.header_offset + 28:
                                         zi.header_offset + 30])[0]
        line += ' "%s"' % zi.comment.decode('latin1')
        if zi.comment != note or extra != 8 + len(note):
            line += ' COMMENT, source %r, extra %d' % (note, extra)
            ok = False
        if not zi.is_dir():
            ok = ok and z.read(zi) == content(src)
            if extracted:
                out = lookup(extracted + '/' + zi.filename)
                ok = ok and out is not None and content(out) == z.read(zi) \
                    and amiga_prot(out) == prot
        print('OK ' if ok else 'BAD', line, '%d->%d' % (zi.file_size, zi.compress_size))
        bad += not ok
    print('%d entries, %d problems' % (len(z.infolist()), bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())

"""Archives with file comments (change keep-file-comments), into note-fixtures/.

amiga.lha the comment behind a NUL in the name field, as Amiga LhA stores it
          (built from that layout, not made by Amiga LhA itself)
x3f.lha   in extended header 0x3F     x71.lha   in 0x71 (MorphOS)
notes.zip in the central directory; also a 200-character one
All hold the same tree; WANT is what a reader must find (79 characters at
most). Used by check-lha-host.py and t-dates.ps1.
"""
import os
import struct
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'note-fixtures')
LONG = ''.join(chr(ord('0') + i % 10) for i in range(200))
# path (a drawer ends in '/'), contents, comment
TREE = [
    ('box/', '', 'drawer note'),
    ('box/a', 'hello a\n', 'Final version, do not edit'),
    ('box/plain', 'no comment\n', ''),
    ('box/long', 'data\n' * 50, LONG[:79]),
    ('top', 'top file\n', 'c'),
]
WANT = {p: c for p, _, c in TREE}


def crc16(b):
    c = 0
    for x in b:
        c ^= x
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return c


def lha_entry(path, data, note, form):
    isdir = path.endswith('/')
    d, _, n = path.rpartition('/')
    name, note = n.encode(), note.encode()
    ext = []
    if d:
        ext.append(b'\x02' + d.encode().replace(b'/', b'\xff') + b'\xff')
    if note and form == 'nul':
        name += b'\0' + note
    elif note:
        ext.append(bytes([form]) + note)
    size = [len(e) + 2 for e in ext] + [0]
    chain = b''.join(e + struct.pack('<H', size[i + 1])
                     for i, e in enumerate(ext))
    stamp = 11 << 25 | 3 << 21 | 12 << 16  # 12-Mar-1991
    body = ((b'-lhd-' if isdir else b'-lh0-')
            + struct.pack('<III', len(chain) + len(data), len(data), stamp)
            + b'\x00\x01' + bytes([len(name)]) + name
            + struct.pack('<H', crc16(data)) + b'A'
            + struct.pack('<H', size[0]))
    return bytes([len(body), sum(body) & 255]) + body + chain + data


def build():
    os.makedirs(OUT, exist_ok=True)
    for name, form in (('amiga', 'nul'), ('x3f', 0x3F), ('x71', 0x71)):
        with open(os.path.join(OUT, name + '.lha'), 'wb') as f:
            for p, d, c in TREE:
                f.write(lha_entry(p, d.encode(), c, form))
            f.write(b'\0')
    with zipfile.ZipFile(os.path.join(OUT, 'notes.zip'), 'w') as z:
        for p, d, c in TREE:
            zi = zipfile.ZipInfo(p, (1991, 3, 12, 0, 0, 0))
            zi.create_system = 1
            zi.external_attr = 0x0F << 16
            zi.comment = (LONG if p == 'box/long' else c).encode()
            z.writestr(zi, d)


if __name__ == '__main__':
    build()

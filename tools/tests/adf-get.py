"""Copy one file out of an OFS floppy image.

Run: python -I adf-get.py image.adf path/in/image out-file
"""
import struct
import sys

d = open(sys.argv[1], 'rb').read()


def blk(n):
    return d[n * 512:(n + 1) * 512]


def lng(b, o):
    return struct.unpack('>l', b[o:o + 4])[0]


def child(n, name):
    for i in range(72):
        h = lng(blk(n), 24 + 4 * i)
        while h:
            hb = blk(h)
            if hb[433:433 + hb[432]].decode('latin1').lower() == name.lower():
                return h
            h = lng(hb, 496)
    sys.exit('not found: ' + name)


n = 880
for part in sys.argv[2].split('/'):
    n = child(n, part)
size, k, out = lng(blk(n), 324), lng(blk(n), 16), b''
while k and len(out) < size:
    out += blk(k)[24:24 + lng(blk(k), 12)]
    k = lng(blk(k), 16)
open(sys.argv[3], 'wb').write(out[:size])

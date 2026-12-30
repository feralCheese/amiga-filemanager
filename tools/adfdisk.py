"""Look into and patch OFS floppy images (880K).

adfdisk.py list IMAGE                    every file with its size
adfdisk.py startup IMAGE LINE [LINE...]  replace S/startup-sequence's text

exe2adf writes its own S/startup-sequence, whatever is in the -d folder, so
make-adf.ps1 puts ours in afterwards (change ntsc-boot-disks).
"""
import struct
import sys


class Disk:
    def __init__(self, path):
        self.d = bytearray(open(path, 'rb').read())

    def blk(self, n):
        return bytes(self.d[n * 512:n * 512 + 512])

    def lng(self, n, o):
        return struct.unpack('>l', self.d[n * 512 + o:n * 512 + o + 4])[0]

    def kids(self, n):
        for i in range(72):
            h = self.lng(n, 24 + 4 * i)
            while h:
                b = self.blk(h)
                yield b[433:433 + b[432]].decode('latin1'), h
                h = self.lng(h, 496)

    def find(self, path):
        n = 880
        for part in path.split('/'):
            n = {k.lower(): v for k, v in self.kids(n)}[part.lower()]
        return n

    def walk(self, n=880, pre=''):
        for k, h in self.kids(n):
            yield pre + k, h
            if self.lng(h, 508) == 2:
                yield from self.walk(h, pre + k + '/')

    def fix(self, n):
        self.d[n * 512 + 20:n * 512 + 24] = b'\0' * 4
        s = sum(struct.unpack('>128L', self.blk(n)))
        self.d[n * 512 + 20:n * 512 + 24] = struct.pack('>L', -s & 0xFFFFFFFF)

    def note(self, n):
        b = self.blk(n)
        return b[328 + 1:329 + b[328]].decode('latin1')

    def set_note(self, n, t):
        self.d[n * 512 + 328] = len(t)
        self.d[n * 512 + 329:n * 512 + 329 + len(t)] = t.encode()

    def size(self, n):
        return self.lng(n, 324)

    def content(self, n):
        # Through the block tables, as AmigaDOS reads.
        size, h, out = self.size(n), n, b''
        while h and len(out) < size:
            for i in range(self.lng(h, 8)):
                k = self.lng(h, 308 - 4 * i)
                out += self.blk(k)[24:24 + self.lng(k, 12)]
            h = self.lng(h, 504)
        return out[:size]

    def put(self, n, o, v):
        self.d[n * 512 + o:n * 512 + o + 4] = struct.pack('>l', v)

    def set_text(self, n, text):
        """New contents for a file that has, and keeps, one data block."""
        k = self.lng(n, 16)
        if not 0 < len(text) <= 488 or self.lng(n, 8) != 1:
            sys.exit('adfdisk: only for a file of one block')
        self.d[k * 512 + 24:k * 512 + 512] = text.ljust(488, b'\0')
        self.put(k, 12, len(text))
        self.put(n, 324, len(text))
        self.fix(k)
        self.fix(n)


def main():
    cmd, path = sys.argv[1:3]
    k = Disk(path)
    if cmd == 'list':
        for p, n in k.walk():
            print(p + '/' if k.lng(n, 508) == 2 else '%s %d' % (p, k.size(n)))
    elif cmd == 'startup':
        text = '\n'.join(sys.argv[3:]) + '\n'
        k.set_text(k.find('S/startup-sequence'), text.encode('ascii'))
        open(path, 'wb').write(k.d)
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()

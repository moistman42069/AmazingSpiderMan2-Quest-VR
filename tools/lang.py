# Gameloft .lang (TASM2): u32 section count; per section u32 entries, u32 name length, name; then per section
# u32 keys size, u32 values' text size (each value's bytes and NUL, without the length words; in a few sections the file
# says more than that: build() keeps that surplus), u32 key offset per entry,
# the keys (NUL-terminated), then one value per entry ([u32 length][bytes][NUL]).
#   python -I lang.py dump <lang>            every SECTION/key = value
import struct, sys

def parse(d):
    p = 0; n = struct.unpack_from('<I', d, p)[0]; p += 4
    heads = []
    for _ in range(n):
        c, l = struct.unpack_from('<II', d, p); p += 8
        heads.append((d[p:p + l].decode('latin-1'), c)); p += l
    secs = []
    for name, c in heads:
        ksize, vsize = struct.unpack_from('<II', d, p); p += 8
        offs = struct.unpack_from('<%dI' % c, d, p); p += 4 * c
        kb = d[p:p + ksize]; p += ksize
        keys = [kb[o:kb.index(b'\0', o)] for o in offs]
        vals = []
        for _ in range(c):
            l = struct.unpack_from('<I', d, p)[0]; p += 4
            vals.append(d[p:p + l]); p += l + 1
        extra = vsize - sum(len(v) + 1 for v in vals)
        if extra < 0: raise ValueError('%s: values size' % name)
        secs.append([name, keys, vals, extra])
    if p != len(d): raise ValueError('%d bytes left' % (len(d) - p))
    return secs

def build(secs):
    out = bytearray(struct.pack('<I', len(secs)))
    for name, keys, vals, extra in secs:
        nb = name.encode('latin-1'); out += struct.pack('<II', len(keys), len(nb)) + nb
    for name, keys, vals, extra in secs:
        kb = bytearray(); offs = []
        for k in keys: offs.append(len(kb)); kb += k + b'\0'
        vb = bytearray()
        for v in vals: vb += struct.pack('<I', len(v)) + v + b'\0'
        vsize = sum(len(v) + 1 for v in vals) + extra
        out += struct.pack('<II', len(kb), vsize) + struct.pack('<%dI' % len(offs), *offs) + kb + vb
    return bytes(out)

if __name__ == '__main__':
    d = open(sys.argv[2], 'rb').read(); secs = parse(d)
    assert build(secs) == d, 'rebuild differs'
    for name, keys, vals, extra in secs:
        for k, v in zip(keys, vals):
            print('%s/%s = %s' % (name, k.decode('latin-1'), v.decode('utf-8', 'replace').replace('\n', '\\n')))

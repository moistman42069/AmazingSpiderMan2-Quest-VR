# Find a string in an ELF64 and the 8-byte pointers to it (data relocations / .data.rel.ro tables), then dump the
# table rows around each pointer as u64 words. Usage: python -I elf_xref.py <so> <string> [rows]
import struct, sys
data = open(sys.argv[1], 'rb').read()
s = sys.argv[2].encode() + b'\0'
rows = int(sys.argv[3]) if len(sys.argv) > 3 else 3
# section headers
shoff = struct.unpack_from('<Q', data, 0x28)[0]; shentsize, shnum, shstrndx = struct.unpack_from('<HHH', data, 0x3A)
secs = []
for i in range(shnum):
    o = shoff + i * shentsize
    name, typ, flags, addr, off, size = struct.unpack_from('<IIQQQQ', data, o)
    secs.append([name, typ, addr, off, size])
strtab = secs[shstrndx]
for sct in secs:
    n = data[strtab[3] + sct[0]: data.index(b'\0', strtab[3] + sct[0])].decode(); sct[0] = n
def off2va(off):
    for n, t, a, o, sz in secs:
        if a and o <= off < o + sz: return a + off - o
def va2off(va):
    for n, t, a, o, sz in secs:
        if a and a <= va < a + sz and t != 8: return o + va - a
pos = data.find(s)
while pos >= 0:
    va = off2va(pos)
    print('string at file %#x va %#x' % (pos, va))
    # RELA relocations: R_AARCH64_RELATIVE addend == va
    for n, t, a, o, sz in secs:
        if t == 4:  # SHT_RELA
            for r in range(o, o + sz, 24):
                roff, rinfo, radd = struct.unpack_from('<QQq', data, r)
                if (rinfo & 0xffffffff) == 1027 and radd == va:
                    print('  pointer at va %#x (%s)' % (roff, n))
                    base = va2off(roff)
                    for k in range(-rows, rows + 1):
                        w = struct.unpack_from('<Q', data, base + 8 * k)[0] if base else None
                        print('    %+d: %#x' % (k, w if w is not None else -1))
    pos = data.find(s, pos + 1)

# Where a 32-bit ARM ELF (the guest, libtasm2arm32.so) refers to a string: absolute pointers to it (tables, rel.ro:
# REL relocations keep the address in place) and PC-relative literals (ldr rX,[pc,#n] then add rX,pc: the literal is
# string - (pc of the add + 8 in ARM, + 4 in Thumb)). Usage: python -I arm32_xref.py <so> <string> [<string>...]
import struct
import sys

data = open(sys.argv[1], 'rb').read()
phoff = struct.unpack_from('<I', data, 0x1C)[0]
phentsize, phnum = struct.unpack_from('<HH', data, 0x2A)
loads = []
for i in range(phnum):
    p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = struct.unpack_from(
        '<IIIIIIII', data, phoff + i * phentsize)
    if p_type == 1:
        loads.append((p_vaddr, p_offset, p_filesz, p_flags))


def off2va(off):
    for va, o, sz, fl in loads:
        if o <= off < o + sz:
            return va + off - o
    return None


def va2off(va):
    for v, o, sz, fl in loads:
        if v <= va < v + sz:
            return o + va - v
    return None


text = [(va, o, sz) for va, o, sz, fl in loads if fl & 1]
words = {}
for va0, o, sz in [(va, o, sz) for va, o, sz, fl in loads]:
    for k in range(o - o % 4, o + sz - 3, 4):
        words.setdefault(struct.unpack_from('<I', data, k)[0], []).append(va0 + k - o)

def targets(name):
    if name.startswith('0x'):  # an address (a global): its users
        yield int(name, 16)
        return
    s = name.encode() + b'\0'
    pos = data.find(s)
    while pos >= 0:
        if pos == 0 or data[pos - 1] == 0:
            yield off2va(pos)
        pos = data.find(s, pos + 1)


for name in sys.argv[2:]:
    for va in targets(name):
            print('"%s" at va %#x' % (name, va))
            for at in words.get(va, []):
                print('  pointer at %#x' % at)
            # PC-relative literals: word W at L with va - W within 4 KB of L (the add that uses it follows the ldr)
            for va0, o, sz in text:
                for k in range(o, o + sz - 3, 4):
                    w = struct.unpack_from('<I', data, k)[0]
                    pc = (va - w) & 0xFFFFFFFF
                    lit = va0 + k - o
                    if abs(pc - lit) >= 4096 or pc == lit:
                        continue
                    arm = va2off(pc - 8)
                    if arm is not None and arm % 4 == 0 and (struct.unpack_from('<I', data, arm)[0] & 0x0FFF0FF0) == 0x008F0000:
                        rm = struct.unpack_from('<I', data, arm)[0] & 0xF
                        # the ldr rM,[pc,#n] that loads this literal, up to 64 instructions before the add
                        for a in range(pc - 8 - 4, pc - 8 - 4 * 64, -4):
                            ao = va2off(a)
                            if ao is None:
                                break
                            w2 = struct.unpack_from('<I', data, ao)[0]
                            if (w2 & 0x0F7F0000) == 0x051F0000 and ((w2 >> 12) & 0xF) == rm:
                                imm = w2 & 0xFFF
                                if a + 8 + (imm if (w2 >> 23) & 1 else -imm) == lit:
                                    print('  ARM   ldr at %#x, add rX,pc at %#x (literal %#x)' % (a, pc - 8, lit))
                                break


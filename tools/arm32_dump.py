# 32-bit words of a 32-bit ARM ELF from a virtual address, 4 a line with their addresses (vtables, tables).
# Usage: python -I arm32_dump.py <so> <hexaddr> <count>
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
        loads.append((p_vaddr, p_offset, p_filesz))


def va2off(va):
    for v, o, sz in loads:
        if v <= va < v + sz:
            return o + va - v
    return None


start = int(sys.argv[2], 16)
count = int(sys.argv[3])
for k in range(0, count, 4):
    va = start + 4 * k
    off = va2off(va)
    if off is None:
        break
    n = min(4, count - k)
    words = struct.unpack_from(f'<{n}I', data, off)
    print(f"0x{va:x}: " + " ".join(f"{w:08x}" for w in words))

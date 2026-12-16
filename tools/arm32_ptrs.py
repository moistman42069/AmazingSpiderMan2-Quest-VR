# Where a 32-bit ARM ELF holds a given 32-bit value (vtable slots, function pointer tables), as virtual addresses,
# with the words around each hit. Usage: python -I arm32_ptrs.py <so> <hexvalue> [<hexvalue>...]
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


def off2va(off):
    for va, o, sz in loads:
        if o <= off < o + sz:
            return va + off - o
    return None


for arg in sys.argv[2:]:
    value = int(arg, 16)
    needle = struct.pack('<I', value)
    print(f"0x{value:x}:")
    start = 0
    while True:
        k = data.find(needle, start)
        if k < 0:
            break
        start = k + 1
        if k % 4:
            continue
        va = off2va(k)
        around = struct.unpack_from('<9I', data, k - 16)
        print(f"  at va 0x{va:x} (file 0x{k:x}): " + " ".join(f"{w:08x}" for w in around))

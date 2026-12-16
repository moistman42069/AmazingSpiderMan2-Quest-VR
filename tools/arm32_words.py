# The 32-bit words at guest addresses (ELF virtual addresses) of a 32-bit ARM ELF, for HookSpec.expect checks.
# Usage: python -I arm32_words.py <so> <hexaddr> [<hexaddr>...]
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


for arg in sys.argv[2:]:
    va = int(arg, 16)
    off = va2off(va)
    if off is None:
        print(f"0x{va:x}: not in a load segment")
        continue
    words = struct.unpack_from('<4I', data, off)
    print(f"0x{va:x}: " + " ".join(f"{w:08x}" for w in words))

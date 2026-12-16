# Gameloft obb reader (TASM2): a ZIP whose header fields are XOR'd with 0x42,0xC2 (by offset parity within the
# field run), names XOR'd with 0xCD, file data stored as is. EOCD is plain. Lists or extracts entries.
#   python -I obb.py list  <obb>
#   python -I obb.py extract <obb> <outdir> [substring]
import struct, sys, os

K2 = (0x42, 0xC2)              # every 2-byte field
K4 = (0x17, 0x40, 0x45, 0x03)  # every 4-byte field

def unfields(b, layout):
    # layout: field sizes in order (2 or 4); each field XOR'd with its own key
    out = bytearray(); p = 0
    for n in layout:
        k = K2 if n == 2 else K4
        out += bytes(b[p + i] ^ k[i] for i in range(n)); p += n
    return bytes(out)

CD_LAYOUT = (2, 2, 2, 2, 2, 2, 4, 4, 4, 2, 2, 2, 2, 2, 4, 4)
LH_LAYOUT = (2, 2, 2, 2, 2, 4, 4, 4, 2, 2)

def entries(path):
    f = open(path, 'rb')
    f.seek(0, 2); size = f.tell()
    f.seek(max(0, size - 65557)); tail = f.read()
    e = tail.rfind(b'PK\x05\x06')
    if e < 0: raise SystemExit('no EOCD')
    n_total = struct.unpack_from('<H', tail, e + 10)[0]
    cd_size, cd_off = struct.unpack_from('<II', tail, e + 12)
    f.seek(cd_off); cd = f.read(cd_size)
    out = []; p = 0
    for _ in range(n_total):
        sig = cd[p:p+4]
        hdr = unfields(cd[p+4:p+46], CD_LAYOUT)  # 42 bytes of fields after the signature
        (vmade, vneed, flags, method, mtime, mdate, crc, csize, usize, nlen, xlen, clen, disk, iattr, eattr,
         lho) = struct.unpack('<HHHHHHIIIHHHHHII', hdr)
        name = bytes(c ^ 0xCD for c in cd[p+46:p+46+nlen]).decode('latin-1')
        out.append(dict(name=name, method=method, csize=csize, usize=usize, lho=lho, crc=crc, sig=sig.hex()))
        p += 46 + nlen + xlen + clen
    return f, out

def data_offset(f, lho):
    f.seek(lho); h = f.read(30)
    nlen, xlen = struct.unpack('<HH', unfields(h[4:30], LH_LAYOUT)[22:26])
    return lho + 30 + nlen + xlen

if __name__ == '__main__':
    cmd, path = sys.argv[1], sys.argv[2]
    f, es = entries(path)
    if cmd == 'list':
        for e in es:
            print('%10d %10d m%d %08x %s' % (e['usize'], e['csize'], e['method'], e['lho'], e['name']))
    elif cmd == 'extract':
        outdir = sys.argv[3]; sub = sys.argv[4] if len(sys.argv) > 4 else ''
        import zlib
        for e in es:
            if sub and sub not in e['name']: continue
            off = data_offset(f, e['lho']); f.seek(off); data = f.read(e['csize'])
            if e['method'] == 8: data = zlib.decompress(data, -15)
            elif e['method'] != 0: print('skip method', e['method'], e['name']); continue
            dst = os.path.join(outdir, e['name'].replace('\\', '/'))
            os.makedirs(os.path.dirname(dst) or outdir, exist_ok=True)
            open(dst, 'wb').write(data)
            print('ok', len(data), e['name'])


# ---- rewriting (tools/vr_data.py): the same container back, with some entries' data replaced ----
def read_all(blob):
    """Every entry of an obb/pak held in `blob`, with what writing it back needs."""
    import struct as st
    e = blob.rfind(b'PK\x05\x06', max(0, len(blob) - 65557))
    if e < 0: raise SystemExit('no EOCD')
    n_total = st.unpack_from('<H', blob, e + 10)[0]
    cd_size, cd_off = st.unpack_from('<II', blob, e + 12)
    out = []; p = cd_off
    for _ in range(n_total):
        csig = blob[p:p + 4]
        cf = list(st.unpack('<HHHHHHIIIHHHHHII', unfields(blob[p + 4:p + 46], CD_LAYOUT)))
        nlen, xlen, clen = cf[9], cf[10], cf[11]
        name_x = blob[p + 46:p + 46 + nlen]
        cextra = blob[p + 46 + nlen:p + 46 + nlen + xlen]
        ccomment = blob[p + 46 + nlen + xlen:p + 46 + nlen + xlen + clen]
        p += 46 + nlen + xlen + clen
        lho = cf[15]
        lsig = blob[lho:lho + 4]
        lf = list(st.unpack('<HHHHHIIIHH', unfields(blob[lho + 4:lho + 30], LH_LAYOUT)))
        lextra = blob[lho + 30 + lf[8]:lho + 30 + lf[8] + lf[9]]
        doff = lho + 30 + lf[8] + lf[9]
        data = blob[doff:doff + cf[7]]
        name = bytes(c ^ 0xCD for c in name_x).decode('latin-1')
        out.append(dict(name=name, name_x=name_x, csig=csig, cf=cf, cextra=cextra, ccomment=ccomment, lsig=lsig, lf=lf,
                        lextra=lextra, data=data))
    return out, blob[e:e + 22], blob[e + 22:]


def content(entry):
    import zlib
    if entry['cf'][3] == 8: return zlib.decompress(entry['data'], -15)
    if entry['cf'][3] == 0: return entry['data']
    raise SystemExit('method %d: %s' % (entry['cf'][3], entry['name']))


def replace(entry, data):
    """`data` as the entry's new content, compressed as the entry was (deflate or stored)."""
    import zlib
    crc = zlib.crc32(data) & 0xFFFFFFFF
    if entry['cf'][3] == 8:
        c = zlib.compressobj(9, zlib.DEFLATED, -15); packed = c.compress(data) + c.flush()
    else:
        packed = data
    entry['data'] = packed
    for f, (ci, si, ui) in ((entry['cf'], (6, 7, 8)), (entry['lf'], (5, 6, 7))):
        f[ci] = crc; f[si] = len(packed); f[ui] = len(data)


def write_all(entries, eocd, tail):
    import struct as st
    body = bytearray(); cd = bytearray()
    for en in entries:
        lho = len(body)
        lf = en['lf']; lf[8] = len(en['name_x']); lf[9] = len(en['lextra'])
        body += en['lsig'] + unfields(st.pack('<HHHHHIIIHH', *lf), LH_LAYOUT) + en['name_x'] + en['lextra'] + en['data']
        cf = en['cf']; cf[9] = len(en['name_x']); cf[10] = len(en['cextra']); cf[11] = len(en['ccomment']); cf[15] = lho
        cd += en['csig'] + unfields(st.pack('<HHHHHHIIIHHHHHII', *cf), CD_LAYOUT) + en['name_x'] + en['cextra'] + \
            en['ccomment']
    e = bytearray(eocd)
    st.pack_into('<HHII', e, 8, len(entries), len(entries), len(cd), len(body))
    return bytes(body + cd + e + tail)

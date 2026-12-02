#!/usr/bin/env python3
"""Turn WinPlay crash offsets ("W+1a2b3") into function names using WinPlay.pdb.
usage: sym.py WinPlay.pdb WinPlay.exe 0x1a2b3 [0x...]"""
import struct, sys

def msf_streams(data):
    bs, fpm, nblocks, dirbytes, _, mapaddr = struct.unpack_from('<IIIIII', data, 32)
    nmap = (dirbytes + bs - 1) // bs
    dirblocks = struct.unpack_from('<%dI' % nmap, data, mapaddr * bs)
    d = b''.join(data[b * bs:(b + 1) * bs] for b in dirblocks)[:dirbytes]
    n = struct.unpack_from('<I', d, 0)[0]
    sizes = struct.unpack_from('<%dI' % n, d, 4)
    pos = 4 + 4 * n
    streams = []
    for sz in sizes:
        if sz == 0xFFFFFFFF: sz = 0
        cnt = (sz + bs - 1) // bs
        blocks = struct.unpack_from('<%dI' % cnt, d, pos); pos += 4 * cnt
        streams.append(b''.join(data[b * bs:(b + 1) * bs] for b in blocks)[:sz])
    return streams

def symbols(pdb):
    st = msf_streams(open(pdb, 'rb').read())
    dbi = st[3]
    symrec = struct.unpack_from('<H', dbi, 20)[0]
    out = []
    # public symbols and procedure records, from the symbol record stream
    s = st[symrec]; p = 0
    while p + 4 <= len(s):
        ln, kind = struct.unpack_from('<HH', s, p)
        if kind == 0x110E:   # S_PUB32: flags, offset, segment, name
            _, off, seg = struct.unpack_from('<IIH', s, p + 4)
            name = s[p + 14:s.index(b'\0', p + 14)].decode(errors='replace')
            out.append((seg, off, name))
        p += ln + 2
    # module symbol streams: S_GPROC32 / S_LPROC32 (static functions too)
    mod_size = struct.unpack_from('<i', dbi, 24)[0]
    q = 64; end = 64 + mod_size
    while q < end:
        stream = struct.unpack_from('<H', dbi, q + 34)[0]
        symbytes = struct.unpack_from('<I', dbi, q + 36)[0]
        q2 = q + 64
        q2 = dbi.index(b'\0', q2) + 1; q2 = dbi.index(b'\0', q2) + 1
        q = (q2 + 3) & ~3
        if stream == 0xFFFF or stream >= len(st): continue
        m = st[stream]; r = 4
        while r + 4 <= min(symbytes, len(m)):
            ln, kind = struct.unpack_from('<HH', m, r)
            if kind in (0x1110, 0x110F, 0x1146, 0x1147):   # S_GPROC32, S_LPROC32 (+ _ID)
                plen, off, seg = struct.unpack_from('<I', m, r + 16)[0], struct.unpack_from('<I', m, r + 32)[0], struct.unpack_from('<H', m, r + 36)[0]
                name = m[r + 39:m.index(b'\0', r + 39)].decode(errors='replace')
                out.append((seg, off, name + ' (%d bytes)' % plen))
            if ln < 2: break
            r += ln + 2
    return out

def sections(exe):
    b = open(exe, 'rb').read(); pe = struct.unpack_from('<I', b, 0x3c)[0]
    n = struct.unpack_from('<H', b, pe + 6)[0]; opt = struct.unpack_from('<H', b, pe + 20)[0]
    sec = pe + 24 + opt
    return [struct.unpack_from('<I', b, sec + i * 40 + 12)[0] for i in range(n)]

if __name__ == '__main__':
    pdb, exe = sys.argv[1], sys.argv[2]
    vas = sections(exe)
    syms = sorted(((vas[seg - 1] + off), name) for seg, off, name in symbols(pdb) if 0 < seg <= len(vas))
    for a in sys.argv[3:]:
        rva = int(a, 16)
        best = None
        for va, name in syms:
            if va <= rva: best = (va, name)
            else: break
        print(a, '->', '%s +0x%x' % (best[1], rva - best[0]) if best else '?')

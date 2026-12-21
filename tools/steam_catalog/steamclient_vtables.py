"""Read the interface adapter vtables out of a steamclient(64).dll via MSVC RTTI.

dump(path, regex) -> {class_name: [function RVA, ...]} for classes whose RTTI name
matches regex (e.g. CAdapterSteamFriends018, CSteamUserV023). Same RVA in two tables
= same function body. No Steam code is run; the file is only read.
"""
import re
import struct
import sys


def dump(path, regex):
    d = open(path, 'rb').read()
    pat = re.compile(regex.encode())
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    opt = pe + 24
    x64 = struct.unpack_from('<H', d, opt)[0] == 0x20b
    base = struct.unpack_from('<Q', d, opt + 24)[0] if x64 else struct.unpack_from('<I', d, opt + 28)[0]
    ns = struct.unpack_from('<H', d, pe + 6)[0]
    so = opt + struct.unpack_from('<H', d, pe + 20)[0]
    secs = [struct.unpack_from('<8sIIII', d, so + 40 * i) for i in range(ns)]

    def rva(o):
        for _n, _vs, va, rs, rp in secs:
            if rp <= o < rp + rs:
                return o - rp + va

    def is_text(r):
        return any(va <= r < va + vs and n.startswith(b'.text') for n, vs, va, _rs, _rp in secs)

    P = 8 if x64 else 4
    F = '<Q' if x64 else '<I'

    def find_all(b):
        i = d.find(b)
        while i >= 0:
            yield i
            i = d.find(b, i + 1)

    out = {}
    for m in re.finditer(rb'\.\?AV([\w@?$]+)@@\x00', d):
        name = m.group(1).decode()
        if not pat.search(m.group(1)):
            continue
        td = rva(m.start()) - 2 * P
        ref = struct.pack('<I', td if x64 else td + base)
        for c in find_all(ref):
            col = c - 12
            if col < 0 or col % 4:
                continue
            sig, offs = struct.unpack_from('<II', d, col)
            if sig != (1 if x64 else 0) or offs != 0:
                continue
            if x64 and struct.unpack_from('<I', d, col + 20)[0] != rva(col):
                continue
            for v in find_all(struct.pack(F, rva(col) + base)):
                vt = v + P
                fn = []
                while True:
                    f = struct.unpack_from(F, d, vt + P * len(fn))[0] - base
                    if not 0 < f < 2 ** 31 or not is_text(f):
                        break
                    fn.append(f)
                if fn and name not in out:
                    out[name] = fn
    return out


def code_bytes(path, rvas, n=12):
    """First n bytes of each function, to tell a bare forwarder from real code."""
    d = open(path, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    opt = pe + 24
    ns = struct.unpack_from('<H', d, pe + 6)[0]
    so = opt + struct.unpack_from('<H', d, pe + 20)[0]
    secs = [struct.unpack_from('<8sIIII', d, so + 40 * i) for i in range(ns)]
    res = {}
    for r in rvas:
        for _n, vs, va, rs, rp in secs:
            if va <= r < va + rs:
                res[r] = d[r - va + rp:r - va + rp + n]
    return res


if __name__ == '__main__':
    for k, v in dump(sys.argv[1], sys.argv[2]).items():
        print(k, len(v), ' '.join('%x' % f for f in v))

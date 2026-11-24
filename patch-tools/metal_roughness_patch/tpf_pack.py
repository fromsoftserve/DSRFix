"""Add / replace textures in DSR map texture archives map/mXX/mXX_000N.tpfbhd + .tpfbdt (BHF3/BDF3,
one DCX(DFLT)-compressed single-texture TPF per entry). Heightmap team, patcher/packer lane.

Measured on every live map archive (see heightmap-patcher.md):
  BHF3 header 0x20: 'BHF3' '07D7R6\\0\\0', format 0x74 (GI_EnvM_m12: 0x54), count at 0x10, rest 0.
  entry 0x18: flags 0x40, size, bdt offset, id, name offset, uncompressed size (== size).
  names (shift-jis, NUL) packed right after the entry table, in entry order, no tail padding.
  BDT: 'BDF3' header 16 bytes, entries contiguous in entry order, each start 16-aligned, no tail.
  ids: usually == index, but 13 user-edited archives carry duplicates/gaps -> new id = max(id)+1.
  `_h` entries: '<name>.tpf.dcx', DCX DFLT level 9 (header template below), TPF 1 texture, platform 0,
  flag2 3, encoding 2; texture entry: format byte 1 (DXT1), cube 0, mips = DDS mip count, flags 0.
  TPF layout: 0x10 header | 0x14 entry | name NUL | pad to 4 | DDS; header 'data size' field =
  file size - end of names (as written by the original tools; reproduced, see `gate_tpf`).

Writes are APPEND-ONLY on the BDT: new / replacing blobs go after the last byte (16-aligned); an
untouched entry keeps its offset and bytes, so verify can require new_bdt[:len(old)] == old.
Replacing repoints the entry and orphans the old bytes (never shifts other entries).

CLI:
  py -3 tpf_pack.py gate     BHF3 no-op re-serialize over every map archive + re-synthesis of every
                             existing `_h` TPF from (name, dds, format byte) + DCX check
  py -3 tpf_pack.py proof    add + replace into a real archive (written to work/, never the game)
"""
import sys, os, struct, glob, hashlib, zlib, collections, json

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import souls_io as S

# DCX header of the live `_h` entries (sizes are patched by S.dcx_write)
DCX_TEMPLATE = bytes.fromhex(''.join((
    '44435800', '00010000', '00000018', '00000024', '00000024', '0000002c', '44435300', '00000000', '00000000',
    '44435000', '44464c54', '00000020', '09000000', '00000000', '00000000', '00000000', '00010100',
    '44434100', '00000008')))
assert len(DCX_TEMPLATE) == 0x4C


class Refused(Exception):
    pass


def md5(b):
    return hashlib.md5(b).hexdigest()


# ------------------------------------------------------------------ BHF3 model
def bhf3_parse(h):
    if h[:4] != b'BHF3':
        raise Refused('not BHF3')
    n = struct.unpack_from('<i', h, 0x10)[0]
    ents = []
    for i in range(n):
        o = 0x20 + i * 0x18
        fl, sz, off, idn, no, usz = struct.unpack_from('<IIIiII', h, o)
        e = h.index(b'\0', no)
        ents.append(dict(flags=fl, size=sz, off=off, id=idn, name=h[no:e].decode('shift_jis'), usz=usz))
    return dict(head=h[:0x20], entries=ents)


def bhf3_emit(m):
    ents = m['entries']
    out = bytearray(m['head'])
    struct.pack_into('<i', out, 0x10, len(ents))
    names = bytearray()
    base = 0x20 + 0x18 * len(ents)
    tab = bytearray()
    for e in ents:
        tab += struct.pack('<IIIiII', e['flags'], e['size'], e['off'], e['id'], base + len(names), e['usz'])
        names += e['name'].encode('shift_jis') + b'\0'
    return bytes(out + tab + names)


def entry_base(name):
    n = name.replace('\\', '/').split('/')[-1]
    return n[:-8] if n.lower().endswith('.tpf.dcx') else n.rsplit('.', 1)[0]


# ------------------------------------------------------------------ TPF
def tpf_build(name, dds, fmt=1, flags1=0, hdr_tail=b'\x00\x03\x02\x00'):
    """single-texture PC TPF exactly as the original tools wrote the map `_h` entries."""
    if dds[:4] != b'DDS ':
        raise Refused('not a DDS')
    mips = max(1, struct.unpack_from('<I', dds, 28)[0])
    caps2 = struct.unpack_from('<I', dds, 0x70)[0]
    cube = 1 if caps2 & 0x200 else 0
    nm = name.encode('shift_jis') + b'\0'
    name_end = 0x10 + 0x14 + len(nm)
    data_at = (name_end + 3) & ~3
    out = bytearray(b'TPF\0' + struct.pack('<ii', data_at + len(dds) - name_end, 1) + hdr_tail)
    out += struct.pack('<IIBBBBII', data_at, len(dds), fmt, cube, mips, flags1, 0x24, 0)
    out += nm
    out += b'\0' * (data_at - len(out))
    out += dds
    return bytes(out)


def tpf_fields(t):
    """-> (name, dds, fmt, flags1, hdr_tail) of a single-texture TPF (for re-synthesis)."""
    assert t[:4] == b'TPF\0' and struct.unpack_from('<i', t, 8)[0] == 1
    off, sz, fmt, cube, mips, fl, no, z = struct.unpack_from('<IIBBBBII', t, 0x10)
    name = t[no:t.index(b'\0', no)].decode('shift_jis')
    return name, t[off:off + sz], fmt, fl, t[0xC:0x10]


def dds_info(dds):
    fcc = dds[0x54:0x58]
    w, h = struct.unpack_from('<II', dds, 16)[::-1]
    return dict(fourcc=fcc.decode('ascii', 'replace'), w=struct.unpack_from('<I', dds, 16)[0],
                h=struct.unpack_from('<I', dds, 12)[0], mips=struct.unpack_from('<I', dds, 28)[0])


def entry_blob(name, dds, fmt=None):
    """`<name>.tpf.dcx` payload for a new `_h` texture. Only BC1/DXT1 (what every map `_h` uses)."""
    check_bc1(name, dds)
    return S.dcx_write(DCX_TEMPLATE, tpf_build(name, dds, 1 if fmt is None else fmt))


def check_bc1(name, dds):
    """refuse anything but a well-formed 2D DXT1 DDS with a full mip chain and exact payload length."""
    if len(dds) < 128 or dds[:4] != b'DDS ' or struct.unpack_from('<I', dds, 4)[0] != 124:
        raise Refused('%s: not a DDS' % name)
    fcc = dds[0x54:0x58]
    if fcc != b'DXT1':
        raise Refused('%s: %r, only DXT1 height maps are packed (match the live _h files)' % (name, fcc))
    hgt, w = struct.unpack_from('<II', dds, 12)
    mips = struct.unpack_from('<I', dds, 28)[0]
    if struct.unpack_from('<I', dds, 0x70)[0] & 0x200 or w < 1 or hgt < 1:
        raise Refused('%s: cube map / bad size' % name)
    full = max(w, hgt).bit_length()
    if mips != full:
        raise Refused('%s: %d mips, full chain for %dx%d is %d' % (name, mips, w, hgt, full))
    want, x, y = 0, w, hgt
    for _ in range(mips):
        want += max(1, (x + 3) // 4) * max(1, (y + 3) // 4) * 8
        x, y = max(1, x // 2), max(1, y // 2)
    if len(dds) != 128 + want:
        raise Refused('%s: payload %d bytes, %dx%d DXT1 x%d mips needs %d' % (name, len(dds) - 128, w, hgt, mips, want))


# ------------------------------------------------------------------ add / replace
def plan_add(h, bdt_size, items, mode='add'):
    """items: [(entry name e.g. 'm10_x_h.tpf.dcx', blob)]. mode 'add' refuses an existing name,
    'replace' repoints an existing entry (append-only), 'skip' leaves existing names alone.
    -> (new header bytes, bytes to append to the BDT, report list)."""
    m = bhf3_parse(h)
    ents = m['entries']
    by = {e['name'].lower(): e for e in ents}
    nid = max([e['id'] for e in ents] + [-1]) + 1
    tail = bytearray()
    pos = bdt_size
    rep = []
    for name, blob in items:
        pad = (-pos) % 16
        tail += b'\0' * pad; pos += pad
        ex = by.get(name.lower())
        if ex is not None:
            if mode == 'skip':
                rep.append((name, 'skipped (exists)')); continue
            if mode != 'replace':
                raise Refused('%s already in archive' % name)
            ex.update(off=pos, size=len(blob), usz=len(blob))
            rep.append((name, 'replaced (old bytes orphaned)'))
        else:
            e = dict(flags=0x40, size=len(blob), off=pos, id=nid, name=name, usz=len(blob))
            nid += 1
            ents.append(e); by[name.lower()] = e
            rep.append((name, 'added'))
        tail += blob; pos += len(blob)
    return bhf3_emit(m), bytes(tail), rep


def verify_add(h0, bdt0_size, bdt0_md5, h1, bdt1_path, items, verbatim=()):
    """-> list of problems. bdt1 must start with the old bdt bytes (md5 of that prefix checked).
    `verbatim`: entry names copied byte for byte from another archive (cross-block reuse); their TPF
    is not required to be in the canonical writer's form (20 live `_h` are user-tool repacks)."""
    verbatim = {n.lower() for n in verbatim}
    P = []
    a, b = bhf3_parse(h0), bhf3_parse(h1)
    if bhf3_emit(b) != h1: P.append('new header not stable under re-serialize')
    if a['head'][:0x10] != b['head'][:0x10] or a['head'][0x14:] != b['head'][0x14:]: P.append('BHF3 header fields changed')
    want = {n.lower(): blob for n, blob in items}
    olds = {e['name'].lower(): e for e in a['entries']}
    for i, e in enumerate(b['entries']):
        if i < len(a['entries']):
            o = a['entries'][i]
            if e['name'] != o['name'] or e['id'] != o['id'] or e['flags'] != o['flags']:
                P.append('entry %d identity changed' % i)
            if e['name'].lower() not in want and e != o:
                P.append('untouched entry %d changed' % i)
    hm = hashlib.md5()
    with open(bdt1_path, 'rb') as f:
        left = bdt0_size
        while left:
            c = f.read(min(1 << 24, left)); hm.update(c); left -= len(c)
        if hm.hexdigest() != bdt0_md5: P.append('BDT prefix differs from the original')
        names = {e['name'].lower(): e for e in b['entries']}
        for n, blob in items:
            e = names.get(n.lower())
            if e is None:
                P.append('missing ' + n); continue
            f.seek(e['off']); got = f.read(e['size'])
            if got != blob: P.append('blob mismatch ' + n)
            if e['off'] < bdt0_size: P.append('new blob inside old BDT range ' + n)
            if e['off'] % 16: P.append('unaligned ' + n)
            t = S.maybe_dcx(got)
            nm, dds, fmt, fl, ht = tpf_fields(t)
            if nm.lower() != entry_base(n).lower(): P.append('TPF texture name %s != entry %s' % (nm, n))
            if n.lower() not in verbatim and tpf_build(nm, dds, fmt, fl, ht) != t: P.append('TPF not canonical ' + n)
        f.seek(0, 2)
        end = f.tell()
    last = max(e['off'] + e['size'] for e in b['entries'])
    if end != last: P.append('BDT tail %d bytes after last entry' % (end - last))
    return P


def md5_file(p, limit=None):
    hm = hashlib.md5()
    with open(p, 'rb') as f:
        left = limit if limit is not None else os.path.getsize(p)
        while left:
            c = f.read(min(1 << 24, left))
            if not c: break
            hm.update(c); left -= len(c)
    return hm.hexdigest()


def write_bdt(src, dst, tail):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(src, 'rb') as f, open(dst, 'wb') as g:
        while True:
            c = f.read(1 << 24)
            if not c: break
            g.write(c)
        g.write(tail)


# ------------------------------------------------------------------ gates / proofs
def map_archives():
    import obj_spec_swap as O
    return sorted(glob.glob(os.path.join(O.ROOT, 'map', 'm[0-9][0-9]', '*.tpfbhd')))


def gate(out_json=None):
    res = dict(bhf3={}, tpf=collections.Counter(), tpf_fail=[], dcx=collections.Counter())
    for hp in map_archives():
        h = open(hp, 'rb').read()
        res['bhf3'][os.path.basename(hp)] = bhf3_emit(bhf3_parse(h)) == h
    nb = sum(res['bhf3'].values())
    print('BHF3 no-op re-serialize: %d / %d identical' % (nb, len(res['bhf3'])))
    # every `_h` entry: re-synthesize the TPF; DCX: decompress ok, header == template (sizes aside),
    # and whether python zlib 9 reproduces the original stream
    for hp in map_archives():
        m = bhf3_parse(open(hp, 'rb').read())
        with open(hp[:-3] + 'bdt', 'rb') as f:
            for e in m['entries']:
                if not entry_base(e['name']).lower().endswith('_h'):
                    continue
                f.seek(e['off']); raw = f.read(e['size'])
                hdr, t = S.dcx_read(raw)
                hh = bytearray(hdr); hh[0x1C:0x24] = b'\0' * 8
                res['dcx']['header==template' if bytes(hh) == DCX_TEMPLATE else 'header differs'] += 1
                res['dcx']['zlib9 bytes identical' if S.dcx_write(hdr, t) == raw else 'zlib9 bytes differ (payload same)'] += 1
                try:
                    nm, dds, fmt, fl, ht = tpf_fields(t)
                    ok = tpf_build(nm, dds, fmt, fl, ht) == t
                except Exception as ex:  # noqa
                    ok = False
                canon = t[0x1A] != 0 and struct.unpack_from('<I', t, 0x1C)[0] == 0x24  # entry: mips byte set, name right after a 0x14 entry
                if ok:
                    res['tpf']['identical'] += 1
                elif not canon:
                    res['tpf']['other writer (mips byte 0 / 0x20 entry; user-tool repack), not reproduced'] += 1
                    res['tpf_other'] = res.get('tpf_other', []) + [os.path.basename(hp) + '/' + e['name']]
                    ok = True
                else:
                    res['tpf']['differs'] += 1
                res['tpf']['fmt%d %s' % (fmt, dds[0x54:0x58].decode('ascii', 'replace'))] += 1
                res['tpf']['hdr_tail ' + ht.hex()] += 1
                res['tpf']['name==entry' if nm.lower() == entry_base(e['name']).lower() else 'name!=entry'] += 1
                if not ok:
                    res['tpf_fail'].append(os.path.basename(hp) + '/' + e['name'])
    print('existing _h TPFs re-synthesized from (name, dds, format byte):', dict(res['tpf']))
    print('their DCX:', dict(res['dcx']))
    ok = nb == len(res['bhf3']) and res['tpf']['differs'] == 0
    print('TPF GATE', 'OK' if ok else 'FAILED')
    if out_json:
        json.dump({k: (dict(v) if isinstance(v, collections.Counter) else v) for k, v in res.items()},
                  open(out_json, 'w'), indent=1)
    return ok


def proof(work):
    """add a dummy BC1 `_h` + replace an existing `_h` in a real archive copy under work/."""
    import obj_spec_swap as O
    sys.path.insert(0, os.path.join(HERE, '..', 'floor_stone_05_n_backup_2026-11-23'))
    hp = os.path.join(O.ROOT, 'map', 'm10', 'm10_0002.tpfbhd')   # smallest m10 block archive
    h0 = open(hp, 'rb').read()
    bdt0 = hp[:-3] + 'bdt'
    size0, md50 = os.path.getsize(bdt0), md5_file(bdt0)
    dds = dummy_bc1(256, 256)
    m = bhf3_parse(h0)
    victim = next((e['name'] for e in m['entries'] if entry_base(e['name']).lower().endswith('_h')), m['entries'][len(m['entries']) // 2]['name'])  # a middle entry (archive copy only)
    items = [('zz_patcher_dummy_h.tpf.dcx', entry_blob('zz_patcher_dummy_h', dds)),
             (victim, entry_blob(entry_base(victim), dds))]
    h1, tail, rep = plan_add(h0, size0, items, mode='replace')
    out = os.path.join(work, 'tpf_proof')
    os.makedirs(out, exist_ok=True)
    open(os.path.join(out, 'm10_0002.tpfbhd'), 'wb').write(h1)
    write_bdt(bdt0, os.path.join(out, 'm10_0002.tpfbdt'), tail)
    P = verify_add(h0, size0, md50, h1, os.path.join(out, 'm10_0002.tpfbdt'), items)
    # negative: 'add' mode must refuse an existing name
    try:
        plan_add(h0, size0, items[1:], mode='add'); neg = False
    except Refused:
        neg = True
    print('proof:', rep, 'problems', P, 'add-mode refuses existing name:', neg)
    ok = not P and neg
    os.remove(os.path.join(out, 'm10_0002.tpfbdt'))  # 60 MB, not needed after the check
    json.dump(dict(archive='map/m10/m10_0002', report=rep, problems=P, refuse_existing=neg, ok=ok,
                   bhd_md5=[md5(h0), md5(h1)], bdt_prefix_md5=md50, appended=len(tail)),
              open(os.path.join(out, 'tpf_proof.json'), 'w'), indent=1)
    print('TPF PROOF', 'OK' if ok else 'FAILED')
    return ok


def dummy_bc1(w, hgt, gray=128):
    """flat-gray BC1 DDS with a full mip chain (pilot/dev stand-in for a generated height)."""
    mips = []
    x, y = w, hgt
    while True:
        mips.append((x, y))
        if x == 1 and y == 1: break
        x, y = max(1, x // 2), max(1, y // 2)
    c = ((gray >> 3) << 11) | ((gray >> 2) << 5) | (gray >> 3)
    block = struct.pack('<HHI', c, c, 0)
    data = b''.join(block * (((a + 3) // 4) * ((b + 3) // 4)) for a, b in mips)
    linear = ((w + 3) // 4) * ((hgt + 3) // 4) * 8
    hdr = struct.pack('<4s7I44s2I4s5I5I', b'DDS ', 124, 0xA1007, hgt, w, linear, 0, len(mips), bytes(44),
                      32, 4, b'DXT1', 0, 0, 0, 0, 0, 0x401008, 0, 0, 0, 0)
    assert len(hdr) == 128, len(hdr)
    return hdr + data


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'gate'
    pdir = os.path.join(HERE, 'work', 'mapheight', 'build', '_proofs')
    os.makedirs(pdir, exist_ok=True)
    if cmd == 'gate':
        sys.exit(0 if gate(os.path.join(pdir, 'tpf_gate.json')) else 1)
    elif cmd == 'proof':
        sys.exit(0 if proof(pdir) else 1)

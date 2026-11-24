"""Foliage mode, shader side: give every FRPG_*Wind* vertex shader a per-draw control block at VS b5.

The DLL's Foliage mode (dlaa-native src/foliage.cpp) binds b5 per draw to retune one map piece's wind sway
and to highlight the piece it has selected. Unbound, b5 reads as zero, and every term below is written so
that zero means vanilla. So these shaders are byte-for-byte vanilla in behaviour unless the DLL acts.

Vanilla wind (all 192 programs, same codegen; Vel also computes the previous frame's phase):
    phase  = dot(cb0[5].xy, pos.xz) * 0.1 + cb0[6].x * cb0[5].z (+ uv1.y/1024 * cb0[6].w)
    (Vel:  prevPhase uses cb0[6].x * cb0[5].w)
    amp    = uv1.x/1024 * cb0[6].y, horizontal along cb0[5].xy, vertical * cb0[6].z
    cb0[5] = gVC_WindParam_0 (dir.x, dir.z, speed, prevSpeed), cb0[6] = gVC_WindParam_1 (time, strength, vert, phase)

Patch:
  1. dcl_constantbuffer CB5[8]; dcl_temps += 4 (W0, W1, C, H).
  2. Prologue:  W0 = cb0[5] * (1 + cb5[0]) + cb5[1]
                W1 = cb0[6] * (1 + cb5[2]) + cb5[3]
     and every later read of cb0[5] / cb0[6] reads W0 / W1 instead. Every pass (colour, depth, shadow,
     velocity) sees the same retuned wind, so shadows and motion vectors follow the leaves.
  3. Highlight: the vertex colour output (mul oN, v4, <tint>) goes to temp C, then
                oN.rgb = C.rgb * (1 + cb5[5].x) + cb5[4].rgb ;  oN.a = C.a
     (the DLL sends cb5[5].x = -h and cb5[4] = h * colour, so h = 0 is vanilla).

The DLL recognises patched programs by the CB5 declaration.

    py -3 wind_patch.py --dry-run
    py -3 wind_patch.py            # build/FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx (from original/, vanilla)
    py -3 wind_patch.py --install  # copies it into shader/ (vanilla kept in original/)
"""
import argparse, hashlib, os, shutil, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dxbc
from patch_shaders import GAME, read_dcx, write_dcx, bnd3_entries, bnd3_rebuild, disassemble

NAME = 'FRPG_FlverPBL_vpo_DX11.shaderbnd.dcx'
VANILLA_MD5 = '3f13b5bc5f7e40e84025d4892c56321f'
CB_SLOT, CB_SIZE = 5, 8
OP_DCL_CB, OP_DCL_TEMPS, OP_ADD, OP_MAD, OP_MOV, OP_MUL = 0x59, 0x68, 0x00, 0x32, 0x36, 0x38
T_TEMP, T_INPUT, T_OUTPUT, T_IMM32, T_IMM64, T_CB = 0, 1, 2, 4, 5, 8
DECL_OPS = dxbc.DECL_OPS


# ---------------------------------------------------------------- operand walker
def operand_end(t, p):
    """Index just past the operand starting at t[p] (handles extended tokens, immediates, relative indices)."""
    tok = t[p]
    q = p + 1
    ext = tok & 0x80000000
    while ext:
        ext = t[q] & 0x80000000
        q += 1
    typ = (tok >> 12) & 0xFF
    ncomp = tok & 3
    if typ == T_IMM32:
        return q + (1 if ncomp == 1 else 4)
    if typ == T_IMM64:
        return q + (2 if ncomp == 1 else 8)
    dim = (tok >> 20) & 3
    for k in range(dim):
        rep = (tok >> (22 + 3 * k)) & 7
        if rep == 0:
            q += 1
        elif rep == 1:
            q += 2
        elif rep == 2:
            q = operand_end(t, q)
        elif rep == 3:
            q = operand_end(t, q + 1)
        elif rep == 4:
            q = operand_end(t, q + 2)
        else:
            raise ValueError('index rep %d' % rep)
    return q


def split_operands(toks):
    """-> (head tokens [opcode + extended opcode tokens], [operand token lists])."""
    p = 1
    ext = toks[0] & 0x80000000
    while ext:
        ext = toks[p] & 0x80000000
        p += 1
    head, ops = toks[:p], []
    while p < len(toks):
        e = operand_end(toks, p)
        ops.append(toks[p:e])
        p = e
    return head, ops


def join(op, head, ops):
    out = list(head) + [x for o in ops for x in o]
    out[0] = (out[0] & ~(0x7F << 24)) | (len(out) << 24)
    return (op, out)


def n_ext(o):
    n = 0
    while o[n] & 0x80000000:
        n += 1
    return n


def is_cb0(o, index):
    tok = o[0]
    if (tok >> 12) & 0xFF != T_CB or (tok >> 20) & 3 != 2 or (tok >> 22) & 0x3F != 0:
        return False
    k = 1 + n_ext(o)
    return o[k] == 0 and o[k + 1] == index


def cb_to_temp(o, reg):
    tok = o[0]
    tok &= ~((0xFF << 12) | (3 << 20) | (0x1FF << 22))
    tok |= (T_TEMP << 12) | (1 << 20)
    k = 1 + n_ext(o)
    return [tok] + o[1:k] + [reg]


def reg_of(o, typ):
    if (o[0] >> 12) & 0xFF != typ or (o[0] >> 20) & 3 != 1 or (o[0] >> 22) & 7 != 0:
        return None
    return o[1 + n_ext(o)]


def out_to_temp(o, reg):
    tok = (o[0] & ~(0xFF << 12)) | (T_TEMP << 12)
    k = 1 + n_ext(o)
    return [tok] + o[1:k] + [reg]


def mask_of(o):
    return ''.join(c for i, c in enumerate('xyzw') if (o[0] >> (4 + i)) & 1)


def colour_output(ch):
    """Output register of semantic COLOR0 from the OSGN chunk, or None."""
    body = dict((c, b) for c, b in ch).get(b'OSGN')
    if body is None:
        return None
    n = struct.unpack_from('<I', body, 0)[0]
    for i in range(n):
        name_off, sem_idx, _, _, reg = struct.unpack_from('<5I', body, 8 + 24 * i)
        name = body[name_off:body.index(b'\0', name_off)]
        if name == b'COLOR' and sem_idx == 0:
            return reg
    return None


def out_dst(reg, comps):
    mask = sum(1 << 'xyzw'.index(c) for c in comps)
    return [0x00100002 | (T_OUTPUT << 12) | (mask << 4), reg]


# ---------------------------------------------------------------- patch
def patch(blob):
    ch = dxbc.chunks(blob)
    names = [c for c, _ in ch]
    si = names.index(b'SHEX')
    ver, I = dxbc.split_instructions(ch[si][1])
    assert not any(op == OP_DCL_CB and t[2] == CB_SLOT for op, t in I), 'cb5 already declared'
    ti = next(n for n, (op, _) in enumerate(I) if op == OP_DCL_TEMPS)
    base = I[ti][1][1]
    W0, W1, C, H = base, base + 1, base + 2, base + 3
    I[ti] = (OP_DCL_TEMPS, [I[ti][1][0], base + 4])
    tmpl = next(t for op, t in I if op == OP_DCL_CB)
    last = max(n for n, (op, _) in enumerate(I) if op == OP_DCL_CB)
    I.insert(last + 1, (OP_DCL_CB, [tmpl[0] & ~(1 << 11), tmpl[1], CB_SLOT, CB_SIZE]))
    first = next(n for n, (op, _) in enumerate(I) if op not in DECL_OPS)

    creg = colour_output(ch)
    out, reads, written = [], {5: 0, 6: 0}, ''
    for op, toks in I[first:]:
        head, ops = split_operands(toks)
        new = []
        for k, o in enumerate(ops):
            for idx, reg in ((5, W0), (6, W1)):
                if is_cb0(o, idx):
                    o = cb_to_temp(o, reg)
                    reads[idx] += 1
            new.append(o)
        ops = new
        if creg is not None and ops and reg_of(ops[0], T_OUTPUT) == creg:
            written += mask_of(ops[0])  # every write of the colour output goes to C instead
            ops[0] = out_to_temp(ops[0], C)
        if op == 0x3E and creg is not None and written:  # ret: highlight, then the real colour write
            m = ''.join(c for c in 'xyzw' if c in written)
            rgb = ''.join(c for c in m if c in 'xyz')
            if rgb:
                sw = rgb + rgb[-1] * (4 - len(rgb))
                out.append(dxbc.instr(OP_MAD, dxbc.temp_dst_mask(H, rgb), dxbc.temp_src_swizzle(C, sw),
                                      dxbc.cb_src(CB_SLOT, 5, 'xxxx'), dxbc.temp_src_swizzle(C, sw)))
                out.append(dxbc.instr(OP_ADD, out_dst(creg, rgb), dxbc.temp_src_swizzle(H, sw), dxbc.cb_src(CB_SLOT, 4, sw)))
            if 'w' in m:
                out.append(dxbc.instr(OP_MOV, out_dst(creg, 'w'), dxbc.temp_src_swizzle(C, 'wwww')))
        out.append(join(op, head, ops))
    hl = 1 if creg is not None and written else 0
    assert sum(1 for op, _ in I[first:] if op == 0x3E) <= 1, 'more than one ret'

    pro = [
        dxbc.instr(OP_MAD, dxbc.temp_dst_mask(W0, 'xyzw'), dxbc.cb_src(0, 5, 'xyzw'), dxbc.cb_src(CB_SLOT, 0, 'xyzw'),
                   dxbc.cb_src(0, 5, 'xyzw')),
        dxbc.instr(OP_ADD, dxbc.temp_dst_mask(W0, 'xyzw'), dxbc.temp_src_swizzle(W0, 'xyzw'), dxbc.cb_src(CB_SLOT, 1, 'xyzw')),
        dxbc.instr(OP_MAD, dxbc.temp_dst_mask(W1, 'xyzw'), dxbc.cb_src(0, 6, 'xyzw'), dxbc.cb_src(CB_SLOT, 2, 'xyzw'),
                   dxbc.cb_src(0, 6, 'xyzw')),
        dxbc.instr(OP_ADD, dxbc.temp_dst_mask(W1, 'xyzw'), dxbc.temp_src_swizzle(W1, 'xyzw'), dxbc.cb_src(CB_SLOT, 3, 'xyzw')),
    ]
    I = I[:first] + pro + out
    ch[si] = (b'SHEX', dxbc.join_instructions(ver, I))
    return dxbc.build(ch), reads, hl


def read_dcx_bytes(b):
    import zlib
    zs = b.index(b'DCA\0') + 8
    data = zlib.decompress(b[zs:])
    assert len(data) == struct.unpack('>I', b[0x1C:0x20])[0]
    return b[:zs], data


def verify(pb):
    """cb0[5] / cb0[6] may be read only by the 4 prologue instructions (2 reads each); b5 declared once."""
    ch = dxbc.chunks(pb)
    names = [c for c, _ in ch]
    ver, I = dxbc.split_instructions(ch[names.index(b'SHEX')][1])
    assert sum(1 for op, t in I if op == OP_DCL_CB and t[2] == CB_SLOT) == 1
    first = next(n for n, (op, _) in enumerate(I) if op not in DECL_OPS)
    for n, (op, toks) in enumerate(I[first:]):
        _, ops = split_operands(toks)
        hits = sum(1 for o in ops for idx in (5, 6) if is_cb0(o, idx))
        if n < 4:
            assert hits == (2, 0, 2, 0)[n], ('prologue', n, hits)  # mad W0, add W0, mad W1, add W1
        else:
            assert hits == 0, ('cb0[5]/cb0[6] still read after the prologue', n)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dry-run', action='store_true')
    ap.add_argument('--install', action='store_true')
    ap.add_argument('--dump', help='write the disassembly of this program before/after to build/')
    a = ap.parse_args()
    here = os.path.dirname(os.path.abspath(__file__))
    src = os.path.join(here, 'original', NAME)
    game = os.path.join(GAME, 'shader', NAME)
    if not os.path.exists(src):
        assert hashlib.md5(open(game, 'rb').read()).hexdigest() == VANILLA_MD5, 'live vpo is not vanilla'
        shutil.copy2(game, src)
    assert hashlib.md5(open(src, 'rb').read()).hexdigest() == VANILLA_MD5, 'original/ vpo is not vanilla'
    header, d = read_dcx(src)
    ents = bnd3_entries(d)
    new, stats = {}, []
    for i, e in enumerate(ents):
        name = e[-1]
        if 'Wind' not in name:
            continue
        blob = d[e[2]:e[2] + e[1]]
        pb, reads, hl = patch(blob)
        # every wind program reads both wind params; colour passes have exactly one vertex-colour write
        assert reads[5] >= 2 and reads[6] >= 2, (name, reads)
        colour = name.endswith(('_Non.vpo', '_DepAlp.vpo', '_VelAlp.vpo')) or hl
        assert hl <= 1, (name, hl)
        disassemble(pb)  # D3DDisassemble must accept the patched program
        verify(pb)
        stats.append((name, reads[5], reads[6], hl))
        new[i] = pb
        if a.dump and name == a.dump:
            os.makedirs(os.path.join(here, 'build'), exist_ok=True)
            open(os.path.join(here, 'build', name + '.before.txt'), 'w').write(disassemble(blob))
            open(os.path.join(here, 'build', name + '.after.txt'), 'w').write(disassemble(pb))
    by_pass = {}
    for n, r5, r6, hl in stats:
        k = n.rsplit('_', 1)[1][:-4]
        by_pass.setdefault(k, [0, 0])
        by_pass[k][0] += 1
        by_pass[k][1] += hl
    print('%d wind programs patched; per pass (programs, with highlight): %s' % (len(stats), by_pass))
    assert len(stats) == 192, len(stats)
    if a.dry_run:
        return
    out = write_dcx(header, bnd3_rebuild(d, ents, new))
    # read back: same 676 names; wind entries = the patched blobs, everything else byte-identical to vanilla
    _, back = read_dcx_bytes(out)
    bents = bnd3_entries(back)
    assert [e[-1] for e in bents] == [e[-1] for e in ents]
    for i, (a_, b_) in enumerate(zip(ents, bents)):
        got = back[b_[2]:b_[2] + b_[1]]
        assert got == (new[i] if i in new else d[a_[2]:a_[2] + a_[1]]), a_[-1]
    print('read back: %d entries, %d patched, %d byte-identical' % (len(bents), len(new), len(bents) - len(new)))
    os.makedirs(os.path.join(here, 'build'), exist_ok=True)
    dst = os.path.join(here, 'build', NAME)
    open(dst, 'wb').write(out)
    print('wrote', dst, hashlib.md5(out).hexdigest())
    if a.install:
        shutil.copy2(dst, game)
        print('installed ->', game)


if __name__ == '__main__':
    main()

# DXBC container helpers: checksum, chunk access, SM4/5 token stream parsing/encoding.
import struct

# ---------------------------------------------------------------- checksum
# DXBC uses MD5's transform with a non-standard final padding block.
_S = [7, 12, 17, 22] * 4 + [5, 9, 14, 20] * 4 + [4, 11, 16, 23] * 4 + [6, 10, 15, 21] * 4
_K = [int(abs(__import__('math').sin(i + 1)) * 2**32) & 0xFFFFFFFF for i in range(64)]


def _rotl(x, c):
    return ((x << c) | (x >> (32 - c))) & 0xFFFFFFFF


def _transform(state, block):
    M = struct.unpack('<16I', block)
    a, b, c, d = state
    for i in range(64):
        if i < 16:
            f = (b & c) | (~b & d); g = i
        elif i < 32:
            f = (d & b) | (~d & c); g = (5 * i + 1) % 16
        elif i < 48:
            f = b ^ c ^ d; g = (3 * i + 5) % 16
        else:
            f = c ^ (b | ~d); g = (7 * i) % 16
        f = (f + a + _K[i] + M[g]) & 0xFFFFFFFF
        a, d, c = d, c, b
        b = (b + _rotl(f, _S[i])) & 0xFFFFFFFF
    return [(x + y) & 0xFFFFFFFF for x, y in zip(state, (a, b, c, d))]


def checksum(blob):
    data = blob[20:]
    state = [0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476]
    full = len(data) // 64 * 64
    for o in range(0, full, 64):
        state = _transform(state, data[o:o + 64])
    tail = data[full:]
    bits = (len(data) * 8) & 0xFFFFFFFF
    tag = struct.pack('<I', ((bits >> 2) | 1) & 0xFFFFFFFF)
    if len(tail) < 56:
        blk = struct.pack('<I', bits) + tail + b'\x80'
        blk += b'\0' * (60 - len(blk)) + tag
        state = _transform(state, blk)
    else:
        blk = tail + b'\x80'
        blk += b'\0' * (64 - len(blk))
        state = _transform(state, blk)
        state = _transform(state, struct.pack('<I', bits) + b'\0' * 56 + tag)
    return struct.pack('<4I', *state)


def with_checksum(blob):
    blob = bytearray(blob)
    blob[4:20] = checksum(bytes(blob))
    return bytes(blob)


# ---------------------------------------------------------------- chunks
def chunks(blob):
    n = struct.unpack('<I', blob[28:32])[0]
    out = []
    for i in range(n):
        o = struct.unpack('<I', blob[32 + 4 * i:36 + 4 * i])[0]
        out.append((blob[o:o + 4], blob[o + 8:o + 8 + struct.unpack('<I', blob[o + 4:o + 8])[0]]))
    return out


def build(chunk_list):
    n = len(chunk_list)
    hdr = 32 + 4 * n
    offs, body, pos = [], b'', hdr
    for fourcc, data in chunk_list:
        offs.append(pos)
        piece = fourcc + struct.pack('<I', len(data)) + data
        body += piece; pos += len(piece)
    blob = b'DXBC' + b'\0' * 16 + struct.pack('<III', 1, pos, n) + struct.pack('<%dI' % n, *offs) + body
    return with_checksum(blob)


# ---------------------------------------------------------------- SHEX tokens
OP_MAD, OP_MUL, OP_LOG, OP_ADD = 0x32, 0x38, 0x2F, 0x00
OP_DCL_TEMPS, OP_CUSTOMDATA = 0x68, 0x35
DECL_OPS = set(range(0x58, 0x6B)) | set(range(0x8F, 0xA3)) | {OP_CUSTOMDATA}


def split_instructions(shex):
    """Returns (version, [ (opcode, [dwords]) ... ]) from a SHDR/SHEX chunk body."""
    toks = struct.unpack('<%dI' % (len(shex) // 4), shex)
    ver, length = toks[0], toks[1]
    assert length == len(toks), (length, len(toks))
    out, p = [], 2
    while p < length:
        op = toks[p] & 0x7FF
        if op == OP_CUSTOMDATA:
            n = toks[p + 1]
        else:
            n = (toks[p] >> 24) & 0x7F
        assert n > 0
        out.append((op, list(toks[p:p + n])))
        p += n
    return ver, out


def join_instructions(ver, instrs):
    toks = [ver, 0]
    for _, t in instrs:
        toks += t
    toks[1] = len(toks)
    return struct.pack('<%dI' % len(toks), *toks)


# operand encoders (4-component temp, 1-component immediate)
def temp_dst(reg, comp):
    return [0x00100002 | ((1 << comp) << 4), reg]


def temp_src_replicate(reg, comp):
    sw = comp | (comp << 2) | (comp << 4) | (comp << 6)
    return [0x00100002 | (1 << 2) | (sw << 4), reg]


def temp_dst_mask(reg, comps):
    mask = sum(1 << 'xyzw'.index(c) for c in comps)
    return [0x00100002 | (mask << 4), reg]


def temp_src_swizzle(reg, swz):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    return [0x00100002 | (1 << 2) | (sw << 4), reg]


def cb_src(slot, index, swz):
    sw = sum('xyzw'.index(c) << (2 * i) for i, c in enumerate(swz))
    # 4-comp, swizzle mode, type CONSTANT_BUFFER (8), 2D index, both immediate32
    return [0x00000002 | (1 << 2) | (sw << 4) | (8 << 12) | (2 << 20), slot, index]


def imm4(a, b, c, d):
    return [0x00004002] + [struct.unpack('<I', struct.pack('<f', f))[0] for f in (a, b, c, d)]


SATURATE = 1 << 13
OP_DP3 = 0x10


def imm1(f):
    return [0x00004001, struct.unpack('<I', struct.pack('<f', f))[0]]


def instr(op, *operands, sat=False):
    body = [t for o in operands for t in o]
    return (op, [op | (SATURATE if sat else 0) | ((1 + len(body)) << 24)] + body)

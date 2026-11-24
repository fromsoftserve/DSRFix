"""Small numpy BC1 (DXT1) encoder for gray height maps + DDS writer.

The POM shader reads t10.x, so the red channel (5-bit endpoints) is what the error is measured on.
Endpoints are gray-ish 565 (R5 = B5, G6 = 2*R5 or nearest), always 4-colour mode (color0 > color1).
Per block: min/max line fit in R5 space, then a small endpoint neighbourhood search (refinement)."""
import struct
import numpy as np


def _blocks(img):
    h, w = img.shape
    ph, pw = max(4, (h + 3) // 4 * 4), max(4, (w + 3) // 4 * 4)
    if (ph, pw) != (h, w):
        img = np.pad(img, ((0, ph - h), (0, pw - w)), mode='edge')
    bh, bw = ph // 4, pw // 4
    return img.reshape(bh, 4, bw, 4).transpose(0, 2, 1, 3).reshape(-1, 16).astype(np.float32)


def _r5_to_8(r):
    return (r * 255.0 / 31.0)


def _pack565(r5, g6, b5):
    return (r5.astype(np.uint32) << 11) | (g6.astype(np.uint32) << 5) | b5.astype(np.uint32)


def encode_gray(img):
    """img: (h, w) float 0..255 -> BC1 bytes."""
    px = _blocks(img)
    n = len(px)
    hi = np.clip(np.ceil(px.max(1) * 31 / 255), 0, 31)
    lo = np.clip(np.floor(px.min(1) * 31 / 255), 0, 31)
    best_err = np.full(n, np.inf, np.float32)
    best = np.zeros((n, 2), np.int64)
    best_idx = np.zeros((n, 16), np.int64)
    for d0 in (-1, 0, 1):
        for d1 in (-1, 0, 1):
            e0 = np.clip(hi + d0, 0, 31)
            e1 = np.clip(lo + d1, 0, 31)
            e0, e1 = np.maximum(e0, e1), np.minimum(e0, e1)
            # keep 4-colour mode: need color0 > color1 as 565 ints; equal -> nudge
            eq = e0 == e1
            e0 = np.where(eq & (e0 < 31), e0 + 1, e0)
            e1 = np.where(eq & (e0 == 31) & (e1 == 31), 30, e1)
            a, b = _r5_to_8(e0), _r5_to_8(e1)
            pal = np.stack([a, b, (2 * a + b) / 3, (a + 2 * b) / 3], 1)
            diff = np.abs(px[:, :, None] - pal[:, None, :])
            idx = diff.argmin(2)
            err = (np.take_along_axis(diff, idx[..., None], 2)[..., 0] ** 2).sum(1)
            better = err < best_err
            best_err = np.where(better, err, best_err)
            best[better] = np.stack([e0, e1], 1)[better].astype(np.int64)
            best_idx[better] = idx[better]
    r0, r1 = best[:, 0], best[:, 1]
    g0, g1 = np.clip(np.round(r0 * 63 / 31), 0, 63), np.clip(np.round(r1 * 63 / 31), 0, 63)
    c0, c1 = _pack565(r0, g0, r0), _pack565(r1, g1, r1)
    assert (c0 > c1).all()
    bits = np.zeros(n, np.uint32)
    for i in range(16):
        bits |= best_idx[:, i].astype(np.uint32) << np.uint32(2 * i)
    out = np.zeros((n, 8), np.uint8)
    out[:, 0] = c0 & 255; out[:, 1] = c0 >> 8
    out[:, 2] = c1 & 255; out[:, 3] = c1 >> 8
    for k in range(4):
        out[:, 4 + k] = (bits >> np.uint32(8 * k)) & 255
    return out.tobytes()


def decode_red(data, w, h):
    """Reference decoder (red channel of BC1, 0..255) for self-checks."""
    bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
    b = np.frombuffer(data, np.uint8).reshape(-1, 8)[:bw * bh]
    c0 = b[:, 0].astype(np.int64) | (b[:, 1].astype(np.int64) << 8)
    c1 = b[:, 2].astype(np.int64) | (b[:, 3].astype(np.int64) << 8)
    r0, r1 = ((c0 >> 11) & 31) * 255 / 31, ((c1 >> 11) & 31) * 255 / 31
    four = c0 > c1
    pal = np.stack([r0, r1, np.where(four, (2 * r0 + r1) / 3, (r0 + r1) / 2), np.where(four, (r0 + 2 * r1) / 3, 0)], 1)
    bits = b[:, 4].astype(np.int64) | (b[:, 5].astype(np.int64) << 8) | (b[:, 6].astype(np.int64) << 16) | (b[:, 7].astype(np.int64) << 24)
    idx = np.stack([(bits >> (2 * i)) & 3 for i in range(16)], 1)
    px = np.take_along_axis(pal, idx, 1).reshape(bh, bw, 4, 4).transpose(0, 2, 1, 3).reshape(bh * 4, bw * 4)
    return px[:h, :w]


def mip_chain(depth01, levels):
    """Box-filter mips of a float 0..1 map (power-of-two sizes; odd sizes fall back to stride)."""
    out = [depth01.astype(np.float64)]
    for _ in range(1, levels):
        a = out[-1]
        h, w = a.shape
        nh, nw = max(1, h // 2), max(1, w // 2)
        if h >= 2 and w >= 2 and h % 2 == 0 and w % 2 == 0:
            a = a.reshape(nh, 2, nw, 2).mean((1, 3))
        elif h >= 2 and h % 2 == 0:
            a = a.reshape(nh, 2, w).mean(1)
        elif w >= 2 and w % 2 == 0:
            a = a.reshape(h, nw, 2).mean(2)
        out.append(a)
    return out


def dds_header_bc1(w, h, mips, template=None):
    """128-byte DDS header for BC1. If `template` (a real map `_h` header) is given, all bytes are kept
    except height/width/pitch/mip count, so the flags match the shipped files exactly."""
    if template is not None:
        hd = bytearray(template[:128])
    else:
        hd = bytearray(128)
        hd[0:4] = b'DDS '
        struct.pack_into('<I', hd, 4, 124)
        struct.pack_into('<I', hd, 8, 0x000A1007)  # CAPS|HEIGHT|WIDTH|PIXELFORMAT|MIPMAPCOUNT|LINEARSIZE
        struct.pack_into('<I', hd, 76, 32)
        struct.pack_into('<I', hd, 80, 4)
        hd[84:88] = b'DXT1'
        struct.pack_into('<I', hd, 108, 0x401008)  # COMPLEX|TEXTURE|MIPMAP
    struct.pack_into('<II', hd, 12, h, w)
    struct.pack_into('<I', hd, 20, max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 8)
    struct.pack_into('<I', hd, 28, mips)
    return bytes(hd)


def write_dds(depth01, mips, template=None):
    """depth01 (h, w) float 0..1 -> full BC1 DDS bytes with `mips` levels."""
    h, w = depth01.shape
    data = bytearray()
    for lv in mip_chain(depth01, mips):
        data += encode_gray(np.clip(lv * 255, 0, 255))
    return dds_header_bc1(w, h, mips, template) + bytes(data)


def full_mips(w, h):
    n = 1
    while max(w, h) > 1:
        w, h = max(1, w // 2), max(1, h // 2)
        n += 1
    return n

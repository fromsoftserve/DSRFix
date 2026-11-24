"""Minimal numpy BC5 (ATI2) codec: two BC4 blocks per 4x4, red then green."""
import numpy as np


def mip_sizes(w, h, n):
    out = []
    for _ in range(n):
        out.append((w, h))
        w, h = max(1, w // 2), max(1, h // 2)
    return out


def _palette(e0, e1):
    e0 = e0.astype(np.float32); e1 = e1.astype(np.float32)
    p = np.empty(e0.shape + (8,), np.float32)
    p[..., 0] = e0; p[..., 1] = e1
    six = e0 > e1
    for i in range(1, 7):  # 8-value
        p[..., i + 1] = np.where(six, ((7 - i) * e0 + i * e1) / 7, 0)
    for i in range(1, 5):  # 6-value
        v = ((5 - i) * e0 + i * e1) / 5
        p[..., i + 1] = np.where(six, p[..., i + 1], v)
    p[..., 6] = np.where(six, p[..., 6], 0)
    p[..., 7] = np.where(six, p[..., 7], 255)
    return np.floor(p + 0.5)


def bc4_decode(data, w, h):
    bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
    b = np.frombuffer(data, np.uint8).reshape(-1, 8)[:bw * bh]
    pal = _palette(b[:, 0], b[:, 1])
    bits = np.zeros(len(b), np.uint64)
    for k in range(6):
        bits |= b[:, 2 + k].astype(np.uint64) << np.uint64(8 * k)
    idx = np.stack([(bits >> np.uint64(3 * i)) & np.uint64(7) for i in range(16)], 1).astype(np.int64)
    px = np.take_along_axis(pal, idx, 1).reshape(bh, bw, 4, 4).transpose(0, 2, 1, 3).reshape(bh * 4, bw * 4)
    return px[:h, :w]


def bc5_decode(data, w, h):
    bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
    b = np.frombuffer(data, np.uint8).reshape(-1, 16)[:bw * bh]
    return bc4_decode(b[:, :8].tobytes(), w, h), bc4_decode(b[:, 8:].tobytes(), w, h)


def bc4_encode(img):
    """img: (h,w) float in 0..255. 8-value mode, endpoint inset search."""
    h, w = img.shape
    ph, pw = max(4, (h + 3) // 4 * 4), max(4, (w + 3) // 4 * 4)
    if (ph, pw) != (h, w):
        img = np.pad(img, ((0, ph - h), (0, pw - w)), mode='edge')
    bh, bw = ph // 4, pw // 4
    px = img.reshape(bh, 4, bw, 4).transpose(0, 2, 1, 3).reshape(-1, 16).astype(np.float32)
    hi = np.clip(np.ceil(px.max(1)), 0, 255); lo = np.clip(np.floor(px.min(1)), 0, 255)
    best_err = np.full(len(px), np.inf, np.float32)
    best_e0 = hi.copy(); best_e1 = lo.copy(); best_idx = np.zeros((len(px), 16), np.int64)
    for d0 in range(0, 4):
        for d1 in range(0, 4):
            e0 = hi - d0; e1 = lo + d1
            ok = e0 > e1
            e0 = np.where(ok, e0, hi); e1 = np.where(ok, e1, lo)
            flat = e0 <= e1
            e0 = np.where(flat, np.minimum(e1 + 1, 255), e0)
            e1 = np.where(flat & (e0 == e1), e0 - 1, e1)
            pal = _palette(e0, e1)[:, :8]
            diff = np.abs(px[:, :, None] - pal[:, None, :])
            idx = diff.argmin(2)
            err = (np.take_along_axis(diff, idx[..., None], 2)[..., 0] ** 2).sum(1)
            better = err < best_err
            best_err = np.where(better, err, best_err)
            best_e0 = np.where(better, e0, best_e0); best_e1 = np.where(better, e1, best_e1)
            best_idx = np.where(better[:, None], idx, best_idx)
    out = np.zeros((len(px), 8), np.uint8)
    out[:, 0] = best_e0; out[:, 1] = best_e1
    bits = np.zeros(len(px), np.uint64)
    for i in range(16):
        bits |= best_idx[:, i].astype(np.uint64) << np.uint64(3 * i)
    for k in range(6):
        out[:, 2 + k] = ((bits >> np.uint64(8 * k)) & np.uint64(255)).astype(np.uint8)
    return out


def bc5_encode(r, g):
    a = bc4_encode(r); b = bc4_encode(g)
    return np.concatenate([a, b], 1).tobytes()

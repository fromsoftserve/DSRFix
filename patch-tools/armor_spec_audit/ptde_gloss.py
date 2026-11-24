"""PTDE-style tight, bright metal highlights: shared roughness post-pass (all lanes import this).

Proven on Ornstein & Smough (os_build.remap_rough, user-approved in game 2026-11-24: "their armor looks great").
On METAL texels only (G >= .5): rank the aligned PTDE spec grey within the texture; the PTDE-bright raised/clean metal goes
glossy (R_GLOSS 0.22), and the PTDE-dark cavities and grime go to the texture's rough end. The live R high-pass is kept as
micro detail, and the edge to dielectric is blended softly. G / B / A are untouched.
Fleet guard 2: the metal median never ends up rougher than live. If it would, the whole metal remap shifts down until it
matches. Already-glossy metal (e.g. Brass, median 0.40) gains contrast without going duller.

Added for the fleet (not in the O&S pass): GLOSS DEPTH GUARD. Ranking alone would give every metal texture glossy trim,
including rusty or dead iron that PTDE kept dull. The remapped R is blended with the LIVE R by
k = clip(p_hi / P_FULL, K_MIN, 1), where p_hi is the texture's PTDE 80th percentile over its metal texels. A low k keeps the
map's own roughness and contrast. (v1 pulled the gloss end toward the rough end, which flattened LG_9710's 0.11-0.93
range to 0.51-0.65.) All 15 O&S maps
have p_hi >= 0.137, so k ~= 1 there. With no aligned PTDE, the albedo luminance + cavity proxy is used with k = K_PROXY.

    from ptde_gloss import remap_rough
    rgba2, stats = remap_rough(rgba_uint8_albedo_size, P_or_None, albedo_rgba_uint8)
P must already be aligned to and resized to the albedo size (float 0..1).
"""
import numpy as np
from scipy import ndimage as ND

R_GLOSS, R_ROUGH = 0.22, 0.70
P_LO, P_HI = 15, 80          # PTDE percentiles over the texture's metal texels -> rough .. gloss
GAMMA = 0.7
DETAIL = 0.5                 # share of the live roughness high-pass that is kept
P_FULL = 0.14                # p_hi at/above this -> full gloss depth (O&S min 0.137)
K_MIN = 0.25                 # dullest PTDE metal still gets a little definition
K_PROXY = 0.8                # no aligned PTDE
PTDE_BLUR = 0.7              # px at albedo size; raise (~1.5) if PTDE is much lower-res than the albedo (mottling)


def remap_rough(rgba, P, A, ptde_blur=PTDE_BLUR):
    R = rgba[..., 0].astype(np.float32) / 255; G = rgba[..., 1].astype(np.float32) / 255
    met = G >= 0.5
    if met.sum() < 100:
        return rgba, dict(metal_px=int(met.sum()), skipped='no metal')
    if P is not None:
        sig = ND.gaussian_filter(P.astype(np.float32), ptde_blur); src = 'ptde'
    else:
        L = (A[..., :3].astype(np.float32) / 255) @ np.array([0.2126, 0.7152, 0.0722], np.float32)
        cav = L - ND.gaussian_filter(L, 8)
        rk = lambda x: (np.argsort(np.argsort(x[met])) / max(1, met.sum() - 1)).astype(np.float32)
        sig = np.zeros_like(L); sig[met] = 0.6 * rk(L) + 0.4 * rk(cav); src = 'albedo proxy'
    lo, hi = np.percentile(sig[met], [P_LO, P_HI])
    t = np.clip((sig - lo) / max(hi - lo, 1e-4), 0, 1) ** GAMMA
    k = float(np.clip(hi / P_FULL, K_MIN, 1.0)) if src == 'ptde' else K_PROXY
    p90 = float(np.percentile(R[met], 90))
    floor = min(0.12, float(np.percentile(R[met], 10)))   # never clamp mirror-like live metal up (chr lane, 2026-11-24)
    glossy_item = np.median(R[met]) < 0.35
    r_rough = p90 if glossy_item else float(np.clip(p90 + 0.12, 0.45, R_ROUGH))
    r_gloss = R_GLOSS
    Rm = r_rough + (r_gloss - r_rough) * t
    Rn = np.clip(Rm + DETAIL * (R - ND.gaussian_filter(R, 3)), floor, 0.95)
    Rn = R + k * (Rn - R)            # dull-PTDE metal: blend toward LIVE roughness (keeps its own contrast), k=1 = O&S
    w = ND.gaussian_filter(met.astype(np.float32), 1.0)
    Rf = w * Rn + (1 - w) * R
    # never duller than live at the median (all textures; O&S medians all dropped, so they are unaffected)
    if np.median(Rf[met]) > np.median(R[met]):
        Rf = np.clip(Rf - w * max(0.0, float(np.median(Rf[met]) - np.median(R[met]))), floor, 0.95)
    out = rgba.copy(); out[..., 0] = (np.clip(Rf, 0, 1) * 255 + .5).astype(np.uint8)
    q = lambda a, p: round(float(np.percentile(a[met], p)), 3)
    return out, dict(src=src, k=round(k, 3), metal_px=int(met.sum()), r_rough=round(r_rough, 3), r_gloss=round(r_gloss, 3),
                     p_lo=round(float(lo), 4), p_hi=round(float(hi), 4),
                     R_before=[q(R, 10), q(R, 50), q(R, 90)], R_after=[q(Rf, 10), q(Rf, 50), q(Rf, 90)])

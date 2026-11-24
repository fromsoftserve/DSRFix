"""Gradient field -> height -> depth.

Convention (contract, verified per format in validate.py): X = -dh/dx, Y = -dh/drow, so
dh/dcol = -sx * X / Z, dh/drow = -sy * Y / Z with sx = sy = +1 by default.

Integration: periodic Frankot-Chellappa (the textures tile). The raw FC solution has 1/f amplitude,
so very low frequencies (whole-texture tilt / bowls) dominate; a smooth high-pass in the frequency
domain removes wavelengths longer than `hp` x texture size."""
import numpy as np


def gradients(x, y, z, sx=1, sy=1, zmin=0.25):
    z = np.maximum(z, zmin)  # clamp very steep texels so a few outliers don't blow up the field
    return -sx * x / z, -sy * y / z


def frankot_chellappa(p, q, hp=0.5, hp_order=2, lowfreq_gamma=0.0):
    """p = dh/dcol, q = dh/drow (texel units). Periodic least-squares integration.
    hp: high-pass cutoff wavelength as a fraction of the texture's larger side (0 = off).
    lowfreq_gamma: extra spectral tilt f^gamma (>0 flattens the 1/f emphasis; 0 = pure FC)."""
    H, W = p.shape
    u = np.fft.fftfreq(W)[None, :]  # cycles / texel
    v = np.fft.fftfreq(H)[:, None]
    wu, wv = 2 * np.pi * u, 2 * np.pi * v
    den = wu * wu + wv * wv
    den[0, 0] = 1
    Z = (-1j * wu * np.fft.fft2(p) - 1j * wv * np.fft.fft2(q)) / den
    Z[0, 0] = 0
    f = np.sqrt(u * u + v * v)
    if hp > 0:
        fc = 1.0 / (hp * max(H, W))  # cycles / texel
        Z *= 1 - np.exp(-(f / fc) ** (2 * hp_order))
    if lowfreq_gamma:
        fn = np.maximum(f, 1.0 / max(H, W)) * max(H, W)  # in cycles per texture, >= 1
        Z *= fn ** lowfreq_gamma
    return np.real(np.fft.ifft2(Z)).astype(np.float32)


def to_depth(hgt, top_pct=99.0, deep_pct=1.0, deep_value=0.85, strength=1.0, gamma=1.0):
    """height (up = +) -> depth 0..1 (0 = top). The `top_pct` height maps to depth 0 (clamped), the
    `deep_pct` height maps to `deep_value` x strength. gamma > 1 compresses the deep tail."""
    top = np.percentile(hgt, top_pct)
    deep = np.percentile(hgt, deep_pct)
    d = (top - hgt) / max(top - deep, 1e-6)
    d = np.clip(d, 0, None) ** gamma * deep_value * strength
    return np.clip(d, 0, 1).astype(np.float32)


def flatness(p, q, hgt):
    """Flatness metrics: rms slope of the normal map, and relief range in texels relative to size.
    The score is the relief/size ratio scaled so ~1 is a strongly sculpted surface; < ~0.05 is flat."""
    rms = float(np.sqrt((p * p + q * q).mean()))
    rng = float(np.percentile(hgt, 99) - np.percentile(hgt, 1))
    return dict(rms_slope=rms, relief_texels=rng, score=rng / (0.02 * max(hgt.shape)))


def lowpass(a, sigma):
    """Periodic Gaussian blur (sigma in texels) to tame high-frequency depth noise (POM shimmer)."""
    H, W = a.shape
    f2 = np.fft.fftfreq(W)[None, :] ** 2 + np.fft.fftfreq(H)[:, None] ** 2
    return np.real(np.fft.ifft2(np.fft.fft2(a) * np.exp(-2 * np.pi ** 2 * sigma * sigma * f2))).astype(np.float32)

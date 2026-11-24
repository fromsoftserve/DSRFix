"""Normal-map decode straight from the DDS as stored (no BC1 / red-flip round trip).

BC5/ATI2: numpy codec (bc5.py, checked against PIL).  BC1/BC3/BC7 and anything else PIL reads: PIL.
Returns X, Y in -1..1 (X = R, Y = G) and Z, reconstructed when the format has no usable Z."""
import io, os, sys
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import archives as A  # noqa: E402
import bc5  # noqa: E402


def decode_rgba(dds):
    """mip 0 as float32 (h, w, 4) in 0..1 via PIL (any format PIL knows)."""
    return np.asarray(Image.open(io.BytesIO(dds)).convert('RGBA')).astype(np.float32) / 255


def decode_normal(dds):
    """-> (x, y, z, fmt) float32 arrays, x/y in -1..1."""
    info = A.dds_info(dds)
    fmt = A.fmt_name(info)
    w, h = info['w'], info['h']
    if fmt == 'BC5':
        r, g = bc5.bc5_decode(dds[info['hdr']:], w, h)
        x, y = r.astype(np.float32) / 255 * 2 - 1, g.astype(np.float32) / 255 * 2 - 1
    else:
        px = decode_rgba(dds)
        x, y = px[..., 0] * 2 - 1, px[..., 1] * 2 - 1
        # DXT5nm-style swizzle (X in alpha, R constant) -> use A as X
        if fmt == 'BC3' and px[..., 0].std() < 0.01 and px[..., 3].std() > 0.02:
            x = px[..., 3] * 2 - 1
            fmt = 'BC3nm'
    z = np.sqrt(np.clip(1 - x * x - y * y, 0, 1))  # stored Z (BC1/BC7) is ignored: BC-compressed, often unnormalised
    return x.astype(np.float32), y.astype(np.float32), z.astype(np.float32), fmt


def decode_height(dds):
    """Real `_h`: depth from R (shader reads t10.x), 0..1."""
    info = A.dds_info(dds)
    if A.fmt_name(info) == 'BC4':
        return bc5.bc4_decode(dds[info['hdr']:], info['w'], info['h']).astype(np.float32) / 255
    return decode_rgba(dds)[..., 0]

"""Compile the DX11 SSSR compute shaders into embedded headers (shaders/sssr/generated/*.h).

Run from anywhere:  py -3 shaders/sssr/compile.py
fxc flags follow the FidelityFX SDK's own HLSL build (FFX_GPU, FFX_HLSL, no half, no wave ops: cs_5_0)."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
GPU = os.path.join(ROOT, 'third_party', 'FidelityFX-SDK', 'sdk', 'include', 'FidelityFX', 'gpu')
FXC = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
OUT = os.path.join(HERE, 'generated')

# (source, entry point, variable name)
PASSES = [
    ('sssr_depth_hierarchy.hlsl', 'CopyCS', 'g_sssrDepthCopy'),
    ('sssr_depth_hierarchy.hlsl', 'CopyMaskCS', 'g_sssrDepthCopyMask'),
    ('sssr_depth_hierarchy.hlsl', 'ReduceCS', 'g_sssrDepthReduce'),
    ('sssr_classify_tiles.hlsl', 'CS', 'g_sssrClassifyTiles'),
    ('sssr_prepare_blue_noise.hlsl', 'CS', 'g_sssrPrepareBlueNoise'),
    ('sssr_prepare_indirect_args.hlsl', 'CS', 'g_sssrPrepareIndirectArgs'),
    ('sssr_intersect.hlsl', 'CS', 'g_sssrIntersect'),
    ('dnsr_reproject.hlsl', 'CS', 'g_dnsrReproject'),
    ('dnsr_prefilter.hlsl', 'CS', 'g_dnsrPrefilter'),
    ('dnsr_resolve_temporal.hlsl', 'CS', 'g_dnsrResolveTemporal'),
]


def main():
    os.makedirs(OUT, exist_ok=True)
    ok = True
    for src, entry, var in PASSES:
        out = os.path.join(OUT, var + '.h')
        cmd = [FXC, '/nologo', '/T', 'cs_5_0', '/E', entry, '/O3', '/Vn', var, '/Fh', out,
               '/D', 'FFX_GPU=1', '/D', 'FFX_HLSL=1', '/D', 'FFX_HALF=0',
               '/I', GPU, '/I', os.path.join(GPU, 'sssr'), '/I', HERE, os.path.join(HERE, src)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        msgs = [l for l in (r.stdout + r.stderr).splitlines() if 'error' in l or 'warning' in l]
        print(('OK   ' if r.returncode == 0 else 'FAIL ') + var + ('' if not msgs else '\n    ' + '\n    '.join(msgs[:8])))
        ok &= r.returncode == 0
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())

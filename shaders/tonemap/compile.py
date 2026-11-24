"""Compile the tonemap substitute shader into an embedded header (shaders/tonemap/generated/*.h).

Run from anywhere:  py -3 shaders/tonemap/compile.py
The ColAdj substitute must compile with /O3 so its vanilla path matches the shipped asm instruction for instruction
(tools/tonemap_test checks it bit-exact). Exit code is non-zero if any pass fails."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FXC = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
OUT = os.path.join(HERE, 'generated')

# (source, entry point, profile, variable name, defines)
PASSES = [
    ('coladj.hlsl', 'main', 'ps_5_0', 'g_tmColAdjPS', []),
    # [Bloom] Mode=1 (PTDE-style bloom): display-space composite, bright pass on the exposed gamma image, wide blur
    ('coladj.hlsl', 'main', 'ps_5_0', 'g_tmColAdjBloomPS', ['PTDE_BLOOM=1']),
    # [Tonemap] Curve=2 (PTDE: gain + hard clip in gamma space, no curve), without / with the Mode=1 composite
    ('coladj.hlsl', 'main', 'ps_5_0', 'g_tmColAdjPtdePS', ['PTDE_CURVE=1']),
    ('coladj.hlsl', 'main', 'ps_5_0', 'g_tmColAdjPtdeBloomPS', ['PTDE_CURVE=1', 'PTDE_BLOOM=1']),
    ('bright.hlsl', 'main', 'ps_5_0', 'g_tmBrightPS', []),
    ('bloomblur.hlsl', 'main', 'ps_5_0', 'g_tmBloomBlurPS', []),
]


def main():
    os.makedirs(OUT, exist_ok=True)
    ok = True
    for src, entry, profile, var, defines in PASSES:
        out = os.path.join(OUT, var + '.h')
        cmd = [FXC, '/nologo', '/T', profile, '/E', entry, '/O3', '/WX', '/Vn', var, '/Fh', out, '/I', HERE]
        for d in defines:
            cmd += ['/D', d]
        cmd.append(os.path.join(HERE, src))
        r = subprocess.run(cmd, capture_output=True, text=True)
        msgs = [l for l in (r.stdout + r.stderr).splitlines() if 'error' in l or 'warning' in l]
        print(('OK   ' if r.returncode == 0 else 'FAIL ') + var + ('' if not msgs else '\n    ' + '\n    '.join(msgs[:8])))
        ok &= r.returncode == 0
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())

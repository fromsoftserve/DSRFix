"""Compile the volumetrics shaders into embedded headers (shaders/vol/generated/*.h).

Run from anywhere:  py -3 shaders/vol/compile.py
cs_5_0 / vs_5_0 / ps_5_0, no wave ops (docs/vol-fog.md). Exit code is non-zero if any pass fails."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FXC = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
OUT = os.path.join(HERE, 'generated')

# (source, entry point, profile, variable name)
PASSES = [
    ('vol_fog.hlsl', 'CSInject', 'cs_5_0', 'g_volInject'),
    ('vol_fog.hlsl', 'CSIntegrate', 'cs_5_0', 'g_volIntegrate'),
    ('vol_fog.hlsl', 'VSFull', 'vs_5_0', 'g_volFullVS'),
    ('vol_fog.hlsl', 'PSComposite', 'ps_5_0', 'g_volCompositePS'),
    ('vol_measure.hlsl', 'CSMeasure', 'cs_5_0', 'g_volMeasure'),
    ('vol_gate0.hlsl', 'VS', 'vs_5_0', 'g_volGate0VS'),
    ('vol_gate0.hlsl', 'PS', 'ps_5_0', 'g_volGate0PS'),
]


def main():
    os.makedirs(OUT, exist_ok=True)
    ok = True
    for src, entry, profile, var in PASSES:
        out = os.path.join(OUT, var + '.h')
        cmd = [FXC, '/nologo', '/T', profile, '/E', entry, '/O3', '/WX', '/Vn', var, '/Fh', out,
               '/I', HERE, os.path.join(HERE, src)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        msgs = [l for l in (r.stdout + r.stderr).splitlines() if 'error' in l or 'warning' in l]
        print(('OK   ' if r.returncode == 0 else 'FAIL ') + var + ('' if not msgs else '\n    ' + '\n    '.join(msgs[:8])))
        ok &= r.returncode == 0
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())

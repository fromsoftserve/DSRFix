"""Compile the TAA shaders into embedded headers (shaders/taa/generated/*.h). docs/taa-contract.md.

Run from anywhere:  py -3 shaders/taa/compile.py
Missing sources are skipped (a lane has not delivered yet); exit code is non-zero if any present source fails."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FXC = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
OUT = os.path.join(HERE, 'generated')

# (source, entry point, profile, variable name, defines)
PASSES = [
    ('taa_resolve.hlsl', 'main', 'ps_5_0', 'g_taaResolvePS', []),   # lane taa-resolve
    # CAS is not here: shaders/cas (src/cas.cpp, after the tonemap; placement ruling 2026-11-23).
]


def main():
    os.makedirs(OUT, exist_ok=True)
    ok = True
    for src, entry, profile, var, defines in PASSES:
        path = os.path.join(HERE, src)
        if not os.path.exists(path):
            print('SKIP ' + var + ' (' + src + ' missing)')
            continue
        out = os.path.join(OUT, var + '.h')
        cmd = [FXC, '/nologo', '/T', profile, '/E', entry, '/O3', '/WX', '/Vn', var, '/Fh', out, '/I', HERE]
        for d in defines:
            cmd += ['/D', d]
        cmd.append(path)
        r = subprocess.run(cmd, capture_output=True, text=True)
        msgs = [l for l in (r.stdout + r.stderr).splitlines() if 'error' in l or 'warning' in l]
        print(('OK   ' if r.returncode == 0 else 'FAIL ') + var + ('' if not msgs else '\n    ' + '\n    '.join(msgs[:8])))
        ok &= r.returncode == 0
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())

"""Compile the CAS pass into embedded headers (shaders/cas/generated/*.h).

Run from anywhere:  py -3 shaders/cas/compile.py
tools/cas_test checks the result against a CPU reference of ffx_cas.h on HW and WARP.
Exit code is non-zero if any pass fails."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FXC = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
OUT = os.path.join(HERE, 'generated')

# (source, entry point, profile, variable name, defines)
PASSES = [
    ('cas.hlsl', 'vs_main', 'vs_5_0', 'g_casVS', ['CAS_GAMMA2=1']),
    ('cas.hlsl', 'ps_main', 'ps_5_0', 'g_casGamma2PS', ['CAS_GAMMA2=1']),
]


def main():
    os.makedirs(OUT, exist_ok=True)
    ok = True
    for src, entry, profile, var, defines in PASSES:
        out = os.path.join(OUT, var + '.h')
        cmd = [FXC, '/nologo', '/T', profile, '/E', entry, '/O3', '/Vn', var, '/Fh', out, '/I', HERE]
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

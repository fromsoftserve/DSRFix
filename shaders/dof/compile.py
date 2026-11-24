"""Compile the depth-of-field substitutes into embedded headers (shaders/dof/generated/*.h).

Run from anywhere:  py -3 shaders/dof/compile.py
/O3 like the tonemap substitutes: tools/dof_test checks the neutral paths bit-exact against the shipped programs.
Exit code is non-zero if any pass fails."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FXC = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
OUT = os.path.join(HERE, 'generated')

# (source, entry point, profile, variable name, defines)
PASSES = [
    ('dof_composite.hlsl', 'main', 'ps_5_0', 'g_dofCompositePS', []),
    ('dof_nearrate.hlsl', 'main', 'ps_5_0', 'g_dofNearRatePS', []),
    ('dof_blur.hlsl', 'main', 'ps_5_0', 'g_dofUnfocusPS', ['BLUR_KIND=0']),
    ('dof_blur.hlsl', 'main', 'ps_5_0', 'g_dofBlurUpPS', ['BLUR_KIND=1']),
    ('dof_blur.hlsl', 'main', 'ps_5_0', 'g_dofNearMaxPS', ['BLUR_KIND=2']),
    ('dof_autofocus.hlsl', 'main', 'cs_5_0', 'g_dofAutofocusCS', []),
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

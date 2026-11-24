"""Print the ActionType 24 (point light) blocks of an effect from fxr1tool's dump, compactly.
usage: py -3 -I light_blocks.py <fxr1tool.exe> <ffx> [...]"""
import subprocess, sys

exe = sys.argv[1]
for f in sys.argv[2:]:
    lines = subprocess.run([exe, 'dump', f], capture_output=True, text=True, check=True).stdout.splitlines()
    i = 0
    while i < len(lines):
        if lines[i].strip() == 'ActionType = 24':
            ind = len(lines[i - 1]) - len(lines[i - 1].lstrip())
            block = []
            j = i + 1
            while j < len(lines) and (len(lines[j]) - len(lines[j].lstrip())) > ind:
                block.append(lines[j].strip())
                j += 1
            vals = [b for b in block if b.startswith(('[', 'Value', 'Time', 'R =', 'G =', 'B =', 'A =', 'Tick'))]
            print('%s @line %d: %s' % (f.split('/')[-1], i, ' '.join(vals)[:1400]))
            i = j
        else:
            i += 1

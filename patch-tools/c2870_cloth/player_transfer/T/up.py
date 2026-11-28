import subprocess,sys,re
py,exe=sys.argv[1],sys.argv[2]; roots=sys.argv[3:]
seen=set(); frontier=roots
for lvl in range(5):
    if not frontier: break
    o=subprocess.run([py,sys.argv[0].replace('up.py','xr.py'),exe]+frontier,capture_output=True,text=True).stdout
    nxt=[]
    for line in o.splitlines():
        print("  "*lvl+line[:300])
        for f in re.findall(r'\(f(0x[0-9a-f]+)\)',line):
            if f not in seen: seen.add(f); nxt.append(f)
    frontier=nxt[:12]

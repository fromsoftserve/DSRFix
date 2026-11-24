"""Display models of both games' exposure/tonemap chains (from the disassembly + DSR runtime capture).
PTDE (ToneMap_FS in every forward shader, then HDR_ColAdj):  D = min(1, c_g * E_p),  E_p = key/(clamp(L_g,min,max)+0.001)
DSR  (HDR_PBL_ColAdj, curve 0):  D = (H(c_lin*E_d)/H(W))^(1/2.2),  E_d = key/(clamp(L_lin,min,max)+1e-4) * 2^EV
Hable constants/W are CPU-side (captured): A..F = 0.1,0.3,0.1,0.25,0.02,0.3, W = 4."""
A, B, C, D, E, F, W = 0.1, 0.3, 0.1, 0.25, 0.02, 0.3, 4.0
def H(x): return (x*(A*x+C*B)+D*E)/(x*(A*x+B)+D*F) - E/F
def dsr_display(c_lin, key, mn, mx, L_lin, ev=0.0):
    Ed = key/(min(max(L_lin, mn), mx)+1e-4) * 2**ev
    return max(0.0, min(1.0, H(c_lin*Ed)/H(W)))**(1/2.2), Ed
def ptde_display(c_g, key, mn, mx, L_g):
    Ep = key/(min(max(L_g, mn), mx)+0.001)
    return min(1.0, c_g*Ep), Ep
def hable_gain(x_lin=0.18):
    """G such that H(G*x)/H(W) = x: the extra linear gain DSR's curve needs to put x where an identity map would."""
    lo, hi = 1e-3, 100.0
    for _ in range(100):
        m = (lo*hi)**0.5
        if H(m*x_lin)/H(W) < x_lin: lo = m
        else: hi = m
    return (lo*hi)**0.5
def ptde_to_dsr_tonemap(key, mn, mx, x_ref=0.18, ev=0.0):
    """Exact under scene parity c_lin = c_g^2.2 (so L_lin ~= L_g^2.2); curve matched at x_ref (display-linear)."""
    G = hable_gain(x_ref)
    return dict(grayKeyValue=G*key**2.2/2**ev, minAdaptedLum=mn**2.2, maxAdapredLum=mx**2.2, G=G)
if __name__ == '__main__':
    print('H(0.18)/H(W) =', round(H(0.18)/H(W), 4))
    for x in (0.05, 0.1, 0.18, 0.3, 0.5):
        print('hable_gain(x=%.2f) = %.3f' % (x, hable_gain(x)))
    # worked example: Firelink-like PTDE row key .2 [.1,.25], DSR measured L_lin = 0.0096 (median of 12k captured frames)
    Ll = 0.0096; Lg = Ll**(1/2.2)
    cv = ptde_to_dsr_tonemap(0.2, 0.1, 0.25)
    print('converted', {k: round(v, 5) for k, v in cv.items()})
    print('%6s %8s %8s %8s %8s' % ('c_g', 'PTDE', 'DSRvan', 'DSRvan+2', 'DSRconv'))
    for cg in (0.05, 0.1, 0.2, 0.3, 0.45, 0.6, 0.8, 1.0):
        p, _ = ptde_display(cg, 0.2, 0.1, 0.25, Lg)
        v, _ = dsr_display(cg**2.2, 0.2, 0.04, 0.2, Ll)
        v2, _ = dsr_display(cg**2.2, 0.2, 0.04, 0.2, Ll, 2)
        c, _ = dsr_display(cg**2.2, cv['grayKeyValue'], cv['minAdaptedLum'], cv['maxAdapredLum'], Ll)
        print('%6.2f %8.3f %8.3f %8.3f %8.3f' % (cg, p, v, v2, c))

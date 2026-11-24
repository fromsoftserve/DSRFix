import sys, dataclasses, numpy as np
from soulstruct.havok.core import HKX
SKIP = {'memSizeAndFlags','refCount','multiThreadCheck','world','properties','userData','listeners','contactListeners','entityListeners','actionListeners','constraintListeners','activationListeners','actions','boundingVolumeData','constraintsMaster','constraintsSlave','constraintRuntime','simulationIsland','autoRemoveLevel','spuCollisionCallback','extendedListeners','npData','storageIndex','processContactCallbackDelay','responseModifierFlags','breakableBody','solverData','contactPointCallbackDelay','damageMultiplier','uid','owner','constraintModifiers','savedMotion','savedQualityTypeIndex','limitContactImpulseUtilAndFlag','deactivationIntegrateCounter','deactivationNumInactiveFrames','deactivationRefPosition','deactivationRefOrientation','destructionRemapInfo','wantRuntime','internal','padding','alignmentPadding','collisionEntries','ownerOffset','forceCollideOntoPpu','shapeSizeOnSpu','broadPhaseHandle','allowedPenetrationDepth','name'}
seen = {}
def fmt(v, ind, depth):
    if v is None or isinstance(v,(bool,int,float,str)): return repr(v)
    if isinstance(v, np.ndarray): return np.array2string(np.round(v,4), separator=',', max_line_width=200)
    if isinstance(v,(list,tuple)):
        if not v: return '[]'
        if all(isinstance(x,(int,float)) for x in v): return '['+','.join(f'{x:.4g}' if isinstance(x,float) else str(x) for x in v)+']'
        return '[\n' + ''.join(' '*(ind+2) + fmt(x, ind+2, depth+1) + '\n' for x in v) + ' '*ind + ']'
    if dataclasses.is_dataclass(v):
        nm = getattr(v,'name',None)
        tn = type(v).__name__
        if id(v) in seen: return f'<{tn} {nm!r} #{seen[id(v)]}>'
        seen[id(v)] = len(seen)+1
        if tn == 'hkpRigidBody' and depth > 3: return f'<hkpRigidBody {nm!r}>'
        out = f'#{seen[id(v)]} {tn}' + (f' {nm!r}' if isinstance(nm,str) else '') + ' {\n'
        for f in dataclasses.fields(v):
            if f.name in SKIP: continue
            out += ' '*(ind+2) + f.name + ' = ' + fmt(getattr(v,f.name), ind+2, depth+1) + '\n'
        return out + ' '*ind + '}'
    return repr(v)
h = HKX.from_path(sys.argv[1])
print(fmt(h.root, 0, 0))

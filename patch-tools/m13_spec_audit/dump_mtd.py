import sys, os
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'metal_roughness_patch'))
import obj_spec_swap as O
mt = O.load_mtds()
for n in sys.argv[1:]:
    for base, info in mt.get(n.lower(), []):
        print('==', base, info['source'], info['spx'], 'count_ok', info['count_ok'])
        for k, v in info['params'].items(): print('   ', k, v)
        print('    tex', info['textures'])

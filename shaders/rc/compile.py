"""Compile the DX11 Split RC shaders into embedded headers (shaders/rc/generated/*.h).

Run from anywhere:  py -3 shaders/rc/compile.py
One FXC entry point per pass (docs/rc-contract.md); add new passes to PASSES. cs_5_0 / vs_5_0 / ps_5_0, no wave ops.
Exit code is non-zero if any pass fails."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FXC = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
OUT = os.path.join(HERE, 'generated')

# (source, entry point, profile, variable name, defines)
PASSES = [
    ('rc_probes.hlsl', 'CSLifetime', 'cs_5_0', 'g_rcLifetime', []),
    ('rc_probes.hlsl', 'CSSeed', 'cs_5_0', 'g_rcSeed', []),
    ('rc_probes.hlsl', 'CSResolve', 'cs_5_0', 'g_rcResolve', []),
    ('rc_probes.hlsl', 'CSFill', 'cs_5_0', 'g_rcFill', []),
    ('rc_probes.hlsl', 'CSArgs', 'cs_5_0', 'g_rcArgs', ['RC_PASS_ARGS=1']),
    ('rc_probes.hlsl', 'CSClearFreed', 'cs_5_0', 'g_rcClearFreed', ['RC_PASS_CLEAR_FREED=1']),
    ('rc_debug.hlsl', 'VSDebug', 'vs_5_0', 'g_rcDebugVS', []),
    ('rc_debug.hlsl', 'PSDebug', 'ps_5_0', 'g_rcDebugPS', []),
    # Tracer (docs/rc-tracer-integration.md section 2)
    ('rc_voxel.hlsl', 'GSVoxelize', 'gs_5_0', 'g_rcVoxelizeGS', ['RC_PASS_VOXELIZE=1']),
    ('rc_voxel.hlsl', 'PSVoxelize', 'ps_5_0', 'g_rcVoxelizePS', ['RC_PASS_VOXELIZE=1']),
    ('rc_voxel.hlsl', 'CSVoxelClear', 'cs_5_0', 'g_rcVoxelClear', ['RC_PASS_VOXEL_CLEAR=1']),
    ('rc_voxel.hlsl', 'CSVoxelInject', 'cs_5_0', 'g_rcVoxelInject', ['RC_PASS_VOXEL_INJECT=1']),
    ('rc_voxel.hlsl', 'CSVoxelUpdate', 'cs_5_0', 'g_rcVoxelUpdate', ['RC_PASS_VOXEL_UPDATE=1']),
    ('rc_voxel.hlsl', 'CSLightList', 'cs_5_0', 'g_rcLightList', ['RC_PASS_LIGHT_LIST=1']),
    ('rc_trace_passes.hlsl', 'CSHiZCopy', 'cs_5_0', 'g_rcHiZCopy', ['RC_PASS_HIZ=1']),
    ('rc_trace_passes.hlsl', 'CSHiZReduce', 'cs_5_0', 'g_rcHiZReduce', ['RC_PASS_HIZ=1']),
    ('rc_trace_passes.hlsl', 'CSDeposit', 'cs_5_0', 'g_rcDeposit', []),
    ('rc_trace_passes.hlsl', 'CSLitShadow', 'cs_5_0', 'g_rcLitShadow', ['RC_PASS_LIT_SHADOW=1']),
    ('rc_trace_passes.hlsl', 'VSDebug', 'vs_5_0', 'g_rcTraceDebugVS', ['RC_PASS_DEBUG=1']),
    ('rc_trace_passes.hlsl', 'PSDebug', 'ps_5_0', 'g_rcTraceDebugPS', ['RC_PASS_DEBUG=1']),
    # Merge / bake / gather (docs/rc-merge.md)
    ('rc_merge.hlsl', 'CSMerge', 'cs_5_0', 'g_rcMerge0', ['RC_MERGE_CASCADE=0']),
    ('rc_merge.hlsl', 'CSMerge', 'cs_5_0', 'g_rcMerge1', ['RC_MERGE_CASCADE=1']),
    ('rc_merge.hlsl', 'CSMerge', 'cs_5_0', 'g_rcMerge2', ['RC_MERGE_CASCADE=2']),
    ('rc_merge.hlsl', 'CSMerge', 'cs_5_0', 'g_rcMerge3', ['RC_MERGE_CASCADE=3']),
    ('rc_gather.hlsl', 'CSBake', 'cs_5_0', 'g_rcBake', ['RC_PASS_BAKE=1']),
    ('rc_gather.hlsl', 'CSGather', 'cs_5_0', 'g_rcGather', ['RC_PASS_GATHER=1']),
    ('rc_gather.hlsl', 'CSPack', 'cs_5_0', 'g_rcPack', ['RC_PASS_PACK=1']),
    ('rc_gather.hlsl', 'CSPackFill', 'cs_5_0', 'g_rcPackFill', ['RC_PASS_PACK=1']),
    ('rc_gather.hlsl', 'CSFillBase', 'cs_5_0', 'g_rcHistFillBase', ['RC_PASS_FILL_BASE=1']),
    ('rc_gather.hlsl', 'CSFillDown', 'cs_5_0', 'g_rcHistFillDown', ['RC_PASS_FILL_DOWN=1']),
    ('rc_gather.hlsl', 'CSFillUp', 'cs_5_0', 'g_rcHistFillUp', ['RC_PASS_FILL_UP=1']),
    ('rc_gather.hlsl', 'VSDebug', 'vs_5_0', 'g_rcMergeDebugVS', ['RC_PASS_DEBUG=1']),
    ('rc_gather.hlsl', 'PSDebug', 'ps_5_0', 'g_rcMergeDebugPS', ['RC_PASS_DEBUG=1']),
    # Stand-alone AO replacing the game's SSAO chain (docs/rc-ao-design.md)
    ('ao.hlsl', 'CSAoDepth', 'cs_5_0', 'g_aoDepth', ['AO_PASS_DEPTH=1']),
    ('ao.hlsl', 'CSAoMain', 'cs_5_0', 'g_aoMain', ['AO_PASS_MAIN=1']),
    ('ao.hlsl', 'CSAoBlur', 'cs_5_0', 'g_aoBlur', ['AO_PASS_BLUR=1']),
    ('ao.hlsl', 'CSAoBlur', 'cs_5_0', 'g_aoBlurSplit', ['AO_PASS_BLUR=1', 'AO_BLUR_SPLIT=1']),
    # Flicker-cause analysis (docs/rc-merge.md, debug view 10)
    ('rc_analysis.hlsl', 'CSAnalyze', 'cs_5_0', 'g_rcAnalyze', ['RC_PASS_ANALYZE=1']),
    ('rc_analysis.hlsl', 'VSAnalysisView', 'vs_5_0', 'g_rcAnalysisVS', ['RC_PASS_ANALYSIS_VIEW=1']),
    ('rc_analysis.hlsl', 'PSAnalysisView', 'ps_5_0', 'g_rcAnalysisPS', ['RC_PASS_ANALYSIS_VIEW=1']),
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

// White-box test of touch() in shaders/rc/rc_probes.hlsl (find-or-insert into the probe hash table).
// One thread calls touch(c, level, n, life) on a table / probe / counter state prepared by suite_touch.cpp:
//   c     = asint(asuint(RcReserved.xyz)), level = RcPassInfo.y, n = RcPassInfo.x, life = RcPassInfo.z
// and stores the result in RcRecordProbes[0]. Uses the same bindings as CSSeed (u0 table, u1 probes, u2 counters,
// u3 record probes, b0 RcFrame, b1 RcPass).
#include "rc_probes.hlsl"

[numthreads(1, 1, 1)]
void CSTouchTest()
{
    int3 c = asint(asuint(RcReserved.xyz));
    uint result = touch(c, int(RcPassInfo.y), RcPassInfo.x, RcPassInfo.z);
    RcRecordProbes.Store(0u, result);
}

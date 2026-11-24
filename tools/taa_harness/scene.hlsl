// Synthetic scenes for tools/taa_test (compiled at run time). Every scene is ray traced analytically, so the
// same function gives the jittered one-sample frame the resolve sees (colour, depth, motion) and the
// supersampled ground truth (REF_N x REF_N stratified samples over the pixel, unjittered).
cbuffer SceneCB : register(b0)
{
    float4 CamPos;     // xyz, w = scene id
    float4 CamRight;   // xyz, w = tan(half fov x)
    float4 CamUp;      // xyz, w = tan(half fov y)
    float4 CamFwd;     // xyz, w = time (frames)
    float4 PrevPos;    // previous camera
    float4 PrevRight;
    float4 PrevUp;
    float4 PrevFwd;
    float4 Size;       // w, h, 1/w, 1/h
    float4 Jitter;     // xy = sample offset px (sample at pixel centre + xy = -host jitter), z = near, w = far
    float4 ObjCur;     // moving object offset (xyz), w = ref samples per axis (0 = jittered single sample)
    float4 ObjPrev;
    float4 BakedJitterUv; // xy: current jitter in uv, baked into object vectors (contract 1.1, assumed)
};

static const int kEdge = 0, kWirePan = 1, kMoire = 2, kMoving = 3, kDisocclusion = 4, kTurn = 5, kParticles = 6,
                 kSparkles = 7, kEmbers = 8, kEmbersPan = 9;

float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = Hash21(i), b = Hash21(i + float2(1, 0)), c = Hash21(i + float2(0, 1)), d = Hash21(i + float2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

// stone-ish albedo: brick grid with mortar lines and noise
float3 Bricks(float2 uv)
{
    float2 b = uv * float2(2.0, 4.0);
    b.x += 0.5 * floor(b.y);
    float2 f = frac(b);
    float mortar = step(0.06, f.x) * step(0.08, f.y);
    float n = 0.55 + 0.45 * ValueNoise(uv * 23.0) * ValueNoise(uv * 3.0 + 7.0);
    float3 brick = float3(0.42, 0.30, 0.22) * n * (0.8 + 0.4 * Hash21(floor(b)));
    return lerp(float3(0.06, 0.06, 0.055), brick, mortar);
}

struct Hit
{
    float t;
    float3 col;
    bool object;      // has a per-object motion vector
    float dyn;        // dynamic coverage (object / particle) for the ghosting metric
};

void Plane(float3 ro, float3 rd, float3 n, float d, inout Hit h, out float tOut)
{
    float denom = dot(rd, n);
    tOut = abs(denom) > 1e-6 ? -(dot(ro, n) + d) / denom : -1.0;
    if (tOut <= 0.0 || tOut >= h.t)
        tOut = -1.0;
}

// axis-aligned slab test for a box at c with half size e
float BoxT(float3 ro, float3 rd, float3 c, float3 e)
{
    float3 inv = 1.0 / rd;
    float3 t0 = (c - e - ro) * inv, t1 = (c + e - ro) * inv;
    float3 tmin = min(t0, t1), tmax = max(t0, t1);
    float tn = max(tmin.x, max(tmin.y, tmin.z)), tf = min(tmax.x, min(tmax.y, tmax.z));
    return (tn <= tf && tn > 0.0) ? tn : -1.0;
}

// horizontal / vertical cylinder along an axis (thin wire): distance of the ray to the line
float WireT(float3 ro, float3 rd, float3 a, float3 dir, float r)
{
    float3 w = ro - a;
    float b = dot(rd, dir), dd = dot(rd, w), e = dot(dir, w);
    float den = 1.0 - b * b;
    if (den < 1e-6)
        return -1.0;
    float t = (b * e - dd) / den;
    float s = (e - b * dd) / den;
    float3 pa = ro + rd * t, pb = a + dir * s;
    return (t > 0.0 && length(pa - pb) < r) ? t : -1.0;
}

Hit Trace(float3 ro, float3 rd, float3 obj, float time)
{
    int scene = (int)CamPos.w;
    Hit h;
    h.t = 1e9;
    h.col = float3(0.6, 0.75, 1.0) * 1.5; // sky
    h.object = false;
    h.dyn = 0.0;
    float t;

    if (scene == kEdge || scene == kWirePan)
    {
        // wall at z = 10: slanted edge (top), HDR edge (bottom right)
        Plane(ro, rd, float3(0, 0, -1), 10.0, h, t);
        if (t > 0.0)
        {
            float3 q = ro + rd * t;
            h.t = t;
            float slant = q.x - 0.0875 * q.y;               // ~5 degrees
            float3 col = slant < 0.0 ? 0.05 : 0.8;
            if (q.y < -0.3 && q.x > 0.6)                     // HDR edge
                col = (q.x - 0.6 - 0.12 * q.y) < 1.2 ? 0.01 : 8.0;
            h.col = col;
        }
        // railing at z = 6 in the lower left: bars and posts of sub-pixel width
        float3 wireCol = float3(0.02, 0.02, 0.025);
        float rails[4] = { -0.6, -1.0, -1.45, -1.9 };
        float radii[4] = { 0.0012, 0.0025, 0.004, 0.008 };   // ~0.2, 0.4, 0.7, 1.4 px at 1080p
        [unroll] for (int i = 0; i < 4; ++i)
        {
            t = WireT(ro, rd, float3(0, rails[i], 6.0), float3(1, 0, 0), radii[i] * 6.0 * 1.0);
            if (t > 0.0 && t < h.t && (ro + rd * t).x < 0.45)
            {
                h.t = t;
                h.col = wireCol;
            }
        }
        [unroll] for (int j = 0; j < 8; ++j)
        {
            float x = -2.6 + 0.37 * j;
            t = WireT(ro, rd, float3(x, 0, 6.0), float3(0, 1, 0), 0.003 * 6.0 * (0.5 + 0.25 * j));
            if (t > 0.0 && t < h.t && (ro + rd * t).y < -0.45)
            {
                h.t = t;
                h.col = wireCol;
            }
        }
        // diagonal wire (0.3 px)
        t = WireT(ro, rd, float3(-1.5, -1.2, 5.5), normalize(float3(1, 0.35, 0)), 0.0018 * 5.5);
        if (t > 0.0 && t < h.t)
        {
            h.t = t;
            h.col = float3(1.2, 1.1, 0.9);
        }
    }
    else if (scene == kMoire)
    {
        // floor y = -1.5 with a fine checker (aliases with distance), back wall with rings
        Plane(ro, rd, float3(0, 1, 0), 1.5, h, t);
        if (t > 0.0)
        {
            float3 q = ro + rd * t;
            h.t = t;
            float2 g = floor(q.xz * 4.0);
            float chk = fmod(abs(g.x + g.y), 2.0);
            h.col = lerp(0.04, 0.9, chk) * float3(1.0, 0.97, 0.9);
        }
        Plane(ro, rd, float3(0, 0, -1), 60.0, h, t);
        if (t > 0.0)
        {
            float3 q = ro + rd * t;
            h.t = t;
            float r = length(q.xy - float2(0, 6));
            h.col = (0.5 + 0.5 * cos(r * r * 0.35)) * float3(0.9, 0.8, 0.6) + 0.02;
        }
    }
    else if (scene == kMoving || scene == kParticles)
    {
        Plane(ro, rd, float3(0, 0, -1), 20.0, h, t);
        if (t > 0.0)
        {
            float3 q = ro + rd * t;
            h.t = t;
            h.col = Bricks(q.xy * 0.25) * 1.3;
        }
        if (scene == kMoving)
        {
            // textured crate moving in front, with per-object motion vectors
            float3 c = float3(0, -0.3, 5.0) + obj;
            t = BoxT(ro, rd, c, float3(0.7, 0.7, 0.4));
            if (t > 0.0 && t < h.t)
            {
                float3 q = ro + rd * t - c;
                h.t = t;
                float2 s = abs(q.x) > 0.69 ? q.zy : q.xy;
                float stripes = step(0.5, frac(s.x * 3.0 + s.y * 3.0));
                h.col = lerp(float3(0.9, 0.85, 0.2), float3(0.05, 0.05, 0.05), stripes) * 1.2;
                h.object = true;
                h.dyn = 1.0;
            }
        }
    }
    else if (scene == kDisocclusion)
    {
        Plane(ro, rd, float3(0, 0, -1), 40.0, h, t);
        if (t > 0.0)
        {
            float3 q = ro + rd * t;
            h.t = t;
            h.col = Bricks(q.xy * 0.12) * 2.5;
        }
        [unroll] for (int i = -3; i <= 3; ++i)
        {
            t = BoxT(ro, rd, float3(i * 1.1, 0, 3.0), float3(0.12, 4.0, 0.12));
            if (t > 0.0 && t < h.t)
            {
                h.t = t;
                float3 q = ro + rd * t;
                h.col = float3(0.05, 0.045, 0.04) * (1.0 + 0.5 * ValueNoise(q.xy * 40.0));
            }
        }
    }
    else if (scene == kTurn)
    {
        // inside a textured box room, camera yaws fast
        float3 e = float3(15, 6, 15);
        float3 inv = 1.0 / rd;
        float3 t1 = (sign(rd) * e - ro) * inv;
        t = min(t1.x, min(t1.y, t1.z));
        float3 q = ro + rd * t;
        h.t = t;
        float2 s = t == t1.x ? q.zy : t == t1.z ? q.xy : q.xz;
        h.col = Bricks(s * 0.3) * 1.6 + (t == t1.y && rd.y > 0 ? 0.6 : 0.0);
    }
    else if (scene == kEmbers || scene == kEmbersPan)
    {
        // dark textured wall behind the embers (the embers write no depth: this is t2)
        Plane(ro, rd, float3(0, 0, -1), 20.0, h, t);
        if (t > 0.0)
        {
            float3 q = ro + rd * t;
            h.t = t;
            // stone detail at about 1-2 px per feature (game textures at 1:1 have per-pixel contrast; the smooth
            // brick wall alone hid the bug: no thin-feature ridges in the background)
            float detail = 0.55 + 0.6 * ValueNoise(q.xy * 34.0) * (0.5 + ValueNoise(q.xy * 81.0 + 3.1));
            h.col = Bricks(q.xy * 0.25) * 0.45 * detail;
        }
    }
    else if (scene == kSparkles)
    {
        // wet floor with HDR glints (tiny, very bright), dim base
        Plane(ro, rd, float3(0, 1, 0), 1.2, h, t);
        if (t > 0.0)
        {
            float3 q = ro + rd * t;
            h.t = t;
            float2 cell = floor(q.xz * 6.0);
            float2 f = frac(q.xz * 6.0) - 0.5;
            float2 off = float2(Hash21(cell), Hash21(cell + 17.0)) - 0.5;
            float d = length(f - off * 0.7);
            float glint = (Hash21(cell + 3.0) > 0.55 && d < 0.025) ? 60.0 : 0.0;
            h.col = Bricks(q.xz * 0.5) * 0.35 + glint;
        }
        Plane(ro, rd, float3(0, 0, -1), 30.0, h, t);
        if (t > 0.0)
        {
            h.t = t;
            h.col = 0.15;
        }
    }
    return h;
}

// alpha particles with no motion vectors and no depth (composited over the opaque hit)
float3 Particles(float3 ro, float3 rd, float3 col, float time, out float dyn)
{
    dyn = 0.0;
    int scene = (int)CamPos.w;
    if (scene != kParticles)
        return col;
    float t = (8.0 - ro.z) / rd.z;
    if (t <= 0.0)
        return col;
    float2 q = (ro + rd * t).xy;
    [unroll] for (int i = 0; i < 6; ++i)
    {
        float2 c = float2(-2.5 + i * 1.0 + 0.012 * time * (1 + i % 3), -0.6 + 0.4 * sin(i * 1.7) + 0.01 * time);
        float r2 = dot(q - c, q - c) / 0.09;
        float a = 0.75 * exp(-r2 * 2.0);
        col = lerp(col, float3(3.0, 1.4, 0.4), a);
        dyn = max(dyn, a > 0.05 ? 1.0 : 0.0);
    }
    return col;
}

// small HDR embers (bonfire sparks): 1-4 px sprites, additive, drifting up at 0.2-3 px/frame with a wobble,
// no motion vectors and no depth (contract 1.3: particles write neither). They respawn at the bottom.
float3 Embers(float3 ro, float3 rd, float3 col, float time, out float dyn)
{
    dyn = 0.0;
    int scene = (int)CamPos.w;
    if (scene != kEmbers && scene != kEmbersPan)
        return col;
    const float z = 6.0;
    float t = (z - ro.z) / rd.z;
    if (t <= 0.0)
        return col;
    float2 q = (ro + rd * t).xy;
    float pxW = 2.0 * z * CamUp.w / 1080.0; // world size of a 1080p pixel at the ember plane
    float halfH = z * CamUp.w, halfW = z * CamRight.w;
    for (int i = 0; i < 64; ++i)
    {
        float h1 = Hash21(float2(i, 1.7)), h2 = Hash21(float2(i, 5.3)), h3 = Hash21(float2(i, 9.1));
        float h4 = Hash21(float2(i, 13.9)), h5 = Hash21(float2(i, 21.3)), h6 = Hash21(float2(i, 33.7));
        float rPx = lerp(0.5, 2.0, h1);                 // radius: 1-4 px sprites
        float spd = lerp(0.2, 3.0, h2 * h2) * pxW;      // px/frame, most of them slow
        float2 dir = normalize(float2(lerp(-0.6, 0.6, h3), 1.0));
        float2 p = float2(lerp(-0.9, 0.9, h4) * halfW, lerp(-1.0, 1.0, h5) * halfH) + dir * spd * time;
        p.x += 3.0 * pxW * sin(time * 0.15 + i * 2.1);
        p.y = -halfH + frac((p.y + halfH) / (2.0 * halfH)) * 2.0 * halfH;
        float r = rPx * pxW;
        float a = exp(-1.5 * dot(q - p, q - p) / (r * r));
        col += float3(1.0, 0.42, 0.10) * lerp(3.0, 14.0, h6) * a;
        dyn = max(dyn, a > 0.02 ? 1.0 : 0.0);
    }
    return col;
}

float3 RayDir(float2 px, float4 right, float4 up, float4 fwd)
{
    float2 ndc = float2(px.x * Size.z * 2.0 - 1.0, 1.0 - px.y * Size.w * 2.0);
    return normalize(right.xyz * ndc.x * right.w + up.xyz * ndc.y * up.w + fwd.xyz);
}

float2 ProjectUv(float3 wpos, float4 pos, float4 right, float4 up, float4 fwd)
{
    float3 v = wpos - pos.xyz;
    float z = dot(v, fwd.xyz);
    float2 ndc = float2(dot(v, right.xyz) / (z * right.w), dot(v, up.xyz) / (z * up.w));
    return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
}

struct FrameOut
{
    float4 colour : SV_Target0;
    float2 motion : SV_Target1;
    float depth : SV_Depth;
};

// one jittered sample per pixel: what the game's scene pass hands to the resolve
FrameOut FrameMain(float4 pos : SV_Position)
{
    float2 px = pos.xy + Jitter.xy;
    float3 rd = RayDir(px, CamRight, CamUp, CamFwd);
    Hit h = Trace(CamPos.xyz, rd, ObjCur.xyz, CamFwd.w);
    float dyn;
    float3 col = Particles(CamPos.xyz, rd, h.col, CamFwd.w, dyn);
    col = Embers(CamPos.xyz, rd, col, CamFwd.w, dyn);
    float3 wpos = CamPos.xyz + rd * min(h.t, 5e3);
    float zv = min(dot(rd * min(h.t, 5e3), CamFwd.xyz), Jitter.w * 0.999);
    float n = Jitter.z, f = Jitter.w;
    FrameOut o;
    o.colour = float4(col, 1.0);
    o.depth = saturate(f / (f - n) - f * n / ((f - n) * zv));
    if (h.object)
    {
        // per-object vector: curr - prev uv, y flipped (vanilla t3 convention); unjittered
        float2 cur = ProjectUv(wpos, CamPos, CamRight, CamUp, CamFwd);
        float2 prev = ProjectUv(wpos - ObjCur.xyz + ObjPrev.xyz, PrevPos, PrevRight, PrevUp, PrevFwd);
        float2 vel = cur - prev + BakedJitterUv.xy;
        o.motion = float2(vel.x, -vel.y);
    }
    else
        o.motion = float2(2.0, 0.0); // >= 1: reproject from depth
    return o;
}

struct RefOut
{
    float4 colour : SV_Target0; // rgb, a = dynamic coverage
};

RefOut RefMain(float4 pos : SV_Position)
{
    int n = (int)ObjCur.w;
    float3 acc = 0.0;
    float dynAcc = 0.0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
        {
            float2 px = floor(pos.xy) + (float2(x, y) + 0.5) / n;
            float3 rd = RayDir(px, CamRight, CamUp, CamFwd);
            Hit h = Trace(CamPos.xyz, rd, ObjCur.xyz, CamFwd.w);
            float dyn, dynE;
            float3 c = Particles(CamPos.xyz, rd, h.col, CamFwd.w, dyn);
            acc += Embers(CamPos.xyz, rd, c, CamFwd.w, dynE);
            dynAcc += max(max(dyn, dynE), h.dyn);
        }
    RefOut o;
    o.colour = float4(acc / (n * n), dynAcc / (n * n));
    return o;
}

float4 FullscreenVS(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2(id & 1, id >> 1);
    return float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
}

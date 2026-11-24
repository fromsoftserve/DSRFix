// Stand-in for the game's sun-shadow caster VS in the voxelizer replay (docs/rc-tracer.md §3): clip = gVP rows .
// (camera-relative world, 1), which is what GSVoxelize inverts. Vertices come from a structured buffer (no input
// layout); the matrix is the buffer the replay also binds at GS b1.
cbuffer GameVS : register(b0)
{
    float4 gVP[4];
};
StructuredBuffer<float4> CasterVerts : register(t0);

struct VSOut { float4 pos : SV_Position; };

VSOut VSCaster(uint id : SV_VertexID)
{
    float4 p = float4(CasterVerts[id].xyz, 1.0);
    VSOut o;
    o.pos = float4(dot(gVP[0], p), dot(gVP[1], p), dot(gVP[2], p), dot(gVP[3], p));
    return o;
}

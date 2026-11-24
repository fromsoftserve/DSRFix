// Maps the function names the parity shader calls (P_*) onto the implementation under test.
//   RC_PARITY_SELFTEST=1 : the harness-local PTDE port (shaders/ref/rc_common_ref.hlsl) -- plumbing self-test.
//   otherwise            : the probe-core shaders/rc/rc_common.hlsl (the real contract implementation).
// THIS IS THE ONLY FILE THAT KNOWS THE PROBE-CORE FUNCTION NAMES. If rc_common.hlsl renames something, fix it here.
#ifndef RC_PARITY_ADAPTER_HLSL
#define RC_PARITY_ADAPTER_HLSL

#if RC_PARITY_SELFTEST
#include "ref/rc_common_ref.hlsl"
uint   P_hash(uint x)                  { return refHash(x); }
uint   P_binCount(uint n)              { return refBinCount(n); }
uint   P_morton(uint2 c)               { return refMorton(c); }
uint2  P_demorton(uint i)              { return refDemorton(i); }
uint   P_directionBin(float3 d, uint n){ return refDirectionBin(d, n); }
float3 P_binDirection(uint b, uint n)  { return refBinDirection(b, n); }
uint   P_hitCascade(float t, float c)  { return refHitCascade(t, c); }
uint   P_packR11G11B10(float3 v)       { return refPackR11G11B10(v); }
float3 P_unpackR11G11B10(uint p)       { return refUnpackR11G11B10(p); }
#define P_HAVE_KEYS 0
#else
#include "rc_common.hlsl"
// Names follow docs/rc-contract.md; see README "Adapting to rc_common.hlsl".
uint   P_hash(uint x)                  { return rcHash(x); }
uint   P_binCount(uint n)              { return rcBinCount(n); }
uint   P_morton(uint2 c)               { return rcMorton(c); }
uint2  P_demorton(uint i)              { return rcDemorton(i); }
uint   P_directionBin(float3 d, uint n){ return rcDirectionBin(d, n); }
float3 P_binDirection(uint b, uint n)  { return rcBinDirection(b, n); }
uint   P_hitCascade(float t, float c)  { return rcHitCascade(t, c); }
uint   P_packR11G11B10(float3 v)       { return rcPackR11G11B10(v); }
float3 P_unpackR11G11B10(uint p)       { return rcUnpackR11G11B10(p); }
#include "rc_parity_keys.hlsl"
uint   P_keyTest(uint r, ByteAddressBuffer src, uint i) { return rcKeyTestWord(r, src, i); }
#define P_HAVE_KEYS 1
#endif

#endif

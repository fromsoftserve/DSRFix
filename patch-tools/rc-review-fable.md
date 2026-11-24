# RC review (independent), 2026-11-20

Scope: DLL at 9ced2d0, bundle rc4, `dsr_rc.ini` with the c0 lock at 32. Read-only review; nothing was changed, built or installed.

Every finding is tagged **[verified]** (code line, log line or frame I looked at) or **[inferred]**.

## Summary (top 5 findings)

1. **The c0 probe pool runs out during camera turns, and the gather then has no probe at all for the newly visible part of the screen for one frame.** It happens in bursts during fast turns (29 large-hole frames in 33 s of the locked clip). It is visible in your own debug-view clips as full-height magenta/black hatched regions that last exactly one game frame. The c0 lock removed the only relief valve. Whether this is the main thing you see in the normal view is not proven.
2. **The ghost beside the player has a code-level cause: the dynamic sentinel (65024).** Background uncovered by a turn reprojects onto last frame's dynamic-pixel interior (player, but also foliage, props and corpses), reads "history behind", and gets vanilla ambient regardless of rc4. A DLL-only fix exists (store the real depth with a neutral value).
3. **Diagnostics hide all of this.** The counter readback really is stale, and the log samples one frame in 240, so one-frame failures are almost never logged. Earlier sessions did log them: c0 at 49152/49152 with up to 825,896 failed touches in one frame.
4. **LOD level selection uses view depth, not distance**, so a pure rotation changes the wanted cell size of off-axis surfaces and forces new probe keys. This adds allocations exactly when the pool is short.
5. **Performance is over-stated in our notes.** The `[rc] total` timer already contains trace and merge. RC is about 3.1–4.2 ms of GPU time in the last session, not 4 + 2.

Findings 1 and 2 are two separate candidates for the visible complaint, each with its own cheap test below. A third, the slow settling of newly visible probes, is visible in view 7 and is not ranked against them.

The reprojection math, history freshness and frame ordering are sound. I found two small accuracy issues there (jitter, eye-step prediction), neither of which explains the complaint on its own.

## Verified bugs

### 1. Probe pool exhaustion during turns (one-frame "no probe" holes)

**What I measured.** I counted debug-hatch pixels per frame at full resolution (magenta = R>140, B>140, G<70). Validation first: the vanilla segment (view 8, 10-18-54 from 32 s) and the normal view (10-30-43, 0–15 s) both score exactly 0 on every frame while the camera moves, so this metric does not respond to camera motion.

| Clip | Segment | Frames | Frames > 2,000 magenta px | Frames > 20,000 |
|---|---|---|---|---|
| 10-18-54 (c0 unlocked) | views 6/7, 2–31 s | 1740 | 172 | 67 |
| 10-30-43 (c0 locked 32) | views 6/7, 21–54 s | 1980 | 85 | 29 |

- **[verified]** The spikes are single game frames, on one side of the screen. Worst case: 10-30-43 frame 1831 (t = 30.52 s), 272,609 magenta px. The hatch is half magenta, so about 15% of the screen had no gather result.
- **[verified]** I looked at frames 1829–1833. Frame 1831 shows a full-height magenta/black hatch on the newly revealed wall at the left and along the bottom; 1830 and 1832 are clean. Magenta/black is the "no probe" code (`rc_gather.hlsl:627`). Frames 1715 and 2091 show the same magenta/black hatch on the screen sides. I did not view a spike frame from 10-18-54, so the hatch type there is unconfirmed.
- **[verified]** In three short bursts the spikes are 7 frames apart: 1715/1722/1729, 1831/1838, 1893/1900/1907. Elsewhere they are irregular.
- **[verified, log]** Earlier sessions (c0 unlocked) logged the pool full mid-session: frame 960 `live c0 49152 ... alloc fail 241095/0/0/0` at c0 29.8 px; frame 6480 `alloc fail 159988` at 27.3 px; frame 20400 `alloc fail 17557/231/0/0` at 34 px with c1 also full. Another line shows c2/c3 full (`5120/1536`, `alloc fail 4916/0/226/24`). Several frame-3 lines show the pool already full at 24 px; those are startup states, but they mean 24 px cannot hold even a static view in those places.
- **[verified, log]** In the locked session the sampled lines show steady 23–28k live c0 probes and one sample at 43,012 of 49,152.
- **[verified, code]** `AdaptC0` grows c0 px only when `failures > 0` (`rc.cpp:395`). So the 24 → 46 px swing we blamed for flicker was itself the reaction to allocation failures.

**Mechanism [inferred from the code, consistent with the above].**
- Unseen probes are kept for `Lifetime 32` frames. A fast turn sweeps more than one screen of new surface in that time, so retained + visible exceeds the 49,152 cap.
- Once full, every new key fails for that frame (`rc_probes.hlsl:164`, `kCascadeFull`). Only then is the pressure flag set, and the *next* frame's lifetime pass frees probes unseen for 4 frames (`rc_probes.hlsl:271`). That gives one bad frame, a few good ones, then full again: the 7-frame sawtooth.
- The hole reaches the picture: gather `a = -1` → pack writes history depth 0 → next frame's lit shader takes the fill value (rc4) or vanilla (rc3) for that region, then real RC the frame after. That is a large one-frame pop on the leading side at roughly 8 Hz.

- When c1–c3 fill up, children find no parent data and the merge substitutes parent V = 1 and radiance 0 (`rc_merge.hlsl`, `parentV = 1.0`). That brightens V for a frame without any hatch marker. Fix B covers it.

What I did not verify: that the holes were allocation failures rather than full hash chains (both are capacity failures), and that these holes are what you perceive in the normal view. The code path from hole to pop is verified; the perceptual link is inference. One point against it being dominant: under rc4 a hole takes the push-pull fill, which is a local average and should pop less than rc3's vanilla, yet you saw no change between rc3 and rc4.

### 2. Dynamic sentinel leaves a vanilla strip beside the player

- **[verified, code]** Pack writes depth 65024 for dynamic pixels with no background within 4 records (`rc_gather.hlsl:350`).
- **[verified, code]** In the rc4 fetch block, `d = S.a - c.w` is then hugely positive, so neither "match" nor "history in front / none" is true, `w = 0`, and the pixel is vanilla (`rc_composite.py:327-343`).
- **[verified, code and log]** The sentinel applies to every velocity-pass pixel, not only the player: foliage, alpha-tested props and corpses too. The stats lines put these at 27k–49k of 921,600 records (3–5% of the screen) in the last session.
- **[inferred]** During a turn the background moves many pixels per frame while the player stays near the centre. Any background pixel whose previous position was inside a dynamic interior gets vanilla ambient for that frame. The strip sits on the uncovering side, is about as wide as the per-frame background motion (minus the ~8 px BackgroundFill), and persists for as long as the turn lasts.
- I looked at 10-30-43 frames 312–317 (normal view, fast turn, gamma-boosted crops). I could not confirm or rule out the strip in that dark, compressed footage.
- `composite_test` asserts "sentinel == vanilla" as intended behaviour (case `fill-dynamic`). It has no case for background uncovered from behind a character, so "offline tests pass" says nothing here.

### 3. Counter readback is stale, and logging is too sparse

- **[verified, log]** `[rc] frame` lines 720–1680 and 2160–3840 of the last session are identical in every counter while `GPU ms` keeps changing.
- **[verified, code]** `CopyCounters` (`rc.cpp:357`) gives each staging slot one `DO_NOT_WAIT` try two frames after the copy, then overwrites it next frame. The timers survive because they retry for four frames.
- **[inferred]** With vsync and a queue two or more frames deep, the single try always fails.
- **[verified, code]** Even when fresh, the log prints one frame in 240 and the counters are per-frame. One-frame failures are invisible by design.
- Side effect: `AdaptC0` only acts on fresh counters, so it reacts late or never.

### 4. LOD selection uses view depth

- **[verified, code]** `wanted = RcParams.y * rcPixelWorld(z, ...)` with z = view depth, in seed (`rc_probes.hlsl:342`), deposit (`rc_trace_passes.hlsl:419`) and gather (`rc_gather.hlsl:185`).
- **[inferred]** For a fixed world point, view depth is distance × cos(angle off axis). With a horizontal field of view near 90° that is up to half an octave between screen centre and edge. A pure rotation therefore moves level boundaries through the world, changes blend weights, and requires new (cell, level) keys. This adds to finding 1 and makes RC results rotation-dependent.

### 5. Newly visible probes start wrong and settle over several frames

- **[verified, frames]** 10-30-43 frames 2436–2441 (view 7, turning). The wall that has been on screen is stable from frame to frame. The band entering at the left shows black and dark-blue blotches (V about 0–0.2) whose shapes change every frame.
- **[verified, code]** The tracer sends one ray per 4×4 pixels per frame and the merge keeps 0.9 of the history, so a new probe has roughly 2–8 rays per hemisphere bin in its first frame and needs about 10 frames to settle. During a turn, a band about 10 frames of rotation wide is always in that state.
- **[inferred]** This fits "the GI is trying to keep up but can't" at least as well as the holes do. Why new regions start dark rather than merely noisy is not explained; I did not chase it.

### 6. Smaller issues

- **Jitter [verified, code].** Pack indexes history by frame N's jittered pixel; the lit shader maps through the unjittered matrix and truncates. The error is at most half a pixel. It only matters at depth edges (one-pixel lines flipping between match and fill).
- **Eye-step prediction [verified, code and log].** `WriteComposite` predicts the next eye step as the last one. The SSSR log shows steps up to 0.34 m per frame during turns. For an orbit camera the step vector rotates each frame, so the error is roughly step × turn angle per frame: about 3 cm at even pacing, far more on an uneven frame. Near surfaces then sample history tens of pixels off while passing the depth test. This is a "swim", not a pop. Steps of 1 m or more silently drop the prediction.
- **Timing [verified, code and log].** `[rc] total` spans start → merge (`rc.cpp:753-833`). Last session: total 3.1–4.2 ms, of which trace ≈ 1.5 and merge ≈ 1.5–2.4. The fill pyramid is the largest merge step (0.42–0.45 ms). Not counted: the ~63 caster replays per frame and the three extra texture loads in every lit pixel.

### Checked and found sound

- **Frame order [verified, code].** History and cb12 are written on the immediate context at TAA execute time. Bindings made at record time only fix the pointers. The lit pass of frame N+1 always reads frame N's history and constants; it cannot read a half-written or two-frame-old history.
- **Conventions [verified, code].** Row vectors throughout, `Translate(delta) * worldToClip` has the right sign, history depth and clip w are both view depth, and the NDC → pixel mapping is correct.
- **Installed bundle [verified].** md5 `92615d06...` = rc4.
- **Merge decay and push-pull fill.** No defects found.

## Assessment corrections

| Our claim | Verdict |
|---|---|
| "Views 6/7 flicker was never shown" (item 4) | Too strong a retraction. The pixel-pop detectors were invalid, but the hatch markers show real one-frame gather holes in views 6/7 in both clips, and view 7 shows an unstable leading band. |
| "AdaptC0 is the cause; lock c0" | Half right. c0 growth was the response to allocation failures, so the lock removes a relief valve and the pool still runs out. But AdaptC0 also shrinks c0 by 1% per fresh-counter frame below 60% occupancy, and every change re-keys a band of surfaces, so unlocking is not a clean fix either. The lock's effect is still unmeasured: the two clips have different camera paths. |
| "Gather coverage is fine, 97%" (item 3) | True for the sampled frames only. Those samples are one frame in 240 and miss the one-frame holes. |
| "rc4 fill made no difference" | Informative. The sentinel case never reaches the fill, and the fill does nothing for unsettled new probes, so both stay as candidates. A gather hole should pop less with the fill than without, so "no change" argues against holes being the dominant artifact. |
| "RC core ~4 ms + merge ~2 ms" | Double-counted. Total is 3.1–4.2 ms. |
| "Counter readback looks stale" (item 5) | Confirmed, with the cause above. |
| Lead (a), sentinel ghost | Mechanism confirmed in code. `CompositeCharacters=1` is a valid but impure A/B: it also puts fill lighting on the character. |
| Lead (b), eye step | Real but second-order. |
| Lead (c), convergence | Real and visible in view 7 (finding 5). Not ranked; it may be the largest part of the rotation complaint. |
| Lead (d), jitter | Half-pixel error, edges only. |
| "Camera only known at TAA" | Not refuted. The scene-buffer matcher at record time (`core.cpp:1259`) logs "Matched camera-relative scene projection buffer" in the last session; that buffer does not carry the eye position. |
| `DynamicMotionPx > 0` as an A/B | Do not use it yet. Gather and pack honour it, but seeding and the tracer Hi-Z use the raw `x < 1` test, so the passes would disagree. |

## Ranked fixes

### A. No build: reduce retained probes (highest impact per effort)

In `dsr_rc.ini` `[RC]`: `Lifetime=8` (keep the c0 lock for a clean comparison). A second variant: `C0CellPixels=48`, `C0CellPixelsMax=48`, which roughly halves the probe count.

- Expected: far fewer magenta/black flashes in view 6 during fast turns. Whether the normal view improves tells us how much of the complaint the holes are.
- Cost: probes are rebuilt when you turn back after more than 0.13 s.
- For normal play after the tests, do not go back to the 24 px minimum: the log shows the pool full at 24–30 px. Use a fixed 40–48 px until fix B is in.

### B. Build: evict before the pool is full

Set the pressure flag from occupancy, not only from failures. In `CSSeed`, thread `q == 0` (`rc_probes.hlsl:362`), inside the existing loop over `n`:

```hlsl
[unroll] for (uint n = 0u; n < RcCascades; n++)
{
    RcCounters.Store(4u * pressureSlot(n, RcFrameInfo.x + 1u), 0u);   // existing line
    int live = counterLoad(RcCntHigh + n) - counterLoad(RcCntFreeTop + n);
    if (live > int(rcCapacity(n) * 4u / 5u))
        counterAdd(pressureSlot(n, RcFrameInfo.x), 1);                // this frame's slot, read by the next lifetime pass
}
```

- Expected: the one-frame holes disappear, because stale probes are freed a frame before new keys would fail.
- Re-run `rc_harness` (lifetime and churn suites); this file has known FXC miscompile hazards.
- Larger alternative: raise the c0 capacity. That also means a larger bake atlas (`rc_merge.cpp:304`).

### C. Build: fix the diagnostics

- Readback: use a ring of 8 with a pending flag per slot, poll the oldest pending slot, and never overwrite an unread one (`rc.cpp:357`).
- Logging: keep the per-interval maximum of `alloc fail`, `table full` and gather "no probe", and print those. Then the log answers this question without video work.

### D. Build (DLL only): replace the sentinel with a neutral history

In `CSPack` (`rc_gather.hlsl:350`):

```hlsl
if (z > 0.0 && z <= RcParams.x && dynamicSkip && !(a.a > 0.0))
{
    a = float4(0.0, 0.0, 0.0, z); // the character's own depth, E = 0
    b = 1.0;                      // V = 1: a depth match reproduces vanilla exactly
}
```

- The character matches its own history and gets `H = lerp(H, 0 + 1·H, w) = H` and `k' = 1`: vanilla.
- Background behind it reads "history in front" and takes the fill. Anything in front still reads "history behind" and stays vanilla.
- `CSFillBase` must skip these pixels: bind depth (t0) and motion (t2) and `continue` where `rcDynamicMotion` is true (`rc_gather.hlsl:392`, `rc_merge.cpp:931`).
- Update `composite_test` case `fill-dynamic` and add an "uncovered from behind a character" case.
- Expected: the strip beside the player during turns is gone. No bundle change.

### E. Build: rotation-invariant LOD

Replace view depth with `length(rel)` in the three `wanted` computations (seed, deposit, gather), in one commit, with the harness mirrors. Expected: fewer new keys during turns and no blend drift toward the screen edges.

### F. Small accuracy fixes

- Add frame N's jitter (pixels) to `c5.zw` in `WriteComposite`.
- Eye step: scale the predicted step by the frame-time ratio. An exact fix needs frame N+1's eye at execute time; first check whether any lit-shader constant buffer carries it.

### G. Build: settle new probes faster (finding 5)

- Ping-pong the history and, in pack, blend with the reprojected previous history where the gather is empty or its probes are young. This hides first-frame noise and any remaining holes.
- Or spend rays where they are needed: more rays per record for probes with low ray counts, fewer for settled ones.
- First find out why new regions start dark in view 7; that may be a bug rather than noise.

## Test plan

1. **Baseline.** View 6, fast turns in one spot for 20 s, same place as 10-30-43. Count magenta frames with the hatch script (`<scratch folder>`; move it somewhere durable if you want to keep it). Current reference: 85 of 1980 frames above 2,000 px.
2. **Fix A.** Same clip with `Lifetime=8`. Pass: near zero hole frames. Then judge the normal view by eye.
3. **If A helps,** build B + C. Pass: `alloc fail` interval maximum stays 0 during turns at `Lifetime 32`.
4. **Ghost A/B (no build).** `CompositeCharacters=1`, normal view, turn around the standing player. If the strip goes, build D.
5. **After D.** Same turn with `CompositeCharacters=0`. The character must look identical to view 8.
6. **Leading-band check.** View 7, a slow steady turn, then a fast one. If the entering band is blotchy and dark for several frames even with no magenta, finding 5 is confirmed as its own problem and G moves up.
7. **Then** E and F. What is left after B, D and G is view-dependent occlusion.

## Architecture and roadmap

**The next-frame history composite is sound.** Ordering, freshness and the reprojection are correct. Its real limits are the half-pixel jitter error and the eye-step prediction, both fixable in place. Same-frame RC is not needed for the current complaints.

**The probe core is sound in design but under-provisioned for turns.** Capacity, retention and eviction policy are the present failure. That is tuning plus a small shader change, not a redesign.

**The tracer is the long-term weak point [inferred, not measured].** On-screen and off-screen occlusion disagree by construction: foliage and alpha-tested props occlude only while on screen (`AlphaCasters 0`), near geometry enters the voxels only through sun-cascade caster replay, and carving depends on what the camera has seen. Sky visibility for a fixed point can therefore change as things enter or leave the screen, with a ~10-frame lag. Expect this to be the residual "GI catching up" after the fixes above.

**DX12/DXR.** Our earlier answer holds, with one addition. DXR would not fix the pool exhaustion, the sentinel, the LOD rule or the reprojection; those are ours. It would fix the view-dependent occlusion above, which matters for stability and not only for off-screen coverage. A full port is not justified. A D3D12 ray-tracing sidecar sharing resources is the realistic route, and only worth starting once fixes A–E show how much instability remains.

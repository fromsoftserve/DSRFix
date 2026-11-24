# LightBank editor (2026-11-23)

Branch `lightbank-editor` (worktree `dlaa-native\.wt_lbedit`), commits c1b22e1, ce78770, 13a4400, based on player-lit
834849e (= the installed DLL 983bde94, dbgvars). Release DLL `release\dsr_dlaa.dll`, md5
**7f60d3c9be94dea13c83695db06ffe38**. Not installed, and never loaded in the game yet: everything in-game below was measured with the external probe.

Menu tool **"LightBank (current)"** (category Lights). It shows the LightBank DrawParam row of the collision the
player stands on and edits it live. It can revert the row and save it to `param\DrawParam\aNN_DrawParam.parambnd.dcx`.

## What the game does (verified)

| Item | Finding | How verified |
|---|---|---|
| Loaded LightBank PARAMs | All areas' LightBank PARAMs are loaded at startup. Each is one copy holding the exact file bytes (e.g. m15_LightBank at 0xDB604D0 this session). m99/s99 are not loaded. | External read-only scan (`tools/lbedit/lbedit_probe.py blobs`): header, row table and data byte-equal to the files inflated from the bundles. |
| PARAM layout | 0x30 header (strings offset +0, dataStart u16 +4, rowCount u16 +0xA, type "LIGHT_BANK" +0xC), then rows of (id, dataOff, nameOff). Rows are 92 bytes (45 s16 + 2 pad). Names are shift_jis. | File parse plus the memory copy. |
| Current collision | `PlayerIns + 0x370` points to the game's **hit entry** for the collision under the player. The entry stride is 0xC8 in a per-map array; the pointer is null while loading. Entry +0x08 u16 = collision index in MSB part order (same value at +0x18). +0x10 = MSB resource (+0x28 = in-memory MSB blob, fixed up, differs from the file). +0x20..+0x40 = the part's draw + display groups (32 bytes, copied from MSB part +0x38). | BFS from PlayerIns (hitprobe2) found the chain. `hitwatch` while the user walked: idx 7 h0007B1_0000 changed to idx 64 h0107B1_0000, and the groups matched the m15_01 MSB part every time. |
| Collision names | They are never copied. They exist only inside the MSB blob, and nothing points at them or into the part entries. | Pointer search for every name and part address found none, which is why the name search was dropped. |
| PlayerIns | WorldChrManImp static exe+0x1C77E50, then +0x68. | Existing map_detect code, plus a new `PlayerInsAddress()`. |
| Live edits reach the frame | Yes. All rows of m15_LightBank with colA_u / colA_d / envDif_colA set to 3000: the metered luminance (`[tonemap] adapt: measured`) rose from 0.026 to 0.70. After the restore it fell back over seconds (0.125 after 3 s). | `lumtest.py` (scratchpad), timed against `dsr_dlaa.log`. |
| **Anor Londo frame reads m15_LightBank (one save state)** | The same all-row edit to m15_1_LightBank and to s15_1_LightBank changed nothing. Whether the `_1` banks are a world-state alternate (and could become active later) is unknown. m15_LightBank rows 30/31/33/65-71 are named "B1屋外（ライトマップ）_1…" (copies of map row 20), and rows 72+ are Sen's clones ("LM c10 m0", ...). | lumtest. The **s15_LightBank** test was inconclusive (baseline drifting while the player moved), so whether characters read m15 or s15 is open. |

**Consequence for light_match.py:** its `bank_prefix` maps m15_01 to `15_1_`, which is likely wrong for this build. Anor
Londo collisions re-pointed to 66-74 then read m15_LightBank rows that hold other values. This needs a check
before more clone rows are written for m15_01.

Not verified:
- Whether a single-row edit of a clone row visibly changes characters. Single-row luminance tests were within noise because the user was moving and warping with DSR Gadget. The window has a shader cross-check (the "Last edit:" line compares the player's cb0[84..101] before and after) for this in game.
- What the s banks are for, and whether characters take their collision row from the m or the s bank (an all-row frame-luminance change shows only that something on screen reads m15).
- Which bank other maps use. The window lists mAA_ first and lets you pick.

## How the DLL finds things (fail closed)

- **Banks:** a worker thread reads every LightBank file of the area's bundle (the staged pending copy if one exists). It then scans committed RW memory for "LIGHT_BANK" headers that match a file byte for byte (row data may differ only in rows this tool edited).
  - Copies inside a whole-bundle buffer and the tool's own heap copies don't count. Those are registered, and temporaries are zero-filled.
  - Unverified means read-only.
  - Header and row table are re-checked before every write.
  - Addresses are dropped on every loading screen and rescanned afterwards.
- **Collision:** read `[PlayerIns+HitOffset]`. Trust the entry only when +0x08 == +0x18 and the 32 group bytes equal those of exactly one MSB collision at that index (the detected map breaks a tie). The row is that part's light byte, and the area comes from the matching MSB.
- **Reads:** game reads go through ReadProcessMemory on the DLL's own process for pointer chains, and SEH-guarded copies inside a region snapshot for scans.
- **Logging:** everything logs as `[lbedit] ...`.

## Window

- Follow mode is read-only while the hit entry is not verified (in the air, loading, after a warp); "Pick a row" or "Hold this row" edits regardless.
- Shows map, bundle, bank (combo, with an "in memory, verified" or "read-only" state), and collision name, MSB, index and row.
- "Follow the collision" or "Pick a row", plus a "Hold this row" button.
- Field widgets for the 3 directional lights, hemi up/down, specular, env diffuse/specular and the texture ids. Angles are in degrees and colours have a picker.
- **Revert row** restores the file values.
- For `LM c<chr> m<map>` clones, a "Source map row" section edits the map row those collisions use.
- **Edit m and s banks together** (shown when the paired bank exists, default **off**) writes only the *changed fields* to the same row id in the other bank, both live and on save. It is off by default because which bank characters read is unknown, so the other bank is not touched unless asked; its other fields keep their own values.
- **Save to DrawParam** and a Diagnostics section (hit entry, notes per bank, Rescan memory).

## Save design

`lbfiles::SaveRows`:
1. Start from the staged copy if one exists, else the live bundle.
2. Patch the rows in place, matched by BND entry name and row id. Sizes don't change.
3. Re-deflate as **stored zlib blocks**. The output is valid DCX DFLT and about 5x larger than the original.
4. Re-inflate and compare byte for byte. Check that only bytes in the patched rows differ.
5. **Back up first**, to `dsrr shader mod\light_match\lbedit_backup\<date>\` (or `[LightBankEditor] BackupDir`). If a backup for that day already exists, it is kept, so the first original wins.
6. Write `<bundle>.lbedit.tmp` and MoveFileEx it over the bundle (REPLACE | WRITE_THROUGH).
7. If the game holds the file, stage it to `<root>\dsr_lbedit_pending\` instead. Later saves merge into the staged copy, and the DLL applies it at the next start (Configure), with the same backup rules.

The game reads the bundle only at startup, so a save takes effect for a fresh session. The live edit already shows the
change in the running session.

Inferred, not tested: that the game accepts a stored-block (uncompressed-deflate) bundle at startup, and that Configure (DLL load) runs before the game opens its params, so a staged copy is in place in time. Restore = copy the backup bundle back.

Tested by `lbedit_test` on scratch copies of all 11 bundles, 23 LightBank params and 35 MSBs (1549 collisions), with 0 failures:
- patch and verify, including a locked file held with FILE_SHARE_READ, which staged the save;
- a second staged save merged into the first;
- apply;
- the backup is still the untouched original.

A Python zlib cross-check confirmed that only the patched rows differ. Saving while the game runs has **not** been tried.

## ini (dsr_lights.ini, re-read live)

```
[LightBankEditor]
Enabled=1        ; default 1; 0 = no scans / memory access
HitOffset=0x370  ; 0 = no collision lookup
BackupDir=       ; optional override
```

## Temporary memory writes during this work

All were made with WriteProcessMemory from an external Python probe on the running game, and **all were restored immediately**. Each script read the rows back afterwards and confirmed `blob == file` again. The edits were:
- single fields of single rows (poketest);
- colA / envDif_colA of all rows of m15_LightBank, m15_1_LightBank and s15_1_LightBank for about 3 s each (lumtest / poketest_all).

Nothing was written to the game folder.

## Test checklist (in game)

1. Start the game and check the log for `[lbedit] configured`, area bank loads, and `verified` copies for the area's banks.
2. Open the menu (backtick), then Lights, then LightBank (current). Check that the collision name, MSB, index and row change as you walk between rooms. Compare with DSR Gadget's position if needed.
3. In Anor Londo, confirm that m15_LightBank shows "in memory, verified". Raise colA on the shown row and see whether the player and enemies brighten. Check what the "Last edit:" line (player cb0[84..101] comparison) reports, then use Revert row.
4. Edit the same row id first in m15_LightBank, then (reverted) in s15_LightBank, standing still. See which one changes the "Last edit:" player cb0 comparison. That settles m vs s for characters.
5. On an `LM c..` clone row, edit the source map row and confirm that map pieces change but the characters' clone does not.
6. Try Save to DrawParam with the game running. Expect either "written" (then check the backup in `light_match\lbedit_backup\<date>`) or "staged". If it staged, restart the game and look for `[lbedit] applied staged ...` in the log, then check the values.
7. Set `Enabled=0` in the ini and confirm the window says Off and the log shows no scans (staged saves are still applied at start, whatever Enabled says).

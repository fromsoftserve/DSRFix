# All map areas PTDE-match build: install / restore

Built 2026-11-22 by `albedo_audit/all_stage.py --build` from the CURRENT live files. Same steps as the installed Firelink build.
Staged files mirror game paths under `albedo_audit/staging_all/`. Only archives that change are staged. Nothing in the game folder was written.

## Install (game closed, after the user approves)

1. Check every live file's md5 against `live md5` below. Stop if any differs: that archive changed after the build.
2. Back up those live files (for example `dsrr shader mod/all_albedo_backup_<date>/<same path>`).
3. Copy each `staging_all/<path>` over `<game>/<path>`, then check that the md5 equals `staged md5`. Copy a `.tpfbhd` and its `.tpfbdt` together.

## Restore

Copy the backups back. The md5s must equal `live md5` again.

| path | live md5 | staged md5 | size live -> staged | live state |
|---|---|---|---|---|
| `map/m11/m11_0000.tpfbhd` | `d772e52633d58812c81847cc9b18a09d` | `8f2f2676dbc4e240f3da7be159c6d268` | 4459 -> 4459 | RC4 (differs from rc4_backup) |
| `map/m11/m11_0000.tpfbdt` | `8737aeb0e9dfc759762751874042a11d` | `1483552b5dfc600e12eb8301912231e7` | 43330239 -> 42082623 | RC4 (differs from rc4_backup) |
| `map/m11/m11_0001.tpfbhd` | `412efcef9bdae45844e61e556919c6ec` | `d4570490540e45c625113c002db64b1e` | 3532 -> 3532 | RC4 (differs from rc4_backup) |
| `map/m11/m11_0001.tpfbdt` | `fb724cabcaa2e664db8826ce7010493a` | `f0da84518384dc8ba2c19d383d97be88` | 97860852 -> 96543956 | RC4 (differs from rc4_backup) |
| `map/m11/m11_0002.tpfbhd` | `3daedab58bc20ddea9fdcd7ff042ee74` | `5401e58f5e8adabe86628d1d60973acc` | 3356 -> 3356 | RC4 (differs from rc4_backup) |
| `map/m11/m11_0002.tpfbdt` | `30a39205a06983dd1fc192c0a40892f7` | `e5d263e727f4cd292fb48bddcdc28c15` | 22931655 -> 22618567 | RC4 (differs from rc4_backup) |
| `map/m11/m11_0003.tpfbhd` | `c04e5c9fdd599e8a0d3d37e30cc04243` | `4a5b57af2050bd20d252b2a86541a35a` | 3808 -> 3808 | RC4 (differs from rc4_backup) |
| `map/m11/m11_0003.tpfbdt` | `4b1ea772c7ec73df78320a7cc352325e` | `8f398bf52eb1c8b00eed2892192cbf66` | 182113735 -> 180715863 | RC4 (differs from rc4_backup) |
| `map/m12/m12_0000.tpfbhd` | `0370da46d66675b636ee5a3522ac4a66` | `4c411f9fb910fbe8b83261e41803e29e` | 12333 -> 12333 | RC4 (differs from rc4_backup) |
| `map/m12/m12_0000.tpfbdt` | `bb1d7b0c02ac88147095265de304a537` | `850ca3acbefac903248e9a07d8b91053` | 251117680 -> 247926144 | RC4 (differs from rc4_backup) |
| `map/m12/m12_0001.tpfbhd` | `4cc0a81be38cdaa4f4497ab6392f9dc0` | `e7920261043321e9ed3481a632a793d7` | 11518 -> 11518 | RC4 (differs from rc4_backup) |
| `map/m12/m12_0001.tpfbdt` | `94e96b8201f4506eaf4e7f6b2d1377d8` | `ad509b634b23111074dfe15408a22700` | 141645329 -> 140911057 | RC4 (differs from rc4_backup) |
| `map/m12/m12_0002.tpfbhd` | `7d0a46a6ab210c1a149c4e5805182540` | `134bc1c7eebf743ec76646c60b6596fb` | 11660 -> 11660 | RC4 (differs from rc4_backup) |
| `map/m12/m12_0002.tpfbdt` | `e0db06262c033e7488c18b71cfd334fa` | `e35ccc3e26a7637f4f651bfbd62c19a4` | 64470579 -> 63923491 | RC4 (differs from rc4_backup) |
| `map/m12/m12_0003.tpfbhd` | `c9e6b7e477f588e9c16655357f046932` | `2d57534a974beeb9f273831bb1e2e1bd` | 11624 -> 11624 | RC4 (differs from rc4_backup) |
| `map/m12/m12_0003.tpfbdt` | `8d2ddb9d377aa12ed4bada6fa1893b98` | `61b8f4f0cede1080de59989cdbca8fb0` | 190751371 -> 187925643 | RC4 (differs from rc4_backup) |
| `map/m12/m12dlc_0000.tpfbhd` | `7f6882daff8c3534339a11705a61ce51` | `167ea7773f3d145091abac538a32bf46` | 7303 -> 7303 | RC4 (differs from rc4_backup) |
| `map/m12/m12dlc_0000.tpfbdt` | `ce11f1ccba379ddc65c4f77990e0e7dd` | `c78611391ad6e50fa5c30f874c5bf4d5` | 129604938 -> 129537514 | RC4 (differs from rc4_backup) |
| `map/m12/m12dlc_0002.tpfbhd` | `278a73e0a693a45ef806d30aa131985d` | `bc713adeb5b62c9153c5e184cebffd99` | 7585 -> 7585 | not in rc4_backup (QLOC vanilla or unknown origin) |
| `map/m12/m12dlc_0002.tpfbdt` | `1da54ff21ecf4b26489a1de7f4a684c9` | `0d7195a9e6e1f263489090d13a06bb1a` | 36495781 -> 36495797 | not in rc4_backup (QLOC vanilla or unknown origin) |
| `map/m13/m13_0000.tpfbhd` | `e017e26c3fa9a347fbc18826e3c37a8a` | `e6fc13ec0cdfff6cec1c10226e8a77de` | 7796 -> 7796 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m13/m13_0000.tpfbdt` | `23b782b2107deb43837cec4c4b258ac5` | `2acbb69fe6c02af1ef9319c8397f89e3` | 131272000 -> 130788432 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m13/m13_0001.tpfbhd` | `ff8f6c64da9d0d199ac11f17570acb0e` | `117596910e86ba95f98239e34b2bcef4` | 7717 -> 7717 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m13/m13_0001.tpfbdt` | `87062550d2a1503576de8a40649ef4bb` | `c835f3b181627b00312a86c860593ce1` | 38381748 -> 38315092 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m13/m13_0002.tpfbhd` | `5b548762d679af2a5a849a0262155d9b` | `3e0fb1166759ab7785b4c4c90ae40865` | 7637 -> 7637 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m13/m13_0002.tpfbdt` | `69b7d4753106bef74a6912a6c85d652f` | `ea1a7b19d2c1c6a52ad95027c01a797d` | 162953374 -> 161979182 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m13/m13_0003.tpfbhd` | `3ceb6f2938666f2ef52d57cdf65abbf9` | `e66b4348d043166223f2e73df6329417` | 7577 -> 7577 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m13/m13_0003.tpfbdt` | `e27c7a4a54f61dfca2a4444f64002abb` | `60a89186d9bf5f1f278cc3aa3db967ba` | 85974682 -> 84144138 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m13/m13_9999.tpf.dcx` | `50a9bfbc5d72b8ced6a23a67d95cd389` | `4d63f06b998fa2b1849c936691f3238e` | 4872174 -> 4872080 | installed m13 spec retune (m13_spec_backup_2026-11-22) |
| `map/m14/m14_0000.tpfbhd` | `a454849a8cfb8bb6503d287a03060d7a` | `aacbebbcaa0acb8a08d1b0f4fb5c8725` | 9212 -> 9212 | RC4 (differs from rc4_backup) |
| `map/m14/m14_0000.tpfbdt` | `9a78404ff65b674998dac8b33229e60f` | `879dff58d942ba5dc7a0a6dad6500875` | 349778960 -> 345384176 | RC4 (differs from rc4_backup) |
| `map/m14/m14_0001.tpfbhd` | `4e78e84188234b5dc45f52a7c6987e11` | `ce5b6aefc71581f3c6ac8099c60f7ba0` | 7852 -> 7852 | RC4 (differs from rc4_backup) |
| `map/m14/m14_0001.tpfbdt` | `2399dcac346f5716072e9d22b563a62e` | `444f17d3ac4ef760d8042da7e9f6fb3e` | 108028363 -> 105710843 | RC4 (differs from rc4_backup) |
| `map/m14/m14_0002.tpfbhd` | `d06306def1bbeb6e1c1dd16a038cf9aa` | `a87c319fc4b33be4c89323b3e703ce57` | 7901 -> 7901 | RC4 (differs from rc4_backup) |
| `map/m14/m14_0002.tpfbdt` | `c8e9314426e3ac63a4be992536527dd3` | `d31f07556923551b05156b9116a619d7` | 32732572 -> 31881100 | RC4 (differs from rc4_backup) |
| `map/m14/m14_0003.tpfbhd` | `ca057a0f21c852d522e340e2dcc687e1` | `b6e48dbc15aac3bc7e2e86545c38f459` | 8538 -> 8538 | RC4 (differs from rc4_backup) |
| `map/m14/m14_0003.tpfbdt` | `3f65cd4d54c3198564eb0a79ba8156b1` | `890116b49b14868829e19544de60b33e` | 261244129 -> 256516833 | RC4 (differs from rc4_backup) |
| `map/m15/m15_0000.tpfbhd` | `47cc284b3655b2b59129e326037c1425` | `97ddfaebf5029556338450497a2d6fee` | 13922 -> 13922 | RC4 (differs from rc4_backup) |
| `map/m15/m15_0000.tpfbdt` | `f1f30bf3008ba5b8ba88f6e4be695df1` | `e4232576aa3eb9d84038574149cfebf3` | 194298936 -> 192253640 | RC4 (differs from rc4_backup) |
| `map/m15/m15_0001.tpfbhd` | `a038ac845dccfb7f4a6e387c48225187` | `973f67710ea2a1d32299a2d4e76738d8` | 15513 -> 15513 | RC4 (differs from rc4_backup) |
| `map/m15/m15_0001.tpfbdt` | `9a4e6e88594854eef606f3a89e7d4918` | `d0b0f3d5ab304c9f718d2f88170eb19e` | 447320741 -> 442517941 | RC4 (differs from rc4_backup) |
| `map/m15/m15_0002.tpfbhd` | `eabe101364b78bcbaf106a2d83cc265e` | `e218609f31413dbb9bbf44351d0084ef` | 14111 -> 14111 | RC4 (differs from rc4_backup) |
| `map/m15/m15_0002.tpfbdt` | `76b140321bc88a8608451ae0ff8d434e` | `b1ddf23999bdfda9d80f1bf4125bf111` | 225068319 -> 221172639 | RC4 (differs from rc4_backup) |
| `map/m15/m15_0003.tpfbhd` | `2e0f1d128423c49e873b8c730c82ec88` | `84949e556c2f4a3b4405e2205b879065` | 14625 -> 14625 | RC4 (differs from rc4_backup) |
| `map/m15/m15_0003.tpfbdt` | `a691cc1db8056f6e2e0de4d0e273445b` | `59dad91adc1a2470a2b3a53217538c34` | 383420527 -> 377979887 | RC4 (differs from rc4_backup) |
| `map/m15/m15_9999.tpf.dcx` | `087494d53d78794796320b3aae22e748` | `ea893600ae82f428b30800f71a754b8d` | 9678525 -> 9607773 | RC4 (differs from rc4_backup) |
| `map/m16/m16_0000.tpfbhd` | `f3b7848e36dda252d94699170d2e4bec` | `c0951879f69769933b7e5aa992479d61` | 2621 -> 2621 | RC4 (differs from rc4_backup) |
| `map/m16/m16_0000.tpfbdt` | `a6b28cb601b51af89dcdd218bcc4d648` | `2ed6870d71e6c0201ae56a7bf1409ef6` | 177260888 -> 176632504 | RC4 (differs from rc4_backup) |
| `map/m16/m16_0001.tpfbhd` | `32bf5ff4b4f6801b9f931253b6194e63` | `31d0b2b25c1f2e7d71c5993c3eddc18b` | 2531 -> 2531 | RC4 (differs from rc4_backup) |
| `map/m16/m16_0001.tpfbdt` | `49cf63eb1eb1349dc5d6f2dd4e9897e0` | `8108c4936ac67b029a0b5d9e48769b15` | 95268992 -> 94635232 | RC4 (differs from rc4_backup) |
| `map/m16/m16_0002.tpfbhd` | `7fa20442600878aa5657bed8bc3f5a2e` | `1f63b8a531169440c752d94a2664434b` | 2269 -> 2269 | RC4 (differs from rc4_backup) |
| `map/m16/m16_0002.tpfbdt` | `dbf73760477eb9b418eab7868f3eb6f8` | `81308ef0e92120856383cf9d7b409fc6` | 34872145 -> 34194497 | RC4 (differs from rc4_backup) |
| `map/m16/m16_0003.tpfbhd` | `1cb890eddb9ce5aa475b5cae36ff40e8` | `98971846c3b2198e39cfd65b3d007b98` | 2230 -> 2230 | RC4 (differs from rc4_backup) |
| `map/m16/m16_0003.tpfbdt` | `731adab9f3707f58ae21961a60281487` | `9b6675b63413ee91515eb6deb93e214f` | 140375554 -> 139219762 | RC4 (differs from rc4_backup) |
| `map/m17/m17_0000.tpfbhd` | `51a9f33c81623c4ef36a84a065ab55dc` | `033e9172effb3c806fce79c542f4601a` | 4752 -> 4752 | RC4 (differs from rc4_backup) |
| `map/m17/m17_0000.tpfbdt` | `aabb823aea0aa7db5ab5e2d414155bcc` | `e9e3502c861e69a2c573be562c92d71e` | 110680656 -> 108982720 | RC4 (differs from rc4_backup) |
| `map/m17/m17_0001.tpfbhd` | `6d6513dcdbc1e3f07939ca2e21927d93` | `5cae577ac826598e13e8ad7a45aad704` | 4672 -> 4672 | RC4 (differs from rc4_backup) |
| `map/m17/m17_0001.tpfbdt` | `6e4c74368e882af6f297061edde5c66e` | `993a15f702fa286710a112c4e0668790` | 87401260 -> 86945772 | RC4 (differs from rc4_backup) |
| `map/m17/m17_0002.tpfbhd` | `6efe6b197d8df5b4e81c753f7d4f7780` | `3bf01c53339a0984206f9791a0889686` | 4515 -> 4515 | RC4 (differs from rc4_backup) |
| `map/m17/m17_0002.tpfbdt` | `8949ec17232b26417e8aa47d527d50c0` | `f2662728dcd3d121e1b3b7cc32179662` | 51973580 -> 52055596 | RC4 (differs from rc4_backup) |
| `map/m17/m17_0003.tpfbhd` | `84979f868fbba30c7c4e06d2ec91fccf` | `9205014e91b5033b40d9526ac2a8ee6e` | 4497 -> 4497 | RC4 (differs from rc4_backup) |
| `map/m17/m17_0003.tpfbdt` | `6a79a48abe3370ea99b77de1b90436ef` | `d8c5b005bfa17b45e6f837ac7a053579` | 34563885 -> 34514269 | RC4 (differs from rc4_backup) |
| `map/m18/m18_0000.tpfbhd` | `0fe471a14fba327e9c1bfd1a6c81f5ea` | `cb0ed8e9016b05e55b3251b93c67f744` | 7099 -> 7099 | RC4 (differs from rc4_backup) |
| `map/m18/m18_0000.tpfbdt` | `56693e1fce6594d28673e7c48fcc0101` | `85a3698b0b128de68a9c7e33391127d7` | 246092369 -> 243241073 | RC4 (differs from rc4_backup) |
| `map/m18/m18_0001.tpfbhd` | `0b2dc2336ca170ed10d2c83b906cf717` | `0d4f06056c2161564a720a530e82b49f` | 6850 -> 6850 | RC4 (differs from rc4_backup) |
| `map/m18/m18_0001.tpfbdt` | `deb4591bc313c63fd6d771191be66777` | `987a6dbdd8de7d68218015693c47484c` | 148152801 -> 147838753 | RC4 (differs from rc4_backup) |
| `map/m18/m18_0002.tpfbhd` | `d5ae7416964437f6b52be152ff89c285` | `3cf151b70d69f8ef4ddca46b4582e5b3` | 7563 -> 7563 | RC4 (differs from rc4_backup) |
| `map/m18/m18_0002.tpfbdt` | `d19de8a33a6cee9a30bf13055bef7e0b` | `7c6bd6afa5706883a2bc4c7cbf505d5a` | 287538478 -> 286198382 | RC4 (differs from rc4_backup) |
| `map/m18/m18_0003.tpfbhd` | `86922cb9d5963e90855b1ecdd7d48d62` | `c461fce67a2ef19525215afdd1936a70` | 6740 -> 6740 | RC4 (differs from rc4_backup) |
| `map/m18/m18_0003.tpfbdt` | `8a583f57f4058a51e8abb4ae3c6c8d03` | `0304aeb805734271ad158fed621fc3bc` | 133615808 -> 133101920 | RC4 (differs from rc4_backup) |
| `map/m18/m18_9999.tpf.dcx` | `841d30f2570081ff7e5d21453967d50a` | `717ad6dd2e4a891a853d951f48d0aea6` | 5898744 -> 5802683 | RC4 (differs from rc4_backup) |
| `map/m10/m10_0000.tpfbhd` | `870ca50d55db5c81cd84e5513a698df5` | `5592da04abcb4aeafb264555f0a42285` | 19382 -> 19382 | installed Firelink albedo build (firelink_albedo_backup_2026-11-22) |
| `map/m10/m10_0000.tpfbdt` | `2d6c92ed39997acbe357f62cc9074773` | `b87801202c98f76706ad03eb0b56d01b` | 289560262 -> 289482790 | installed Firelink albedo build (firelink_albedo_backup_2026-11-22) |
| `map/m10/m10_0001.tpfbhd` | `622da9e715b848bde10dd63b321198ae` | `c421755ef0bde43f424b325b3a8d7a0c` | 17391 -> 17391 | installed Firelink albedo build (firelink_albedo_backup_2026-11-22) |
| `map/m10/m10_0001.tpfbdt` | `a738c458bef59a995c5e76034aa4dc8e` | `943f269ce94df5fdee7d7e4a4512debb` | 432773062 -> 432528374 | installed Firelink albedo build (firelink_albedo_backup_2026-11-22) |
| `map/m10/m10_0002.tpfbhd` | `66c00abbb31d890288226e54317a9887` | `bb7dc25ad7a9b13a81e3f7a068a3d1d2` | 15600 -> 15600 | installed Firelink albedo build (firelink_albedo_backup_2026-11-22) |
| `map/m10/m10_0002.tpfbdt` | `9672a15674fb9d505ce27fb73b30af27` | `ea87acb5c3091d5b55e86ed63bc3c8e0` | 63570232 -> 63339240 | installed Firelink albedo build (firelink_albedo_backup_2026-11-22) |
| `map/m10/m10_0003.tpfbhd` | `69060ba718f43ed5bc05ad50b6dafbb3` | `db49a48d87f120afb62713f40821cae9` | 17281 -> 17281 | BUILT ON the staged wallwhite fix (wallwhite_fix/map/m10/m10_0003.tpfbhd); install that first, its md5 = live md5 here |
| `map/m10/m10_0003.tpfbdt` | `35a41755b1ff15749b52f8545a3aba7f` | `130fcda8fe3c2a1e95b6bcf0d4ef45af` | 412827854 -> 413098350 | BUILT ON the staged wallwhite fix (wallwhite_fix/map/m10/m10_0003.tpfbdt); install that first, its md5 = live md5 here |
| `map/m10_01_00_00/m2601b0a10.tpf.dcx` | `7e5eb548451721129b1a7d76b4427cde` | `c158e845818b32764754cfc8db9f6d72` | 2796408 -> 2796408 | not in rc4_backup (QLOC vanilla or unknown origin) |

## Summary

- **505 albedo copies** matched per channel to PTDE (mean + contrast, so saturation and tint too). RC4 resolution and detail are kept.
- **7 RC4 non-BC1 spec maps** (read by the engine as PTDE-workflow spec colour) matched to PTDE's spec map the same way.
- **514 packed BC1 spec maps** changed: RC4 R/B back to QLOC vanilla, and/or demetal (G=0, B=0.2 on dark-metal blocks). Spec maps from the installed m13 retune keep their R/B.
- The m10 textures already done by the installed Firelink build were not touched again. Copies elsewhere with the same original bytes get the Firelink result (`firelink-reuse`).
- Copies of the same texture bytes in several blocks get the same decision and transform (blocks m11-m18 decide first, m10 last).
- `map/m10/m10_0003` is built on the staged wallwhite fix (340 entries, 4 m15_wall_white_01 entries appended). Install the wallwhite fix first, or install this m10_0003 directly in place of both. Every entry and its order is kept.

## True metal kept (albedo not matched)

These are true metal: with the live albedo their metal is not dim, but the PTDE-matched albedo would make most of it F0 < 0.2. Same rule as the smith tools, which also stay as they are (user decision).

- `m15_queen_door_01` (spec `m15_queen_door_01_s`, map/m15/m15_0002.tpfbhd): metal 39 %, dim 42 % -> 50 %

## Demetal veto (obvious metal objects kept as metal although dim; lead/user can lift this)

Rule: name matches `smith_tools|sword|chain|gold|bronze|engine|gear|saw_|lantern|chandelier|lattice|pendulum|_metal_|torch_holder|fence`.

- `m11_torch_holder_s`, `m12_00_demonsword_s`, `m12_00_swords_s`, `m12_dlc_obj_chain_s`, `m12_dlc_torch_holder_s`, `m12_dlc_vsmap_lattice_s`, `m13_obj_lantern_s`, `m13_saw_01_s`, `m15_bronze_s`, `m15_engine_01_s`, `m15_fence_01_s`, `m15_furniture_chandelier_s`, `m15_gold_s`, `m15_lattice_s`, `m15_obj_chain_01_s`, `m15_pendulum_frame_01_s`, `m16_torch_holder_s`, `m17_00_gear_01_s`, `m17_00_gear_02_s`, `m19_B_metal_00_s`, `m19_B_metal_10_s`, `m19_chain_10_s`, `m19_torch_holder_s`

## Demetalled (dim metal turned dielectric: G=0, B=0.2)

- `m11_bush_01_bottom_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_01_bottom`): metal 95 %, dim 95 %
- `m11_bush_01_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_01`): metal 98 %, dim 87 %
- `m11_bush_01_top_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_01_top`): metal 98 %, dim 79 %
- `m11_bush_02_bottom_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_02_bottom`): metal 100 %, dim 98 %
- `m11_bush_02_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_02`): metal 93 %, dim 91 %
- `m11_bush_02_top_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_02_top`): metal 100 %, dim 85 %
- `m11_bush_03_bottom_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_03_bottom`): metal 100 %, dim 96 %
- `m11_bush_03_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_03`): metal 100 %, dim 82 %
- `m11_bush_03_top_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_03_top`): metal 100 %, dim 82 %
- `m11_bush_04_bottom_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_04_bottom`): metal 100 %, dim 99 %
- `m11_bush_04_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_04`): metal 100 %, dim 86 %
- `m11_bush_04_top_s` (map/m11/m11_0000.tpfbhd, albedo `m11_bush_04_top`): metal 100 %, dim 95 %
- `m11_bush_11_s` (map/m11/m11_0001.tpfbhd, albedo `m11_bush_11`): metal 97 %, dim 84 %
- `m11_bush_12_s` (map/m11/m11_0001.tpfbhd, albedo `m11_bush_12`): metal 100 %, dim 86 %
- `m11_bush_13_s` (map/m11/m11_0001.tpfbhd, albedo `m11_bush_13`): metal 100 %, dim 94 %
- `m11_door_01_s` (map/m11/m11_0001.tpfbhd, albedo `m11_door_01`): metal 9 %, dim 99 %
- `m11_obj_barrel_s` (map/m11/m11_0002.tpfbhd, albedo `m11_obj_barrel`): metal 11 %, dim 100 %
- `m11_rust_s` (map/m11/m11_0002.tpfbhd, albedo `m11_rust`): metal 100 %, dim 100 %
- `m11_tree_01_s` (map/m11/m11_0003.tpfbhd, albedo `m11_tree_01`): metal 100 %, dim 71 %
- `m11_tree_03_s` (map/m11/m11_0003.tpfbhd, albedo `m11_tree_03`): metal 100 %, dim 88 %
- `m11_tree_04_s` (map/m11/m11_0003.tpfbhd, albedo `m11_tree_04`): metal 100 %, dim 83 %
- `m12_00_rope_01_s` (map/m12/m12_0001.tpfbhd, albedo `m12_00_rope_01`): metal 79 %, dim 100 %
- `m12_00_rope_02_s` (map/m12/m12_0001.tpfbhd, albedo `m12_00_rope_02`): metal 100 %, dim 100 %
- `m12_dlc_decal_dark_01_s` (map/m12/m12_0000.tpfbhd, albedo `m12_dlc_decal_dark_01`): metal 100 %, dim 100 %
- `m12_dlc_decal_dark_01_s` (map/m12/m12dlc_0000.tpfbhd, albedo `m12_dlc_decal_dark_01`): metal 100 %, dim 100 %
- `m12_dlc_obj_wood_carving_s` (map/m12/m12_0002.tpfbhd, albedo `m12_dlc_obj_wood_carving`): metal 41 %, dim 92 %
- `m12_dlc_obj_wood_carving_s` (map/m12/m12dlc_0002.tpfbhd, albedo `m12_dlc_obj_wood_carving`): metal 41 %, dim 93 %
- `m12_dlc_rust_s` (map/m12/m12_0002.tpfbhd, albedo `m12_dlc_rust`): metal 100 %, dim 100 %
- `m12_dlc_rust_s` (map/m12/m12dlc_0002.tpfbhd, albedo `m12_dlc_rust`): metal 100 %, dim 100 %
- `m12_sky_s` (map/m12/m12_0003.tpfbhd, albedo `m12_sky`): metal 100 %, dim 52 %
- `m13_cup_00_s` (map/m13/m13_0000.tpfbhd, albedo `m13_cup_00`): metal 9 %, dim 92 %
- `m13_N_wall_03_add_s` (map/m13/m13_0002.tpfbhd, albedo `m13_n_wall_03`): metal 8 %, dim 90 %
- `m13_obj_bone_cloth_LG02_s` (map/m13/m13_0003.tpfbhd, albedo `m13_obj_bone_cloth_lg02`): metal 76 %, dim 96 %
- `m13_obj_bone_cloth_LG03_s` (map/m13/m13_0003.tpfbhd, albedo `m13_obj_bone_cloth_lg03`): metal 76 %, dim 96 %
- `m13_obj_bone_cloth_LG_s` (map/m13/m13_0003.tpfbhd, albedo `m13_obj_bone_cloth_lg`): metal 76 %, dim 100 %
- `m13_obj_rope_s` (map/m13/m13_0003.tpfbhd, albedo `m13_obj_rope`): metal 100 %, dim 100 %
- `m13_rope_ladder_s` (map/m13/m13_0003.tpfbhd, albedo `m13_rope_ladder`): metal 18 %, dim 99 %
- `m13_wood_02_s` (map/m13/m13_0003.tpfbhd, albedo `m13_wood_02`): metal 72 %, dim 100 %
- `m14_mist_s` (map/m14/m14_0002.tpfbhd, albedo `m14_mist`): metal 53 %, dim 100 %
- `m15_chapel_glass_01_s` (map/m15/m15_0000.tpfbhd, albedo `m15_chapel_glass_01`): metal 8 %, dim 100 %
- `m15_furniture_fireplace_s` (map/m15/m15_0001.tpfbhd, albedo `m15_furniture_fireplace`): metal 13 %, dim 100 %
- `m15_mausoleum_carpet_s` (map/m15/m15_0001.tpfbhd, albedo `m15_mausoleum_carpet`): metal 100 %, dim 93 %
- `m15_obj_rust_s` (map/m15/m15_0002.tpfbhd, albedo `m15_obj_rust`): metal 100 %, dim 100 %
- `m15_obj_statue_king_01_s` (map/m15/m15_0002.tpfbhd, albedo `m15_obj_statue_king_01`): metal 50 %, dim 95 %
- `m15_obj_statue_king_02_s` (map/m15/m15_0002.tpfbhd, albedo `m15_obj_statue_king_02`): metal 22 %, dim 74 %
- `m15_queen_curtain_01_s` (map/m15/m15_0002.tpfbhd, albedo `m15_queen_curtain_01`): metal 100 %, dim 98 %
- `m15_wall_window_04_s` (map/m15/m15_0003.tpfbhd, albedo `m15_wall_window_04`): metal 5 %, dim 99 %
- `o5010_s` (map/m15/m15_0003.tpfbhd, albedo `o5010`): metal 100 %, dim 100 %
- `m16_door_01_s` (map/m16/m16_0001.tpfbhd, albedo `m16_door_01`): metal 100 %, dim 100 %
- `m16_rope_s` (map/m16/m16_0002.tpfbhd, albedo `m16_rope`): metal 100 %, dim 100 %
- `m17_00_rust_01_s` (map/m17/m17_0001.tpfbhd, albedo `m17_00_rust_01`): metal 100 %, dim 100 %
- `m17_00_wood_02_s` (map/m17/m17_0002.tpfbhd, albedo `m17_00_wood_02`): metal 8 %, dim 96 %
- `m17_00_wood_05_s` (map/m17/m17_0002.tpfbhd, albedo `m17_00_wood_05`): metal 12 %, dim 100 %
- `m10_00_barrel_01_s` (map/m10/m10_0000.tpfbhd, albedo `m10_00_barrel_01`): metal 15 %, dim 99 %
- `m10_00_floor_01_s` (map/m10/m10_0000.tpfbhd, albedo `m10_00_floor_01`): metal 100 %, dim 99 %
- `m10_00_rust_s` (map/m10/m10_0000.tpfbhd, albedo `m10_00_rust`): metal 100 %, dim 100 %
- `m10_00_wheel_01_s` (map/m10/m10_0000.tpfbhd, albedo `m10_00_wheel_01`): metal 6 %, dim 100 %
- `m10_obj_bag_s` (map/m10/m10_0002.tpfbhd, albedo `m10_obj_bag`): metal 100 %, dim 100 %
- `m10_obj_barrel_s` (map/m10/m10_0002.tpfbhd, albedo `m10_obj_barrel`): metal 37 %, dim 99 %
- `m10_obj_box_s` (map/m10/m10_0002.tpfbhd, albedo `m10_obj_box`): metal 7 %, dim 100 %
- `m10_waterfall_s` (map/m10/m10_0003.tpfbhd, albedo `m10_waterfall`): metal 100 %, dim 100 %
- `m10_window_set_s` (map/m10/m10_0003.tpfbhd, albedo `m10_window_set`): metal 5 %, dim 81 %

## Partial metal that goes dim after the match (albedo matched, spec untouched)

- `m12_00_wood_01` (spec `m12_00_wood_01_s`, map/m11/m11_0000.tpfbhd): metal 8 %, dim 2 % -> 100 %

## Flagged (check in game)

- `m11_bush_11` (map/m11/m11_0000.tpfbhd): after lin ratio 0.917, clipped 0.003 -> 0.003
- `m12_00_leaf_02` (map/m11/m11_0000.tpfbhd): after lin ratio 1.007, clipped 0.002 -> 0.022
- `m12_00_wood_01` (map/m11/m11_0000.tpfbhd): after lin ratio 0.807, clipped 0.000 -> 0.000
- `m12_00_wood_02` (map/m11/m11_0000.tpfbhd): after lin ratio 0.764, clipped 0.000 -> 0.000
- `m12_dlc_decal_dark_01` (map/m12/m12_0000.tpfbhd): after lin ratio 0.811, clipped 0.004 -> 0.017
- `m13_c2900` (map/m13/m13_0000.tpfbhd): after lin ratio 1.000, clipped 0.068 -> 0.164
- `m13_N_floor_10` (map/m13/m13_0001.tpfbhd): after lin ratio 1.001, clipped 0.002 -> 0.030
- `m13_N_insect_00` (map/m13/m13_0002.tpfbhd): after lin ratio 0.872, clipped 0.008 -> 0.008
- `m14_B_wall_10` (map/m13/m13_0003.tpfbhd): after lin ratio 0.909, clipped 0.000 -> 0.000
- `m13_N_wall_71` (map/m13/m13_9999.tpf.dcx): after lin ratio 0.866, clipped 0.000 -> 0.002
- `m14_B_wall_10` (map/m14/m14_0000.tpfbhd): after lin ratio 0.909, clipped 0.000 -> 0.000
- `m14_N_tree3` (map/m14/m14_0003.tpfbhd): after lin ratio 0.937, clipped 0.029 -> 0.007
- `m15_bush_01` (map/m15/m15_0000.tpfbhd): after lin ratio 0.678, clipped 0.000 -> 0.000
- `m15_bush_02` (map/m15/m15_0000.tpfbhd): after lin ratio 0.807, clipped 0.001 -> 0.001
- `m15_furniture_chandelier` (map/m15/m15_0001.tpfbhd): after lin ratio 0.619, clipped 0.000 -> 0.000
- `m15_goro_section` (map/m15/m15_0001.tpfbhd): after lin ratio 0.885, clipped 0.567 -> 0.631
- `m17_00_floor_03_s` (map/m17/m17_0000.tpfbhd): after lin ratio 0.688, clipped 0.000 -> 0.000
- `m17_00_stair_02_s` (map/m17/m17_0001.tpfbhd): after lin ratio 8.306, clipped 0.005 -> 0.011
- `m19_chain_10` (map/m18/m18_0002.tpfbhd): after lin ratio 1.069, clipped 0.000 -> 0.003
- `m10_weed` (map/m18/m18_9999.tpf.dcx): after lin ratio 1.107, clipped 0.159 -> 0.000
- `m10_00_dust_02` (map/m10/m10_0000.tpfbhd): after lin ratio 0.000, clipped 1.000 -> 1.000

## Low-correlation pairs (RC4 redrew or offset the texture; matched on tone only)

- `m11_snow` (map/m11/m11_0002.tpfbhd) corr 0.17, ratio 0.79 -> 1.00
- `m14_B_wall_10` (map/m13/m13_0003.tpfbhd) corr 0.12, ratio 0.62 -> 0.91
- `m14_N_ground_05` (map/m13/m13_0003.tpfbhd) corr 0.00, ratio 0.72 -> 1.02
- `m13_N_wall_71` (map/m13/m13_9999.tpf.dcx) corr -0.94, ratio 42.14 -> 0.87
- `m14_B_wall_10` (map/m14/m14_0000.tpfbhd) corr 0.12, ratio 0.62 -> 0.91
- `m14_N_ground_05` (map/m14/m14_0003.tpfbhd) corr 0.00, ratio 0.72 -> 1.02
- `m15_blood_01` (map/m15/m15_0000.tpfbhd) corr 0.12, ratio 5.34 -> 0.96
- `m15_stair_02` (map/m15/m15_0002.tpfbhd) corr 0.00, ratio 0.23 -> 1.01
- `m18_floor_02` (map/m18/m18_0001.tpfbhd) corr 0.57, ratio 0.75 -> 1.00
- `m19_snow_11` (map/m18/m18_0003.tpfbhd) corr 0.00, ratio 0.52 -> 1.00
- `m10_00_dust_02` (map/m10/m10_0000.tpfbhd) corr 0.00, ratio 0.00 -> 0.00
- `m17_00_stair_02_s` (map/m17/m17_0001.tpfbhd) corr 0.26, ratio 182.14 -> 8.31

## Albedo / spec-colour matches

| texture | archive | fix | lin ratio before -> after | sat diff | contrast | corr |
|---|---|---|---|---|---|---|
| m10_00_arch_01 | map/m10/m10_0000.tpfbhd | albedo-match | 0.69 -> 1.00 | +0.003 -> +0.002 | 0.72 -> 1.00 | 0.97 |
| m10_00_body_01 | map/m10/m10_0000.tpfbhd | albedo-match | 3.67 -> 1.01 | -0.015 -> -0.004 | 1.76 -> 1.01 | 0.98 |
| m10_00_dust_02 | map/m10/m10_0000.tpfbhd | albedo-match | 0.00 -> 0.00 | -0.334 -> -0.334 | 0.00 -> 0.00 | 0.00 |
| m10_00_rust | map/m10/m10_0000.tpfbhd | albedo-match | 1.95 -> 1.00 | -0.002 -> -0.000 | 1.42 -> 1.00 | 0.91 |
| m10_00_waterfall_01 | map/m10/m10_0000.tpfbhd | albedo-match | 1.89 -> 1.00 | +0.001 -> -0.002 | 1.31 -> 1.00 | 1.00 |
| m10_00_wheel_01 | map/m10/m10_0000.tpfbhd | albedo-match | 2.29 -> 1.01 | -0.004 -> -0.006 | 1.46 -> 1.00 | 1.00 |
| m10_00_wood_01 | map/m10/m10_0000.tpfbhd | albedo-match | 2.67 -> 1.01 | -0.004 -> -0.004 | 1.46 -> 1.02 | 0.98 |
| m13_N_tree_01 | map/m10/m10_0000.tpfbhd | albedo-match | 0.96 -> 1.00 | -0.002 -> -0.003 | 0.89 -> 1.00 | 0.98 |
| m13_N_tree_01hf | map/m10/m10_0000.tpfbhd | albedo-match | 0.97 -> 1.00 | -0.007 -> +0.001 | 0.86 -> 1.01 | 0.92 |
| m13_N_tree_04 | map/m10/m10_0000.tpfbhd | albedo-match | 0.98 -> 1.00 | -0.002 -> +0.001 | 0.92 -> 0.99 | 0.98 |
| m13_N_tree_05 | map/m10/m10_0000.tpfbhd | albedo-match | 0.95 -> 1.01 | -0.003 -> -0.019 | 0.90 -> 0.99 | 0.98 |
| m14_B_wall_00 | map/m10/m10_0000.tpfbhd | albedo-match | 0.58 -> 1.00 | +0.002 -> +0.002 | 0.79 -> 1.00 | 1.00 |
| m14_B_wall_01 | map/m10/m10_0000.tpfbhd | albedo-match | 0.58 -> 1.00 | +0.001 -> +0.000 | 0.79 -> 1.00 | 1.00 |
| m14_N_tree2 | map/m10/m10_0000.tpfbhd | albedo-match | 0.54 -> 1.00 | +0.001 -> -0.006 | 0.69 -> 1.00 | 0.96 |
| m14_N_tree_04 | map/m10/m10_0000.tpfbhd | albedo-match | 0.57 -> 1.00 | -0.001 -> -0.001 | 0.70 -> 1.00 | 0.97 |
| m10_arch_red | map/m10/m10_0001.tpfbhd | albedo-match | 1.28 -> 1.00 | -0.002 -> +0.004 | 1.06 -> 1.01 | 0.97 |
| m10_charcoal | map/m10/m10_0001.tpfbhd | albedo-match | 1.78 -> 1.00 | -0.001 -> +0.009 | 1.23 -> 0.97 | 0.96 |
| m10_decal_bone | map/m10/m10_0001.tpfbhd | albedo-match | 0.96 -> 1.01 | -0.089 -> -0.013 | 0.81 -> 0.98 | 0.96 |
| m10_decal_dish_a | map/m10/m10_0001.tpfbhd | albedo-match | 1.43 -> 1.00 | +0.009 -> +0.004 | 1.19 -> 1.01 | 0.98 |
| m10_floor_block_02_L | map/m10/m10_0001.tpfbhd | albedo-match | 1.01 -> 1.00 | -0.039 -> +0.011 | 0.86 -> 0.99 | 0.98 |
| m10_floor_block_03_L | map/m10/m10_0001.tpfbhd | albedo-match | 1.11 -> 1.00 | -0.049 -> -0.005 | 0.81 -> 0.94 | 0.98 |
| m10_floor_dust | map/m10/m10_0001.tpfbhd | albedo-match | 1.52 -> 1.00 | -0.005 -> -0.002 | 1.11 -> 1.00 | 0.98 |
| m10_grass_00_L | map/m10/m10_0001.tpfbhd | albedo-match | 0.97 -> 0.99 | -0.032 -> +0.015 | 1.39 -> 1.12 | 0.95 |
| m10_obj_bag | map/m10/m10_0002.tpfbhd | albedo-match | 1.80 -> 1.00 | -0.028 -> +0.001 | 1.25 -> 0.98 | 0.97 |
| m10_obj_barrel | map/m10/m10_0002.tpfbhd | albedo-match | 1.42 -> 1.00 | +0.037 -> +0.035 | 1.16 -> 0.99 | 1.00 |
| m10_obj_bone | map/m10/m10_0002.tpfbhd | albedo-match | 2.16 -> 1.00 | -0.001 -> +0.000 | 1.46 -> 1.00 | 0.95 |
| m10_obj_bone_rust | map/m10/m10_0002.tpfbhd | albedo-match | 2.02 -> 1.01 | +0.000 -> +0.002 | 1.36 -> 1.00 | 0.99 |
| m10_obj_box | map/m10/m10_0002.tpfbhd | albedo-match | 1.84 -> 1.01 | -0.005 -> -0.001 | 1.30 -> 0.96 | 0.96 |
| m10_obj_wood | map/m10/m10_0002.tpfbhd | albedo-match | 2.13 -> 1.00 | +0.043 -> -0.001 | 1.16 -> 1.01 | 0.79 |
| m10_pillar_sewer | map/m10/m10_0002.tpfbhd | albedo-match | 3.50 -> 1.01 | -0.005 -> -0.003 | 1.75 -> 1.00 | 0.96 |
| m10_roof_01_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.21 -> 1.01 | -0.074 -> +0.030 | 0.84 -> 1.00 | 0.97 |
| m10_roof_03_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.64 -> 1.01 | -0.033 -> +0.006 | 0.81 -> 1.02 | 0.97 |
| m10_roof_05_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.07 -> 1.00 | -0.125 -> -0.010 | 0.84 -> 0.98 | 0.99 |
| m10_stair_bridge_L | map/m10/m10_0003.tpfbhd | albedo-match | 0.94 -> 1.00 | +0.033 -> +0.011 | 1.04 -> 1.01 | 0.92 |
| m10_wall_building_01_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.35 -> 1.00 | -0.053 -> +0.025 | 0.85 -> 1.01 | 0.95 |
| m10_wall_building_02_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.46 -> 1.01 | -0.085 -> +0.015 | 0.85 -> 1.01 | 0.93 |
| m10_wall_building_04_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.26 -> 1.00 | -0.059 -> -0.004 | 0.85 -> 1.01 | 0.96 |
| m10_wall_building_05_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.46 -> 1.00 | -0.098 -> +0.001 | 0.86 -> 1.00 | 0.97 |
| m10_wall_building_06_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.26 -> 1.00 | -0.113 -> +0.021 | 0.82 -> 1.00 | 0.95 |
| m10_wall_building_09_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.19 -> 1.01 | -0.062 -> +0.017 | 0.87 -> 1.00 | 0.98 |
| m10_wall_dust | map/m10/m10_0003.tpfbhd | albedo-match | 1.26 -> 1.00 | +0.002 -> +0.003 | 1.06 -> 1.01 | 0.99 |
| m10_wall_neatly_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.08 -> 1.00 | -0.041 -> +0.006 | 0.84 -> 0.97 | 0.99 |
| m10_window_set_L | map/m10/m10_0003.tpfbhd | albedo-match | 0.89 -> 0.96 | -0.006 -> -0.003 | 0.90 -> 0.94 | 0.99 |
| m10_wood_passage_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.16 -> 1.00 | -0.040 -> +0.006 | 0.85 -> 0.99 | 0.99 |
| m14_B_wall_00_L | map/m10/m10_0003.tpfbhd | albedo-match | 1.12 -> 1.00 | -0.045 -> +0.002 | 0.87 -> 1.00 | 0.98 |
| m14_N_tree1 | map/m10/m10_0003.tpfbhd | albedo-match | 0.55 -> 1.00 | -0.012 -> +0.001 | 0.72 -> 1.00 | 0.99 |
| m14_N_tree2 | map/m10/m10_0003.tpfbhd | albedo-match | 0.53 -> 1.00 | -0.002 -> -0.005 | 0.66 -> 1.00 | 0.96 |
| m14_N_tree3 | map/m10/m10_0003.tpfbhd | albedo-match | 0.53 -> 0.97 | +0.104 -> -0.037 | 0.80 -> 0.97 | 0.77 |
| m14_N_tree_04 | map/m10/m10_0003.tpfbhd | albedo-match | 0.56 -> 1.00 | -0.001 -> -0.000 | 0.67 -> 1.00 | 0.97 |
| m16_floor_ground_01 | map/m10/m10_0003.tpfbhd | albedo-match | 2.70 -> 1.00 | -0.002 -> -0.001 | 1.53 -> 1.00 | 1.00 |
| m13_N_tree_01 | map/m10_01_00_00/m2601b0a10.tpf.dcx | albedo-match | 0.96 -> 1.00 | -0.002 -> -0.003 | 0.89 -> 1.00 | 0.98 |
| m11_bridge_Ivy | map/m11/m11_0000.tpfbhd | albedo-match | 1.05 -> 0.98 | -0.009 -> +0.005 | 1.04 -> 1.01 | 0.97 |
| m11_bush_01 | map/m11/m11_0000.tpfbhd | albedo-match | 0.94 -> 0.97 | -0.014 -> -0.011 | 0.96 -> 0.98 | 1.00 |
| m11_bush_01_bottom | map/m11/m11_0000.tpfbhd | albedo-match | 1.69 -> 1.00 | +0.004 -> +0.010 | 1.19 -> 0.99 | 0.99 |
| m11_bush_01_top | map/m11/m11_0000.tpfbhd | albedo-match | 1.09 -> 1.00 | +0.001 -> +0.005 | 1.03 -> 1.02 | 0.99 |
| m11_bush_02 | map/m11/m11_0000.tpfbhd | albedo-match | 0.95 -> 0.98 | -0.011 -> -0.007 | 0.96 -> 0.98 | 1.00 |
| m11_bush_02_bottom | map/m11/m11_0000.tpfbhd | albedo-match | 2.59 -> 1.01 | -0.074 -> -0.033 | 1.51 -> 0.99 | 0.94 |
| m11_bush_02_top | map/m11/m11_0000.tpfbhd | albedo-match | 1.38 -> 1.00 | -0.015 -> +0.002 | 1.15 -> 1.01 | 1.00 |
| m11_bush_03 | map/m11/m11_0000.tpfbhd | albedo-match | 0.92 -> 0.96 | -0.007 -> -0.005 | 0.95 -> 0.97 | 1.00 |
| m11_bush_03_bottom | map/m11/m11_0000.tpfbhd | albedo-match | 2.18 -> 0.99 | +0.006 -> +0.016 | 1.33 -> 0.97 | 0.99 |
| m11_bush_04 | map/m11/m11_0000.tpfbhd | albedo-match | 0.91 -> 0.95 | -0.001 -> +0.003 | 0.93 -> 0.96 | 0.99 |
| m11_bush_04_bottom | map/m11/m11_0000.tpfbhd | albedo-match | 1.43 -> 1.01 | +0.029 -> +0.036 | 1.14 -> 1.00 | 0.96 |
| m11_bush_04_top | map/m11/m11_0000.tpfbhd | albedo-match | 0.64 -> 0.99 | +0.049 -> +0.029 | 1.21 -> 0.99 | 0.99 |
| m11_bush_11 | map/m11/m11_0000.tpfbhd | albedo-match | 0.88 -> 0.92 | -0.015 -> -0.012 | 0.92 -> 0.93 | 1.00 |
| m12_00_leaf_02 | map/m11/m11_0000.tpfbhd | albedo-match | 4.47 -> 1.01 | -0.549 -> +0.065 | 0.73 -> 1.02 | 0.94 |
| m12_00_tree_05 | map/m11/m11_0000.tpfbhd | albedo-match | 20.24 -> 0.99 | -0.370 -> -0.024 | 0.51 -> 0.96 | 0.83 |
| m12_00_wood_01 | map/m11/m11_0000.tpfbhd | albedo-match | 5.29 -> 0.81 | -0.905 -> -0.485 | 0.79 -> 0.34 | 0.97 |
| m12_00_wood_02 | map/m11/m11_0000.tpfbhd | albedo-match | 4.98 -> 0.76 | -0.780 -> -0.339 | 0.88 -> 0.38 | 0.98 |
| m12_grass_20 | map/m11/m11_0000.tpfbhd | albedo-match | 2.53 -> 0.99 | -0.616 -> +0.005 | 0.67 -> 0.92 | 0.94 |
| m15_tree_04 | map/m11/m11_0000.tpfbhd | albedo-match | 14.10 -> 1.01 | -0.514 -> -0.019 | 0.70 -> 0.98 | 0.89 |
| m11_bush_12 | map/m11/m11_0001.tpfbhd | albedo-match | 0.92 -> 0.97 | -0.006 -> -0.002 | 0.95 -> 0.98 | 1.00 |
| m11_bush_13 | map/m11/m11_0001.tpfbhd | albedo-match | 0.91 -> 0.99 | -0.000 -> +0.005 | 0.95 -> 0.99 | 1.00 |
| m11_floor_ground_02 | map/m11/m11_0001.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.013 -> -0.015 | 0.87 -> 1.00 | 0.96 |
| m11_obj_snow | map/m11/m11_0002.tpfbhd | albedo-match | 0.75 -> 1.00 | -0.002 -> -0.002 | 1.09 -> 0.98 | 0.98 |
| m11_obj_stone | map/m11/m11_0002.tpfbhd | albedo-match | 1.18 -> 1.00 | -0.005 -> -0.001 | 1.03 -> 1.00 | 0.99 |
| m11_rubble | map/m11/m11_0002.tpfbhd | albedo-match | 1.33 -> 1.00 | -0.011 -> -0.003 | 1.39 -> 1.08 | 0.96 |
| m11_rust | map/m11/m11_0002.tpfbhd | albedo-match | 1.44 -> 1.00 | +0.004 -> -0.000 | 1.28 -> 0.99 | 0.83 |
| m11_section | map/m11/m11_0002.tpfbhd | albedo-match | 1.79 -> 1.00 | -0.001 -> -0.000 | 1.28 -> 1.00 | 0.98 |
| m11_snow | map/m11/m11_0002.tpfbhd | albedo-match | 0.79 -> 1.00 | +0.005 -> +0.002 | 493.13 -> 243.63 | 0.17 |
| m11_torch_holder | map/m11/m11_0003.tpfbhd | albedo-match | 1.62 -> 1.00 | +0.001 -> +0.002 | 1.24 -> 1.00 | 0.99 |
| m11_tree_01 | map/m11/m11_0003.tpfbhd | albedo-match | 0.95 -> 1.00 | +0.012 -> +0.007 | 0.83 -> 0.97 | 0.98 |
| m11_tree_02 | map/m11/m11_0003.tpfbhd | albedo-match | 1.88 -> 1.01 | +0.004 -> -0.003 | 1.45 -> 1.05 | 0.94 |
| m11_tree_03 | map/m11/m11_0003.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.007 -> +0.004 | 0.88 -> 0.98 | 0.99 |
| m11_tree_04 | map/m11/m11_0003.tpfbhd | albedo-match | 0.98 -> 1.00 | +0.000 -> +0.004 | 0.88 -> 1.00 | 0.98 |
| m10_01_wall_29 | map/m12/m12_0000.tpfbhd | albedo-match | 1.04 -> 1.00 | -0.071 -> -0.007 | 0.83 -> 1.00 | 0.98 |
| m10_handrail | map/m12/m12_0000.tpfbhd | albedo-match | 1.03 -> 1.00 | -0.056 -> -0.004 | 0.90 -> 1.01 | 0.97 |
| m10_roof_03 | map/m12/m12_0000.tpfbhd | albedo-match | 1.68 -> 1.01 | -0.014 -> +0.031 | 0.72 -> 0.96 | 0.97 |
| m10_stair | map/m12/m12_0000.tpfbhd | albedo-match | 1.21 -> 1.00 | -0.053 -> +0.014 | 0.79 -> 0.99 | 0.97 |
| m10_wall_building_01 | map/m12/m12_0000.tpfbhd | albedo-match | 1.21 -> 1.00 | -0.065 -> +0.006 | 0.77 -> 0.98 | 0.96 |
| m12_00_brick | map/m12/m12_0000.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.000 -> +0.002 | 0.91 -> 0.98 | 0.97 |
| m12_00_brickfloor_01 | map/m12/m12_0000.tpfbhd | albedo-match | 1.13 -> 1.00 | -0.085 -> -0.020 | 0.82 -> 1.03 | 0.90 |
| m12_00_cliff_02 | map/m12/m12_0000.tpfbhd | albedo-match | 1.01 -> 1.00 | -0.003 -> +0.000 | 0.94 -> 0.98 | 0.98 |
| m12_00_ground_01 | map/m12/m12_0000.tpfbhd | albedo-match | 0.99 -> 0.99 | -0.013 -> -0.008 | 0.95 -> 1.00 | 0.99 |
| m12_00_leaf_03 | map/m12/m12_0000.tpfbhd | albedo-match | 0.31 -> 0.99 | +0.012 -> +0.002 | 0.59 -> 0.99 | 1.00 |
| m12_dlc_B_pillar_01 | map/m12/m12_0000.tpfbhd | albedo-match | 0.87 -> 1.01 | +0.023 -> +0.052 | 0.78 -> 0.95 | 0.89 |
| m12_dlc_arch_01 | map/m12/m12_0000.tpfbhd | albedo-match | 0.92 -> 0.98 | +0.023 -> +0.019 | 0.94 -> 0.99 | 0.92 |
| m12_dlc_decal_dark_01 | map/m12/m12_0000.tpfbhd | albedo-match | 15.22 -> 0.81 | -0.111 -> -0.121 | 2.85 -> 0.74 | 0.98 |
| m12_dlc_floor_wood | map/m12/m12_0000.tpfbhd | albedo-match | 0.96 -> 1.00 | +0.000 -> -0.018 | 0.92 -> 0.99 | 0.97 |
| m12_dlc_flower_02 | map/m12/m12_0000.tpfbhd | albedo-match | 0.87 -> 1.00 | +0.011 -> +0.003 | 0.87 -> 0.98 | 0.98 |
| m12_dlc_grass_01 | map/m12/m12_0000.tpfbhd | albedo-match | 1.09 -> 1.00 | +0.001 -> -0.011 | 1.06 -> 1.01 | 0.96 |
| m12_dlc_grass_02 | map/m12/m12_0000.tpfbhd | albedo-match | 1.65 -> 0.97 | -0.200 -> -0.021 | 1.24 -> 0.97 | 0.95 |
| m12_dlc_ground_04 | map/m12/m12_0000.tpfbhd | albedo-match | 0.98 -> 1.00 | -0.001 -> +0.006 | 0.87 -> 1.00 | 0.96 |
| m12_dlc_handrail_02 | map/m12/m12_0000.tpfbhd | albedo-match | 0.93 -> 1.01 | +0.019 -> -0.007 | 1.00 -> 0.98 | 0.95 |
| m12_00_wall_30 | map/m12/m12_0001.tpfbhd | albedo-match | 0.92 -> 1.01 | -0.016 -> +0.005 | 0.80 -> 1.01 | 0.90 |
| m12_00_wood_01 | map/m12/m12_0001.tpfbhd | albedo-match | 0.51 -> 0.95 | -0.026 -> -0.010 | 0.66 -> 0.87 | 0.98 |
| m12_00_wood_03 | map/m12/m12_0001.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.004 -> +0.001 | 0.91 -> 1.01 | 0.98 |
| m12_B_Stairs_00 | map/m12/m12_0001.tpfbhd | albedo-match | 1.14 -> 1.00 | -0.076 -> -0.005 | 0.83 -> 1.00 | 0.99 |
| m12_dlc_m15_tree_04 | map/m12/m12_0001.tpfbhd | albedo-match | 1.33 -> 0.99 | +0.026 -> +0.016 | 1.27 -> 0.99 | 0.95 |
| m12_dlc_obj_chain | map/m12/m12_0002.tpfbhd | albedo-match | 0.92 -> 0.98 | +0.001 -> +0.003 | 0.97 -> 1.00 | 0.99 |
| m12_dlc_obj_fur | map/m12/m12_0002.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.013 -> -0.010 | 0.88 -> 1.00 | 0.96 |
| m12_dlc_obj_statue_c5320_02 | map/m12/m12_0002.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.000 -> -0.003 | 0.91 -> 1.01 | 0.95 |
| m12_dlc_roof_01 | map/m12/m12_0002.tpfbhd | albedo-match | 1.05 -> 1.01 | +0.002 -> -0.010 | 0.90 -> 1.01 | 0.89 |
| m12_dlc_roof_02 | map/m12/m12_0002.tpfbhd | albedo-match | 0.91 -> 0.99 | +0.031 -> +0.011 | 0.90 -> 1.01 | 0.88 |
| m12_dlc_rust | map/m12/m12_0002.tpfbhd | albedo-match | 1.00 -> 1.00 | +0.003 -> +0.002 | 0.93 -> 0.98 | 0.85 |
| m12_grass_05 | map/m12/m12_0002.tpfbhd | albedo-match | 0.57 -> 0.99 | -0.025 -> +0.005 | 0.80 -> 1.04 | 0.95 |
| m12_dlc_wall_01 | map/m12/m12_0003.tpfbhd | albedo-match | 0.93 -> 0.98 | +0.047 -> +0.056 | 0.95 -> 0.98 | 0.99 |
| m12_dlc_wall_02 | map/m12/m12_0003.tpfbhd | albedo-match | 0.92 -> 0.99 | +0.010 -> +0.024 | 0.93 -> 0.98 | 0.98 |
| m12_dlc_wall_03 | map/m12/m12_0003.tpfbhd | albedo-match | 0.91 -> 0.99 | +0.016 -> +0.028 | 0.93 -> 1.01 | 0.97 |
| m12_dlc_wall_arena_01 | map/m12/m12_0003.tpfbhd | albedo-match | 0.93 -> 1.00 | +0.009 -> -0.001 | 0.90 -> 0.99 | 0.98 |
| m12_dlc_wall_arena_02 | map/m12/m12_0003.tpfbhd | albedo-match | 0.94 -> 1.01 | +0.006 -> -0.006 | 0.89 -> 0.99 | 0.98 |
| m12_dlc_wall_arena_07 | map/m12/m12_0003.tpfbhd | albedo-match | 0.95 -> 1.00 | +0.018 -> -0.001 | 1.03 -> 0.99 | 0.98 |
| m12_dlc_wall_arena_09 | map/m12/m12_0003.tpfbhd | albedo-match | 0.92 -> 1.00 | +0.024 -> -0.007 | 0.98 -> 0.96 | 0.96 |
| m12_dlc_wall_arena_10 | map/m12/m12_0003.tpfbhd | albedo-match | 0.94 -> 1.01 | +0.016 -> +0.002 | 1.04 -> 1.02 | 0.93 |
| m12_dlc_wall_relief_01 | map/m12/m12_0003.tpfbhd | albedo-match | 0.94 -> 0.99 | +0.022 -> +0.023 | 0.98 -> 1.01 | 0.98 |
| m12_dlc_wall_relief_03 | map/m12/m12_0003.tpfbhd | albedo-match | 0.97 -> 0.97 | +0.073 -> +0.073 | 0.98 -> 0.98 | 1.00 |
| m12_dlc_wood_01 | map/m12/m12_0003.tpfbhd | albedo-match | 0.87 -> 0.98 | +0.022 -> +0.028 | 0.97 -> 1.00 | 0.91 |
| m12_dlc_wood_02 | map/m12/m12_0003.tpfbhd | albedo-match | 0.87 -> 0.96 | +0.022 -> +0.020 | 0.95 -> 1.01 | 0.92 |
| m12_dlc_wood_04 | map/m12/m12_0003.tpfbhd | albedo-match | 0.97 -> 0.98 | +0.022 -> +0.022 | 0.99 -> 0.99 | 0.98 |
| m12_dlc_B_pillar_01 | map/m12/m12dlc_0000.tpfbhd | albedo-match | 0.88 -> 1.00 | +0.021 -> +0.041 | 0.81 -> 0.95 | 0.90 |
| m12_dlc_B_wll_00 | map/m12/m12dlc_0000.tpfbhd | albedo-match | 0.91 -> 1.01 | +0.026 -> -0.008 | 0.96 -> 1.00 | 0.97 |
| m12_dlc_arch_01 | map/m12/m12dlc_0000.tpfbhd | albedo-match | 0.93 -> 0.98 | +0.022 -> +0.009 | 0.95 -> 0.99 | 0.93 |
| m12_dlc_floor_wood | map/m12/m12dlc_0000.tpfbhd | albedo-match | 0.97 -> 0.99 | -0.000 -> -0.005 | 0.95 -> 0.99 | 0.97 |
| m12_dlc_ground_04 | map/m12/m12dlc_0000.tpfbhd | albedo-match | 0.98 -> 1.00 | -0.001 -> -0.001 | 0.91 -> 0.99 | 0.96 |
| m12_dlc_handrail_02 | map/m12/m12dlc_0000.tpfbhd | albedo-match | 0.94 -> 1.01 | +0.021 -> -0.000 | 1.03 -> 1.00 | 0.96 |
| m13_BG_forest_01 | map/m13/m13_0000.tpfbhd | albedo-match | 1.93 -> 1.00 | +0.003 -> +0.000 | 1.36 -> 1.01 | 1.00 |
| m13_BG_forest_02 | map/m13/m13_0000.tpfbhd | albedo-match | 1.38 -> 1.00 | -0.000 -> +0.001 | 1.16 -> 1.01 | 0.99 |
| m13_B_floor_01 | map/m13/m13_0000.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.015 -> +0.000 | 0.90 -> 1.00 | 0.99 |
| m13_B_wall_52 | map/m13/m13_0000.tpfbhd | albedo-match | 1.04 -> 1.00 | -0.003 -> -0.001 | 1.18 -> 1.01 | 0.89 |
| m13_c2900 | map/m13/m13_0000.tpfbhd | albedo-match | 0.98 -> 1.00 | +0.065 -> +0.046 | 0.99 -> 1.00 | 1.00 |
| m13_decal_dish | map/m13/m13_0000.tpfbhd | albedo-match | 0.95 -> 1.00 | +0.009 -> +0.002 | 0.91 -> 1.01 | 0.97 |
| m13_hang_01 | map/m13/m13_0000.tpfbhd | albedo-match | 1.06 -> 1.00 | -0.012 -> -0.004 | 1.03 -> 0.99 | 0.97 |
| m13_N_floor_10 | map/m13/m13_0001.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.019 -> -0.005 | 0.93 -> 1.00 | 0.99 |
| m13_N_floor_13 | map/m13/m13_0001.tpfbhd | albedo-match | 1.08 -> 1.00 | -0.002 -> -0.001 | 1.02 -> 1.01 | 1.00 |
| m13_mush_01 | map/m13/m13_0001.tpfbhd | albedo-match | 1.00 -> 1.00 | -0.002 -> +0.002 | 0.93 -> 1.01 | 0.98 |
| m13_N_floor_14 | map/m13/m13_0002.tpfbhd | albedo-match | 0.94 -> 1.00 | +0.012 -> +0.000 | 1.15 -> 1.01 | 0.96 |
| m13_N_insect_00 | map/m13/m13_0002.tpfbhd | albedo-match | 2.42 -> 0.87 | -0.005 -> -0.006 | 1.54 -> 0.97 | 0.97 |
| m13_N_tree_00 | map/m13/m13_0002.tpfbhd | albedo-match | 1.64 -> 1.00 | +0.001 -> +0.001 | 1.24 -> 1.00 | 1.00 |
| m13_N_tree_01 | map/m13/m13_0002.tpfbhd | albedo-match | 1.13 -> 1.00 | +0.003 -> +0.001 | 1.06 -> 1.00 | 1.00 |
| m13_N_tree_02 | map/m13/m13_0002.tpfbhd | albedo-match | 1.39 -> 1.00 | -0.001 -> +0.000 | 1.16 -> 1.00 | 1.00 |
| m13_N_tree_03 | map/m13/m13_0002.tpfbhd | albedo-match | 1.37 -> 1.01 | +0.000 -> +0.001 | 1.11 -> 1.01 | 0.99 |
| m13_N_tree_04 | map/m13/m13_0002.tpfbhd | albedo-match | 1.28 -> 1.00 | +0.001 -> +0.001 | 1.12 -> 1.00 | 1.00 |
| m13_N_tree_05 | map/m13/m13_0002.tpfbhd | albedo-match | 1.43 -> 1.00 | -0.004 -> -0.001 | 1.12 -> 1.00 | 0.99 |
| m13_N_tree_55 | map/m13/m13_0002.tpfbhd | albedo-match | 0.96 -> 1.00 | -0.002 -> +0.001 | 0.88 -> 0.99 | 0.98 |
| m13_N_tree_56 | map/m13/m13_0002.tpfbhd | albedo-match | 0.88 -> 1.00 | +0.011 -> +0.001 | 0.97 -> 1.01 | 0.99 |
| m13_N_wall_00 | map/m13/m13_0002.tpfbhd | albedo-match | 1.66 -> 1.00 | -0.004 -> -0.001 | 1.12 -> 0.99 | 0.98 |
| m13_N_wall_02 | map/m13/m13_0002.tpfbhd | albedo-match | 1.40 -> 1.00 | -0.004 -> -0.000 | 1.07 -> 0.99 | 0.98 |
| m13_N_wall_06 | map/m13/m13_0002.tpfbhd | albedo-match | 1.29 -> 1.00 | +0.001 -> +0.001 | 1.12 -> 1.00 | 1.00 |
| m13_N_wall_07 | map/m13/m13_0002.tpfbhd | albedo-match | 1.42 -> 1.00 | +0.001 -> +0.001 | 1.15 -> 1.00 | 0.99 |
| m13_N_wall_10 | map/m13/m13_0002.tpfbhd | albedo-match | 1.36 -> 1.00 | +0.002 -> +0.002 | 1.10 -> 1.00 | 0.99 |
| m13_N_wall_12 | map/m13/m13_0002.tpfbhd | albedo-match | 0.79 -> 1.00 | +0.002 -> -0.001 | 0.88 -> 1.00 | 0.99 |
| m13_N_wall_13 | map/m13/m13_0002.tpfbhd | albedo-match | 0.92 -> 1.00 | +0.028 -> +0.000 | 1.27 -> 0.99 | 0.98 |
| m13_N_wall_14 | map/m13/m13_0002.tpfbhd | albedo-match | 2.08 -> 0.99 | -0.062 -> +0.001 | 1.03 -> 1.00 | 1.00 |
| m13_N_wall_16 | map/m13/m13_0002.tpfbhd | albedo-match | 0.96 -> 1.00 | -0.006 -> -0.016 | 0.85 -> 1.00 | 0.98 |
| m13_N_wall_50 | map/m13/m13_0002.tpfbhd | albedo-match | 1.57 -> 1.01 | -0.000 -> -0.001 | 1.24 -> 1.00 | 0.99 |
| m13_N_wall_51 | map/m13/m13_0002.tpfbhd | albedo-match | 1.36 -> 1.01 | +0.001 -> +0.001 | 1.14 -> 1.00 | 0.99 |
| m13_N_wall_52 | map/m13/m13_0002.tpfbhd | albedo-match | 1.43 -> 1.01 | +0.001 -> +0.000 | 1.18 -> 1.01 | 0.99 |
| m13_N_wall_53 | map/m13/m13_0002.tpfbhd | albedo-match | 1.60 -> 1.01 | -0.001 -> -0.000 | 1.23 -> 1.00 | 0.99 |
| m13_N_wall_72 | map/m13/m13_0002.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.021 -> -0.008 | 0.94 -> 0.99 | 0.99 |
| m13_obj_00 | map/m13/m13_0002.tpfbhd | spec-colour-match | 1.25 -> 1.00 | -0.002 -> +0.009 | 1.02 -> 1.00 | 0.99 |
| m13_obj_bone_00 | map/m13/m13_0002.tpfbhd | albedo-match | 0.93 -> 1.00 | -0.000 -> -0.002 | 0.93 -> 1.00 | 0.98 |
| m13_obj_bone_01 | map/m13/m13_0003.tpfbhd | albedo-match | 1.20 -> 1.00 | +0.000 -> -0.001 | 1.09 -> 1.01 | 0.99 |
| m13_obj_bone_02 | map/m13/m13_0003.tpfbhd | albedo-match | 1.38 -> 1.00 | +0.002 -> +0.001 | 1.16 -> 1.00 | 0.96 |
| m13_obj_bone_03 | map/m13/m13_0003.tpfbhd | albedo-match | 1.35 -> 1.01 | +0.010 -> +0.097 | 0.97 -> 1.00 | 0.99 |
| m13_obj_bone_cloth_BD | map/m13/m13_0003.tpfbhd | albedo-match | 1.43 -> 1.01 | -0.012 -> +0.060 | 0.92 -> 1.04 | 0.97 |
| m13_obj_bone_cloth_BD02 | map/m13/m13_0003.tpfbhd | albedo-match | 1.40 -> 1.01 | -0.021 -> +0.118 | 0.95 -> 1.01 | 0.96 |
| m13_obj_bone_cloth_BD03 | map/m13/m13_0003.tpfbhd | albedo-match | 1.36 -> 1.01 | -0.017 -> +0.068 | 0.97 -> 1.00 | 0.98 |
| m13_obj_bone_cloth_LG | map/m13/m13_0003.tpfbhd | albedo-match | 2.16 -> 0.98 | +0.079 -> +0.050 | 1.41 -> 0.99 | 1.00 |
| m13_obj_bone_cloth_LG02 | map/m13/m13_0003.tpfbhd | albedo-match | 1.32 -> 1.01 | -0.009 -> +0.093 | 0.96 -> 1.00 | 0.98 |
| m13_obj_bone_cloth_LG03 | map/m13/m13_0003.tpfbhd | albedo-match | 1.46 -> 1.01 | -0.011 -> +0.059 | 1.00 -> 0.99 | 0.98 |
| m13_obj_bonfire | map/m13/m13_0003.tpfbhd | albedo-match | 2.12 -> 1.00 | -0.007 -> +0.000 | 1.30 -> 1.00 | 0.99 |
| m13_obj_bonfire_02 | map/m13/m13_0003.tpfbhd | albedo-match | 1.47 -> 1.00 | -0.008 -> +0.000 | 1.17 -> 1.01 | 0.98 |
| m13_obj_door | map/m13/m13_0003.tpfbhd | albedo-match | 1.29 -> 1.00 | +0.001 -> -0.001 | 1.11 -> 1.00 | 1.00 |
| m13_obj_lantern | map/m13/m13_0003.tpfbhd | albedo-match | 1.62 -> 1.00 | -0.058 -> -0.001 | 1.00 -> 1.02 | 0.90 |
| m13_obj_pillar | map/m13/m13_0003.tpfbhd | albedo-match | 1.61 -> 1.00 | -0.007 -> +0.000 | 1.18 -> 1.00 | 0.98 |
| m13_obj_rope | map/m13/m13_0003.tpfbhd | albedo-match | 1.48 -> 1.01 | -0.021 -> +0.011 | 0.80 -> 0.91 | 0.94 |
| m13_obj_tableware | map/m13/m13_0003.tpfbhd | albedo-match | 1.04 -> 1.00 | -0.012 -> +0.000 | 0.95 -> 1.01 | 0.95 |
| m13_pot_01 | map/m13/m13_0003.tpfbhd | albedo-match | 1.71 -> 1.00 | -0.004 -> -0.000 | 1.29 -> 0.99 | 0.98 |
| m13_pot_02 | map/m13/m13_0003.tpfbhd | albedo-match | 1.62 -> 1.00 | -0.003 -> -0.001 | 1.25 -> 1.01 | 0.97 |
| m13_pot_03 | map/m13/m13_0003.tpfbhd | albedo-match | 1.56 -> 1.00 | +0.002 -> -0.000 | 1.21 -> 1.01 | 0.99 |
| m13_rope_ladder | map/m13/m13_0003.tpfbhd | albedo-match | 1.34 -> 1.00 | -0.012 -> -0.007 | 1.12 -> 1.01 | 0.98 |
| m13_saw_01 | map/m13/m13_0003.tpfbhd | albedo-match | 2.13 -> 1.01 | -0.039 -> -0.007 | 1.46 -> 1.00 | 0.93 |
| m13_tile_01 | map/m13/m13_0003.tpfbhd | albedo-match | 1.60 -> 1.00 | -0.003 -> -0.001 | 1.22 -> 1.01 | 0.99 |
| m13_tile_02 | map/m13/m13_0003.tpfbhd | albedo-match | 1.50 -> 1.00 | +0.001 -> -0.001 | 1.18 -> 0.99 | 0.99 |
| m13_wood_01 | map/m13/m13_0003.tpfbhd | albedo-match | 1.40 -> 1.00 | +0.003 -> +0.000 | 1.09 -> 0.99 | 0.98 |
| m13_wood_02 | map/m13/m13_0003.tpfbhd | albedo-match | 1.37 -> 1.00 | +0.000 -> +0.001 | 1.14 -> 1.00 | 0.99 |
| m14_B_stair | map/m13/m13_0003.tpfbhd | albedo-match | 0.71 -> 1.01 | +0.028 -> -0.004 | 0.77 -> 0.97 | 0.74 |
| m14_B_wall_10 | map/m13/m13_0003.tpfbhd | albedo-match | 0.62 -> 0.91 | -0.129 -> +0.010 | 0.68 -> 0.81 | 0.12 |
| m14_B_wall_11 | map/m13/m13_0003.tpfbhd | albedo-match | 1.55 -> 1.00 | -0.083 -> +0.011 | 1.11 -> 1.01 | 0.85 |
| m14_B_wall_12 | map/m13/m13_0003.tpfbhd | albedo-match | 0.86 -> 1.00 | -0.236 -> -0.006 | 0.89 -> 1.03 | 0.76 |
| m14_B_wall_22 | map/m13/m13_0003.tpfbhd | albedo-match | 0.76 -> 1.00 | -0.182 -> +0.003 | 0.88 -> 0.99 | 0.82 |
| m14_N_ground_05 | map/m13/m13_0003.tpfbhd | albedo-match | 0.72 -> 1.02 | -0.038 -> -0.018 | 0.57 -> 0.93 | 0.00 |
| m14_N_lava_01 | map/m13/m13_0003.tpfbhd | albedo-match | 1.31 -> 0.99 | +0.384 -> +0.116 | 0.89 -> 1.01 | 0.98 |
| m14_N_wall_10 | map/m13/m13_0003.tpfbhd | albedo-match | 1.06 -> 1.00 | -0.013 -> -0.021 | 1.14 -> 1.02 | 0.85 |
| m99_mim_tree | map/m13/m13_0003.tpfbhd | albedo-match | 1.40 -> 1.00 | -0.009 -> +0.000 | 1.13 -> 1.00 | 0.99 |
| m13_N_floor_00 | map/m13/m13_9999.tpf.dcx | albedo-match | 0.95 -> 0.99 | -0.024 -> +0.002 | 0.87 -> 1.00 | 0.94 |
| m13_N_wall_71 | map/m13/m13_9999.tpf.dcx | albedo-match | 42.14 -> 0.87 | -0.106 -> +0.039 | 1.02 -> 0.93 | -0.94 |
| m10_B_wall_arch_00 | map/m14/m14_0000.tpfbhd | albedo-match | 0.98 -> 1.00 | -0.001 -> -0.004 | 0.96 -> 1.00 | 0.98 |
| m10_B_wall_arch_01 | map/m14/m14_0000.tpfbhd | albedo-match | 0.97 -> 1.00 | -0.001 -> -0.013 | 0.92 -> 1.00 | 0.97 |
| m14_B_pilla_51 | map/m14/m14_0000.tpfbhd | albedo-match | 0.96 -> 1.00 | +0.002 -> -0.009 | 0.92 -> 0.99 | 0.99 |
| m14_B_pilla_70 | map/m14/m14_0000.tpfbhd | albedo-match | 0.96 -> 1.01 | +0.001 -> -0.005 | 0.90 -> 0.99 | 0.98 |
| m14_B_rust_50 | map/m14/m14_0000.tpfbhd | albedo-match | 0.98 -> 1.01 | -0.001 -> -0.002 | 0.86 -> 1.01 | 0.85 |
| m14_B_stair | map/m14/m14_0000.tpfbhd | albedo-match | 0.71 -> 1.01 | +0.028 -> -0.004 | 0.77 -> 0.97 | 0.74 |
| m14_B_wall_00 | map/m14/m14_0000.tpfbhd | albedo-match | 0.98 -> 1.01 | -0.002 -> -0.001 | 0.92 -> 0.99 | 0.98 |
| m14_B_wall_03 | map/m14/m14_0000.tpfbhd | albedo-match | 0.82 -> 1.00 | +0.168 -> -0.004 | 1.46 -> 1.02 | 0.84 |
| m14_B_wall_05 | map/m14/m14_0000.tpfbhd | albedo-match | 0.97 -> 1.00 | -0.010 -> -0.020 | 0.92 -> 0.99 | 0.99 |
| m14_B_wall_06 | map/m14/m14_0000.tpfbhd | albedo-match | 0.98 -> 1.01 | -0.002 -> -0.001 | 0.92 -> 0.99 | 0.98 |
| m14_B_wall_07 | map/m14/m14_0000.tpfbhd | albedo-match | 0.98 -> 1.01 | -0.002 -> -0.001 | 0.92 -> 0.99 | 0.98 |
| m14_B_wall_08 | map/m14/m14_0000.tpfbhd | albedo-match | 0.82 -> 1.00 | +0.168 -> -0.004 | 1.46 -> 1.02 | 0.84 |
| m14_B_wall_10 | map/m14/m14_0000.tpfbhd | albedo-match | 0.62 -> 0.91 | -0.129 -> +0.010 | 0.68 -> 0.81 | 0.12 |
| m14_B_wall_11 | map/m14/m14_0000.tpfbhd | albedo-match | 1.55 -> 1.00 | -0.083 -> +0.011 | 1.11 -> 1.01 | 0.85 |
| m14_B_wall_12 | map/m14/m14_0000.tpfbhd | albedo-match | 0.86 -> 1.00 | -0.236 -> -0.006 | 0.89 -> 1.03 | 0.76 |
| m14_B_wall_13 | map/m14/m14_0000.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.007 -> -0.000 | 0.85 -> 0.99 | 0.96 |
| m14_B_wall_15 | map/m14/m14_0001.tpfbhd | albedo-match | 0.95 -> 1.00 | +0.010 -> -0.011 | 0.95 -> 1.00 | 0.97 |
| m14_B_wall_16 | map/m14/m14_0001.tpfbhd | albedo-match | 0.97 -> 1.01 | -0.003 -> -0.007 | 0.87 -> 1.01 | 0.95 |
| m14_B_wall_21 | map/m14/m14_0001.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.001 -> -0.000 | 0.83 -> 0.99 | 0.97 |
| m14_B_wall_22 | map/m14/m14_0001.tpfbhd | albedo-match | 0.90 -> 1.00 | -0.018 -> -0.001 | 0.77 -> 0.99 | 0.87 |
| m14_B_wall_51 | map/m14/m14_0001.tpfbhd | albedo-match | 0.97 -> 1.01 | -0.005 -> -0.028 | 0.90 -> 0.98 | 0.96 |
| m14_B_wall_53 | map/m14/m14_0001.tpfbhd | albedo-match | 0.96 -> 1.01 | -0.012 -> -0.001 | 0.92 -> 0.99 | 0.98 |
| m14_B_wall_56 | map/m14/m14_0001.tpfbhd | albedo-match | 0.95 -> 1.00 | -0.010 -> +0.004 | 0.90 -> 0.99 | 0.98 |
| m14_B_wall_57 | map/m14/m14_0001.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.014 -> -0.007 | 0.89 -> 1.00 | 0.97 |
| m14_B_wall_58 | map/m14/m14_0001.tpfbhd | albedo-match | 0.96 -> 1.00 | -0.007 -> +0.003 | 0.87 -> 0.99 | 0.98 |
| m14_B_wall_70 | map/m14/m14_0001.tpfbhd | albedo-match | 0.94 -> 1.00 | +0.006 -> +0.001 | 0.90 -> 1.00 | 0.93 |
| m14_B_wall_71 | map/m14/m14_0001.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.008 -> +0.001 | 0.74 -> 0.99 | 0.86 |
| m14_egg | map/m14/m14_0001.tpfbhd | albedo-match | 0.99 -> 1.00 | +0.004 -> +0.005 | 0.92 -> 1.00 | 0.99 |
| m14_N_grass_01 | map/m14/m14_0003.tpfbhd | albedo-match | 0.68 -> 1.00 | -0.012 -> -0.000 | 1.18 -> 1.00 | 0.93 |
| m14_N_grass_03 | map/m14/m14_0003.tpfbhd | albedo-match | 0.64 -> 1.00 | -0.464 -> +0.003 | 0.95 -> 1.06 | 0.94 |
| m14_N_ground_00 | map/m14/m14_0003.tpfbhd | albedo-match | 0.96 -> 0.99 | +0.000 -> -0.011 | 0.92 -> 1.00 | 0.98 |
| m14_N_ground_01 | map/m14/m14_0003.tpfbhd | albedo-match | 0.98 -> 0.98 | +0.004 -> -0.000 | 0.98 -> 0.99 | 0.98 |
| m14_N_ground_02 | map/m14/m14_0003.tpfbhd | albedo-match | 0.98 -> 1.01 | +0.003 -> -0.005 | 0.93 -> 1.00 | 0.99 |
| m14_N_ground_03 | map/m14/m14_0003.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.006 -> +0.001 | 0.90 -> 1.01 | 0.99 |
| m14_N_ground_05 | map/m14/m14_0003.tpfbhd | albedo-match | 0.72 -> 1.02 | -0.038 -> -0.018 | 0.57 -> 0.93 | 0.00 |
| m14_N_lava_01 | map/m14/m14_0003.tpfbhd | albedo-match | 1.31 -> 0.99 | +0.384 -> +0.116 | 0.89 -> 1.01 | 0.98 |
| m14_N_lava_03 | map/m14/m14_0003.tpfbhd | albedo-match | 0.95 -> 0.99 | +0.037 -> -0.008 | 1.03 -> 1.00 | 1.00 |
| m14_N_tree1 | map/m14/m14_0003.tpfbhd | albedo-match | 0.95 -> 1.00 | -0.011 -> -0.039 | 0.92 -> 1.00 | 0.99 |
| m14_N_tree2 | map/m14/m14_0003.tpfbhd | albedo-match | 0.91 -> 1.00 | -0.001 -> -0.008 | 0.85 -> 1.01 | 0.96 |
| m14_N_tree3 | map/m14/m14_0003.tpfbhd | albedo-match | 0.93 -> 0.94 | +0.114 -> -0.028 | 1.02 -> 0.97 | 0.77 |
| m14_N_tree_04 | map/m14/m14_0003.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.005 -> +0.001 | 0.90 -> 1.01 | 0.98 |
| m14_N_tree_05 | map/m14/m14_0003.tpfbhd | albedo-match | 0.98 -> 1.00 | -0.005 -> -0.000 | 0.93 -> 1.00 | 0.97 |
| m14_N_tree_06 | map/m14/m14_0003.tpfbhd | albedo-match | 0.97 -> 0.99 | +0.001 -> -0.004 | 0.92 -> 0.99 | 0.99 |
| m14_N_tree_07 | map/m14/m14_0003.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.005 -> +0.001 | 0.90 -> 1.01 | 0.98 |
| m14_N_tree_10 | map/m14/m14_0003.tpfbhd | albedo-match | 0.90 -> 1.00 | -0.002 -> -0.032 | 0.82 -> 0.97 | 0.96 |
| m14_N_wall_10 | map/m14/m14_0003.tpfbhd | albedo-match | 1.06 -> 1.00 | -0.013 -> -0.021 | 1.14 -> 1.02 | 0.85 |
| m14_N_wall_14 | map/m14/m14_0003.tpfbhd | albedo-match | 0.85 -> 1.01 | +0.029 -> +0.041 | 0.88 -> 0.98 | 0.93 |
| m14_N_wall_14_lav | map/m14/m14_0003.tpfbhd | albedo-match | 0.91 -> 1.00 | +0.002 -> +0.024 | 0.76 -> 0.99 | 0.88 |
| m10_roof_01 | map/m15/m15_0000.tpfbhd | albedo-match | 2.03 -> 1.00 | -0.001 -> +0.003 | 1.35 -> 1.01 | 1.00 |
| m15_arch_02 | map/m15/m15_0000.tpfbhd | albedo-match | 1.99 -> 1.00 | -0.001 -> -0.000 | 1.37 -> 0.99 | 0.99 |
| m15_arch_04 | map/m15/m15_0000.tpfbhd | albedo-match | 0.84 -> 1.00 | +0.020 -> -0.000 | 1.15 -> 1.00 | 1.00 |
| m15_bg_bourg_01 | map/m15/m15_0000.tpfbhd | albedo-match | 0.92 -> 1.00 | -0.009 -> +0.009 | 0.86 -> 0.99 | 0.98 |
| m15_bg_bourg_02 | map/m15/m15_0000.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.013 -> +0.005 | 0.88 -> 1.00 | 0.97 |
| m15_bg_town | map/m15/m15_0000.tpfbhd | albedo-match | 2.47 -> 1.01 | -0.028 -> -0.017 | 1.49 -> 1.02 | 0.99 |
| m15_blood_01 | map/m15/m15_0000.tpfbhd | albedo-match | 5.34 -> 0.96 | +0.267 -> -0.045 | 0.98 -> 0.96 | 0.12 |
| m15_bronze | map/m15/m15_0000.tpfbhd | albedo-match | 2.05 -> 1.01 | -0.002 -> -0.001 | 1.44 -> 0.98 | 0.95 |
| m15_bush_01 | map/m15/m15_0000.tpfbhd | albedo-match | 2.08 -> 0.68 | -0.103 -> -0.038 | 0.79 -> 0.48 | 0.89 |
| m15_bush_02 | map/m15/m15_0000.tpfbhd | albedo-match | 1.64 -> 0.81 | -0.058 -> -0.032 | 0.87 -> 0.63 | 0.91 |
| m15_chapel_buttress_roof | map/m15/m15_0000.tpfbhd | albedo-match | 2.49 -> 1.01 | +0.001 -> +0.004 | 1.47 -> 0.99 | 0.99 |
| m15_chapel_buttress_roof2 | map/m15/m15_0000.tpfbhd | albedo-match | 2.30 -> 0.99 | +0.022 -> +0.023 | 1.39 -> 0.95 | 0.99 |
| m15_chapel_catwalk | map/m15/m15_0000.tpfbhd | albedo-match | 0.77 -> 1.00 | +0.022 -> +0.000 | 1.23 -> 1.01 | 0.96 |
| m15_chapel_glass_01 | map/m15/m15_0000.tpfbhd | albedo-match | 1.62 -> 0.99 | +0.005 -> +0.002 | 1.24 -> 1.02 | 0.99 |
| m15_chapel_relief_01 | map/m15/m15_0000.tpfbhd | albedo-match | 1.28 -> 1.00 | -0.001 -> -0.001 | 1.05 -> 0.99 | 1.00 |
| m15_chapel_relief_02 | map/m15/m15_0000.tpfbhd | albedo-match | 0.86 -> 1.00 | +0.013 -> -0.000 | 1.06 -> 1.02 | 0.98 |
| m15_chapel_relief_04 | map/m15/m15_0000.tpfbhd | albedo-match | 1.26 -> 1.00 | -0.000 -> +0.000 | 1.10 -> 1.01 | 1.00 |
| m15_chapel_relief_a | map/m15/m15_0000.tpfbhd | albedo-match | 0.86 -> 1.00 | +0.011 -> +0.001 | 1.06 -> 1.01 | 0.99 |
| m15_chapel_relief_b | map/m15/m15_0000.tpfbhd | albedo-match | 1.57 -> 1.01 | -0.017 -> +0.002 | 1.04 -> 1.02 | 0.99 |
| m15_chapel_wall_02 | map/m15/m15_0000.tpfbhd | albedo-match | 0.92 -> 1.01 | +0.009 -> +0.000 | 1.07 -> 1.00 | 1.00 |
| m15_debris_02 | map/m15/m15_0000.tpfbhd | albedo-match | 1.30 -> 1.00 | +0.001 -> +0.000 | 1.03 -> 0.96 | 0.94 |
| m15_decal_leaking | map/m15/m15_0000.tpfbhd | albedo-match | 1.74 -> 1.00 | +0.004 -> +0.003 | 2.22 -> 1.14 | 0.99 |
| m15_distant_view_02 | map/m15/m15_0000.tpfbhd | albedo-match | 0.73 -> 1.00 | +0.015 -> +0.008 | 1.03 -> 1.11 | 0.86 |
| m15_distant_view_04 | map/m15/m15_0000.tpfbhd | albedo-match | 1.16 -> 1.00 | -0.005 -> -0.000 | 1.01 -> 1.01 | 0.99 |
| m15_distant_view_05 | map/m15/m15_0000.tpfbhd | albedo-match | 0.93 -> 1.01 | +0.007 -> +0.002 | 0.99 -> 1.00 | 0.99 |
| m15_distant_view_07 | map/m15/m15_0000.tpfbhd | albedo-match | 0.73 -> 1.00 | +0.027 -> -0.001 | 1.25 -> 1.03 | 0.99 |
| m15_distant_view_09 | map/m15/m15_0000.tpfbhd | albedo-match | 0.76 -> 1.00 | +0.028 -> -0.000 | 1.16 -> 1.02 | 0.98 |
| m15_distant_view_10 | map/m15/m15_0000.tpfbhd | albedo-match | 0.89 -> 1.00 | +0.010 -> +0.003 | 1.13 -> 1.04 | 0.92 |
| m15_distant_view_11 | map/m15/m15_0000.tpfbhd | albedo-match | 0.86 -> 1.00 | +0.011 -> -0.002 | 1.13 -> 1.04 | 0.97 |
| m15_distant_view_12 | map/m15/m15_0000.tpfbhd | albedo-match | 0.74 -> 1.00 | +0.033 -> -0.000 | 1.10 -> 1.00 | 0.98 |
| m15_distant_view_14 | map/m15/m15_0000.tpfbhd | albedo-match | 1.15 -> 1.00 | -0.002 -> +0.000 | 1.00 -> 1.01 | 0.98 |
| m15_distant_view_16 | map/m15/m15_0000.tpfbhd | albedo-match | 0.88 -> 1.00 | +0.016 -> +0.001 | 1.01 -> 0.98 | 0.99 |
| m15_distant_view_17 | map/m15/m15_0000.tpfbhd | albedo-match | 0.74 -> 1.00 | +0.034 -> -0.000 | 1.14 -> 1.00 | 0.98 |
| m15_distant_view_21 | map/m15/m15_0000.tpfbhd | albedo-match | 0.76 -> 1.00 | +0.028 -> +0.000 | 1.12 -> 1.00 | 0.99 |
| m15_distant_view_22 | map/m15/m15_0001.tpfbhd | albedo-match | 0.79 -> 1.00 | +0.025 -> -0.000 | 1.13 -> 1.00 | 0.99 |
| m15_door_01 | map/m15/m15_0001.tpfbhd | albedo-match | 1.41 -> 1.00 | -0.000 -> +0.001 | 1.15 -> 1.01 | 1.00 |
| m15_dust_01 | map/m15/m15_0001.tpfbhd | albedo-match | 1.05 -> 1.01 | -0.005 -> -0.000 | 0.99 -> 0.98 | 0.96 |
| m15_dust_sand | map/m15/m15_0001.tpfbhd | albedo-match | 0.83 -> 1.01 | +0.034 -> +0.001 | 1.10 -> 1.01 | 0.97 |
| m15_edge_01 | map/m15/m15_0001.tpfbhd | albedo-match | 3.00 -> 1.01 | -0.000 -> -0.002 | 1.67 -> 1.01 | 1.00 |
| m15_engine_01 | map/m15/m15_0001.tpfbhd | albedo-match | 3.17 -> 1.01 | -0.003 -> -0.002 | 1.80 -> 1.07 | 0.98 |
| m15_fence_01 | map/m15/m15_0001.tpfbhd | albedo-match | 2.28 -> 1.00 | +0.006 -> +0.006 | 1.45 -> 1.02 | 0.95 |
| m15_floor_block | map/m15/m15_0001.tpfbhd | albedo-match | 1.08 -> 1.00 | -0.000 -> -0.001 | 0.99 -> 1.00 | 1.00 |
| m15_floor_ground_02 | map/m15/m15_0001.tpfbhd | albedo-match | 1.20 -> 1.00 | -0.001 -> +0.001 | 1.03 -> 1.01 | 0.99 |
| m15_floor_stone_06 | map/m15/m15_0001.tpfbhd | albedo-match | 0.87 -> 1.00 | +0.025 -> +0.000 | 1.09 -> 1.00 | 1.00 |
| m15_floor_stone_07 | map/m15/m15_0001.tpfbhd | albedo-match | 1.91 -> 1.00 | +0.005 -> +0.004 | 1.26 -> 1.00 | 0.99 |
| m15_floor_stone_08 | map/m15/m15_0001.tpfbhd | albedo-match | 0.84 -> 1.00 | +0.032 -> +0.000 | 1.12 -> 1.01 | 0.99 |
| m15_floor_stone_section | map/m15/m15_0001.tpfbhd | albedo-match | 1.62 -> 1.00 | +0.000 -> +0.000 | 1.24 -> 1.00 | 1.00 |
| m15_furniture_bed_01 | map/m15/m15_0001.tpfbhd | albedo-match | 1.29 -> 1.00 | +0.005 -> +0.000 | 1.13 -> 1.00 | 1.00 |
| m15_furniture_bed_02 | map/m15/m15_0001.tpfbhd | albedo-match | 1.73 -> 1.00 | +0.001 -> -0.000 | 1.29 -> 1.00 | 1.00 |
| m15_furniture_box | map/m15/m15_0001.tpfbhd | albedo-match | 1.40 -> 1.00 | -0.011 -> -0.012 | 1.14 -> 1.01 | 0.97 |
| m15_furniture_chandelier | map/m15/m15_0001.tpfbhd | albedo-match | 2.48 -> 0.62 | +0.300 -> +0.163 | 0.81 -> 0.44 | 0.83 |
| m15_furniture_chest | map/m15/m15_0001.tpfbhd | albedo-match | 1.10 -> 1.00 | -0.069 -> -0.015 | 0.91 -> 0.98 | 0.96 |
| m15_furniture_fireplace | map/m15/m15_0001.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.014 -> -0.001 | 0.86 -> 1.00 | 1.00 |
| m15_furniture_tapestry_02 | map/m15/m15_0001.tpfbhd | albedo-match | 1.29 -> 1.00 | -0.003 -> +0.012 | 1.00 -> 0.99 | 0.97 |
| m15_furniture_window | map/m15/m15_0001.tpfbhd | albedo-match | 0.83 -> 0.99 | -0.002 -> +0.004 | 0.84 -> 0.99 | 0.96 |
| m15_gate | map/m15/m15_0001.tpfbhd | albedo-match | 2.49 -> 1.00 | -0.001 -> -0.003 | 1.49 -> 1.00 | 1.00 |
| m15_gate_01 | map/m15/m15_0001.tpfbhd | albedo-match | 1.04 -> 1.00 | -0.047 -> +0.001 | 0.80 -> 0.99 | 0.99 |
| m15_goro_passage_section | map/m15/m15_0001.tpfbhd | albedo-match | 1.21 -> 1.00 | +0.001 -> +0.000 | 1.07 -> 1.01 | 1.00 |
| m15_goro_section | map/m15/m15_0001.tpfbhd | albedo-match | 2.22 -> 0.89 | -0.019 -> +0.001 | 1.23 -> 0.84 | 0.67 |
| m15_handrail | map/m15/m15_0001.tpfbhd | albedo-match | 1.96 -> 1.01 | -0.002 -> -0.001 | 1.37 -> 1.01 | 0.99 |
| m15_handrail_01 | map/m15/m15_0001.tpfbhd | albedo-match | 0.86 -> 1.00 | +0.003 -> -0.002 | 1.20 -> 1.00 | 1.00 |
| m15_handrail_2 | map/m15/m15_0001.tpfbhd | albedo-match | 1.41 -> 1.00 | -0.000 -> -0.000 | 1.16 -> 1.00 | 1.00 |
| m15_handrail_relief_01 | map/m15/m15_0001.tpfbhd | albedo-match | 1.09 -> 1.01 | +0.004 -> +0.002 | 1.57 -> 1.09 | 0.91 |
| m15_handrail_relief_03 | map/m15/m15_0001.tpfbhd | albedo-match | 1.17 -> 1.01 | +0.001 -> +0.000 | 1.52 -> 1.07 | 0.91 |
| m15_mausoleum_Knight_relief | map/m15/m15_0001.tpfbhd | albedo-match | 1.20 -> 1.00 | -0.000 -> +0.001 | 1.07 -> 1.00 | 1.00 |
| m15_mausoleum_arch_01 | map/m15/m15_0001.tpfbhd | albedo-match | 0.80 -> 1.00 | +0.046 -> +0.001 | 1.13 -> 0.98 | 0.98 |
| m15_mausoleum_arch_02 | map/m15/m15_0001.tpfbhd | albedo-match | 0.79 -> 1.00 | +0.063 -> -0.000 | 1.12 -> 0.99 | 0.99 |
| m15_mausoleum_carpet | map/m15/m15_0001.tpfbhd | albedo-match | 1.12 -> 1.00 | -0.005 -> -0.000 | 1.04 -> 1.00 | 1.00 |
| m15_mausoleum_floor_01 | map/m15/m15_0001.tpfbhd | albedo-match | 0.91 -> 1.00 | +0.018 -> +0.000 | 1.17 -> 1.05 | 1.00 |
| m15_mausoleum_floor_02 | map/m15/m15_0001.tpfbhd | albedo-match | 0.75 -> 1.00 | +0.031 -> -0.000 | 1.20 -> 0.98 | 0.99 |
| m15_mausoleum_floor_03 | map/m15/m15_0001.tpfbhd | albedo-match | 1.28 -> 1.00 | -0.000 -> +0.001 | 1.09 -> 1.01 | 0.99 |
| m15_mausoleum_relief_02 | map/m15/m15_0001.tpfbhd | albedo-match | 1.05 -> 1.00 | +0.021 -> +0.005 | 1.02 -> 1.01 | 0.99 |
| m15_mausoleum_window | map/m15/m15_0001.tpfbhd | albedo-match | 0.99 -> 0.95 | -0.253 -> -0.040 | 0.78 -> 0.98 | 0.99 |
| m15_obj_chain_01 | map/m15/m15_0002.tpfbhd | albedo-match | 4.23 -> 1.01 | -0.002 -> -0.001 | 1.92 -> 1.02 | 0.99 |
| m15_obj_rust | map/m15/m15_0002.tpfbhd | albedo-match | 1.91 -> 1.00 | +0.004 -> -0.002 | 1.50 -> 1.03 | 0.87 |
| m15_obj_statue_02 | map/m15/m15_0002.tpfbhd | albedo-match | 0.84 -> 1.00 | +0.023 -> -0.000 | 1.05 -> 0.98 | 0.99 |
| m15_obj_statue_c2360_01 | map/m15/m15_0002.tpfbhd | albedo-match | 0.88 -> 1.00 | +0.036 -> -0.001 | 1.22 -> 1.23 | 0.91 |
| m15_obj_statue_c2360_02 | map/m15/m15_0002.tpfbhd | albedo-match | 0.87 -> 1.00 | +0.036 -> -0.000 | 1.23 -> 1.00 | 1.00 |
| m15_obj_statue_c5270_01 | map/m15/m15_0002.tpfbhd | albedo-match | 0.81 -> 1.00 | +0.047 -> +0.000 | 1.30 -> 1.00 | 0.97 |
| m15_obj_statue_c5270_02 | map/m15/m15_0002.tpfbhd | albedo-match | 0.85 -> 1.00 | +0.035 -> +0.000 | 1.25 -> 1.00 | 1.00 |
| m15_obj_statue_c5270_03 | map/m15/m15_0002.tpfbhd | albedo-match | 1.55 -> 1.00 | -0.056 -> +0.004 | 0.94 -> 1.11 | 0.78 |
| m15_obj_statue_c5270_04 | map/m15/m15_0002.tpfbhd | albedo-match | 0.82 -> 1.00 | +0.051 -> -0.000 | 1.46 -> 1.01 | 0.95 |
| m15_obj_statue_king_01 | map/m15/m15_0002.tpfbhd | albedo-match | 1.05 -> 1.00 | +0.018 -> +0.018 | 1.01 -> 0.99 | 1.00 |
| m15_obj_statue_king_03 | map/m15/m15_0002.tpfbhd | albedo-match | 1.22 -> 1.00 | +0.001 -> -0.000 | 1.07 -> 1.00 | 0.99 |
| m15_obj_statue_king_04 | map/m15/m15_0002.tpfbhd | albedo-match | 0.90 -> 1.01 | +0.023 -> -0.000 | 1.12 -> 0.99 | 0.94 |
| m15_obj_statue_queen_01 | map/m15/m15_0002.tpfbhd | albedo-match | 0.46 -> 0.99 | +0.022 -> +0.007 | 0.69 -> 1.35 | 0.60 |
| m15_obj_statue_queen_02 | map/m15/m15_0002.tpfbhd | albedo-match | 0.50 -> 1.01 | +0.028 -> +0.000 | 1.03 -> 1.00 | 0.99 |
| m15_obj_statue_queen_03 | map/m15/m15_0002.tpfbhd | albedo-match | 0.61 -> 1.00 | +0.047 -> -0.000 | 1.32 -> 0.99 | 0.90 |
| m15_pendulum_frame_01 | map/m15/m15_0002.tpfbhd | albedo-match | 1.72 -> 1.00 | -0.048 -> -0.012 | 1.30 -> 1.08 | 0.97 |
| m15_queen_curtain_01 | map/m15/m15_0002.tpfbhd | albedo-match | 1.64 -> 1.00 | -0.016 -> -0.003 | 1.21 -> 0.98 | 1.00 |
| m15_queen_curtain_02 | map/m15/m15_0002.tpfbhd | albedo-match | 0.81 -> 1.00 | +0.111 -> -0.000 | 1.18 -> 1.00 | 1.00 |
| m15_queen_floor_01 | map/m15/m15_0002.tpfbhd | albedo-match | 1.81 -> 1.00 | -0.003 -> +0.001 | 1.26 -> 1.02 | 0.99 |
| m15_queen_floor_02 | map/m15/m15_0002.tpfbhd | albedo-match | 1.81 -> 1.00 | -0.023 -> -0.006 | 1.18 -> 0.97 | 0.98 |
| m15_queen_floor_03 | map/m15/m15_0002.tpfbhd | albedo-match | 1.89 -> 0.99 | -0.039 -> -0.001 | 0.95 -> 0.97 | 0.65 |
| m15_queen_floor_04 | map/m15/m15_0002.tpfbhd | albedo-match | 1.09 -> 1.00 | -0.034 -> -0.001 | 0.95 -> 1.08 | 0.98 |
| m15_queen_floor_05 | map/m15/m15_0002.tpfbhd | albedo-match | 3.52 -> 1.00 | +0.006 -> +0.003 | 1.72 -> 1.03 | 0.98 |
| m15_queen_floor_06 | map/m15/m15_0002.tpfbhd | albedo-match | 1.38 -> 1.00 | +0.005 -> +0.006 | 1.21 -> 1.02 | 0.89 |
| m15_queen_relief_05 | map/m15/m15_0002.tpfbhd | albedo-match | 1.77 -> 1.00 | -0.002 -> -0.001 | 1.28 -> 1.02 | 0.95 |
| m15_queen_relief_06 | map/m15/m15_0002.tpfbhd | albedo-match | 1.47 -> 1.00 | -0.004 -> -0.001 | 1.17 -> 1.00 | 1.00 |
| m15_queen_relief_07 | map/m15/m15_0002.tpfbhd | albedo-match | 1.60 -> 1.00 | +0.001 -> -0.000 | 1.16 -> 0.99 | 0.97 |
| m15_queen_relief_08 | map/m15/m15_0002.tpfbhd | albedo-match | 2.01 -> 1.00 | -0.003 -> -0.001 | 1.37 -> 1.02 | 1.00 |
| m15_queen_sofa | map/m15/m15_0002.tpfbhd | albedo-match | 0.86 -> 1.00 | +0.003 -> -0.001 | 1.49 -> 1.01 | 0.98 |
| m15_queen_wall_01 | map/m15/m15_0002.tpfbhd | albedo-match | 1.66 -> 1.00 | -0.002 -> +0.000 | 1.25 -> 1.00 | 1.00 |
| m15_reserve_wall_01 | map/m15/m15_0002.tpfbhd | albedo-match | 0.89 -> 1.00 | +0.015 -> -0.001 | 1.10 -> 0.97 | 0.99 |
| m15_roof_01 | map/m15/m15_0002.tpfbhd | albedo-match | 1.07 -> 1.00 | +0.186 -> +0.117 | 0.92 -> 1.02 | 0.65 |
| m15_room_carpet02 | map/m15/m15_0002.tpfbhd | albedo-match | 1.17 -> 1.00 | +0.004 -> +0.003 | 1.06 -> 1.01 | 1.00 |
| m15_room_floor_02 | map/m15/m15_0002.tpfbhd | albedo-match | 1.46 -> 1.00 | +0.002 -> +0.001 | 1.17 -> 1.01 | 1.00 |
| m15_room_floor_03 | map/m15/m15_0002.tpfbhd | albedo-match | 1.35 -> 1.00 | +0.004 -> +0.001 | 1.12 -> 1.01 | 1.00 |
| m15_room_wall_01 | map/m15/m15_0002.tpfbhd | albedo-match | 1.38 -> 1.00 | -0.000 -> -0.001 | 1.14 -> 1.00 | 1.00 |
| m15_room_wall_02 | map/m15/m15_0002.tpfbhd | albedo-match | 1.42 -> 1.00 | +0.000 -> +0.000 | 1.16 -> 1.00 | 1.00 |
| m15_sky_night | map/m15/m15_0002.tpfbhd | albedo-match | 1.16 -> 1.00 | -0.002 -> -0.001 | 1.07 -> 1.00 | 1.00 |
| m15_stair | map/m15/m15_0002.tpfbhd | albedo-match | 2.21 -> 1.01 | -0.019 -> +0.001 | 1.38 -> 1.04 | 0.90 |
| m15_stair_02 | map/m15/m15_0002.tpfbhd | albedo-match | 0.23 -> 1.01 | +0.255 -> +0.007 | 2023.96 -> 1026.51 | 0.00 |
| m15_stair_2_01 | map/m15/m15_0002.tpfbhd | albedo-match | 0.74 -> 1.01 | +0.021 -> -0.000 | 0.98 -> 1.00 | 1.00 |
| m15_stair_bridge | map/m15/m15_0002.tpfbhd | albedo-match | 1.18 -> 1.00 | -0.002 -> -0.001 | 1.06 -> 1.00 | 1.00 |
| m15_stair_section | map/m15/m15_0002.tpfbhd | albedo-match | 2.00 -> 1.01 | +0.001 -> -0.000 | 1.35 -> 1.00 | 1.00 |
| m15_stone_02 | map/m15/m15_0002.tpfbhd | albedo-match | 1.12 -> 0.99 | -0.004 -> +0.005 | 0.99 -> 1.00 | 0.98 |
| m15_tree_01_L | map/m15/m15_0002.tpfbhd | albedo-match | 1.00 -> 1.00 | -0.043 -> -0.042 | 0.98 -> 0.98 | 0.98 |
| m15_tree_02_L | map/m15/m15_0002.tpfbhd | albedo-match | 1.00 -> 1.00 | -0.028 -> -0.011 | 0.98 -> 0.98 | 0.98 |
| m15_wall_arch_01 | map/m15/m15_0003.tpfbhd | albedo-match | 0.85 -> 1.00 | +0.016 -> +0.000 | 1.09 -> 1.01 | 0.99 |
| m15_wall_block_01 | map/m15/m15_0003.tpfbhd | albedo-match | 1.15 -> 1.00 | +0.000 -> +0.000 | 1.06 -> 1.00 | 1.00 |
| m15_wall_building_01 | map/m15/m15_0003.tpfbhd | albedo-match | 1.29 -> 1.00 | -0.001 -> +0.001 | 1.11 -> 1.00 | 1.00 |
| m15_wall_building_02 | map/m15/m15_0003.tpfbhd | albedo-match | 2.03 -> 1.00 | +0.001 -> -0.001 | 1.37 -> 1.00 | 1.00 |
| m15_wall_building_09 | map/m15/m15_0003.tpfbhd | albedo-match | 1.22 -> 1.01 | -0.001 -> -0.000 | 1.07 -> 1.00 | 1.00 |
| m15_wall_edge_01 | map/m15/m15_0003.tpfbhd | albedo-match | 2.53 -> 1.01 | -0.004 -> +0.001 | 1.51 -> 1.00 | 1.00 |
| m15_wall_leaf_01 | map/m15/m15_0003.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.041 -> -0.021 | 0.87 -> 0.99 | 0.97 |
| m15_wall_leaf_02 | map/m15/m15_0003.tpfbhd | albedo-match | 0.95 -> 1.00 | -0.038 -> -0.026 | 0.93 -> 1.01 | 0.95 |
| m15_wall_relief_01 | map/m15/m15_0003.tpfbhd | albedo-match | 0.78 -> 1.00 | +0.030 -> +0.001 | 1.08 -> 0.98 | 0.99 |
| m15_wall_relief_02 | map/m15/m15_0003.tpfbhd | albedo-match | 0.88 -> 1.00 | +0.015 -> -0.000 | 1.08 -> 1.00 | 1.00 |
| m15_wall_relief_a_01 | map/m15/m15_0003.tpfbhd | albedo-match | 0.83 -> 1.00 | +0.033 -> -0.000 | 1.17 -> 1.00 | 0.99 |
| m15_wall_relief_a_02 | map/m15/m15_0003.tpfbhd | albedo-match | 0.92 -> 1.00 | +0.007 -> +0.002 | 0.97 -> 1.00 | 0.98 |
| m15_wall_relief_a_04 | map/m15/m15_0003.tpfbhd | albedo-match | 1.28 -> 1.00 | -0.001 -> +0.000 | 1.09 -> 1.00 | 1.00 |
| m15_wall_roomwall_01 | map/m15/m15_0003.tpfbhd | albedo-match | 0.83 -> 1.00 | +0.029 -> +0.001 | 1.23 -> 1.00 | 0.99 |
| m15_wall_roomwall_04 | map/m15/m15_0003.tpfbhd | albedo-match | 0.83 -> 1.00 | +0.022 -> +0.001 | 1.22 -> 1.02 | 0.97 |
| m15_wall_roomwall_06 | map/m15/m15_0003.tpfbhd | albedo-match | 0.94 -> 1.00 | +0.008 -> -0.002 | 1.01 -> 1.00 | 0.99 |
| m15_wall_roomwall_07 | map/m15/m15_0003.tpfbhd | albedo-match | 0.88 -> 1.00 | +0.033 -> -0.000 | 1.21 -> 1.00 | 1.00 |
| m15_wall_roomwall_09 | map/m15/m15_0003.tpfbhd | albedo-match | 0.92 -> 1.00 | +0.011 -> +0.000 | 1.08 -> 1.01 | 1.00 |
| m15_wall_roomwall_10 | map/m15/m15_0003.tpfbhd | albedo-match | 0.84 -> 1.00 | +0.021 -> -0.000 | 1.15 -> 1.00 | 1.00 |
| m15_wall_roomwall_11 | map/m15/m15_0003.tpfbhd | albedo-match | 1.71 -> 1.00 | +0.001 -> -0.001 | 1.22 -> 1.00 | 0.99 |
| m15_wall_roomwall_12 | map/m15/m15_0003.tpfbhd | albedo-match | 1.33 -> 1.01 | +0.001 -> +0.000 | 1.09 -> 1.00 | 0.99 |
| m15_wall_roomwall_13 | map/m15/m15_0003.tpfbhd | albedo-match | 0.89 -> 1.00 | +0.011 -> +0.000 | 1.11 -> 0.99 | 0.94 |
| m15_wall_roomwall_14 | map/m15/m15_0003.tpfbhd | albedo-match | 0.87 -> 1.00 | +0.018 -> +0.001 | 1.03 -> 0.99 | 0.98 |
| m15_wall_roomwall_16 | map/m15/m15_0003.tpfbhd | albedo-match | 0.79 -> 1.00 | +0.018 -> -0.000 | 1.24 -> 0.97 | 0.93 |
| m15_wall_stone_09 | map/m15/m15_0003.tpfbhd | albedo-match | 0.93 -> 1.00 | +0.012 -> +0.000 | 1.07 -> 1.01 | 1.00 |
| m15_wall_white_ditch2 | map/m15/m15_0003.tpfbhd | albedo-match | 0.85 -> 1.00 | +0.014 -> -0.000 | 1.06 -> 1.00 | 1.00 |
| m15_wall_window_01 | map/m15/m15_0003.tpfbhd | albedo-match | 0.82 -> 1.01 | +0.015 -> -0.001 | 1.01 -> 1.00 | 0.98 |
| m15_wall_window_09 | map/m15/m15_0003.tpfbhd | albedo-match | 1.15 -> 1.00 | -0.003 -> -0.001 | 1.04 -> 1.00 | 1.00 |
| m15_wall_wood_01 | map/m15/m15_0003.tpfbhd | albedo-match | 1.99 -> 1.00 | +0.003 -> -0.002 | 1.33 -> 1.00 | 0.99 |
| m15_window_glass_01 | map/m15/m15_0003.tpfbhd | albedo-match | 0.95 -> 1.00 | -0.074 -> +0.004 | 0.78 -> 1.02 | 1.00 |
| m15_window_glass_02 | map/m15/m15_0003.tpfbhd | albedo-match | 1.02 -> 1.01 | -0.191 -> -0.081 | 0.77 -> 0.98 | 0.99 |
| m15_window_relief_02 | map/m15/m15_0003.tpfbhd | albedo-match | 0.83 -> 1.00 | +0.019 -> +0.001 | 1.19 -> 1.01 | 0.98 |
| m15_wood_01 | map/m15/m15_0003.tpfbhd | albedo-match | 1.49 -> 1.00 | +0.004 -> +0.002 | 1.19 -> 1.02 | 0.96 |
| o5010 | map/m15/m15_0003.tpfbhd | albedo-match | 1.85 -> 1.00 | -0.004 -> -0.001 | 1.34 -> 1.00 | 0.99 |
| m15_obj_statue_01 | map/m15/m15_9999.tpf.dcx | albedo-match | 1.43 -> 1.00 | -0.148 -> -0.007 | 0.91 -> 0.99 | 0.99 |
| m16_bone | map/m16/m16_0000.tpfbhd | spec-colour-match | 1.40 -> 1.00 | -0.001 -> +0.000 | 1.14 -> 1.00 | 1.00 |
| m16_dead_bodies | map/m16/m16_0000.tpfbhd | albedo-match | 1.46 -> 1.00 | -0.000 -> -0.002 | 1.16 -> 1.00 | 1.00 |
| m16_decal_bone | map/m16/m16_0000.tpfbhd | albedo-match | 0.93 -> 1.00 | -0.003 -> -0.004 | 0.93 -> 1.00 | 0.98 |
| m16_floor_ground_01 | map/m16/m16_0001.tpfbhd | albedo-match | 1.93 -> 1.00 | -0.001 -> -0.000 | 1.32 -> 1.00 | 1.00 |
| m16_o0500_BD_M_body_M | map/m16/m16_0002.tpfbhd | albedo-match | 1.53 -> 1.00 | -0.002 -> -0.001 | 1.18 -> 1.01 | 0.99 |
| m16_o0500_FC_M_face_M | map/m16/m16_0002.tpfbhd | albedo-match | 1.52 -> 1.00 | +0.000 -> -0.002 | 1.16 -> 0.98 | 0.98 |
| m16_obj_skull | map/m16/m16_0002.tpfbhd | spec-colour-match | 1.50 -> 0.99 | +0.043 -> +0.035 | 1.19 -> 0.98 | 0.99 |
| m16_obj_wood | map/m16/m16_0002.tpfbhd | albedo-match | 2.02 -> 1.01 | -0.001 -> +0.001 | 1.33 -> 1.00 | 0.99 |
| m16_rope | map/m16/m16_0002.tpfbhd | albedo-match | 1.50 -> 1.00 | -0.002 -> -0.001 | 1.15 -> 1.01 | 0.99 |
| m16_torch_holder | map/m16/m16_0003.tpfbhd | albedo-match | 1.60 -> 1.00 | -0.003 -> +0.001 | 1.23 -> 1.00 | 0.99 |
| m16_wall_01 | map/m16/m16_0003.tpfbhd | albedo-match | 1.57 -> 1.00 | -0.003 -> +0.002 | 1.20 -> 1.00 | 1.00 |
| m16_wall_edge | map/m16/m16_0003.tpfbhd | albedo-match | 1.73 -> 1.00 | -0.004 -> -0.002 | 1.25 -> 1.00 | 1.00 |
| m17_00_book_04 | map/m17/m17_0000.tpfbhd | albedo-match | 0.96 -> 0.99 | -0.021 -> -0.004 | 0.79 -> 0.98 | 1.00 |
| m17_00_crystaltree_02 | map/m17/m17_0000.tpfbhd | albedo-match | 0.88 -> 0.98 | -0.016 -> -0.002 | 0.82 -> 0.86 | 0.98 |
| m17_00_floor_03_s | map/m17/m17_0000.tpfbhd | spec-colour-match | 15.06 -> 0.69 | -0.236 -> -0.234 | 1.57 -> 0.41 | 0.82 |
| m17_00_ground_10 | map/m17/m17_0001.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.005 -> -0.002 | 0.94 -> 1.00 | 0.99 |
| m17_00_ground_11 | map/m17/m17_0001.tpfbhd | albedo-match | 1.00 -> 1.00 | +0.006 -> +0.002 | 0.96 -> 1.00 | 0.99 |
| m17_00_handrail_gold_01 | map/m17/m17_0001.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.001 -> +0.008 | 0.86 -> 0.95 | 0.94 |
| m17_00_pillar_02 | map/m17/m17_0001.tpfbhd | albedo-match | 0.98 -> 1.00 | -0.007 -> +0.007 | 0.83 -> 0.96 | 0.98 |
| m17_00_rust_01 | map/m17/m17_0001.tpfbhd | albedo-match | 1.02 -> 1.00 | -0.001 -> +0.002 | 1.07 -> 1.01 | 0.88 |
| m17_00_stair_02_s | map/m17/m17_0001.tpfbhd | spec-colour-match | 182.14 -> 8.31 | +0.417 -> +0.412 | 20.20 -> 4.87 | 0.26 |
| m17_00_tree_02 | map/m17/m17_0002.tpfbhd | albedo-match | 1.01 -> 1.00 | -0.031 -> -0.002 | 1.02 -> 1.02 | 1.00 |
| m17_00_wall_01 | map/m17/m17_0002.tpfbhd | albedo-match | 0.99 -> 1.00 | -0.003 -> +0.003 | 0.93 -> 1.01 | 0.98 |
| m17_00_wood_02 | map/m17/m17_0002.tpfbhd | albedo-match | 0.94 -> 1.00 | -0.004 -> -0.007 | 0.88 -> 0.99 | 0.98 |
| m17_00_wood_04 | map/m17/m17_0002.tpfbhd | albedo-match | 0.98 -> 1.00 | +0.001 -> -0.005 | 0.94 -> 0.98 | 0.97 |
| m17_chapel_floor_02 | map/m17/m17_0002.tpfbhd | albedo-match | 0.54 -> 1.00 | -0.008 -> +0.000 | 0.62 -> 1.00 | 0.98 |
| m17_chapel_floor_02_s | map/m17/m17_0002.tpfbhd | spec-colour-match | 2.58 -> 1.00 | -0.023 -> +0.015 | 0.41 -> 0.76 | 0.77 |
| m17_chapel_relief_b | map/m17/m17_0002.tpfbhd | albedo-match | 1.01 -> 1.00 | -0.016 -> +0.001 | 0.84 -> 1.02 | 0.99 |
| m17_roof_01 | map/m17/m17_0003.tpfbhd | albedo-match | 1.60 -> 1.01 | -0.040 -> +0.026 | 0.68 -> 0.95 | 0.98 |
| m17_stair_2_01 | map/m17/m17_0003.tpfbhd | albedo-match | 0.66 -> 1.00 | -0.011 -> +0.002 | 0.72 -> 1.01 | 1.00 |
| m17_wall_relief_02 | map/m17/m17_0003.tpfbhd | albedo-match | 0.65 -> 1.00 | +0.022 -> +0.000 | 0.81 -> 1.01 | 0.99 |
| m17_wall_relief_03 | map/m17/m17_0003.tpfbhd | albedo-match | 0.55 -> 1.01 | +0.080 -> -0.004 | 0.80 -> 1.01 | 1.00 |
| m17_wall_white_ditch | map/m17/m17_0003.tpfbhd | albedo-match | 0.96 -> 1.00 | -0.018 -> +0.004 | 0.81 -> 1.01 | 0.99 |
| m17_wall_white_ditch3 | map/m17/m17_0003.tpfbhd | albedo-match | 0.95 -> 1.00 | -0.009 -> -0.002 | 0.82 -> 0.99 | 1.00 |
| m13_N_floor_00 | map/m18/m18_0000.tpfbhd | albedo-match | 1.27 -> 1.00 | +0.007 -> -0.004 | 1.18 -> 1.00 | 0.96 |
| m13_N_wall_01 | map/m18/m18_0000.tpfbhd | albedo-match | 1.88 -> 1.00 | -0.002 -> -0.001 | 1.52 -> 1.02 | 0.94 |
| m13_N_wall_12 | map/m18/m18_0000.tpfbhd | albedo-match | 1.66 -> 1.01 | +0.001 -> -0.001 | 1.34 -> 1.00 | 0.95 |
| m13_N_wall_13 | map/m18/m18_0000.tpfbhd | albedo-match | 1.35 -> 1.00 | +0.002 -> +0.000 | 1.23 -> 1.00 | 0.96 |
| m13_N_wall_14 | map/m18/m18_0000.tpfbhd | albedo-match | 2.08 -> 0.99 | -0.062 -> +0.001 | 1.03 -> 1.00 | 1.00 |
| m13_N_wall_70 | map/m18/m18_0000.tpfbhd | albedo-match | 2.94 -> 1.00 | -0.049 -> -0.002 | 0.90 -> 0.95 | 0.96 |
| m14_B_pilla_70 | map/m18/m18_0000.tpfbhd | albedo-match | 0.96 -> 1.01 | +0.001 -> -0.005 | 0.90 -> 0.99 | 0.98 |
| m14_B_stair | map/m18/m18_0000.tpfbhd | albedo-match | 0.71 -> 1.01 | +0.028 -> -0.004 | 0.77 -> 0.97 | 0.74 |
| m14_B_wall_22 | map/m18/m18_0000.tpfbhd | albedo-match | 1.84 -> 1.00 | -0.055 -> +0.000 | 1.09 -> 1.01 | 0.95 |
| m14_B_wall_52 | map/m18/m18_0000.tpfbhd | albedo-match | 1.35 -> 1.01 | -0.027 -> -0.006 | 0.98 -> 0.99 | 1.00 |
| m14_B_wall_70 | map/m18/m18_0000.tpfbhd | albedo-match | 1.46 -> 1.00 | -0.034 -> -0.001 | 1.03 -> 0.98 | 0.95 |
| m14_B_wall_71 | map/m18/m18_0000.tpfbhd | albedo-match | 1.15 -> 1.00 | -0.037 -> +0.000 | 0.92 -> 0.99 | 0.94 |
| m14_N_floor_18 | map/m18/m18_0000.tpfbhd | albedo-match | 2.48 -> 1.00 | -0.069 -> -0.001 | 1.12 -> 0.98 | 0.96 |
| m14_N_ground_05 | map/m18/m18_0000.tpfbhd | albedo-match | 1.21 -> 1.00 | +0.001 -> +0.001 | 1.15 -> 1.01 | 0.99 |
| m14_N_wall_10 | map/m18/m18_0000.tpfbhd | albedo-match | 1.89 -> 1.00 | -0.037 -> -0.000 | 1.30 -> 1.00 | 0.93 |
| m14_N_wall_12 | map/m18/m18_0000.tpfbhd | albedo-match | 1.60 -> 1.01 | -0.057 -> +0.002 | 1.07 -> 1.00 | 0.97 |
| m14_N_wall_13 | map/m18/m18_0000.tpfbhd | albedo-match | 2.85 -> 1.00 | -0.096 -> +0.002 | 1.22 -> 1.01 | 0.95 |
| m14_N_wall_14 | map/m18/m18_0000.tpfbhd | albedo-match | 6.50 -> 1.01 | -0.110 -> -0.031 | 0.84 -> 0.98 | 0.90 |
| m14_N_wall_14_lav | map/m18/m18_0000.tpfbhd | albedo-match | 1.92 -> 0.99 | -0.061 -> -0.007 | 1.04 -> 0.98 | 0.87 |
| m15_bg_forest | map/m18/m18_0000.tpfbhd | albedo-match | 1.40 -> 1.02 | -0.020 -> +0.065 | 0.72 -> 0.97 | 0.91 |
| m15_cliff_01 | map/m18/m18_0000.tpfbhd | albedo-match | 3.12 -> 1.00 | -0.127 -> -0.002 | 1.14 -> 0.99 | 0.98 |
| m15_cliff_02 | map/m18/m18_0000.tpfbhd | albedo-match | 1.69 -> 1.00 | -0.073 -> -0.002 | 1.08 -> 1.03 | 0.97 |
| m15_floor_ground_02 | map/m18/m18_0000.tpfbhd | albedo-match | 1.20 -> 1.00 | +0.004 -> +0.001 | 1.15 -> 1.01 | 0.98 |
| m15_gate_01 | map/m18/m18_0000.tpfbhd | albedo-match | 1.04 -> 1.00 | -0.047 -> +0.001 | 0.80 -> 0.99 | 0.99 |
| m15_stair_2_01 | map/m18/m18_0000.tpfbhd | albedo-match | 0.69 -> 1.00 | +0.036 -> +0.000 | 1.12 -> 1.02 | 0.99 |
| m15_tree_01 | map/m18/m18_0000.tpfbhd | albedo-match | 1.46 -> 1.00 | +0.040 -> +0.035 | 1.05 -> 0.99 | 0.93 |
| m17_arch_04 | map/m18/m18_0000.tpfbhd | albedo-match | 0.73 -> 1.00 | +0.011 -> -0.001 | 1.04 -> 0.99 | 0.99 |
| m17_chapel_floor_02 | map/m18/m18_0000.tpfbhd | albedo-match | 0.65 -> 1.01 | +0.019 -> +0.000 | 1.15 -> 1.03 | 0.96 |
| m17_wall_relief_03 | map/m18/m18_0000.tpfbhd | albedo-match | 1.21 -> 1.00 | -0.030 -> -0.002 | 1.01 -> 1.01 | 0.99 |
| m17_wall_white_01 | map/m18/m18_0000.tpfbhd | albedo-match | 0.85 -> 1.00 | -0.003 -> +0.001 | 0.97 -> 0.99 | 0.99 |
| m18_00_ground_02 | map/m18/m18_0000.tpfbhd | albedo-match | 0.99 -> 1.01 | -0.001 -> +0.000 | 0.89 -> 1.00 | 0.98 |
| m18_00_wall_05 | map/m18/m18_0001.tpfbhd | albedo-match | 1.32 -> 1.00 | -0.002 -> -0.001 | 1.13 -> 1.00 | 1.00 |
| m18_cliff_01 | map/m18/m18_0001.tpfbhd | albedo-match | 1.96 -> 1.00 | -0.004 -> -0.002 | 1.31 -> 1.00 | 1.00 |
| m18_floor_01 | map/m18/m18_0001.tpfbhd | albedo-match | 2.29 -> 1.01 | -0.000 -> -0.001 | 1.44 -> 1.01 | 0.99 |
| m18_floor_02 | map/m18/m18_0001.tpfbhd | albedo-match | 0.75 -> 1.00 | +0.032 -> +0.001 | 0.58 -> 1.00 | 0.57 |
| m18_gate_00 | map/m18/m18_0001.tpfbhd | albedo-match | 1.84 -> 1.00 | -0.002 -> -0.001 | 1.29 -> 1.01 | 0.99 |
| m18_melt_pillar_02 | map/m18/m18_0001.tpfbhd | albedo-match | 2.28 -> 1.01 | -0.000 -> -0.001 | 1.45 -> 1.00 | 1.00 |
| m18_stair | map/m18/m18_0001.tpfbhd | albedo-match | 1.21 -> 1.00 | +0.003 -> +0.010 | 1.03 -> 1.00 | 0.98 |
| m18_wall_06 | map/m18/m18_0001.tpfbhd | albedo-match | 1.55 -> 1.00 | -0.003 -> -0.001 | 1.20 -> 1.00 | 0.99 |
| m19_B_handrail | map/m18/m18_0002.tpfbhd | albedo-match | 0.62 -> 1.00 | -0.001 -> -0.000 | 0.78 -> 1.00 | 1.00 |
| m19_B_metal_00 | map/m18/m18_0002.tpfbhd | albedo-match | 1.04 -> 1.00 | -0.043 -> -0.024 | 1.13 -> 0.99 | 0.99 |
| m19_B_metal_01 | map/m18/m18_0002.tpfbhd | albedo-match | 1.02 -> 1.00 | -0.012 -> -0.006 | 0.98 -> 1.01 | 0.99 |
| m19_B_metal_10 | map/m18/m18_0002.tpfbhd | albedo-match | 1.51 -> 1.00 | -0.039 -> -0.019 | 1.23 -> 1.01 | 0.99 |
| m19_B_wall_03 | map/m18/m18_0002.tpfbhd | albedo-match | 0.76 -> 1.00 | +0.002 -> -0.000 | 0.86 -> 0.99 | 1.00 |
| m19_B_wall_03_anC | map/m18/m18_0002.tpfbhd | albedo-match | 0.94 -> 1.00 | +0.003 -> +0.002 | 0.95 -> 0.99 | 1.00 |
| m19_B_wall_07 | map/m18/m18_0002.tpfbhd | albedo-match | 0.90 -> 1.00 | -0.000 -> -0.001 | 0.88 -> 1.00 | 0.98 |
| m19_B_wall_07_small | map/m18/m18_0002.tpfbhd | albedo-match | 1.00 -> 1.00 | -0.003 -> +0.000 | 0.90 -> 1.01 | 0.98 |
| m19_B_wall_08_add | map/m18/m18_0002.tpfbhd | albedo-match | 0.58 -> 1.00 | -0.003 -> +0.000 | 0.74 -> 1.01 | 0.99 |
| m19_back_ground_10 | map/m18/m18_0002.tpfbhd | albedo-match | 0.89 -> 1.00 | +0.002 -> +0.001 | 1.03 -> 0.99 | 1.00 |
| m19_back_ground_11 | map/m18/m18_0002.tpfbhd | albedo-match | 3.48 -> 1.01 | -0.010 -> -0.009 | 1.69 -> 0.96 | 1.00 |
| m19_back_ground_13 | map/m18/m18_0002.tpfbhd | albedo-match | 0.84 -> 1.00 | +0.004 -> +0.003 | 1.07 -> 1.00 | 1.00 |
| m19_chain_10 | map/m18/m18_0002.tpfbhd | albedo-match | 7.72 -> 1.07 | +0.007 -> +0.018 | 2.44 -> 1.20 | 0.99 |
| m19_decal_bone | map/m18/m18_0002.tpfbhd | albedo-match | 0.93 -> 1.00 | -0.003 -> -0.004 | 0.93 -> 1.00 | 0.98 |
| m19_decal_floor_rubble | map/m18/m18_0002.tpfbhd | albedo-match | 1.63 -> 1.00 | +0.004 -> +0.001 | 1.18 -> 1.01 | 0.97 |
| m19_Stairs_10_snow | map/m18/m18_0003.tpfbhd | albedo-match | 0.59 -> 1.00 | +0.002 -> +0.000 | 0.79 -> 1.00 | 1.00 |
| m19_grass_11 | map/m18/m18_0003.tpfbhd | albedo-match | 1.13 -> 1.00 | +0.022 -> -0.002 | 1.00 -> 1.01 | 0.99 |
| m19_grass_15 | map/m18/m18_0003.tpfbhd | albedo-match | 1.25 -> 1.00 | -0.009 -> -0.001 | 1.08 -> 0.97 | 0.99 |
| m19_grass_17 | map/m18/m18_0003.tpfbhd | albedo-match | 1.82 -> 0.99 | +0.019 -> +0.014 | 1.23 -> 0.99 | 0.95 |
| m19_grave_10 | map/m18/m18_0003.tpfbhd | albedo-match | 0.58 -> 1.00 | -0.002 -> +0.001 | 0.76 -> 1.00 | 0.99 |
| m19_jute_bag_10 | map/m18/m18_0003.tpfbhd | albedo-match | 0.57 -> 1.00 | -0.016 -> -0.007 | 0.72 -> 1.00 | 0.97 |
| m19_obj_c2500_dirty | map/m18/m18_0003.tpfbhd | albedo-match | 0.70 -> 1.00 | +0.063 -> +0.005 | 0.86 -> 1.00 | 0.98 |
| m19_obj_skull | map/m18/m18_0003.tpfbhd | spec-colour-match | 1.55 -> 0.99 | +0.047 -> +0.036 | 1.21 -> 0.99 | 0.99 |
| m19_rubble | map/m18/m18_0003.tpfbhd | albedo-match | 0.58 -> 1.00 | -0.003 -> -0.001 | 0.75 -> 1.00 | 0.99 |
| m19_sky_10 | map/m18/m18_0003.tpfbhd | albedo-match | 1.08 -> 1.00 | -0.039 -> -0.004 | 1.36 -> 1.00 | 1.00 |
| m19_snow_11 | map/m18/m18_0003.tpfbhd | albedo-match | 0.52 -> 1.00 | +0.004 -> +0.003 | 238.09 -> 119.73 | 0.00 |
| m19_staircase_10 | map/m18/m18_0003.tpfbhd | albedo-match | 0.58 -> 1.00 | -0.003 -> -0.000 | 0.75 -> 1.00 | 1.00 |
| m19_torch_holder | map/m18/m18_0003.tpfbhd | albedo-match | 2.24 -> 1.00 | -0.031 -> -0.005 | 1.25 -> 1.04 | 0.92 |
| m10_grass_03 | map/m18/m18_9999.tpf.dcx | albedo-match | 3.85 -> 1.00 | +0.002 -> -0.005 | 1.60 -> 0.88 | 0.90 |
| m10_grass_10 | map/m18/m18_9999.tpf.dcx | albedo-match | 2.83 -> 1.01 | -0.002 -> -0.002 | 1.59 -> 1.00 | 1.00 |
| m10_weed | map/m18/m18_9999.tpf.dcx | albedo-match | 2.83 -> 1.11 | +0.287 -> -0.002 | 3.32 -> 1.80 | 0.84 |

## Firelink reuse (same original bytes as a Firelink input: the installed Firelink result)

- `m10_01_cliff_01` (map/m12/m12_0000.tpfbhd)
- `m10_floor_block_03` (map/m12/m12_0000.tpfbhd)
- `m10_floor_block_03_s` (map/m12/m12_0000.tpfbhd)
- `m15_floor_top_01` (map/m15/m15_0001.tpfbhd)
- `m15_floor_ground_04` (map/m15/m15_0001.tpfbhd)
- `m15_floor_top_00` (map/m15/m15_0001.tpfbhd)
- `m15_floor_ground_04` (map/m15/m15_0001.tpfbhd)
- `m15_floor_ground_03` (map/m15/m15_0001.tpfbhd)
- `m10_base_stair` (map/m18/m18_0000.tpfbhd)

## Packed spec edits

| texture | archive | fix | metal frac | R mean | B mean |
|---|---|---|---|---|---|
| m10_00_arch_01_metalness_s | map/m10/m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.73 | 0.276 -> 0.179 |
| m10_00_barrel_01_s | map/m10/m10_0000.tpfbhd | demetal | 0.15 -> 0.00 | 0.89 -> 0.89 | 0.032 -> 0.056 |
| m10_00_floor_01_s | map/m10/m10_0000.tpfbhd | demetal | 1.00 -> 0.01 | 0.81 -> 0.81 | 0.031 -> 0.191 |
| m10_00_rust_s | map/m10/m10_0000.tpfbhd | demetal | 1.00 -> 0.00 | 0.72 -> 0.72 | 0.031 -> 0.192 |
| m10_00_wall_02_metalness_s | map/m10/m10_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.84 | 0.111 -> 0.207 |
| m10_00_wheel_01_s | map/m10/m10_0000.tpfbhd | demetal | 0.06 -> 0.00 | 0.90 -> 0.90 | 0.033 -> 0.048 |
| m10_obj_bag_s | map/m10/m10_0002.tpfbhd | demetal | 1.00 -> 0.00 | 0.83 -> 0.83 | 0.031 -> 0.192 |
| m10_obj_barrel_s | map/m10/m10_0002.tpfbhd | demetal | 0.37 -> 0.01 | 0.80 -> 0.80 | 0.034 -> 0.092 |
| m10_obj_box_s | map/m10/m10_0002.tpfbhd | demetal | 0.07 -> 0.01 | 0.85 -> 0.85 | 0.032 -> 0.040 |
| m10_waterfall_s | map/m10/m10_0003.tpfbhd | demetal | 1.00 -> 0.00 | 0.87 -> 0.87 | 0.875 -> 0.192 |
| m10_window_set_s | map/m10/m10_0003.tpfbhd | demetal | 0.05 -> 0.03 | 0.47 -> 0.47 | 0.034 -> 0.040 |
| m15_wall_white_01_s | map/m10/m10_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.43 -> 0.50 | 0.073 -> 0.042 |
| m11_block_s | map/m11/m11_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.80 | 0.247 -> 0.073 |
| m11_block_snow02_s | map/m11/m11_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.41 -> 0.52 | 0.345 -> 0.044 |
| m11_block_snow_s | map/m11/m11_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.82 | 0.259 -> 0.069 |
| m11_bridge_Board_s | map/m11/m11_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.85 | 0.139 -> 0.049 |
| m11_bridge_Ivy_s | map/m11/m11_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.57 -> 0.86 | 0.163 -> 0.050 |
| m11_bridge_Pillar_s | map/m11/m11_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.82 | 0.203 -> 0.069 |
| m11_bush_01_bottom_s | map/m11/m11_0000.tpfbhd | demetal | 0.97 -> 0.06 | 0.86 -> 0.86 | 0.035 -> 0.179 |
| m11_bush_01_s | map/m11/m11_0000.tpfbhd | demetal | 0.98 -> 0.14 | 0.88 -> 0.88 | 0.036 -> 0.167 |
| m11_bush_01_top_s | map/m11/m11_0000.tpfbhd | demetal | 0.98 -> 0.23 | 0.89 -> 0.89 | 0.035 -> 0.153 |
| m11_bush_02_bottom_s | map/m11/m11_0000.tpfbhd | demetal | 1.00 -> 0.00 | 0.87 -> 0.87 | 0.033 -> 0.192 |
| m11_bush_02_s | map/m11/m11_0000.tpfbhd | demetal | 0.95 -> 0.09 | 0.86 -> 0.86 | 0.035 -> 0.171 |
| m11_bush_02_top_s | map/m11/m11_0000.tpfbhd | demetal | 1.00 -> 0.15 | 0.89 -> 0.89 | 0.035 -> 0.168 |
| m11_bush_03_bottom_s | map/m11/m11_0000.tpfbhd | demetal | 1.00 -> 0.03 | 0.86 -> 0.86 | 0.035 -> 0.187 |
| m11_bush_03_s | map/m11/m11_0000.tpfbhd | demetal | 1.00 -> 0.19 | 0.87 -> 0.87 | 0.034 -> 0.161 |
| m11_bush_03_top_s | map/m11/m11_0000.tpfbhd | demetal | 1.00 -> 0.19 | 0.89 -> 0.89 | 0.035 -> 0.162 |
| m11_bush_04_bottom_s | map/m11/m11_0000.tpfbhd | demetal | 1.00 -> 0.01 | 0.83 -> 0.83 | 0.035 -> 0.191 |
| m11_bush_04_s | map/m11/m11_0000.tpfbhd | demetal | 1.00 -> 0.15 | 0.88 -> 0.88 | 0.036 -> 0.167 |
| m11_bush_04_top_s | map/m11/m11_0000.tpfbhd | demetal | 1.00 -> 0.04 | 0.83 -> 0.83 | 0.035 -> 0.185 |
| m11_bush_11_s | map/m11/m11_0001.tpfbhd | demetal | 0.98 -> 0.17 | 0.87 -> 0.87 | 0.034 -> 0.162 |
| m11_bush_12_s | map/m11/m11_0001.tpfbhd | demetal | 1.00 -> 0.13 | 0.86 -> 0.86 | 0.034 -> 0.171 |
| m11_bush_13_s | map/m11/m11_0001.tpfbhd | demetal | 1.00 -> 0.07 | 0.87 -> 0.87 | 0.035 -> 0.181 |
| m11_cliff_01_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.76 | 0.110 -> 0.061 |
| m11_concrete_02_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.77 -> 0.82 | 0.164 -> 0.058 |
| m11_door_01_s | map/m11/m11_0001.tpfbhd | spec-to-qloc+demetal | 0.09 -> 0.00 | 0.69 -> 0.78 | 0.028 -> 0.043 |
| m11_floor_bridge_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.91 | 0.216 -> 0.043 |
| m11_floor_cobble_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.67 | 0.043 -> 0.043 |
| m11_floor_ground_02_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.87 -> 0.87 | 0.047 -> 0.025 |
| m11_floor_tile_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.77 -> 0.81 | 0.157 -> 0.049 |
| m11_floor_underground_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.71 | 0.167 -> 0.112 |
| m11_floor_wood_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.90 -> 0.81 | 0.084 -> 0.034 |
| m11_gravestone_s | map/m11/m11_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.39 -> 0.58 | 0.412 -> 0.093 |
| m11_obj_barrel_s | map/m11/m11_0002.tpfbhd | spec-to-qloc+demetal | 0.10 -> 0.00 | 0.78 -> 0.82 | 0.116 -> 0.071 |
| m11_obj_wood_s | map/m11/m11_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.84 | 0.077 -> 0.046 |
| m11_pulpit_s | map/m11/m11_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.81 -> 0.87 | 0.093 -> 0.037 |
| m11_rust_s | map/m11/m11_0002.tpfbhd | demetal | 1.00 -> 0.00 | 0.65 -> 0.65 | 0.031 -> 0.192 |
| m11_stair_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.55 -> 0.81 | 0.204 -> 0.125 |
| m11_stair_spiral_pillar_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.77 -> 0.61 | 0.133 -> 0.055 |
| m11_tree_01_s | map/m11/m11_0003.tpfbhd | demetal | 1.00 -> 0.27 | 0.85 -> 0.85 | 0.031 -> 0.148 |
| m11_tree_03_s | map/m11/m11_0003.tpfbhd | demetal | 1.00 -> 0.09 | 0.85 -> 0.85 | 0.031 -> 0.178 |
| m11_tree_04_s | map/m11/m11_0003.tpfbhd | demetal | 1.00 -> 0.12 | 0.83 -> 0.83 | 0.031 -> 0.172 |
| m11_wall_arch_01_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.79 | 0.205 -> 0.063 |
| m11_wall_inner_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.67 -> 0.74 | 0.061 -> 0.030 |
| m11_wall_stone_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.63 | 0.087 -> 0.101 |
| m11_wall_stone_snow_02_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.54 | 0.045 -> 0.045 |
| m11_wall_stone_snow_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.63 | 0.057 -> 0.105 |
| m11_wall_tower_02_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.76 | 0.151 -> 0.054 |
| m11_wall_underground_01_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.14 -> 0.88 | 0.262 -> 0.112 |
| m11_wall_underground_02_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.35 -> 0.71 | 0.290 -> 0.087 |
| m11_wall_underground_03_s | map/m11/m11_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.38 -> 0.94 | 0.034 -> 0.034 |
| m10_handrail_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.73 | 0.978 -> 0.207 |
| m10_roof_03_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.85 | 1.000 -> 0.192 |
| m10_section_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.87 | 1.000 -> 0.192 |
| m10_stair_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.65 -> 0.78 | 0.999 -> 0.192 |
| m10_wall_building_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.57 -> 0.82 | 0.987 -> 0.182 |
| m10_wall_building_02_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.67 -> 0.80 | 0.978 -> 0.211 |
| m10_wall_building_03_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.02 -> 0.02 | 0.43 -> 0.71 | 0.944 -> 0.215 |
| m10_wall_building_05_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.57 -> 0.75 | 0.968 -> 0.203 |
| m10_wall_building_09_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.60 -> 0.85 | 0.991 -> 0.186 |
| m10_wall_stone_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.88 | 0.998 -> 0.190 |
| m12_00_brick_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.58 -> 0.79 | 0.072 -> 0.041 |
| m12_00_brickfloor_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.05 -> 0.05 | 0.69 -> 0.75 | 0.231 -> 0.199 |
| m12_00_cliff_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.82 | 0.167 -> 0.028 |
| m12_00_cliff_02_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.88 | 0.289 -> 0.031 |
| m12_00_demonsword_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 1.00 -> 1.00 | 0.70 -> 0.53 | 0.192 -> 0.192 |
| m12_00_ground_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.86 | 0.163 -> 0.053 |
| m12_00_leaf_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.36 -> 0.88 | 0.070 -> 0.007 |
| m12_00_leaf_02_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.88 -> 0.89 | 0.029 -> 0.009 |
| m12_00_leaf_03_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.88 | 0.180 -> 0.026 |
| m12_dcl_m12_00_brickfloor_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.65 -> 0.76 | 0.067 -> 0.038 |
| m12_dlc_B_root_00_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.67 -> 0.89 | 0.057 -> 0.026 |
| m12_dlc_B_wll_03_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.65 -> 0.90 | 0.079 -> 0.048 |
| m12_dlc_decal_dark_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc+demetal | 1.00 -> 0.00 | 0.79 -> 0.73 | 0.102 -> 0.192 |
| m12_dlc_floor_stone_02_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.80 -> 0.93 | 0.028 -> 0.028 |
| m12_dlc_floor_wood_carving_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.80 -> 0.82 | 0.023 -> 0.023 |
| m12_dlc_floor_wood_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.70 | 0.030 -> 0.030 |
| m12_dlc_ground_01_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.91 -> 0.97 | 0.033 -> 0.015 |
| m12_dlc_ground_05_s | map/m12/m12_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.91 -> 0.04 | 0.025 -> 0.022 |
| m12_00_rope_01_s | map/m12/m12_0001.tpfbhd | demetal | 0.79 -> 0.04 | 0.86 -> 0.86 | 0.193 -> 0.192 |
| m12_00_rope_02_s | map/m12/m12_0001.tpfbhd | demetal | 1.00 -> 0.00 | 0.87 -> 0.87 | 0.193 -> 0.192 |
| m12_00_wall_01_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.88 | 0.087 -> 0.027 |
| m12_00_wall_03_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.83 | 0.045 -> 0.045 |
| m12_00_wall_04_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.72 | 0.096 -> 0.193 |
| m12_00_wall_05_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.68 | 0.052 -> 0.022 |
| m12_00_wall_07_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.87 | 0.035 -> 0.035 |
| m12_00_wall_30_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.90 -> 0.90 | 0.031 -> 0.005 |
| m12_00_wood_01_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.92 | 0.077 -> 0.063 |
| m12_00_wood_02_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.91 | 0.075 -> 0.026 |
| m12_00_wood_03_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.85 | 0.029 -> 0.189 |
| m12_B_Stairs_00_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.73 -> 0.80 | 0.051 -> 0.180 |
| m12_dlc_N_wall_01_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.79 | 0.057 -> 0.032 |
| m12_dlc_N_wall_03_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.58 -> 0.76 | 0.110 -> 0.055 |
| m12_dlc_m10_base_stair_s | map/m12/m12_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.87 | 0.087 -> 0.030 |
| m12_dlc_N_wall_04_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.88 | 0.095 -> 0.040 |
| m12_dlc_obj_log_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.75 | 0.023 -> 0.023 |
| m12_dlc_obj_statue_c5320_02_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.25 -> 0.25 | 0.48 -> 0.63 | 0.035 -> 0.035 |
| m12_dlc_obj_wood_carving_s | map/m12/m12_0002.tpfbhd | demetal | 0.41 -> 0.03 | 0.75 -> 0.75 | 0.031 -> 0.094 |
| m12_dlc_obj_wood_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.67 | 0.020 -> 0.020 |
| m12_dlc_roof_01_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.02 -> 0.02 | 0.81 -> 0.95 | 0.028 -> 0.028 |
| m12_dlc_roof_02_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.85 -> 0.95 | 0.022 -> 0.022 |
| m12_dlc_rust_s | map/m12/m12_0002.tpfbhd | demetal | 1.00 -> 0.00 | 0.65 -> 0.65 | 0.031 -> 0.192 |
| m12_dlc_ston_statu_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.76 | 0.040 -> 0.040 |
| m12_dlc_tree_00_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.33 -> 0.58 | 0.032 -> 0.032 |
| m12_dlc_tree_01_s | map/m12/m12_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.84 | 0.013 -> 0.044 |
| m12_dlc_wall_arch_01_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.86 -> 0.95 | 0.072 -> 0.041 |
| m12_dlc_wall_arch_02_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.96 | 0.060 -> 0.030 |
| m12_dlc_wall_arch_03_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.95 | 0.071 -> 0.040 |
| m12_dlc_wall_arch_04_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.95 | 0.066 -> 0.035 |
| m12_dlc_wall_arch_05_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.86 -> 0.95 | 0.077 -> 0.047 |
| m12_dlc_wall_arch_06_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.95 | 0.081 -> 0.022 |
| m12_dlc_wall_arena_01_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.84 -> 0.90 | 0.028 -> 0.028 |
| m12_dlc_wall_arena_02_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.93 | 0.084 -> 0.031 |
| m12_dlc_wall_arena_03_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.65 -> 0.88 | 0.039 -> 0.039 |
| m12_dlc_wall_arena_04_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.83 | 0.065 -> 0.033 |
| m12_dlc_wall_arena_05_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.76 | 0.041 -> 0.041 |
| m12_dlc_wall_arena_06_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.77 | 0.046 -> 0.046 |
| m12_dlc_wall_arena_07_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.76 -> 0.91 | 0.032 -> 0.032 |
| m12_dlc_wall_arena_08_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.88 | 0.041 -> 0.041 |
| m12_dlc_wall_arena_09_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.02 -> 0.02 | 0.77 -> 0.92 | 0.033 -> 0.033 |
| m12_dlc_wall_arena_10_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.02 -> 0.02 | 0.68 -> 0.90 | 0.044 -> 0.044 |
| m12_dlc_wall_arena_11_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.91 | 0.047 -> 0.018 |
| m12_dlc_wall_brck_02_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.55 | 0.092 -> 0.032 |
| m12_dlc_wall_indoor_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.80 | 0.098 -> 0.042 |
| m12_rock_00_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.88 | 0.119 -> 0.041 |
| m12_sky_s | map/m12/m12_0003.tpfbhd | demetal | 1.00 -> 0.49 | 0.50 -> 0.50 | 0.502 -> 0.344 |
| m15_tree_04_s | map/m12/m12_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.90 -> 0.88 | 0.043 -> 0.016 |
| m12_dlc_decal_dark_01_s | map/m12/m12dlc_0000.tpfbhd | demetal | 1.00 -> 0.00 | 0.72 -> 0.72 | 0.000 -> 0.192 |
| m12_dlc_obj_wood_carving_s | map/m12/m12dlc_0002.tpfbhd | demetal | 0.41 -> 0.02 | 0.75 -> 0.75 | 0.031 -> 0.094 |
| m12_dlc_rust_s | map/m12/m12dlc_0002.tpfbhd | demetal | 1.00 -> 0.00 | 0.65 -> 0.65 | 0.031 -> 0.192 |
| m13_BG_forest_02_s | map/m13/m13_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.93 -> 0.64 | 0.028 -> 0.028 |
| m13_c2900_s | map/m13/m13_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.71 | 0.145 -> 0.078 |
| m13_cloth_01_s | map/m13/m13_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.83 | 0.016 -> 0.016 |
| m13_cloth_02_s | map/m13/m13_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.87 -> 0.89 | 0.013 -> 0.045 |
| m13_cup_00_s | map/m13/m13_0000.tpfbhd | demetal | 0.09 -> 0.00 | 0.54 -> 0.54 | 0.030 -> 0.045 |
| m13_decal_dish_s | map/m13/m13_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.96 -> 0.56 | 0.021 -> 0.021 |
| m13_N_wall_03_add_s | map/m13/m13_0002.tpfbhd | demetal | 0.08 -> 0.01 | 0.58 -> 0.58 | 0.232 -> 0.154 |
| m13_N_wall_16_s | map/m13/m13_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.95 -> 0.77 | 0.022 -> 0.022 |
| m13_obj_bone_cloth_LG02_s | map/m13/m13_0003.tpfbhd | demetal | 0.76 -> 0.03 | 0.78 -> 0.78 | 0.033 -> 0.149 |
| m13_obj_bone_cloth_LG03_s | map/m13/m13_0003.tpfbhd | demetal | 0.76 -> 0.03 | 0.77 -> 0.77 | 0.033 -> 0.150 |
| m13_obj_bone_cloth_LG_s | map/m13/m13_0003.tpfbhd | demetal | 0.76 -> 0.00 | 0.80 -> 0.80 | 0.033 -> 0.153 |
| m13_obj_rope_s | map/m13/m13_0003.tpfbhd | demetal | 1.00 -> 0.00 | 0.99 -> 0.99 | 0.036 -> 0.192 |
| m13_rope_ladder_s | map/m13/m13_0003.tpfbhd | demetal | 0.18 -> 0.00 | 0.72 -> 0.72 | 0.031 -> 0.064 |
| m13_wood_02_s | map/m13/m13_0003.tpfbhd | demetal | 0.71 -> 0.01 | 0.84 -> 0.84 | 0.032 -> 0.149 |
| m14_B_wall_10_s | map/m13/m13_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.72 | 0.088 -> 0.185 |
| m14_N_lava_01_s | map/m13/m13_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.24 -> 0.03 | 0.222 -> 0.058 |
| m14_N_wall_10_s | map/m13/m13_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.84 | 0.132 -> 0.197 |
| m10_B_wall_arch_00_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.83 | 0.256 -> 0.054 |
| m10_B_wall_arch_01_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.82 | 0.215 -> 0.048 |
| m14_B_floor_10_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.81 | 0.177 -> 0.028 |
| m14_B_house_04_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.80 -> 0.76 | 0.203 -> 0.042 |
| m14_B_house_06_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.61 | 0.140 -> 0.061 |
| m14_B_house_07_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.78 | 0.087 -> 0.037 |
| m14_B_house_08_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.78 | 0.237 -> 0.040 |
| m14_B_house_rope_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.82 | 0.176 -> 0.039 |
| m14_B_need_50_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.02 -> 0.02 | 0.54 -> 0.79 | 0.000 -> 0.031 |
| m14_B_pilla_70_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.77 | 0.137 -> 0.052 |
| m14_B_pilla_71_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.75 | 0.085 -> 0.035 |
| m14_B_rust_50_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.79 | 0.234 -> 0.093 |
| m14_B_stair_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.86 | 0.222 -> 0.052 |
| m14_B_wall_00_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.57 -> 0.79 | 0.362 -> 0.072 |
| m14_B_wall_01_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.39 -> 0.80 | 0.196 -> 0.055 |
| m14_B_wall_02_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.88 | 0.191 -> 0.038 |
| m14_B_wall_03_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.87 | 0.099 -> 0.044 |
| m14_B_wall_04_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.38 -> 0.78 | 0.216 -> 0.048 |
| m14_B_wall_05_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.81 | 0.211 -> 0.060 |
| m14_B_wall_08_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.87 | 0.099 -> 0.044 |
| m14_B_wall_10_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.72 | 0.088 -> 0.185 |
| m14_B_wall_11_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.57 -> 0.74 | 0.132 -> 0.056 |
| m14_B_wall_12_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.77 | 0.122 -> 0.044 |
| m14_B_wall_13_s | map/m14/m14_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.75 | 0.143 -> 0.067 |
| m14_B_wall_22_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.75 | 0.093 -> 0.038 |
| m14_B_wall_50_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.91 | 0.147 -> 0.036 |
| m14_B_wall_51_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.79 | 0.151 -> 0.058 |
| m14_B_wall_52_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.75 | 0.189 -> 0.064 |
| m14_B_wall_53_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.75 | 0.185 -> 0.065 |
| m14_B_wall_54_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.78 | 0.161 -> 0.065 |
| m14_B_wall_55_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.78 | 0.104 -> 0.045 |
| m14_B_wall_56_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.75 | 0.145 -> 0.048 |
| m14_B_wall_57_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.77 | 0.091 -> 0.044 |
| m14_B_wall_58_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.75 | 0.130 -> 0.046 |
| m14_B_wall_70_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.80 | 0.092 -> 0.036 |
| m14_B_wall_71_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.76 | 0.132 -> 0.039 |
| m14_B_wall_72_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.72 | 0.130 -> 0.046 |
| m14_c5230_leg_add_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.74 | 0.105 -> 0.202 |
| m14_c5230_leg_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.87 -> 0.83 | 0.125 -> 0.190 |
| m14_egg_50_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.53 | 0.302 -> 0.085 |
| m14_egg_s | map/m14/m14_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.58 | 0.179 -> 0.037 |
| m14_N_floor_00_s | map/m14/m14_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.46 -> 0.90 | 0.198 -> 0.042 |
| m14_N_floor_01_s | map/m14/m14_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.81 | 0.184 -> 0.051 |
| m14_N_floor_03_s | map/m14/m14_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.92 | 0.197 -> 0.058 |
| m14_N_floor_18_s | map/m14/m14_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.93 | 0.075 -> 0.023 |
| m14_N_floor_50_s | map/m14/m14_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.82 | 0.098 -> 0.034 |
| m14_mist_s | map/m14/m14_0002.tpfbhd | demetal | 0.53 -> 0.00 | 0.00 -> 0.00 | 0.000 -> 0.192 |
| m14_N_grass_01_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.91 -> 0.70 | 0.070 -> 0.039 |
| m14_N_grass_03_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.62 | 0.065 -> 0.034 |
| m14_N_ground_00_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.92 | 0.172 -> 0.057 |
| m14_N_ground_01_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.87 | 0.040 -> 0.040 |
| m14_N_ground_01_spider_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.60 -> 0.61 | 0.314 -> 0.041 |
| m14_N_ground_02_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.54 -> 0.87 | 0.025 -> 0.025 |
| m14_N_ground_03_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.86 | 0.067 -> 0.036 |
| m14_N_ground_04_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.64 -> 0.86 | 0.030 -> 0.030 |
| m14_N_ground_05_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.78 | 0.032 -> 0.032 |
| m14_N_lava_01_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.19 -> 0.47 | 0.679 -> 0.116 |
| m14_N_lava_03_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.75 | 0.459 -> 0.107 |
| m14_N_tree1_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.88 | 0.095 -> 0.039 |
| m14_N_tree2_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.90 | 0.092 -> 0.035 |
| m14_N_tree3_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.99 -> 0.86 | 0.003 -> 0.034 |
| m14_N_tree5_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.88 | 0.095 -> 0.039 |
| m14_N_tree6_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.90 | 0.092 -> 0.035 |
| m14_N_tree_04_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.77 | 0.089 -> 0.029 |
| m14_N_tree_05_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.67 -> 0.89 | 0.095 -> 0.035 |
| m14_N_tree_06_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.80 | 0.088 -> 0.029 |
| m14_N_tree_08_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.80 | 0.088 -> 0.029 |
| m14_N_tree_10_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.93 | 0.097 -> 0.039 |
| m14_N_tree_20_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.76 | 0.069 -> 0.037 |
| m14_N_wall_06_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.73 | 0.216 -> 0.062 |
| m14_N_wall_08_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.94 | 0.159 -> 0.050 |
| m14_N_wall_10_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.84 | 0.044 -> 0.044 |
| m14_N_wall_12_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.60 -> 0.76 | 0.176 -> 0.032 |
| m14_N_wall_14_lav_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.40 -> 0.56 | 0.199 -> 0.064 |
| m14_N_wall_14_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.22 -> 0.54 | 0.077 -> 0.022 |
| m14_obj_ladder_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.94 | 0.068 -> 0.037 |
| m14_string_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.78 | 0.115 -> 0.061 |
| o4460_c5230_leg_s | map/m14/m14_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.91 | 0.156 -> 0.054 |
| m15_arch_01_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.77 | 0.068 -> 0.036 |
| m15_arch_02_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.82 | 0.096 -> 0.033 |
| m15_arch_04_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.36 -> 0.47 | 0.310 -> 0.028 |
| m15_bg_bourg_01_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.80 -> 0.74 | 0.029 -> 0.190 |
| m15_bg_bourg_02_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.78 | 0.021 -> 0.182 |
| m15_bg_forest_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.93 -> 0.89 | 0.014 -> 0.207 |
| m15_bg_town_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.81 -> 0.83 | 0.022 -> 0.183 |
| m15_bronze_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.36 -> 0.36 | 0.76 -> 0.60 | 0.000 -> 0.192 |
| m15_chapel_buttress_roof2_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.82 | 0.095 -> 0.192 |
| m15_chapel_buttress_roof3_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.82 | 0.095 -> 0.192 |
| m15_chapel_buttress_roof_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.84 | 0.107 -> 0.205 |
| m15_chapel_catwalk_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.50 | 0.071 -> 0.200 |
| m15_chapel_floor_02_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.38 -> 0.50 | 0.181 -> 0.181 |
| m15_chapel_glass_01_s | map/m15/m15_0000.tpfbhd | demetal | 0.07 -> 0.01 | 0.31 -> 0.31 | 0.503 -> 0.512 |
| m15_chapel_relief_01_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.53 | 0.218 -> 0.186 |
| m15_chapel_relief_02_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.83 | 0.186 -> 0.052 |
| m15_chapel_relief_03_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.54 -> 0.60 | 0.179 -> 0.179 |
| m15_chapel_relief_04_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.56 | 0.214 -> 0.182 |
| m15_chapel_relief_a_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.69 | 0.100 -> 0.196 |
| m15_chapel_relief_b_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.77 | 0.091 -> 0.187 |
| m15_chapel_wall_02_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.52 | 0.036 -> 0.036 |
| m15_cliff_01_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.87 -> 0.84 | 0.023 -> 0.023 |
| m15_cliff_02_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.63 | 0.041 -> 0.041 |
| m15_cliff_03_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.63 | 0.041 -> 0.041 |
| m15_dead_leaf_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.89 -> 0.83 | 0.013 -> 0.205 |
| m15_debris_01_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.84 | 0.044 -> 0.205 |
| m15_debris_02_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.98 -> 0.85 | 0.005 -> 0.198 |
| m15_decal_floor_rubble_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.41 | 0.259 -> 0.193 |
| m15_distant_view_01_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.45 -> 0.57 | 0.222 -> 0.190 |
| m15_distant_view_02_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.67 -> 0.54 | 0.128 -> 0.192 |
| m15_distant_view_03_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.60 | 0.200 -> 0.200 |
| m15_distant_view_04_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.58 | 0.197 -> 0.197 |
| m15_distant_view_05_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.58 | 0.200 -> 0.200 |
| m15_distant_view_06_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.51 -> 0.57 | 0.190 -> 0.190 |
| m15_distant_view_07_s | map/m15/m15_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.51 -> 0.53 | 0.191 -> 0.191 |
| m15_door_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.33 -> 0.33 | 0.56 -> 0.46 | 0.031 -> 0.031 |
| m15_dust_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.88 -> 0.87 | 0.022 -> 0.022 |
| m15_dust_sand_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.44 -> 0.78 | 0.175 -> 0.047 |
| m15_edge_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.17 -> 0.36 | 0.000 -> 0.094 |
| m15_engine_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.90 -> 0.90 | 0.41 -> 0.56 | 0.000 -> 0.192 |
| m15_entrance_floor_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.82 | 0.022 -> 0.022 |
| m15_entrance_wall_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.74 | 0.050 -> 0.021 |
| m15_entrance_wall_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.54 -> 0.73 | 0.031 -> 0.031 |
| m15_entrance_wall_03_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.65 -> 0.77 | 0.045 -> 0.045 |
| m15_entrance_wall_04_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.82 | 0.047 -> 0.047 |
| m15_entrance_wall_05_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.74 | 0.050 -> 0.021 |
| m15_floor_block_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.81 -> 0.69 | 0.039 -> 0.199 |
| m15_floor_bridge_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.76 | 0.039 -> 0.039 |
| m15_floor_bridge_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.80 | 0.031 -> 0.031 |
| m15_floor_bridge_03_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.80 -> 0.81 | 0.039 -> 0.039 |
| m15_floor_ground_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.82 | 0.032 -> 0.032 |
| m15_floor_ground_03_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.79 | 0.034 -> 0.034 |
| m15_floor_ground_04_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.79 | 0.034 -> 0.034 |
| m15_floor_room_ground_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.81 -> 0.64 | 0.036 -> 0.036 |
| m15_floor_stone_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.82 | 0.051 -> 0.022 |
| m15_floor_stone_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.73 -> 0.76 | 0.076 -> 0.044 |
| m15_floor_stone_03_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.51 -> 0.75 | 0.179 -> 0.026 |
| m15_floor_stone_04B_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.88 -> 0.97 | 0.052 -> 0.001 |
| m15_floor_stone_04_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.78 | 0.031 -> 0.031 |
| m15_floor_stone_05_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.65 -> 0.88 | 0.047 -> 0.047 |
| m15_floor_stone_06_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.50 | 0.203 -> 0.044 |
| m15_floor_stone_07_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.09 -> 0.48 | 0.413 -> 0.499 |
| m15_floor_stone_08_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.46 | 0.212 -> 0.492 |
| m15_floor_stone_09_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.67 -> 0.79 | 0.029 -> 0.029 |
| m15_floor_stone_11_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.73 -> 0.76 | 0.076 -> 0.044 |
| m15_floor_stone_block_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.73 -> 0.75 | 0.050 -> 0.019 |
| m15_floor_stone_section_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.76 | 0.054 -> 0.023 |
| m15_floor_wood_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.88 -> 0.86 | 0.123 -> 0.050 |
| m15_furniture_art_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.77 -> 0.64 | 0.025 -> 0.057 |
| m15_furniture_art_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.81 -> 0.64 | 0.033 -> 0.096 |
| m15_furniture_art_03_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.86 -> 0.65 | 0.035 -> 0.099 |
| m15_furniture_bed_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.85 | 0.202 -> 0.058 |
| m15_furniture_bed_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.85 | 0.202 -> 0.058 |
| m15_furniture_box_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.03 -> 0.03 | 0.69 -> 0.77 | 0.051 -> 0.025 |
| m15_furniture_chest_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.02 -> 0.02 | 0.80 -> 0.84 | 0.149 -> 0.066 |
| m15_furniture_fireplace_s | map/m15/m15_0001.tpfbhd | spec-to-qloc+demetal | 0.13 -> 0.00 | 0.54 -> 0.57 | 0.032 -> 0.052 |
| m15_furniture_tapestry_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.75 | 0.142 -> 0.045 |
| m15_furniture_tapestry_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.54 -> 0.74 | 0.151 -> 0.029 |
| m15_gargoyle_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.43 -> 0.77 | 0.111 -> 0.176 |
| m15_handrail_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.38 | 0.338 -> 0.029 |
| m15_handrail_2_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.73 | 0.050 -> 0.020 |
| m15_handrail_relief_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.63 | 0.066 -> 0.057 |
| m15_handrail_relief_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.65 | 0.082 -> 0.058 |
| m15_handrail_relief_03_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.89 -> 0.67 | 0.050 -> 0.043 |
| m15_handrail_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.60 -> 0.75 | 0.076 -> 0.044 |
| m15_lattice_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.57 -> 0.57 | 0.27 -> 0.56 | 0.000 -> 0.192 |
| m15_mausoleum_Knight_relief_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.76 | 0.019 -> 0.019 |
| m15_mausoleum_carpet_s | map/m15/m15_0001.tpfbhd | demetal | 1.00 -> 0.08 | 0.77 -> 0.77 | 0.031 -> 0.179 |
| m15_mausoleum_ceiling_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.60 | 0.031 -> 0.031 |
| m15_mausoleum_floor_01_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.32 -> 0.46 | 0.034 -> 0.065 |
| m15_mausoleum_floor_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.42 -> 0.58 | 0.032 -> 0.064 |
| m15_mausoleum_floor_03_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.58 | 0.030 -> 0.061 |
| m15_mausoleum_relief_02_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.39 -> 0.52 | 0.047 -> 0.047 |
| m15_mausoleum_relief_03_s | map/m15/m15_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.51 -> 0.54 | 0.028 -> 0.028 |
| m15_obj_dragon_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.31 -> 0.49 | 0.233 -> 0.201 |
| m15_obj_rust_s | map/m15/m15_0002.tpfbhd | demetal | 1.00 -> 0.00 | 0.57 -> 0.57 | 0.192 -> 0.192 |
| m15_obj_statue_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.92 | 0.033 -> 0.067 |
| m15_obj_statue_02_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.50 -> 0.77 | 0.241 -> 0.083 |
| m15_obj_statue_king_01_s | map/m15/m15_0002.tpfbhd | demetal | 0.50 -> 0.01 | 0.73 -> 0.73 | 0.048 -> 0.111 |
| m15_obj_statue_king_02_s | map/m15/m15_0002.tpfbhd | demetal | 0.23 -> 0.07 | 0.63 -> 0.63 | 0.037 -> 0.060 |
| m15_obj_statue_king_04_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.60 | 0.183 -> 0.032 |
| m15_obj_statue_queen_02_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.61 | 0.466 -> 0.099 |
| m15_obj_statue_queen_03_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.44 -> 0.63 | 0.060 -> 0.060 |
| m15_obj_wood_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.84 | 0.065 -> 0.034 |
| m15_pendulum_frame_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.98 -> 0.98 | 0.25 -> 0.57 | 0.000 -> 0.192 |
| m15_pillar_stone_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.77 -> 0.75 | 0.043 -> 0.204 |
| m15_queen_curtain_01_s | map/m15/m15_0002.tpfbhd | demetal | 1.00 -> 0.02 | 0.83 -> 0.83 | 0.192 -> 0.192 |
| m15_queen_door_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.36 -> 0.36 | 0.55 -> 0.50 | 0.050 -> 0.179 |
| m15_queen_floor_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.18 -> 0.52 | 0.266 -> 0.565 |
| m15_queen_floor_02_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.86 | 0.041 -> 0.201 |
| m15_queen_floor_03_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.87 -> 0.85 | 0.063 -> 0.193 |
| m15_queen_floor_04_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.73 | 0.071 -> 0.201 |
| m15_queen_floor_05_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.50 -> 0.79 | 0.094 -> 0.645 |
| m15_queen_floor_06_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.47 -> 0.55 | 0.061 -> 0.450 |
| m15_queen_relief_02_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.65 -> 0.65 | 0.043 -> 0.043 |
| m15_queen_relief_04_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.01 -> 0.01 | 0.53 -> 0.68 | 0.222 -> 0.086 |
| m15_queen_relief_05_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.57 -> 0.82 | 0.038 -> 0.038 |
| m15_queen_relief_06_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.38 -> 0.85 | 0.054 -> 0.025 |
| m15_queen_relief_07_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.84 | 0.087 -> 0.026 |
| m15_queen_relief_08_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.84 | 0.078 -> 0.046 |
| m15_reserve_wall_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.54 | 0.060 -> 0.190 |
| m15_roof_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.74 -> 0.86 | 0.049 -> 0.022 |
| m15_room_carpet02_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.11 -> 0.77 | 0.562 -> 0.077 |
| m15_room_carpet03_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.73 -> 0.79 | 0.266 -> 0.076 |
| m15_room_carpet_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.83 | 0.021 -> 0.021 |
| m15_room_floor_02_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.54 -> 0.84 | 0.222 -> 0.041 |
| m15_room_floor_03_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.54 -> 0.77 | 0.221 -> 0.037 |
| m15_room_wall_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.72 | 0.090 -> 0.187 |
| m15_room_wall_02_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.69 | 0.098 -> 0.195 |
| m15_stair_2_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.64 -> 0.63 | 0.213 -> 0.877 |
| m15_stair_bridge_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.67 -> 0.75 | 0.061 -> 0.191 |
| m15_stair_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.79 | 0.056 -> 0.025 |
| m15_stair_section_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.83 | 0.061 -> 0.190 |
| m15_stone_01_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.76 | 0.040 -> 0.040 |
| m15_stone_02_s | map/m15/m15_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.82 | 0.038 -> 0.038 |
| m15_wall_block_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.47 -> 0.70 | 0.256 -> 0.040 |
| m15_wall_building_09_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.71 | 0.131 -> 0.196 |
| m15_wall_edge_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.84 | 0.046 -> 0.046 |
| m15_wall_leaf_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.88 -> 0.62 | 0.015 -> 0.014 |
| m15_wall_leaf_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.90 -> 0.62 | 0.015 -> 0.010 |
| m15_wall_leaf_03_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.89 -> 0.62 | 0.014 -> 0.013 |
| m15_wall_leaf_04_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.88 -> 0.62 | 0.016 -> 0.014 |
| m15_wall_pillar_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.69 | 0.070 -> 0.039 |
| m15_wall_pillar_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.70 | 0.090 -> 0.031 |
| m15_wall_relief_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.36 -> 0.53 | 0.089 -> 0.056 |
| m15_wall_relief_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.45 -> 0.52 | 0.112 -> 0.048 |
| m15_wall_relief_03_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.51 -> 0.52 | 0.238 -> 0.053 |
| m15_wall_relief_05_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.36 -> 0.48 | 0.201 -> 0.080 |
| m15_wall_relief_06_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.59 | 0.265 -> 0.045 |
| m15_wall_relief_07_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.50 -> 0.50 | 0.242 -> 0.051 |
| m15_wall_relief_08_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.50 -> 0.54 | 0.220 -> 0.063 |
| m15_wall_relief_a_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.80 -> 0.38 | 0.086 -> 0.075 |
| m15_wall_relief_a_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.60 -> 0.61 | 0.139 -> 0.096 |
| m15_wall_relief_a_04_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.63 | 0.145 -> 0.074 |
| m15_wall_room_damage_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.84 | 0.052 -> 0.023 |
| m15_wall_room_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.87 | 0.064 -> 0.033 |
| m15_wall_roomwall_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.62 | 0.120 -> 0.028 |
| m15_wall_roomwall_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.65 | 0.123 -> 0.029 |
| m15_wall_roomwall_03_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.44 -> 0.56 | 0.134 -> 0.039 |
| m15_wall_roomwall_04_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.63 | 0.257 -> 0.034 |
| m15_wall_roomwall_05_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.50 -> 0.69 | 0.207 -> 0.049 |
| m15_wall_roomwall_06_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.47 | 0.183 -> 0.025 |
| m15_wall_roomwall_07_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.46 -> 0.56 | 0.195 -> 0.037 |
| m15_wall_roomwall_08_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.45 -> 0.65 | 0.267 -> 0.043 |
| m15_wall_roomwall_09_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.45 -> 0.65 | 0.265 -> 0.043 |
| m15_wall_roomwall_10_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.65 | 0.229 -> 0.055 |
| m15_wall_roomwall_11_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.82 | 0.054 -> 0.023 |
| m15_wall_roomwall_12_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.55 -> 0.49 | 0.147 -> 0.053 |
| m15_wall_roomwall_13_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.50 -> 0.51 | 0.145 -> 0.048 |
| m15_wall_roomwall_14_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.52 | 0.180 -> 0.049 |
| m15_wall_roomwall_15_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.55 -> 0.56 | 0.076 -> 0.044 |
| m15_wall_roomwall_16_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.38 -> 0.70 | 0.545 -> 0.059 |
| m15_wall_section_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.89 -> 0.84 | 0.025 -> 0.186 |
| m15_wall_step_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.80 | 0.063 -> 0.192 |
| m15_wall_stone_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.58 -> 0.73 | 0.026 -> 0.026 |
| m15_wall_stone_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.64 -> 0.74 | 0.038 -> 0.038 |
| m15_wall_stone_03_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.86 | 0.051 -> 0.023 |
| m15_wall_stone_04_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.81 | 0.043 -> 0.043 |
| m15_wall_stone_05_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.77 -> 0.77 | 0.043 -> 0.043 |
| m15_wall_stone_07_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.64 -> 0.74 | 0.038 -> 0.038 |
| m15_wall_stone_08_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.72 | 0.053 -> 0.023 |
| m15_wall_stone_09_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.75 | 0.054 -> 0.054 |
| m15_wall_stone_10_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.64 -> 0.74 | 0.038 -> 0.038 |
| m15_wall_stone_11_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.81 | 0.043 -> 0.043 |
| m15_wall_stone_12_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.72 | 0.053 -> 0.023 |
| m15_wall_tar_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.78 -> 0.82 | 0.220 -> 0.065 |
| m15_wall_white_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.43 -> 0.50 | 0.073 -> 0.042 |
| m15_wall_white_ditch2_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.51 -> 0.77 | 0.425 -> 0.057 |
| m15_wall_white_ditch3_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.79 | 0.399 -> 0.056 |
| m15_wall_white_ditch_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.52 -> 0.80 | 0.140 -> 0.047 |
| m15_wall_window_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.73 -> 0.72 | 0.051 -> 0.181 |
| m15_wall_window_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.64 | 0.182 -> 0.182 |
| m15_wall_window_03_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.63 | 0.160 -> 0.192 |
| m15_wall_window_04_s | map/m15/m15_0003.tpfbhd | spec-to-qloc+demetal | 0.07 -> 0.01 | 0.58 -> 0.62 | 0.109 -> 0.227 |
| m15_wall_window_05_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.47 -> 0.56 | 0.198 -> 0.198 |
| m15_wall_window_06_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.60 | 0.181 -> 0.181 |
| m15_wall_window_07_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.55 | 0.200 -> 0.200 |
| m15_wall_window_08_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.60 | 0.202 -> 0.202 |
| m15_wall_window_09_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.48 -> 0.59 | 0.201 -> 0.201 |
| m15_wall_window_10_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.60 | 0.173 -> 0.205 |
| m15_wall_window_11_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.54 -> 0.62 | 0.178 -> 0.178 |
| m15_wall_wood_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.84 | 0.032 -> 0.032 |
| m15_window_glass_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.71 | 0.290 -> 0.192 |
| m15_window_glass_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.31 -> 0.67 | 0.402 -> 0.215 |
| m15_window_relief_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.84 -> 0.77 | 0.091 -> 0.186 |
| m15_window_relief_02_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.87 -> 0.70 | 0.051 -> 0.180 |
| m15_wood_01_s | map/m15/m15_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.36 -> 0.86 | 0.072 -> 0.041 |
| o5010_s | map/m15/m15_0003.tpfbhd | spec-to-qloc+demetal | 1.00 -> 0.00 | 0.69 -> 0.82 | 0.000 -> 0.192 |
| m10_base_floor_ground_02_s | map/m16/m16_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.84 | 0.132 -> 0.061 |
| m10_grass_03_s | map/m16/m16_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.17 -> 0.20 | 0.101 -> 0.037 |
| m10_grass_04_s | map/m16/m16_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.64 -> 0.22 | 0.362 -> 0.071 |
| m10_grass_05_s | map/m16/m16_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.20 | 0.082 -> 0.049 |
| m10_grass_06_s | map/m16/m16_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.80 -> 0.20 | 0.151 -> 0.022 |
| m16_base_wall_arch_02_s | map/m16/m16_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.72 -> 0.81 | 0.123 -> 0.039 |
| m16_bridge_Board_s | map/m16/m16_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.84 | 0.174 -> 0.068 |
| m16_cliff_02_s | map/m16/m16_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.81 | 0.113 -> 0.052 |
| m16_door_01_s | map/m16/m16_0001.tpfbhd | spec-to-qloc+demetal | 1.00 -> 0.00 | 0.56 -> 0.75 | 0.044 -> 0.192 |
| m16_floor_01_s | map/m16/m16_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.54 -> 0.92 | 0.314 -> 0.064 |
| m16_floor_ground_01_s | map/m16/m16_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.88 | 0.168 -> 0.058 |
| m16_floor_ground_02_s | map/m16/m16_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.58 -> 0.84 | 0.186 -> 0.057 |
| m16_floor_wood_s | map/m16/m16_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.84 | 0.165 -> 0.058 |
| m16_obj_stone_s | map/m16/m16_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.82 | 0.302 -> 0.061 |
| m16_obj_wood_s | map/m16/m16_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.59 -> 0.85 | 0.073 -> 0.042 |
| m16_roof_01_s | map/m16/m16_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.93 | 0.083 -> 0.032 |
| m16_rope_s | map/m16/m16_0002.tpfbhd | demetal | 1.00 -> 0.00 | 0.82 -> 0.82 | 0.031 -> 0.192 |
| m16_section_s | map/m16/m16_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.63 -> 0.94 | 0.150 -> 0.047 |
| m16_stair_s | map/m16/m16_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.95 | 0.144 -> 0.036 |
| m16_staircase_s | map/m16/m16_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.94 | 0.089 -> 0.031 |
| m16_torch_holder_s | map/m16/m16_0003.tpfbhd | spec-to-qloc | 0.83 -> 0.83 | 0.58 -> 0.70 | 0.077 -> 0.046 |
| m16_wall_01_s | map/m16/m16_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.89 | 0.217 -> 0.060 |
| m16_wall_02_s | map/m16/m16_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.76 | 0.204 -> 0.071 |
| m16_wall_base_s | map/m16/m16_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.92 | 0.066 -> 0.037 |
| m16_wall_edge_s | map/m16/m16_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.43 -> 0.94 | 0.122 -> 0.039 |
| m16_wall_plaster_s | map/m16/m16_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.79 | 0.300 -> 0.094 |
| m16_wall_stone_s | map/m16/m16_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.81 -> 0.88 | 0.184 -> 0.051 |
| m17_00_floor_01_s | map/m17/m17_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.50 -> 0.61 | 0.129 -> 0.192 |
| m17_00_floor_02_s | map/m17/m17_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.64 -> 0.72 | 0.037 -> 0.198 |
| m17_00_ground_10_s | map/m17/m17_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.43 | 0.025 -> 0.025 |
| m17_00_rust_01_s | map/m17/m17_0001.tpfbhd | demetal | 1.00 -> 0.00 | 0.36 -> 0.36 | 0.808 -> 0.192 |
| m17_00_table_01 | map/m17/m17_0001.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.35 -> 0.31 | 0.132 -> 0.088 |
| m17_00_wood_01_s | map/m17/m17_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.81 -> 0.69 | 0.031 -> 0.000 |
| m17_00_wood_02_s | map/m17/m17_0002.tpfbhd | demetal | 0.09 -> 0.00 | 0.96 -> 0.96 | 0.192 -> 0.192 |
| m17_00_wood_05_s | map/m17/m17_0002.tpfbhd | demetal | 0.12 -> 0.00 | 0.80 -> 0.80 | 0.192 -> 0.192 |
| m13_N_wall_13_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.73 | 0.188 -> 0.188 |
| m13_N_wall_14_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.79 | 0.198 -> 0.198 |
| m13_N_wall_70_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.77 -> 0.82 | 0.134 -> 0.199 |
| m14_B_floor_10_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.81 | 0.177 -> 0.028 |
| m14_B_pilla_70_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.53 -> 0.77 | 0.137 -> 0.052 |
| m14_B_stair_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.86 | 0.222 -> 0.052 |
| m18_00_Ceiling_01_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.47 -> 0.49 | 0.176 -> 0.038 |
| m18_00_ground_01_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.60 -> 0.65 | 0.149 -> 0.063 |
| m18_00_ground_02_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.60 -> 0.40 | 0.116 -> 0.042 |
| m18_00_wall_01_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.42 -> 0.34 | 0.229 -> 0.091 |
| m18_00_wall_02_s | map/m18/m18_0000.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.49 -> 0.29 | 0.349 -> 0.091 |
| m19_B_Stairs_00_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.35 -> 0.40 | 0.168 -> 0.053 |
| m19_B_Stairs_01_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.62 -> 0.55 | 0.110 -> 0.046 |
| m19_B_floor_02_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.76 -> 0.56 | 0.098 -> 0.041 |
| m19_B_handrail_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.44 | 0.099 -> 0.042 |
| m19_B_metal_01_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.12 -> 0.12 | 0.90 -> 0.69 | 0.000 -> 0.192 |
| m19_B_metal_10_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.51 -> 0.51 | 0.50 -> 0.46 | 0.000 -> 0.192 |
| m19_B_wall_02_dirty_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.82 -> 0.57 | 0.183 -> 0.064 |
| m19_B_wall_03_anC_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.77 -> 0.15 | 0.083 -> 0.028 |
| m19_B_wall_03_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.75 -> 0.55 | 0.046 -> 0.046 |
| m19_break_block_10_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.38 | 0.055 -> 0.028 |
| m19_cliff_10_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.49 | 0.154 -> 0.046 |
| m19_floor_10_s | map/m18/m18_0002.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.39 | 0.066 -> 0.037 |
| m19_Stairs_10_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.68 -> 0.52 | 0.125 -> 0.039 |
| m19_Stairs_10_snow_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.61 -> 0.40 | 0.266 -> 0.061 |
| m19_grave_10_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.66 -> 0.44 | 0.112 -> 0.034 |
| m19_ground_10_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.71 -> 0.33 | 0.055 -> 0.027 |
| m19_ground_10_snow_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.41 -> 0.21 | 0.114 -> 0.029 |
| m19_ground_11_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.73 -> 0.55 | 0.051 -> 0.022 |
| m19_jute_bag_10_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.83 -> 0.52 | 0.031 -> 0.031 |
| m19_obj_c1200_rat_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.79 -> 0.52 | 0.059 -> 0.028 |
| m19_obj_c2500_dirty_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.85 -> 0.54 | 0.089 -> 0.041 |
| m19_rubble_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.69 -> 0.43 | 0.058 -> 0.030 |
| m19_snow_11_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.42 -> 0.35 | 0.339 -> 0.018 |
| m19_staircase_10_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.70 -> 0.50 | 0.115 -> 0.033 |
| m19_wall_13_s | map/m18/m18_0003.tpfbhd | spec-to-qloc | 0.00 -> 0.00 | 0.56 -> 0.50 | 0.131 -> 0.036 |

## Not changed

- **already within tolerance of PTDE** (499): `m10_00_barrel_01`, `m10_00_floor_00`, `m10_00_floor_01`, `m10_00_torch_01`, `m10_00_wall_01`, `m10_00_wall_02`, `m10_00_wall_03`, `m10_00_wall_04`, `m10_01_barrel_01`, `m10_01_cart_01`, `m10_01_chair_01`, `m10_01_church_00`, `m10_01_cloud_01`, `m10_01_cs_floor_01`, `m10_01_cs_handrail_2`, `m10_01_cs_wall_01`, `m10_01_cs_wall_02`, `m10_01_cs_wall_03`, `m10_01_cs_wall_04`, `m10_01_cs_wood`, `m10_01_distant_01`, `m10_01_door_10`, `m10_01_floor_29`, `m10_01_flower_01`, `m10_01_grass_01`, `m10_01_grass_10`, `m10_01_grass_20`, `m10_01_relief02`, `m10_01_statue_02`, `m10_01_wall_20`, `m10_01_wall_21`, `m10_01_wall_23`, `m10_01_wall_25`, `m10_01_wall_26`, `m10_01_wall_27`, `m10_01_wall_28`, `m10_01_wall_29`, `m10_01_wall_31`, `m10_01_wall_32`, `m10_01_wall_34`, `m10_01_wood_01`, `m10_altar`, `m10_back_ground`, `m10_base_dome_stone`, `m10_base_dome_wall`, `m10_base_floor_01`, `m10_base_floor_ground_01`, `m10_base_floor_ground_02`, `m10_base_section`, `m10_base_wall_01`, `m10_base_wall_02`, `m10_base_wall_03`, `m10_base_wall_arch_02`, `m10_base_wall_arch_03`, `m10_base_wall_arch`, `m10_base_wall_stone`, `m10_cliff_01`, `m10_door_01`, `m10_door_02`, `m10_door_m3300`, `m10_floor_block`, `m10_floor_bone`, `m10_floor_cobble`, `m10_floor_dirt`, `m10_grass_03`, `m10_grass_04`, `m10_grass_05`, `m10_grass_06`, `m10_grass_08`, `m10_grass_10`, `m10_grass_11`, `m10_grave_01`, `m10_grave_02`, `m10_ivy_01`, `m10_relief_arch`, `m10_relief_horse`, `m10_relief_venus`, `m10_roof_01`, `m10_roof_03`, `m10_roof_04`, `m10_roof_05`, `m10_roof_06`, `m10_roof_edge`, `m10_section_01`, `m10_stair_01`, `m10_stair_bridge`, `m10_tree_01`, `m10_wall_Pattern_01`, `m10_wall_Pattern_02`, `m10_wall_Pattern_03`, `m10_wall_Pattern_04`, `m10_wall_building_01`, `m10_wall_building_02`, `m10_wall_building_03`, `m10_wall_building_04_eda`, `m10_wall_building_04`, `m10_wall_building_05`, `m10_wall_building_06`, `m10_wall_building_08`, `m10_wall_building_09`, `m10_wall_building_16`, `m10_wall_building_17`, `m10_wall_building_19`, `m10_wall_building_20`, `m10_wall_building_21`, `m10_wall_stone`, `m11_block_snow02`, `m11_block_snow`, `m11_block`, `m11_bridge_Board`, `m11_bridge_Pillar`, `m11_bush_03_top`, `m11_cliff_01`, `m11_concrete_02`, `m11_door_01`, `m11_floor_bridge`, `m11_floor_cobble`, `m11_floor_tile`, `m11_floor_underground`, `m11_floor_wood`, `m11_gravestone`, `m11_obj_barrel`, `m11_obj_wood`, `m11_pulpit`, `m11_roof_underground`, `m11_roof`, `m11_stair_spiral_pillar`, `m11_stair_spiral_top`, `m11_stair`, `m11_statue_01`, `m11_wall_arch_01`, `m11_wall_inner`, `m11_wall_stone_snow_02`, `m11_wall_stone_snow`, `m11_wall_stone`, `m11_wall_tower_02`, `m11_wall_underground_01`, `m11_wall_underground_02`, `m11_wall_underground_03`, `m12_00_cliff_01`, `m12_00_demonsword`, `m12_00_tombstone_01`, `m12_00_tombstone_10`, `m12_00_wall_01`, `m12_00_wall_03`, `m12_00_wall_04`, `m12_00_wall_05`, `m12_00_wall_07`, `m12_00_wood_02`, `m12_dcl_m12_00_brickfloor_01`, `m12_dlc_B_root_00`, `m12_dlc_B_wall_04`, `m12_dlc_B_wall_05`, `m12_dlc_B_wll_00`, `m12_dlc_B_wll_01`, `m12_dlc_B_wll_02`, `m12_dlc_B_wll_03`, `m12_dlc_N_wall_01`, `m12_dlc_N_wall_03`, `m12_dlc_N_wall_04`, `m12_dlc_N_wall_05`, `m12_dlc_arch_02`, `m12_dlc_floor_stone_02`, `m12_dlc_floor_wood_carving`, `m12_dlc_ground_00`, `m12_dlc_ground_01`, `m12_dlc_ground_02`, `m12_dlc_handrail_01`, `m12_dlc_m10_base_stair`, `m12_dlc_m15_dead_leaf_base`, `m12_dlc_m15_dead_leaf`, `m12_dlc_obj_firewood`, `m12_dlc_obj_log`, `m12_dlc_obj_wood_carving`, `m12_dlc_obj_wood`, `m12_dlc_ranking_board`, `m12_dlc_stair_01`, `m12_dlc_ston_statu`, `m12_dlc_torch_holder`, `m12_dlc_tree_00`, `m12_dlc_tree_01`, `m12_dlc_wall_arch_01`, `m12_dlc_wall_arch_02`, `m12_dlc_wall_arch_03`, `m12_dlc_wall_arch_04`, `m12_dlc_wall_arch_05`, `m12_dlc_wall_arch_06`, `m12_dlc_wall_arena_03`, `m12_dlc_wall_arena_04`, `m12_dlc_wall_arena_05`, `m12_dlc_wall_arena_06`, `m12_dlc_wall_arena_08`, `m12_dlc_wall_arena_11`, `m12_dlc_wall_brck_02`, `m12_dlc_wall_indoor`, `m12_dlc_wall
- **not RC4 (BC7)** (38): `m10_00_arch_01_s`, `m10_00_body_01_s`, `m10_00_dust_02_s`, `m10_00_floor_00_s`, `m10_00_sludge_01_s`, `m10_00_wall_01_s`, `m10_00_wall_02_s`, `m10_00_wall_03_s`, `m10_00_wall_04_s`, `m10_01_wall_20_s`, `m10_decal_water_dust_s`, `m12_dlc_m10_01_grass_10`, `m14_sirobeta_00_s`, `m15_queen_curtain_02_s`, `m16_decal_bone_w_s`, `m17_00_crystal_01_s`, `m17_00_crystaltree_01_s`, `m17_00_crystaltree_02_s`, `m17_00_floor_00_s`, `m17_00_ground_01_s`, `m17_00_light_01_s`, `m17_00_pillar_01_s`, `m17_00_stair_02_s`, `m17_00_wall_02_s`, `m17_chapel_floor_02_s`, `m17_stair_2_01_s`, `m17_wall_relief_03_s`, `m17_wall_white_01_s`, `m18_Lit_Black_s`, `m18_floor_03_s`, `m18_floor_03_white_s`, `m18_stair_01_s`
- **already within tolerance of PTDE (same bytes as an earlier copy)** (36): `m10_01_wall_32_L`, `m10_base_floor_ground_02`, `m10_base_section`, `m10_floor_cobble_add`, `m10_grass_10`, `m10_staircase`, `m10_wall_building_02`, `m10_wall_building_03`, `m10_wall_building_16`, `m11_floor_bridge`, `m12_dcl_m12_00_brickfloor_01`, `m12_dlc_B_wall_04`, `m12_dlc_B_wall_05`, `m12_dlc_B_wll_01`, `m12_dlc_arch_02`, `m12_dlc_ground_01`, `m12_dlc_ground_02`, `m14_B_wall_09`, `m14_N_ground_06`, `m14_N_wall_12`, `m15_cliff_03`, `m15_entrance_wall_01`, `m15_entrance_wall_02`, `m15_entrance_wall_05`, `m15_floor_stone_02`, `m15_floor_stone_11`, `m15_floor_stone_12`, `m15_floor_wood`, `m15_wall_stone_07`, `m15_wall_stone_09`, `m15_wall_stone_10`, `m15_wall_stone_11`, `m15_wall_stone_12`, `m15_wall_white_01`, `m16_cliff_01`
- **no PTDE pair** (29): `m10_01_wall_24`, `m10_base_floor_ground_02_02`, `m10_base_floor_ground_02_w`, `m10_sky_02`, `m10_wall_building_00`, `m13_N_wall_01_skull`, `m14_B_floor_09`, `m14_B_wall_75`, `m14_B_wall_76`, `m14_N_ground_07`, `m15_1_sky`, `m15_entrance_floor_00`, `m15_floor_tar_01`, `m15_roof_00`, `m15_wall_stone_00`, `m16_floor_01_w`, `m16_floor_ground_00`, `m16_floor_ground_01_w`, `m16_obj_stone_w`, `m16_section_w`, `m16_stair_w`, `m16_staircase_w`, `m16_wall_01_w`, `m16_wall_02_w`, `m16_wall_base_w`, `m16_wall_stone_w`, `m17_00_floor_06`, `m18_00_wall_00`, `m19_B_floor_05`
- **kept: true-metal veto list** (26): `m11_torch_holder_s`, `m12_00_demonsword_s`, `m12_00_swords_s`, `m12_dlc_obj_chain_s`, `m12_dlc_torch_holder_s`, `m12_dlc_vsmap_lattice_s`, `m13_obj_lantern_s`, `m13_saw_01_s`, `m15_bronze_s`, `m15_engine_01_s`, `m15_fence_01_s`, `m15_furniture_chandelier_s`, `m15_gold_s`, `m15_lattice_s`, `m15_obj_chain_01_s`, `m15_pendulum_frame_01_s`, `m16_torch_holder_s`, `m17_00_gear_01_s`, `m17_00_gear_02_s`, `m19_B_metal_00_s`, `m19_B_metal_10_s`, `m19_chain_10_s`, `m19_torch_holder_s`
- **no PTDE spec map** (17): `m10_01_church_00_s`, `m10_01_dirt_01_s`, `m10_01_distant_01_s`, `m10_cliff_01_s`, `m10_roof_01_s`, `m10_wall_building_01_s`, `m10_wall_building_02_s`, `m10_wall_building_03_s`, `m10_wall_building_16_s`, `m10_wall_stone_s`, `m15_cloth_01_s`, `m15_floor_tar_01_s`, `m15_floor_top_01_s`, `m15_tree_02_s`, `m19_Andre_s`
- **smith tools: left as they are (user decision)** (13): `m10_smith_tools_01`, `m10_smith_tools_03`, `m10_smith_tools_04`, `m10_smith_tools_05`, `m11_smith_tools`, `m12_smith_tools_01`, `m12_smith_tools_04`, `m12_smith_tools_05`, `m15_smith_tools_01`, `m15_smith_tools_04`, `m15_smith_tools_05`, `m15_smith_tools_06`
- **no PTDE pair (same bytes as an earlier copy)** (7): `m10_01_wall_24`, `m10_wall_building_01`, `m14_B_floor_10`, `m14_B_wall_00`, `m15_entrance_floor_01`, `m15_wall_stone_01`
- **PTDE pair from another block** (5): `m15_tree_01`, `m15_tree_04`, `m19_bg_shaft_10`
- **smith tools: left as they are (user decision) (same bytes as an earlier copy)** (3): `m10_smith_tools_01`, `m10_smith_tools_03`, `m10_smith_tools_05`
- **encode left it byte-identical** (2): `m12_00_swords`, `m18_AO`
- **unsupported format other (    )** (1): `m12_dlc_handrail_01`
- **true metal** (1): `m15_queen_door_01`

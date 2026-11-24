# Release 1.0 — payload / installer contract

Shared between the payload lane (A), the installer lane (B) and the verifier (C).

## Layout (all on D:, never C: — C: has ~15 GB free)

```
dsrr shader mod/
  installer/                 # lane B: installer source (C#, committed to git)
  release/                   # gitignored, generated
    DSRR-Setup/              # the shippable folder (zip this)
      Setup.exe              # lane B output (self-contained single-file, win-x64)
      payload/
        manifest.json        # lane A
        files/<game-relative path>   # lane A: exact bytes, mirrors the game root layout
        redist/vc_redist.x64.exe     # lane A, only if a dependency needs it
```

## manifest.json

```json
{
  "schema": 1,
  "modName": "Dark Souls Re-Remastered Shader Mod",
  "version": "1.0.0",
  "steamAppId": 570940,
  "game": {
    "exe": "DarkSoulsRemastered.exe",
    "knownExeSha256": ["<sha256 of the exe this was built against>"]
  },
  "components": [
    {
      "id": "full",
      "name": "Full mod (all effects)",
      "description": "...",
      "files": [
        { "path": "dsr_dlaa.dll", "size": 2550784, "sha256": "...", "kind": "dll|ini|shader|mtd|map|parts|obj|param|loader" }
      ]
    }
  ],
  "redist": [
    { "id": "vcredist_x64", "file": "redist/vc_redist.x64.exe", "args": "/install /quiet /norestart",
      "detect": { "registry": "HKLM\\SOFTWARE\\Microsoft\\VisualStudio\\14.0\\VC\\Runtimes\\x64", "value": "Installed", "minBld": 0 } }
  ]
}
```

- `path` uses forward slashes, relative to the game root; the file lives at `payload/files/<path>`.
- Option 2 will be a second entry in `components` later. Installer must handle N components; a component
  with `"available": false` is shown disabled ("coming soon").
- `.ini` files with `"kind": "ini"`: if the user already has that ini, the installer still overwrites it
  but backs up the old one (same as every other file).

## Install semantics (lane B implements, lane C verifies)

1. Every file the installer will overwrite is first copied to `<game>/dsrr_backup/<yyyyMMdd-HHmmss>/<path>`.
2. A receipt `<game>/dsrr_install.json` lists component, version, installed files + sha256, backed-up files,
   and files that were newly created (no previous file) so uninstall deletes them.
3. Uninstall restores backups, deletes newly created files, removes the receipt.
4. After copying, every installed file's sha256 is re-checked against the manifest.

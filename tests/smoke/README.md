# ALE smoke tests

Batch checks for the Aseprite-extension scripting surface and the two
extensions exercised in the README status table. Run from the repo root:

    bash tests/smoke/run_smoke.sh [path-to-libresprite]

Needs the extensions installed under `~/.config/libresprite/extensions/`
(overrides: `PE_EXT`, `MP_DIR`). Fixtures are generated into a temp dir
with PIL. Exit code is nonzero if any check fails.

Scripts:

- `pe_generation.lua`: golden fire/rain generation, cross-checked
  pixel-identical against Aseprite.
- `pe_all_presets.lua`: all 18 built-in presets plus the sprite stamp
  renderer. Asserts exact opaque-pixel counts (goldens); see the note
  in that file before refreshing them.
- `pe_user_store.lua`: preset save, list, export, import, delete.
- `mp_graffiti.lua`: GraffitiMode drips/specks, Frame-object `newCel`,
  and drips below a trimmed cel.
- `mp_modes.lua`: every Magic Pencil mode's `Process` with per-mode
  outcome assertions.
- `dialog_matrix.lua`: dialog widgets and `modify`, `Color` short
  keys, frame number conversion, image helpers, timer, filesystem.

## Maintenance

- Any change to `src/app/script/`, the Lua dialog code, or
  extension-facing behavior runs this suite and updates it in the same
  change.
- Golden counts change only with matching output produced in both
  engines, never by copying the new ALE number alone.
- New extension-facing APIs get a case here before the change counts
  as done.

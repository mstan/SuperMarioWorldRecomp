# Simultaneous co-op patch

`smw_coop.ips` is an IPS delta generated from the user-supplied
`super_mario_world_co-op_hack.rar`. It contains the co-op hack's changed bytes,
but not a complete stock or patched ROM. The archive itself and its patched ROM
are not distributed by this project.

## Hack attribution

This build uses **Super Mario World - 2 Player Simultaneous Co-op Hack**:

- **Noobish Noobsicle** - creator of the original SMW co-op hack
- **Bloony Fox** and **NesDraug** - developed it into the full hack used here

Source and original credits:
[Romhack Plaza - Super Mario World - 2 Player Simultaneous Co-op Hack](https://romhackplaza.org/romhacks/super-mario-world-2-player-co-op-hack-snes/).
This project is not affiliated with or endorsed by the hack authors.

Patch provenance:

- Input: canonical unheadered Super Mario World (USA), 524,288 bytes
- Input SHA-256: `0838e531fe22c077528febe14cb3ff7c492f1f5fa8de354192bdff7137c27f5b`
- Output: headerless simultaneous co-op ROM, 1,048,576 bytes
- Output SHA-256: `054af32f70b9955a508e8603b5448f654eb9915c251612f7d1edbdfe6cf15ea1`
- Output CRC32: `05D84AE1`

At runtime, the co-op executable verifies the original stock ROM and applies the guarded IPS to its in-memory cartridge. It never writes a patched ROM beside the executable. Generation reads the original image and uses the engine image-overlay declaration for the same guarded patch.

Regenerate the IPS only from the exact local inputs:

```text
python tools/create_ips.py --source smw.sfc \
  --target "Super Mario World Co-op Hack.smc" \
  --out recomp/coop/smw_coop.ips \
  --expect-source-sha256 0838e531fe22c077528febe14cb3ff7c492f1f5fa8de354192bdff7137c27f5b \
  --expect-target-sha256 054af32f70b9955a508e8603b5448f654eb9915c251612f7d1edbdfe6cf15ea1
```

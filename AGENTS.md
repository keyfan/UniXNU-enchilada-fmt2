# Device repository: OnePlus 6 (enchilada / SDM845) — format 2 migration draft

This repository owns the board description. Shared SoC support lives in
`../UniXNU-sdm845-common` (draft); kernel sources live in UniXNU.

## Rules

- `scripts/package.sh` is a byte-identical copy of `templates/package.sh` in
  the UniXNU checkout. Never edit it; change `board.toml` instead.
- Component IDs are catalog IDs from UniXNU `components.toml`. `Adreno650` is
  the one device-local component: it resolves from `drivers/Adreno650`.
- Every value added to `board.toml` gets a source comment: `[LOCAL]` measured
  on this unit, `[PORT]` a same-SoC community port, `[MU]` Mu-Silicium,
  or a document reference.
- The kernel command line has a 1000-byte ceiling (DarwinBoot copies it into a
  1024-byte buffer).
- No serial number, IMEI or per-unit identifier in this repository.

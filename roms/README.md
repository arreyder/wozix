# roms/ (git-ignored except this file and manifest.json)

* `manifest.json` - MAME ROM identities (size, CRC32, SHA1) and pinned
  sources. No ROM bytes.
* `mame/<set>/` - installed romset used by MAME (`-rompath roms/mame`),
  written by `make roms`.
* `downloads/cache/<sha256>` - pinned vendor downloads.
* `dumps/` - images from the owner's machine (`a2romdump assemble`);
  files named after a MAME ROM are preferred over downloads.

Never commit anything else here. Investigation and provenance:
`docs/references/roms.md`.

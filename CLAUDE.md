# duke3d-vamped — project rules

## Language

All documentation and code comments must always be written in US English,
regardless of what language the request was made in. Chat/prompt replies,
however, should be in the same language the prompt was written in.

## The hardware directory is ALWAYS cleaned up, and the binary is ALWAYS the latest

Folder on the Amiga: `Personal:Games/Duke3D_Vamped/`


- **`duke3d` must be the latest built binary.** Once a measurement is done
  and accepted: copy the winning build over `duke3d`. No "prev" copy is
  kept — the control arm lives in the binary itself via its runtime flag
  (e.g. `DUKESLOPEROW=0`), so an old binary adds nothing.
- **Delete after every session:** every suffixed test binary
  (`duke3d.<suffix>`), every `log.*`, every run script (`*.s` that just
  launches a test binary), and every `shot*.tga`.
- **Keep:** game data and generated assets (`DUKE3D.GRP`, `DUKE.RTS`,
  `TABLES.DAT`, `duke3d.hdt*`, `duke3d.msc*`), `duke3d.cfg`, `duke3d.info`,
  `demo1.dmo` (the benchmark suite), save files, tool binaries
  (`sheetpack.amiga`), and the asset-swap scripts (`hdton.s`/`hdtoff.s`/
  `msc1x.s`/`mschd.s`).
- **`ENV:` gets cleaned up too:** `Delete ENV:<NAME>` for every DUKE* flag a
  run set (`Unset` doesn't work on this machine). Verify with
  `List ENV: PAT=DUKE#?` before the next run — a leftover flag silently
  changes the configuration.

Measurement results are preserved in `tasks/`, not as binaries and logs on
the Amiga.

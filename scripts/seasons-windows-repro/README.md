# Seasons on Windows hardware (Thema 330, step 10)

The scripts behind `docs/seasons-windows-2026-12-10.md`. They were written for NN-WS03 and keep its paths
(`F:\hw330f` = the build tree with `deploy\Editor`, `deploy\EditorOld`, `proj40`, the scratch output); change the
paths at the top of each file for another machine. They are test setup, not engine code.

| File | What it does |
|---|---|
| `fetch.py` | Pulls the Mountains/Grassland/Forest arrays from the EngineContent server over SFTP into a deploy's `EngineContent/Textures/Landscape` (the headless dump skips the SFTP probe, so nothing downloads by itself). Credentials come from the gitignored `cmake/EngineContentCredentials.cmake`; resumable, pipelined. Needs `paramiko`. |
| `derive_old.py` | Old-layout array (4 x V + 1 slices) from a season-block array (blocks x V + 1): the control for "Summer old against new". |
| `cap.ps1` | One headless `HE_DUMP_*` frame on a backend (`-Rhi`), private `HE_CONFIG_DIR`, kills the editor a few seconds after "frame dumped". |
| `ab.ps1` | Summer, shipped season material + new arrays (`new`, twice) against pre-ship material + old arrays (`old`), per backend and group. |
| `seasons.ps1` | The four seasons per backend and group (native), Mountains also over RVT pages, plus the live Summer -> Winter switch (`HE_DUMP_SEASONTO`). Clouds off with `HE_DUMP_CLOUDMODE=0`. |
| `set_season.py`, `fly.ps1`, `flights.ps1`, `flights_nofar.ps1` | The tile world: a copy of a 40 km project, the Sky's season written into its scene (and the Terrain bound to the Mountains season material), `he_flythrough.py` frames, far image on / off (`HE_LS_FAR=0`). |
| `cmp.py`, `xb.py`, `xbf.py`, `far.py`, `sheet.py` | Pixel counts, backend-against-Vulkan tables, far image on against off, contact sheets. |

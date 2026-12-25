# Bishi Bashi Special (port Switch)

Static recompilation PS1 *Bishi Bashi Special* (SLES-02537, PAL) untuk Switch, author Javscode.
Framework: [mstan/psxrecomp](https://github.com/mstan/psxrecomp) commit `379565a6` + `patches/psxrecomp-switch.patch`.
Pengguna berbahasa Indonesia; jawab dalam bahasa Indonesia.

## Aturan
- Jangan pernah commit disc, BIOS, `generated/`, NRO, atau `psxrecomp/`. NRO berisi kode terjemahan dari disc:
  hanya untuk konsol sendiri, repo harus **private**.
- Token GitHub hanya ada di `github.txt` di SD card. Jangan ditanam di NRO, log, atau arsip.
- Renderer Switch wajib **deko3d**.
- CPU boost mati secara default: game lancar di 1020 MHz CPU / 307 MHz GPU (diuji di hardware).
- Jangan menulis ke Switch pengguna tanpa diminta.

## Peta kode
- `src/bbs_menu.c` menu utama, menu in-game (PLUS+MINUS), setting, teks FPS, musik menu
- `src/bbs_update.c` update dari GitHub Releases
- `src/bbs_input.c` satu Joy-Con per pemain, routing multitap, kombinasi tombol
- `switch/deko3d/` renderer; `switch/switch_platform.c` lapisan Horizon (log, path, thread)
- `tests/dk_shim/` pengganti deko3d di atas OpenGL untuk uji di PC
- `VERSION` versi (NACP dan pembanding update)
- Perubahan pada `psxrecomp/` harus dimasukkan lagi ke `patches/psxrecomp-switch.patch`

## Build dan uji
Lihat README. Uji PC: build dengan `-DBBS_DEKO3D_SHIM=ON`.
Variabel: `BBS_NO_MENU=1` lewati menu, `BBS_PAD_FILE=<file>` input terskrip, `BBS_PAL=1` kecepatan PAL asli,
`BBS_CPU_BOOST=<MHz>`, `BBS_UPDATE_API` / `BBS_UPDATE_TARGET` (hanya build PC, untuk server tiruan).
Di Switch, variabel bisa diisi lewat `environment.txt` di folder game.

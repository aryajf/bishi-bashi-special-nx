# Bishi Bashi Special — Nintendo Switch

Port by **Javscode**, versi 1.0.0. Static recompilation game PS1 *Bishi Bashi Special* (Europe, SLES-02537)
dengan renderer deko3d, 1080p, dan multitap 4 pemain (satu Joy-Con tiap pemain).

> **Untuk pemakaian pribadi.** Repo ini tidak berisi disc atau BIOS. File `.nro` hasil build memuat kode yang
> diterjemahkan dari disc Anda, jadi jangan dibagikan dan biarkan repo tetap **private**.

## Pasang di Switch
Salin folder `output/switch/bishi-bashi-special-nx/` ke `sdmc:/switch/`, lalu buka lewat Homebrew Menu.
Buka Homebrew Menu dengan menahan **R** saat membuka sebuah game (bukan dari Album), supaya memori cukup.

## Kontrol
| Aksi | Tombol |
|---|---|
| Menu utama | stik / D-pad, tombol kanan (A) = pilih, tombol bawah (B) = kembali, atau sentuh layar |
| Menu di dalam game | **PLUS + MINUS** bersamaan |
| Layar pengaturan controller | tahan START 2 detik |
| Ganti mode gambar (16:9 / 4:3) | tahan SELECT 1 detik |

Dengan Joy-Con miring satu per pemain, PLUS dan MINUS ada di dua Joy-Con berbeda: tekan bersamaan.

## Setting
Show/hide FPS, dynamic resolution, resolusi handheld, resolusi docked (240p–1080p), musik menu utama.
Tersimpan di `bbs-settings.txt` di folder game.

## Update game dari menu utama

Menu **UPDATE GAME** mengunduh file `.nro` dari **GitHub Release terbaru** repo ini.

### 1. Buat token GitHub (sekali saja)
1. Masuk ke github.com, klik foto profil → **Settings** → **Developer settings** (paling bawah).
2. **Personal access tokens** → **Fine-grained tokens** → **Generate new token**.
3. Isi nama (misalnya `switch-bishi`) dan masa berlaku.
4. **Repository access** → **Only select repositories** → pilih `bishi-bashi-special-nx` saja.
5. **Permissions** → **Repository permissions** → **Contents** → **Read-only**. Yang lain biarkan.
6. **Generate token**, lalu salin (diawali `github_pat_`). Token hanya ditampilkan sekali.

### 2. Simpan token di SD card
Buat file teks `github.txt` di `sdmc:/switch/bishi-bashi-special-nx/`:

```
token=github_pat_ISI_TOKEN_ANDA
repo=aryajf/bishi-bashi-special-nx
```

Pastikan namanya bukan `github.txt.txt`. Jangan commit file ini dan jangan kirim ke siapa pun.
Kalau token bocor, hapus di halaman token GitHub lalu buat yang baru.

### 3. Rilis versi baru
1. Naikkan angka di file `VERSION` (misalnya `1.0.1`), build ulang.
2. Di repo GitHub: **Releases** → **Draft a new release**.
3. **Choose a tag** → ketik `v1.0.1` → *Create new tag*.
4. Lampirkan `bishi-bashi-special-nx.nro`, lalu **Publish release** (jangan centang pre-release).
5. Di Switch: menu utama → **UPDATE GAME** → A untuk mengunduh → tutup dan buka lagi game.

Tag harus lebih besar dari versi yang terpasang. File lama disimpan sebagai `.nro.bak`: kalau versi baru
bermasalah, hapus `.nro` lalu hilangkan akhiran `.bak`.
Yang diperbarui hanya `.nro` (termasuk gambar dan musik menu). Kalau `game.toml` atau `mods/` berubah,
salin manual.

| Pesan di layar | Artinya |
|---|---|
| FILE github.txt BELUM ADA | langkah 2 belum dilakukan |
| TOKEN SALAH ATAU KEDALUWARSA (401) | buat token baru |
| ...(404) | belum ada release, nama repo salah, atau token tidak diberi akses ke repo itu |

## Build dari source
Di Linux/WSL dengan [devkitPro](https://devkitpro.org/) (`switch-dev switch-sdl2 switch-mesa
switch-libdrm_nouveau switch-curl switch-mpg123 uam`).

```bash
git clone https://github.com/mstan/psxrecomp && cd psxrecomp
git checkout 379565a6 && git submodule update --init --recursive
patch -p1 < ../patches/psxrecomp-switch.patch && cd ..

mkdir -p disc && cp "/path/ke/Bishi Bashi Special (Europe)."{bin,cue} disc/
python3 psxrecomp/psxrecomp_cli.py generate --disc "disc/Bishi Bashi Special (Europe).cue"

export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/portlibs/switch/bin:$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
aarch64-none-elf-cmake -S . -B build-switch -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 \
  -DPSX_SDL_BACKEND=SDL2 -DPSX_SDL3_FETCH=OFF -DPSX_DEBUG_TOOLS=OFF -DPSX_NETPLAY=OFF \
  -DPSX_RECOMP_UI=OFF -DPSX_ENABLE_VULKAN=OFF
ninja -C build-switch
tools/package_switch.sh --with-disc build-switch output
```

Gambar menu, musik, dan ikon dibuat dari `main-menu.png`, `main-menu.mp3`, `cover-art.png` dengan
`tools/make_art.sh` (perlu ImageMagick). Tulisan versi pada gambar menu adalah bagian dari gambar:
ganti `main-menu.png` kalau ingin angkanya ikut berubah.

Lisensi framework psxrecomp: PolyForm Noncommercial.

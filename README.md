# Kretsa

A two-deck DJ application for the Sega Saturn, styled after 2000s software
instruments and DJ tools, drawn as Saturn pixel art.

Targets: real Saturn + Satiator + 4 MB RAM cart, and Mednafen with the 4 MB
cart. See [docs/targets.md](docs/targets.md) and [docs/design.md](docs/design.md).

## Layout

| Path | What |
|---|---|
| `src/` | Saturn program (C, libyaul) |
| `cmake/` | SH-2 toolchain file, disc-image (IP.BIN/ISO/CUE) rules |
| `disc/` | Static files for the disc root |
| `tools/trackconv.py` | MP3 to Saturn track library converter (Python 3.10+, ffmpeg) |
| `tools/satdj/` | ID3 + Traktor-analysis readers, ADPCM codec, on-disc formats |
| `tools/toolchain/setup-wsl.sh` | Builds the SH-2 GCC + libyaul in WSL |
| `tools/run-mednafen.sh` | Launches a disc image in Mednafen with the 4 MB cart |
| `tracks/overrides.json` | Metadata/cover corrections applied on top of MP3 tags |
| `source-tracks/`, `tracks/covers/` | Your music and cover art (git-ignored) |
| `library/` | Generated track library (git-ignored) |

## One-time setup (Windows)

1. **WSL toolchain.** In WSL Ubuntu, install the packages listed at the top
   of `tools/toolchain/setup-wsl.sh`, then run it. It builds
   `/opt/tool-chains/sh2eb-elf` (GCC 14, binutils 2.44, libyaul and its tools).
2. **Mednafen:** `winget install MednafenTeam.Mednafen`, then put a Saturn
   BIOS (`mpr-17933.bin` US/EU or `sega_101.bin` JP) in Mednafen's
   `firmware` folder.
3. **CLion:**
   - *Settings → Build, Execution, Deployment → Toolchains → + → WSL*, and
     keep its name **WSL**.
   - Right-click `CMakeLists.txt` → *Load CMake Project*. The preset
     **Saturn Debug (WSL)** appears as a profile.
   - Pick the **Kretsa (Mednafen)** run configuration and press Run. It
     builds `kretsa.elf` → `IP.BIN` → `kretsa.iso/.cue` and boots it.

## Building the track library

```powershell
python tools/trackconv.py source-tracks --preview build/preview
```

BPM, beatgrid, key, autogain and cue points/loops come from Traktor's
analysis stored inside the MP3s (ID3 `PRIV:TRAKTOR4`). Without it, only the
`TBPM` tag is used and the grid is unknown. Formats are documented in
`tools/satdj/adpcm.py` and `tools/satdj/dbformat.py`.

## Command-line build (WSL)

```bash
cmake --preset saturn-debug && cmake --build --preset saturn-debug
tools/run-mednafen.sh cmake-build-saturn-debug/kretsa.cue
```

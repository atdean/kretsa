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
| `tools/build-and-run.ps1` | Builds in WSL and launches the result (CLion's Run button) |
| `tools/run-mednafen.sh` | Launches a disc image in Mednafen with the 4 MB cart |
| `tools/verify_playback.py` | Checks a Mednafen recording of the self-test build against the track |
| `tools/mockup/` | UI drawing code: mockup renderer, and `build_ui.py`, which generates the Saturn's panels, palette and fonts at build time |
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
3. **CLion:** pick the **Kretsa (Mednafen)** run configuration and press Run.
   It runs `tools/build-and-run.ps1`: build in WSL, then boot the disc in
   Mednafen. It needs no CLion toolchain.

   For code completion and navigation, also load the CMake project (optional):
   - *Settings → Build, Execution, Deployment → Toolchains → + → WSL*, and
     keep its name **WSL**.
   - Right-click `CMakeLists.txt` → *Load CMake Project*, and enable the
     **Saturn Debug (WSL)** profile in place of the default *Debug* one.
## Building the track library

```powershell
python tools/trackconv.py source-tracks --preview build/preview
```

BPM, beatgrid, key, autogain and cue points/loops come from Traktor's
analysis stored inside the MP3s (ID3 `PRIV:TRAKTOR4`). Without it, only the
`TBPM` tag is used and the grid is unknown. Formats are documented in
`tools/satdj/adpcm.py` and `tools/satdj/dbformat.py`.

## Using it (current build)

Boots into the two-deck screen with tracks 1 and 2 loaded. Pad 1 controls the
deck whose letter is lit:

| Button | Does |
|---|---|
| Y | switch deck |
| A / B | play-pause / back to start |
| Start | sync tempo to the other deck (tempo only, not phase) |
| Left/Right, L/R | pitch ±0.1 %, ±1 % |
| X | pitch 0 |
| Z + Left/Right | crossfader |
| Up/Down, C | pick a track, load it |

How `src/deck.c` plays a track: CD → (background reads, SH-2 DMA) → 2 MB cart
ring per deck → (ADPCM decode on the SH-2) → work RAM → (SCU DMA) → ring
buffers in sound RAM → two SCSP slots per deck, which do pitch and level.
All of it runs from the VBlank interrupt, so slow UI code can't starve it.

### Automated playback checks

Self-test builds play a fixed script; record them in Mednafen and compare with
a reference decode. 1 = one deck (pitch, seek, pause), 2 = two decks
(crossfader, sync, mix). 3 presses buttons on a schedule; check its end state
by eye (see `pad_script()` in `src/main.c`).

```bash
cmake --preset saturn-debug -B build/selftest2 -DKRETSA_SELFTEST=2 && cmake --build build/selftest2
mednafen -ss.cart extram4 -sound.volume 0 -soundrecord rec.wav build/selftest2/kretsa.cue   # ~45 s (~70 s for 1), then quit
python3 tools/verify_playback.py rec.wav library/TRACKS/T000.ADP --deck-b library/TRACKS/T001.ADP   # no --deck-b for 1
```

`-DKRETSA_BENCH=ON` boots into `src/bench.c` instead: timings for moving data
between CD, cart, work RAM and sound RAM. Worth running on real hardware.

## Command-line build (WSL)

```bash
cmake --preset saturn-debug && cmake --build --preset saturn-debug
tools/run-mednafen.sh cmake-build-saturn-debug/kretsa.cue
```

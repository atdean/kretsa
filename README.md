# Kretsa

A two-deck DJ application for the Sega Saturn, styled after 2000s software
instruments and DJ tools, drawn as Saturn pixel art.

<img src="docs/screenshot.png" width="704" alt="Kretsa running in Mednafen: two beat-synced decks with scrolling waveforms, hot cues and a running loop, the mixer between them, effects along the top and the track list below">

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
| `tools/check_grids.py` | Compares the beatgrids with the kicks in the music |
| `tools/dsp/eq.py` | The mixer's EQ and filter: DSP assembler, simulator and tables |
| `tools/dsp/fx.py` | The effects: their DSP programs, models and knobs; writes the header the build uses |
| `tools/verify_fx.py` | Checks a recording of the effects self-test against the models |
| `tools/verify_eq.py` | Checks a recording of the EQ self-test against the simulation |
| `tools/verify_jumps.py` | Checks a recording of the jump self-test: timing, gaps, beats |
| `tools/verify_loops.py` | Checks a recording of the loop self-test, joins included |
| `tools/verify_loading.py` | Checks a recording of the loading self-test for gaps and damage |
| `tools/verify_playback.py` | Checks a Mednafen recording of the self-test build against the track |
| `tools/mockup/` | UI drawing code: `build_ui.py` generates the Saturn's panels, sprites, palette and fonts at build time; `render_mockup.py` shows the result with your library on the PC |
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
`TBPM` tag is used and the grid is unknown. `--art-only` redraws the covers of a
library already converted, without encoding the music again. Formats are documented in
`tools/satdj/adpcm.py` and `tools/satdj/dbformat.py`.

## Using it (current build)

Boots into the two-deck screen with tracks 1 and 2 loaded.

| Pad 1 | Does |
|---|---|
| D-pad | moves the cursor; whatever it can click is outlined |
| C | click; hold to drag a fader |
| A | start or stop the active deck at its nearest cue point |
| B | switch the active deck (its letter is lit) |
| L / R | platter nudge, slower / faster (not while beat sync is on); on a stopped deck, move it 1 ms |
| X | held while clicking a hot cue: remove it |

With the cursor: play/pause in place, CUE (stop at the nearest cue), CUP (play
from it), SYNC, MASTER (which deck leads), hot cues, the overview strip (jump
anywhere), tempo, channel faders, crossfader, and the mixer's knobs: drag up or
down, double-click to centre. GAIN is ±12 dB; HI, MID and LOW go from silent to
+6 dB, and clicking their names kills the band; FLT is a low-pass to the left
and a high-pass to the right.

Jumps (hot cues, overview, CUP) keep the beat: the other deck's with SYNC on,
else the one the deck was on. Hot cues are kept in the RAM cart and land within
about 0.25 s; they are read in the seconds after a track loads. Other places
that aren't in the cart take about 0.7 s; the deck plays on until then.

**Your own cues:** stop the deck and drag its waveform to the spot (10 ms per
pixel; L and R for the last few milliseconds), then click an empty hot cue. On a
playing deck it is set on the nearest beat, and while a loop runs it stores the
loop. Hold X and click to remove one. They are saved in the Saturn's backup memory
two seconds later, in one file (KRETSA_CUES), with room for over 100 tracks.

`tools/run-mednafen.sh` (the Run button) puts a settings file for Kretsa alone,
`kretsa.ss.cfg`, in Mednafen's `pgconfig` folder, and leaves whatever is already
set there. It makes the save files' names stay the same from build to build (they
normally follow the disc's contents), and shows the picture unblurred at exactly
2 or 3 screen pixels per pixel, whichever fits the screen. For another size set
`ss.xscale` and `ss.yscale` in it to 2, 4 or 6. `ss.correct_aspect 1` gives a
television's shape instead, but then some pixels come out wider than others.

Loops: 1/2 to 32 loop that many beats from the nearest beat; another length
changes the running loop, the lit one ends it. Or click IN, then OUT; OUT again
ends it. Ends snap to the beatgrid. Hot cues that hold a loop (green) start it.
Jumping out of a loop ends it. The longest loop is 25 seconds.

**Effects:** one per deck, on the FX1 (deck A) and FX2 (deck B) panels. Click the
left or right half of the name to change it, ON to switch it, and drag the knobs
(double-click puts one back). Each effect remembers its knobs.

| | Knobs | |
|---|---|---|
| ECHO | dry/wet, time, feedback | ping-pong, 1/4 to 3/4 beat; rings out when switched off. Below 121 BPM the longest don't fit in the delay memory and play at half the time |
| REVERB | dry/wet, tone, time | rings out too |
| PHASER, FLANGE | dry/wet, rate, feedback | sweeps last a number of beats |
| CHORUS | dry/wet, rate, depth | |
| FILTER | cutoff, rate, resonance | 24 dB/octave low-pass; RATE all the way down = no sweep. FLT does nothing meanwhile |
| GATE | depth, rate, shape | chops on the beat |
| PAN | depth, rate, width | left and right on the beat |

Times and sweeps follow the deck's tempo and beatgrid.

Click a track to select it, click again to load it on the active deck.

The strip beside SYNC and MASTER is one beat wide and shows how far the deck is
from the leading deck's beat while both play: left is behind, right is ahead.

**Beat sync** matches the tempo, starts and jumps on the other deck's beat, and
keeps steering so the beats stay together. Without it, beatmatch by hand with
the tempo fader and the nudge. It relies on the beatgrids: check them with
`python tools/check_grids.py`, which compares each grid with the actual kicks.
How `src/deck.c` plays a track: CD → (background reads, SH-2 DMA) → 1.5 MB
cart ring per deck → (ADPCM decode on the SH-2) → work RAM → (SCU DMA) → ring
buffers in sound RAM → SCSP slots, which do pitch and level → the SCSP's DSP,
which runs the EQ, filter and effects (`tools/dsp/eq.py` and `fx.py` assemble and
simulate its programs; `--check` prints the frequency response, or compares each
effect with its model). Each deck has two
sets of buffers and slots: a jump is prepared in the idle set, then swapped in.

Loading is in the background too. The new track's first two seconds are read
into cart space the old one has already played, so the old one plays on until
the deck can switch over without a gap; cover and waveform follow. One queue
shares the drive: decks about to run dry, then loads, small files, top-ups.
All of it runs from the VBlank interrupt, so slow UI code can't starve it.

### Automated playback checks

Self-test builds play a fixed script; record them in Mednafen and compare with
a reference decode. 1 = one deck (pitch, seek, pause), 2 = two decks
(crossfader, mix, beat sync: how many ms the beats are apart). 4 = loading tracks
on B while both play (check it with `tools/verify_loading.py`), timings in the
status bar. 5 = EQ and filter (`tools/verify_eq.py`), 6 = loops (`tools/verify_loops.py`,
205 s of recording), 7 = jumps (`tools/verify_jumps.py`),
8 and 9 = effects on deck A and B (`tools/verify_fx.py`, 95 s). 1, 2, 4, 6 and 7
bypass the DSP so that samples can be compared exactly. 3 presses buttons on a schedule; check its end state
by eye (see `pad_script()` in `src/main.c`).

```bash
cmake --preset saturn-debug -B build/selftest2 -DKRETSA_SELFTEST=2 && cmake --build build/selftest2
mednafen -ss.cart extram4 -sound.volume 0 -soundrecord rec.wav build/selftest2/kretsa.cue   # ~75 s, then quit
python3 tools/verify_playback.py rec.wav library/TRACKS/T000.ADP --deck-b library/TRACKS/T001.ADP   # no --deck-b for 1
```

`-DKRETSA_BENCH=ON` boots into `src/bench.c` instead: timings for moving data
between CD, cart, work RAM and sound RAM. Worth running on real hardware.

## Command-line build (WSL)

```bash
cmake --preset saturn-debug && cmake --build --preset saturn-debug
tools/run-mednafen.sh cmake-build-saturn-debug/kretsa.cue
```

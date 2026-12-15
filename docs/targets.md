# Hardware targets

## Supported setups

| Setup | Status |
|---|---|
| Real Saturn + **Satiator** (MPEG-card-slot ODE) + **4 MB RAM cart** | Primary target |
| **Mednafen** (Saturn core) with the 4 MB cart enabled | Primary dev/test target |
| Other ODEs (Fenrir, Rhea/Phoebe, MODE) + 4 MB cart | Should work through the plain CD path, untested |
| Burned CD-R, no cart | Not supported for now |

The 4 MB cart is required, not optional. Nearly everyone running homebrew
has one (or an ODE that provides it), and it is where the deck buffers live.

Mednafen: `ss.cart auto` won't pick the cart for homebrew, so
`tools/run-mednafen.sh` passes `-ss.cart extram4`.

## Why these targets

**Seek time.** A real CD seek costs hundreds of milliseconds, which makes two
independent decks plus hot-cue jumps painful. An ODE answers sector reads
from flash almost immediately, so the player can treat the disc like random
access storage. Mednafen behaves similarly.

**Satiator file API.** The Satiator lets homebrew open files on its SD card
directly, which allows a real track library without rebuilding a disc image.
Plan: ship as a disc image (works everywhere), and add an optional "SD
library" mode when running on a Satiator.

**Memory budget with the 4 MB cart**

| Memory | Size | Use |
|---|---|---|
| Cart RAM (A-bus) | 4 MB | Deck stream buffers: ~2 MB per deck = ~47 s of ADPCM each; hot-cue caches |
| Work RAM high | 1 MB | Code, track DB, UI state |
| Work RAM low | 1 MB | Waveform detail for loaded tracks (~84 KB/track), decode scratch |
| Sound RAM | 512 KB | Decoded PCM ring buffers the SCSP plays, DSP delay lines |
| VDP1 / VDP2 VRAM | 512 KB each | Sprites/cover art; background layers for the UI and scrolling waveforms |

At 44.2 KB/s per deck (see `tools/satdj/adpcm.py`) a whole 7-minute track is
~18.6 MB, so tracks stream from the disc into the cart buffers. Two decks
together read ~88 KB/s, about 30% of 2x CD speed.

## Toolchain

- `sh2eb-elf` GCC 14 + binutils 2.44, built with yaul's own crosstool-ng
  config (`tools/toolchain/setup-wsl.sh`). The prebuilt yaul package
  server (packages.yaul.org) answered 403 in Dec 2026, and it was unsigned
  plain HTTP anyway.
- **libyaul** (develop branch) built from source into the same prefix,
  plus its `make-ip` / `make-iso` / `make-cue` tools, which CMake calls.
- Mednafen for SCSP/DSP-accurate testing, launched by `tools/run-mednafen.sh`.

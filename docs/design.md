# Kretsa: visual direction

**Kretsa** (Swedish, "to circle / to orbit", as in *kretsa kring* = revolve
around): the record going round on the platter, the rings going round Saturn,
and *krets* = "circuit", which suits the synth-hardware look. Said "KRET-sa",
which also sounds like *crates*.

## References

Early/mid-2000s software instruments and DJ tools, redrawn as Saturn pixel art:

- **Access Virus TI Control:** dark charcoal chassis, small caps section
  headers on steel-blue tabs, red seven-segment LCD readouts, ranks of
  identical knobs with value arcs.
- **Reason 2.5:** hardware-rack framing, screws, bevelled metal, rack ears;
  every panel feels like a physical device.
- **Reaktor 4:** dense, utilitarian control panels; LED buttons; grouped boxes.
- **Traktor DJ Studio 2/3:** two-deck layout, coloured waveforms with a
  zoomed overview strip, mixer column between the decks, library list below,
  blue-grey palette.

Our own name, logo, icons and layout; borrowing the era, not any product's
screens or trade dress.

## Screen

**704 x 480, interlaced (VDP2 hi-res B + double-density interlace,
`VDP2_TVMD_HORZ_HIRESO_B` / `VDP2_TVMD_INTERLACE_DOUBLE`). All layers 8 bpp
paletted.** (Was 640 x 240 progressive; its 1:2 pixels made everything look
squashed.)

- Pixels are about 0.86:1 on NTSC, close to square, so art is drawn as
  normal pixel art. Knobs and screws use ry = rx / 0.86 to come out round.
- The outer 18 columns each side are in CRT overscan: rack ears only.
- **2-line rule:** every horizontal edge, bevel, divider, meter segment and
  LCD segment is 2 lines tall, so it exists in both fields and doesn't
  flicker on a CRT. Big text (titles, LCD names, wordmark) uses the BIG font,
  whose horizontal strokes are doubled.
- Small text (5x7 CAPS/TEXT) keeps 1-px strokes for legibility; it is the only
  part that flickers. `tools/mockup` writes a flicker map that flags it.
- **CRT mode (setting):** a second set of tile/font graphics with a vertical
  [1 2 1] flicker filter applied around 1-line features only. Static data,
  swapped at runtime; the mockup's CRT variant needs 208 colours. **Decided:
  ship both.** Default crisp (emulators and upscalers weave the fields);
  CRT mode is a setting for tube TVs.
- VRAM: a 704x480 8 bpp bitmap won't fit VDP2's 512 KB alongside anything
  else, so the chassis must be 8x8 cells (the plan anyway).
- No VDP1 so far: nothing needs sprites, and libyaul's VDP1 sync wants the SCU
  DMA level the audio uses.
- Layers: hi-res gives each VRAM bank 4 access slots per 8 dots (VDP2 manual,
  ch. 3). One 256-colour and two 16-colour cell layers fit, see Hardware mapping.
- The waveforms scroll once per frame (30 Hz), not per field: otherwise their
  edges comb on displays that weave the fields together.
- 704 mode runs the Saturn at its faster clock. Switching raises an NMI, which
  halts the SH-2 DMA controller until its flag is cleared (see deck.c).
- Not usable: libyaul's `HIRESO_AE/BE` 640/704x480 progressive modes need a
  31 kHz monitor.

## Palette

| Role | Colour |
|---|---|
| Chassis | charcoal greys, 4-5 steps for bevels |
| Section headers | steel blue tab, light text |
| Active / on | orange LED, with a darker "off" orange |
| Readouts | red or amber seven-segment on near-black |
| Waveforms | blues: deep blue = bass-heavy, pale cyan = bright (WFM low/level ratio) |
| Deck A / B | small coloured badges (orange A / blue B) |

## Layout sketch

Superseded by the rendered mockup: `python tools/mockup/render_mockup.py`
(writes `build/mockup/`). The rough structure below still holds; at 704x480
the rows are: top bar 28, decks + mixer 244, FX row 32, browser 140, status 14.

```
+---------------------------------------------------------------------------+
| KRETSA logo  | clock | master tempo | rec | cart/CD status LEDs           |  ~12
+-------------------------------+-----------+-------------------------------+
| [cover] title / artist  A     |  MIXER    | [cover] title / artist  B     |
| time  -05:54   BPM 148.00 +0.0|  gain  gain| time  BPM  key               |  ~28
| ~~~~~~ scrolling waveform ~~~ |  hi    hi  | ~~~~~~ scrolling waveform ~~~|  ~36
| ===== overview strip w/ cues =|  mid   mid | ===== overview strip ======= |  ~8
| CUE PLAY SYNC  hot cues 1-8   |  lo    lo  | CUE PLAY SYNC  hot cues 1-8  |  ~16
| loop 1/2 1 2 4 8 16  pitch    |  filter    | loop ...           pitch     |  ~16
|                               |  |fader|   |                              |
|                               |  <=xfade=> |                              |
+-------------------------------+-----------+-------------------------------+
| library: # | cover | title | artist | BPM | key | time                     |  ~100
+---------------------------------------------------------------------------+
```

## Hardware mapping

Implemented in `src/ui.c`:

- **NBG0, 256 colours: the panels.** Every screen cell has its own 8x8 cell in
  VRAM (338 KB), so it works as a framebuffer: text, buttons, meters, faders
  and covers are drawn into it when they change. The static art is generated at
  build time by `tools/mockup/build_ui.py` from the mockup's drawing code.
- **NBG1 and NBG2, 16 colours: the waveforms** of decks A and B. Each is a ring
  of 512 x 104 pixels, drawn 8 columns at a time ahead of the playhead and
  scrolled by hardware behind transparent holes in NBG0. Window 0 (the left
  half of the screen) keeps each one in its own deck.
- **NBG3, 16 colours: the mouse cursor**, a 16x16 arrow in an otherwise blank
  1024-pixel map; moving it is scrolling the map. The hover outline is drawn
  into NBG0, keeping the pixels beneath it.
- **Palettes:** bank 0 panels and browser thumbnails, banks 1 and 2 the same
  panel colours plus 128 for each deck's cover, bank 3 the waveforms.

Scroll registers are written first thing in the VBlank handler (`ui_vblank`),
never through libyaul's `vdp2_sync`: it copies all registers after the decks'
work, mid-picture, which restarts the scrolling layers half way down.

Loops happen in the decoder: at the loop's end it restores the ADPCM state it
had at the start, so joins are exact and need no CD. It works up to 370 ms ahead
of the sound, so a change that makes decoded audio wrong re-decodes into the
idle bank and swaps at the frame the deck will have reached. The cart keeps the
last 2.2 s played, and everything from a loop's start (or a pending IN) on.

Far jumps load like a new track does: into the part of the cart ring already
played, in the background, then the deck switches banks on the beat.

Each deck's 2 MB of cart is a 1.5 MB ring (35 s) and 64 KB (1.5 s) for each of
the eight hot cues, from up to half a beat before the cue. They are read once
both decks have 5 s buffered. A jump to one plays the stored copy while the ring
refills from where it ends.

The SCSP's DSP runs 128 steps per sample: 92 for both decks' EQ and filter, then
18 for deck A's effect and 18 for deck B's. The EQ also reads eight taps of each
deck's 32K-word delay memory, so the effects needn't. An effect only makes what
is added to the deck's sound, on outputs of its own; `duck` turns the deck down
where the sum would be louder (and to nothing for FILTER, which replaces it).

Sweeps can't come from coefficients, which the SH-2 could only change 60 times a
second. Slots 16-19 play 172 Hz "recordings" of the control signals, which the
SH-2 writes 46 ms ahead from the deck's beat; the slots interpolate between them.
Their position is kept by the clock and corrected from the slot monitor, taking
turns with the decks' own checks.

Changing effect: fade to nothing, swap in a program that clears its delay memory,
then the new program, then fade in. Swapping is safe because nothing is heard.

Scrubbing only moves the number (`deck_scrub`): the waveform follows it, and the
audio is found or read when the hand lets go. A hot cue set by the user edits the
track's record in work RAM; `src/cues.c` keeps all hot cues of edited tracks in
backup memory and puts them back at start-up. Tracks are recognised by title,
artist and length, so this survives making the library again. The cue's stored
audio is read again too, but not while the deck still plays from the old copy.

SCU interrupts go through the BIOS, which doesn't save MACH/MACL. `src/irq.c`
wraps the handlers; anything that installs another one must do the same.

Not on screen for real yet: headphone cue, playlists, search, SD card, CRT mode. They are drawn unlit.

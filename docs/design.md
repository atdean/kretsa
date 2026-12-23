# Kretsa: visual direction

**Kretsa** (Swedish, "to circle / to orbit", as in *kretsa kring* = revolve
around): the record going round on the platter, the rings going round Saturn,
and *krets* = "circuit", which suits the synth-hardware look. Said "KRET-sa",
which also sounds like *crates*.

## References

DJ software of the late 1990s and 2000s, redrawn as Saturn pixel art:

- **Traktor** (the desktop program, up to Pro): where things are. Effects along
  the top with the master tempo between them, two decks with the mixer in the
  middle, crossfader below it, then a browser with a tree, favourites and list.
- **Access Virus TI Control:** ranks of identical knobs with value arcs.
- **Reason 2.5:** bevelled metal, panels that feel like a device.
- **Reaktor 4:** dense, utilitarian panels; LED buttons; grouped boxes.

Our own name, logo, icons, type and drawing; borrowing the era and the
arrangement, not any product's artwork or names.

## Screen

**704 x 480, interlaced (VDP2 hi-res B + double-density interlace,
`VDP2_TVMD_HORZ_HIRESO_B` / `VDP2_TVMD_INTERLACE_DOUBLE`). All layers
paletted.** (Was 640 x 240 progressive; its 1:2 pixels made everything look
squashed.)

- **Everything is drawn at 1:1 for square pixels.** Edges, bevels and dividers
  are one pixel both ways, and nothing is made by scaling or repeating rows:
  not the type, digits, knobs or covers. An NTSC television's pixels are 0.86:1,
  so there the picture is a little narrower than drawn.
- Curves (knobs, arcs, digits, logo) are drawn as shapes and antialiased to
  shades that are in the palette. Text is plain 1-bit pixel type.
- One-line edges flicker on a tube, more the stronger their contrast. So the
  bevels are two or three grey steps, no more; bright one-line details are kept
  for text, fader caps and meters. `tools/mockup/render_mockup.py` writes a
  flicker map. (There used to be a 2-line rule: every horizontal edge doubled.
  With verticals one pixel wide it looked stretched.)
- Contents stay inside columns 11 to 692; the panels' background goes to the
  edge, which a television may cut off.
- **CRT mode (setting, not made yet):** a second set of graphics with a vertical
  [1 2 1] flicker filter applied around 1-line features only. Static data,
  swapped at runtime. **Decided: ship both.** Default crisp (emulators and
  upscalers weave the fields); CRT mode is a setting for tube TVs.
- VRAM: a 704x480 8 bpp bitmap won't fit VDP2's 512 KB alongside anything
  else, so the panels are 8x8 cells.
- No VDP1 so far: nothing needs sprites, and libyaul's VDP1 sync wants the SCU
  DMA level the audio uses.
- Layers: hi-res gives each VRAM bank 4 access slots per 8 dots (VDP2 manual,
  ch. 3). One 256-colour and two 16-colour cell layers fit, see Hardware mapping.
- The waveforms scroll once per frame (30 Hz), not per field: otherwise their
  edges comb on displays that weave the fields together. Level meters and long
  titles move by the frame too.
- 704 mode runs the Saturn at its faster clock. Switching raises an NMI, which
  halts the SH-2 DMA controller until its flag is cleared (see deck.c).
- Not usable: libyaul's `HIRESO_AE/BE` 640/704x480 progressive modes need a
  31 kHz monitor.
- **Mednafen** by default shows Saturn games at a television's shape, scaled by
  a fraction and blurred: some rows and columns come out doubled, others not.
  `tools/run-mednafen.sh` sets it to exactly 2 or 3 screen pixels per pixel.

## Palette

`tools/mockup/skin.py`: 81 colours, all shared by the panels and live parts.

| Role | Colour |
|---|---|
| Panels, bevels, text | `g0` to `g31`: 32 greys, slightly blue |
| On, playing audio, deck B | cyan |
| Effects, focus, deck A | orange |
| Play, running loops, stored loops | green |
| Playhead, clipping | red |
| Waveforms | three blues, one inside the other: the more of the sound is above the bass, the taller the pale core |
| Selection | steel blue |

## Drawing

- `skin.py` draws the things that repeat: panels, wells, buttons, lights, knobs,
  fader caps, icons, digits, logo.
- `fonts.py` has the type: UI (8-pixel capitals, with lower case), BOLD and SMALL
  (6-pixel capitals only), and the outlines the digits and logo are made from.
- `build_ui.py` has the layout (`L`: every position, exported to the program as
  `UI_...`), draws the static panels into `UI.BIN`, and puts the live parts'
  sprites and fonts in `ui_gen.h`: 65 positions of each knob, digits, play
  button, deck badges, fader caps, lights.
- `render_mockup.py` puts tracks from the library in it, on the PC. `src/ui.c`
  draws the same live parts the same way; keep them alike.

Rows, from the top: title bar 22, effects and master tempo 43, decks and mixer
228, crossfader 25, browser 144, status 18.

## Hardware mapping

Implemented in `src/ui.c`:

- **NBG0, 256 colours: the panels.** Every screen cell has its own 8x8 cell in
  VRAM (338 KB), so it works as a framebuffer: text, buttons, meters, faders
  and covers are drawn into it when they change. The static art is generated at
  build time by `tools/mockup/build_ui.py` from the mockup's drawing code.
- **NBG1 and NBG2, 16 colours: the waveforms** of decks A and B. Each is a ring
  of 512 x 96 pixels, drawn 8 columns at a time ahead of the playhead and
  scrolled by hardware behind transparent holes in NBG0. Window 0 (the left
  half of the screen) keeps each one in its own deck.
- **NBG3, 16 colours: the mouse cursor**, a 16x16 arrow in an otherwise blank
  1024-pixel map; moving it is scrolling the map. The hover outline is drawn
  into NBG0, keeping the pixels beneath it.
- **Palettes:** bank 0 panels and browser thumbnails (16 colours for each row),
  banks 1 and 2 the same panel colours plus 128 for each deck's cover, bank 3
  the waveforms.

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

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

**640 x 240, progressive (VDP2 hi-res A, 240 lines). All layers 8 bpp
paletted.**

- Hi-res doubles the horizontal detail that dense panels need (88 columns of
  8 px text at 704, 80 at 640).
- Progressive means no interlace flicker. A UI made of 1-px horizontal bevels
  flickers badly at 480i on a CRT, and most Satiator users are on CRTs or
  upscalers.
- Pixels are tall (1:2). Draw art for that: author at 640x240 and preview
  stretched to 640x480. 1-px vertical lines are thin, 1-px horizontal lines
  are bold. Round knobs are drawn as ellipses twice as wide as they are tall.
- In hi-res VDP1 runs a 1024x256 8-bit framebuffer, so sprites use the same
  palette scheme as the VDP2 layers (one shared 2048-colour CRAM).
- 640 rather than 704 keeps everything inside CRT safe area.
- Option for later: switch the library browser alone to 640x480i if it needs
  more rows. It's static text, where flicker matters less.

## Palette

| Role | Colour |
|---|---|
| Chassis | charcoal greys, 4-5 steps for bevels |
| Section headers | steel blue tab, light text |
| Active / on | orange LED, with a darker "off" orange |
| Readouts | red or amber seven-segment on near-black |
| Waveforms | blues: deep blue = bass-heavy, pale cyan = bright (WFM low/level ratio) |
| Deck A / B | small coloured badges (orange A / blue B) |

## Layout sketch (640 x 240)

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

- **VDP2 NBG0/NBG1:** the static chassis as 8x8 tiles. Panels are very
  tileable, which keeps VRAM use low.
- **VDP2 NBG2/NBG3:** the two scrolling waveforms. Each is a tile strip
  redrawn at its leading edge only, and scrolled with the scroll registers.
- **VDP1:** knob/fader/LED sprites (a few rotation frames per knob), cover
  art, text, playheads.

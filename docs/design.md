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
- VDP1 in double interlace draws alternate fields: the command list renders
  each field's lines; moving parts redraw every field (see libyaul-examples
  `vdp1-interlace`). Framebuffer stays 1024x256 8 bpp.
- To verify against the VDP2 manual: background layer count and VRAM access
  limits in hi-res. They decide whether the waveforms can be their own NBGs
  or must be VDP1.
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

- **VDP2 NBG0/NBG1:** the static chassis as 8x8 tiles. Panels are very
  tileable, which keeps VRAM use low.
- **VDP2 NBG2/NBG3:** the two scrolling waveforms. Each is a tile strip
  redrawn at its leading edge only, and scrolled with the scroll registers.
- **VDP1:** knob/fader/LED sprites (a few rotation frames per knob), cover
  art, text, playheads.

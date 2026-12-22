# Rudement Firmware for the Synthstrom Deluge

Rudement is a fork of the [Deluge Community Firmware](https://github.com/SynthstromAudible/DelugeFirmware),
built on community release **1.3.1**. It adds new instruments, effects, MIDI tools and live-performance
features. Almost every addition has its own On/Off switch under
`SETTINGS > COMMUNITY FEATURES > Rudement upgrades`, so you can turn on only what you want.

## What's in it

- **Sound:** Bouls (Mutable Instruments Plaits oscillator), Wisps (Mutable Instruments Clouds texture effect),
  Four-Band EQ, Delay & Reverb Filters, Sear, Gristleator, new oscillator shapes (including CZ saw-pulse and
  CZ resonant), LFO shapes and envelope Shape / Repeat
- **Drums:** Kit Repeat (the Erica Synths LXR-02's roll on sample kit rows)
- **Song and grid:** Grid Column Reorder, Track Edit, Altered-Note Shading (Yellow, Pale or Off), Fine Hue and row names
- **Instruments and kits:** Kit Split, kit row solo, Chroma
- **MIDI and sequencing:** MIDI FX (MIDI Delay, Strum, Spread, Spice & Dice, Stochastic, Harmonize, Generate), Groove,
  MIDI Row Knobs, Knob Layer (gold-knob control from any CC controller), MIDI Clock Out offset, Stop Sweep
  (MIDI notes still on are released when playback stops)
- **Live performance:** Temp Hold, Morph, Loop Remix, Scene Capture, MIDI Follow Grid Hold-to-Lock, Song Change Tails
- **System:** OLED Visualizer, USB Audio (8 out / 4 in), SETTINGS > CPU load page

The full operating manual is in [`manuals/`](manuals/) and attached to each release.

Bouls and Wisps are **experimental** and use a lot of the Deluge's processor. They may change, or be left out of a later
firmware (such as one built on community 1.4), so resample any Bouls or Wisps part you want to keep.

## Installing

1. **Back up your whole SD card** to your computer first. Songs saved with newer firmware may not open on older firmware.
2. Download the `.bin` file from [Releases](../../releases).
3. Copy it to the top level of the SD card (not in a folder). Make sure it's the only `.bin` there.
4. Put the card back in the Deluge, **hold SHIFT and switch it on**, and keep holding until it has started up.
5. Check `SETTINGS > FIRMWARE VERSION`. It should read `1.3.1-rudement-` followed by a short code.

To go back, put your previous `.bin` on the card instead and repeat step 4. Chapter 00 of the manual has the details.

## Building from source

This repository builds the same way as the upstream firmware. See
[Getting Started with Deluge Development](https://delugecommunity.com/development/deluge/getting_started/),
then run `./dbt build release` (or `dbt build release` on Windows). The `.bin` lands in `build/Release/`.

## Support

If you enjoy this firmware, you can support its development on [Patreon](https://www.patreon.com/Rudement).

## Credits

- **Rudement**: created and maintains this firmware, its features and the manual
- **Synthstrom Audible** and the Deluge community developers, for the open-source firmware this is built on
- **Émilie Gillet / Mutable Instruments**: Plaits and Clouds DSP, MIT licence (see `src/deluge/dsp/plaits/` and `src/deluge/dsp/clouds/`)
- **sticknobills**: USB Audio, adapted for this firmware ([original](https://github.com/sticknobills/DelugeFirmware))
- **Bruce Zawadzki (Tone Coder / bzawad)**: OLED Visualizer, adapted for this firmware
- **Commander Cody**: Chroma, adapted from his unofficial Chroma firmware
- **Matthias Puech**: the Parasites firmware for Clouds (Oliverb and Resonestor), used in Wisps
- **thisisbribery** ([BRIBELUGE](https://github.com/thisisbribery/deluge-bribes-v1)): kit-menu and gold-knob code in the source
- **Erica Synths**: the LXR-02 firmware, GPL-3.0 with Erica Synths' additional terms
  (see `src/deluge/dsp/elixir/NOTICE-LXR.md`): the roll used by Kit Repeat, LFO shapes and
  phase, envelope curve and clap repeat

Ideas (no code) from other instruments are listed in the Credits chapter of the manual. All product names belong to
their owners; this firmware is not made, approved or endorsed by any of them.

## Licence

GPL-3.0, the same as the Deluge firmware. See [LICENSE](LICENSE). Third-party code keeps its own licence notices.

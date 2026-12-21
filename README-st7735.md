# InfoNES on a Pico-GB handheld with a 1.8" ST7735

This branch adds a build of this NES emulator for the
[Pico-GB](https://github.com/YouMakeTech/Pico-GB) handheld wiring with a 1.8"
128x160 ST7735 display module (the kind with a microSD slot on the back). It
goes with the Game Boy build at
[Praneel7015/Pico-GB](https://github.com/Praneel7015/Pico-GB), which has the
wiring diagram and the SD-card boot loader, and with the Doom port at
[Praneel7015/rp2040-doom](https://github.com/Praneel7015/rp2040-doom).

Written with the help of an AI assistant (Anthropic's Claude). Not yet tested
on real hardware: it was checked in a cycle-counted RP2040 emulator (see
"Testing").

The PicoSystem build is unchanged: without `-DST7735=ON` this repository
builds exactly as before.

## Download

Ready-made files are on the [releases page](https://github.com/Praneel7015/PicoSystem_InfoNes/releases/latest):
`NES.uf2` (for the SD boot loader) and `NES-standalone.uf2`. The SD boot loader itself (`handheld_loader.uf2`) is in the
[Pico-GB release](https://github.com/Praneel7015/Pico-GB/releases/latest).

Every push is built by GitHub Actions (`.github/workflows/handheld.yml`), and a tag like `st7735-v1.0` publishes a release. To build the same files on a PC (arm-none-eabi-gcc and pico-sdk 2.1.1): `PICO_SDK_PATH=/path/to/pico-sdk .github/scripts/build-handheld.sh` puts them in `dist/`.

## What it does

* **Picture.** The NES picture (256x240) is scaled to the whole 160x128
  panel by area averaging (8 pixels to 5 across, 15 lines to 8 down), so
  nothing is cropped. NES pixels are 8:7 wide, so 160x128 is close to the
  picture's shape on a TV and no bars are needed. `-DNES_ST7735_SQUARE=ON`
  gives square pixels instead (136x128 with black bars at the sides). Core 0
  runs the emulator; core 1 scales the lines and streams them to the panel
  by DMA.
* **Sound** through the I2S amplifier on GP26 (DIN), GP27 (BCLK), GP28
  (LRCLK) at 44.1 kHz, as on Pico-GB.
* **Saves.** A game with battery-backed save RAM (Zelda, Final Fantasy, ...)
  gets `<ROM file name>.sav` on the SD card, next to the ROM. It is written
  a second after the game stops writing its save RAM, or after 10 s if the
  game keeps writing it (at most every 5 s, and only when it changed), and
  when you quit with SELECT+START. A save goes to `<name>.sav.tmp` first and
  then replaces the old file, so a power cut while saving keeps a good copy.
  If a save exists but can't be read, saving stays off for that session, so
  it is never overwritten with a blank one. Without a card the game runs,
  but saves are not kept.
* **Unsupported games** (a mapper InfoNES doesn't know) show a red screen;
  SELECT or START goes back to the list.
* **ROMs** are in flash at 0x10080000 (1.5 MB of room on a 2 MB Pico): the
  boot loader copies them there from the card.

## Controls

| Button | NES |
|---|---|
| D-pad, A, B, SELECT, START | the same on the NES pad |
| SELECT + START, hold 2 s | save, then back to the boot loader's list |

## Building

```bash
cmake -S . -B build-st -DST7735=ON -DPICO_BOARD=pico -DPICO_SDK_PATH=/path/to/pico-sdk
cmake --build build-st
```

| Target | For |
|---|---|
| `nes_st7735_loader` | the SD boot loader: copy `nes_st7735_loader.uf2` to the card as `NES.uf2` |
| `nes_st7735` | flashing on its own; then flash a ROM to 0x10080000, e.g. `picotool load -v -t bin game.nes -o 0x10080000` |

Display settings are the same as the Game Boy build's, passed with
`-DST7735_DEFS="ST7735_MADCTL=0xA0;ST7735_INVERT=1"`:

* `ST7735_MADCTL=0xA0` if the picture is upside down. The default, `0x60`,
  puts the module's SD slot on top. Set bit 0x08 (`0x68`, `0xA8`) if red and
  blue are swapped (yellow shows as cyan).
* `ST7735_INVERT=1` if the colours look like a negative.
* `ST7735_XOFF=1;ST7735_YOFF=2` if there is a line of garbage on one edge.

## With the boot loader

1. Flash the boot loader once (`handheld_loader.uf2` from the Pico-GB repo).
2. Copy `NES.uf2` and your `.nes` files to the root folder of the SD card.
3. Switch on, choose a `.nes` file from the list, press A. The loader
   installs `NES.uf2` (only the sectors that differ), copies the ROM to flash
   and starts it.

## Compatibility

InfoNES supports the common mappers (NROM, MMC1, UNROM, CNROM, MMC3 and many
more; see `infones/mapper`). Games that rely on exact PPU timing may glitch,
as on the other InfoNES ports. The emulator runs the RP2040 at 250 MHz
(1.2 V), like the PicoSystem build.

## Testing

Run in the rp2040js emulator (both cores, cycle-counted) with a model of the
ST7735 and of an SD card, with the freeware game *Blade Buster*:

* the panel gets a full 160x128 frame every 16.7 ms (60 fps), 13.7 ms of it
  on the SPI bus at 24 MHz; the emulator core keeps up (about 11 % idle in
  the intro scene);
* the ROM's file is found on the card and `Blade Buster.sav` is used for its
  save RAM.

## Files

`st7735/` holds everything for this build:

* `main_st7735.cpp`: the front end (GPL-3.0-or-later, like this repository)
* `st7735.c/.h`, `sdcard.c`, `handheld_boot.h`, `handheld_app.cmake`,
  `tools/gen_palette.py`: MIT, shared with the other handheld ports
* `nes_palette.h`: generated by `tools/gen_palette.py` from a model of the
  NES video signal
* `fatfs/`: FatFs by ChaN (its own BSD-style licence, `fatfs/LICENSE.txt`)
* `i2s/`: I2S output from Pico-GB: `i2s.c`/`i2s.h` by Vincent Mistler (MIT), `audio_i2s.pio` by Raspberry Pi (BSD-3-Clause)

In `infones/`, two lines now use `NES_MARK_BG` / `NES_IS_BG` /
`NES_UNMARK_BG` (in `InfoNES_Types.h`) instead of PicoSystem's colour bits,
so the background-colour flag works with other pixel formats. The PicoSystem
build gets the same code as before.

## Credits

InfoNES by Jay Kumogata; the Raspberry Pi Pico port by Shuichi Takano; the
PicoSystem port, which this is a fork of, by Frank Hoedemakers; sound by
newschooldev and Layer812 (see `README.md`). Pico-GB by YouMakeTech.

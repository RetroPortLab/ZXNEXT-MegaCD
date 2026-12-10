# NEXTMegaCD: Mega Drive + Mega CD for the ZX Spectrum Next KS3

NEXTMegaCD turns a ZX Spectrum Next KS3 (board Issue 5) into a Mega Drive with
a Mega CD attached. It runs as a core of its own, started from the Next's
"Select Core" screen, with its own on-screen menu for choosing discs and
settings. It is a port of MiSTer's MegaCD core (by srg320, on the Genesis
core by Gregory Estrade and Sorgelig) to the Next, by Tyke (Retro Port
Lab).

![NEXTMegaCD](assets/core_megacd.png)

> **0.68:** each game keeps its own saves, as on MiSTer (0.66), and the
> buttons can be remapped to any key or pad button from the menu (Controls >
> Remap buttons). Played on a real KS3 since 0.65: Mega CD games from
> `.cue` / `.bin` or `.chd` (decoded on the Next's Pi accelerator, with
> smooth CD audio and FMV), and Mega Drive cartridges with their save RAM.
> Coming from a test build? Delete `\megacd\nextmegacd.cfg` first: see
> [Installing](#installing).

## Contents

- [What it does](#what-it-does)
- [What you need](#what-you-need)
- [Installing](#installing)
- [Using it](#using-it)
- [The menu](#the-menu)
- [Controls](#controls)
- [Fitting the FPGA](#fitting-the-fpga)
- [Building from source](#building-from-source)
- [How it works](#how-it-works)
- [Licence](#licence)

## What it does

- The Mega Drive: 68000, Z80, VDP, YM2612 and PSG, from MiSTer's core.
- The Mega CD: the sub 68000, the gate array with its graphics engine
  (rotation and scaling), the CD controller, the RF5C164 PCM sound, and CD
  audio tracks.
- Mega Drive cartridges too: `.md` and `.gen` files up to 3 MB (no mappers,
  no SVP), chosen from the same list as the discs. A cartridge's save RAM
  (0.60) is kept next to it as a `.srm` file of the same name, written a
  moment after the game saves.
- Discs as `.cue` + `.bin`: one `.bin` for the whole disc, or one per track.
  Data tracks of 2048 or 2352 bytes a sector; up to 99 tracks a disc.
- Discs as `.chd` (0.20), with the Next's Raspberry Pi accelerator doing the
  decoding: see [CHD discs](#chd-discs).
- The Mega CD BIOS from the SD card (not included), chosen in the menu: any
  `.bin` or `.rom` file (128 KB; a byte-swapped dump is turned round). With
  none chosen, a `cd_bios.rom` next to a disc is used for that disc, else
  `\megacd\boot.rom`.
- The backup RAM (game saves), one per game as on MiSTer (0.66): kept next
  to the disc as `<game>.brm`, written a moment after the game saves. Every
  disc of a multi-disc game shares one (" (Disc N)" is left out of the
  name). A new one starts formatted and empty. With no disc in (the BIOS's
  own screen) the shared `\megacd\backup.brm` is used.
- Region: from the BIOS, or set to USA, Europe or Japan.
- Multi-disc games: choosing another disc from the same folder swaps the
  disc in the running console, as opening the tray would.
- HDMI at 1280 x 720 (the default), 720 x 480, or 720 x 576 at 50 Hz for PAL
  games, with sound; VGA at 31 kHz,
  or 15 kHz RGB for a SCART television. H32 and H40 modes fill the same
  width, as on a television. Scanlines at 25, 50 or 75 %.
- Two joystick ports: Mega Drive 3- and 6-button pads, or Atari-style sticks;
  the Next's keyboard or a PS/2 keyboard.

## What you need

- A ZX Spectrum Next KS3, board Issue 5, with 4 MB of RAM.
- An SD card with the Next's system on it, as you already use.
- An HDMI or VGA screen.
- A Mega Drive pad (6-button is best) or a joystick; the keyboard also works.
- A Mega CD BIOS and your own disc images. None are included.

## Installing

1. Copy the release's `machines\megacd` folder to `\machines\megacd` on the
   Next's SD card (`core3.bit`, `core.cfg`, `core.nxi` and `mcdpi.gz`).
2. Copy the release's `megacd` folder to the root of the card, as `\megacd`.
   **This folder must exist.** The core keeps its settings and the backup RAM
   there and does not create it.
3. Put the BIOS in `\megacd` (any name ending `.bin` or `.rom`) and choose it
   with **BIOS** in the menu, or name it `boot.rom` and it is used as it is.
4. Put your discs in `\megacd`, one folder per game is tidiest.
5. Open the Next's **Select Core** screen and choose **Mega CD**.

**Updating, or coming from a test build:** copy the new `machines\megacd`
folder over the old one (the core and its `mcdpi.gz` go together). If you
ran any build before 0.65, delete `\megacd\nextmegacd.cfg` once: 0.63 and
0.64 could save a damaged settings file, which then upset any version (discs
not starting, "CLOSE THE CD DOOR", CD audio stopping). Your saves in
`backup.brm` are not affected by this.

**Saves from before 0.66** are in the shared `\megacd\backup.brm`, which
every game used. From 0.66 each game has its own `<game>.brm` next to its
disc, starting empty. To keep a game's old saves, copy `backup.brm` next to
its disc and rename it after the disc (for example `Sonic CD (USA).brm` next
to `Sonic CD (USA).chd`). The RAM cartridge's `ramcart.brm` likewise becomes
`<game>.cart.brm`.

| Path | What it is |
| --- | --- |
| `\machines\megacd\core3.bit`, `core.cfg`, `core.nxi` | The core, its name and its picture for the cores screen |
| `\megacd\boot.rom` | The Mega CD BIOS when none is chosen in the menu (not included) |
| `\machines\megacd\mcdpi.gz` | The Pi's half of CHD support (0.20), sent to the Pi when needed |
| `\megacd\<game>\<game>.cue`, `.bin` | A disc |
| `\megacd\<game>\<game>.chd` | A disc as a CHD (needs the Pi accelerator) |
| `\megacd\<game>\cd_bios.rom` | A BIOS for that game only (optional) |
| `\megacd\nextmegacd.cfg` | Settings, written by the core |
| `\megacd\<game>\<game>.brm` | That game's backup RAM (0.66), written by the core |
| `\megacd\<game>\<game>.cart.brm` | That game's backup RAM cartridge, if it is on |
| `\megacd\backup.brm` | The backup RAM with no disc in, written by the core |
| `\megacd\<game>\<game>.srm` | A Mega Drive cartridge's save RAM, written by the core |

## Using it

1. Start **Mega CD** from the Select Core screen. The console starts with the
   last disc (or the BIOS's own screen if there is none) and the menu opens if
   no disc is in.
2. Choose **Disc**, move to a `.cue` or `.chd` and press Enter or fire. The console
   starts with it.
3. To get back to the menu at any time, press the Next's **Drive** button,
   **Extend + Enter**, **F12** on a PS/2 keyboard, or **Start + Z** on a
   6-button Mega Drive pad. The same again closes it.
4. **Reset console** restarts; **Eject disc** takes the disc out.

## The menu

| Item | What it does |
| --- | --- |
| Disc | Opens the disc list (`.cue` files) |
| Eject disc | Takes the disc out (the BIOS's CD player then shows no disc) |
| Reset console | Restarts the console |
| BIOS | Opens a list of BIOS files (`.bin`, `.rom`, up to 256 KB) and restarts the console with the one chosen, kept in the settings. Left goes back to `boot.rom` |
| Controls | Mega Drive pads on or off, 3- or 6-button pads for games, which port is player 1, **Remap buttons** (0.67) |
| Console options | Sprite limit (normal / high), FM chip (YM2612 / YM3438), CRAM dots, backup RAM cartridge (128 KB, kept per game as `<game>.cart.brm`), border (the VDP's border, framed as a TV shows it), composite blend, H32 width (stretched / narrow as a TV), 720p scaling (smooth / sharp whole pixels), audio filter (off / soft ~5 kHz / Model 1-like ~3.6 kHz), audio boost (off / x2 / x4) |
| Region | Auto (as the BIOS says), USA, Europe (PAL 50 Hz) or Japan |
| Aspect ratio | At 720p: 4:3, or wider. 480p is always 4:3 |
| Scanlines | Off, 25 %, 50 % or 75 % |
| HDMI audio | On, or off to send plain DVI |
| HDMI video | 720p (the default on a new install; the VGA connector is off at 720p; standard 750-line 720p60 from 0.35, 720p50 for PAL games), 480p, or 480p with PAL games at 720 x 576p 50 Hz (0.34) |
| VGA | As the Next is set up, 31 kHz, or 15 kHz RGB |
| Start last disc | Starts the last disc at power-on |
| Exit menu | Back to the game |

## Controls

A Mega Drive pad works as itself. Keyboard (cursor keys move), by default:

| Mega Drive | Key |
| --- | --- |
| A | A |
| B | Z |
| C | X |
| X | Q |
| Y | S |
| Z | W |
| Start | Return |
| Mode | Space |

**Remap buttons** (Controls, 0.67) lists the twelve Mega Drive buttons, each
with its key and its pad button. Choose one and press the key or pad button
you want for it: the menu listens for either, and the first one pressed
wins (Esc cancels). Each button has one key (for player 1) and one pad
button (for both pads, so a pad's B and C can be swapped, or Start moved to
another button). Pads as wired go straight to the console; once a pad
button is remapped, the core's little CPU makes the pads from the buttons
(0.68: the remap in the FPGA's own logic did not fit), quick enough for
games but it can lag during a save to the SD card. **Defaults** puts everything back. The choices are kept in
`nextmegacd.cfg` (`keys=` and `pads=`).

The Next's **NMI** button resets the console; holding its **Reset** button for
two seconds goes back to NextZXOS.

## CHD discs

A `.chd` is a compressed disc image (MAME's format, made with `chdman
createcd`). Its hunks are packed with LZMA, Deflate and FLAC, far too much
for the core's own little CPU and its 52 KB of RAM, so 0.20 hands the
decoding to the Next's Raspberry Pi Zero accelerator, the way the Next's
own tools use it:

- The `.chd` stays on the Next's SD card, with your other discs. Nothing has
  to be put on the Pi's card.
- The first time a `.chd` is chosen after the Next is switched on, the core
  types into the Pi's serial console (NextPi's `SUP>` prompt), copies
  `\machines\megacd\mcdpi.gz` across into the Pi's memory (`/dev/shm`,
  0.63; `/tmp` if that can't run programs; about 12 seconds at the
  console's 115,200 baud) and starts it. Nothing is written to the Pi's
  own card. If it can't start, the message says where it stopped and the
  last thing the Pi said. Any `mcdpi` still running from before is stopped
  first (0.64).
- `mcdpi` keeps the `.chd`'s bytes in the Pi's RAM as they come (at most
  200 MB, always leaving 150 MB free: NextPi's own files live in its RAM
  too), so CD audio and video don't wait on the Next's SD card. After that the core and the
  Pi talk at 3 Mbit/s. The Pi keeps `mcdpi` until it is switched off, so
  later discs start at once.
- `mcdpi` (source in `pi/`, built on libchdr) asks the core for the parts of
  the file it needs, decodes them, and sends back each sector whole. The FPGA
  hands sectors straight to the CD controller, so they never pass through
  the core CPU's RAM.
- Flow control (0.37): the Pi's serial port can't always take 2.8 Mbit/s
  without dropping bytes, so `mcdpi` turns on its auto-RTS (the Pi's GPIO 17,
  the Next's `accel_io[17]`), which says "full" when 4 bytes are waiting, and
  the FPGA holds the next byte until it clears. Before 0.37 the core slowed
  down after each lost piece instead, which made CD audio late.
- While a `.chd` is in, the core pings the Pi every 20 seconds. A minute
  after the last ping (another core started, say) `mcdpi` gives the Pi's
  console back.

It needs a Next with the Pi accelerator, at its `SUP>` console (NextPi, or
Alpine Next). If the Pi doesn't answer, the menu says "No answer from the
Pi"; if mcdpi doesn't start, it says `mcdpi X:` with the step it stopped at
and the last thing the Pi printed (P its prompt, A admin mode, D a folder it
can run mcdpi from, H the check for a copy already there, F `mcdpi.gz` not
on the Next's card, U the copy, W unpacking it, S starting it, C the fast
link). `.cue` / `.bin` discs work without the Pi.

## Fitting the FPGA

The KS3's XC7A35T has 20,800 LUTs and 50 block RAMs. The first complete
synthesis (0.7) came to 21,885 LUTs against 20,800: 5 %
over. Measured, the big parts were the two 68000s (3,500 each), the Z80
(1,550), the YM2612 (1,800) and its interpolating mixer (950), the gate
array (1,500), the control CPU (2,450) and the video (3,850, of which 1,050
was the line buffer built from LUTs by mistake).

0.8 takes out about 2,350:

1. The line buffer in a block RAM, as intended (1,050).
2. The FM and PSG mixed by a plain sum at the master clock instead of
   jt12_genmix's up-sampler (950); the sound goes out at 48 kHz anyway.
3. The control CPU without its hardware divider (370): the firmware divides
   in software.

If more is ever needed: the 15 kHz RGB output and 720p, the Mega Drive's
unused input devices; and the plan from the start, the Mega CD side on the
Next's Raspberry Pi Zero.

Block RAM fits easily (26 of 50 in 0.7): the word RAM (256 KB) and PCM RAM (64 KB), which
MiSTer keeps in block RAM, are in the KS3's SRAM here.

## Building from source

Double-click `build_all_0.68.bat` (Vivado 2020.2 or newer, the free edition).
It builds `vivado\build\nextmegacd.bit`, copies it to a Next SD card it finds
(a drive with `TBBLUE.FW`) as `\machines\megacd\core3.bit`, and makes
`release\NEXTMegaCD_0.68.zip`.

The menu firmware (`fw/`) comes ready-built in `fw/hex`. To rebuild it you
need clang and ld.lld: `make -C fw`. The build measures the firmware's
deepest stack (`fw/tools/stack_peak.py`, 0.65) and stops if it would not fit
with 64 bytes to spare. The Pi's program (`pi/`) comes
ready-built as `sdcard\machines\megacd\mcdpi.gz`; to rebuild it you need
zig (`pip install ziglang`): `make -C pi`.

## How it works

- `rtl/` is MiSTer's MegaCD core: `GEN` the Mega Drive, `MCD` the Mega CD,
  `FX68K` the 68000. Changes for the Next: `next_ram.vhd` replaces Altera's
  block RAMs; the gate array's word RAM and the PCM's RAM ports wait for the
  SRAM (`MCD/ASIC.vhd`, `MCD/PCM.vhd`, `MCD/MCD.vhd`, marked NEXTMegaCD).
- `next/megacdnext_core.v` joins them: one SRAM controller for the BIOS,
  PRG-RAM, word RAM, PCM RAM and work RAM; the backup RAM; the pads.
- `next/clocks_md.v`: the master clock is 53.811 MHz, 0.22 % above a real
  NTSC console's, so that a console line is exactly two 480p lines and the
  picture needs no frame buffer (`next/video_md.v`). 720p (0.35) is CEA-861's
  750-line frame, locked to the console's: lines of 1648 / 1649 clocks
  (60.05 Hz; PAL games 1969 / 1970, 50.27 Hz, sent as 720p50), each console
  line shown on two or three output lines (2.86 on average); the hsync ends
  220 clocks before each line, the odd clock in the front porch (0.36), and
  scanlines are shared between two lines where a console line ends (0.36).
- `fw/` is the control CPU's firmware. `fw/mcd.c` plays the CD drive the way
  MiSTer's ARM side does (Main_MiSTer's `megacdd.cpp`): it answers the drive
  commands, reads sectors from the `.bin` files and feeds the CD controller.
  `fw/pi.c` and `pi/mcdpi.c` are the two ends of the Pi link for `.chd`
  discs (0.20); the FPGA side is in `next/host_soc.v` (registers 0x33 and
  0x34).

## Licence

GPL-3.0, as MiSTer's core: see `LICENSE` and `rtl/LICENSE.MiSTer`. The Mega CD
BIOS and games are not included and are not covered by it.

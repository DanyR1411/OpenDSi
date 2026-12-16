<p align="center">
  <img src="docs/img/opendsi_banner4.svg" alt="OpenDSi. Your DSi, Modernized. Minimal, fast, light, open source." width="100%">
</p>

<p align="center">
  <img src="docs/img/opendsi_cards4.svg" alt="GBA and DS games and romhacks; fast native ARM translator; light, no bloat; free and open; science-backed" width="100%">
</p>

## What is OpenDSi?

OpenDSi is a small, fast loader for the Nintendo DSi with **one job: play Game Boy Advance and Nintendo DS games
as efficiently as possible.** Put your games on the SD card, pick one, and play.

- **Minimal and light.** One clean UI, no bloat. Every byte and every millisecond goes to the game.
- **Fast.** A custom translator turns game code into native ARM code for the DSi's processor. Big fan-made romhacks included.
- **Open.** Free, open source, and written from scratch.
- **Science-backed.** The translator is built on the latest research papers on ARM code translation ([reading list](RESEARCH_PAPERS/research.md)).

The DSi has no slot for GBA games, so OpenDSi plays them in software. Your progress is saved on the SD card.

<p align="center">
  <img src="docs/img/ui_screens.png" alt="OpenDSi on the DSi: boot intro, home screen, game browser, settings" width="100%">
</p>
<p align="center"><sub>Boot intro · Home · Game browser · Settings (top and bottom screen)</sub></p>

## How well does it run?

Measured on a real DSi, in **exact mode** (the full GBA CPU, bit-for-bit the same result as a reference run).
Test library: 59 GBA games, each played from the same saved moment. Above 60 fps = full speed with time to spare.

| 59-game library (build `cfea3e1`, 16 Dec 2026) | Result |
|---|---|
| Exact (bit-for-bit) | **59 / 59** |
| Median | **45.5 fps** |
| Mean | **51.9 fps** |
| Full speed (60 fps or more) | **16 games** |
| 45 fps or more | 30 games |
| 30 fps or more | 49 games |

Some games from the library:

| Game | fps | |
|---|---|---|
| Iridion 3D | 101.7 | ✅ Full speed |
| Rayman Advance + Rayman 3 | 76.7 | ✅ Full speed |
| Mario Golf: Advance Tour | 73.7 | ✅ Full speed |
| WarioWare, Inc. | 72.5 | ✅ Full speed |
| Crash Bandicoot XS / 2 | 71.4 / 67.7 | ✅ Full speed |
| Eragon | 67.9 | ✅ Full speed |
| Spider-Man 3 | 59.7 | ✅ Almost |
| Mortal Kombat: Deadly Alliance | 57.7 | 🛠️ Close |
| Mega Man Zero 4 | 45.6 | 🛠️ In progress |
| Mario Kart: Super Circuit | 41.1 | 🛠️ In progress |
| Donkey Kong Country 2 | 40.8 | 🛠️ In progress |
| Super Mario World (SMA2) | 32.2 | 🛠️ In progress |
| Doom II | 18.2 | 🛠️ In progress |

Romhacks and RPGs, measured earlier (build v86, 1 Dec 2026, not yet measured again): Pokémon FireRed 96 fps,
Pokémon Lazarus 82, Mother 3 76, Fire Emblem: The Sacred Stones 66, Fire Emblem: The Binding Blade 62,
Advance Wars 2 47, Golden Sun: The Lost Age 39.

**Nintendo DS:** homebrew `.nds` games start and run ✅. Commercial DS games: 🛠️ in progress.

OpenDSi is still in development. It gets faster every week. Full history: [TEST_LOG.md](TEST_LOG.md).

## Get started

1. Copy the `dist/sd/` folder to your DSi's SD card.
2. Put your own games in `/roms/gba` and `/roms/nds` (subfolders are fine).
3. Start OpenDSi on the DSi. Pick **GBA**, **NDS** or **SD Card** on the home screen, then a game.
   To leave a GBA game, press **L + R + START + SELECT**.

GBA progress is saved next to the game as a `.sav` file.

> The `dist/sd/OpenDSi.nds` build is the newest one, with the new UI (dev `e1e5abc`). Its GBA core is the verified
> 59/59 core above plus one small speed-up that was exact in the simulator on all 59 games; the full 59-game DSi run
> on this build is still to come.

### The UI

A white, airy theme in the logo's colors, at 60 fps. Details: [docs/UI.md](docs/UI.md).

| Screen | What you get |
|---|---|
| Home | Logo, battery, SD card use, Wi-Fi status, a clock (set from the Internet at each boot), NDS / GBA / SD Card |
| Game browser | Star tab (3 recent games + favorites), then A-Z tabs for the letters your games start with; always alphabetical |
| Settings | Game volume, DSi volume, screen brightness |

| Key (game browser) | Action |
|---|---|
| L / R | Previous / next tab (star, A-Z) |
| UP / DOWN, LEFT / RIGHT | One row, one page |
| A | Start the game (or open the folder) |
| X | Add or remove a favorite |
| B | Folder up / back to home |
| START | Settings |

Settings and lists are saved in `/OpenDSi/` on the SD card.

**Wi-Fi (optional):** write your network in `/OpenDSi/wifi.cfg` (`ssid=`, `pass=`), or leave it empty to use the
DSi's own Wi-Fi settings. With Wi-Fi, the clock is set from the Internet at each boot (time zone: Central Europe
by default; `/OpenDSi/clock.cfg` with `tz=<minutes from UTC> dst=<eu|none>` changes it; automatic time zones are planned).

> OpenDSi does not include any games. Use copies of games that you own.

## For developers: what makes it fast

- **Native code:** hot GBA code (ARM and Thumb) is translated into DSi ARM9 code in linked blocks.
- **Fast memories:** the busiest emulator code runs from ITCM (zero-wait memory) and the DSi's extra WRAM.
- **Lean timing model:** deterministic, with events (scanlines, timers, sound DMA) checked at branches only.
- **Idle-loop skip:** wait loops are detected and skipped, with the exact same result as running them.
- **Inline fast paths:** stack push/pop, button reads and common hardware registers without a call into C.
- **Hardware output:** the game picture uses the DS 2D engine; the CPU does not draw game pixels.
- **Verified:** every DSi result is checked bit-for-bit against a reference run on a computer.
- **Modern tools:** built with [BlocksDS](https://blocksds.skylyrac.net/) in DSi mode (134 MHz, 16 MB); new builds
  go to the DSi over Wi-Fi and logs come back the same way; crash handler with exact registers.

**Build** (macOS, Wonderful toolchain + BlocksDS):

```sh
source env.sh
cd src && make        # makes OpenDSi.nds
```

**Clean-room:** our own code, no code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, hiyaCFW, mGBA or other emulators.
BlocksDS provides the SD, FAT and Wi-Fi drivers. UI font: [Nunito](src/tools/ui_assets/Nunito-OFL.txt) (SIL Open Font License 1.1). Design: [ARCHITECTURE.md](ARCHITECTURE.md) · UI: [docs/UI.md](docs/UI.md) · Plan: [PLAN_MAGIC.md](PLAN_MAGIC.md) · Measurements: [TEST_LOG.md](TEST_LOG.md)

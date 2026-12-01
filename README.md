<p align="center">
  <img src="docs/img/banner.svg" alt="OpenDSi: play Game Boy Advance games on your Nintendo DSi" width="100%">
</p>

<p align="center">
  <img src="docs/img/features.svg" alt="Smooth play, romhacks too, keeps your saves, free and open" width="100%">
</p>

## What is OpenDSi?

The Nintendo DSi has no slot for Game Boy Advance games. **OpenDSi adds that ability in software.**
Put your GBA games on the DSi's SD card, choose one from the list, and play.

Our goal is simple: **every GBA game and romhack should play smoothly, at a steady 60 frames per second.**

## How well does it run?

Tested on a real DSi. Anything at 60 fps or more plays at full speed.

| Game | Speed | |
|---|---|---|
| Pokémon FireRed | 89 fps | ✅ Full speed |
| Pokémon Lazarus *(romhack)* | 82 fps | ✅ Full speed |
| Mother 3 | 76 fps | ✅ Full speed |
| Fire Emblem: The Sacred Stones | 66 fps | ✅ Full speed (a few slow scenes) |
| Fire Emblem: The Binding Blade | 62 fps | ✅ Full speed (a few slow scenes) |
| Advance Wars 2 | 47 fps | 🛠️ Not yet, in progress |
| Golden Sun: The Lost Age | 35 fps | 🛠️ Not yet, in progress |

OpenDSi is still in development. It gets faster every week.

## Get started

1. Copy the `dist/sd/` folder to your DSi's SD card.
2. Put your own `.gba` game files in `/roms/gba/`.
3. Start OpenDSi on the DSi and pick a game. To go back to the list, press **L + R + START + SELECT**.

Your progress is saved next to the game as a `.sav` file.

> OpenDSi does not include any games. Use copies of games that you own.

<details>
<summary><b>For developers: what makes it fast</b></summary>

<br>

- **Native code:** hot GBA code (ARM and Thumb) is translated into DSi ARM9 code in linked blocks.
- **Fast memories:** the busiest emulator code runs from ITCM (zero-wait memory) and the DSi's extra WRAM.
- **Lean timing model:** deterministic, with events (scanlines, timers, sound DMA) checked at branches only.
- **Idle-loop skip:** wait loops are detected and skipped, with the exact same result as running them.
- **Inline fast paths:** stack push/pop, button reads and common hardware registers without a call into C.
- **Hardware output:** the picture uses the DS 2D engine; the CPU does not draw pixels.
- **Verified:** every DSi result is checked bit-for-bit against a reference run on a computer.
- **Modern tools:** built with [BlocksDS](https://blocksds.skylyrac.net/) in DSi mode (134 MHz, 16 MB); new builds
  go to the DSi over Wi-Fi and logs come back the same way; crash handler with exact registers.

**Build** (macOS, Wonderful toolchain + BlocksDS):

```sh
source env.sh
cd src && make        # makes OpenDSi.nds
```

**Clean-room:** our own code, no code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, hiyaCFW, mGBA or other emulators.
BlocksDS provides the SD, FAT and Wi-Fi drivers. Design: [ARCHITECTURE.md](ARCHITECTURE.md) · Plan: [PLAN_MAGIC.md](PLAN_MAGIC.md) · Measurements: [TEST_LOG.md](TEST_LOG.md)

</details>

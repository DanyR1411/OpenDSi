<p align="center">
  <img src="LOGO_GRAPHICS/OpenDSi_logo_transparent.png" alt="OpenDSi" width="360">
</p>

<p align="center"><b>Game Boy Advance games and romhacks on the Nintendo DSi, at full speed.</b></p>

---

## What is OpenDSi?

OpenDSi is a clean-room loader and GBA emulator for the **Nintendo DSi and DSi XL**.
You put `.gba` files on the SD card, pick one, and play. It also starts homebrew `.nds` files.

The DSi has no GBA slot and no GBA hardware. OpenDSi emulates the GBA in software
on the DSi's own CPU, and uses the DSi's 2D graphics hardware and sound chip for the output.

## Goals

1. **Every GBA game and romhack at a steady 60 fps.** Not "most games, most of the time".
2. **Correct.** Each result on the DSi is checked bit-for-bit against a reference run on a computer.
3. **No crashes.** If something fails, OpenDSi writes the exact place to a log file on the SD card.
4. **Clean-room.** Our own code. No code from other emulators or loaders.

Romhacks are a first-class target. Large decomp-based hacks (for example Pokémon hacks)
often run badly on older DSi solutions. OpenDSi is tested on them every day.

## Status

In development. Measured on a real DSi (average fps over a scripted run, all results exact):

| Game | fps | Game | fps |
|---|---|---|---|
| Pokémon FireRed | 89 | Fire Emblem: The Sacred Stones | 66 |
| Pokémon Lazarus (romhack) | 82 | Fire Emblem: The Binding Blade | 62 |
| Mother 3 | 76 | Advance Wars 2 | 47 |
| | | Golden Sun: The Lost Age | 35 |

Above 60 = headroom: the game plays at full speed. The last two still have slow scenes; they are the current work.

## What makes it fast

- **Native code, not interpretation.** Hot GBA code (ARM and Thumb) is translated into native DSi ARM9 code
  in blocks. The blocks link directly to each other, so the CPU rarely returns to the emulator loop.
- **The DSi's fast memories are used.** The most-used emulator code runs from ITCM
  (zero-wait memory inside the CPU), the next part from the DSi's extra WRAM.
- **A lean timing model.** GBA timing is modelled simply and deterministically, and events
  (scanlines, timers, sound DMA) are checked only at branches, not after every instruction.
- **Waiting is skipped.** When a game waits in a loop for the next frame, OpenDSi detects the loop
  and jumps over it, with the same result as running it.
- **Fast paths for the common cases.** Stack pushes and pops, button reads and frequent
  hardware registers are handled inline, without a call into C.
- **Hardware does the drawing.** The GBA picture is shown with the DS 2D engine, not drawn pixel by pixel by the CPU.

## What makes it modern

- **Built with [BlocksDS](https://blocksds.skylyrac.net/)** (current, open toolchain) for DSi mode: 134 MHz, 16 MB RAM.
- **Wireless development loop.** New builds go to the DSi over Wi-Fi; logs come back the same way.
  No SD card swapping.
- **Measured, not guessed.** A built-in profiler shows where the DSi spends its time.
  Each change is kept only if it is faster *and* gives the exact same result.
- **Crash handler and watchdog** with the exact program counter and registers.

## Build

macOS, with the Wonderful toolchain and BlocksDS:

```sh
source env.sh
cd src && make        # makes OpenDSi.nds
```

## Install and play

1. Copy `dist/sd/` to the root of the SD card, then copy `src/OpenDSi.nds` over `OpenDSi.nds`.
2. Put your `.gba` files in `/roms/gba/`.
3. Start OpenDSi, pick a game. Saves go next to the game as `<game>.sav`.
   To exit a game: **L + R + START + SELECT**.

## Policy

- The repository contains **no ROMs, BIOS files or console dumps**. Use your own legally made copies.
- Clean-room: no code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, hiyaCFW, mGBA or other emulators.
  BlocksDS provides the SD, FAT and Wi-Fi drivers.

More detail: [ARCHITECTURE.md](ARCHITECTURE.md) (design), [PLAN_MAGIC.md](PLAN_MAGIC.md) (speed plan), [TEST_LOG.md](TEST_LOG.md) (every measurement).

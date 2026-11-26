# OpenDSi

A clean-room loader for the Nintendo DSi and DSi XL. It starts `.nds` files and examines `.gba` files.

Status: **0.4.0, in development.** Read [ARCHITECTURE.md](ARCHITECTURE.md) for the design.

| Function | Status |
|---|---|
| Console UI (plain text, dark) | Works on DSi |
| Homebrew `.nds` loader (DSi and DS mode) | Works on DSi |
| Retail `.nds` | Loads and checks. No card-read patch yet: the game stops at the first card read. |
| `.gba` | Clean-room core (exact against a reference) + block translator + DS 2D-engine picture + sound + saves. Play: pick a `.gba`; exit with L+R+START+SELECT; saves go to `<game>.sav`. DSi, 1800 frames uncapped: FireRed 75 fps, Seaglass 78 fps, Lazarus 48 fps; Lazarus gameplay ~45 fps (target: stable 60). |
| Telemetry (`BOOT.LOG`, `TRAP.LOG`, `CRASH.LOG`) | Works on DSi |
| Crash handler + watchdog (exact PC and registers) | Works on DSi |
| Wi-Fi debug link (push, pull, run, reboot) | Works on DSi (WPA2) |

## Build (macOS, no sudo)

```sh
source env.sh          # Wonderful toolchain + BlocksDS in ~/wonderful
cd src && make         # makes OpenDSi.nds
```

## Install

Copy `dist/sd/` to the SD card root. Edit `/OpenDSi/host.cfg` (Mac IP address) and `/OpenDSi/wifi.cfg` (Wi-Fi name and password, 2.4 GHz only).

## Debug loop

```sh
python3 src/tools/opendsi.py ping push:src/OpenDSi.nds:/boot.nds reboot ping logs:out/
```

## Policy

The loader, boot stubs, GBA module, UI, telemetry, and tools are clean-room code. BlocksDS supplies the SD, FAT, and Wi-Fi drivers. The project does not contain code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, or hiyaCFW. The repository does not contain ROM files.

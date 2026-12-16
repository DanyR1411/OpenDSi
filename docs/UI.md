# OpenDSi UI

Notes on the menu UI: design, files, controls, data files, performance rules, open issues.
State: dev `e1e5abc` (2026-12-16).

![OpenDSi UI: intro, home, game browser, settings](img/ui_screens.png)

## Design

| Item | Rule |
|---|---|
| Colors | From the logo: white background, cyan `#33B1D8` accents, charcoal `#3C3C3C` text, pale aqua feathers. |
| Style | Modern and minimal, light Frutiger Aero touch: airy gradient, soft bubbles, a wave band, glossy tiles. |
| Text | Nunito (OFL), bold. Sizes 9 / 10 / 13 / 15 px: x-height and cap height on whole pixels for the ~98 DPI DSi screen. A contrast curve on the glyph edges keeps them crisp. |
| Highlight | Cyan ring with a soft glow. It fades out on the old item and in on the new one (4 frames). |
| Motion | 60 fps. The intro moves layers at sub-pixel positions (bilinear coverage), no pixel steps. |

## Screens

**Intro (boot only, about 1.5 s, any key or touch skips).** The feathers glide in from the left with a calming wave,
"Open" then "DSi" rise on a damped spring as one soft wave, the spark pops with a light ring and bubbles. Then the
corners and the bottom screen fade in (16 frames). A jingle plays (16 kHz PCM, made by `mkui.py`).

**Home.** Top: logo; corners: battery (top left), SD use (top right, read in the background: "Calculating..." first),
Wi-Fi status (bottom left), button hints (bottom right). Bottom: clock (`09:34 Thu Dec 12`, quiet gray), NDS / GBA /
SD Card tiles, Settings pill, version (light gray).

**Game browser (NDS: `/roms/nds`, GBA: `/roms/gba`, SD Card: `/`).** If a folder is missing: `/roms`, then `/`.
Top: icon and full name of the selected game. Bottom: tab bar and list (always alphabetical).

| Key | Action |
|---|---|
| L / R, tap a tab | Previous / next tab: star, then only the letters that games start with (`#`: digits, signs) |
| UP / DOWN | One row |
| LEFT / RIGHT | One page |
| A | Start the game, or open the folder |
| X | Add / remove a favorite (gold star) |
| B | Folder up; at the root: home |
| SELECT | Home |
| START | Settings |

Star tab: the 3 most recent games (newest first, marked "recent"), then the favorites (alphabetical).

**Settings.** Game volume (0-100 %), DSi volume (0-31, DSi only), Brightness (1-5, DSi only). UP / DOWN select,
LEFT / RIGHT change, B back.

**Tools (Y on home)** and the error screen after a failed start still use the text console.

## Files

| File | What it holds |
|---|---|
| `src/arm9/source/ui.c`, `ui.h` | All UI screens, drawing, intro, browser, settings |
| `src/arm9/source/ui_gfx.c`, `ui_gfx.h` | Generated: logo layers, icons, fonts, jingle. Do not edit. |
| `src/tools/mkui.py` | Makes `ui_gfx.c` from `src/tools/ui_assets/` (logo PNG, Nunito font + OFL licence). Needs Pillow. |
| `src/arm9/source/clock.c`, `clock.h` | Internet clock (NTP) |
| `src/arm9/source/main.c` | `go_home()`, `settings_ui()`, DSi volume / brightness (`dsihw_*`) |
| `src/arm7/source/main.c` | ARM7 side: jingle, I2C volume / backlight / battery, RTC write |
| `src/common/odsi_shared.h` | Commands `ODSI_CMD_JINGLE 0x08`, `HW_GET 0x09`, `HW_SET 0x0A`, `RTC_SET 0x0B`; mailbox lines `hw`, `rtc` |

## SD card files (`/OpenDSi/`)

| File | Content |
|---|---|
| `favorites.txt` | Favorite game paths, one per line (max 64) |
| `recent.txt` | The 3 most recent game paths started from the browser |
| `volume.cfg` | Game volume |
| `dsihw.cfg` | `vol bright` (DSi volume 0-31, backlight 0-4), applied at boot |
| `clock.cfg` | Optional: `tz=<minutes east of UTC> dst=<eu|none>` (default `tz=60 dst=eu`) |

## Hardware paths

- **Battery:** ARM7 reads power chip register 0x20 (DSi: level 0/1/3/7/15, bit 7 charging) or the DS battery-low bit.
  The UI asks every 2 s (`HW_GET`) and reads the mailbox `hw.batt`.
- **DSi volume / backlight:** I2C power chip registers 0x40 / 0x41, from the ARM7 main loop.
- **Internet clock:** a background cothread waits for Wi-Fi (`net_online()`), asks NTP over UDP (fixed IPs of
  time.cloudflare.com and time.google.com: no DNS wait), converts UTC to local time, then the ARM7 writes the RTC
  (`rtcTimeAndDateSet` + `resyncClock`). On the DSi it synced 13 s after boot (when Wi-Fi joined). The UI never waits.

## Performance rules (learned on the DSi)

- **Measure on the DSi, not in melonDS.** melonDS does not model the ARM9 cache: its UI timings were wrong in both
  directions. Build with `XDEF=-DUI_PROF`, install with `safe_install.sh`; the boot log then has
  `UI intro_draw_max_ms=.. frames_over_15ms=..` and per-phase averages.
- **Never use timer 2** (`cpuStartTiming(2)`): it is the `tm_ms()` time base.
- The UI sets the ARM9 to 134 MHz on DSi (`setCpuClock(true)` in `ui_video()`).
- No divides per pixel (the ARM9 has none): `x / 31` is `(x * 1058) >> 15`, exact for 0..961.
- Layers that stopped moving come from pre-made base images (made before the intro, freed after it: games need the RAM).
- Only the screen rows that change are copied. Frame numbers come from the clock: a slow frame skips, never slows.
- Logo layers have per-column ink spans and a column-major copy for the intro (cache-friendly reads).
- Result (DSi, e1e5abc): slowest intro frame 15 ms, 0 of 88 frames over 15 ms.
- Screenshot builds: `XDEF=-DUI_SHOT=1` (browser) / `3` (settings), `XDEF=-DUI_FREEZE=<frame>` (hold an intro frame).
  `make` does not see `XDEF` changes: `touch src/arm9/source/ui.c` first.

## Open issues

1. **Time zone for users outside Poland (to do).** The clock uses `tz=60 dst=eu` unless `clock.cfg` says otherwise,
   so a user in Brazil sees a wrong time. Plan (in this order, the first that works wins):
   1. a **Time zone** row in Settings, if the user set one;
   2. a web service that answers with the time zone of the caller's IP over plain HTTP (the DSi has no HTTPS):
      `worldtimeapi.org/api/ip` (offset, DST, time) or `ip-api.com/json/?fields=timezone,offset`; with an on/off
      setting (the service sees the IP); runs in the clock thread (DNS may stall);
   3. the offset of the DSi's own clock (set by the user in System Settings) against NTP UTC, rounded to 15 min;
   4. NTP for the exact time, as now.
   Weak points of the web service: VPN / mobile exits give the wrong zone; the service can be down or close.
2. Wi-Fi status text in the browser is short (three key hints take the space).
3. Recent list: only games started from the browser (not Wi-Fi remote runs).
4. No full 59-game DSi run yet on a build with the UI (the GBA core is the same as the verified `cfea3e1` + T24c,
   which the simulator showed exact on 59/59).

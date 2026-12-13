<p align="center">
  <img src="docs/images/banner.png" alt="PS6SX2" width="100%">
</p>

<p align="center">
  <b>A console inside the game.</b><br>
  A real PS2 emulator running beside a PS5 game on a PS5 Pro, drawing straight onto the screen of the console inside the game world.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/console-PS5%20Pro%20(jailbroken)-6b5bd6" alt="PS5 Pro">
  <img src="https://img.shields.io/badge/status-work%20in%20progress-c86dd7" alt="work in progress">
  <img src="https://img.shields.io/badge/emulator-PS5SX2-4f8fe0" alt="PS5SX2">
</p>

---

Walk up to the console in the game, open its **Games** page and pick **PS6SX2**. A shelf with your PS2 discs and their
covers comes up on the in-game screen; press ✕ and the game boots right there, with your controller, its sound
through the game, and memory card saves. Hold L2 + ↓ to get back to the shelf, or L2 + R2 + touchpad to put the
controller down and go back to the game.

<table>
  <tr>
    <td width="50%"><img src="docs/images/games-page.jpg" alt="The Games page on the in-game console"></td>
    <td width="50%"><img src="docs/images/shelf.jpg" alt="The PS6SX2 shelf"></td>
  </tr>
  <tr>
    <td align="center"><sub>The console's Games page, with PS6SX2 on it</sub></td>
    <td align="center"><sub>The shelf: pick a disc, press ✕</sub></td>
  </tr>
</table>

## What works

| | |
|---|---|
| 🎮 **Real PS2 emulation** | PS5SX2's core (EE, IOP, VUs, recompilers) runs as its own process beside the game |
| 📺 **On the in-game TV** | the PS2's graphics are drawn on the game's own GPU, straight onto the console's screen in the world |
| 📀 **Shelf** | your games from `/data/PCSX2/games` with PS5SX2's covers; new covers show the next time it opens |
| ⏯️ **Pause / resume** | leaving the console pauses the PS2; when you come back, ✕ on the shelf resumes it where you were |
| 🔊 **Sound** | the PS2's sound plays through the game's own audio output |
| 💾 **Saves** | memory card 1 is kept between sessions |

Tested with *Ratchet & Clank: Up Your Arsenal* and one other PS2 game.

**Not there yet:** emulation runs at about 96–99 % speed in those games, with up to 30 fps on the in-game TV, so it
is not quite full speed. The game runs in TV mode for this, without frame generation.

## Controls

| Where | Button | What it does |
|---|---|---|
| Games page | ✕ on PS6SX2 | opens the shelf (the PS2 stays paused) |
| Shelf | ◀ ▶ | choose a game |
| Shelf | L1 / R1 | first / last game |
| Shelf | ✕ | play: the game in the PS2 resumes, another one goes in and the PS2 starts over |
| In a game | hold L2 + ↓ for 1 s | back to the shelf, the game paused |
| Anywhere | L2 + R2 + touchpad | back to the Games page; the controller is the game's again |

## How it works

```mermaid
flowchart LR
  subgraph PS5["PS5 Pro"]
    direction LR
    subgraph GAME["The game"]
      M["PS6SX2 module<br/>Games page · pad · sound"]
      P["GS plugin<br/>PCSX2's GS on the game's GPU"]
      TV[("in-game console<br/>screen")]
    end
    C["PS2 core payload<br/>ps6core.elf<br/>EE · IOP · VU · shelf"]
  end
  C -- "GS commands · port 9132" --> P
  P -- "draws the picture" --> TV
  M -- "Games page · shelf frames" --> TV
  C <-- "pad · sound · screen on/off · shelf · port 9131" --> M
```

Two programs share the work:

- **The PS2 core** (`core/`) is PS5SX2's emulator core built as a payload process. It runs on the CPU cores the
  system leaves to payloads, emulates the PS2, and sends what the PS2's graphics chip is told to draw (the GS
  stream) to the game. It also draws the shelf itself, as plain frames, while the PS2 is paused.
- **The module inside the game** (`module/tvcard.inc`, built into the ps5-mvfg module) finds the console's screen in
  the game's memory and points it at our own picture. It draws the Games page, takes the controller while you play and
  plays the PS2's sound. PCSX2's GS runs inside the game as a **live plugin** (`gs-plugin/`): it replays the GS
  stream on the game's GPU, in its own slice of GPU memory, and can be swapped without restarting the game.

The full development log, with every console check and what it taught us, is in
[docs/TV-DESIGN.md](docs/TV-DESIGN.md).

## Repository layout

```
core/                PS2 core payload: core_main.cpp, the shelf (core_shelf.inc, shelf_draw.h), build.sh
  shelftest/         PC check: draws the shelf's frames with the core's own code
gs-plugin/           PCSX2's GS as one object for the module + the live plugin (ps2gs_api.cpp, build.sh)
module/              game side: tvcard.inc + the hooks it needs in ps5-mvfg (patch on 50e9470), build.sh
patches/             PS5SX2 changes: GS stream, frame skip, GS device for the plugin (patch on 6ca7271)
page/                the Games page, the shelf background and the README banner (Python + Pillow)
tools/               run the core, drive the GS plugin, watch logs, view frames on the PC
  research/          the memory and draw-dump tools used to find the console's screen
payloads/            small console probes and helpers (budget probes, process list, memory tools)
docs/                development log and images
```

## Building

You need a jailbroken PS5 Pro, WSL / Linux with PS5SX2's build setup (its SDK and deps), a ps5-mvfg checkout with
its own build requirements, and Python 3 with Pillow on the PC.

1. **PS5SX2** at `6ca7271` with `patches/ps5sx2-6ca7271.patch` applied, built as usual, so that
   `ps5/coreorbis/objects.txt` and `obj-vk/` exist.
2. **GS plugin**: `gs-plugin/build.sh` → `ps2gs.o` (for the module) and `gsplugin.elf`.
3. **Module**: ps5-mvfg at `50e9470`, apply `module/ps5-mvfg-50e9470.patch`, copy `module/tvcard.inc` to
   `native/m3b3/`, then `PS5_MVFG=<checkout> module/build.sh` → `mvfg120.elf` + `mod-pie.elf`.
4. **Plugin file**: `python3 tools/mkgsplugin.py <gsplugin.elf> <mod-pie.elf> tvgs-plugin.bin` (the plugin is
   tied to that exact module build).
5. **Core**: `core/build.sh` → `ps6core.elf`.
6. **Pictures** (Windows): `python page/make_pages.py` → `page/out/page1..4.rgba`, `python page/make_shelf.py` →
   `page/shelf/bg.rgba`.

Every script says at the top what it reads; paths default to the original setup and can be changed with environment
variables (`PS5SX2`, `PS5SX2_DEPS`, `PS5_MVFG`, `OUT_DIR`, ...).

## Running

On the console:

| File | What it is |
|---|---|
| `/data/ps5-fg/switches/tvcard`, `tvgs`, `tvpage` | empty files: TV mode on at the next game start |
| `/data/ps5-fg/tvsrc.txt` | `127.0.0.1 9131` (where the module finds the core) |
| `/data/ps5-fg/tvpage/page1..4.rgba` | the Games page |
| `/data/ps5-fg/tvgs-plugin.bin` | the GS plugin |
| `/data/ps6core/shelf/bg.rgba`, `Roboto-Regular.ttf` | the shelf's background and font (the font is PS5SX2's) |
| `/data/PCSX2/games/`, `/data/PCSX2/covers/` | your games and covers, as for PS5SX2 |

Then:

1. Send `mvfg120.elf` to the ELF loader (port 9021) and start the game within 120 s.
2. In the world, with the in-game console closed, start the core:
   `python tools/corecycle.py <console-ip> ps6core.elf <tag> 10800 fastmem=1 mtvu=1 eeprio=766 eerate=0 gsstream=1 gssqk=2048 gssbufk=512`
   (the core ends itself after the given seconds).
3. Walk to the console, open it, ✕ on PS6SX2.

You bring your own PS2 BIOS and games; nothing of the kind is in this repository.

### Rules the console taught us

- Never start the core while the game is launching: wait until you are in the world.
- A payload beside the game only gets the few CPU cores the system leaves to payloads: keep its busy threads few and below
  the game's priorities (three busy threads at normal priority once hung the system side).
- Never write GPU memory from the CPU through the direct map.
- The core must never crash into the system's crash handler: its `abort` ends the process quietly instead.
- Give the core a time limit; a stuck core is ended by it.

## Credits

Made by **Sword** with **Claude**. PS6SX2 builds on PS5SX2, our PS5 port of the PCSX2 emulator, and on our
ps5-mvfg module.
